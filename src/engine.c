/* MilkDrop64 engine: MilkDrop's per-frame/per-pixel model on the N64 RDP.
 *  feedback warp:  previous frame -> warped mesh of 16x12 textured cells (per-vertex u,v) * decay
 *  then:           motion vectors, custom shapes, custom waves, main wave, darken centre, borders
 *  composite:      gamma, video echo (zoom/flip/alpha), invert/darken/brighten -> display buffer
 *  RGBA8888 framebuffers; every cell loads its source rectangle of the previous frame into TMEM. */
#include "engine.h"
#include "vm.h"
#include "rdp.h"
#ifndef POLY_FLAT
#define POLY_FLAT 1
#endif
#ifndef WARP_MIPCUT
#define WARP_MIPCUT 1
#endif
#ifndef LOADAHEAD
#define LOADAHEAD 1
#endif
#ifndef USE_TRAP
#define USE_TRAP 1
#endif
#include "plat.h"
#include "mathf.h"
#include "audio.h"

/* render size is a runtime setting (quality): 320x240 / 240x180 / 160x120, 20 px mesh cells */
#define MAX_GX 16
#define MAX_GY 12
#define NV_MAX ((MAX_GX + 1) * (MAX_GY + 1))
static int RW = 320, RH = 240, GX = 16, GY = 12;
#define NVX (GX + 1)
#define NVY (GY + 1)
#define NV (NVX * NVY)
#define CELL_W 20
#define CELL_H 20
#define MAXP 1024
#define MAXV_MAIN 1152
#define MAXV_SUB 640
#define MAXCONST 4096
#define WAVE_MAX_PTS 112
#define MAX_INST 12

int g_fb_feedback[2] = { 0, 1 };
float g_bias_s = 0.0f, g_bias_t = 0.0f;
int g_eng_faults;
float g_quality = 1.0f;          /* 0.3..1: scales wave points, textured-shape pieces, shape instances */
u32 g_eng_tris, g_eng_loads;

#define MAXBLOB 24576
static u32 bank_rom;
static int nbank;
static u32 bank_off[MAXP], bank_size[MAXP];
static u8 bank_set[MAXP], bank_flags[MAXP];
static char names[MAXP][48];

static inline u32 be32(const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }
static inline u16 be16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static inline float bef(const u8 *p) { union { u32 i; float f; } u; u.i = be32(p); return u.f; }

int engine_load_index(u32 rom_off) {
    static u8 hdr[16] __attribute__((aligned(16)));
    static u8 tmp[60 * 64 + 16] __attribute__((aligned(16)));
    bank_rom = rom_off; nbank = 0;
    plat_rom_read(hdr, rom_off, 16);
    if (be32(hdr) != 0x4D444B32u) return 0;            /* "MDK2" */
    int n = (int)be32(hdr + 4);
    if (n > MAXP) n = MAXP;
    for (int base = 0; base < n; base += 64) {           /* read the index in chunks */
        int cnt = n - base < 64 ? n - base : 64;
        u32 o = 8 + (u32)base * 60, a = o & ~7u;
        plat_rom_read(tmp, rom_off + a, ((o - a) + (u32)cnt * 60 + 7) & ~7u);
        for (int i = 0; i < cnt; i++) {
            const u8 *e = tmp + (o - a) + i * 60;
            int k = base + i;
            bank_off[k] = be32(e); bank_size[k] = be32(e + 4); bank_set[k] = e[8]; bank_flags[k] = e[9];
            for (int c = 0; c < 47; c++) names[k][c] = (char)e[12 + c];
            names[k][47] = 0;
        }
    }
    nbank = n;
    return n;
}
int engine_count(void) { return nbank; }
const char *engine_name(int i) { return (i >= 0 && i < nbank) ? names[i] : "?"; }
int engine_set(int i) { return (i >= 0 && i < nbank) ? bank_set[i] : 0; }
int engine_flags(int i) { return (i >= 0 && i < nbank) ? bank_flags[i] : 0; }

/* ------------------------------------------------------------------ preset instances */
typedef struct {
    int idx, valid;
    float consts[MAXCONST];
    float mv[MAXV_MAIN];
    float sv[8][MAXV_SUB];
    u16 nv[9];
    const u8 *code[9][3];
    float qsnap[32];
    float base[9][V_NUM_BUILTIN];      /* preset values of the built-in variables, restored every frame (as MilkDrop does) */
    float tsnap[8][8];
    float mb[MB_SIZE];
    VMEnv env;
    int has_pp;
    float S[NV_MAX], T[NV_MAX];
    VMBatch pp_batch;                  /* per-pixel code runs batched over the mesh when possible */
    VMBatch wv_batch[4];               /* custom-wave per-point code, batched over the points */
    int pp_coarse;                     /* per-vertex code on every vertex (0), every other column (1), or every other column and row (2) */
    int mesh_frames; float mesh_ms;    /* running cost of compute_mesh, for the coarse-grid decision */
    float t_start;
    u8 blob[MAXBLOB] __attribute__((aligned(16)));
} Inst;

static Inst inst_pool[2];
#ifndef NOBATCH_DEF
#define NOBATCH_DEF 0
#endif
int g_no_batch = NOBATCH_DEF;                    /* debug: force the scalar VM */
static int res_level;               /* 0 = HIGH, 1 = MEDIUM, 2 = LOW */
long g_wdbg[6];      /* debug: tmem splits, seam splits, mip pieces, fit_window pieces, plain pieces, frames */
int g_batch_stat[2];
static Inst *cur, *old;
static float blend_p = 1.0f, blend_speed = 0.4f, blend_vis0, blend_vis1;   /* blend_p range where the blend shows */
static u8 blend_pat[NV_MAX];
static float g_time;
static int old_stale = 1;          /* outgoing preset's mesh must be recomputed (new blend / resolution change) */
static int g_frame;
static float g_fps = 30.0f;
static int fb_cur = 0;               /* index into g_fb_feedback written this frame */

static float *ctxvars(Inst *in, int c) { return c == 0 ? in->mv : in->sv[c - 1]; }

static HOT_MESH NOINLINE void run(Inst *in, int c, int which) {
    const u8 *code = in->code[c][which];
    if (!code || code[0] == OP_END) return;
    if (vm_run(code, ctxvars(in, c), &in->env)) g_eng_faults++;
}

static void set_audio_vars(float *v) {
    v[V_TIME] = g_time; v[V_FPS] = g_fps; v[V_FRAME] = (float)g_frame;
    v[V_BASS] = g_audio.bass; v[V_MID] = g_audio.mid; v[V_TREB] = g_audio.treb;
    v[V_BASS_ATT] = g_audio.bass_att; v[V_MID_ATT] = g_audio.mid_att; v[V_TREB_ATT] = g_audio.treb_att;
    v[V_MESHX] = GX; v[V_MESHY] = GY; v[V_PIXELSX] = RW; v[V_PIXELSY] = RH;
    v[V_ASPECTX] = 1.0f; v[V_ASPECTY] = 1.0f;
}

static NOINLINE int inst_load(Inst *in, int idx) {
    in->valid = 0;
    if (idx < 0 || idx >= nbank || bank_size[idx] > MAXBLOB) return 0;
    plat_rom_read(in->blob, bank_rom + bank_off[idx], (bank_size[idx] + 7) & ~7u);
    const u8 *p = in->blob;
    p += 48;
    p += 4;                                  /* flags */
    u32 nc = be32(p); p += 4;
    if (nc > MAXCONST) return 0;
    for (u32 i = 0; i < nc; i++) in->consts[i] = bef(p + 4 * i);
    p += 4 * nc;
    for (int c = 0; c < 9; c++) {
        u16 nv = be16(p), ni = be16(p + 2); p += 4;
        int maxv = c == 0 ? MAXV_MAIN : MAXV_SUB;
        if (nv > maxv || nv < V_NUM_BUILTIN) return 0;
        float *v = ctxvars(in, c);
        md_memset(v, 0, (size_t)nv * 4);
        const u8 *sl = p; p += 2 * ni; if (ni & 1) p += 2;
        for (int i = 0; i < ni; i++) { u16 k = be16(sl + 2 * i); if (k < nv) v[k] = bef(p + 4 * i); }
        p += 4 * ni;
        u16 len[3] = { be16(p), be16(p + 2), be16(p + 4) };
        p += 8;
        for (int k = 0; k < 3; k++) { in->code[c][k] = p; p += (len[k] + 3) & ~3u; }
        if (p > in->blob + MAXBLOB) return 0;
        in->nv[c] = nv;
    }
    in->idx = idx;
    in->env.consts = in->consts;
    in->env.mb = in->mb;
    md_memset(in->mb, 0, sizeof in->mb);
    in->has_pp = in->code[0][2][0] != OP_END;
    {   static const u16 inputs[14] = { V_ZOOM, V_ZOOMEXP, V_ROT, V_WARP, V_CX, V_CY, V_DX, V_DY, V_SX, V_SY, V_X, V_Y, V_RAD, V_ANG };
        in->pp_batch.ok = 0;
        if (in->has_pp && !g_no_batch) vm_batch_prepare(in->code[0][2], in->nv[0], inputs, 14, &in->pp_batch);
        if (in->has_pp) { g_batch_stat[in->pp_batch.ok]++; }
        static const u16 winputs[9] = { V_SAMPLE, V_VALUE1, V_VALUE2, V_X, V_Y, V_R, V_G, V_B, V_A };
        for (int w = 0; w < 4; w++) {
            in->wv_batch[w].ok = 0;
            if (!g_no_batch && in->code[1 + w][2][0] != OP_END) vm_batch_prepare(in->code[1 + w][2], in->nv[1 + w], winputs, 9, &in->wv_batch[w]);
        } }
#ifdef FORCE_COARSE
    in->pp_coarse = FORCE_COARSE;
#else
    in->pp_coarse = 0;
#endif
    in->mesh_frames = 0; in->mesh_ms = 0;
    in->t_start = g_time;
    /* MilkDrop resets the built-in variables (zoom, decay, wave_x, a shape's x, ...) to the preset's values
       before each frame's code runs; only q/t snapshots and the preset's own variables carry over */
    for (int c = 0; c < 9; c++) { const float *v = ctxvars(in, c); for (int i = 0; i < V_NUM_BUILTIN; i++) in->base[c][i] = v[i]; }
    /* init code: main, then waves/shapes with q copied in */
    float *mv = in->mv;
    set_audio_vars(mv);
    run(in, 0, 0);
    for (int i = 0; i < 32; i++) in->qsnap[i] = mv[V_Q1 + i];
    for (int c = 1; c < 9; c++) {
        float *v = in->sv[c - 1];
        for (int i = 0; i < 32; i++) v[V_Q1 + i] = mv[V_Q1 + i];
        set_audio_vars(v);
        run(in, c, 0);
        for (int i = 0; i < 8; i++) in->tsnap[c - 1][i] = v[V_T1 + i];
    }
    in->valid = 1;
    return 1;
}

/* ------------------------------------------------------------------ per-vertex warp */
static HOT_MESH NOINLINE void compute_mesh(Inst *in) {
    float *v = in->mv;
    float base[10] = { v[V_ZOOM], v[V_ZOOMEXP], v[V_ROT], v[V_WARP], v[V_CX], v[V_CY], v[V_DX], v[V_DY], v[V_SX], v[V_SY] };
    float wt = g_time * v[V_WARPANIMSPEED];
    float ws = v[V_WARPSCALE]; float wsi = (m_fabs(ws) > 0.001f) ? 1.0f / ws : 1.0f;
    float f0 = 11.68f + 4.0f * m_cos(wt * 1.413f + 10.0f), f1 = 8.77f + 3.0f * m_cos(wt * 1.113f + 7.0f);
    float f2 = 10.54f + 3.0f * m_cos(wt * 1.233f + 3.0f), f3 = 11.49f + 4.0f * m_cos(wt * 0.933f + 5.0f);
    const float asp = (float)RW / (float)RH;
    float zoom = base[0], zexp = base[1], rot = base[2], warp = base[3], cx = base[4], cy = base[5], dx = base[6], dy = base[7], sxx = base[8], syy = base[9];
    float cr = m_cos(rot), sr = m_sin(rot);
    int batched = in->has_pp && in->pp_batch.ok;
    static s16 sl[14];
    /* which columns / rows run the per-vertex code; the rest are interpolated afterwards */
    static u8 ev_col[MAX_GX + 1], ev_row[MAX_GY + 1];
    int coarse = in->has_pp ? in->pp_coarse : 0;
    for (int i = 0; i < NVX; i++) ev_col[i] = (u8)(coarse < 1 || !(i & 1) || i == NVX - 1);
    for (int j = 0; j < NVY; j++) ev_row[j] = (u8)(coarse < 2 || !(j & 1) || j == NVY - 1);
    if (batched) {
        /* x, y, rad, ang differ per vertex; every other variable starts as its per-frame value */
        const VMBatch *b = &in->pp_batch;
        static const u16 ids[14] = { V_ZOOM, V_ZOOMEXP, V_ROT, V_WARP, V_CX, V_CY, V_DX, V_DY, V_SX, V_SY, V_X, V_Y, V_RAD, V_ANG };
        static u8 varying[VM_MAX_LANES_VARS];
        for (int q = 0; q < b->nlane; q++) varying[q] = 0;
        for (int q = 0; q < 14; q++) { sl[q] = (s16)vm_batch_slot(b, ids[q]); if (q >= 10 && sl[q] >= 0) varying[sl[q]] = 1; }
        int kk = 0;
        for (int j = 0; j < NVY; j++) {
            if (!ev_row[j]) continue;
            float ny = ((float)(j * CELL_H) + 0.5f) / (float)RH;
            for (int i = 0; i < NVX; i++) {
                if (!ev_col[i]) continue;
                float nx = ((float)(i * CELL_W) + 0.5f) / (float)RW;
                float xm = nx * 2.0f - 1.0f, ym = 1.0f - ny * 2.0f;
                if (sl[10] >= 0) vm_lane[sl[10]][kk] = nx;
                if (sl[11] >= 0) vm_lane[sl[11]][kk] = ny;
                if (sl[12] >= 0) vm_lane[sl[12]][kk] = m_sqrt(xm * xm + ym * ym) * 0.70710678f;
                if (sl[13] >= 0) vm_lane[sl[13]][kk] = m_atan2(ym, xm);
                kk++;
            }
        }
        vm_run_batch(in->code[0][2], v, &in->env, b, kk, varying);
        /* like the scalar VM, leave the last vertex's values behind (per-frame code may read them) */
        for (int s = 0; s < b->nlane; s++) v[b->var[s]] = vm_lane[s][kk - 1];
    }
    int k = 0, lane = 0;
    for (int j = 0; j < NVY; j++) {
        float ny = ((float)(j * CELL_H) + 0.5f) / (float)RH;
        if (!ev_row[j]) { k += NVX; continue; }
        for (int i = 0; i < NVX; i++, k++) {
            if (!ev_col[i]) continue;
            float nx = ((float)(i * CELL_W) + 0.5f) / (float)RW;
            float xm = nx * 2.0f - 1.0f, ym = 1.0f - ny * 2.0f;          /* -1..1, y up */
            float rad = m_sqrt(xm * xm + ym * ym) * 0.70710678f;
            if (batched) {
                #define LV(q, dflt) (sl[q] >= 0 ? vm_lane[sl[q]][lane] : (dflt))
                zoom = LV(0, base[0]); zexp = LV(1, base[1]); rot = LV(2, base[2]); warp = LV(3, base[3]);
                cx = LV(4, base[4]); cy = LV(5, base[5]); dx = LV(6, base[6]); dy = LV(7, base[7]); sxx = LV(8, base[8]); syy = LV(9, base[9]);
                #undef LV
                if (sl[2] >= 0) { cr = m_cos(rot); sr = m_sin(rot); }
            } else if (in->has_pp) {
                v[V_ZOOM] = base[0]; v[V_ZOOMEXP] = base[1]; v[V_ROT] = base[2]; v[V_WARP] = base[3];
                v[V_CX] = base[4]; v[V_CY] = base[5]; v[V_DX] = base[6]; v[V_DY] = base[7]; v[V_SX] = base[8]; v[V_SY] = base[9];
                v[V_X] = nx; v[V_Y] = ny; v[V_RAD] = rad; v[V_ANG] = m_atan2(ym, xm);
                run(in, 0, 2);
                zoom = v[V_ZOOM]; zexp = v[V_ZOOMEXP]; rot = v[V_ROT]; warp = v[V_WARP]; cx = v[V_CX]; cy = v[V_CY];
                dx = v[V_DX]; dy = v[V_DY]; sxx = v[V_SX]; syy = v[V_SY];
                cr = m_cos(rot); sr = m_sin(rot);
            }
            float z2 = zoom;
            if (zexp != 1.0f) z2 = m_pow(zoom, m_pow(zexp, rad * 2.0f - 1.0f));
            if (m_fabs(z2) < 0.01f) z2 = 0.01f;
            float zi = 1.0f / z2;
            float u = xm * 0.5f * zi + 0.5f, w = -ym * 0.5f * zi + 0.5f;
            if (m_fabs(sxx) > 0.001f) u = (u - cx) / sxx + cx;
            if (m_fabs(syy) > 0.001f) w = (w - cy) / syy + cy;
            if (warp != 0.0f) {
                float a = warp * 0.0035f;
                u += a * m_sin(wt * 0.333f + wsi * (xm * f0 - ym * f3));
                w += a * m_cos(wt * 0.375f - wsi * (xm * f2 + ym * f1));
                u += a * m_cos(wt * 0.753f - wsi * (xm * f1 - ym * f2));
                w += a * m_sin(wt * 0.825f + wsi * (xm * f0 + ym * f3));
            }
            float du = (u - cx) * asp, dv = w - cy;
            u = (du * cr - dv * sr) / asp + cx;
            w = du * sr + dv * cr + cy;
            u -= dx; w -= dy;
            in->S[k] = u * (float)RW - 0.5f;
            in->T[k] = w * (float)RH - 0.5f;
            lane++;
        }
    }
    if (coarse) {                     /* fill the skipped vertices: columns, then whole rows */
        float *S = in->S, *T = in->T;
        for (int j = 0; j < NVY; j++) {
            if (!ev_row[j]) continue;
            for (int i = 1; i < NVX - 1; i++) if (!ev_col[i]) { int q = j * NVX + i; S[q] = 0.5f * (S[q - 1] + S[q + 1]); T[q] = 0.5f * (T[q - 1] + T[q + 1]); }
        }
        for (int j = 1; j < NVY - 1; j++) if (!ev_row[j]) {
            int q = j * NVX;
            for (int i = 0; i < NVX; i++) { S[q + i] = 0.5f * (S[q + i - NVX] + S[q + i + NVX]); T[q + i] = 0.5f * (T[q + i - NVX] + T[q + i + NVX]); }
        }
    }
    v[V_ZOOM] = base[0]; v[V_ZOOMEXP] = base[1]; v[V_ROT] = base[2]; v[V_WARP] = base[3];
    v[V_CX] = base[4]; v[V_CY] = base[5]; v[V_DX] = base[6]; v[V_DY] = base[7]; v[V_SX] = base[8]; v[V_SY] = base[9];
}

/* ------------------------------------------------------------------ warp pass */
static int warp_wrap, warp_pieces, warp_budget = 900;
static int hint_n, hint_box[3][4];       /* source windows of the next cells in the row (load-ahead) */
/* floor for values known to be within +-4096 (no float->int traps, no slow generic path) */
static inline int ffloor(float x) { return (int)(x + 4096.0f) - 4096; }
/* mip chain of the previous frame for heavily minified cells: L1 160x120 .. L4 20x15 */
#define NMIP 4
static int mip_w[NMIP + 1], mip_h[NMIP + 1];
static u32 mip_phys[NMIP + 1];
static int mips_ready, mips_wanted;
static void gen_mips(u32 src) {
    u32 off = plat_scratch_phys();
    mip_phys[0] = src; mip_w[0] = RW; mip_h[0] = RH;
    for (int L = 1; L <= NMIP; L++) { mip_w[L] = (mip_w[L - 1] + 1) >> 1; mip_h[L] = (mip_h[L - 1] + 1) >> 1; }
    for (int L = 1; L <= NMIP; L++) { mip_phys[L] = off; off += (u32)(mip_w[L] * mip_h[L] * 4 + 63) & ~63u; }
    rdp_sync_pipe();
    rdp_other_modes(OM_HI_1CYC | OM_HI_BILERP | OM_HI_NODITHER, OM_LO_NONE);
    rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_TEX0, AC_ZERO, AC_ZERO, AC_ZERO, AC_ONE);
    for (int L = 1; L <= NMIP; L++) {
        int W = mip_w[L], H = mip_h[L];
        rdp_sync_pipe();
        rdp_color_image32w(mip_phys[L], W);
        rdp_scissor(0, 0, W, H);
        for (int y = 0; y < H; y += 15) for (int x = 0; x < W; x += 15) {
            int x1 = x + 15 > W ? W : x + 15, y1 = y + 15 > H ? H : y + 15;
            int sw = mip_w[L - 1], shh = mip_h[L - 1];
            int sl = 2 * x, tl = 2 * y, sh = clampi(2 * x1, 0, sw - 1), th = clampi(2 * y1, 0, shh - 1);
            rdp_load_tile32w(mip_phys[L - 1], sw, sl, tl, sh, th);
            rdp_texrect(x, y, x1, y1, 2.0f * (float)x + 0.5f, 2.0f * (float)y + 0.5f, 2.0f, 2.0f);
        }
    }
    rdp_sync_pipe();
    mips_ready = 1;
}
/* wrap mip: the previous frame shrunk to 32x32, a size the RDP can wrap by itself (tile mask).
   Zoomed-out cells under texture wrap would otherwise be cut at every seam and sample the mip
   chain piece by piece; with it they draw in one piece each from one shared texture load. */
#ifndef WRAPMIP
#define WRAPMIP 1
#endif
#define WM_LG 5
#ifndef WM_THR
#define WM_THR 1.0f
#endif
#define WM_N (1 << WM_LG)
static u32 wm_phys; static int wm_ready, wm_wanted;
static int wm_n; static float wm_cell[MAX_GX * MAX_GY][12];
static void gen_wrapmip(void) {
    int L = 1;
    while (L < NMIP && mip_w[L + 1] >= WM_N && mip_h[L + 1] >= 24) L++;
    int mw = mip_w[L], mh = mip_h[L];
    wm_phys = mip_phys[NMIP] + ((u32)(mip_w[NMIP] * mip_h[NMIP] * 4 + 63) & ~63u);
    float fx = (float)mw / (float)WM_N, fy = (float)mh / (float)WM_N;
    rdp_sync_pipe();
    rdp_color_image32w(wm_phys, WM_N);
    rdp_scissor(0, 0, WM_N, WM_N);
    for (int y = 0; y < WM_N; y += 8) for (int x = 0; x < WM_N; x += 16) {
        float s0 = ((float)x + 0.5f) * fx - 0.5f, t0 = ((float)y + 0.5f) * fy - 0.5f;
        int sl = clampi(ffloor(s0), 0, mw - 1), sh = clampi(ffloor(s0 + 16.0f * fx) + 1, 0, mw - 1);
        int tl = clampi(ffloor(t0), 0, mh - 1), th = clampi(ffloor(t0 + 8.0f * fy) + 1, 0, mh - 1);
        rdp_load_tile32w(mip_phys[L], mw, sl, tl, sh, th);
        rdp_texrect(x, y, x + 16, y + 8, s0, t0, fx, fy);
    }
    rdp_invalidate_tmem();
    rdp_sync_pipe();
    wm_ready = 1;
}
#define WARP_PIECE_BUDGET warp_budget
/* shrink a too-big source window around its centre so it fits TMEM (one step, no loop) */
static int fw_w = 320, fw_h = 240;           /* bounds of the image being sampled */
static void fit_window(int *sl, int *tl, int *sh, int *th) {
    int w = *sh - *sl + 1, h = *th - *tl + 1;
    if (rdp_tmem_fits32(w, h)) return;
    int nw = w > 40 ? 40 : w;
    int line = (nw * 2 + 7) >> 3;
    int nh = 2048 / (line * 8); if (nh > h) nh = h;
    if (nh < 8 && w > 8) { nw = 24; line = (nw * 2 + 7) >> 3; nh = 2048 / (line * 8); if (nh > h) nh = h; }
    int cs = (*sl + *sh) >> 1, ct = (*tl + *th) >> 1;
    if (nw > fw_w) nw = fw_w;
    if (nh > fw_h) nh = fw_h;
    *sl = clampi(cs - nw / 2, 0, fw_w - nw); *sh = *sl + nw - 1;
    *tl = clampi(ct - nh / 2, 0, fw_h - nh); *th = *tl + nh - 1;
}
/* corners: 00 = top-left, 10 = top-right, 01 = bottom-left, 11 = bottom-right */
static HOT_WARP NOINLINE void warp_cell(u32 src, float x0, float y0, float x1, float y1,
                      float s00, float t00, float s10, float t10, float s01, float t01, float s11, float t11, int depth) {
    float mins = minf(minf(s00, s10), minf(s01, s11)), maxs = maxf(maxf(s00, s10), maxf(s01, s11));
    float mint = minf(minf(t00, t10), minf(t01, t11)), maxt = maxf(maxf(t00, t10), maxf(t01, t11));
    int split = 0;                         /* 1 = cut vertically (x), 2 = cut horizontally (y) */
    if (WRAPMIP && warp_wrap && depth == 0 &&
        maxf((maxs - mins) * (float)WM_N / (float)RW, (maxt - mint) * (float)WM_N / (float)RH) >= WM_THR * (x1 - x0 > y1 - y0 ? x1 - x0 : y1 - y0)) {
        /* footprint of at least ~0.6 wrap-mip texels per pixel: draw it from the wrap mip later */
        wm_wanted++;                      /* (keeps it generated next frame) */
        if (wm_ready) {
            float *c = wm_cell[wm_n++];
            const float ks = (float)WM_N / (float)RW, kt = (float)WM_N / (float)RH, os = 0.5f * ks - 0.5f, ot = 0.5f * kt - 0.5f;
            c[0] = x0; c[1] = y0; c[2] = x1; c[3] = y1;
            c[4] = s00 * ks + os; c[5] = t00 * kt + ot; c[6] = s10 * ks + os; c[7] = t10 * kt + ot;
            c[8] = s01 * ks + os; c[9] = t01 * kt + ot; c[10] = s11 * ks + os; c[11] = t11 * kt + ot;
            warp_pieces++;
            return;
        }
    }
    if (warp_wrap) {
        /* texture wrap: move whole cells back into the image; cut cells that straddle a seam */
        const float W = (float)RW, H = (float)RH;
        float ds = 0, dt = 0;
        while (maxs + ds < 0.0f) ds += W;
        while (mins + ds >= W) ds -= W;
        while (maxt + dt < 0.0f) dt += H;
        while (mint + dt >= H) dt -= H;
        int ss = (mins + ds < 0.0f) || (maxs + ds > W), st = (mint + dt < 0.0f) || (maxt + dt > H);
        if (ss && depth < 4 && warp_pieces < WARP_PIECE_BUDGET) { split = (m_fabs(s10 - s00) + m_fabs(s11 - s01) >= m_fabs(s01 - s00) + m_fabs(s11 - s10)) ? 1 : 2; g_wdbg[1]++; }
        else if (st && depth < 4 && warp_pieces < WARP_PIECE_BUDGET) split = (m_fabs(t01 - t00) + m_fabs(t11 - t10) >= m_fabs(t10 - t00) + m_fabs(t11 - t01)) ? 2 : 1;
        if (!split) {
            if (ss || st) {           /* smallest piece: shift so its centre is inside, clamp the rest */
                float cs = (mins + maxs) * 0.5f + ds, ct = (mint + maxt) * 0.5f + dt;
                if (cs < 0.0f) ds += W; else if (cs >= W) ds -= W;
                if (ct < 0.0f) dt += H; else if (ct >= H) dt -= H;
            }
            if (ds != 0.0f || dt != 0.0f) {
                s00 += ds; s10 += ds; s01 += ds; s11 += ds; mins += ds; maxs += ds;
                t00 += dt; t10 += dt; t01 += dt; t11 += dt; mint += dt; maxt += dt;
            }
            s00 = clampf(s00, 0, W); s10 = clampf(s10, 0, W); s01 = clampf(s01, 0, W); s11 = clampf(s11, 0, W);
            t00 = clampf(t00, 0, H); t10 = clampf(t10, 0, H); t01 = clampf(t01, 0, H); t11 = clampf(t11, 0, H);
            mins = clampf(mins, 0, W); maxs = clampf(maxs, 0, W); mint = clampf(mint, 0, H); maxt = clampf(maxt, 0, H);
        }
    }
    int sl = 0, sh = 0, tl = 0, th = 0;
    if (!split) {
        sl = clampi(ffloor(mins), 0, RW - 1); sh = clampi(ffloor(maxs) + 1, 0, RW - 1);
        tl = clampi(ffloor(mint), 0, RH - 1); th = clampi(ffloor(maxt) + 1, 0, RH - 1);
        /* below HIGH, a cell that is still too big after one cut samples the mip chain instead of
           being cut into many small pieces (CPU work and texture loads both grow with the pieces) */
        int maxd = (WARP_MIPCUT && res_level > 0 && mips_ready) ? 1 : 6;
        if (!rdp_tmem_fits32(sh - sl + 1, th - tl + 1) && depth < maxd && warp_pieces < WARP_PIECE_BUDGET &&
            (sh - sl + 1) * (th - tl + 1) <= 16 * 1024)          /* hopeless minification: don't split */
            { split = (sh - sl) >= (th - tl) ? 1 : 2; g_wdbg[0]++; }    /* cut the wider source axis */
    }
    if (split == 2 && y1 - y0 < 2.4f) split = (x1 - x0 >= 2.4f) ? 1 : 0;   /* keep y on the 1/4 pixel grid */
    if (split == 1 && x1 - x0 < 1.0f) split = 0;
    if (!split && (sh | th) == 0) {          /* came from a seam split that ran out of depth: compute the window */
        sl = clampi(ffloor(mins), 0, RW - 1); sh = clampi(ffloor(maxs) + 1, 0, RW - 1);
        tl = clampi(ffloor(mint), 0, RH - 1); th = clampi(ffloor(maxt) + 1, 0, RH - 1);
    }
    if (split == 1) {          /* vertical cut (again, if the guard changed it) */
        float xm = (x0 + x1) * 0.5f;
        float sa = (s00 + s10) * 0.5f, ta = (t00 + t10) * 0.5f, sb = (s01 + s11) * 0.5f, tb = (t01 + t11) * 0.5f;
        warp_cell(src, x0, y0, xm, y1, s00, t00, sa, ta, s01, t01, sb, tb, depth + 1);
        warp_cell(src, xm, y0, x1, y1, sa, ta, s10, t10, sb, tb, s11, t11, depth + 1);
        return;
    }
    if (split == 2) {          /* horizontal cut: top / bottom halves */
        float ym = (y0 + y1) * 0.5f;
        float sa = (s00 + s01) * 0.5f, ta = (t00 + t01) * 0.5f, sb = (s10 + s11) * 0.5f, tb = (t10 + t11) * 0.5f;
        warp_cell(src, x0, y0, x1, ym, s00, t00, s10, t10, sa, ta, sb, tb, depth + 1);
        warp_cell(src, x0, ym, x1, y1, sa, ta, sb, tb, s01, t01, s11, t11, depth + 1);
        return;
    }
    if (!rdp_tmem_fits32(sh - sl + 1, th - tl + 1)) {
        mips_wanted = 1;
        if (mips_ready) {                     /* sample a downscaled copy instead */
            for (int L = 1; L <= NMIP; L++) {
                float k = 1.0f / (float)(1 << L), o = 0.5f * k - 0.5f;
                int ml = clampi(ffloor(mins * k + o), 0, mip_w[L] - 1), mh = clampi(ffloor(maxs * k + o) + 1, 0, mip_w[L] - 1);
                int nl = clampi(ffloor(mint * k + o), 0, mip_h[L] - 1), nh = clampi(ffloor(maxt * k + o) + 1, 0, mip_h[L] - 1);
                if (rdp_tmem_fits32(mh - ml + 1, nh - nl + 1) || L == NMIP) {
                    fw_w = mip_w[L]; fw_h = mip_h[L]; fit_window(&ml, &nl, &mh, &nh);
                    warp_pieces++; g_wdbg[2]++;
                    rdp_load_tile32w(mip_phys[L], mip_w[L], ml, nl, mh, nh);
                    #define MS(v, lim) clampf((v) * k + o, 0.0f, (float)(lim))
                    rdp_cell_tex(x0, y0, x1, y1, MS(s00, mip_w[L] - 1), MS(t00, mip_h[L] - 1), MS(s10, mip_w[L] - 1), MS(t10, mip_h[L] - 1),
                                 MS(s01, mip_w[L] - 1), MS(t01, mip_h[L] - 1), MS(s11, mip_w[L] - 1), MS(t11, mip_h[L] - 1));
                    #undef MS
                    g_eng_loads++; g_eng_tris += 2;
                    return;
                }
            }
        }
    }
    if (!rdp_tmem_fits32(sh - sl + 1, th - tl + 1)) g_wdbg[3]++; else g_wdbg[4]++;
    fw_w = RW; fw_h = RH; fit_window(&sl, &tl, &sh, &th);           /* still too big: sample a window around the centre */
    warp_pieces++;
    if (LOADAHEAD && depth == 0) {                     /* grow the load to cover the next cells while it fits TMEM */
        for (int h = 0; h < hint_n; h++) {
            int a = sl < hint_box[h][0] ? sl : hint_box[h][0], b = tl < hint_box[h][1] ? tl : hint_box[h][1];
            int c = sh > hint_box[h][2] ? sh : hint_box[h][2], d = th > hint_box[h][3] ? th : hint_box[h][3];
            if (!rdp_tmem_fits32(c - a + 1, d - b + 1)) break;
            sl = a; tl = b; sh = c; th = d;
        }
    }
    rdp_load_tile32w(src, RW, sl, tl, sh, th);
    g_eng_loads++;
    rdp_cell_tex(x0, y0, x1, y1, s00, t00, s10, t10, s01, t01, s11, t11);
    g_eng_tris += 2;
}

static float FS[NV_MAX], FT[NV_MAX];
/* During a blend where the two presets disagree on texture wrap, each cell keeps the outgoing
   preset's wrap until its own mesh is half way to the new one (FW = that blend weight). */
static float FW[NV_MAX];
static int wrap_old_v, wrap_new_v, wrap_blend;
static NOINLINE void warp_pass(u32 src, u32 dst, float decay) {
    g_wdbg[5]++;
    mips_ready = 0; wm_ready = 0; wm_n = 0;
    if (wm_wanted < 8) wm_wanted = 0;     /* only worth building when enough cells use it */
    if (mips_wanted || wm_wanted) gen_mips(src);
    if (wm_wanted) gen_wrapmip();
    mips_wanted = 0; wm_wanted = 0;
    rdp_sync_pipe();
    rdp_color_image32w(dst, RW);
    rdp_scissor(0, 0, RW, RH);
    rdp_other_modes(OM_HI_1CYC | OM_HI_BILERP | OM_HI_NODITHER, OM_LO_NONE);
    if (decay > 1.0004f) {          /* exact copy: only the calibration screen asks for this */
        rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_TEX0, AC_ZERO, AC_ZERO, AC_ZERO, AC_ONE);
    } else {
        /* decay 1.0 still loses ~1 level per frame, as 8-bit fixed-function hardware did (presets rely on it) */
        int d8 = clampi(f2i(decay * 256.0f), 0, 255);
        rdp_prim(((u32)d8 << 24) | ((u32)d8 << 16) | ((u32)d8 << 8) | 0xFF);
        rdp_env(0x01010100u);              /* fade floor: dim pixels reach black */
        rdp_combine(CC_TEX0, CC_ENV, CC_PRIM, CC_ADD_ZERO, AC_ZERO, AC_ZERO, AC_ZERO, AC_ONE);
    }
    for (int k = 0; k < NV; k++) {
        /* snap to the RDP's 1/32 texel grid so an identity warp is exact (no blur/drift) */
        /* snap to the 1/32 grid (offset keeps the int cast on positive values) */
        int wr = wrap_blend ? (FW[k] >= 0.5f ? wrap_new_v : wrap_old_v) : warp_wrap;
        float lo_s = wr ? -4.0f * RW : 0.0f, hi_s = wr ? 5.0f * RW : (float)RW;
        float lo_t = wr ? -4.0f * RH : 0.0f, hi_t = wr ? 5.0f * RH : (float)RH;
        FS[k] = (float)(int)((clampf(FS[k] + g_bias_s, lo_s, hi_s) + 2048.0f) * 32.0f + 0.5f) * (1.0f / 32.0f) - 2048.0f;
        FT[k] = (float)(int)((clampf(FT[k] + g_bias_t, lo_t, hi_t) + 2048.0f) * 32.0f + 0.5f) * (1.0f / 32.0f) - 2048.0f;
    }
    for (int j = 0; j < GY; j++) for (int i = 0; i < GX; i++) {
        int k = j * NVX + i;
        hint_n = 0;
        for (int h = 1; h <= 3 && i + h < GX; h++) {   /* only plain in-range neighbours can share a load */
            int q = k + h;
            float a = minf(minf(FS[q], FS[q + 1]), minf(FS[q + NVX], FS[q + NVX + 1])), b = maxf(maxf(FS[q], FS[q + 1]), maxf(FS[q + NVX], FS[q + NVX + 1]));
            float c = minf(minf(FT[q], FT[q + 1]), minf(FT[q + NVX], FT[q + NVX + 1])), d = maxf(maxf(FT[q], FT[q + 1]), maxf(FT[q + NVX], FT[q + NVX + 1]));
            if (a < 0.0f || c < 0.0f || b > (float)RW || d > (float)RH) break;
            hint_box[hint_n][0] = clampi(ffloor(a), 0, RW - 1); hint_box[hint_n][1] = clampi(ffloor(c), 0, RH - 1);
            hint_box[hint_n][2] = clampi(ffloor(b) + 1, 0, RW - 1); hint_box[hint_n][3] = clampi(ffloor(d) + 1, 0, RH - 1);
            hint_n++;
        }
        if (wrap_blend) warp_wrap = (FW[k] + FW[k + 1] + FW[k + NVX] + FW[k + NVX + 1]) >= 2.0f ? wrap_new_v : wrap_old_v;
        warp_cell(src, (float)(i * CELL_W), (float)(j * CELL_H), (float)((i + 1) * CELL_W), (float)((j + 1) * CELL_H),
                  FS[k], FT[k], FS[k + 1], FT[k + 1], FS[k + NVX], FT[k + NVX], FS[k + NVX + 1], FT[k + NVX + 1], 0);
    }
    if (wm_n) {                       /* the deferred zoomed-out cells: one load, one piece each */
        rdp_load_wrap32(wm_phys, WM_LG, WM_LG);
        for (int q = 0; q < wm_n; q++) {
            const float *c = wm_cell[q];
            rdp_cell_tex(c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11]);
        }
        g_wdbg[2] += wm_n; g_eng_loads++; g_eng_tris += 2 * wm_n;
        rdp_invalidate_tmem();
    }
}

/* ------------------------------------------------------------------ 2D primitives (alpha blended) */
static int prim_mode;
static u32 tex_src;                  /* previous frame, sampled by textured shapes */
static int tex_budget;
static void begin_shapes(void) {
    if (prim_mode == 1) return;
    rdp_sync_pipe();
    rdp_other_modes(OM_HI_1CYC | OM_HI_NODITHER, OM_LO_BLEND);
    rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_SHADE, AC_ZERO, AC_ZERO, AC_ZERO, CC_SHADE);
    prim_mode = 1;
}
static void begin_prim_rects(void) {            /* flat rectangles coloured by PRIM (dots) */
    if (prim_mode == 3) return;
    rdp_sync_pipe();
    rdp_other_modes(OM_HI_1CYC | OM_HI_NODITHER, OM_LO_BLEND);
    rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_PRIM, AC_ZERO, AC_ZERO, AC_ZERO, CC_PRIM);
    prim_mode = 3;
}
typedef struct { float r, g, b, a; } C4;
static inline void vset(RVtx *v, float x, float y, C4 c) {
    v->x = x; v->y = y; v->r = clampf(c.r, 0, 1) * 255.0f; v->g = clampf(c.g, 0, 1) * 255.0f;
    v->b = clampf(c.b, 0, 1) * 255.0f; v->a = clampf(c.a, 0, 1) * 255.0f; v->s = v->t = 0;
}
static inline float sx_(float x) { return clampf(x, -64.0f, RW + 64.0f); }
static inline float sy_(float y) { return clampf(y, -64.0f, RH + 64.0f); }
static HOT_SHAPE NOINLINE void quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, C4 c0, C4 c1) {
    RVtx a, b, c, d;
    vset(&a, sx_(x0), sy_(y0), c0); vset(&b, sx_(x1), sy_(y1), c1); vset(&c, sx_(x2), sy_(y2), c1); vset(&d, sx_(x3), sy_(y3), c0);
    rdp_tri(&a, &b, &c, TRI_SHADE); rdp_tri(&a, &c, &d, TRI_SHADE);
    g_eng_tris += 2;
}
static HOT_SHAPE NOINLINE void line(float x0, float y0, float x1, float y1, float w, C4 c0, C4 c1) {
    if (USE_TRAP && c0.r == c1.r && c0.g == c1.g && c0.b == c1.b && c0.a == c1.a) {
        /* flat colour: a single parallelogram with horizontal ends */
        x0 = sx_(x0); y0 = sy_(y0); x1 = sx_(x1); y1 = sy_(y1);
        if (y1 < y0) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
        float dx = x1 - x0, dy = y1 - y0, adx = dx < 0 ? -dx : dx;
        float l = m_sqrt(dx * dx + dy * dy);
        if (l < 0.01f) { dx = 1; adx = 1; l = 1; }
        float yt, H, W, xl, sl, wv = w * l / adx;
        if (dy * 2.0f >= adx && dy > 0.0f) {      /* steep: sides parallel to the line, ends overshoot <= w */
            W = w * l / dy; yt = y0; H = dy; xl = x0 - W * 0.5f; sl = dx / H;
        } else if (dy <= 0.5f * wv) {             /* nearly flat: a sheared box */
            yt = y0 - wv * 0.5f; H = dy + wv; W = adx * wv / H + 0.5f;
            if (dx >= 0) { xl = x0 - 0.25f; sl = (x1 + 0.25f - W - xl) / H; }
            else { xl = x0 + 0.25f - W; sl = (x1 - 0.25f - xl) / H; }
        } else goto general;                      /* in between: two triangles */
        rdp_trap(yt, yt + H, xl, W, sl, clampf(c0.r, 0, 1) * 255.0f, clampf(c0.g, 0, 1) * 255.0f,
                 clampf(c0.b, 0, 1) * 255.0f, clampf(c0.a, 0, 1) * 255.0f);
        g_eng_tris += 1;
        return;
    }
general:;
    float dx = x1 - x0, dy = y1 - y0, l = m_sqrt(dx * dx + dy * dy);
    if (l < 0.01f) { dx = 1; dy = 0; l = 1; }
    float nx = -dy / l * w * 0.5f, ny = dx / l * w * 0.5f;
    quad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c0, c1);
}
static HOT_SHAPE NOINLINE void dot(float x, float y, float r, C4 c) { quad(x - r, y - r, x + r, y - r, x + r, y + r, x - r, y + r, c, c); }
static void rect(float x0, float y0, float x1, float y1, C4 c) { if (x1 > x0 && y1 > y0) quad(x0, y0, x1, y0, x1, y1, x0, y1, c, c); }

/* normalized (0..1, y up) -> pixels */
#define PX(x) ((x) * (float)RW)
#define PY(y) ((1.0f - (y)) * (float)RH)

static HOT_SHAPE NOINLINE void draw_strip(const float *xs, const float *ys, const C4 *cs, int n, int dots, int thick, int closed) {
    begin_shapes();
    float rs = maxf((float)RW / 320.0f, 0.7f);
    float w = (thick ? 2.6f : 1.4f) * rs;
    if (dots) {
        /* dots as small flat rectangles: far cheaper than two shaded triangles each */
        begin_prim_rects();
        float r = (thick ? 1.5f : 1.0f) * rs;
        for (int i = 0; i < n; i++) {
            float x = PX(xs[i]), y = PY(ys[i]);
            int x0 = f2i(clampf(x - r + 0.5f, 0.0f, (float)RW)), x1 = f2i(clampf(x + r + 0.5f, 0.0f, (float)RW));
            int y0 = f2i(clampf(y - r + 0.5f, 0.0f, (float)RH)), y1 = f2i(clampf(y + r + 0.5f, 0.0f, (float)RH));
            if (x1 <= x0 || y1 <= y0) continue;
            C4 c = cs[i];
            if (c.a < 0.004f) continue;
            u32 rgba = ((u32)clampi(f2i(c.r * 255.0f), 0, 255) << 24) | ((u32)clampi(f2i(c.g * 255.0f), 0, 255) << 16) |
                       ((u32)clampi(f2i(c.b * 255.0f), 0, 255) << 8) | (u32)clampi(f2i(c.a * 255.0f), 0, 255);
            rdp_prim(rgba);
            rdp_fill_rect(x0, y0, x1, y1);              /* 1-cycle: [x0,x1) */
            g_eng_tris++;
        }
        return;
    }
    for (int i = 0; i + 1 < n; i++) line(PX(xs[i]), PY(ys[i]), PX(xs[i + 1]), PY(ys[i + 1]), w, cs[i], cs[i + 1]);
    if (closed && n > 2) line(PX(xs[n - 1]), PY(ys[n - 1]), PX(xs[0]), PY(ys[0]), w, cs[n - 1], cs[0]);
}

/* ------------------------------------------------------------------ main waveform (8 MilkDrop modes) */
/* draw_main_wave() is an altered C port of CPlugin::DrawWave() from MilkDrop 1.04b (milkdropfs.cpp),
   and the blend rules for invert/brighten/darken/wrap/echo orientation in engine_frame() follow the
   same file. Those parts are derived from code under this licence (see THIRD_PARTY_NOTICES.txt):

     Copyright (C) 1999-2002 Nullsoft, Inc.

     This source code is provided 'as-is', without any express or implied
     warranty.  In no event will the authors be held liable for any damages
     arising from the use of this source code or the software it produces.

     Permission is granted to anyone to use this source code for any purpose,
     including commercial applications, and to alter it and redistribute it
     freely, subject to the following restrictions:

     1. The origin of this source code must not be misrepresented; you must not
        claim that you wrote the original source code.  If you use this source code
        in a product, an acknowledgment in the product documentation would be
        appreciated but is not required.
     2. Altered source versions must be plainly marked as such, and must not be
        misrepresented as being the original source code.
     3. This notice may not be removed or altered from any source distribution.

   Altered for MilkDrop64: rewritten in C for the N64 (no Direct3D), 100 points instead of 480,
   alpha factors rescaled for the point count, output converted to this engine's 0..1 coordinates. */
static float wx[WAVE_MAX_PTS + 2], wy[WAVE_MAX_PTS + 2];
static C4 wc[WAVE_MAX_PTS + 2];

static NOINLINE void draw_main_wave(Inst *in, float fade) {
    /* The eight MilkDrop 1.04 waveform modes, following its DrawWave(): coordinates are worked out in
       its -1..1 space and converted at the end. 100 points instead of 480; the modes MilkDrop draws
       with many faint points (2, 3, 5) get their alpha scaled up to match. */
    float *v = in->mv;
    float a = v[V_WAVE_A] * fade;
    int mode = f2i(v[V_WAVE_MODE]) & 7;
    float my = v[V_WAVE_MYSTERY];
    float posx = v[V_WAVE_X] * 2.0f - 1.0f, posy = v[V_WAVE_Y] * 2.0f - 1.0f;
    const int n = 100, NS = n + 12;
    float fL[112], fR[112];
    {   /* MilkDrop smooths the raw samples with f[i] = f[i]*(1-s) + f[i-1]*s and scales by fWaveScale */
        float s = clampf(v[V_WAVE_SMOOTHING], 0.0f, 0.98f), s4 = s * s; s4 *= s4;     /* 4 raw samples per point */
        float ws = v[V_WAVE_SCALE], pl = g_audio.wave[0][0], pr = g_audio.wave[1][0];
        for (int i = 0; i < NS; i++) {
            int k = (i * 4) & (WAVE_N - 1);
            pl = pl * s4 + g_audio.wave[0][k] * (1.0f - s4); pr = pr * s4 + g_audio.wave[1][k] * (1.0f - s4);
            fL[i] = pl * ws; fR[i] = pr * ws;
        }
    }
    switch (mode) {
    case 1: a *= 1.25f; break;
    case 2: case 5: a *= 0.43f; break;
    case 3: a = 0.94f * g_audio.treb * g_audio.treb * fade; break;
    default: break;
    }
    if (v[V_MODWAVEALPHABYVOLUME] > 0.5f) {
        float s0 = v[V_MODWAVEALPHASTART], e0 = v[V_MODWAVEALPHAEND];
        a *= (e0 - s0) != 0.0f ? (g_audio.vol - s0) / (e0 - s0) : 1.0f;
    }
    a = clampf(a, 0, 1);
    if (a < 0.004f) return;
    C4 col = { clampf(v[V_WAVE_R], 0, 1), clampf(v[V_WAVE_G], 0, 1), clampf(v[V_WAVE_B], 0, 1), a };
    if (v[V_WAVE_BRIGHTEN] > 0.5f) {
        float m = maxf(col.r, maxf(col.g, col.b));
        if (m > 0.01f) { col.r /= m; col.g /= m; col.b /= m; }
    }
    if (v[V_WAVE_ADDITIVE] > 0.5f) col.a = clampf(col.a * 1.4f, 0, 1);
    int cnt = n, brk = -1, closed = 0, dots = v[V_WAVE_USEDOTS] > 0.5f, thick = v[V_WAVE_THICK] > 0.5f;
    const float AS = 0.75f;
    switch (mode) {
    case 0:                           /* circle, radius from the right channel */
        for (int i = 0; i < n; i++) {
            float rad = 0.5f + 0.4f * fR[i + 6] + my;
            float ang = (float)i * (6.28f / (float)(n - 1)) + g_time * 0.2f;
            if (i < n / 10) {         /* blend the seam */
                float mx = (float)i / ((float)n * 0.1f); mx = 0.5f - 0.5f * m_cos(mx * 3.1416f);
                float rad2 = 0.5f + 0.4f * fR[(i + n / 10 + 6) % NS] + my;
                rad = rad2 * (1.0f - mx) + rad * mx;
            }
            wx[i] = rad * m_cos(ang) * AS + posx; wy[i] = rad * m_sin(ang) + posy;
        }
        closed = 1; break;
    case 1:                           /* xy spiral */
        for (int i = 0; i < n; i++) {
            float rad = 0.53f + 0.43f * fR[i] + my, ang = fL[i + 8] * 1.57f + g_time * 2.3f;
            wx[i] = rad * m_cos(ang) * AS + posx; wy[i] = rad * m_sin(ang) + posy;
        } break;
    case 2: case 3:                   /* centred scatter */
        for (int i = 0; i < n; i++) { wx[i] = fR[i] * AS + posx; wy[i] = fL[i + 8] + posy; }
        break;
    case 4: {                         /* horizontal, smoothed with momentum */
        float w1 = 0.45f + 0.5f * (my * 0.5f + 0.5f), w2 = 1.0f - w1;
        for (int i = 0; i < n; i++) {
            wx[i] = -1.0f + 2.0f * ((float)i / (float)n) + posx + fR[i + 6] * 0.44f;
            wy[i] = fL[i] * 0.47f + posy;
            if (i > 1) { wx[i] = wx[i] * w2 + w1 * (wx[i - 1] * 2.0f - wx[i - 2]); wy[i] = wy[i] * w2 + w1 * (wy[i - 1] * 2.0f - wy[i - 2]); }
        } } break;
    case 5: {                         /* explosive hash */
        float c = m_cos(g_time * 0.3f), sn = m_sin(g_time * 0.3f);
        for (int i = 0; i < n; i++) {
            float x0 = fR[i] * fL[i + 8] + fL[i] * fR[i + 8], y0 = fR[i] * fR[i] - fL[i + 8] * fL[i + 8];
            wx[i] = (x0 * c - y0 * sn) * AS + posx; wy[i] = (x0 * sn + y0 * c) + posy;
        } } break;
    default: {                        /* 6: line at an angle, 7: two lines (separation from wave_y) */
        float ang = 1.57f * my, dx = m_cos(ang), dy = m_sin(ang);
        float ex[2], ey[2];
        ex[0] = posx * m_cos(ang + 1.57f) - dx * 3.0f; ey[0] = posx * m_sin(ang + 1.57f) - dy * 3.0f;
        ex[1] = posx * m_cos(ang + 1.57f) + dx * 3.0f; ey[1] = posx * m_sin(ang + 1.57f) + dy * 3.0f;
        for (int i = 0; i < 2; i++) for (int j = 0; j < 4; j++) {   /* clip the line to the screen */
            float t = 0; int clip = 0;
            if (j == 0 && ex[i] > 1.1f)  { t = (1.1f - ex[1 - i]) / (ex[i] - ex[1 - i]); clip = 1; }
            if (j == 1 && ex[i] < -1.1f) { t = (-1.1f - ex[1 - i]) / (ex[i] - ex[1 - i]); clip = 1; }
            if (j == 2 && ey[i] > 1.1f)  { t = (1.1f - ey[1 - i]) / (ey[i] - ey[1 - i]); clip = 1; }
            if (j == 3 && ey[i] < -1.1f) { t = (-1.1f - ey[1 - i]) / (ey[i] - ey[1 - i]); clip = 1; }
            if (clip) { float ddx = ex[i] - ex[1 - i], ddy = ey[i] - ey[1 - i]; ex[i] = ex[1 - i] + ddx * t; ey[i] = ey[1 - i] + ddy * t; }
        }
        int nv = mode == 7 ? n / 2 : n;
        dx = (ex[1] - ex[0]) / (float)nv; dy = (ey[1] - ey[0]) / (float)nv;
        float a2 = m_atan2(dy, dx), px = m_cos(a2 + 1.57f), py = m_sin(a2 + 1.57f);
        if (mode == 6) {
            for (int i = 0; i < nv; i++) { wx[i] = ex[0] + dx * i + px * 0.25f * fL[i + 6]; wy[i] = ey[0] + dy * i + py * 0.25f * fL[i + 6]; }
        } else {
            float sep = (posy * 0.5f + 0.5f); sep *= sep;
            for (int i = 0; i < nv; i++) {
                wx[i] = ex[0] + dx * i + px * (0.25f * fL[i * 2 + 6] + sep); wy[i] = ey[0] + dy * i + py * (0.25f * fL[i * 2 + 6] + sep);
                wx[i + nv] = ex[0] + dx * i + px * (0.25f * fR[i * 2 + 6] - sep); wy[i + nv] = ey[0] + dy * i + py * (0.25f * fR[i * 2 + 6] - sep);
            }
            brk = nv;
        }
        cnt = mode == 7 ? 2 * nv : nv;
        } break;
    }
    /* MilkDrop's -1..1 space (y flipped when drawn) to ours (0..1, y up) */
    for (int i = 0; i < cnt; i++) { wx[i] = (wx[i] + 1.0f) * 0.5f; wy[i] = (1.0f - wy[i]) * 0.5f; wc[i] = col; }
    if (brk > 0) {
        draw_strip(wx, wy, wc, brk, dots, thick, 0);
        draw_strip(wx + brk, wy + brk, wc + brk, cnt - brk, dots, thick, 0);
    } else draw_strip(wx, wy, wc, cnt, dots, thick, closed);
}

/* ------------------------------------------------------------------ custom waves & shapes */
/* textured triangles sampling the previous frame: split in texture space until the source fits TMEM */
typedef struct { float x, y, s, t; C4 c; } TVtx;
static void begin_tex_shapes(void) {
    if (prim_mode == 2) return;
    rdp_sync_pipe();
    rdp_other_modes(OM_HI_1CYC | OM_HI_BILERP | OM_HI_NODITHER, OM_LO_BLEND);
    rdp_combine(CC_TEX0, CC_SUBB_ZERO, CC_SHADE, CC_ADD_ZERO, AC_ZERO, AC_ZERO, AC_ZERO, CC_SHADE);
    prim_mode = 2;
}
static void tex_mid(TVtx *o, const TVtx *a, const TVtx *b) {
    o->x = (a->x + b->x) * 0.5f; o->y = (a->y + b->y) * 0.5f; o->s = (a->s + b->s) * 0.5f; o->t = (a->t + b->t) * 0.5f;
    o->c.r = (a->c.r + b->c.r) * 0.5f; o->c.g = (a->c.g + b->c.g) * 0.5f; o->c.b = (a->c.b + b->c.b) * 0.5f; o->c.a = (a->c.a + b->c.a) * 0.5f;
}
static NOINLINE void tex_tri(const TVtx *a, const TVtx *b, const TVtx *c, int depth) {
    if (tex_budget <= 0) return;
    float s0 = clampf(minf(a->s, minf(b->s, c->s)), 0, RW - 1), s1 = clampf(maxf(a->s, maxf(b->s, c->s)), 0, RW - 1);
    float t0 = clampf(minf(a->t, minf(b->t, c->t)), 0, RH - 1), t1 = clampf(maxf(a->t, maxf(b->t, c->t)), 0, RH - 1);
    int sl = f2i(s0), sh = clampi(f2i(s1) + 1, 0, RW - 1), tl = f2i(t0), th = clampi(f2i(t1) + 1, 0, RH - 1);
    if (!rdp_tmem_fits32(sh - sl + 1, th - tl + 1) && depth < 9) {
        /* split the edge that is longest in texture space */
        float dab = (a->s - b->s) * (a->s - b->s) + (a->t - b->t) * (a->t - b->t);
        float dbc = (b->s - c->s) * (b->s - c->s) + (b->t - c->t) * (b->t - c->t);
        float dca = (c->s - a->s) * (c->s - a->s) + (c->t - a->t) * (c->t - a->t);
        TVtx m;
        if (dab >= dbc && dab >= dca) { tex_mid(&m, a, b); tex_tri(a, &m, c, depth + 1); tex_tri(&m, b, c, depth + 1); }
        else if (dbc >= dca) { tex_mid(&m, b, c); tex_tri(a, b, &m, depth + 1); tex_tri(a, &m, c, depth + 1); }
        else { tex_mid(&m, c, a); tex_tri(a, b, &m, depth + 1); tex_tri(&m, b, c, depth + 1); }
        return;
    }
    fw_w = RW; fw_h = RH; fit_window(&sl, &tl, &sh, &th);
    begin_tex_shapes();
    rdp_load_tile32w(tex_src, RW, sl, tl, sh, th);
    RVtx va, vb, vc;
    vset(&va, sx_(a->x), sy_(a->y), a->c); va.s = clampf(a->s, 0, RW - 1); va.t = clampf(a->t, 0, RH - 1);
    vset(&vb, sx_(b->x), sy_(b->y), b->c); vb.s = clampf(b->s, 0, RW - 1); vb.t = clampf(b->t, 0, RH - 1);
    vset(&vc, sx_(c->x), sy_(c->y), c->c); vc.s = clampf(c->s, 0, RW - 1); vc.t = clampf(c->t, 0, RH - 1);
    rdp_tri(&va, &vb, &vc, TRI_SHADE | TRI_TEX);
    g_eng_tris++; g_eng_loads++;
    tex_budget--;
}

static void restore_base(Inst *in, int c) {
    float *v = ctxvars(in, c); const float *b = in->base[c];
    for (int i = 0; i < V_Q1; i++) v[i] = b[i];
    for (int i = V_Q32 + 1; i < V_T1; i++) v[i] = b[i];
    for (int i = V_T8 + 1; i < V_NUM_BUILTIN; i++) v[i] = b[i];
}
static void sub_frame_vars(Inst *in, int c) {
    float *v = in->sv[c - 1];
    for (int i = 0; i < 32; i++) v[V_Q1 + i] = in->mv[V_Q1 + i];
    for (int i = 0; i < 8; i++) v[V_T1 + i] = in->tsnap[c - 1][i];
    set_audio_vars(v);
}

static NOINLINE void draw_custom_wave(Inst *in, int w, float fade) {
    int c = 1 + w;
    float *v = in->sv[c - 1];
    restore_base(in, c);
    if (v[V_ENABLED] < 0.5f) return;
    sub_frame_vars(in, c);
    run(in, c, 1);
    int n = clampi(f2i(v[V_SAMPLES]), 2, 512);
    int stride = 1;
    while (n / stride > WAVE_MAX_PTS) stride++;
    int npts = n / stride;
    int has_pt = in->code[c][2][0] != OP_END;
    float rf = 0.4f + 0.6f * (float)RW / 320.0f;
    if (has_pt) { float k = 0.25f + 0.75f * (float)RW / 320.0f; rf = k * k; }   /* per-point code is the costly part */
    int capq = f2i((float)WAVE_MAX_PTS * g_quality * rf);
    if (capq < 24) capq = 24;
    while (npts > capq) { stride++; npts = n / stride; }
    int spec = v[V_SPECTRUM] > 0.5f, sep = f2i(v[V_SEP]);
    float scal = v[V_SCALING], sm = clampf(v[V_SMOOTHING], 0, 0.98f);
    float r = v[V_R], g = v[V_G], b = v[V_B], a = v[V_A];
    float pv1 = 0, pv2 = 0;
    float save[8]; for (int i = 0; i < 8; i++) save[i] = v[V_T1 + i];
    (void)save;
    const VMBatch *wb = has_pt && in->wv_batch[w].ok ? &in->wv_batch[w] : 0;
    static s16 ws[9]; static u8 wvary[VM_MAX_LANES_VARS];
    if (wb) {
        static const u16 ids[9] = { V_SAMPLE, V_VALUE1, V_VALUE2, V_X, V_Y, V_R, V_G, V_B, V_A };
        for (int q = 0; q < wb->nlane; q++) wvary[q] = 0;
        for (int q = 0; q < 9; q++) { ws[q] = (s16)vm_batch_slot(wb, ids[q]); if (q < 5 && ws[q] >= 0) wvary[ws[q]] = 1; }
        v[V_R] = r; v[V_G] = g; v[V_B] = b; v[V_A] = a;
    }
    for (int i = 0; i < npts; i++) {
        int si = i * stride;
        float s01 = (npts > 1) ? (float)i / (float)(npts - 1) : 0.0f;
        float v1, v2;
        if (spec) {
            int bi = si * SPEC_N / 512;
            v1 = g_audio.spec[0][clampi(bi, 0, SPEC_N - 1)] * scal;
            v2 = g_audio.spec[1][clampi(bi + sep / 2, 0, SPEC_N - 1)] * scal;
        } else {
            v1 = g_audio.wave[0][si & (WAVE_N - 1)] * scal;
            v2 = g_audio.wave[1][(si + sep) & (WAVE_N - 1)] * scal;
        }
        if (i == 0) { pv1 = v1; pv2 = v2; }
        pv1 = pv1 * sm + v1 * (1 - sm); pv2 = pv2 * sm + v2 * (1 - sm);
        if (wb) {
            float in5[5] = { s01, pv1, pv2, 0.5f + pv1, 0.5f + pv2 };
            for (int q = 0; q < 5; q++) if (ws[q] >= 0) vm_lane[ws[q]][i] = in5[q];
            wx[i] = 0.5f + pv1; wy[i] = 0.5f + pv2;
            continue;
        }
        v[V_SAMPLE] = s01; v[V_VALUE1] = pv1; v[V_VALUE2] = pv2;
        v[V_X] = 0.5f + pv1; v[V_Y] = 0.5f + pv2;
        v[V_R] = r; v[V_G] = g; v[V_B] = b; v[V_A] = a;
        if (has_pt) run(in, c, 2);
        wx[i] = v[V_X]; wy[i] = v[V_Y];
        wc[i].r = v[V_R]; wc[i].g = v[V_G]; wc[i].b = v[V_B];
        wc[i].a = clampf(v[V_A], 0, 1) * fade * (v[V_ADDITIVE] > 0.5f ? 1.3f : 1.0f);
    }
    if (wb) {
        vm_run_batch(in->code[c][2], v, &in->env, wb, npts, wvary);
        float addk = v[V_ADDITIVE] > 0.5f ? 1.3f : 1.0f;
        #define WL(q, i, dflt) (ws[q] >= 0 ? vm_lane[ws[q]][i] : (dflt))
        for (int i = 0; i < npts; i++) {
            wx[i] = WL(3, i, wx[i]); wy[i] = WL(4, i, wy[i]);
            wc[i].r = WL(5, i, r); wc[i].g = WL(6, i, g); wc[i].b = WL(7, i, b);
            wc[i].a = clampf(WL(8, i, a), 0, 1) * fade * addk;
        }
        #undef WL
        for (int s2 = 0; s2 < wb->nlane; s2++) v[wb->var[s2]] = vm_lane[s2][npts - 1];
    }
    v[V_R] = r; v[V_G] = g; v[V_B] = b; v[V_A] = a;
    draw_strip(wx, wy, wc, npts, v[V_USEDOTS] > 0.5f, v[V_THICK] > 0.5f, 0);
}

/* convex polygon, flat colour, as horizontal bands: the RDP walks each screen row once (a fan of
   triangles from the centre walks most rows many times, and every blended row costs a read) */
static HOT_SHAPE NOINLINE void poly_flat(const float *px, const float *py, int n, C4 c) {
    float ys[49]; int ny = 0;
    for (int i = 0; i < n; i++) { float y = sy_(py[i]); int k = ny++; while (k > 0 && ys[k - 1] > y) { ys[k] = ys[k - 1]; k--; } ys[k] = y; }
    float R = clampf(c.r, 0, 1) * 255.0f, G = clampf(c.g, 0, 1) * 255.0f, B = clampf(c.b, 0, 1) * 255.0f, A = clampf(c.a, 0, 1) * 255.0f;
    for (int k = 0; k + 1 < ny; k++) {
        float y0 = ys[k], y1 = ys[k + 1];
        if (y1 - y0 < 0.01f) continue;
        float ym = (y0 + y1) * 0.5f;
        float ex[2], es[2]; int ne = 0;
        for (int i = 0; i < n && ne < 2; i++) {
            float ax = sx_(px[i]), ay = sy_(py[i]), bx = sx_(px[(i + 1) % n]), by = sy_(py[(i + 1) % n]);
            if ((ay <= ym && by > ym) || (by <= ym && ay > ym)) {
                float sl = (bx - ax) / (by - ay);
                ex[ne] = ax + (y0 - ay) * sl; es[ne] = sl; ne++;
            }
        }
        if (ne < 2) continue;
        int L = (ex[0] + es[0] * (ym - y0)) <= (ex[1] + es[1] * (ym - y0)) ? 0 : 1;
        rdp_band(y0, y1, ex[L], es[L], ex[1 - L], es[1 - L], R, G, B, A);
        g_eng_tris++;
    }
}
static NOINLINE void draw_custom_shape(Inst *in, int sidx, float fade) {
    int c = 5 + sidx;
    float *v = in->sv[c - 1];
    restore_base(in, c);
    if (v[V_ENABLED] < 0.5f) return;
    int ninst = clampi(f2i(v[V_NUM_INST]), 1, clampi(f2i((float)MAX_INST * g_quality + 0.5f), 3, MAX_INST));
    const float ar = (float)RH / (float)RW;
    /* params as set at load time: per-frame may override per instance */
    float keep[24];
    static const int keys[24] = { V_SIDES, V_X, V_Y, V_RAD, V_ANG, V_R, V_G, V_B, V_A, V_R2, V_G2, V_B2, V_A2,
        V_BORDER_R, V_BORDER_G, V_BORDER_B, V_BORDER_A, V_THICKOUTLINE, V_TEXTURED, V_TEX_ZOOM, V_TEX_ANG, V_ADDITIVE, V_NUM_INST, V_ENABLED };
    for (int k = 0; k < 24; k++) keep[k] = v[keys[k]];
    for (int ii = 0; ii < ninst; ii++) {
        for (int k = 0; k < 24; k++) v[keys[k]] = keep[k];
        sub_frame_vars(in, c);
        v[V_INSTANCE] = (float)ii;
        run(in, c, 1);
        /* each side of a gradient shape is a blended triangle from the centre (costly on the RDP);
           fewer sides below HIGH */
        float rq = (float)RW / 320.0f;
        int maxsides = clampi(f2i(48.0f * g_quality * rq * rq), 8, 48);
        int sides = clampi(f2i(v[V_SIDES]), 3, maxsides);
        float x = v[V_X], y = v[V_Y], rad = v[V_RAD], ang = v[V_ANG];
        float addk = v[V_ADDITIVE] > 0.5f ? 1.3f : 1.0f;
        C4 c0 = { v[V_R], v[V_G], v[V_B], clampf(v[V_A] * fade * addk, 0, 1) };
        C4 c1 = { v[V_R2], v[V_G2], v[V_B2], clampf(v[V_A2] * fade * addk, 0, 1) };
        int textured = v[V_TEXTURED] > 0.5f;
        C4 cb = { v[V_BORDER_R], v[V_BORDER_G], v[V_BORDER_B], clampf(v[V_BORDER_A] * fade, 0, 1) };
        begin_shapes();
        float px[49], py[49];
        for (int k = 0; k <= sides; k++) {
            float t = ang + (float)k * (6.2831853f / (float)sides) + 0.78539816f;
            px[k] = PX(x + rad * m_cos(t) * ar); py[k] = PY(y + rad * m_sin(t));
        }
        float cxp = PX(x), cyp = PY(y);
        if (textured && (c0.a > 0.003f || c1.a > 0.003f) && tex_budget > 0) {
            float tz = v[V_TEX_ZOOM]; if (m_fabs(tz) < 0.01f) tz = 0.01f;
            float ta = v[V_TEX_ANG];
            float tsc = 0.5f / tz;
            TVtx ctr = { cxp, cyp, (0.5f) * RW - 0.5f, (0.5f) * RH - 0.5f, c0 };
            for (int k = 0; k < sides; k++) {
                TVtx a = ctr, b, c;
                float t0 = ang + (float)k * (6.2831853f / (float)sides) + 0.78539816f, t1 = t0 + 6.2831853f / (float)sides;
                b.x = px[k]; b.y = py[k]; c.x = px[k + 1]; c.y = py[k + 1];
                b.s = (0.5f + tsc * m_cos(t0 + ta) * ar) * RW - 0.5f; b.t = (0.5f - tsc * m_sin(t0 + ta)) * RH - 0.5f;
                c.s = (0.5f + tsc * m_cos(t1 + ta) * ar) * RW - 0.5f; c.t = (0.5f - tsc * m_sin(t1 + ta)) * RH - 0.5f;
                b.c = c1; c.c = c1;
                tex_tri(&a, &b, &c, 0);
            }
        } else if (POLY_FLAT && c0.r == c1.r && c0.g == c1.g && c0.b == c1.b && c0.a == c1.a) {
            if (c0.a > 0.003f) { begin_shapes(); poly_flat(px, py, sides, c0); }
        } else if (c0.a > 0.003f || c1.a > 0.003f) {
            begin_shapes();
            for (int k = 0; k < sides; k++) {
                RVtx a, b, cc;
                vset(&a, sx_(cxp), sy_(cyp), c0); vset(&b, sx_(px[k]), sy_(py[k]), c1); vset(&cc, sx_(px[k + 1]), sy_(py[k + 1]), c1);
                rdp_tri(&a, &b, &cc, TRI_SHADE); g_eng_tris++;
            }
        }
        if (cb.a > 0.003f) {
            begin_shapes();
            float w = v[V_THICKOUTLINE] > 0.5f ? 2.6f : 1.3f;
            for (int k = 0; k < sides; k++) line(px[k], py[k], px[k + 1], py[k + 1], w, cb, cb);
        }
    }
    for (int k = 0; k < 24; k++) v[keys[k]] = keep[k];
}

static NOINLINE void draw_motion_vectors(Inst *in, float fade) {
    float *v = in->mv;
    float a = v[V_MV_A] * fade;
    if (a < 0.01f) return;
    /* at lower render sizes the grid is thinned in proportion (each vector is a blended line,
       which the RDP draws slowly); 32x24 at full size */
    float mq = (float)RW / 320.0f; mq *= mq;
    int mx = clampi(f2i(32.0f * mq), 8, 32), my = clampi(f2i(24.0f * mq), 6, 24);
    int nx = clampi(f2i(v[V_MV_X]), 0, mx), ny = clampi(f2i(v[V_MV_Y]), 0, my);
    if (!nx || !ny) return;
    C4 c = { v[V_MV_R], v[V_MV_G], v[V_MV_B], clampf(a, 0, 1) };
    begin_shapes();
    for (int j = 0; j < ny; j++) for (int i = 0; i < nx; i++) {
        float fx = ((float)i + 0.25f) / (float)nx + v[V_MV_DX], fy = ((float)j + 0.25f) / (float)ny + v[V_MV_DY];
        if (fx < 0 || fx > 1 || fy < 0 || fy > 1) continue;
        float gx = fx * GX, gy = fy * GY;
        int ci = clampi(f2i(gx), 0, GX - 1), cj = clampi(f2i(gy), 0, GY - 1);
        float u = gx - (float)ci, w = gy - (float)cj;
        int k = cj * NVX + ci;
        float s = (FS[k] * (1 - u) + FS[k + 1] * u) * (1 - w) + (FS[k + NVX] * (1 - u) + FS[k + NVX + 1] * u) * w;
        float t = (FT[k] * (1 - u) + FT[k + 1] * u) * (1 - w) + (FT[k + NVX] * (1 - u) + FT[k + NVX + 1] * u) * w;
        float px = fx * RW, py = fy * RH;
        float ddx = (px - s) * v[V_MV_L] * 2.0f, ddy = (py - t) * v[V_MV_L] * 2.0f;
        if (ddx * ddx + ddy * ddy < 1.0f) ddx += 1.0f;
        line(px, py, px - ddx, py - ddy, 1.2f, c, c);
    }
}

static NOINLINE void draw_borders_center(Inst *in, float fade) {
    float *v = in->mv;
    if (v[V_DARKEN_CENTER] > 0.5f) {
        begin_shapes();
        C4 c0 = { 0, 0, 0, 0.094f * fade }, c1 = { 0, 0, 0, 0 };
        float r = 0.10f * RH;
        for (int k = 0; k < 10; k++) {
            float a0 = (float)k * 0.62831853f, a1 = (float)(k + 1) * 0.62831853f;
            RVtx a, b, c;
            vset(&a, RW * 0.5f, RH * 0.5f, c0); vset(&b, RW * 0.5f + r * m_cos(a0), RH * 0.5f + r * m_sin(a0), c1);
            vset(&c, RW * 0.5f + r * m_cos(a1), RH * 0.5f + r * m_sin(a1), c1);
            rdp_tri(&a, &b, &c, TRI_SHADE);
        }
    }
    float os = clampf(v[V_OB_SIZE], 0, 0.5f) * RH, is = clampf(v[V_IB_SIZE], 0, 0.5f) * RH;
    C4 oc = { v[V_OB_R], v[V_OB_G], v[V_OB_B], clampf(v[V_OB_A] * fade, 0, 1) };
    C4 ic = { v[V_IB_R], v[V_IB_G], v[V_IB_B], clampf(v[V_IB_A] * fade, 0, 1) };
    for (int pass = 0; pass < 2; pass++) {
        C4 c = pass ? ic : oc;
        float o0 = pass ? os : 0, t = pass ? is : os;
        if (c.a < 0.004f || t < 0.25f) continue;
        begin_shapes();
        rect(o0, o0, RW - o0, o0 + t, c);
        rect(o0, RH - o0 - t, RW - o0, RH - o0, c);
        rect(o0, o0 + t, o0 + t, RH - o0 - t, c);
        rect(RW - o0 - t, o0 + t, RW - o0, RH - o0 - t, c);
    }
}

/* ------------------------------------------------------------------ composite */
/* Scaled copy of the render buffer (RW x RH) onto a 320x240 display image, in 32x32 destination tiles.
   k = source texels per destination pixel; centre-aligned so k = 1 is an exact copy. */
static int out_w = SCR_W, out_h = SCR_H;      /* composite destination size */
static void scaled_layer(u32 src, int sw, int shh, float k, float zoom, int orient) {
    float inv = k / zoom, sxs = (orient & 1) ? -inv : inv, sys = (orient & 2) ? -inv : inv;
    float cxs = sw * 0.5f, cys = shh * 0.5f;
    if (inv == 1.0f && orient == 0 && sw == out_w && shh == out_h) {
        /* 1:1 copy: exact 32x32 loads, no filter margin needed */
        for (int y = 0; y < out_h; y += 32) for (int x = 0; x < out_w; x += 32) {
            int x1 = x + 32 > out_w ? out_w : x + 32, y1 = y + 32 > out_h ? out_h : y + 32;
            rdp_load_tile32w(src, sw, x, y, x1 - 1, y1 - 1);
            rdp_texrect(x, y, x1, y1, (float)x, (float)y, 1.0f, 1.0f);
            g_eng_loads++;
        }
        return;
    }
    /* source window = tile*inv + 3 texels (filter margins) and must fit TMEM (30x32 texels at 32bpp) */
    int tile = clampi(f2i(27.0f / inv), 6, 32);
    for (int y = 0; y < out_h; y += tile) for (int x = 0; x < out_w; x += tile) {
        int x1 = x + tile > out_w ? out_w : x + tile, y1 = y + tile > out_h ? out_h : y + tile;
        /* source position of destination pixel corner x (texel-corner convention) */
        float s0 = cxs + ((float)x + 0.5f - (float)out_w * 0.5f) * sxs - 0.5f, t0 = cys + ((float)y + 0.5f - (float)out_h * 0.5f) * sys - 0.5f;
        float s1 = s0 + (float)(x1 - x) * sxs, t1 = t0 + (float)(y1 - y) * sys;
        int sl = clampi(f2i(m_floor(minf(s0, s1))) - 1, 0, sw - 1), sh = clampi(f2i(m_floor(maxf(s0, s1))) + 1, 0, sw - 1);
        int tl = clampi(f2i(m_floor(minf(t0, t1))) - 1, 0, shh - 1), th = clampi(f2i(m_floor(maxf(t0, t1))) + 1, 0, shh - 1);
        fw_w = sw; fw_h = shh; fit_window(&sl, &tl, &sh, &th);
        rdp_load_tile32w(src, sw, sl, tl, sh, th);
        rdp_texrect(x, y, x1, y1, s0, t0, sxs, sys);
        g_eng_loads++;
    }
}
/* Final pass looks: 0 = gamma (brighten adds to it), 1 = darken (x*x), 2 = invert. */
typedef struct { float g; int style; } CStyle;
static CStyle comp_style(const float *v) {
    CStyle c;
    c.style = v[V_INVERT] > 0.5f ? 2 : v[V_DARKEN] > 0.5f ? 1 : 0;
    c.g = clampf(v[V_GAMMA] - 1.0f, 0.0f, 1.0f);
    if (v[V_BRIGHTEN] > 0.5f) c.g = clampf(c.g + 0.5f, 0, 1);
    return c;
}
static void comp_pass(u32 src, CStyle st, int blend, float alpha, float k, float zoom, int orient, int filt) {
    int g8 = clampi(f2i(st.g * 255.0f), 0, 255);
    rdp_sync_pipe();
    rdp_prim(((u32)g8 << 24) | ((u32)g8 << 16) | ((u32)g8 << 8) | (u32)clampi(f2i(alpha * 255.0f), 0, 255));
    rdp_other_modes(OM_HI_1CYC | OM_HI_DITHER16 | (filt ? OM_HI_BILERP : 0), blend ? OM_LO_BLEND : OM_LO_NONE);
    int aa = AC_ZERO, ab = AC_ZERO, ac = AC_ZERO, ad = blend ? CC_PRIM : AC_ONE;
    if (st.style == 2) rdp_combine(CC_ONE, CC_TEX0, CC_ENV, CC_ADD_ZERO, aa, ab, ac, ad);
    else if (st.style == 1) rdp_combine(CC_TEX0, CC_SUBB_ZERO, CC_TEX0, CC_ADD_ZERO, aa, ab, ac, ad);
    else if (g8 > 0) rdp_combine(CC_TEX0, CC_SUBB_ZERO, CC_PRIM, CC_TEX0, aa, ab, ac, ad);
    else rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_TEX0, aa, ab, ac, ad);
    scaled_layer(src, RW, RH, k, zoom, orient);
}
/* a = outgoing preset's look, b = incoming, mix = how far the blend is (0..1). When both use the
   same kind of pass, gamma/brighten just interpolate; when one darkens or inverts and the other
   doesn't, the incoming look is drawn over the outgoing one with alpha = mix, so the change fades
   in instead of switching at once. */
static NOINLINE void composite(u32 src, u32 dst, CStyle a, CStyle b, float mix, float echo_a, float echo_z, int echo_o) {
    rdp_sync_pipe();
    rdp_color_image16w(dst, out_w);                 /* display buffers are 16 bpp, dithered */
    rdp_scissor(0, 0, out_w, out_h);
    rdp_env(0xFFFFFFFFu);
    float k = (float)RW / (float)out_w;
    int filt = RW != out_w;
    int two = a.style != b.style && mix > 0.004f && mix < 0.996f;
    CStyle base = a;
    if (!two) { base.style = mix >= 0.5f ? b.style : a.style; base.g = a.g + (b.g - a.g) * mix; }
    comp_pass(src, base, 0, 1.0f, k, 1.0f, 0, filt);
    if (two) comp_pass(src, b, 1, mix, k, 1.0f, 0, filt);
    if (echo_a >= 0.01f) comp_pass(src, two ? (mix < 0.5f ? a : b) : base, 1, echo_a, k, clampf(echo_z, 0.5f, 4.0f), echo_o, 1);
}

/* resample the feedback image into another buffer at a new render size (quality change) */
static void resample(u32 src, int sw, int sh_, u32 dst, int dw, int dh) {
    rdp_sync_pipe();
    rdp_color_image32w(dst, dw);
    rdp_scissor(0, 0, dw, dh);
    rdp_other_modes(OM_HI_1CYC | OM_HI_NODITHER | OM_HI_BILERP, OM_LO_NONE);
    rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_TEX0, AC_ZERO, AC_ZERO, AC_ZERO, AC_ONE);
    float k = (float)sw / (float)dw;
    int tile = clampi(f2i(27.0f / k), 6, 32);           /* window must fit TMEM */
    for (int y = 0; y < dh; y += tile) for (int x = 0; x < dw; x += tile) {
        int x1 = x + tile > dw ? dw : x + tile, y1 = y + tile > dh ? dh : y + tile;
        float s0 = ((float)x + 0.5f) * k - 0.5f, t0 = ((float)y + 0.5f) * k - 0.5f;
        int sl = clampi(f2i(m_floor(s0)) - 1, 0, sw - 1), sh = clampi(f2i(m_floor(s0 + (float)(x1 - x) * k)) + 1, 0, sw - 1);
        int tl = clampi(f2i(m_floor(t0)) - 1, 0, sh_ - 1), th = clampi(f2i(m_floor(t0 + (float)(y1 - y) * k)) + 1, 0, sh_ - 1);
        fw_w = sw; fw_h = sh_; fit_window(&sl, &tl, &sh, &th);
        rdp_load_tile32w(src, sw, sl, tl, sh, th);
        rdp_texrect(x, y, x1, y1, clampf(s0, 0, (float)sw), clampf(t0, 0, (float)sh_), k, k);
    }
}

static int res_pending = -1;
static const int res_w[3] = { 320, 240, 160 }, res_h[3] = { 240, 180, 120 };
void engine_set_res(int level) { level = clampi(level, 0, 2); if (level != res_level) res_pending = level; else res_pending = -1; }
int engine_res(void) { return res_pending >= 0 ? res_pending : res_level; }

/* ------------------------------------------------------------------ overlay boxes (menus), drawn by the RDP */
static struct { s16 x0, y0, x1, y1; u32 rgba; } ovl[8];
static int novl;
void engine_overlay_clear(void) { novl = 0; }
void engine_overlay_box(int x0, int y0, int x1, int y1, u32 rgba) {
    if (novl < 8) { ovl[novl].x0 = (s16)x0; ovl[novl].y0 = (s16)y0; ovl[novl].x1 = (s16)x1; ovl[novl].y1 = (s16)y1; ovl[novl].rgba = rgba; novl++; }
}
static void draw_overlay(void) {
    for (int i = 0; i < novl; i++) {
        int opaque = (ovl[i].rgba & 0xFF) == 0xFF;
        rdp_sync_pipe();
        rdp_other_modes(OM_HI_1CYC | OM_HI_DITHER16, opaque ? OM_LO_NONE : OM_LO_BLEND);
        rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_PRIM, AC_ZERO, AC_ZERO, AC_ZERO, CC_PRIM);
        rdp_prim(ovl[i].rgba);
        /* boxes are given in 320x240 screen space */
        rdp_fill_rect(ovl[i].x0 * out_w / SCR_W, ovl[i].y0 * out_h / SCR_H, ovl[i].x1 * out_w / SCR_W, ovl[i].y1 * out_h / SCR_H);
    }
}

/* ------------------------------------------------------------------ frame */
static NOINLINE void run_per_frame(Inst *in) {
    float *v = in->mv;
    restore_base(in, 0);
    for (int i = 0; i < 32; i++) v[V_Q1 + i] = in->qsnap[i];
    set_audio_vars(v);
    v[V_PROGRESS] = clampf((g_time - in->t_start) / 30.0f, 0, 1);
    run(in, 0, 1);
}

void engine_init(void) {
    cur = &inst_pool[0]; old = &inst_pool[1];
    cur->valid = old->valid = 0;
    g_time = 0; g_frame = 0;
}

static u32 prng = 0xC0FFEEu;
static float rnd(void) { prng ^= prng << 13; prng ^= prng >> 17; prng ^= prng << 5; return (float)(s32)(prng >> 8) * (1.0f / 16777216.0f); }

void engine_select(int idx, int soft) {
    if (nbank == 0) return;
    idx = ((idx % nbank) + nbank) % nbank;
    Inst *t = old; old = cur; cur = t;
    if (!inst_load(cur, idx)) {
        /* bad preset: try the next ones */
        for (int k = 1; k < nbank && !cur->valid; k++) inst_load(cur, (idx + k) % nbank);
    }
    if (soft && old->valid) {
        blend_p = 0.0f; old_stale = 1;
        blend_speed = 1.0f / (2.0f + rnd() * 1.5f);
        int pat = (int)(rnd() * 5.0f);
        float ax = rnd() * 2 - 1, ay = rnd() * 2 - 1;
        for (int j = 0; j <= MAX_GY; j++) for (int i = 0; i <= MAX_GX; i++) {
            float x = (float)i / MAX_GX, y = (float)j / MAX_GY, m;
            float rad = m_sqrt((x - .5f) * (x - .5f) + (y - .5f) * (y - .5f)) * 1.41f;
            switch (pat) {
            case 0: m = 0.5f; break;                                   /* plain */
            case 1: m = rad; break;                                    /* centre out */
            case 2: m = 1.0f - rad; break;                             /* edges in */
            case 3: m = clampf(0.5f + (x - 0.5f) * ax + (y - 0.5f) * ay, 0, 1); break;   /* sweep */
            default: m = rnd(); break;                                 /* plasma-ish random */
            }
            blend_pat[j * (MAX_GX + 1) + i] = (u8)(clampf(m, 0, 1) * 255.0f);
        }
        /* the mesh of a cell with pattern value m moves while p*1.4 - m is in (0, 0.4); colours, waves
           and shapes follow smoothstep(p). Visible from about p 0.2 (or the earliest cell) to 0.85 (or the last) */
        int mn = 255, mx = 0;
        for (int k = 0; k < (MAX_GX + 1) * (MAX_GY + 1); k++) { if (blend_pat[k] < mn) mn = blend_pat[k]; if (blend_pat[k] > mx) mx = blend_pat[k]; }
        blend_vis0 = minf(0.2f, (float)mn / 255.0f / 1.4f);
        blend_vis1 = clampf(maxf(0.85f, ((float)mx / 255.0f + 0.4f) / 1.4f), 0.0f, 1.0f);
    } else blend_p = 1.0f;
}
int engine_current(void) { return cur && cur->valid ? cur->idx : -1; }
int engine_blending(void) { return blend_p < 1.0f; }
int engine_blend_visible(void) { return blend_p < 1.0f && blend_p >= blend_vis0 && blend_p < blend_vis1; }

u32 g_perf_eng[4];                   /* ticks: equations+mesh, warp, shapes+waves, composite+finish */
/* compute_mesh with its cost tracked per preset. A preset whose per-vertex code is still expensive
   after the first frames (and whose frames run long) gets its equations evaluated on a coarser
   grid: every other column, then every other column and row; the skipped vertices are
   interpolated. The mesh is already coarse at MEDIUM/LOW, so this only kicks in for heavy code. */
u32 g_perf_mesh; int g_mesh_info;      /* readout: ticks this frame; bit 0..1 coarse level, bit 2 batched */
static float frame_ms_ema = 33.0f;
#ifndef MESH_COARSE_MS
#define MESH_COARSE_MS 6.0f
#endif
static void mesh_timed(Inst *in) {
    u32 t0 = plat_ticks();
    compute_mesh(in);
    u32 dt = plat_ticks() - t0;
    g_perf_mesh += dt;
    float ms = (float)(s32)dt * (1000.0f / (float)(s32)TICKS_PER_SEC);
    in->mesh_ms = in->mesh_frames ? in->mesh_ms * 0.8f + ms * 0.2f : ms;
    in->mesh_frames++;
    if (in == cur) g_mesh_info = in->pp_coarse | ((in->has_pp && in->pp_batch.ok) ? 4 : 0) | (in->has_pp ? 8 : 0);
#ifndef NO_COARSE
    if (in->has_pp && in->mesh_frames >= 12 && in->pp_coarse < 2 && in->mesh_ms > MESH_COARSE_MS && frame_ms_ema > 34.0f) {
        in->pp_coarse++; in->mesh_frames = 0;
    }
#endif
}
void engine_frame(float dt, int display_fb, int full, int *disp_w, int *disp_h) {
    u32 pt = plat_ticks(), pn;
    #define PERF_MARK(i) (pn = plat_ticks(), g_perf_eng[i] += pn - pt, pt = pn)
    if (dt > 0.0001f) g_fps = g_fps * 0.9f + (1.0f / dt) * 0.1f;
    if (dt > 0.0001f && dt < 0.25f) frame_ms_ema = frame_ms_ema * 0.9f + dt * 100.0f;
    /* adaptive detail: aim to stay above ~15 fps */
    /* adaptive detail: aim for ~30 fps */
    if (dt > 1.0f / 26.0f) g_quality = maxf(0.3f, g_quality * 0.95f);
    else if (dt < 1.0f / 29.0f) g_quality = minf(1.0f, g_quality * 1.01f);
    g_time += dt; g_frame++;
    g_eng_tris = g_eng_loads = 0;
    if (blend_p < 1.0f) { blend_p += dt * blend_speed; if (blend_p >= 1.0f) blend_p = 1.0f; }
    int blending = blend_p < 1.0f && old->valid;
    float p = blending ? blend_p : 1.0f;
    float ps = p * p * (3.0f - 2.0f * p);

    *disp_w = full ? SCR_W : RW; *disp_h = full ? SCR_H : RH;
    if (!cur->valid) return;
    if (res_pending >= 0) {          /* quality change: resample the feedback image to the new size */
        int nl = res_pending; res_pending = -1;
        u32 from = plat_fb_phys(g_fb_feedback[fb_cur]), to = plat_fb_phys(g_fb_feedback[fb_cur ^ 1]);
        rdp_begin();
        resample(from, RW, RH, to, res_w[nl], res_h[nl]);
        rdp_end();
        fb_cur ^= 1;
        res_level = nl; RW = res_w[nl]; RH = res_h[nl]; GX = RW / CELL_W; GY = RH / CELL_H;
        old_stale = 1;
    }
    pt = plat_ticks();               /* (a quality change above counts as frame overhead) */
    run_per_frame(cur);
    mesh_timed(cur);
    /* outgoing preset: equations at half rate during the blend (its mesh is fading out anyway) */
    if (blending && ((g_frame & 1) || old_stale)) { run_per_frame(old); mesh_timed(old); old_stale = 0; }

    /* final mesh */
    if (blending) {
        const float band = 0.4f;
        for (int k = 0; k < NV; k++) {
            int pi = (k % NVX) * MAX_GX / GX, pj = (k / NVX) * MAX_GY / GY;
            float m = (float)blend_pat[pj * (MAX_GX + 1) + pi] * (1.0f / 255.0f);
            float w = clampf((p * (1.0f + band) - m) / band, 0, 1);
            w = w * w * (3.0f - 2.0f * w);
            FW[k] = w;
            FS[k] = old->S[k] + (cur->S[k] - old->S[k]) * w;
            FT[k] = old->T[k] + (cur->T[k] - old->T[k]) * w;
        }
    } else {
        for (int k = 0; k < NV; k++) { FS[k] = cur->S[k]; FT[k] = cur->T[k]; }
    }
    float *cv = cur->mv, *ov = old->mv;
    #define LERPV(n) (blending ? ov[n] + (cv[n] - ov[n]) * ps : cv[n])
    float decay = clampf(LERPV(V_DECAY), 0.0f, 1.001f);
    float echo_a = clampf(LERPV(V_ECHO_ALPHA), 0, 1), echo_z = LERPV(V_ECHO_ZOOM);
    int echo_o = f2i(cv[V_ECHO_ORIENT]) & 3;
    CStyle st_new = comp_style(cv), st_old = blending ? comp_style(ov) : st_new;
    if (blending) {
        /* echo orientation can't be interpolated: as in MilkDrop, the outgoing echo fades out with its
           own orientation, then the incoming one fades in; one with no echo just borrows the other's */
        int oo = f2i(ov[V_ECHO_ORIENT]) & 3;
        float oa = ov[V_ECHO_ALPHA], ca = cv[V_ECHO_ALPHA];
        if (oo != echo_o && oa > 0.01f && ca > 0.01f) {
            if (ps < 0.5f) { echo_o = oo; echo_a *= 1.0f - 2.0f * ps; } else echo_a *= 2.0f * ps - 1.0f;
        } else if (ca <= 0.01f) echo_o = oo;
    }

    wrap_new_v = cv[V_WRAP] > 0.5f;
    wrap_old_v = blending ? ov[V_WRAP] > 0.5f : wrap_new_v;
    wrap_blend = blending && wrap_old_v != wrap_new_v;
    warp_wrap = wrap_new_v;
    u32 src = plat_fb_phys(g_fb_feedback[fb_cur]);
    fb_cur ^= 1;
    u32 dst = plat_fb_phys(g_fb_feedback[fb_cur]);

    PERF_MARK(0);
    rdp_begin();
    warp_pieces = 0;
    warp_budget = GX * GY * 4 + 64;
    warp_pass(src, dst, decay);
    wrap_blend = 0;
    PERF_MARK(1);
    prim_mode = 0;
    tex_src = src;
    tex_budget = f2i(220.0f * g_quality);
    Inst *list[2] = { blending ? old : 0, cur };
    float fades[2] = { 1.0f - ps, blending ? ps : 1.0f };
    for (int li = 0; li < 2; li++) {
        Inst *in = list[li];
        if (!in || fades[li] < 0.25f) continue;      /* outgoing preset: stop drawing once mostly faded */
        draw_motion_vectors(in, fades[li]);
        for (int s = 0; s < 4; s++) draw_custom_shape(in, s, fades[li]);
        for (int w = 0; w < 4; w++) draw_custom_wave(in, w, fades[li]);
        draw_main_wave(in, fades[li]);
        draw_borders_center(in, fades[li]);
    }
    PERF_MARK(2);
    /* display: at the render size (the video interface scales it up for free), or full 320x240
       when menus/readouts need the room */
    out_w = full ? SCR_W : RW; out_h = full ? SCR_H : RH;
    *disp_w = out_w; *disp_h = out_h;
    composite(dst, plat_fb_phys(display_fb), st_old, st_new, blending ? ps : 1.0f, echo_a, echo_z, echo_o);
    draw_overlay();
    rdp_end();
    PERF_MARK(3);
    #undef PERF_MARK
}

/* ------------------------------------------------------------------ RDP benchmark (diagnostics)
   Times individual kinds of RDP work at the current render size, each run on its own, so the
   console can tell us what is expensive. Results: wall time (CPU waits for SYNC_FULL) and the
   RDP's own busy counters, in ms per run. */
const char *const g_bench_names[ENGINE_BENCH_N] = {
    "FILL 16BPP", "COPY 32>16", "COPY+FILTER", "COPY+BLEND", "COPY+FILT+BLND", "ECHO MIRROR", "ECHO ZOOM",
    "COPY 32>32", "RECT BLEND 32", "TRIS BLEND 32", "LINES BLEND 32", "LOADS ONLY", "WARP IDENTITY" };
static void bench_modes_copy(int filt, int blend, u32 dst, int dst16) {
    rdp_sync_pipe();
    if (dst16) rdp_color_image16w(dst, out_w); else rdp_color_image32w(dst, out_w);
    rdp_scissor(0, 0, out_w, out_h);
    rdp_other_modes(OM_HI_1CYC | (dst16 ? OM_HI_DITHER16 : OM_HI_NODITHER) | (filt ? OM_HI_BILERP : 0), blend ? OM_LO_BLEND : OM_LO_NONE);
    rdp_prim(0xFFFFFF80u);
    rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_TEX0, AC_ZERO, AC_ZERO, AC_ZERO, blend ? CC_PRIM : AC_ONE);
}
static void bench_copy_tiles(u32 src, int filt, int mirror) {
    for (int y = 0; y < out_h; y += 32) for (int x = 0; x < out_w; x += 32) {
        int x1 = x + 32 > out_w ? out_w : x + 32, y1 = y + 32 > out_h ? out_h : y + 32;
        if (!mirror) { rdp_load_tile32w(src, RW, x, y, x1 - 1, y1 - 1); rdp_texrect(x, y, x1, y1, (float)x, (float)y, 1.0f, 1.0f); }
        else {
            int sx0 = RW - x1, sy0 = RH - y1;
            rdp_load_tile32w(src, RW, sx0, sy0, sx0 + (x1 - x) - 1, sy0 + (y1 - y) - 1);
            rdp_texrect(x, y, x1, y1, (float)(RW - 1 - x), (float)(RH - 1 - y), -1.0f, -1.0f);
        }
        (void)filt;
    }
}
int engine_bench(int fb16, int fb32, float *wall_ms, float *pipe_ms, float *tmem_ms) {
    u32 src = plat_fb_phys(g_fb_feedback[fb_cur]);
    u32 d16 = plat_fb_phys(fb16), d32 = plat_fb_phys(fb32);
    out_w = RW; out_h = RH;
    for (int t = 0; t < ENGINE_BENCH_N; t++) {
        const int reps = 3;
        rdp_begin();
        rdp_sync_full_wait_reset();
        u32 t0 = plat_ticks();
        for (int r = 0; r < reps; r++) {
            switch (t) {
            case 0: rdp_sync_pipe(); rdp_color_image16w(d16, out_w); rdp_scissor(0, 0, out_w, out_h);
                rdp_other_modes(OM_HI_FILL, 0); rdp_fill_color(0x00010001u); rdp_fill_rect(0, 0, out_w - 1, out_h - 1); break;
            case 1: bench_modes_copy(0, 0, d16, 1); bench_copy_tiles(src, 0, 0); break;
            case 2: bench_modes_copy(1, 0, d16, 1); bench_copy_tiles(src, 1, 0); break;
            case 3: bench_modes_copy(0, 1, d16, 1); bench_copy_tiles(src, 0, 0); break;
            case 4: bench_modes_copy(1, 1, d16, 1); bench_copy_tiles(src, 1, 0); break;
            case 5: bench_modes_copy(1, 1, d16, 1); scaled_layer(src, RW, RH, 1.0f, 1.0f, 3); break;
            case 6: bench_modes_copy(1, 1, d16, 1); scaled_layer(src, RW, RH, 1.0f, 1.0066f, 0); break;
            case 7: bench_modes_copy(0, 0, d32, 0); bench_copy_tiles(src, 0, 0); break;
            case 8: rdp_sync_pipe(); rdp_color_image32w(d32, out_w); rdp_scissor(0, 0, out_w, out_h);
                rdp_other_modes(OM_HI_1CYC | OM_HI_NODITHER, OM_LO_BLEND);
                rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_PRIM, AC_ZERO, AC_ZERO, AC_ZERO, CC_PRIM);
                rdp_prim(0x40C08080u); rdp_fill_rect(0, 0, out_w, out_h); break;
            case 9: case 10: {
                rdp_sync_pipe(); rdp_color_image32w(d32, out_w); rdp_scissor(0, 0, out_w, out_h); prim_mode = 0; begin_shapes();
                C4 c = { 0.8f, 0.5f, 0.3f, 0.5f };
                float cx = out_w * 0.5f, cy = out_h * 0.5f, R = (float)out_w * 0.7f;
                if (t == 9) for (int k = 0; k < 120; k++) {           /* fan: about 2x screen coverage */
                    float a0 = (float)k * (6.2831853f / 60.0f), a1 = a0 + 6.2831853f / 60.0f;
                    RVtx a, b, cc; vset(&a, cx, cy, c); vset(&b, cx + R * m_cos(a0), cy + R * m_sin(a0), c); vset(&cc, cx + R * m_cos(a1), cy + R * m_sin(a1), c);
                    rdp_tri(&a, &b, &cc, TRI_SHADE);
                } else for (int k = 0; k < 400; k++) {                /* motion-vector-like short lines */
                    float x = (float)(k % 20) * out_w / 20.0f + 4, y = (float)(k / 20) * out_h / 20.0f + 4;
                    line(x, y, x + 6, y + 9, 1.2f, c, c);
                }
                prim_mode = 0; } break;
            case 11: rdp_sync_pipe();
                for (int k = 0; k < 63; k++) { int sx = (k * 37) % (RW - 30), sy = (k * 23) % (RH - 30); rdp_load_tile32w(src, RW, sx, sy, sx + 29, sy + 29); }
                break;
            case 12: {
                for (int k = 0; k < NV; k++) { FS[k] = (float)((k % NVX) * CELL_W); FT[k] = (float)((k / NVX) * CELL_H); }
                warp_wrap = 0; warp_pieces = 0; warp_budget = GX * GY * 4 + 64;
                warp_pass(src, d32, 0.98f); } break;
            }
            rdp_invalidate_tmem();
        }
        rdp_end();
        u32 t1 = plat_ticks();
        u32 clk, pipe, tm; plat_rdp_counters(&clk, &pipe, &tm);
        wall_ms[t] = (float)(s32)(t1 - t0) * (1000.0f / (float)(s32)TICKS_PER_SEC) / (float)reps;
        pipe_ms[t] = (float)(s32)pipe * (1000.0f / 62500000.0f) / (float)reps;
        tmem_ms[t] = (float)(s32)tm * (1000.0f / 62500000.0f) / (float)reps;
    }
    return ENGINE_BENCH_N;
}
/* ---- CPU benchmark helpers (app.c "CPU" page) */
/* ms per compute_mesh for bank preset idx, batched (scalar = 0) or forced scalar (scalar = 1), full grid */
float engine_bench_mesh(int idx, int scalar, int *batch_ok) {
    if (nbank == 0) return 0;
    idx = ((idx % nbank) + nbank) % nbank;
    Inst *in = old;
    blend_p = 1.0f;                   /* the spare instance is borrowed: no blend in progress */
    if (!inst_load(in, idx)) { *batch_ok = -1; return 0; }
    run_per_frame(in);
    *batch_ok = in->has_pp ? in->pp_batch.ok : -1;
    int ok = in->pp_batch.ok;
    if (scalar) in->pp_batch.ok = 0;
    in->pp_coarse = 0;
    compute_mesh(in);                 /* warm the caches */
    u32 t0 = plat_ticks();
    for (int r = 0; r < 4; r++) compute_mesh(in);
    u32 t1 = plat_ticks();
    in->pp_batch.ok = ok;
    in->valid = 0;
    return (float)(s32)(t1 - t0) * (1000.0f / (float)(s32)TICKS_PER_SEC) / 4.0f;
}
/* queue several full-screen blended 32bpp rectangles and start them (the CPU keeps running) */
void engine_rdp_busy_start(int fb32) {
    u32 d32 = plat_fb_phys(fb32);
    rdp_begin();
    rdp_sync_pipe(); rdp_color_image32w(d32, RW); rdp_scissor(0, 0, RW, RH);
    rdp_other_modes(OM_HI_1CYC | OM_HI_NODITHER, OM_LO_BLEND);
    rdp_combine(CC_SUBA_ZERO, CC_SUBB_ZERO, CC_MUL_ZERO, CC_PRIM, AC_ZERO, AC_ZERO, AC_ZERO, CC_PRIM);
    rdp_prim(0x40C08080u);
    for (int r = 0; r < 8; r++) rdp_fill_rect(0, 0, RW, RH);
    rdp_kick();
}
void engine_rdp_busy_end(void) { rdp_end(); }
/* wall ms for one warp pass with zoom-out + rotation and wrapping (mip pieces, seam splits) */
#ifndef BENCH_WZ
#define BENCH_WZ 1.7f
#endif
float engine_bench_warp(int fb32) {
    u32 src = plat_fb_phys(g_fb_feedback[fb_cur]), d32 = plat_fb_phys(fb32);
    float cx = RW * 0.5f, cy = RH * 0.5f, ca = m_cos(0.3f), sa = m_sin(0.3f);
    for (int k = 0; k < NV; k++) {
        float x = (float)((k % NVX) * CELL_W) - cx, y = (float)((k / NVX) * CELL_H) - cy;
        FS[k] = cx + (x * ca - y * sa) * BENCH_WZ + 13.0f; FT[k] = cy + (x * sa + y * ca) * BENCH_WZ + 7.0f;
    }
    static float fs0[NV_MAX], ft0[NV_MAX];
    for (int k = 0; k < NV; k++) { fs0[k] = FS[k]; ft0[k] = FT[k]; }
    rdp_begin(); warp_wrap = 1; warp_pieces = 0; warp_budget = 900; warp_pass(src, d32, 0.98f); rdp_end();   /* asks for mips */
    u32 t0 = plat_ticks();
    rdp_begin();
    for (int r = 0; r < 2; r++) {
        for (int k = 0; k < NV; k++) { FS[k] = fs0[k]; FT[k] = ft0[k]; }
        warp_wrap = 1; warp_pieces = 0; warp_budget = 900;
        warp_pass(src, d32, 0.98f);
        rdp_invalidate_tmem();
    }
    rdp_end();
    u32 t1 = plat_ticks();
    return (float)(s32)(t1 - t0) * (1000.0f / (float)(s32)TICKS_PER_SEC) / 2.0f;
}
void engine_clear16(int fb) {
    rdp_begin();
    rdp_sync_pipe(); rdp_color_image16w(plat_fb_phys(fb), SCR_W); rdp_scissor(0, 0, SCR_W, SCR_H);
    rdp_other_modes(OM_HI_FILL, 0); rdp_fill_color(0x10C710C7u); rdp_fill_rect(0, 0, SCR_W - 1, SCR_H - 1);
    rdp_end();
}

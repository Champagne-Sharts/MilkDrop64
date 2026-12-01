/* RDP command builder: streams commands through two 8 KB chunks so the RDP
   executes one while the CPU fills the other. Triangle setup = libdragon CPU-path maths. */
#include "rdp.h"
#include "plat.h"
#include "mathf.h"

#ifndef LDCACHE
#define LDCACHE 1
#endif
#define CHUNK_WORDS 512           /* 2 KB: two chunks stay resident in the 8 KB D-cache */
static u32 chunk[2][CHUNK_WORDS] __attribute__((aligned(16)));
static int cur, pos;
static u32 frame_bytes;

static u32 ld_img; static int ld_w, ld_sl, ld_tl, ld_sh, ld_th, ld_valid;
u32 g_rdp_loads_skipped;
void rdp_begin(void) { pos = 0; frame_bytes = 0; ld_valid = 0; }
void rdp_invalidate_tmem(void) { ld_valid = 0; }
void rdp_sync_full_wait_reset(void) { plat_rdp_counters_clear(); }

static void flush_chunk(void) {
    if (!pos) return;
    plat_rdp_submit(chunk[cur], (u32)pos * 4);
    frame_bytes += (u32)pos * 4;
    plat_rdp_wait_switch();       /* RDP now reads chunk[cur]; chunk[cur^1] is free */
    cur ^= 1; pos = 0;
}
static inline u32 *reserve(int words) {
    if (pos + words > CHUNK_WORDS) flush_chunk();
    u32 *p = &chunk[cur][pos];
    pos += words;
    return p;
}
HOT_SHAPE void rdp_w(u32 hi, u32 lo) { u32 *p = reserve(2); p[0] = hi; p[1] = lo; }
void rdp_kick(void) { flush_chunk(); }      /* hand what is queued to the RDP without waiting for it */
void rdp_end(void) {
    rdp_w(0x29000000u, 0);        /* SYNC_FULL */
    flush_chunk();
    plat_rdp_wait_done();
}
u32 rdp_bytes_this_frame(void) { return frame_bytes + (u32)pos * 4; }

void rdp_sync_pipe(void) { rdp_w(0x27000000u, 0); }
void rdp_sync_tile(void) { rdp_w(0x28000000u, 0); }
void rdp_sync_load(void) { rdp_w(0x26000000u, 0); }
void rdp_color_image32(u32 phys) { rdp_w(0x3F000000u | (0u << 21) | (3u << 19) | (SCR_W - 1), phys); }
void rdp_color_image16w(u32 phys, int width) { rdp_w(0x3F000000u | (0u << 21) | (2u << 19) | (u32)(width - 1), phys); }
void rdp_color_image32w(u32 phys, int width) { rdp_w(0x3F000000u | (0u << 21) | (3u << 19) | (u32)(width - 1), phys); }
void rdp_scissor(int x0, int y0, int x1, int y1) {
    rdp_w(0x2D000000u | ((u32)(x0 * 4) << 12) | (u32)(y0 * 4), ((u32)(x1 * 4) << 12) | (u32)(y1 * 4));
}
void rdp_other_modes(u32 hi, u32 lo) { rdp_w(0x2F000000u | (hi & 0x00FFFFFFu), lo); }
void rdp_combine(int a, int b, int c, int d, int aa, int ab, int ac, int ad) {
    u32 hi = 0x3C000000u | ((u32)a << 20) | ((u32)c << 15) | ((u32)aa << 12) | ((u32)ac << 9) | ((u32)a << 5) | (u32)c;
    u32 lo = ((u32)b << 28) | ((u32)b << 24) | ((u32)aa << 21) | ((u32)ac << 18) | ((u32)d << 15) |
             ((u32)ab << 12) | ((u32)ad << 9) | ((u32)d << 6) | ((u32)ab << 3) | (u32)ad;
    rdp_w(hi, lo);
}
void rdp_prim(u32 rgba) { rdp_w(0x3A000000u, rgba); }
void rdp_env(u32 rgba) { rdp_w(0x3B000000u, rgba); }
void rdp_fill_color(u32 rgba) { rdp_w(0x37000000u, rgba); }
void rdp_fill_rect(int x0, int y0, int x1, int y1) {
    rdp_w(0x36000000u | ((u32)(x1 * 4) << 12) | (u32)(y1 * 4), ((u32)(x0 * 4) << 12) | (u32)(y0 * 4));
}

HOT_WARP void rdp_load_tile32(u32 img_phys, int sl, int tl, int sh, int th) { rdp_load_tile32w(img_phys, SCR_W, sl, tl, sh, th); }
HOT_WARP void rdp_load_tile32w(u32 img_phys, int img_w, int sl, int tl, int sh, int th) {
    /* the RDP loads 32-bit texels about twice as fast when the window starts on an even texel and
       has an even width (console benchmark): widen by a texel when that still fits TMEM */
    if (sl & 1) { if (rdp_tmem_fits32(sh - sl + 2, th - tl + 1)) sl--; }
    if (((sh - sl + 1) & 1) && sh + 1 < img_w && rdp_tmem_fits32(sh - sl + 2, th - tl + 1)) sh++;
    if (LDCACHE && ld_valid && img_phys == ld_img && img_w == ld_w && sl >= ld_sl && sh <= ld_sh && tl >= ld_tl && th <= ld_th) {
        g_rdp_loads_skipped++;               /* already in TMEM (tile 0 still describes it) */
        return;
    }
    ld_valid = 1; ld_img = img_phys; ld_w = img_w; ld_sl = sl; ld_tl = tl; ld_sh = sh; ld_th = th;
    int w = sh - sl + 1;
    u32 line = (u32)((w * 2 + 7) >> 3);
    rdp_sync_load();
    rdp_sync_tile();
    rdp_w(0x3D000000u | (0u << 21) | (3u << 19) | (u32)(img_w - 1), img_phys);      /* texture image */
    rdp_w(0x35000000u | (0u << 21) | (3u << 19) | (line << 9) | 0u, 7u << 24);       /* tile 7 = load */
    rdp_w(0x34000000u | ((u32)(sl * 4) << 12) | (u32)(tl * 4),
          (7u << 24) | ((u32)(sh * 4) << 12) | (u32)(th * 4));                       /* load tile */
    rdp_sync_tile();
    /* tile 0 = render: RGBA32, clamp both axes (cs/ct), no mask */
    rdp_w(0x35000000u | (0u << 21) | (3u << 19) | (line << 9) | 0u, (0u << 24) | (1u << 19) | (1u << 9));
    rdp_w(0x32000000u | ((u32)(sl * 4) << 12) | (u32)(tl * 4),
          (0u << 24) | ((u32)(sh * 4) << 12) | (u32)(th * 4));                       /* tile size */
}

/* a 2^lw x 2^lh RGBA32 image (at most 1024 texels) into TMEM; tile 0 wraps on both axes */
void rdp_load_wrap32(u32 img_phys, int lw, int lh) {
    int w = 1 << lw, h = 1 << lh;
    u32 line = (u32)((w * 2 + 7) >> 3);
    ld_valid = 0;
    rdp_sync_load();
    rdp_sync_tile();
    rdp_w(0x3D000000u | (0u << 21) | (3u << 19) | (u32)(w - 1), img_phys);
    rdp_w(0x35000000u | (0u << 21) | (3u << 19) | (line << 9) | 0u, 7u << 24);
    rdp_w(0x34000000u, (7u << 24) | ((u32)((w - 1) * 4) << 12) | (u32)((h - 1) * 4));
    rdp_sync_tile();
    rdp_w(0x35000000u | (0u << 21) | (3u << 19) | (line << 9) | 0u, (0u << 24) | ((u32)lh << 14) | ((u32)lw << 4));
    rdp_w(0x32000000u, (0u << 24) | ((u32)((w - 1) * 4) << 12) | (u32)((h - 1) * 4));
}

#if defined(__mips__)
static inline float fabs_fpu(float x) { float r; __asm__("abs.s %0, %1" : "=f"(r) : "f"(x)); return r; }
/* round-to-nearest conversion (FCSR default mode); caller guarantees |f * 65536| < 2^31 */
static inline u32 s1516_fast(float f) {
    float v = f * 65536.0f, r; s32 i;
    __asm__("cvt.w.s %0, %1" : "=f"(r) : "f"(v));
    __asm__("mfc1 %0, %1" : "=r"(i) : "f"(r));
    return (u32)i;
}
#else
static inline float fabs_fpu(float x) { return x < 0 ? -x : x; }
static inline u32 s1516_fast(float f) { float v = f * 65536.0f; v += (v >= 0.0f) ? 0.5f : -0.5f; return (u32)(s32)v; }
#endif
static inline u32 s1516(float f) {
    /* round to nearest (keeps exact gradients exact), clamped so trunc.w.s can never trap */
    float v = f * 65536.0f;
    if (!(v > -2147483000.0f)) v = (v != v) ? 0.0f : -2147483000.0f;
    if (v > 2147483000.0f) v = 2147483000.0f;
    v += (v >= 0.0f) ? 0.5f : -0.5f;
    return (u32)(s32)v;
}
static inline u32 cv1516(float f) { return fabs_fpu(f) < 30000.0f ? s1516_fast(f) : s1516(f); }   /* checked fast path */

void rdp_texrect(int x0, int y0, int x1, int y1, float s, float t, float dsdx, float dtdy) {
    if (x1 <= x0 || y1 <= y0) return;
    s32 S = f2i(s * 32.0f), T = f2i(t * 32.0f);
    s32 DS = f2i(dsdx * 1024.0f), DT = f2i(dtdy * 1024.0f);
    u32 *p = reserve(4);
    p[0] = 0x24000000u | ((u32)(x1 * 4) << 12) | (u32)(y1 * 4);
    p[1] = (0u << 24) | ((u32)(x0 * 4) << 12) | (u32)(y0 * 4);
    p[2] = ((u32)(S & 0xFFFF) << 16) | (u32)(T & 0xFFFF);
    p[3] = ((u32)(DS & 0xFFFF) << 16) | (u32)(DT & 0xFFFF);
}

#define SWP(a, b) do { const RVtx *_t = a; a = b; b = _t; } while (0)
/* Thin flat-coloured parallelogram with horizontal top/bottom edges: one RDP
   triangle command instead of two triangles. Used for lines. */
static inline float q4floor(float x) { return (float)((s32)(x * 4.0f + 65536.0f) - 65536) * 0.25f; }
void rdp_trap(float yt, float yb, float xl, float w, float slope, float r, float g, float b, float a) {
    yt = q4floor(yt); yb = q4floor(yb);
    if (yb < yt + 0.25f) yb = yt + 0.25f;
    float fy = (float)((s32)(yt + 4096.0f) - 4096) - yt;
    float xh = xl + fy * slope, xm = xh + w, xL = xl + (yb - yt) * slope + w;
    u32 *p = reserve(24);
    s32 it = f2i(yt * 4.0f), ib = f2i(yb * 4.0f);
    p[0] = (0x0Cu << 24) | (1u << 23) | ((u32)ib & 0x3FFF);
    p[1] = (((u32)ib & 0x3FFF) << 16) | ((u32)it & 0x3FFF);
    u32 sl = s1516(slope);
    p[2] = s1516(xL); p[3] = sl; p[4] = s1516(xh); p[5] = sl; p[6] = s1516(xm); p[7] = sl;
    u32 R = s1516(r), G = s1516(g), B = s1516(b), A = s1516(a);
    p[8] = (R & 0xFFFF0000u) | (G >> 16); p[9] = (B & 0xFFFF0000u) | (A >> 16);
    p[12] = (R << 16) | (G & 0xFFFF);     p[13] = (B << 16) | (A & 0xFFFF);
    p[10] = p[11] = p[14] = p[15] = p[16] = p[17] = p[18] = p[19] = p[20] = p[21] = p[22] = p[23] = 0;
}
/* One horizontal band of a convex polygon, flat colour: left edge (x at the band top, slope)
   and right edge. A single RDP triangle command with YM = YL. */
HOT_SHAPE void rdp_band(float yt, float yb, float xl, float sl, float xr, float sr, float r, float g, float b, float a) {
    float yts = q4floor(yt), ybs = q4floor(yb);
    if (ybs <= yts) return;
    xl += (yts - yt) * sl; xr += (yts - yt) * sr;            /* edges at the snapped top */
    float fy = (float)((s32)(yts + 4096.0f) - 4096) - yts;
    u32 *p = reserve(24);
    s32 it = f2i(yts * 4.0f), ib = f2i(ybs * 4.0f);
    p[0] = (0x0Cu << 24) | (1u << 23) | ((u32)ib & 0x3FFF);
    p[1] = (((u32)ib & 0x3FFF) << 16) | ((u32)it & 0x3FFF);
    p[2] = s1516(xr + (ybs - yts) * sr); p[3] = s1516(sr);
    p[4] = s1516(xl + fy * sl); p[5] = s1516(sl);
    p[6] = s1516(xr + fy * sr); p[7] = s1516(sr);
    u32 R = s1516(r), G = s1516(g), B = s1516(b), A = s1516(a);
    p[8] = (R & 0xFFFF0000u) | (G >> 16); p[9] = (B & 0xFFFF0000u) | (A >> 16);
    p[12] = (R << 16) | (G & 0xFFFF);     p[13] = (B << 16) | (A & 0xFFFF);
    p[10] = p[11] = p[14] = p[15] = p[16] = p[17] = p[18] = p[19] = p[20] = p[21] = p[22] = p[23] = 0;
}
HOT_SHAPE void rdp_tri(const RVtx *v1, const RVtx *v2, const RVtx *v3, int flags) {
    if (v1->y > v2->y) SWP(v1, v2);
    if (v2->y > v3->y) SWP(v2, v3);
    if (v1->y > v2->y) SWP(v1, v2);
    float y1 = q4floor(v1->y), y2 = q4floor(v2->y), y3 = q4floor(v3->y);
    float x1 = v1->x, x2 = v2->x, x3 = v3->x;
    float hx = x3 - x1, hy = y3 - y1, mx = x2 - x1, my = y2 - y1, lx = x3 - x2, ly = y3 - y2;
    float nz = hx * my - hy * mx;
    if (nz > -0.0625f && nz < 0.0625f) return;           /* degenerate sliver */
    u32 lft = nz < 0 ? 1u : 0u;
    float ish = (hy != 0.0f) ? hx / hy : 0.0f;
    float ism = (my != 0.0f) ? mx / my : 0.0f;
    float isl = (ly != 0.0f) ? lx / ly : 0.0f;
    float fy = (float)((s32)(y1 + 4096.0f) - 4096) - y1;
    float xh = x1 + fy * ish, xm = x1 + fy * ism, xl = x2;
    u32 cmd = 0x08u | ((flags & TRI_SHADE) ? 4u : 0u) | ((flags & TRI_TEX) ? 2u : 0u);
    int words = 8 + ((flags & TRI_SHADE) ? 16 : 0) + ((flags & TRI_TEX) ? 16 : 0);
    u32 *p = reserve(words);
    s32 iy1 = f2i(y1 * 4.0f), iy2 = f2i(y2 * 4.0f), iy3 = f2i(y3 * 4.0f);
    p[0] = (cmd << 24) | (lft << 23) | ((u32)iy3 & 0x3FFF);
    p[1] = (((u32)iy2 & 0x3FFF) << 16) | ((u32)iy1 & 0x3FFF);
    p[2] = cv1516(xl); p[3] = cv1516(isl);
    p[4] = cv1516(xh); p[5] = cv1516(ish);
    p[6] = cv1516(xm); p[7] = cv1516(ism);
    p += 8;
    float attr = -1.0f / nz;
    if ((flags & TRI_SHADE) && v1->r == v2->r && v1->r == v3->r && v1->g == v2->g && v1->g == v3->g &&
        v1->b == v2->b && v1->b == v3->b && v1->a == v2->a && v1->a == v3->a) {
        /* flat colour: no gradients to compute */
        u32 r = cv1516(v1->r), g = cv1516(v1->g), b = cv1516(v1->b), a = cv1516(v1->a);
        p[0] = (r & 0xFFFF0000u) | (g >> 16); p[1] = (b & 0xFFFF0000u) | (a >> 16);
        p[4] = (r << 16) | (g & 0xFFFF);      p[5] = (b << 16) | (a & 0xFFFF);
        p[2] = p[3] = p[6] = p[7] = p[8] = p[9] = p[10] = p[11] = p[12] = p[13] = p[14] = p[15] = 0;
        p += 16;
    } else if (flags & TRI_SHADE) {
        const float a1[4] = { v1->r, v1->g, v1->b, v1->a };
        const float a2[4] = { v2->r, v2->g, v2->b, v2->a };
        const float a3[4] = { v3->r, v3->g, v3->b, v3->a };
        u32 fin[4], fdx[4], fde[4], fdy[4];
        for (int i = 0; i < 4; i++) {
            float m = a2[i] - a1[i], h = a3[i] - a1[i];
            float ddx = (hy * m - my * h) * attr;
            float ddy = (mx * h - hx * m) * attr;
            float dde = ddy + ddx * ish;
            fin[i] = cv1516(a1[i] + fy * dde); fdx[i] = cv1516(ddx); fde[i] = cv1516(dde); fdy[i] = cv1516(ddy);
        }
        p[0] = (fin[0] & 0xFFFF0000u) | (fin[1] >> 16);  p[1] = (fin[2] & 0xFFFF0000u) | (fin[3] >> 16);
        p[2] = (fdx[0] & 0xFFFF0000u) | (fdx[1] >> 16);  p[3] = (fdx[2] & 0xFFFF0000u) | (fdx[3] >> 16);
        p[4] = (fin[0] << 16) | (fin[1] & 0xFFFF);       p[5] = (fin[2] << 16) | (fin[3] & 0xFFFF);
        p[6] = (fdx[0] << 16) | (fdx[1] & 0xFFFF);       p[7] = (fdx[2] << 16) | (fdx[3] & 0xFFFF);
        p[8] = (fde[0] & 0xFFFF0000u) | (fde[1] >> 16);  p[9] = (fde[2] & 0xFFFF0000u) | (fde[3] >> 16);
        p[10] = (fdy[0] & 0xFFFF0000u) | (fdy[1] >> 16); p[11] = (fdy[2] & 0xFFFF0000u) | (fdy[3] >> 16);
        p[12] = (fde[0] << 16) | (fde[1] & 0xFFFF);      p[13] = (fde[2] << 16) | (fde[3] & 0xFFFF);
        p[14] = (fdy[0] << 16) | (fdy[1] & 0xFFFF);      p[15] = (fdy[2] << 16) | (fdy[3] & 0xFFFF);
        p += 16;
    }
    if (flags & TRI_TEX) {
        const float a1[2] = { v1->s * 32.0f, v1->t * 32.0f };
        const float a2[2] = { v2->s * 32.0f, v2->t * 32.0f };
        const float a3[2] = { v3->s * 32.0f, v3->t * 32.0f };
        u32 fin[2], fdx[2], fde[2], fdy[2];
        for (int i = 0; i < 2; i++) {
            float m = a2[i] - a1[i], h = a3[i] - a1[i];
            float ddx = (hy * m - my * h) * attr;
            float ddy = (mx * h - hx * m) * attr;
            float dde = ddy + ddx * ish;
            fin[i] = cv1516(a1[i] + fy * dde); fdx[i] = cv1516(ddx); fde[i] = cv1516(dde); fdy[i] = cv1516(ddy);
        }
        p[0] = (fin[0] & 0xFFFF0000u) | (fin[1] >> 16);  p[1] = 0;
        p[2] = (fdx[0] & 0xFFFF0000u) | (fdx[1] >> 16);  p[3] = 0;
        p[4] = (fin[0] << 16) | (fin[1] & 0xFFFF);       p[5] = 0;
        p[6] = (fdx[0] << 16) | (fdx[1] & 0xFFFF);       p[7] = 0;
        p[8] = (fde[0] & 0xFFFF0000u) | (fde[1] >> 16);  p[9] = 0;
        p[10] = (fdy[0] & 0xFFFF0000u) | (fdy[1] >> 16); p[11] = 0;
        p[12] = (fde[0] << 16) | (fde[1] & 0xFFFF);      p[13] = 0;
        p[14] = (fdy[0] << 16) | (fdy[1] & 0xFFFF);      p[15] = 0;
    }
}

/* Fast path for an axis-aligned cell [x0,x1]x[y0,y1] (y on the 1/4 grid) split along the
   TL-BR diagonal into two textured triangles. Same coefficients rdp_tri would produce. */
static HOT_WARP NOINLINE void put_tex(u32 *p, float s, float t, float dsdx, float dtdx, float dsde, float dtde, float dsdy, float dtdy) {
    u32 fs, ft, xs, xt, es, et, ys, yt;
    /* values are in 1/32 texels; anything within +-30000 converts without range checks */
    #define FA(x) fabs_fpu(x)
    float m = FA(s) + FA(t) + FA(dsdx) + FA(dtdx) + FA(dsde) + FA(dtde) + FA(dsdy) + FA(dtdy);
    #undef FA
    if (m < 30000.0f) {
        fs = s1516_fast(s); ft = s1516_fast(t); xs = s1516_fast(dsdx); xt = s1516_fast(dtdx);
        es = s1516_fast(dsde); et = s1516_fast(dtde); ys = s1516_fast(dsdy); yt = s1516_fast(dtdy);
    } else {
        fs = s1516(s); ft = s1516(t); xs = s1516(dsdx); xt = s1516(dtdx); es = s1516(dsde); et = s1516(dtde); ys = s1516(dsdy); yt = s1516(dtdy);
    }
    p[0] = (fs & 0xFFFF0000u) | (ft >> 16);  p[1] = 0;
    p[2] = (xs & 0xFFFF0000u) | (xt >> 16);  p[3] = 0;
    p[4] = (fs << 16) | (ft & 0xFFFF);       p[5] = 0;
    p[6] = (xs << 16) | (xt & 0xFFFF);       p[7] = 0;
    p[8] = (es & 0xFFFF0000u) | (et >> 16);  p[9] = 0;
    p[10] = (ys & 0xFFFF0000u) | (yt >> 16); p[11] = 0;
    p[12] = (es << 16) | (et & 0xFFFF);      p[13] = 0;
    p[14] = (ys << 16) | (yt & 0xFFFF);      p[15] = 0;
}
HOT_WARP void rdp_cell_tex(float x0, float y0, float x1, float y1,
                  float s00, float t00, float s10, float t10, float s01, float t01, float s11, float t11) {
    float w = x1 - x0, h = y1 - y0;
    float iw = 1.0f / w, ih = 1.0f / h, ish = w * ih;
    float fy = (float)(int)y0 - y0;                  /* y0 >= 0 */
    s32 iy0 = (s32)(y0 * 4.0f), iy1 = (s32)(y1 * 4.0f);
    s00 *= 32.0f; t00 *= 32.0f; s10 *= 32.0f; t10 *= 32.0f; s01 *= 32.0f; t01 *= 32.0f; s11 *= 32.0f; t11 *= 32.0f;
    u32 *p = reserve(48);
    /* A: TL, TR, BR.  major TL->BR (left), low edge TR->BR vertical */
    {
        float dsdx = (s10 - s00) * iw, dtdx = (t10 - t00) * iw;
        float dsdy = (s11 - s10) * ih, dtdy = (t11 - t10) * ih;
        float dsde = dsdy + dsdx * ish, dtde = dtdy + dtdx * ish;
        p[0] = (0x0Au << 24) | (1u << 23) | ((u32)iy1 & 0x3FFF);
        p[1] = (((u32)iy0 & 0x3FFF) << 16) | ((u32)iy0 & 0x3FFF);
        p[2] = s1516(x1); p[3] = 0;
        p[4] = s1516(x0 + fy * ish); p[5] = s1516(ish);
        p[6] = s1516(x0); p[7] = 0;
        put_tex(p + 8, s00 + fy * dsde, t00 + fy * dtde, dsdx, dtdx, dsde, dtde, dsdy, dtdy);
    }
    p += 24;
    /* B: TL, BR, BL.  major TL->BL vertical (left), mid TL->BR */
    {
        float dsdx = (s11 - s01) * iw, dtdx = (t11 - t01) * iw;
        float dsdy = (s01 - s00) * ih, dtdy = (t01 - t00) * ih;
        p[0] = (0x0Au << 24) | (1u << 23) | ((u32)iy1 & 0x3FFF);
        p[1] = (((u32)iy1 & 0x3FFF) << 16) | ((u32)iy0 & 0x3FFF);
        p[2] = s1516(x1); p[3] = 0;
        p[4] = s1516(x0); p[5] = 0;
        p[6] = s1516(x0 + fy * ish); p[7] = s1516(ish);
        put_tex(p + 8, s00 + fy * dsdy, t00 + fy * dtdy, dsdx, dtdx, dsdy, dtdy, dsdy, dtdy);
    }
}

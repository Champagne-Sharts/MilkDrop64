/* Reference RDP rasterizer (subset): 32bpp and 16bpp (RGBA5551, magic-square dither) colour images, 1-cycle and fill modes,
   shaded / textured triangles, texture rectangles, LOAD_TILE of 32bpp RGBA into TMEM,
   3-point "bilinear" filter, colour combiner (a-b)*c+d, blender (alpha blend).
   Used by the PC harness and the test emulator. RDRAM is big-endian bytes. */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "rdp_ref.h"

static uint8_t *ram; static uint32_t ramsz;
static uint8_t tmem[4096];
static uint32_t ci_addr, ci_width, ci_size;
static uint32_t ti_addr, ti_width, ti_size;
static int sc_x0, sc_y0, sc_x1, sc_y1;
static uint32_t om_hi, om_lo;
static int cc[8];          /* a,b,c,d (rgb), aa,ab,ac,ad (alpha) for cycle 0 */
static uint32_t prim, env, fillc, blendc;
static struct { int fmt, size, line, tmem, sl, tl, sh, th, cs, ct; } tile[8];
static uint32_t rng = 12345;
rdpref_stats_t rdpref_stats;

void rdpref_init(uint8_t *rdram, uint32_t size) { ram = rdram; ramsz = size; memset(tmem, 0, sizeof tmem); }

static inline uint32_t rd32(uint32_t a) {
    a &= 0x00FFFFFF; if (a + 4 > ramsz) return 0;
    return ((uint32_t)ram[a] << 24) | ((uint32_t)ram[a+1] << 16) | ((uint32_t)ram[a+2] << 8) | ram[a+3];
}
static inline void wr32(uint32_t a, uint32_t v) {
    a &= 0x00FFFFFF; if (a + 4 > ramsz) { rdpref_stats.bad_writes++; return; }
    ram[a] = v >> 24; ram[a+1] = v >> 16; ram[a+2] = v >> 8; ram[a+3] = v;
}
static inline int sx(uint32_t v, int bits) { int s = 32 - bits; return (int32_t)(v << s) >> s; }

typedef struct { int r, g, b, a; } col_t;
static inline int chan(uint32_t c, int ch) { return (int)((c >> (24 - 8 * ch)) & 255); }
static inline col_t unpack(uint32_t c) { col_t o = { (int)(c >> 24), (int)((c >> 16) & 255), (int)((c >> 8) & 255), (int)(c & 255) }; return o; }

static col_t texel32(int ti, int s, int t) {
    int base = tile[ti].tmem * 8 + t * tile[ti].line * 8 + s * 2;
    int lo = base & 0x7FF;
    col_t c = { tmem[lo], tmem[lo + 1], tmem[0x800 + lo], tmem[0x800 + lo + 1] };
    return c;
}
/* s5,t5 = coordinates in 1/32 texel units (s10.5) */
static col_t sample(int ti, int s5, int t5) {
    s5 -= tile[ti].sl << 5; t5 -= tile[ti].tl << 5;
    int smax = (tile[ti].sh - tile[ti].sl) << 5, tmax = (tile[ti].th - tile[ti].tl) << 5;
    if (tile[ti].cs || 1) { if (s5 < 0) s5 = 0; if (s5 > smax) s5 = smax; }
    if (tile[ti].ct || 1) { if (t5 < 0) t5 = 0; if (t5 > tmax) t5 = tmax; }
    int si = s5 >> 5, tj = t5 >> 5, fs = s5 & 31, ft = t5 & 31;
    int bilerp = (om_hi >> 13) & 1;
    col_t c00 = texel32(ti, si, tj);
    if (!bilerp || (fs == 0 && ft == 0)) return c00;
    col_t c10 = texel32(ti, si + 1, tj), c01 = texel32(ti, si, tj + 1), c11 = texel32(ti, si + 1, tj + 1), o;
    if (fs + ft < 32) {   /* upper-left triangle */
        o.r = c00.r + ((fs * (c10.r - c00.r) + ft * (c01.r - c00.r) + 16) >> 5);
        o.g = c00.g + ((fs * (c10.g - c00.g) + ft * (c01.g - c00.g) + 16) >> 5);
        o.b = c00.b + ((fs * (c10.b - c00.b) + ft * (c01.b - c00.b) + 16) >> 5);
        o.a = c00.a + ((fs * (c10.a - c00.a) + ft * (c01.a - c00.a) + 16) >> 5);
    } else {
        int is = 32 - fs, it = 32 - ft;
        o.r = c11.r + ((is * (c01.r - c11.r) + it * (c10.r - c11.r) + 16) >> 5);
        o.g = c11.g + ((is * (c01.g - c11.g) + it * (c10.g - c11.g) + 16) >> 5);
        o.b = c11.b + ((is * (c01.b - c11.b) + it * (c10.b - c11.b) + 16) >> 5);
        o.a = c11.a + ((is * (c01.a - c11.a) + it * (c10.a - c11.a) + 16) >> 5);
    }
    return o;
}

static inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }
static int cc_suba(int sel, int ch, col_t tx, col_t sh) {
    switch (sel) {
    case 1: case 2: return (&tx.r)[ch];
    case 3: return chan(prim, ch);
    case 4: return (&sh.r)[ch];
    case 5: return chan(env, ch);
    case 6: return 256;
    case 7: rng = rng * 1103515245u + 12345u; return (rng >> 16) & 255;
    default: return 0;
    }
}
static int cc_subb(int sel, int ch, col_t tx, col_t sh) {
    switch (sel) {
    case 1: case 2: return (&tx.r)[ch];
    case 3: return chan(prim, ch);
    case 4: return (&sh.r)[ch];
    case 5: return chan(env, ch);
    default: return 0;
    }
}
static int cc_mul(int sel, int ch, col_t tx, col_t sh) {
    switch (sel) {
    case 1: case 2: return (&tx.r)[ch];
    case 3: return chan(prim, ch);
    case 4: return (&sh.r)[ch];
    case 5: return chan(env, ch);
    case 8: case 9: return tx.a;
    case 10: return unpack(prim).a;
    case 11: return sh.a;
    case 12: return unpack(env).a;
    default: return 0;
    }
}
static int cc_add(int sel, int ch, col_t tx, col_t sh) {
    switch (sel) {
    case 1: case 2: return (&tx.r)[ch];
    case 3: return chan(prim, ch);
    case 4: return (&sh.r)[ch];
    case 5: return chan(env, ch);
    case 6: return 256;
    default: return 0;
    }
}
static int ac_in(int sel, col_t tx, col_t sh, int is_mul) {
    switch (sel) {
    case 0: return is_mul ? 0 : 0;
    case 1: case 2: return tx.a;
    case 3: return unpack(prim).a;
    case 4: return sh.a;
    case 5: return unpack(env).a;
    case 6: return is_mul ? 0 : 256;
    default: return 0;
    }
}
static col_t combine(col_t tx, col_t sh) {
    col_t o; int *oc = &o.r;
    for (int ch = 0; ch < 3; ch++) {
        int a = cc_suba(cc[0], ch, tx, sh), b = cc_subb(cc[1], ch, tx, sh), c = cc_mul(cc[2], ch, tx, sh), d = cc_add(cc[3], ch, tx, sh);
        oc[ch] = clamp255(((a - b) * c + (d << 8) + 0x80) >> 8);
    }
    int a = ac_in(cc[4], tx, sh, 0), b = ac_in(cc[5], tx, sh, 0), c = ac_in(cc[6], tx, sh, 1), d = ac_in(cc[7], tx, sh, 0);
    o.a = clamp255(((a - b) * c + (d << 8) + 0x80) >> 8);
    return o;
}

static inline uint32_t rd16(uint32_t a) { a &= 0x00FFFFFF; if (a + 2 > ramsz) return 0; return ((uint32_t)ram[a] << 8) | ram[a + 1]; }
static inline void wr16(uint32_t a, uint32_t v) { a &= 0x00FFFFFF; if (a + 2 > ramsz) { rdpref_stats.bad_writes++; return; } ram[a] = v >> 8; ram[a + 1] = v; }
static const int magic_sq[4][4] = { {0,6,1,7}, {4,2,5,3}, {3,5,2,4}, {7,1,6,0} };
static int cur_tex;                        /* the primitive being drawn samples a texture */
static void put_pixel(int x, int y, col_t c) {
    if (x < sc_x0 || x >= sc_x1 || y < sc_y0 || y >= sc_y1) return;
    if (x < 0 || x >= (int)ci_width || y < 0) return;
    rdpref_stats.pixels++;
    if (cur_tex) rdpref_stats.px_tex++;
    if (om_lo & 0x4000) rdpref_stats.px_blend++;
    if (ci_size == 2) {
        rdpref_stats.px16++;
        uint32_t addr = ci_addr + ((uint32_t)y * ci_width + (uint32_t)x) * 2;
        if (om_lo & 0x4000) {
            rdpref_stats.px_blend16++;
            uint32_t m = rd16(addr);
            int mr = (int)((m >> 11) & 31) << 3, mg = (int)((m >> 6) & 31) << 3, mb = (int)((m >> 1) & 31) << 3;
            int m1b = c.a >> 3, m2b = ((255 - c.a) >> 3) + 1;
            c.r = clamp255((c.r * m1b + mr * m2b) >> 5); c.g = clamp255((c.g * m1b + mg * m2b) >> 5); c.b = clamp255((c.b * m1b + mb * m2b) >> 5);
        }
        int d = ((om_hi >> 6) & 3) == 3 ? 0 : magic_sq[y & 3][x & 3];
        int r = clamp255(c.r + d) >> 3, g = clamp255(c.g + d) >> 3, b = clamp255(c.b + d) >> 3;
        wr16(addr, (uint32_t)((r << 11) | (g << 6) | (b << 1) | 1));
        return;
    }
    rdpref_stats.px32++;
    uint32_t addr = ci_addr + ((uint32_t)y * ci_width + (uint32_t)x) * 4;
    if (om_lo & 0x4000) {        /* force_blend: P*A + M*(1-A) (the only blend mode we use) */
        uint32_t m = rd32(addr);
        int m1b = c.a >> 3, m2b = ((255 - c.a) >> 3) + 1;
        int mr = m >> 24, mg = (m >> 16) & 255, mb = (m >> 8) & 255;
        c.r = clamp255((c.r * m1b + mr * m2b) >> 5);
        c.g = clamp255((c.g * m1b + mg * m2b) >> 5);
        c.b = clamp255((c.b * m1b + mb * m2b) >> 5);
    }
    wr32(addr, ((uint32_t)c.r << 24) | ((uint32_t)c.g << 16) | ((uint32_t)c.b << 8) | 0xE0u);
}

static void tri(const uint32_t *w, int shade, int tex) {
    rdpref_stats.tris++; cur_tex = tex;
    int blend_prim = (om_lo & 0x4000) != 0;
    if (blend_prim) rdpref_stats.tris_blend++;
    int lft = (w[0] >> 23) & 1;
    float YL = sx(w[0], 14) / 4.0f, YM = sx(w[1] >> 16, 14) / 4.0f, YH = sx(w[1], 14) / 4.0f;
    float XL = (int32_t)w[2] / 65536.0f, DXL = (int32_t)w[3] / 65536.0f;
    float XH = (int32_t)w[4] / 65536.0f, DXH = (int32_t)w[5] / 65536.0f;
    float XM = (int32_t)w[6] / 65536.0f, DXM = (int32_t)w[7] / 65536.0f;
    const uint32_t *p = w + 8;
    double at[6], adx[6], ady[6];  /* r g b a s t */
    int na = 0;
    if (shade) {
        for (int i = 0; i < 4; i++) {
            int wi = i >> 1, hi = !(i & 1);
            #define FIX(a, b) (hi ? (int32_t)(((a) & 0xFFFF0000u) | ((b) >> 16)) : (int32_t)(((a) << 16) | ((b) & 0xFFFF)))
            at[i] = FIX(p[0 + wi], p[4 + wi]) / 65536.0;
            adx[i] = FIX(p[2 + wi], p[6 + wi]) / 65536.0;
            ady[i] = FIX(p[10 + wi], p[14 + wi]) / 65536.0;
        }
        p += 16; na = 4;
    } else { for (int i = 0; i < 4; i++) at[i] = adx[i] = ady[i] = 0; }
    if (tex) {
        for (int i = 0; i < 2; i++) {
            int hi = (i == 0);
            at[4 + i] = FIX(p[0], p[4]) / 65536.0;
            adx[4 + i] = FIX(p[2], p[6]) / 65536.0;
            ady[4 + i] = FIX(p[10], p[14]) / 65536.0;
        }
    }
    (void)na;
    int y0 = (int)(YH >= 0 ? (int)YH : (int)YH - 1);    /* floor */
    if ((float)y0 > YH) y0--;
    int ystart = y0, yend = (int)YL + 1;
    for (int y = ystart; y <= yend; y++) {
        float lo = 1e9f, hi = -1e9f; int any = 0;
        float lefts[4], rights[4]; int valid[4];
        for (int k = 0; k < 4; k++) {
            float yy = y + 0.125f + 0.25f * k;
            valid[k] = 0;
            if (yy < YH || yy >= YL) continue;
            float xmaj = XH + DXH * (yy - y0);
            float xmin = (yy < YM) ? XM + DXM * (yy - y0) : XL + DXL * (yy - YM);
            float l = lft ? xmaj : xmin, r = lft ? xmin : xmaj;
            if (r <= l) continue;
            lefts[k] = l; rights[k] = r; valid[k] = 1; any = 1;
            if (l < lo) lo = l; if (r > hi) hi = r;
        }
        if (!any || y < sc_y0 || y >= sc_y1) continue;
        rdpref_stats.spans++;
        if (blend_prim) rdpref_stats.spans_tri_blend++; else rdpref_stats.spans_tri++;
        int xa = (int)lo - 1, xb = (int)hi + 1;
        if (xa < sc_x0) xa = sc_x0; if (xb > sc_x1 - 1) xb = sc_x1 - 1;
        for (int x = xa; x <= xb; x++) {
            float cxp = x + 0.5f; int cov = 0;
            for (int k = 0; k < 4; k++) if (valid[k] && lefts[k] <= cxp && cxp < rights[k]) { cov = 1; break; }
            if (!cov) continue;
            double dxp = x - XH, dyp = y - y0;
            col_t sh = { 0, 0, 0, 0 }, tx = { 0, 0, 0, 0 };
            if (shade) {
                int *sc = &sh.r;
                for (int i = 0; i < 4; i++) { double v = at[i] + adx[i] * dxp + ady[i] * dyp; int iv = (int)(v >= 0 ? v : v - 1); sc[i] = clamp255(iv); }
            }
            if (tex) {
                double s = at[4] + adx[4] * dxp + ady[4] * dyp, t = at[5] + adx[5] * dxp + ady[5] * dyp;
                int s5 = (int)(s >= 0 ? s : s - 1), t5 = (int)(t >= 0 ? t : t - 1);
                tx = sample(0, s5, t5);
            }
            put_pixel(x, y, combine(tx, sh));
        }
    }
}

static void texrect(const uint32_t *w) {
    rdpref_stats.rects++;
    int xl = (w[0] >> 12) & 0xFFF, yl = w[0] & 0xFFF, ti = (w[1] >> 24) & 7, xh = (w[1] >> 12) & 0xFFF, yh = w[1] & 0xFFF;
    int S = sx(w[2] >> 16, 16), T = sx(w[2], 16), DS = sx(w[3] >> 16, 16), DT = sx(w[3], 16);
    int x0 = xh >> 2, y0 = yh >> 2, x1 = (xl + 3) >> 2, y1 = (yl + 3) >> 2;
    cur_tex = 1;
    for (int y = y0; y < y1; y++) if (y >= sc_y0 && y < sc_y1) { rdpref_stats.spans++; if (om_lo & 0x4000) rdpref_stats.spans_rect_blend++; else rdpref_stats.spans_rect++; }
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        int s5 = S + ((DS * (x - x0)) >> 5), t5 = T + ((DT * (y - y0)) >> 5);
        col_t tx = sample(ti, s5, t5), sh = { 0, 0, 0, 0 };
        put_pixel(x, y, combine(tx, sh));
    }
}

static void load_tile(const uint32_t *w) {
    int ti = (w[1] >> 24) & 7;
    int sl = ((w[0] >> 12) & 0xFFF) >> 2, tl = (w[0] & 0xFFF) >> 2, sh = ((w[1] >> 12) & 0xFFF) >> 2, th = (w[1] & 0xFFF) >> 2;
    tile[ti].sl = sl; tile[ti].tl = tl; tile[ti].sh = sh; tile[ti].th = th;
    rdpref_stats.load_texels += (sh - sl + 1) * (th - tl + 1);
    rdpref_stats.loads++; rdpref_stats.load_rows += th - tl + 1;
    if (!(sl & 1) && !((sh - sl + 1) & 1)) rdpref_stats.load_texels_aligned += (sh - sl + 1) * (th - tl + 1);
    if (ti_size != 3) { rdpref_stats.errors++; return; }
    for (int t = tl; t <= th; t++) for (int s = sl; s <= sh; s++) {
        uint32_t px = rd32(ti_addr + ((uint32_t)t * ti_width + (uint32_t)s) * 4);
        int base = (tile[ti].tmem * 8 + (t - tl) * tile[ti].line * 8 + (s - sl) * 2) & 0x7FF;
        tmem[base] = px >> 24; tmem[base + 1] = px >> 16; tmem[0x800 + base] = px >> 8; tmem[0x800 + base + 1] = px;
    }
    if ((tile[ti].line * 8) * (th - tl + 1) > 2048) rdpref_stats.tmem_overflow++;
}

int rdpref_cmd_len(uint32_t w0) {
    int op = (w0 >> 24) & 0x3F;
    if (op >= 0x08 && op <= 0x0F) return 4 + ((op & 4) ? 8 : 0) + ((op & 2) ? 8 : 0) + ((op & 1) ? 2 : 0);
    if (op == 0x24 || op == 0x25) return 2;
    return 1;
}

/* Execute nwords (32-bit) of commands; returns number of words consumed (whole commands only). */
int rdpref_exec(const uint32_t *w, int nwords) {
    int i = 0;
    while (i + 1 < nwords) {
        int op = (w[i] >> 24) & 0x3F;
        int len = rdpref_cmd_len(w[i]) * 2;
        if (i + len > nwords) break;
        const uint32_t *c = w + i;
        int cyc = (om_hi >> 20) & 3;
        rdpref_stats.cmds++;
        switch (op) {
        case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F:
            if (cyc == 3) rdpref_stats.errors++;   /* triangles in fill mode: not used by us */
            tri(c, (op & 4) != 0, (op & 2) != 0); break;
        case 0x24: texrect(c); break;
        case 0x26: case 0x27: case 0x28: rdpref_stats.syncs++; break;
        case 0x29: rdpref_stats.sync_full++; break;
        case 0x2D: sc_x0 = ((c[0] >> 12) & 0xFFF) >> 2; sc_y0 = (c[0] & 0xFFF) >> 2; sc_x1 = ((c[1] >> 12) & 0xFFF) >> 2; sc_y1 = (c[1] & 0xFFF) >> 2; break;
        case 0x2F: om_hi = c[0] & 0x00FFFFFF; om_lo = c[1]; break;
        case 0x32: { int ti = (c[1] >> 24) & 7;
            tile[ti].sl = ((c[0] >> 12) & 0xFFF) >> 2; tile[ti].tl = (c[0] & 0xFFF) >> 2;
            tile[ti].sh = ((c[1] >> 12) & 0xFFF) >> 2; tile[ti].th = (c[1] & 0xFFF) >> 2; } break;
        case 0x34: load_tile(c); break;
        case 0x35: { int ti = (c[1] >> 24) & 7;
            tile[ti].fmt = (c[0] >> 21) & 7; tile[ti].size = (c[0] >> 19) & 3; tile[ti].line = (c[0] >> 9) & 0x1FF;
            tile[ti].tmem = c[0] & 0x1FF; tile[ti].ct = (c[1] >> 19) & 1; tile[ti].cs = (c[1] >> 9) & 1; } break;
        case 0x36: { int x1 = ((c[0] >> 12) & 0xFFF) >> 2, y1 = (c[0] & 0xFFF) >> 2, x0 = ((c[1] >> 12) & 0xFFF) >> 2, y0 = (c[1] & 0xFFF) >> 2;
            if (cyc == 3) {
                for (int y = y0; y <= y1; y++) { if (y >= sc_y0 && y < sc_y1) rdpref_stats.spans++;
                    for (int x = x0; x <= x1; x++)
                    if (x >= sc_x0 && x < sc_x1 && y >= sc_y0 && y < sc_y1) {
                        rdpref_stats.fill_px++;
                        if (ci_size == 2) wr16(ci_addr + ((uint32_t)y * ci_width + (uint32_t)x) * 2, (x & 1) ? fillc & 0xFFFF : fillc >> 16);
                        else wr32(ci_addr + ((uint32_t)y * ci_width + (uint32_t)x) * 4, fillc);
                    } }
            } else {
                col_t z = { 0, 0, 0, 0 };
                cur_tex = 0;
                for (int y = y0; y < y1; y++) if (y >= sc_y0 && y < sc_y1) { rdpref_stats.spans++; if (om_lo & 0x4000) rdpref_stats.spans_rect_blend++; else rdpref_stats.spans_rect++; }
                for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) put_pixel(x, y, combine(z, z));
            } } break;
        case 0x37: fillc = c[1]; break;
        case 0x39: blendc = c[1]; break;
        case 0x3A: prim = c[1]; break;
        case 0x3B: env = c[1]; break;
        case 0x3C:
            cc[0] = (c[0] >> 20) & 15; cc[2] = (c[0] >> 15) & 31; cc[4] = (c[0] >> 12) & 7; cc[6] = (c[0] >> 9) & 7;
            cc[1] = (c[1] >> 28) & 15; cc[5] = (c[1] >> 12) & 7; cc[3] = (c[1] >> 15) & 7; cc[7] = (c[1] >> 9) & 7;
            break;
        case 0x3D: ti_size = (c[0] >> 19) & 3; ti_width = (c[0] & 0x3FF) + 1; ti_addr = c[1] & 0x03FFFFFF; break;
        case 0x3E: break;
        case 0x3F: ci_size = (c[0] >> 19) & 3; ci_width = (c[0] & 0x3FF) + 1; ci_addr = c[1] & 0x03FFFFFF;
            if (ci_size != 3 && ci_size != 2) rdpref_stats.errors++; break;
        case 0x00: break;
        default: rdpref_stats.unknown++; break;
        }
        i += len;
    }
    return i;
}

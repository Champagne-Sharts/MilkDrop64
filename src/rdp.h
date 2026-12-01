#ifndef MD64_RDP_H
#define MD64_RDP_H
#include "types.h"

typedef struct { float x, y, r, g, b, a, s, t; } RVtx;   /* colours 0..255, s/t in texels */

#define TRI_SHADE 1
#define TRI_TEX   2

/* combiner input codes */
enum { CC_COMBINED = 0, CC_TEX0 = 1, CC_PRIM = 3, CC_SHADE = 4, CC_ENV = 5, CC_ONE = 6 };
#define CC_SUBA_ZERO 15
#define CC_SUBB_ZERO 15
#define CC_MUL_ZERO 31
#define CC_MUL_TEX0_ALPHA 8
#define CC_MUL_PRIM_ALPHA 10
#define CC_MUL_SHADE_ALPHA 11
#define CC_ADD_ZERO 7
#define AC_ZERO 7      /* alpha sub/add zero */
#define AC_ONE 6

void rdp_begin(void);
void rdp_invalidate_tmem(void);
void rdp_sync_full_wait_reset(void);    /* benchmark: clear the RDP's busy counters */
void rdp_end(void);                     /* SYNC_FULL, submit, wait */
void rdp_kick(void);                    /* submit what is queued, do not wait */
void rdp_w(u32 hi, u32 lo);
void rdp_sync_pipe(void);
void rdp_sync_tile(void);
void rdp_sync_load(void);
void rdp_color_image32(u32 phys);
void rdp_color_image32w(u32 phys, int width);
void rdp_color_image16w(u32 phys, int width);   /* RGBA5551 */
void rdp_scissor(int x0, int y0, int x1, int y1);
void rdp_other_modes(u32 hi, u32 lo);
/* (a-b)*c+d for RGB, (aa-ab)*ac+ad for alpha, same in both cycles */
void rdp_combine(int a, int b, int c, int d, int aa, int ab, int ac, int ad);
void rdp_prim(u32 rgba);
void rdp_env(u32 rgba);
void rdp_fill_color(u32 rgba);
void rdp_fill_rect(int x0, int y0, int x1, int y1);      /* fill mode, inclusive */
void rdp_tri(const RVtx *a, const RVtx *b, const RVtx *c, int flags);
void rdp_band(float yt, float yb, float xl, float sl, float xr, float sr, float r, float g, float b, float a);
void rdp_trap(float yt, float yb, float xl, float w, float slope, float r, float g, float b, float a);
/* load a 32bpp region [sl..sh]x[tl..th] (inclusive texels) of a 320-wide image into TMEM, render tile 0 */
void rdp_load_tile32(u32 img_phys, int sl, int tl, int sh, int th);
void rdp_load_tile32w(u32 img_phys, int img_w, int sl, int tl, int sh, int th);
void rdp_load_wrap32(u32 img_phys, int lw, int lh);   /* 2^lw x 2^lh image, tile 0 wraps (mask) */
void rdp_color_image32w(u32 phys, int width);
/* texture rectangle: screen [x0,x1)x[y0,y1) in pixels (integer), s/t start (texels), dsdx/dtdy */
void rdp_texrect(int x0, int y0, int x1, int y1, float s, float t, float dsdx, float dtdy);

/* other-mode presets */
#define OM_HI_1CYC        0x00000000u
#define OM_HI_FILL        0x00300000u
#define OM_HI_BILERP      (0x00002000u | 0x00000800u | 0x00000400u)   /* sample_type + bi_lerp0/1 */
#define OM_HI_NODITHER    (0x000000C0u | 0x00000030u)                 /* rgb + alpha dither: none */
#define OM_HI_DITHER16    0x00000030u                                 /* rgb magic-square dither, no alpha dither */
#define OM_LO_BLEND       (0x00400000u | 0x00100000u | 0x00004000u | 0x00000040u) /* P*A + M*(1-A), force, read */
#define OM_LO_NONE        0u

static inline int rdp_tmem_fits32(int w, int h) {   /* 32-bit window fits one TMEM half (2 KB) */
    int line = (w * 2 + 7) >> 3;           /* 64-bit words per row */
    return line * 8 * h <= 2048;
}
void rdp_invalidate_tmem(void);
extern u32 g_rdp_loads_skipped;
void rdp_cell_tex(float x0, float y0, float x1, float y1, float s00, float t00, float s10, float t10, float s01, float t01, float s11, float t11);
u32 rdp_bytes_this_frame(void);
#endif

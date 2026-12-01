#include "hud.h"
#include "plat.h"
#include "font_gen.h"
#include "font35.h"

static inline u32 mix(u32 dst, u32 rgb, int a) {
    int dr = dst >> 24, dg = (dst >> 16) & 255, db = (dst >> 8) & 255;
    int sr = rgb >> 16, sg = (rgb >> 8) & 255, sb = rgb & 255;
    dr += ((sr - dr) * a) >> 8; dg += ((sg - dg) * a) >> 8; db += ((sb - db) * a) >> 8;
    return ((u32)dr << 24) | ((u32)dg << 16) | ((u32)db << 8) | 0xE0u;
}

/* Coordinates are in 320x240 screen space; a smaller display buffer (scaled up by the video
   interface) gets the positions scaled and the glyphs drawn at native size. */
static int bw = SCR_W, bh = SCR_H;
static void fb_dims(int fb) { plat_fb_size(fb, &bw, &bh); }
static int mapx(int x) { return bw == SCR_W ? x : x * bw / SCR_W; }
static int mapy(int y) { return bh == SCR_H ? y : y * bh / SCR_H; }
/* a picture 160 or fewer pixels wide is doubled on screen: there the 3x5 font (4 px advance) keeps
   text near its normal size instead of twice it. (MEDIUM switches to 320x240 output for text.) */
static int small(void) { return bw <= 160; }
static int adv(void) { return small() ? 4 : 6; }
int hud_width(const char *s) { int n = 0; while (*s++) n++; return n * adv(); }
int hud_chars_fit(int fb, int x) { fb_dims(fb); return (bw - mapx(x)) / adv(); }
static void put_a(int fb, int x, int y, u32 rgb, int alpha) {
    if (x < 0 || x >= bw || y < 0 || y >= bh) return;
    plat_fb_put(fb, x, y, alpha >= 255 ? (rgb << 8) | 0xE0u : mix(plat_fb_get(fb, x, y), rgb, alpha));
}
static void text_small(int fb, int x, int y, const char *s, u32 rgb, int alpha) {
    int sa = alpha >= 255 ? 255 : alpha * 3 / 4;
    int w = 3, a = adv();
    for (int pass = 0; pass < 2; pass++) {               /* shadow at (+1, +1), then the glyphs */
        int xc = x + (pass ? 0 : 1), yc = y + (pass ? 0 : 1);
        for (const u8 *p = (const u8 *)s; *p; p++, xc += a) {
            int c = *p; if (c >= 'a' && c <= 'z') c -= 32; if (c == '{') c = '('; if (c == '}') c = ')';
            if (c == '|') c = '!'; if (c == '~') c = '-'; if (c < 32 || c > 96) c = '?';
            u32 g = font35[c - 32];
            int top = w * 5 - 1;
            for (int r = 0; r < 5; r++) for (int i = 0; i < w; i++)
                if (g & (1u << (top - r * w - i))) put_a(fb, xc + i, yc + r, pass ? rgb : 0, pass ? alpha : sa);
        }
    }
}
void hud_box(int fb, int x0, int y0, int x1, int y1, u32 rgb, int alpha) {
    fb_dims(fb);
    x0 = clampi(mapx(x0), 0, bw); x1 = clampi(mapx(x1), 0, bw); y0 = clampi(mapy(y0), 0, bh); y1 = clampi(mapy(y1), 0, bh);
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++)
        plat_fb_put(fb, x, y, mix(plat_fb_get(fb, x, y), rgb, alpha));
}
static void glyph(int fb, int x, int y, int c, u32 rgb, int alpha) {
    if (c < 32 || c > 130) c = '?';
    const u8 *g = font8[c - 32];
    for (int r = 0; r < 8; r++) {
        u8 b = g[r];
        if (!b) continue;
        int yy = y + r; if (yy < 0 || yy >= bh) continue;
        if (alpha >= 255) {                 /* opaque: no framebuffer reads */
            u32 c = (rgb << 8) | 0xE0u;
            for (int i = 0; i < 7; i++) if (b & (0x80 >> i)) {
                int xx = x + i - 1; if (xx >= 0 && xx < bw) plat_fb_put(fb, xx, yy, c);
            }
            continue;
        }
        for (int i = 0; i < 7; i++) if (b & (0x80 >> i)) {
            int xx = x + i - 1; if (xx < 0 || xx >= bw) continue;
            plat_fb_put(fb, xx, yy, mix(plat_fb_get(fb, xx, yy), rgb, alpha));
        }
    }
}
static inline u16 to16(u32 rgb) { return (u16)(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07C0) | ((rgb >> 2) & 0x003E) | 1); }
/* opaque text on a 16 bpp buffer: shadow and glyph written straight into the rows */
static int text16(int fb, int x, int y, const char *s, u32 rgb) {
    if (!plat_fb_row16(fb, 0)) return 0;
    u16 cf = to16(rgb), cs = to16(0);
    for (int r = 0; r < 9; r++) {
        int yy = y + r; if (yy < 0 || yy >= bh) continue;
        u16 *row = plat_fb_row16(fb, yy);
        int xc = x;
        for (const u8 *p = (const u8 *)s; *p; p++, xc += 6) {
            int c = *p; if (c < 32 || c > 130) c = '?';
            const u8 *g = font8[c - 32];
            u8 bs = r >= 1 ? g[r - 1] : 0, bf = r < 8 ? g[r] : 0;     /* shadow is the glyph moved by (1, 1) */
            if (!(bs | bf)) continue;
            for (int i = 0; i < 8; i++) {
                int xx = xc + i - 1; if (xx < 0 || xx >= bw) continue;
                if (i < 7 && (bf & (0x80 >> i))) row[xx] = cf;
                else if (i >= 1 && (bs & (0x80 >> (i - 1)))) row[xx] = cs;
            }
        }
    }
    return 1;
}
void hud_text(int fb, int x, int y, const char *s, u32 rgb, int alpha) {
    fb_dims(fb); x = mapx(x); y = mapy(y);
    if (small()) { text_small(fb, x, y, s, rgb, alpha); return; }
#ifndef NO_TEXT16
    if (alpha >= 255 && text16(fb, x, y, s, rgb)) return;
#endif
    for (const u8 *p = (const u8 *)s; *p; p++, x += 6) {
        glyph(fb, x + 1, y + 1, *p, 0x000000, alpha >= 255 ? 255 : alpha * 3 / 4);   /* drop shadow */
        glyph(fb, x, y, *p, rgb, alpha);
    }
}
void hud_text_right(int fb, int xr, int y, const char *s, u32 rgb, int alpha) {
    fb_dims(fb);
    int x = mapx(xr) - hud_width(s);
    hud_text(fb, x * SCR_W / bw, y, s, rgb, alpha);
}

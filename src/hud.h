#ifndef MD64_HUD_H
#define MD64_HUD_H
#include "types.h"
/* CPU text drawing into a framebuffer (after the RDP finished). alpha 0..255 */
void hud_text(int fb, int x, int y, const char *s, u32 rgb, int alpha);
void hud_box(int fb, int x0, int y0, int x1, int y1, u32 rgb, int alpha);
int hud_width(const char *s);
void hud_text_right(int fb, int x_right, int y, const char *s, u32 rgb, int alpha);
int hud_chars_fit(int fb, int x);          /* characters that fit from screen x to the right edge */
#endif

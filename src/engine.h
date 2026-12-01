#ifndef MD64_ENGINE_H
#define MD64_ENGINE_H
#include "types.h"
int  engine_load_index(u32 rom_off);                 /* reads the preset index from ROM; returns count */
int  engine_set(int i);                              /* 0 = original, 1 = MilkDrop 2 */
int  engine_flags(int i);                            /* 1 = had HLSL shaders, 2 = textured shapes, 4 = fast flashing */
int  engine_count(void);
const char *engine_name(int i);
void engine_init(void);
void engine_select(int idx, int soft);               /* soft = blend over ~2.5 s */
int  engine_current(void);
int  engine_blending(void);
int  engine_blend_visible(void);           /* blending, in the part where the change shows on screen */
/* Render one frame: warp feedback, draw waves/shapes, composite into the display framebuffer
   (16 bpp). full = 320x240 (menus, readouts); otherwise the render size. Returns the size used. */
void engine_frame(float dt, int display_fb, int full, int *disp_w, int *disp_h);
void engine_overlay_clear(void);
void engine_overlay_box(int x0, int y0, int x1, int y1, u32 rgba);   /* drawn on the display image after compositing */
void engine_set_res(int level);                      /* 0 = 320x240, 1 = 240x180, 2 = 160x120 (applied next frame) */
int  engine_res(void);
extern u32 g_perf_mesh; extern int g_mesh_info;
#define ENGINE_BENCH_N 13
extern const char *const g_bench_names[ENGINE_BENCH_N];
int engine_bench(int fb16, int fb32, float *wall_ms, float *pipe_ms, float *tmem_ms);
float engine_bench_mesh(int idx, int scalar, int *batch_ok);
void engine_rdp_busy_start(int fb32);
void engine_rdp_busy_end(void);
float engine_bench_warp(int fb32);
void engine_clear16(int fb);                          /* 320x240 16 bpp, dark blue */
extern float g_quality;
extern int g_fb_feedback[2];
extern float g_bias_s, g_bias_t;     /* sampling calibration (texels), see README */
extern int g_eng_faults;
extern u32 g_eng_tris, g_eng_loads;
extern u32 g_perf_eng[4];
#endif

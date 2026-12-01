#ifndef MD64_PLAT_H
#define MD64_PLAT_H
#include "types.h"
/* Platform API: implemented by n64/hw.c (real console) and host/host.c (PC harness). */

#define NUM_FB 5
void plat_init(void);
void plat_boot_stage(const char *msg);
u32  plat_fb_phys(int idx);
u32  plat_scratch_phys(void);                /* 128 KB of RDRAM for RDP-only buffers (mip chain) */                 /* physical address of framebuffer idx (320x240 RGBA8888) */
/* Display buffers can be any size up to 320x240, 16 or 32 bpp; the video interface scales them to
   the screen. The format is per buffer; CPU pixel access uses it (coordinates in buffer pixels). */
void plat_fb_format(int idx, int w, int h, int bpp16);
void plat_fb_size(int idx, int *w, int *h);
void plat_fb_put(int idx, int x, int y, u32 rgba);  /* CPU pixel write (after RDP finished) */
u32  plat_fb_get(int idx, int x, int y);
u16 *plat_fb_row16(int idx, int y);               /* direct row pointer of a 16 bpp buffer, else NULL */
void plat_fb_flush(int idx);                /* write back CPU-drawn pixels before display */
void plat_present(int idx);
void plat_set_frame_cap(int fields);         /* 2 = steady 30 fps (vblank-synced), 1 = up to 60 */
u32  plat_pad(void);                        /* port 1: buttons<<16 | stickx<<8 | sticky, 0 if none */
u32  plat_ticks(void);                      /* 46.875 MHz counter */
#define TICKS_PER_SEC 46875000u
void plat_rom_read(void *dst, u32 rom_off, u32 len);
u32  plat_rom_assets(void);                 /* ROM offset of the asset area */

/* RDP command submission (chunks are 8-byte aligned, in normal RAM) */
void plat_rdp_submit(const void *buf, u32 bytes);
void plat_rdp_wait_switch(void);            /* returns once the RDP started the last submitted chunk */
void plat_rdp_wait_done(void);              /* after SYNC_FULL: wait until RDP finished everything */
int  plat_rdp_timed_out(void);
void plat_rdp_counters_clear(void);         /* RDP busy counters (62.5 MHz cycles), for the benchmark */
void plat_rdp_counters(u32 *clock, u32 *pipe, u32 *tmem);

/* Joybus: run one raw command on a controller port (0..3).
   Returns 0 ok, 1 no device, 2 error/overrun. rx gets rxlen bytes. */
int plat_joybus(int port, const u8 *tx, int txlen, u8 *rx, int rxlen);

/* RSP: run microcode to completion (BREAK). text/data are 8-byte-aligned u32 words (big-endian
   order); data goes to DMEM 0. Returns 0 when it broke, 1 on timeout (RSP left halted). */
int  plat_rsp_run(const u32 *text, u32 text_bytes, const u32 *data, u32 data_bytes, u32 timeout_ticks);
u8  *plat_rsp_buf(u32 *phys);                /* 4 KB RDRAM buffer shared with the RSP (16-byte aligned) */
void plat_cache_writeback(const void *p, u32 len);
void plat_cache_invalidate(void *p, u32 len);

/* performance counters (CP0 ticks, accumulated; the app reads and clears them) */
extern u32 g_perf_rdp_stall, g_perf_vsync, g_perf_joy;

/* debug text line (host: stdout, n64: ignored) */
void plat_log(const char *s);
#endif

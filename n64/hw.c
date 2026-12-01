/* N64 hardware layer: VI (320x240 RGBA8888), SI/PIF joybus, PI DMA, DP command streaming,
   caches, boot screen, crash screen. Register-level, no SDK. */
#include "../src/plat.h"
#include "../src/hud.h"

#define REG(a) (*(volatile u32 *)(a))
#define VI_BASE 0xA4400000u
#define PI_BASE 0xA4600000u
#define SI_BASE 0xA4800000u
#define DP_BASE 0xA4100000u
#define MI_BASE 0xA4300000u

#define FB_BASE 0x00180000u
#define FB_STRIDE 0x0004B000u

extern char __bss_end[];

static inline u32 count(void) { u32 c; __asm__ volatile("mfc0 %0, $9" : "=r"(c)); return c; }
u32 plat_ticks(void) { return count(); }

static inline void cache_op_range(int op, const void *p, u32 len) {
    u32 a = (u32)(uintptr_t)p & ~15u, e = (u32)(uintptr_t)p + len;
    for (; a < e; a += 16) {
        if (op == 0x15) __asm__ volatile(".set mips3\n cache 0x15, 0(%0)" ::"r"(a));
        else if (op == 0x19) __asm__ volatile(".set mips3\n cache 0x19, 0(%0)" ::"r"(a));
        else __asm__ volatile(".set mips3\n cache 0x11, 0(%0)" ::"r"(a));
    }
}
static void dcache_wbinv_all(void) {
    for (u32 a = 0x80000000u; a < 0x80002000u; a += 16) __asm__ volatile(".set mips3\n cache 0x01, 0(%0)" ::"r"(a));
}
static void icache_inv_all(void) {
    for (u32 a = 0x80000000u; a < 0x80004000u; a += 32) __asm__ volatile(".set mips3\n cache 0x00, 0(%0)" ::"r"(a));
}

/* ------------------------------------------------------------------ video */
u32 plat_fb_phys(int idx) { return FB_BASE + (u32)idx * FB_STRIDE; }
u32 plat_scratch_phys(void) { return 0x00300000u; }
static inline u32 *fb_ptr(int idx) { return (u32 *)(uintptr_t)(0x80000000u | plat_fb_phys(idx)); }
static int cpu_touched;
static struct { s16 w, h; u8 b16; } fbf[NUM_FB] = { {320,240,0}, {320,240,0}, {320,240,0}, {320,240,0}, {320,240,0} };
void plat_fb_format(int idx, int w, int h, int bpp16) { fbf[idx].w = (s16)w; fbf[idx].h = (s16)h; fbf[idx].b16 = (u8)bpp16; }
void plat_fb_size(int idx, int *w, int *h) { *w = fbf[idx].w; *h = fbf[idx].h; }
void plat_fb_put(int idx, int x, int y, u32 c) {
    if (!cpu_touched) { dcache_wbinv_all(); cpu_touched = 1; }
    if (fbf[idx].b16) ((u16 *)fb_ptr(idx))[y * fbf[idx].w + x] = (u16)(((c >> 16) & 0xF800) | ((c >> 13) & 0x07C0) | ((c >> 10) & 0x003E) | 1);
    else fb_ptr(idx)[y * fbf[idx].w + x] = c;
}
u32 plat_fb_get(int idx, int x, int y) {
    if (!cpu_touched) { dcache_wbinv_all(); cpu_touched = 1; }
    if (fbf[idx].b16) {
        u32 p = ((u16 *)fb_ptr(idx))[y * fbf[idx].w + x];
        return ((p & 0xF800) << 16) | ((p & 0x07C0) << 13) | ((p & 0x003E) << 10) | 0xFF;
    }
    return fb_ptr(idx)[y * fbf[idx].w + x];
}
u16 *plat_fb_row16(int idx, int y) {
    if (!fbf[idx].b16) return 0;
    if (!cpu_touched) { dcache_wbinv_all(); cpu_touched = 1; }
    return (u16 *)fb_ptr(idx) + y * fbf[idx].w;
}
void plat_fb_flush(int idx) { (void)idx; if (cpu_touched) { dcache_wbinv_all(); cpu_touched = 0; } }

static u32 last_present;
static int cap_fields = 2;
#define FIELD_TICKS (TICKS_PER_SEC / 60u)
void plat_set_frame_cap(int fields) { cap_fields = fields < 1 ? 1 : fields; }
/* time (CP0 count) of the next field start (VI half-line counter wrapping to 0), when the VI
   picks up a new framebuffer origin */
static u32 next_field_time(void) {
    u32 now = count(), v = REG(VI_BASE + 0x10) & 0x3FF;
    if (v >= 525u) v = 524u;
    return now + (525u - v) * (FIELD_TICKS / 525u);
}
static u32 last_latch;          /* field start at which the previous frame appeared */
void plat_present(int idx) {
    /* Steady pacing: the VI picks up a new origin at the next field start. With a cap of N fields
       the frame is written just after the field start N-1 fields after the previous one appeared,
       so it appears exactly N fields after it (like libdragon, which swaps at line 2). A late
       frame appears at the next field start. */
    u32 now = count();
    static int cur_w = 320, cur_h = 240, cur_b16 = 0;
    int fmt_change = fbf[idx].w != cur_w || fbf[idx].h != cur_h || fbf[idx].b16 != cur_b16;
    if (fmt_change) {
        /* Width, scale and pixel format take effect immediately, the origin only at the next field
           start: write them all in the vertical blank just before a field starts (half-lines 0x200
           up to the wrap at 0x20D, after the last active line 0x1FF), so the next field starts with
           the new buffer and the new settings together. Paced like a normal frame: wait until close
           to the field it should appear in. */
        if (cap_fields >= 2) {
            u32 mid = last_latch + FIELD_TICKS * (u32)(cap_fields - 1);
            while ((s32)(mid - FIELD_TICKS / 4 - count()) > 0) {}
        }
        u32 t0 = count();
        for (;;) {
            u32 v = REG(VI_BASE + 0x10) & 0x3FF;
            if (v >= 0x200 && v < 0x20C) break;
            if ((u32)(count() - t0) > FIELD_TICKS * 2) break;          /* VI not running */
        }
        g_perf_vsync += count() - now;
        cur_w = fbf[idx].w; cur_h = fbf[idx].h; cur_b16 = fbf[idx].b16;
        REG(VI_BASE + 0x00) = cur_b16 ? 0x00013202u : 0x00003203u;   /* 16 bpp adds the VI dither filter */
        REG(VI_BASE + 0x08) = (u32)cur_w;
        REG(VI_BASE + 0x30) = (u32)(cur_w * 1024 / 640);
        REG(VI_BASE + 0x34) = (u32)(cur_h * 1024 / 240);
        REG(VI_BASE + 0x04) = plat_fb_phys(idx);
        last_latch = next_field_time();
        last_present = count();
        return;
    }
    if (cap_fields >= 2) {
        u32 mid = last_latch + FIELD_TICKS * (u32)(cap_fields - 1);    /* the in-between field start */
        if ((s32)(mid - now) > 0) {
            while ((s32)(mid - FIELD_TICKS / 8 - count()) > 0) {}
            /* within 1/8 field of it: wait until the half-line counter wraps into the new field */
            u32 t0 = count();
            for (;;) {
                u32 v = REG(VI_BASE + 0x10) & 0x3FF;
                if (v < 0x100) break;
                if ((u32)(count() - t0) > FIELD_TICKS / 2) break;      /* VI not running */
            }
        }
    } else if ((s32)(last_latch - now) > 0) {
        /* previous frame not shown yet: wait for its field to start so it isn't skipped */
        u32 t0 = count();
        while ((s32)(last_latch - count()) > 0 && (u32)(count() - t0) < FIELD_TICKS) {}
        u32 t1 = count();
        for (;;) { u32 v = REG(VI_BASE + 0x10) & 0x3FF; if (v < 0x100 || (u32)(count() - t1) > FIELD_TICKS / 4) break; }
    }
    g_perf_vsync += count() - now;
    REG(VI_BASE + 0x04) = plat_fb_phys(idx);
    last_latch = next_field_time();
    last_present = count();
}
static void vi_init(u32 origin) {
    REG(VI_BASE + 0x00) = 0x00003203u;   /* 32 bpp, resample only, pixel advance 3 */
    REG(VI_BASE + 0x04) = origin;
    REG(VI_BASE + 0x08) = SCR_W;
    REG(VI_BASE + 0x0C) = 0x200;
    REG(VI_BASE + 0x10) = 0;
    REG(VI_BASE + 0x14) = 0x03E52239u;
    REG(VI_BASE + 0x18) = 0x0000020Du;
    REG(VI_BASE + 0x1C) = 0x00000C15u;
    REG(VI_BASE + 0x20) = 0x0C150C15u;
    REG(VI_BASE + 0x24) = 0x006C02ECu;
    REG(VI_BASE + 0x28) = 0x002501FFu;
    REG(VI_BASE + 0x2C) = 0x000E0204u;
    REG(VI_BASE + 0x30) = 0x00000200u;
    REG(VI_BASE + 0x34) = 0x00000400u;
}

/* ------------------------------------------------------------------ boot / crash screens (uncached) */
static int boot_line;
static void fill_uncached(int idx, u32 c) {
    volatile u32 *p = (volatile u32 *)(uintptr_t)(0xA0000000u | plat_fb_phys(idx));
    for (int i = 0; i < SCR_W * SCR_H; i++) p[i] = c;
}
void plat_boot_stage(const char *msg) {
    if (boot_line == 0) {
        fill_uncached(2, 0x10307000u);
        hud_text(2, 30, 24, "MILKDROP64", 0xFFD040, 255);
        plat_fb_flush(2);
    }
    hud_text(2, 30, 44 + boot_line * 11, msg, 0xFFFFFF, 255);
    plat_fb_flush(2);
    REG(VI_BASE + 0x04) = plat_fb_phys(2);
    boot_line++;
}

static void hex8(char *p, u32 v) { const char *h = "0123456789ABCDEF"; for (int i = 0; i < 8; i++) p[i] = h[(v >> (28 - 4 * i)) & 15]; p[8] = 0; }
void crash_handler(u32 cause, u32 epc, u32 badv, u32 ra) {
    static const char *const names[32] = { "INTERRUPT", "TLB MOD", "TLB LOAD", "TLB STORE", "ADDR LOAD", "ADDR STORE",
        "BUS IFETCH", "BUS DATA", "SYSCALL", "BREAK", "RESERVED INSN", "COP UNUSABLE", "OVERFLOW", "TRAP", "?", "FPE" };
    vi_init(plat_fb_phys(2));
    plat_fb_format(2, 320, 240, 0);
    cpu_touched = 0;
    fill_uncached(2, 0x90000000u);
    char b[40];
    hud_text(2, 30, 30, "MILKDROP64 CRASHED", 0xFFFFFF, 255);
    int code = (cause >> 2) & 31;
    hud_text(2, 30, 50, code < 16 ? names[code] : "?", 0xFFFF00, 255);
    hud_text(2, 30, 66, "EPC", 0xFFFFFF, 255); hex8(b, epc); hud_text(2, 80, 66, b, 0xFFFFFF, 255);
    hud_text(2, 30, 78, "CAUSE", 0xFFFFFF, 255); hex8(b, cause); hud_text(2, 80, 78, b, 0xFFFFFF, 255);
    hud_text(2, 30, 90, "BADV", 0xFFFFFF, 255); hex8(b, badv); hud_text(2, 80, 90, b, 0xFFFFFF, 255);
    hud_text(2, 30, 102, "RA", 0xFFFFFF, 255); hex8(b, ra); hud_text(2, 80, 102, b, 0xFFFFFF, 255);
    hud_text(2, 30, 124, "PLEASE PHOTOGRAPH THIS SCREEN", 0xFFFFFF, 255);
    plat_fb_flush(2);
    for (;;) {}
}
extern char exc_stub[], exc_stub_end[];
static void install_exceptions(void) {
    static const u32 vec[4] = { 0x80000000u, 0x80000080u, 0x80000100u, 0x80000180u };
    u32 n = (u32)(exc_stub_end - exc_stub);
    for (int v = 0; v < 4; v++) {
        u32 *d = (u32 *)(uintptr_t)vec[v];
        for (u32 i = 0; i < n / 4; i++) d[i] = ((u32 *)exc_stub)[i];
    }
    dcache_wbinv_all();
    icache_inv_all();
}

/* ------------------------------------------------------------------ cartridge */
u32 plat_rom_assets(void) { return 0x00100000u; }
void plat_rom_read(void *dst, u32 off, u32 len) {
    u8 *d = (u8 *)dst;
    while (len) {
        u32 n = len > 0x10000u ? 0x10000u : len;
        cache_op_range(0x15, d, n);
        while (REG(PI_BASE + 0x10) & 3) {}
        REG(PI_BASE + 0x00) = (u32)(uintptr_t)d & 0x1FFFFFFFu;
        REG(PI_BASE + 0x04) = 0x10000000u + off;
        REG(PI_BASE + 0x0C) = n - 1;
        while (REG(PI_BASE + 0x10) & 3) {}
        cache_op_range(0x11, d, n);
        d += n; off += n; len -= n;
    }
}

/* ------------------------------------------------------------------ SI / joybus */
static u8 pif_buf[64] __attribute__((aligned(16)));
static void si_wait(void) { int t = 1000000; while ((REG(SI_BASE + 0x18) & 3) && --t) {} }
static void pif_exchange(void) {
    volatile u8 *ub = (volatile u8 *)(uintptr_t)(0xA0000000u | ((u32)(uintptr_t)pif_buf & 0x1FFFFFFFu));
    cache_op_range(0x15, pif_buf, 64);
    si_wait();
    REG(SI_BASE + 0x00) = (u32)(uintptr_t)pif_buf & 0x1FFFFFFFu;
    REG(SI_BASE + 0x10) = 0x1FC007C0u;          /* write 64 bytes to PIF RAM */
    si_wait();
    REG(SI_BASE + 0x18) = 0;
    REG(SI_BASE + 0x00) = (u32)(uintptr_t)pif_buf & 0x1FFFFFFFu;
    REG(SI_BASE + 0x04) = 0x1FC007C0u;          /* read back */
    si_wait();
    REG(SI_BASE + 0x18) = 0;
    (void)ub;
    cache_op_range(0x11, pif_buf, 64);
}
u32 g_perf_rdp_stall, g_perf_vsync, g_perf_joy;
int plat_joybus(int port, const u8 *tx, int tl, u8 *rx, int rl) {
    if (port < 0 || port > 3 || port + 2 + tl + rl + 1 > 63) return 2;
    u32 pt0 = count();
    int i = 0;
    for (int k = 0; k < 64; k++) pif_buf[k] = 0;
    for (int p = 0; p < port; p++) pif_buf[i++] = 0x00;   /* skip channel */
    int st = i;
    pif_buf[i++] = (u8)tl; pif_buf[i++] = (u8)rl;
    for (int k = 0; k < tl; k++) pif_buf[i++] = tx[k];
    int rp = i;
    for (int k = 0; k < rl; k++) pif_buf[i++] = 0xFF;
    pif_buf[i++] = 0xFE;
    pif_buf[63] = 0x01;
    pif_exchange();
    g_perf_joy += count() - pt0;
    u8 s = pif_buf[st + 1];
    for (int k = 0; k < rl; k++) rx[k] = pif_buf[rp + k];
    if (s & 0x80) return 1;
    if (s & 0x40) return 2;
    return 0;
}
u32 plat_pad(void) {
    u8 tx[1] = { 0x01 }, rx[4];
    if (plat_joybus(0, tx, 1, rx, 4)) return 0;
    return ((u32)rx[0] << 24) | ((u32)rx[1] << 16) | ((u32)rx[2] << 8) | rx[3];
}

/* ------------------------------------------------------------------ RSP */
#define SP_BASE 0xA4040000u
static u8 rsp_buf[4096] __attribute__((aligned(16)));
u8 *plat_rsp_buf(u32 *phys) { *phys = (u32)(uintptr_t)rsp_buf & 0x1FFFFFFFu; return rsp_buf; }
void plat_cache_writeback(const void *p, u32 len) { cache_op_range(0x19, p, len); }
void plat_cache_invalidate(void *p, u32 len) { cache_op_range(0x11, p, len); }
static int sp_dma_wait(void) {
    u32 t0 = count();
    while (REG(SP_BASE + 0x10) & 0x0C) { if ((u32)(count() - t0) > TICKS_PER_SEC / 100) return 1; }
    return 0;
}
static void sp_dma_in(u32 sp_addr, const void *src, u32 len) {
    cache_op_range(0x19, src, len);
    sp_dma_wait();
    REG(SP_BASE + 0x00) = sp_addr;
    REG(SP_BASE + 0x04) = (u32)(uintptr_t)src & 0x1FFFFFFFu;
    REG(SP_BASE + 0x08) = len - 1;
    sp_dma_wait();
}
int plat_rsp_run(const u32 *text, u32 tlen, const u32 *data, u32 dlen, u32 timeout) {
    REG(SP_BASE + 0x10) = 0x2;                           /* set halt */
    sp_dma_wait();
    if (tlen) sp_dma_in(0x1000, text, (tlen + 7) & ~7u);
    if (dlen) sp_dma_in(0x0000, data, (dlen + 7) & ~7u);
    REG(0xA4080000u) = 0;                                /* SP PC */
    REG(SP_BASE + 0x10) = 0x1 | 0x4 | 0x8 | 0x20 | 0x80; /* clear halt, broke, intr, sstep, intbreak */
    u32 t0 = count();
    while (!(REG(SP_BASE + 0x10) & 0x2)) {               /* broke */
        if ((u32)(count() - t0) > timeout) { REG(SP_BASE + 0x10) = 0x2; return 1; }
    }
    return 0;
}

/* ------------------------------------------------------------------ RDP */
static int rdp_timeout;
int plat_rdp_timed_out(void) { return rdp_timeout; }
void plat_rdp_submit(const void *buf, u32 bytes) {
    cache_op_range(0x19, buf, bytes);            /* Hit_Writeback_D */
    u32 t0 = count();
    while (REG(DP_BASE + 0x0C) & 0x400) {         /* START pending */
        if ((u32)(count() - t0) > TICKS_PER_SEC / 5) { rdp_timeout++; break; }
    }
    g_perf_rdp_stall += count() - t0;
    u32 phys = (u32)(uintptr_t)buf & 0x1FFFFFFFu;
    REG(DP_BASE + 0x00) = phys;
    REG(DP_BASE + 0x04) = phys + bytes;
}
void plat_rdp_wait_switch(void) {
    u32 t0 = count();
    while (REG(DP_BASE + 0x0C) & 0x400) {
        if ((u32)(count() - t0) > TICKS_PER_SEC / 5) { rdp_timeout++; break; }
    }
    g_perf_rdp_stall += count() - t0;
}
void plat_rdp_wait_done(void) {
    u32 t0 = count();
    while (!(REG(MI_BASE + 0x08) & 0x20)) {
        if ((u32)(count() - t0) > TICKS_PER_SEC / 4) { rdp_timeout++; break; }
    }
    g_perf_rdp_stall += count() - t0;
    REG(MI_BASE + 0x00) = 0x0800;               /* clear DP interrupt */
}
void plat_log(const char *s) { (void)s; }
void plat_rdp_counters_clear(void) { REG(DP_BASE + 0x0C) = 0x3C0u; }     /* clear tmem, pipe, cmd, clock counters */
void plat_rdp_counters(u32 *clk, u32 *pipe, u32 *tmem) {
    *clk = REG(DP_BASE + 0x10) & 0xFFFFFFu; *pipe = REG(DP_BASE + 0x18) & 0xFFFFFFu; *tmem = REG(DP_BASE + 0x1C) & 0xFFFFFFu;
}

void plat_init(void) {
    install_exceptions();
    for (int i = 0; i < NUM_FB; i++) fill_uncached(i, 0x000000E0u);
    vi_init(plat_fb_phys(2));
    REG(DP_BASE + 0x0C) = 0x15;                  /* RDRAM source, unfreeze, unflush */
    REG(MI_BASE + 0x00) = 0x0800;
    REG(SI_BASE + 0x18) = 0;
    (void)__bss_end;
}

void app_init(void); void app_frame(void);
int main(void) {
    plat_init();
    plat_boot_stage("BOOT OK");
    app_init();
    for (;;) app_frame();
}

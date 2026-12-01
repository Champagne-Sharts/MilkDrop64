/* PC harness: runs the real engine/app code against the reference RDP. Dumps frames as PPM.
   usage: host --bank bank.bin --secs 20 --out dir [--every 1] [--preset N] [--sound "a-b,c-d"] [--novru]
               [--pad "t:buttons,..."] [--lock] [--fps 30] */
#include "../src/audio.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../src/plat.h"
#include "../tools/rdp_ref.h"
#include "fakevru.h"

void app_init(void); void app_frame(void);
void app_debug_select(int idx, int soft); void app_debug_lock(int on); void app_debug_quality(int q);

#define RAMSZ (8 << 20)
static uint8_t *rdram;
static uint8_t *rom; static uint32_t romsz;
static double sim_t;
static int presented = -1;
static const u32 FB_BASE = 0x00180000u, FB_STRIDE = 0x0004B000u;

u32 plat_fb_phys(int idx) { return FB_BASE + (u32)idx * FB_STRIDE; }
u32 plat_scratch_phys(void) { return 0x00300000u; }
static struct { int w, h, b16; } fbf[NUM_FB] = { {320,240,0}, {320,240,0}, {320,240,0}, {320,240,0}, {320,240,0} };
void plat_fb_format(int idx, int w, int h, int bpp16) { fbf[idx].w = w; fbf[idx].h = h; fbf[idx].b16 = bpp16; }
void plat_fb_size(int idx, int *w, int *h) { *w = fbf[idx].w; *h = fbf[idx].h; }
u16 *plat_fb_row16(int idx, int y) { (void)idx; (void)y; return 0; }   /* byte order differs: use put */
void plat_fb_put(int idx, int x, int y, u32 c) {
    if (fbf[idx].b16) {
        uint8_t *p = rdram + plat_fb_phys(idx) + (u32)(y * fbf[idx].w + x) * 2;
        u32 v = ((c >> 16) & 0xF800) | ((c >> 13) & 0x07C0) | ((c >> 10) & 0x003E) | 1; p[0] = v >> 8; p[1] = v;
        return;
    }
    uint8_t *p = rdram + plat_fb_phys(idx) + (u32)(y * fbf[idx].w + x) * 4;
    p[0] = c >> 24; p[1] = c >> 16; p[2] = c >> 8; p[3] = c;
}
u32 plat_fb_get(int idx, int x, int y) {
    if (fbf[idx].b16) {
        uint8_t *q = rdram + plat_fb_phys(idx) + (u32)(y * fbf[idx].w + x) * 2;
        u32 p = ((u32)q[0] << 8) | q[1];
        return ((p & 0xF800) << 16) | ((p & 0x07C0) << 13) | ((p & 0x003E) << 10) | 0xFF;
    }
    uint8_t *p = rdram + plat_fb_phys(idx) + (u32)(y * fbf[idx].w + x) * 4;
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}
void plat_fb_flush(int idx) { (void)idx; }
void plat_present(int idx) { presented = idx; }
void plat_rdp_counters_clear(void) {}
void plat_rdp_counters(u32 *a, u32 *b, u32 *c) { *a = *b = *c = 0; }
void plat_set_frame_cap(int f) { (void)f; }
void plat_boot_stage(const char *m) { fprintf(stderr, "[boot] %s\n", m); }
void plat_init(void) {}
u32 g_perf_rdp_stall, g_perf_vsync, g_perf_joy;
#include "../tools/rsp.h"
static uint8_t rsp_dmem[4096], rsp_imem[4096];
static int rsp_ready;
u8 *plat_rsp_buf(u32 *phys);
void plat_cache_writeback(const void *p, u32 len) { (void)p; (void)len; }
void plat_cache_invalidate(void *p, u32 len) { (void)p; (void)len; }
int plat_rsp_run(const u32 *text, u32 tlen, const u32 *data, u32 dlen, u32 timeout);
static u32 pad_now;
u32 plat_pad(void) { return pad_now; }
u32 plat_ticks(void) { return (u32)(unsigned long long)(sim_t * TICKS_PER_SEC); }   /* wraps like CP0 Count */
void plat_rom_read(void *dst, u32 off, u32 len) { if (off + len > romsz) { memset(dst, 0, len); if (off < romsz) memcpy(dst, rom + off, romsz - off); } else memcpy(dst, rom + off, len); }
u32 plat_rom_assets(void) { return 0; }
void plat_rdp_submit(const void *buf, u32 bytes) { rdpref_exec((const uint32_t *)buf, (int)(bytes / 4)); }
void plat_rdp_wait_switch(void) {}
void plat_rdp_wait_done(void) {}
int plat_rdp_timed_out(void) { return 0; }
void plat_log(const char *s) { fprintf(stderr, "[log %.2f] %s\n", sim_t, s); }
int plat_joybus(int port, const u8 *tx, int tl, u8 *rx, int rl) {
    if (port != 3) return 1;
    return fakevru_cmd(tx, tl, rx, rl);
}

static double snd[64][2]; static int nsnd;
static int sound_at(double t) { for (int i = 0; i < nsnd; i++) if (t >= snd[i][0] && t < snd[i][1]) return 1; return 0; }
static double padev[256][3]; static int npad;   /* time, value, duration; value S-prefixed = raw buttons<<16|stick */

/* --stats FILE: per frame, the mean linear luminance of the whole screen and of each quarter
   (2x2) and sixteenth (4x4), for the flashing-content scan */
static FILE *statf;
static double lin(int c) { double v = c / 255.0; return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
static void stats(int fb) {
    static double lut[256]; static int init;
    if (!init) { for (int i = 0; i < 256; i++) lut[i] = lin(i); init = 1; }
    double g[4][4] = { { 0 } }, cr[4][4] = { { 0 } }, cg[4][4] = { { 0 } }, cb[4][4] = { { 0 } }; int cnt[4][4] = { { 0 } };
    for (int y = 0; y < SCR_H; y += 2) for (int x = 0; x < SCR_W; x += 2) {
        u32 c = plat_fb_get(fb, x * fbf[fb].w / SCR_W, y * fbf[fb].h / SCR_H);
        double L = 0.2126 * lut[(c >> 24) & 255] + 0.7152 * lut[(c >> 16) & 255] + 0.0722 * lut[(c >> 8) & 255];
        int gy = y * 4 / SCR_H, gx = x * 4 / SCR_W;
        g[gy][gx] += L; cnt[gy][gx]++; cr[gy][gx] += ((c >> 24) & 255) / 255.0; cg[gy][gx] += ((c >> 16) & 255) / 255.0; cb[gy][gx] += ((c >> 8) & 255) / 255.0;
    }
    for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++)
        fprintf(statf, "%.4f %.3f %.3f %.3f ", g[j][i] / cnt[j][i], cr[j][i] / cnt[j][i], cg[j][i] / cnt[j][i], cb[j][i] / cnt[j][i]);
    fprintf(statf, "\n");
}
static void dump(const char *dir, int n, int fb) {
    char path[512]; snprintf(path, sizeof path, "%s/f%05d.ppm", dir, n);
    FILE *f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", SCR_W, SCR_H);
    for (int y = 0; y < SCR_H; y++) for (int x = 0; x < SCR_W; x++) {   /* nearest-neighbour stand-in for the VI scaler */
        u32 c = plat_fb_get(fb, x * fbf[fb].w / SCR_W, y * fbf[fb].h / SCR_H); uint8_t p[3] = { (uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8) }; fwrite(p, 1, 3, f);
    }
    fclose(f);
}

static FILE *alogf;
int main(int argc, char **argv) {
    const char *bankp = "build/bank.bin", *out = "build/frames";
    double secs = 10, fps = 30; int every = 1, preset = -1, lock = 0, quality = -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--bank")) bankp = argv[++i];
        else if (!strcmp(argv[i], "--secs")) secs = atof(argv[++i]);
        else if (!strcmp(argv[i], "--out")) out = argv[++i];
        else if (!strcmp(argv[i], "--every")) every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--preset")) preset = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fps")) fps = atof(argv[++i]);
        else if (!strcmp(argv[i], "--lock")) lock = 1;
        else if (!strcmp(argv[i], "--nobatch")) { extern int g_no_batch; g_no_batch = 1; }
        else if (!strcmp(argv[i], "--quality")) quality = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--novru")) fakevru_present = 0;
        else if (!strcmp(argv[i], "--stats")) statf = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "--alog")) alogf = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "--sound")) {
            char *s = argv[++i];
            while (*s && nsnd < 64) { snd[nsnd][0] = strtod(s, &s); if (*s == '-') s++; snd[nsnd][1] = strtod(s, &s); nsnd++; if (*s == ',') s++; else break; }
        } else if (!strcmp(argv[i], "--pad")) {
            char *s = argv[++i];
            while (*s && npad < 256) { padev[npad][0] = strtod(s, &s); if (*s == ':') s++; int raw = 0; if (*s == 'S') { raw = 1; s++; }
                u32 v = (u32)strtoul(s, &s, 16); if (!raw) v <<= 16; padev[npad][1] = (double)v; padev[npad][2] = 0.05; if (*s == '~') { s++; padev[npad][2] = strtod(s, &s); } npad++; if (*s == ',') s++; else break; }
        }
    }
    rdram = calloc(1, RAMSZ);
    rdpref_init(rdram, RAMSZ);
    FILE *f = fopen(bankp, "rb"); if (!f) { perror(bankp); return 1; }
    fseek(f, 0, SEEK_END); long bs = ftell(f); fseek(f, 0, SEEK_SET);
    romsz = (u32)bs + 16; rom = calloc(1, romsz + 16);
    rom[0] = bs >> 24; rom[1] = bs >> 16; rom[2] = bs >> 8; rom[3] = bs;
    if (fread(rom + 16, 1, (size_t)bs, f) != (size_t)bs) return 1;
    fclose(f);
    mkdir(out, 0755);
    fakevru_init(sound_at);
    app_init();
    if (preset >= 0) app_debug_select(preset, 0);
    if (lock) app_debug_lock(1);
    if (quality >= 0) app_debug_quality(quality);
    int frames = (int)(secs * fps), dumped = 0;
    for (int n = 0; n < frames; n++) {
        sim_t += 1.0 / fps;
        fakevru_time(sim_t);
        pad_now = 0;
        for (int k = 0; k < npad; k++) if (sim_t >= padev[k][0] && sim_t < padev[k][0] + padev[k][2]) pad_now = (u32)padev[k][1];
        app_frame();
        if (alogf) { extern float audio_energy(void); extern int vru_hearing(void); fprintf(alogf, "%.3f %d %d %.3f %.3f %.3f %.3f %d %.2f\n", sim_t, sound_at(sim_t), vru_hearing(), audio_energy(), g_audio.bass, g_audio.mid, g_audio.treb, audio_section(), audio_density()); continue; }
        if (statf) stats(presented);
        else if (n % every == 0) dump(out, dumped++, presented);
    }
    { extern long g_wdbg[6]; long f = g_wdbg[5] ? g_wdbg[5] : 1; fprintf(stderr, "warp per frame: tmem splits %.1f seam splits %.1f mip pieces %.1f fit pieces %.1f plain %.1f\n", g_wdbg[0]/(double)f, g_wdbg[1]/(double)f, g_wdbg[2]/(double)f, g_wdbg[3]/(double)f, g_wdbg[4]/(double)f); }
    { extern int g_batch_stat[2]; fprintf(stderr, "vm: per-pixel batched %d, scalar %d\n", g_batch_stat[1], g_batch_stat[0]); }
    fprintf(stderr, "rdp: tris %ld rects %ld pixels %ld loads %ld errors %ld unknown %ld tmem_ovf %ld badw %ld\n",
            rdpref_stats.tris, rdpref_stats.rects, rdpref_stats.pixels, rdpref_stats.load_texels, rdpref_stats.errors,
            rdpref_stats.unknown, rdpref_stats.tmem_overflow, rdpref_stats.bad_writes);
    if (statf) fclose(statf);
    return 0;
}

/* RSP: the same interpreter the test emulator uses, run to completion */
static uint8_t *rdram_ptr(void);
u8 *plat_rsp_buf(u32 *phys) { *phys = 0x00340000u; return rdram_ptr() + 0x00340000u; }
int plat_rsp_run(const u32 *text, u32 tlen, const u32 *data, u32 dlen, u32 timeout) {
    if (!rsp_ready) { rsp_host_t h = { rsp_dmem, rsp_imem, rdram_ptr(), RAMSZ, 0, 0, 0 }; rsp_init(&h); rsp_ready = 1; }
    rsp_reg_write(4, 0x2);
    for (u32 i = 0; i < tlen; i += 4) { u32 w = text[i / 4]; rsp_imem[i] = (u8)(w >> 24); rsp_imem[i + 1] = (u8)(w >> 16); rsp_imem[i + 2] = (u8)(w >> 8); rsp_imem[i + 3] = (u8)w; }
    for (u32 i = 0; i < dlen; i += 4) { u32 w = data[i / 4]; rsp_dmem[i] = (u8)(w >> 24); rsp_dmem[i + 1] = (u8)(w >> 16); rsp_dmem[i + 2] = (u8)(w >> 8); rsp_dmem[i + 3] = (u8)w; }
    rsp_pc_write(0);
    rsp_reg_write(4, 0x1 | 0x4 | 0x8 | 0x20 | 0x80);
    long budget = (long)timeout * 4 / 3;                 /* CP0 ticks (46.875 MHz) -> RSP cycles (62.5 MHz) */
    while (!rsp_halted() && budget > 0) budget -= rsp_run(1000);
    if (!rsp_halted()) { rsp_reg_write(4, 0x2); return 1; }
    return 0;
}
static uint8_t *rdram_ptr(void) { return rdram; }

/* MilkDrop64 application: preset switching, controls, menus, audio-drive mode logic, HUD. */
#include "types.h"
#include "plat.h"
#include "engine.h"
#include "audio.h"
#include "vru.h"
#include "hud.h"
#include "rsp_selftest.h"
#include "cpubench.h"
#include "cpubench_ref.h"
static u32 rsp_result;                  /* RSP self-test at boot: 0 = OK */
static int bench_page, cpub_pending; float g_cpub_res[CPUB_N + 2];
static int bench_pending; static float bench_wall[ENGINE_BENCH_N], bench_pipe[ENGINE_BENCH_N], bench_tmem[ENGINE_BENCH_N];
#include "mathf.h"
#include "vm.h"

#define FB_DISP0 2

/* buttons */
#define B_A 0x8000
#define B_B 0x4000
#define B_Z 0x2000
#define B_START 0x1000
#define B_DU 0x0800
#define B_DD 0x0400
#define B_DL 0x0200
#define B_DR 0x0100
#define B_L 0x0020
#define B_R 0x0010
#define B_CU 0x0008
#define B_CD 0x0004
#define B_CL 0x0002
#define B_CR 0x0001

enum { SRC_AUTO, SRC_DEMO, SRC_MIC };
static const char *const src_names[] = { "AUTO", "DEMO", "VRU ONLY" };
static const char *const src_long[] = { "AUDIO: AUTO (VRU + 10 S FALLBACK)", "AUDIO: DEMO (ALWAYS PRETEND)", "AUDIO: VRU ONLY (NEVER PRETEND)" };
static int src_mode = SRC_AUTO;
static int drive = DRIVE_SILENT, shown_mode = -1;
static u32 last_sound, t_prev;
static float t_since_switch, switch_interval = 15.0f, next_switch = 15.0f;
static int locked, show_names = 0, calib, calib_idx = -1, calib_prev = -1;
static float info_timer = 6.0f, mode_timer = 0.0f;
static u32 pad_prev;
static int disp = 0;
static int order[1024], norder, opos;
#define N_RATES 10
static const float intervals[N_RATES] = { 5, 10, 15, 20, 30, 45, 60, 90, 120, 0 };
static const char *const rate_names[N_RATES] = { "5 SECONDS", "10 SECONDS", "15 SECONDS", "20 SECONDS", "30 SECONDS",
    "45 SECONDS", "1 MINUTE", "90 SECONDS", "2 MINUTES", "OFF (MANUAL)" };
static int interval_i = 2;               /* 15 s default */
enum { SET_ALL, SET_ORIG, SET_MD2, SET_MD1 };
static const char *const set_names[] = { "ALL", "ORIGINALS", "MILKDROP 2", "MILKDROP 1" };
static int vis_set = SET_MD1;            /* default: MilkDrop 1 (falls back to all when a ROM has none) */
static int sens_i = 3;               /* SENSITIVITY: 1X..8X, default 4X */
static int skip_flash;               /* 1: leave out visualizations flagged for fast flashing */
static u32 rng = 0xA5A5A5u;
static int irand(int n) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return n > 0 ? (int)(rng % (u32)n) : 0; }
static char mode_msg[48];
volatile u32 g_dbg_preset;   /* read by tools/emu for per-preset stats */

/* quality: 0 auto, 1 high, 2 medium, 3 low (render 320x240 / 240x180 / 160x120) */
#ifndef QUALITY_DEF
#define QUALITY_DEF 2
#endif
static int quality = QUALITY_DEF, frame_cap = 1;       /* MEDIUM, 30 fps cap by default */
static const char *const q_names[] = { "AUTO", "HIGH", "MEDIUM", "LOW" };
static const char *const q_short[] = { "HIGH", "MED", "LOW" };
static u8 auto_lvl[1024];
static float aq_wait, aq_time; static int aq_frames;
static void quality_apply(void) {
    int idx = engine_current();
    if (quality == 0) engine_set_res(idx >= 0 ? auto_lvl[idx & 1023] : 0);
    else engine_set_res(quality - 1);
    aq_wait = 1.0f; aq_time = 0; aq_frames = 0;
}
/* auto: while a blend is visibly under way it runs at MEDIUM (or the preset's own lower level), and
   drops to LOW only if the frame rate still falls below ~25 fps. Afterwards the preset's own level
   returns; once the blend has fully finished AUTO measures ~1.25 s, stepping down a level below 25 fps
   (straight to LOW below 18) and
   remembering the level for that preset */
static int tr_low; static float tr_t, tr_fps = 30.0f;
#ifdef AUTO_TRACE
u8 g_atrace[4096][4]; int g_atrace_n; static float at_t;
#endif
static void quality_auto(float dt) {
#ifdef AUTO_TRACE
    at_t += dt;
    if (g_atrace_n < 4096) { u8 *e = g_atrace[g_atrace_n++]; e[0] = (u8)f2i(at_t * 10.0f); e[1] = (u8)engine_res();
        e[2] = (u8)(engine_blend_visible() ? 2 : engine_blending() ? 1 : 0); e[3] = (u8)clampi(f2i(dt > 0 ? 1.0f / dt : 0), 0, 255); }
#endif
    if (quality != 0) { aq_wait = 0.5f; aq_time = 0; aq_frames = 0; tr_low = 0; return; }
    int idx = engine_current() & 1023;
    if (dt > 0.0001f) tr_fps = tr_fps * 0.8f + (1.0f / dt) * 0.2f;
    if (engine_blend_visible()) {
        int want = tr_low ? 2 : auto_lvl[idx] > 1 ? auto_lvl[idx] : 1;
        if (engine_res() != want) { engine_set_res(want); tr_t = 0; tr_fps = 30.0f; }
        else if ((tr_t += dt) > 0.4f && want == 1 && tr_fps < 25.0f) tr_low = 1;    /* still too slow: LOW */
        aq_wait = 1.0f; aq_time = 0; aq_frames = 0;
        return;
    }
    tr_low = 0;
    if (engine_res() != auto_lvl[idx]) { engine_set_res(auto_lvl[idx]); aq_wait = 1.0f; aq_time = 0; aq_frames = 0; return; }
    if (engine_blending()) { aq_wait = 1.0f; aq_time = 0; aq_frames = 0; return; }   /* tail of a blend: don't measure */
    if (aq_wait > 0) { aq_wait -= dt; return; }
    aq_time += dt; aq_frames++;
    if (aq_time < 1.25f) return;
    float fps = (float)aq_frames / aq_time;
    int lvl = engine_res();
    if (fps < 25.0f && lvl < 2) {                 /* step down below 25 fps */
        int nl = (fps < 18.0f) ? 2 : lvl + 1;      /* far off: go straight to LOW */
        auto_lvl[idx] = (u8)nl; engine_set_res(nl); aq_wait = 0.5f;
    }
    else aq_wait = 1e9f;                       /* settled for this preset */
    aq_time = 0; aq_frames = 0;
}

/* menus */
enum { M_NONE, M_RATE, M_OPTIONS, M_CONTROLS, M_DIAG, M_BENCH };
static int menu = M_NONE, menu_sel, rate_sel;
static float menu_timer;
#define N_OPT 14

/* ------------------------------------------------------------------ preset order */
static int in_set(int i) {
    const char *nm = engine_name(i);
    if (nm[0] == 'z' && nm[1] == 'z' && nm[2] == '_') return 0;      /* hidden (calibration) */
    if (skip_flash && (engine_flags(i) & 4)) return 0;              /* fast flashing (presets_strobe.txt) */
    if (vis_set == SET_ORIG) return engine_set(i) == 0;
    if (vis_set == SET_MD2) return engine_set(i) == 1;
    if (vis_set == SET_MD1) return engine_set(i) == 2;
    return 1;
}
static void shuffle(void) {
    norder = 0;
    for (int i = 0; i < engine_count(); i++) {
        const char *nm = engine_name(i);
        if (nm[0] == 'z' && nm[1] == 'z' && nm[2] == '_') calib_idx = i;
        if (in_set(i)) order[norder++] = i;
    }
    if (norder == 0) { vis_set = SET_ALL; for (int i = 0; i < engine_count(); i++) if (in_set(i)) order[norder++] = i; }
#ifndef SEQ_TEST
    for (int i = norder - 1; i > 0; i--) { int j = irand(i + 1); int t = order[i]; order[i] = order[j]; order[j] = t; }
    opos = 0;
#else
    opos = SEQ_START;
#endif
}
static void quality_apply(void);
static float tk_ms(u32 t) { return (float)(s32)t * (1000.0f / (float)(s32)TICKS_PER_SEC); }
static float pf_load_pending = -1;
static void go_preset(int idx, int soft) {
    u32 lt0 = plat_ticks();
    engine_select(idx, soft);
    pf_load_pending = tk_ms(plat_ticks() - lt0);
    if (quality == 0) quality_apply();
    plat_log(engine_name(engine_current()));
    t_since_switch = 0;
    next_switch = switch_interval > 0 ? switch_interval : 1e9f;
    info_timer = 4.0f;
}
static void next_preset(int dir, int soft) {
    if (!norder) return;
    opos = (opos + dir + norder) % norder;
    go_preset(order[opos], soft);
}
static void set_rate(int i) {
    interval_i = clampi(i, 0, N_RATES - 1);
    switch_interval = intervals[interval_i];
    next_switch = switch_interval > 0 ? switch_interval : 1e9f;
    t_since_switch = 0;
}
static void set_mode_msg(const char *s) {
    int i = 0; while (s[i] && i < 47) { mode_msg[i] = s[i]; i++; } mode_msg[i] = 0;
    mode_timer = 3.5f;
    plat_log(mode_msg);
}

void app_init(void) {
    plat_boot_stage("LOADING PRESETS...");
    int n = engine_load_index(plat_rom_assets() + 16);
    if (n == 0) plat_boot_stage("NO PRESETS IN ROM!");
    plat_boot_stage("RSP SELF-TEST...");
    rsp_result = rsp_selftest_run();
    plat_boot_stage(rsp_result == 0 ? "RSP SELF-TEST: OK" : "RSP SELF-TEST: FAILED (SEE PERF READOUT)");
    plat_boot_stage("STARTING VRU...");
    vru_init();
    audio_init(plat_ticks() | 1);
    rng ^= plat_ticks();
    vm_seed(plat_ticks() | 1);
    engine_init();
    shuffle();
#ifdef SEQ_TEST
    src_mode = SRC_DEMO; set_rate(0); switch_interval = 4.0f;
#ifdef SEQ_SWEEP
    switch_interval = 6.5f;
#endif
#endif
    go_preset(order[opos], 0);
    quality_apply();
#ifdef SEQ_LOCK
    locked = 1;
#endif
#ifdef SEQ_QUALITY
    quality = SEQ_QUALITY; quality_apply();
#endif
#ifdef SEQ_UNCAP
    frame_cap = 0;
#endif
    plat_set_frame_cap(frame_cap ? 2 : 1);
    t_prev = last_sound = plat_ticks();
    plat_boot_stage("READY");
}

/* ------------------------------------------------------------------ HUD */
static void name_line(char *out, const char *nm, int maxc) {   /* fit into maxc (<= 44) columns */
    int n = 0; while (nm[n]) n++;
    if (maxc > 44) maxc = 44;
    if (maxc < 4) maxc = 4;
    if (n <= maxc) { for (int i = 0; i <= n; i++) out[i] = nm[i]; return; }
    for (int i = 0; i < maxc - 2; i++) out[i] = nm[i];
    out[maxc - 2] = '.'; out[maxc - 1] = '.'; out[maxc] = 0;
}
/* ------------------------------------------------------------------ performance readout */
#ifdef SEQ_PERF
static int perf_show = 1;
#else
static int perf_show;
#endif
enum { PF_EQ, PF_WARP, PF_SHAPE, PF_COMP, PF_HUD, PF_JOY, PF_RDP, PF_VSYNC, PF_FRAME, PF_MESH, PF_N };
static u32 pf_acc[PF_N], pf_frames, pf_last[PF_N], pf_worst[PF_N], pf_worst_run[PF_N];
static float pf_avg[PF_N], pf_fps, pf_win, pf_wwin, pf_load_ms;
static u32 pf_t_frame;
static void perf_frame_end(u32 t_now, float dt) {
    /* gather this frame's counters */
    u32 f[PF_N];
    for (int i = 0; i < 4; i++) { f[i] = g_perf_eng[i]; g_perf_eng[i] = 0; }
    f[PF_HUD] = pf_last[PF_HUD];
    f[PF_JOY] = g_perf_joy; g_perf_joy = 0;
    f[PF_RDP] = g_perf_rdp_stall; g_perf_rdp_stall = 0;
    f[PF_VSYNC] = g_perf_vsync; g_perf_vsync = 0;
    f[PF_FRAME] = t_now - pf_t_frame; pf_t_frame = t_now;
    f[PF_MESH] = g_perf_mesh; g_perf_mesh = 0;
    for (int i = 0; i < PF_N; i++) pf_acc[i] += f[i];
    pf_frames++;
    if (f[PF_FRAME] > pf_worst_run[PF_FRAME]) for (int i = 0; i < PF_N; i++) pf_worst_run[i] = f[i];
    pf_win += dt; pf_wwin += dt;
    if (pf_win >= 0.5f) {
        for (int i = 0; i < PF_N; i++) { pf_avg[i] = tk_ms(pf_acc[i]) / (float)(s32)pf_frames; pf_acc[i] = 0; }
        pf_fps = (float)(s32)pf_frames / pf_win; pf_frames = 0; pf_win = 0;
    }
    if (pf_wwin >= 2.0f) { for (int i = 0; i < PF_N; i++) { pf_worst[i] = pf_worst_run[i]; pf_worst_run[i] = 0; } pf_wwin = 0; }
}
static int put_num(char *b, int k, float v, int dec) {      /* non-negative, 0 or 1 decimals */
    if (v < 0) v = 0;
    if (v > 9999) v = 9999;
    int iv = f2i(v * (dec ? 10.0f : 1.0f) + 0.5f);
    char t[8]; int n = 0;
    int ip = dec ? iv / 10 : iv;
    do { t[n++] = (char)('0' + ip % 10); ip /= 10; } while (ip);
    while (n) b[k++] = t[--n];
    if (dec) { b[k++] = '.'; b[k++] = (char)('0' + iv % 10); }
    b[k] = 0;
    return k;
}
static int put_str(char *b, int k, const char *s) { while (*s) b[k++] = *s++; b[k] = 0; return k; }
static int perf_step(int bh) { return (10 * SCR_H + bh - 1) / bh; }      /* 10 buffer pixels per line */
static void draw_perf(int fb) {
    int bw_, bh_; plat_fb_size(fb, &bw_, &bh_);
    int st = perf_step(bh_);
    char b[48]; int k, y = 34;
    k = put_str(b, 0, "FPS "); k = put_num(b, k, pf_fps, 1);
    k = put_str(b, k, "  Q "); k = put_str(b, k, q_short[engine_res()]);
    k = put_str(b, k, "  #"); k = put_num(b, k, (float)engine_current(), 0);
    hud_text(fb, 10, y, b, 0xFFFFFF, 255); y += st;
    k = put_str(b, 0, "FRAME "); k = put_num(b, k, pf_avg[PF_FRAME], 1);
    k = put_str(b, k, " MS  WORST "); k = put_num(b, k, tk_ms(pf_worst[PF_FRAME]), 0);
    hud_text(fb, 10, y, b, 0xFFFFFF, 255); y += st;
    k = put_str(b, 0, "EQU "); k = put_num(b, k, pf_avg[PF_EQ], 1);
    k = put_str(b, k, " WARP "); k = put_num(b, k, pf_avg[PF_WARP], 1);
    k = put_str(b, k, " SHAPE "); k = put_num(b, k, pf_avg[PF_SHAPE], 1);
    hud_text(fb, 10, y, b, 0xC0E0FF, 255); y += st;
    k = put_str(b, 0, "COMP "); k = put_num(b, k, pf_avg[PF_COMP], 1);
    k = put_str(b, k, " TEXT "); k = put_num(b, k, pf_avg[PF_HUD], 1);
    k = put_str(b, k, " PAD "); k = put_num(b, k, pf_avg[PF_JOY], 1);
    hud_text(fb, 10, y, b, 0xC0E0FF, 255); y += st;
    k = put_str(b, 0, "RDP WAIT "); k = put_num(b, k, pf_avg[PF_RDP], 1);
    k = put_str(b, k, " VSYNC "); k = put_num(b, k, pf_avg[PF_VSYNC], 1);
    hud_text(fb, 10, y, b, 0xFFD080, 255); y += st;
    k = put_str(b, 0, "W: E"); k = put_num(b, k, tk_ms(pf_worst[PF_EQ]), 0);
    k = put_str(b, k, " W"); k = put_num(b, k, tk_ms(pf_worst[PF_WARP]), 0);
    k = put_str(b, k, " S"); k = put_num(b, k, tk_ms(pf_worst[PF_SHAPE]), 0);
    k = put_str(b, k, " C"); k = put_num(b, k, tk_ms(pf_worst[PF_COMP]), 0);
    k = put_str(b, k, " R"); k = put_num(b, k, tk_ms(pf_worst[PF_RDP]), 0);
    k = put_str(b, k, " P"); k = put_num(b, k, tk_ms(pf_worst[PF_JOY]), 0);
    hud_text(fb, 10, y, b, 0xFF9090, 255); y += st;
    k = put_str(b, 0, "LAST LOAD "); k = put_num(b, k, pf_load_ms, 0); k = put_str(b, k, " MS");
    hud_text(fb, 10, y, b, 0xA0A0A0, 255); y += st;
    if (rsp_result == 0) {
        static const char *const grid[3] = { "FULL", "HALF", "QUARTER" };
        k = put_str(b, 0, "MESH "); k = put_num(b, k, pf_avg[PF_MESH], 1);
        if (g_mesh_info & 8) { k = put_str(b, k, (g_mesh_info & 4) ? " BATCH " : " SCALAR "); k = put_str(b, k, grid[g_mesh_info & 3]); }
        else k = put_str(b, k, " NO PV CODE");
        hud_text(fb, 10, y, b, 0x80FFC0, 255);
    } else {
        k = put_str(b, 0, (rsp_result & 0x80000000u) ? "RSP TIMEOUT" : "RSP FAIL");
        for (int t = 0; t < RSPST_NTESTS && k < 40; t++) if ((rsp_result >> t) & 1) { k = put_str(b, k, " T"); k = put_num(b, k, (float)t, 0); }
        hud_text(fb, 10, y, b, 0xFF6060, 255);
    }
}
static void opt_value(int i, char *buf) {
    const char *v = "";
    switch (i) {
    case 0: v = rate_names[interval_i]; break;
    case 1: v = show_names ? "ON" : "OFF"; break;
    case 2: if (quality == 0) {
                static char b[16]; const char *a = "AUTO (", *q = q_short[engine_res()]; int k = 0;
                while (*a) b[k++] = *a++; while (*q) b[k++] = *q++; b[k++] = ')'; b[k] = 0; v = b;
            } else v = q_names[quality];
            break;
    case 3: v = frame_cap ? "30 FPS CAP" : "UNLOCKED"; break;
    case 4: v = perf_show ? "ON" : "OFF"; break;
    case 5: v = src_names[src_mode]; break;
    case 6: v = set_names[vis_set]; break;
    case 7: v = skip_flash ? "SKIP" : "SHOW"; break;
    case 8: v = vru_type() ? "JAPAN (EXP)" : "US"; break;
    case 9: { static const char *const sn[8] = { "1X", "2X", "3X", "4X", "5X", "6X", "7X", "8X" }; v = sn[sens_i]; } break;
    }
    int k = 0; while (v[k]) { buf[k] = v[k]; k++; } buf[k] = 0;
}
static const char *const opt_label[N_OPT] = { "CYCLE RATE", "SHOW NAMES", "QUALITY", "FRAME RATE", "PERF READOUT", "AUDIO SOURCE", "VISUALS", "FLASHING",
                                              "VRU TYPE", "SENSITIVITY", "VRU DIAGNOSTICS", "RDP BENCHMARK", "CONTROLS", "CLOSE" };

/* menu panel geometry, shared by the RDP box pass and the text pass */
static int panel(int *x0, int *y0, int *x1, int *y1) {
    switch (menu) {
    case M_RATE: *x0 = 96; *y0 = 50; *x1 = 224; *y1 = 50 + 22 + N_RATES * 11; return 1;
    case M_OPTIONS: *x0 = 36; *x1 = 284; *y0 = (240 - (30 + N_OPT * 12)) / 2; *y1 = *y0 + 30 + N_OPT * 12; return 1;   /* centred */
    case M_CONTROLS: case M_DIAG: *x0 = 26; *y0 = 30; *x1 = 294; *y1 = 214; return 1;
    }
    return 0;
}
static void queue_boxes(void) {
    int x0, y0, x1, y1;
    engine_overlay_clear();
    if (perf_show && menu == M_NONE && !calib) {
        static const int hh[3] = { 240, 180, 120 };
        int full = engine_res() != 0, st = perf_step(full ? 240 : hh[engine_res()]);
        engine_overlay_box(6, 32, 214, 36 + 8 * st, 0x000000B0u);
    }
    if (!panel(&x0, &y0, &x1, &y1)) return;
    engine_overlay_box(x0, y0, x1, y1, 0x101420E0u);              /* panel */
    engine_overlay_box(x0, y0, x1, y0 + 1, 0x5070C0FFu);          /* top rule */
    if (menu == M_RATE) engine_overlay_box(x0 + 4, y0 + 19 + rate_sel * 11, x1 - 4, y0 + 29 + rate_sel * 11, 0x3060C0FFu);
    if (menu == M_OPTIONS) engine_overlay_box(x0 + 4, y0 + 21 + menu_sel * 12, x1 - 4, y0 + 32 + menu_sel * 12, 0x3060C0FFu);
}

static void draw_hud(int fb, float dt) {
    if (info_timer > 0) info_timer -= dt;
    if (mode_timer > 0) mode_timer -= dt;
    if (show_names && info_timer > 0 && menu == M_NONE && !calib) {
        int a = clampi(f2i(info_timer * 255.0f), 0, 255);
        char b[48]; name_line(b, engine_name(engine_current()), hud_chars_fit(fb, 30) - 1);
        hud_text(fb, 30, 206, b, 0xFFFFFF, a);
    }
    if (locked && menu == M_NONE && mode_timer <= 0) hud_text_right(fb, 290, 22, "LOCKED", 0xFFD040, 255);   /* a message uses that line */
    if (mode_timer > 0 && menu == M_NONE) {
        int a = clampi(f2i(mode_timer * 255.0f), 0, 255);
        hud_text(fb, 30, 22, mode_msg, 0x80FFC0, a);
    }
    int x0, y0, x1, y1;
    if (!panel(&x0, &y0, &x1, &y1)) return;
    if (menu == M_RATE) {
        hud_text(fb, x0 + 8, y0 + 6, "CYCLE RATE", 0xFFD040, 255);
        for (int i = 0; i < N_RATES; i++)
            hud_text(fb, x0 + 12, y0 + 20 + i * 11, rate_names[i], i == rate_sel ? 0xFFFFFF : 0xA0A0A0, 255);
    } else if (menu == M_OPTIONS) {
        hud_text(fb, x0 + 8, y0 + 6, "OPTIONS", 0xFFD040, 255);
        hud_text(fb, x1 - 98, y0 + 6, "A=OK  B=BACK", 0x8090B0, 255);
        for (int i = 0; i < N_OPT; i++) {
            u32 c = i == menu_sel ? 0xFFFFFF : 0xA0A0A0;
            hud_text(fb, x0 + 12, y0 + 23 + i * 12, opt_label[i], c, 255);
            if (i < 10) {
                char v[24]; opt_value(i, v);
                char b[32]; int k = 0;
                b[k++] = '\x81'; b[k++] = ' ';
                for (int j = 0; v[j]; j++) b[k++] = v[j];
                b[k++] = ' '; b[k++] = '\x82'; b[k] = 0;
                hud_text(fb, x0 + 116, y0 + 23 + i * 12, b, c, 255);
            }
        }
    } else if (menu == M_CONTROLS) {
        int y = y0 + 6;
        hud_text(fb, x0 + 8, y, "MILKDROP64 - CONTROLS", 0xFFD040, 255); y += 14;
        static const char *const lines[] = {
            "C\x81 / C\x82   PREVIOUS / NEXT VISUAL", "C\x7f / C\x80   CYCLE RATE MENU", "A / B     NEXT / PREVIOUS (ALSO)",
            "Z         RANDOM VISUAL (CUT)", "R         LOCK / UNLOCK VISUAL", "L         AUDIO SOURCE MODE",
            "D\x7f        VRU DIAGNOSTICS", "D\x80        NAMES ON / OFF", "START     OPTIONS MENU", "Z+START   CALIBRATION", "IN MENUS  D-PAD OR STICK MOVES" };
        for (int i = 0; i < 11; i++) { hud_text(fb, x0 + 8, y, lines[i], 0xFFFFFF, 255); y += 10; }
        y += 4;
        hud_text(fb, x0 + 8, y, "VRU:", 0xFFD040, 255);
        hud_text(fb, x0 + 38, y, vru_ready() ? "LISTENING" : (vru_found() ? "FOUND, STARTING" : "NOT FOUND (PORT 4)"), 0xFFFFFF, 255); y += 10;
        hud_text(fb, x0 + 8, y, "NOW:", 0xFFD040, 255);
        hud_text(fb, x0 + 38, y, drive == DRIVE_REAL ? "SOUND FROM VRU" : drive == DRIVE_PRETEND ? "PRETEND MUSIC" : "WAITING FOR SOUND", 0xFFFFFF, 255); y += 10;
        hud_text(fb, x0 + 8, y, "ANY BUTTON CLOSES", 0x8090B0, 255);
    } else if (menu == M_DIAG) {
        char lines[16][40];
        int n = vru_diag_lines(lines, 16);
        hud_text(fb, x0 + 8, y0 + 6, "VRU DIAGNOSTICS (D\x7f / B CLOSES)", 0xFFD040, 255);
        for (int i = 0; i < n; i++) hud_text(fb, x0 + 8, y0 + 20 + i * 11, lines[i], 0xFFFFFF, 255);
    }
}

static void draw_calib(int fb) {
    char b[40] = "BIAS S +00/32  T +00/32";
    int bs = f2i(g_bias_s * 32.0f + (g_bias_s >= 0 ? 0.5f : -0.5f)), bt = f2i(g_bias_t * 32.0f + (g_bias_t >= 0 ? 0.5f : -0.5f));
    b[7] = bs < 0 ? '-' : '+'; b[8] = (char)('0' + (bs < 0 ? -bs : bs) / 10 % 10); b[9] = (char)('0' + (bs < 0 ? -bs : bs) % 10);
    b[17] = bt < 0 ? '-' : '+'; b[18] = (char)('0' + (bt < 0 ? -bt : bt) / 10 % 10); b[19] = (char)('0' + (bt < 0 ? -bt : bt) % 10);
    hud_text(fb, 30, 196, "CALIBRATION: PICTURE MUST STAY STILL", 0xFFD040, 255);
    hud_text(fb, 30, 206, b, 0xFFFFFF, 255);
    hud_text(fb, 30, 216, "D-PAD NUDGES, A REDRAWS, Z+START EXITS", 0xA0A0A0, 255);
}

/* ------------------------------------------------------------------ input */
static void apply_option(int i, int dir) {          /* dir: -1/+1 change, 0 = A pressed */
    switch (i) {
    case 0: if (dir) set_rate(interval_i + dir); break;
    case 1: if (dir) show_names = !show_names; break;
    case 2: if (dir) { quality = (quality + dir + 4) % 4; quality_apply(); } break;
    case 3: if (dir) { frame_cap = !frame_cap; plat_set_frame_cap(frame_cap ? 2 : 1); } break;
    case 4: if (dir) perf_show = !perf_show; break;
    case 5: if (dir) { src_mode = (src_mode + dir + 3) % 3; shown_mode = -1; } break;
    case 6: if (dir) { vis_set = (vis_set + dir + 4) % 4; shuffle(); next_preset(0, 1); } break;
    case 7: if (dir) {
                skip_flash = !skip_flash; shuffle();
                if (skip_flash && (engine_flags(engine_current()) & 4)) next_preset(0, 1);   /* leave a flashing one now */
            } break;
    case 8: if (dir) {                                /* US VRU / Japanese VRS (experimental) */
                vru_set_type(!vru_type());
                set_mode_msg(vru_type() ? "VRU: JAPANESE (EXPERIMENTAL)" : "VRU: US");
            } break;
    case 9: if (dir) { sens_i = (sens_i + dir + 8) % 8; audio_set_sensitivity((float)(sens_i + 1)); } break;
    }
}
/* analog stick -> D-pad presses: deflect past ~40% to press, back under ~20% to release;
   holding repeats after 0.4 s, every 0.15 s */
static u32 stick_held; static float stick_rep;
static u32 stick_press(u32 raw, float dt) {
    int sx = (s8)((raw >> 8) & 0xFF), sy = (s8)(raw & 0xFF);
    u32 dir = stick_held;
    if (stick_held & (B_DU | B_DD)) { if (sy < 20 && sy > -20) dir &= ~(B_DU | B_DD); }
    else if (sy > 40) dir |= B_DU; else if (sy < -40) dir |= B_DD;
    if (stick_held & (B_DL | B_DR)) { if (sx < 20 && sx > -20) dir &= ~(B_DL | B_DR); }
    else if (sx > 40) dir |= B_DR; else if (sx < -40) dir |= B_DL;
    u32 out = dir & ~stick_held;                       /* newly pushed */
    if (out) stick_rep = 0.4f;
    else if (dir) { stick_rep -= dt; if (stick_rep <= 0) { out = dir; stick_rep = 0.15f; } }
    stick_held = dir;
    return out;
}
static int opt_touched;             /* the selected option was changed with left/right */
static void handle_menu(u32 press) {
    if (menu == M_RATE) {
        if (press & (B_CU | B_DU)) { if (rate_sel > 0) rate_sel--; set_rate(rate_sel); menu_timer = 5.0f; }
        if (press & (B_CD | B_DD)) { if (rate_sel < N_RATES - 1) rate_sel++; set_rate(rate_sel); menu_timer = 5.0f; }
        if (press & B_A) { set_rate(rate_sel); menu = M_NONE; }               /* select: close immediately */
        else if (press & (B_B | B_START)) menu = M_NONE;
        return;
    }
    if (menu == M_OPTIONS) {
        if (press & (B_DU | B_CU)) { menu_sel = (menu_sel + N_OPT - 1) % N_OPT; opt_touched = 0; }
        if (press & (B_DD | B_CD)) { menu_sel = (menu_sel + 1) % N_OPT; opt_touched = 0; }
        if (press & (B_DL | B_CL)) { apply_option(menu_sel, -1); opt_touched = 1; }
        if (press & (B_DR | B_CR)) { apply_option(menu_sel, +1); opt_touched = 1; }
        if (press & B_A) {
            /* A confirms what is shown. Only an ON/OFF item left untouched is flipped by A itself
               (so A after left/right no longer undoes the change) */
            if (menu_sel == 1 && !opt_touched) show_names = !show_names;
            if (menu_sel == 4 && !opt_touched) perf_show = !perf_show;
            if (menu_sel == 7 && !opt_touched) apply_option(7, 1);
            if (menu_sel == 8 && !opt_touched) apply_option(8, 1);
            if (menu_sel == 10) { menu = M_DIAG; return; }
            if (menu_sel == 11) { menu = M_BENCH; bench_pending = 1; bench_page = 0; return; }
            if (menu_sel == 12) { menu = M_CONTROLS; return; }
            menu = M_NONE;                                                     /* select: close immediately */
            return;
        }
        if (press & (B_B | B_START)) menu = M_NONE;
        return;
    }
    if (menu == M_BENCH && !bench_pending && !cpub_pending) {
        if (bench_page == 0 && (press & B_A)) { bench_page = 1; cpub_pending = 1; return; }    /* A: CPU page */
        if (press) menu = M_NONE;
        return;
    }
    if (menu == M_CONTROLS) { if (press) menu = M_NONE; return; }
    if (menu == M_DIAG) { if (press & (B_DU | B_B | B_A | B_START)) menu = M_NONE; return; }
}

static void draw_bench(int fb) {
    static const int ww[3] = { 320, 240, 160 }, hh[3] = { 240, 180, 120 };
    char b[48]; int k;
    k = put_str(b, 0, "RDP BENCHMARK  "); k = put_num(b, k, (float)ww[engine_res()], 0); k = put_str(b, k, "X"); k = put_num(b, k, (float)hh[engine_res()], 0);
    hud_text(fb, 14, 10, b, 0xFFD040, 255);
    hud_text(fb, 14, 24, "MS PER RUN     WALL   RDP  TMEM", 0x8090B0, 255);
    for (int t = 0; t < ENGINE_BENCH_N; t++) {
        k = put_str(b, 0, g_bench_names[t]);
        while (k < 15) b[k++] = ' ';
        b[k] = 0;
        float v[3] = { bench_wall[t], bench_pipe[t], bench_tmem[t] };
        for (int c = 0; c < 3; c++) {
            char nb[12]; int n = put_num(nb, 0, v[c], 1);
            int w = c == 0 ? 5 : 6;
            while (n < w) { for (int i = n; i > 0; i--) nb[i] = nb[i - 1]; nb[0] = ' '; n++; nb[n] = 0; }
            k = put_str(b, k, nb);
        }
        hud_text(fb, 14, 38 + t * 13, b, 0xFFFFFF, 255);
    }
    hud_text(fb, 14, 38 + ENGINE_BENCH_N * 13 + 4, "PHOTO THIS - A: CPU PAGE  B: CLOSE", 0x80FFC0, 255);
}
static int put_pad(char *b, int k, float v, int dec, int w) {
    char nb[12]; int n = put_num(nb, 0, v, dec);
    while (n < w) { for (int i = n; i > 0; i--) nb[i] = nb[i - 1]; nb[0] = ' '; n++; nb[n] = 0; }
    return put_str(b, k, nb);
}
static void draw_cpub(int fb) {
    static const int ww[3] = { 320, 240, 160 }, hh[3] = { 240, 180, 120 };
    char b[48]; int k;
    k = put_str(b, 0, "CPU BENCHMARK  "); k = put_num(b, k, (float)ww[engine_res()], 0); k = put_str(b, k, "X"); k = put_num(b, k, (float)hh[engine_res()], 0);
    hud_text(fb, 14, 8, b, 0xFFD040, 255);
    hud_text(fb, 14, 21, "CYCLES OR MS    CONSOLE   EMU  RATIO", 0x8090B0, 255);
    for (int t = 0; t < CPUB_N; t++) {
        k = put_str(b, 0, g_cpub_names[t]);
        while (k < 15) b[k++] = ' ';
        b[k] = 0;
        float v = g_cpub_res[t], r = g_cpub_ref[t];
        k = put_pad(b, k, v, 1, 8);
        if (r > 0) { k = put_pad(b, k, r, 1, 7); k = put_pad(b, k, v / r, 1, 6); k = put_str(b, k, "X"); }
        else k = put_str(b, k, "      -");
        hud_text(fb, 14, 34 + t * 11, b, g_cpub_cyc[t] ? 0xFFFFFF : 0xC0E0FF, 255);
    }
    int ok = (int)g_cpub_res[CPUB_N];
    k = put_str(b, 0, "MESH PRESET #"); k = put_num(b, k, g_cpub_res[CPUB_N + 1], 0);
    k = put_str(b, k, ok > 0 ? " BATCHED" : ok == 0 ? " NOT BATCHED" : " NO PV CODE");
    hud_text(fb, 14, 34 + CPUB_N * 11 + 3, b, 0xFFD080, 255);
    hud_text(fb, 14, 34 + CPUB_N * 11 + 15, "PHOTO THIS SCREEN - ANY BUTTON CLOSES", 0x80FFC0, 255);
}
void app_frame(void) {
    u32 now = plat_ticks();
    float dt = (float)(s32)((now - t_prev) >> 4) * (16.0f / (float)TICKS_PER_SEC);
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.2f) dt = 0.2f;
    t_prev = now;

    u32 raw = plat_pad();
    u32 pad = raw >> 16;
    u32 press = pad & ~pad_prev;
    pad_prev = pad;
    if (menu != M_NONE) press |= stick_press(raw, dt);     /* analog stick acts as a D-pad in menus */
    else stick_press(0, dt);

    if ((pad & B_Z) && (press & B_START) && calib_idx >= 0) {            /* Z + START: calibration */
        calib ^= 1; menu = M_NONE;
        if (calib) { calib_prev = engine_current(); engine_select(calib_idx, 0); }
        else go_preset(calib_prev >= 0 ? calib_prev : order[opos], 0);
        press = 0;
    }
    if (calib) {
        if (press & B_DR) g_bias_s += 1.0f / 32.0f;
        if (press & B_DL) g_bias_s -= 1.0f / 32.0f;
        if (press & B_DD) g_bias_t += 1.0f / 32.0f;
        if (press & B_DU) g_bias_t -= 1.0f / 32.0f;
        if (press & B_A) engine_select(calib_idx, 0);
        press = 0;
    }
    if (menu != M_NONE) {
        handle_menu(press);
        if (menu == M_RATE) { menu_timer -= dt; if (menu_timer <= 0) menu = M_NONE; }   /* hides 5 s after last press */
    } else if (press) {
        if (press & (B_CR | B_A | B_DR)) next_preset(1, 1);
        if (press & (B_CL | B_B | B_DL)) next_preset(-1, 1);
        if (press & B_Z) { opos = irand(norder); go_preset(order[opos], 0); }
        if (press & B_R) { locked ^= 1; set_mode_msg(locked ? "VISUAL LOCKED" : "VISUAL UNLOCKED"); }
        if (press & B_DD) { show_names = !show_names; set_mode_msg(show_names ? "NAMES ON" : "NAMES OFF"); if (show_names) info_timer = 4.0f; }
        if (press & B_START) { menu = M_OPTIONS; menu_sel = 0; opt_touched = 0; }
        if (press & B_DU) menu = M_DIAG;
        if (press & B_L) { src_mode = (src_mode + 1) % 3; set_mode_msg(src_long[src_mode]); shown_mode = -1; }
        if (press & (B_CU | B_CD)) { menu = M_RATE; rate_sel = interval_i; menu_timer = 5.0f; }
    }

    /* ---- audio source: VRU sound gate, 10 s fallback to pretend */
    vru_poll(now);
    int hearing = vru_hearing();
    int onset = vru_take_onset();
    if (hearing) last_sound = now;
    float silence = (float)(s32)((now - last_sound) >> 4) * (16.0f / (float)TICKS_PER_SEC);
    if (src_mode == SRC_DEMO) drive = DRIVE_PRETEND;
    else if (hearing) drive = DRIVE_REAL;
    else if (src_mode == SRC_AUTO && silence >= 10.0f) drive = DRIVE_PRETEND;
    else drive = DRIVE_SILENT;
    int label = (drive == DRIVE_PRETEND) ? 2 : (drive == DRIVE_REAL ? 1 : (shown_mode == 1 ? 1 : 0));
    if (label != shown_mode) {
        if (label == 1) set_mode_msg("\x7f SOUND DETECTED (VRU)");
        else if (label == 2) set_mode_msg(src_mode == SRC_DEMO ? "DEMO MODE" : "NO SOUND FOR 10 S - PRETEND MODE");
        else set_mode_msg(vru_found() ? "LISTENING..." : "NO VRU - PRETEND IN 10 S");
        shown_mode = label;
    }
    audio_update(dt, drive, vru_level(), drive == DRIVE_REAL ? onset : 0);   /* 2 = late onset */
    quality_auto(dt);

    /* ---- auto switching */
    t_since_switch += dt;
    if (!locked && !calib && !engine_blending() && t_since_switch > next_switch) {
        int hard = g_audio.beat && irand(100) < 25;
        next_preset(1, !hard);
    }

    /* ---- render: menu panels go through the RDP (fast), text through the CPU */
#ifdef SEQ_SWEEP
    g_dbg_preset = ((u32)engine_current() & 0xFFFFu) | ((engine_blending() || t_since_switch < 3.0f) ? 0x10000u : 0u) | (menu != M_NONE ? 0x20000u : 0u);
#else
    g_dbg_preset = ((u32)engine_current() & 0xFFFFu) | (engine_blending() ? 0x10000u : 0u) | (menu != M_NONE ? 0x20000u : 0u);
#endif
#ifdef SEQ_CPUBENCH
    { static int cb; if (++cb == 40) cpubench_run(FB_DISP0 + (disp + 1) % 3, g_cpub_res); }
#endif
    if (menu == M_BENCH) {                      /* RDP benchmark: run once, then show the table */
        int fbb = FB_DISP0 + disp;
        if (bench_pending) { engine_bench(fbb, FB_DISP0 + (disp + 1) % 3, bench_wall, bench_pipe, bench_tmem); bench_pending = 0; }
        if (cpub_pending) { cpubench_run(FB_DISP0 + (disp + 1) % 3, g_cpub_res); cpub_pending = 0; }
        engine_clear16(fbb);
        plat_fb_format(fbb, SCR_W, SCR_H, 1);
        if (bench_page) draw_cpub(fbb); else draw_bench(fbb);
        plat_fb_flush(fbb);
        plat_present(fbb);
        disp = (disp + 1) % 3;
        return;
    }
    int fb = FB_DISP0 + disp;
    queue_boxes();
    /* full 320x240 display only while menus/readouts/messages need the room; otherwise the
       picture stays at the render size and the video interface scales it (much less RDP work) */
    /* full 320x240 output whenever text must look exactly like HIGH: menus, calibration, the perf readout,
       and at MEDIUM also the name, messages and LOCKED (the video interface's 1.33x stretch makes every
       third pixel column/row double, which distorts small text). At LOW those three use the 3x5 font
       instead and the picture stays at 160x120 */
    int text_up = (show_names && info_timer > 0) || mode_timer > 0 || locked;
    int full = menu != M_NONE || calib || (perf_show && engine_res() != 0) || (engine_res() == 1 && text_up);
#ifdef FORCE_FULL
    full = 1;
#endif
    int dw, dh;
    engine_frame(dt, fb, full, &dw, &dh);
    plat_fb_format(fb, dw, dh, 1);
    u32 ht0 = plat_ticks();
    draw_hud(fb, dt);
    if (perf_show && menu == M_NONE && !calib) draw_perf(fb);
    pf_last[PF_HUD] = plat_ticks() - ht0;
    if (calib) draw_calib(fb);
    plat_fb_flush(fb);
    plat_present(fb);
    if (pf_load_pending >= 0) { pf_load_ms = pf_load_pending; pf_load_pending = -1; }
    perf_frame_end(plat_ticks(), dt);
    disp = (disp + 1) % 3;
}

/* harness hooks */
void app_debug_select(int idx, int soft) { for (int i = 0; i < norder; i++) if (order[i] == idx) opos = i; go_preset(idx, soft); }
void app_debug_lock(int on) { locked = on; }
void app_debug_quality(int q) { quality = q; quality_apply(); }

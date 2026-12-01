/* SONG LAB: plays nothing itself; you play the Song Lab test song (tools/vrusong.py) into the VRU and
 * it compares, as the song goes, what the song really contains, what the VRU heard, and what
 * MilkDrop64's audio model synthesises from it (the bass and kick the VRU can't hear).
 *
 * Built instead of app.c (APP=songlab ./build.sh). Uses the same VRU driver and audio model as
 * MilkDrop64, so what it shows is what the visualizer gets.
 *
 * Controls: A arm (clears; the song's sync beep = time 0)   B sync now
 *           C-Up: VRU sampling NORMAL / CHOP 1.0 S / CHOP 0.5 S (stop and restart the VRU while it
 *                 hears sound, to get a level reading each time)
 *           C-Down: synthesis NEW (follows the VRU timing) / OLD (before Nov 23), for comparison
 *           C-Left / C-Right: sensitivity 1X..8X      L / R or D-Left / D-Right: page
 *           D-Up / D-Down: how late the VRU reports a sound (onset lag), 10 ms steps
 *           Z: restart the VRU
 * Pages: LIVE (the last 20 s as graphs), SECTIONS (one line per song section), HELP.
 */
#include "types.h"
#include "plat.h"
#include "hud.h"
#include "vru.h"
#include "audio.h"
#include "songlab_sched.h"

#define B_A 0x8000
#define B_B 0x4000
#define B_Z 0x2000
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

#define FB0 2
#define LH 10
#define GN 200                    /* graph samples, 100 ms each = 20 s */

enum { P_LIVE, P_SEC, P_HELP, P_N };
static const char *const page_name[P_N] = { "LIVE", "SECTIONS", "HELP" };
static int page, disp, sync_state, chop_i, sens_i = 3;
static const int chop_ms[3] = { 0, 1000, 500 };
static const char *const chop_name[3] = { "NORMAL", "CHOP 1.0 S", "CHOP 0.5 S" };
static u32 pad_prev, last_now, tick_rem, clk, t0, t_sample;
#define TICKS_PER_MS (TICKS_PER_SEC / 1000u)

/* graphs (one entry per 100 ms) */
static u8 g_low[GN], g_mid[GN], g_vru[GN], g_bass[GN], g_smid[GN];
static int g_pos;
static u8 vru_mark;               /* events since the last sample: 1 onset, 2 result, 4 cancel */

/* per section */
typedef struct { u32 frames, heard, onsets, results, cancels, chops, chop_res, kicks, lvl_n; float lvl, bass, err; u32 err_n; } Sec;
static Sec sec[SONG_NSEC];
static int c_busy, c_cancel, c_res, c_chop_res;
static u32 c_kicks, kick_flash;
static float last_dt;

static char *s_(char *d, const char *s) { while (*s) *d++ = *s++; *d = 0; return d; }
static char *n_(char *d, s32 v, int w) {
    char t[12]; int n = 0, neg = v < 0; u32 u = neg ? (u32)-v : (u32)v;
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u && n < 11);
    if (neg) t[n++] = '-';
    while (w > n) { *d++ = ' '; w--; }
    while (n) *d++ = t[--n];
    *d = 0; return d;
}
static char *ms_(char *d, s32 ms) {
    if (ms < 0) { *d++ = '-'; ms = -ms; }
    d = n_(d, ms / 1000, 0); *d++ = '.'; *d++ = (char)('0' + (ms / 100) % 10); *d = 0; return d;
}
static void line(int fb, int col, int row, const char *s, u32 rgb) { hud_text(fb, 4 + col * 6, 4 + row * LH, s, rgb, 255); }

static s32 song_ms(void) { return sync_state == 2 ? (s32)(clk - t0) : -1; }
static int sec_at(s32 ms) {
    if (ms < 0) return -1;
    int s = -1;
    for (int i = 0; i < SONG_NSEC; i++) if (ms >= (s32)song_sec[i].start_ms) s = i;
    if (s >= 0 && ms >= (s32)(song_sec[s].start_ms + song_sec[s].bars * 4 * SONG_BEAT_MS)) return -1;
    return s;
}
static void clear_all(void) {
    for (int i = 0; i < SONG_NSEC; i++) { Sec z = { 0 }; sec[i] = z; }
    for (int i = 0; i < GN; i++) g_low[i] = g_mid[i] = g_vru[i] = g_bass[i] = g_smid[i] = 0;
}

#ifdef HOSTSIM
#include <stdio.h>
#include <stdlib.h>
static void sim_dump(void) {
    for (int i = 0; i < SONG_NSEC; i++) { Sec *x = &sec[i];
        fprintf(stderr, "%-18s heard %3d%% on %2u kicks %3u err %s%.0f\n", song_sec[i].name, x->frames ? (int)(100 * x->heard / x->frames) : 0,
                x->onsets, x->kicks, x->err_n ? "" : "-", x->err_n ? x->err / (float)(s32)x->err_n : 0.0f); }
}
#endif
void app_init(void) {
#ifdef HOSTSIM
    atexit(sim_dump);
#endif
    plat_boot_stage("SONG LAB");
    vru_init();
    audio_init(plat_ticks() | 1);
    audio_set_sensitivity((float)(sens_i + 1));
    clear_all();
    plat_set_frame_cap(1);
    last_now = plat_ticks();
    plat_boot_stage("READY");
}

/* ------------------------------------------------------------------ measuring */
static void on_events(void) {
    int b, e, c, er, crc, ch, chr, rearm;
    vru_counts(&b, &e, &c, &er, &crc);
    vru_chop_counts(&ch, &chr, &rearm);
    int r = vru_result_count();
    s32 ms = song_ms();
    int s = sec_at(ms);
    if (b > c_busy) {
        if (sync_state == 1) { sync_state = 2; t0 = clk; ms = 0; s = -1; }
        else if (s >= 0) sec[s].onsets++;
        vru_mark |= 1;
    }
    if (c > c_cancel) { if (s >= 0) sec[s].cancels++; vru_mark |= 4; }
    if (r > c_res) {
        vru_mark |= 2;
        if (s >= 0) {
            sec[s].results++;
            if (chr > c_chop_res) sec[s].chop_res++;
            const u8 *raw = vru_result_raw();
            sec[s].lvl += (float)(raw[8] | (raw[9] << 8)); sec[s].lvl_n++;
        }
    }
    if (ch > 0 && s >= 0) { static int c_ch; if (ch > c_ch) sec[s].chops += (u32)(ch - c_ch); c_ch = ch; }
    c_busy = b; c_cancel = c; c_res = r; c_chop_res = chr;
}

static void measure(u32 dt_ms) {
    (void)dt_ms;
    s32 ms = song_ms();
    int s = sec_at(ms);
    u32 k = audio_kicks();
    if (s >= 0) {
        Sec *x = &sec[s];
        x->frames++;
        if (vru_hearing()) x->heard++;
        x->bass += g_audio.bass;
        /* beat alignment: each synthetic kick against the song's beat grid (every 500 ms from SONG0) */
        if (k > c_kicks && song_sec[s].has_low) {
            s32 lag = (s32)(audio_onset_lag() * 1000.0f + 0.5f);
            s32 e = (ms + lag - SONG0_MS) % SONG_BEAT_MS;
            if (e > SONG_BEAT_MS / 2) e -= SONG_BEAT_MS;
            if (e < -SONG_BEAT_MS / 2) e += SONG_BEAT_MS;
            x->err += (float)(e < 0 ? -e : e); x->err_n++;
            x->kicks += k - c_kicks;
        }
    }
    if (k != c_kicks) kick_flash = clk;
    c_kicks = k;
}

static void sample_graphs(void) {
    s32 ms = song_ms();
    int i = ms >= 0 ? ms / 100 : -1;
    u8 e = (i >= 0 && i < SONG_NENV) ? song_env[i] : 0;
    g_low[g_pos] = e >> 4; g_mid[g_pos] = e & 15;
    int st = vru_raw_status();
    g_vru[g_pos] = (u8)((vru_mark << 4) | (st < 0 ? 15 : st));
    vru_mark = 0;
    float bq = g_audio.bass * 5.0f, mq = g_audio.mid * 5.0f;
    g_bass[g_pos] = (u8)(bq > 15 ? 15 : bq); g_smid[g_pos] = (u8)(mq > 15 ? 15 : mq);
    g_pos = (g_pos + 1) % GN;
}

/* ------------------------------------------------------------------ pages */
static void header(int fb) {
    char b[64], *d = b;
    d = s_(d, "SONG LAB B2  "); d = s_(d, page_name[page]); d = s_(d, "  ");
    int p = vru_port();
    if (p < 0) d = s_(d, "NO VRU"); else { d = s_(d, "PORT "); d = n_(d, p + 1, 0); }
    d = s_(d, "  "); s_(d, vru_state_name());
    line(fb, 0, 0, b, 0xFFE060);
    d = b;
    if (sync_state == 0) s_(d, "A: ARM, THEN PLAY THE SONG");
    else if (sync_state == 1) s_(d, "ARMED - PLAY THE SONG (WAITING FOR THE BEEP)");
    else {
        s32 ms = song_ms(); int s = sec_at(ms);
        d = s_(d, "T+"); d = ms_(d, ms); d = s_(d, " S  ");
        s_(d, s >= 0 ? song_sec[s].name : ms < (s32)SONG0_MS ? "SYNC BEEP" : "(END)");
    }
    line(fb, 0, 1, b, sync_state == 2 ? 0x80FF80 : 0xC0C0C0);
    d = b; d = s_(d, chop_name[chop_i]); d = s_(d, "  SYNTH "); d = s_(d, audio_inference() ? "NEW" : "OLD");
    d = s_(d, "  SENS "); d = n_(d, sens_i + 1, 0); d = s_(d, "X  LAG ");
    d = n_(d, (s32)(audio_onset_lag() * 1000.0f + 0.5f), 0); s_(d, " MS");
    line(fb, 0, 2, b, 0x90B0FF);
}

static void graph(int fb, int y, const char *label, const u8 *v, u32 col, int is_vru) {
    hud_text(fb, 4, y + 2, label, 0xC0C0C0, 255);
    int x0 = 66;
    hud_box(fb, x0 - 1, y - 1, x0 + GN + 1, y + 17, 0x202030, 255);
    for (int i = 0; i < GN; i++) {
        u8 e = v[(g_pos + i) % GN];
        if (is_vru) {
            static const u32 sc[8] = { 0x505050, 0x2040A0, 0, 0xFF9020, 0, 0x30E040, 0, 0xFFFFFF };
            int st = e & 15;
            u32 c = st == 15 ? 0x400000 : sc[st & 7] ? sc[st & 7] : 0xFF00FF;
            hud_box(fb, x0 + i, y + 4, x0 + i + 1, y + 13, c, 255);
            if (e & 0x10) hud_box(fb, x0 + i, y, x0 + i + 1, y + 17, 0xFFFF40, 255);     /* onset */
            if (e & 0x20) hud_box(fb, x0 + i, y, x0 + i + 1, y + 3, 0xFFFFFF, 255);      /* result */
        } else {
            int h = e;
            if (h) hud_box(fb, x0 + i, y + 16 - h, x0 + i + 1, y + 16, col, 255);
        }
    }
}

static void page_live_part(int fb, int part) {
    int y = 4 + 3 * LH + 4;
    switch (part) {
    case 0: graph(fb, y, "SONG LOW", g_low, 0xE04040, 0); graph(fb, y + 22, "SONG MID", g_mid, 0x40C0FF, 0); return;
    case 1: graph(fb, y + 44, "VRU", g_vru, 0, 1); return;
    case 2: graph(fb, y + 66, "SIM BASS", g_bass, 0xFF8060, 0); return;
    case 3: graph(fb, y + 88, "SIM MID", g_smid, 0x80E0FF, 0); return;
    default: break;
    }
    y += 110 + 24 - 22;
    /* flashes with every synthetic kick: D-Up/D-Down until it lines up with the kick you hear */
    int on = (s32)(clk - kick_flash) < 90;
    hud_box(fb, 276, 4 + 3 * LH + 4, 316, 4 + 3 * LH + 4 + 36, on ? 0xFFFFFF : 0x202030, 255);
    hud_text(fb, 281, 4 + 3 * LH + 18, "KICK", on ? 0x000000 : 0x808080, 255);
    char b[64], *d = b;
    d = s_(d, "SIM BPM "); d = n_(d, (s32)(g_audio.bpm + 0.5f), 0); d = s_(d, " (SONG 120)  DENSITY ");
    d = n_(d, (s32)(audio_density() * 100.0f + 0.5f), 0); d = s_(d, "%  PATTERN ");
    static const char *const pn[4] = { "SPARSE", "GROOVE", "FULL", "BREAK" };
    s_(d, pn[audio_section() & 3]);
    hud_text(fb, 4, y, b, 0xFFFFFF, 255); y += LH;
    int b2, e, c, er, crc, ch, chr, rearm; vru_counts(&b2, &e, &c, &er, &crc); vru_chop_counts(&ch, &chr, &rearm);
    d = b; d = s_(d, "ONSETS "); d = n_(d, b2, 0); d = s_(d, " RESULTS "); d = n_(d, vru_result_count(), 0);
    d = s_(d, " CANCELS "); d = n_(d, c, 0); d = s_(d, " CHOPS "); d = n_(d, ch, 0); d = s_(d, "/"); d = n_(d, chr, 0);
    d = s_(d, " REARM "); n_(d, rearm, 0);
    hud_text(fb, 4, y, b, 0xC0C0C0, 255); y += LH;
    hud_text(fb, 4, y, "YELLOW LINE = NEW SOUND, WHITE TICK = RESULT", 0x808080, 255);
}

static void page_sec(int fb) {
    line(fb, 0, 3, "SECTION         L M HEARD ON RES  LVL BASS  ERR", 0xFFE060);
    line(fb, 0, 4, "                      %            AVG  AVG   MS", 0x808080);
    for (int i = 0; i < SONG_NSEC; i++) {
        Sec *x = &sec[i];
        char b[72], *d = b, *l0 = b;
        for (const char *q = song_sec[i].name; *q && d - l0 < 15; q++) *d++ = *q;
        while (d - l0 < 16) *d++ = ' ';
        d = s_(d, song_sec[i].has_low ? "Y " : "- "); d = s_(d, song_sec[i].has_mid ? "Y " : "- ");
        if (!x->frames) { s_(d, "  (NOT PLAYED YET)"); line(fb, 0, 5 + i, b, 0x707070); continue; }
        d = n_(d, (s32)(x->heard * 100 / x->frames), 5); d = s_(d, " ");
        d = n_(d, (s32)x->onsets, 2); d = s_(d, " "); d = n_(d, (s32)x->results, 3); d = s_(d, " ");
        d = n_(d, x->lvl_n ? (s32)(x->lvl / (float)(s32)x->lvl_n) : 0, 4); d = s_(d, " ");
        d = n_(d, (s32)(x->bass / (float)(s32)x->frames * 100.0f), 4); d = s_(d, " ");
        if (x->err_n) n_(d, (s32)(x->err / (float)(s32)x->err_n), 4); else s_(d, "   -");
        line(fb, 0, 5 + i, b, 0xE0E0E0);
    }
    int y = 5 + SONG_NSEC + 1;
    line(fb, 0, y++, "HEARD: % OF THE SECTION THE VRU HEARD SOUND", 0x90B0FF);
    line(fb, 0, y++, "ON: NEW SOUNDS  RES: RESULTS (LVL = THEIR LEVEL)", 0x90B0FF);
    line(fb, 0, y++, "BASS: SYNTHESISED BASS X100 (100 = MILKDROP AVG)", 0x90B0FF);
    line(fb, 0, y++, "ERR: SYNTH KICK VS THE SONG'S BEAT, 0-250 MS", 0x90B0FF);
    line(fb, 0, y++, "(125 = RANDOM; ONLY WHERE THE SONG HAS A KICK)", 0x90B0FF);
    line(fb, 0, y++, "L / M: THE SONG HAS LOW (KICK, BASS) / MID SOUND", 0x90B0FF);
}

static void page_help(int fb) {
    static const char *const t[] = {
        "1. VRU IN PORT 4 WITH ITS MICROPHONE. WAIT FOR LISTEN.",
        "2. PRESS A, THEN PLAY VRU_SONG.MP3 (SPEAKER NEAR",
        "   THE MIC). ITS BEEP STARTS THE CLOCK.",
        "3. AFTER THE SONG, PHOTOGRAPH THE SECTIONS PAGE.",
        "4. C-UP: TRY AGAIN WITH CHOP 1.0 S AND 0.5 S.",
        "",
        "A  ARM          B  SYNC NOW      Z  RESTART VRU",
        "C-UP    VRU SAMPLING (NORMAL / CHOP)",
        "C-DOWN  SYNTH NEW / OLD     C-L/C-R  SENSITIVITY",
        "D-UP/DOWN  ONSET LAG: MAKE THE KICK BOX FLASH WITH",
        "           THE KICK YOU HEAR (VERSE, DROP)",
        "L/R     PAGE",
        "",
        "CHOP: WHILE THE VRU HEARS SOUND, STOP IT AND FETCH",
        "A RESULT EVERY 1.0 OR 0.5 S, TO GET MORE LEVEL",
        "READINGS THAN THE VRU GIVES ON ITS OWN.",
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) line(fb, 0, 4 + (int)i, t[i], 0xE0E0E0);
}

/* ------------------------------------------------------------------ frame */
void app_frame(void) {
    u32 now = plat_ticks();
    u32 dt_t = now - last_now; last_now = now;
    tick_rem += dt_t;
    u32 dms = tick_rem / TICKS_PER_MS; clk += dms; tick_rem %= TICKS_PER_MS;
    float dt = (float)(s32)dt_t * (1.0f / (float)(s32)TICKS_PER_SEC); if (dt > 0.1f) dt = 0.1f;
    last_dt = dt;
    vru_poll(now);
    on_events();
    int hearing = vru_hearing(), onset = vru_take_onset();
    int drive = hearing ? DRIVE_REAL : DRIVE_SILENT;
    audio_update(dt, drive, vru_level(), drive == DRIVE_REAL ? onset : 0);   /* 2 = late onset */
    measure(dms);
    if ((s32)(clk - t_sample) >= 100) { t_sample += 100; if ((s32)(clk - t_sample) > 500) t_sample = clk; sample_graphs(); }

    u32 pad = plat_pad() >> 16, press = pad & ~pad_prev; pad_prev = pad;
    if (press & B_A) { clear_all(); sync_state = 1; }
    if (press & B_B) { sync_state = 2; t0 = clk; }
    if (press & (B_R | B_DR)) page = (page + 1) % P_N;
    if (press & (B_L | B_DL)) page = (page + P_N - 1) % P_N;
    if (press & B_CU) { chop_i = (chop_i + 1) % 3; vru_set_chop(chop_ms[chop_i]); }
    if (press & B_CD) audio_set_inference(!audio_inference());
    if (press & B_CR) { sens_i = (sens_i + 1) % 8; audio_set_sensitivity((float)(sens_i + 1)); }
    if (press & B_CL) { sens_i = (sens_i + 7) % 8; audio_set_sensitivity((float)(sens_i + 1)); }
    if (press & B_Z) vru_init();
    if (press & B_DU) audio_set_onset_lag(audio_onset_lag() + 0.01f);
    if (press & B_DD) { float l = audio_onset_lag() - 0.01f; audio_set_onset_lag(l < 0.0f ? 0.0f : l); }

    /* drawing a screen takes tens of ms on the console's CPU, so it is spread over several calls (one
       step each): measuring and the audio model run at full speed in between, which keeps the
       synthetic kicks' timing (and the beat measurement) accurate */
    static int stage;
    int fb = FB0 + disp;
    if (stage == 0) plat_fb_format(fb, SCR_W, SCR_H, 1);
    if (stage < 4) {                                   /* clear, a quarter of the screen per step */
        for (int y = stage * (SCR_H / 4); y < (stage + 1) * (SCR_H / 4); y++) {
            u32 *row = (u32 *)plat_fb_row16(fb, y);
            if (row) for (int x = 0; x < SCR_W / 2; x++) row[x] = 0x00010001u;
            else for (int x = 0; x < SCR_W; x++) plat_fb_put(fb, x, y, 0);
        }
    } else if (stage == 4) header(fb);
    else if (stage < 10) {
        if (page == P_LIVE) page_live_part(fb, stage - 5);
        else if (stage == 5) { if (page == P_SEC) page_sec(fb); else page_help(fb); }
    } else {
        plat_fb_flush(fb);
        plat_present(fb);
        disp = (disp + 1) % 3;
        stage = -1;
    }
    stage++;
}

void app_debug_select(int idx, int soft) { (void)idx; (void)soft; }
void app_debug_lock(int on) { (void)on; }
void app_debug_quality(int q) { (void)q; }
volatile u32 g_dbg_preset;

/* VRU LAB: a test ROM for the Voice Recognition Unit (NUS-020).
 *
 * Built instead of app.c (./build.sh with APP=vrulab). It runs the normal VRU driver and shows
 * everything it sees, so a test track (tools/vrulab_track.py: tones, levels, durations, speech-like
 * and music-like sounds) can map what the VRU reports for each kind of sound:
 *   - whether the sound starts recognition (BUSY), is rejected as noise (CANCEL) or finishes (END)
 *   - how long the VRU stays BUSY (from status polling, independent of the result format)
 *   - the raw 36-byte result block, so its layout (voice_level, voice_sn, voice_time, warning,
 *     answers, distances in libultra's OSVoiceData) can be worked out from known inputs
 *
 * Controls: A arm (clears results; the first sound after it is time 0 = the track's sync beep)
 *           B sync now (time 0 = this moment)      L / R or D-Left / D-Right: page
 *           D-Up / D-Down: scroll    C-Left / C-Right: summary word columns    C-Up: byte order
 *           Z: reset the VRU driver (identify + full init again)
 * Pages: LIVE, SUMMARY (one line per track segment), RESULTS (every result in full), BUS (raw
 * joybus transactions), HELP.
 */
#include "types.h"
#include "plat.h"
#include "hud.h"
#include "vru.h"
#include "vrulab_sched.h"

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

#define FB0 2
#define LH 10                    /* line height */
#define MAXR 128                 /* results kept */
#define HIST 300                 /* status timeline samples (one per frame) */

enum { P_LIVE, P_SUM, P_RES, P_BUS, P_HELP, P_N };
static const char *const page_name[P_N] = { "LIVE", "SUMMARY", "RESULTS", "BUS", "HELP" };

typedef struct { s32 on_ms, end_ms; s16 seg; u8 raw[36]; } Res;
static Res res[MAXR];
static int nres, total_res;
static int seg_on[LAB_NSEG + 1], seg_end[LAB_NSEG + 1], seg_can[LAB_NSEG + 1], seg_first[LAB_NSEG + 1];
static int page, scroll, disp, wsel = -1, big_endian;
static int sync_state;            /* 0 free running, 1 armed (waiting for the sync beep), 2 synced */
static u32 pad_prev, last_now, tick_rem;
static u32 clk, t0;              /* milliseconds since boot (CP0 Count itself wraps every 91.6 s) */
#define TICKS_PER_MS (TICKS_PER_SEC / 1000u)
static int c_busy, c_end, c_cancel, c_res;
static s32 last_on_ms = -1;
static s8 hist[HIST];
static int hist_pos;
static char cancel_log[4][54];

/* ------------------------------------------------------------------ text helpers */
static char *s_(char *d, const char *s) { while (*s) *d++ = *s++; *d = 0; return d; }
static char *n_(char *d, s32 v, int w) {         /* decimal, right-aligned in w columns (w 0: as is) */
    char t[12]; int n = 0, neg = v < 0; u32 u = neg ? (u32)-v : (u32)v;
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u && n < 11);
    if (neg) t[n++] = '-';
    while (w > n) { *d++ = ' '; w--; }
    while (n) *d++ = t[--n];
    *d = 0; return d;
}
static char *x_(char *d, u32 v, int digits) {
    static const char h[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) *d++ = h[(v >> (i * 4)) & 15];
    *d = 0; return d;
}
static char *pad_(char *d, char *start, int w) { while (d - start < w) *d++ = ' '; *d = 0; return d; }
static char *ms_(char *d, s32 ms) {               /* seconds with one decimal */
    if (ms < 0) { *d++ = '-'; ms = -ms; }
    d = n_(d, ms / 1000, 0); *d++ = '.'; *d++ = (char)('0' + (ms / 100) % 10); *d = 0; return d;
}
static void line(int fb, int col, int row, const char *s, u32 rgb) { hud_text(fb, 4 + col * 6, 4 + row * LH, s, rgb, 255); }

static s32 rel_ms(u32 now) { (void)now; return sync_state == 2 ? (s32)(clk - t0) : -1; }

/* track segment for a sound that started at ms (after the sync beep); -1 = the sync beep, -2 = none */
static int seg_at(s32 ms) {
    if (ms < 0) return -2;
    int s = -1;
    for (int i = 0; i < LAB_NSEG; i++) if (ms >= (s32)lab_seg[i].start_ms - 400) s = i;
    if (s >= 0 && ms > (s32)(lab_seg[s].start_ms + lab_seg[s].dur_ms + 1500)) return -2;   /* in a gap: unexpected */
    return s;
}
static const char *seg_label(int s) { return s >= 0 ? lab_seg[s].label : s == -1 ? "SYNC BEEP" : "(NO SEGMENT)"; }

static u16 word(const u8 *r, int i) { return big_endian ? (u16)((r[2 * i] << 8) | r[2 * i + 1]) : (u16)(r[2 * i] | (r[2 * i + 1] << 8)); }

static void clear_results(void) {
    nres = 0;
    for (int i = 0; i <= LAB_NSEG; i++) { seg_on[i] = seg_end[i] = seg_can[i] = 0; seg_first[i] = -1; }
    for (int i = 0; i < 4; i++) cancel_log[i][0] = 0;
    last_on_ms = -1;
}

/* ------------------------------------------------------------------ init / events */
void app_init(void) {
    plat_boot_stage("VRU LAB");
    vru_init();
    clear_results();
    for (int i = 0; i < HIST; i++) hist[i] = -1;
    plat_set_frame_cap(1);
    last_now = plat_ticks();
    plat_boot_stage("READY");
}

static void on_events(u32 now) {
    int b, e, c, er, crc;
    vru_counts(&b, &e, &c, &er, &crc);
    int r = vru_result_count();
    if (b > c_busy) {                                  /* a sound started */
        if (sync_state == 1) { sync_state = 2; t0 = clk; }
        last_on_ms = rel_ms(now);
        int s = seg_at(last_on_ms);
        if (s >= 0) seg_on[s]++;
    }
    if (c > c_cancel) {
        s32 ms = rel_ms(now);
        int s = seg_at(last_on_ms >= 0 ? last_on_ms : ms);
        if (s >= 0) seg_can[s]++;
        for (int i = 0; i < 3; i++) for (int j = 0; j < 54; j++) cancel_log[i][j] = cancel_log[i + 1][j];
        char *d = cancel_log[3]; d = s_(d, "CANCEL AT "); d = ms_(d, ms); d = s_(d, " S  "); s_(d, seg_label(s));
    }
    if (r > c_res) {                                   /* a result block was read */
        Res *x = &res[nres < MAXR ? nres : MAXR - 1];
        if (nres >= MAXR) for (int i = 0; i < MAXR - 1; i++) res[i] = res[i + 1];
        x->on_ms = last_on_ms; x->end_ms = rel_ms(now);
        x->seg = (s16)seg_at(last_on_ms);
        const u8 *raw = vru_result_raw();
        for (int i = 0; i < 36; i++) x->raw[i] = raw[i];
        if (x->seg >= 0) { seg_end[x->seg]++; if (seg_first[x->seg] < 0) seg_first[x->seg] = nres < MAXR ? nres : MAXR - 1; }
        if (nres < MAXR) nres++;
        total_res++;
    }
    c_busy = b; c_end = e; c_cancel = c; c_res = r;
}

/* the result words that change most between results: those are the measurements */
static void pick_words(int *w3) {
    int best[3] = { -1, -1, -1 }; u32 bv[3] = { 0, 0, 0 };
    for (int i = 0; i < 18; i++) {
        u32 mn = 0xFFFF, mx = 0;
        for (int k = 0; k < nres; k++) { u32 v = word(res[k].raw, i); if (v < mn) mn = v; if (v > mx) mx = v; }
        u32 spread = nres ? mx - mn : 0;
        for (int j = 0; j < 3; j++) if (best[j] < 0 || spread > bv[j]) {
            for (int m = 2; m > j; m--) { best[m] = best[m - 1]; bv[m] = bv[m - 1]; }
            best[j] = i; bv[j] = spread; break;
        }
    }
    for (int j = 0; j < 3; j++) w3[j] = best[j] < 0 ? j : best[j];
    /* keep them in address order */
    for (int a = 0; a < 2; a++) for (int b2 = a + 1; b2 < 3; b2++) if (w3[b2] < w3[a]) { int t = w3[a]; w3[a] = w3[b2]; w3[b2] = t; }
}

/* ------------------------------------------------------------------ pages */
static const u32 st_col[8] = { 0x606060, 0x2040A0, 0, 0xFF9020, 0, 0x30E040, 0, 0xFFFFFF };
static const char *st_name(int st) {
    switch (st) { case 0: return "READY"; case 1: return "START (WAITING)"; case 3: return "CANCEL (NOISE)";
                  case 5: return "BUSY (HEARING)"; case 7: return "END (RESULT)"; default: return "NOT LISTENING"; }
}

static void header(int fb, u32 now) {
    char b[64], *d = b;
    d = s_(d, "VRU LAB B8  "); d = s_(d, page_name[page]); d = s_(d, "  ");
    int p = vru_port();
    if (p < 0) d = s_(d, "NO VRU"); else { d = s_(d, "PORT "); d = n_(d, p + 1, 0); }
    d = s_(d, "  "); s_(d, vru_state_name());
    line(fb, 0, 0, b, 0xFFE060);
    d = b;
    if (sync_state == 0) d = s_(d, "A: ARM, THEN PLAY THE TRACK");
    else if (sync_state == 1) d = s_(d, "ARMED - PLAY THE TRACK (WAITING FOR BEEP)");
    else {
        s32 ms = rel_ms(now);
        d = s_(d, "T+"); d = ms_(d, ms); d = s_(d, " S  ");
        int s = -2;
        for (int i = 0; i < LAB_NSEG; i++) if (ms >= (s32)lab_seg[i].start_ms) s = i;
        if (s >= 0) { d = s_(d, "SEG "); d = n_(d, s + 1, 2); d = s_(d, " "); d = s_(d, lab_seg[s].label); }
        else s_(d, "SYNC BEEP");
    }
    line(fb, 0, 1, b, sync_state == 2 ? 0x80FF80 : 0xC0C0C0);
}

static void page_live(int fb, u32 now) {
    char b[64], *d;
    int st = vru_raw_status();
    d = b; d = s_(d, "STATUS "); if (st >= 0) d = n_(d, st, 0); else d = s_(d, "-"); d = s_(d, "  "); s_(d, st_name(st));
    line(fb, 0, 3, b, st >= 0 ? (st_col[st & 7] ? st_col[st & 7] : 0xFFFFFF) : 0xFF4040);
    /* timeline: one column per frame, newest on the right */
    int y0 = 4 + 4 * LH + 2;
    for (int i = 0; i < HIST; i++) {
        int v = hist[(hist_pos + i) % HIST];
        u32 c = v < 0 ? 0x400000 : st_col[v & 7] ? st_col[v & 7] : 0xFF00FF;
        hud_box(fb, 10 + i, y0, 11 + i, y0 + 10, c, 255);
    }
    int b2, e, c, er, crc; vru_counts(&b2, &e, &c, &er, &crc);
    d = b; d = s_(d, "BUSY "); d = n_(d, b2, 0); d = s_(d, "  END "); d = n_(d, e, 0); d = s_(d, "  CANCEL "); d = n_(d, c, 0);
    d = s_(d, "  RESULTS "); d = n_(d, total_res, 0); d = s_(d, "  ERR "); d = n_(d, er, 0); d = s_(d, " CRC "); n_(d, crc, 0);
    line(fb, 0, 6, b, 0xC0C0C0);
    const u8 *id = vru_id(), *r2 = vru_last_read2();
    int w, sv, cl, nw, tr; vru_variants(&w, &sv, &cl, &nw, &tr);
    d = b; d = s_(d, "ID "); for (int i = 0; i < 3; i++) { d = x_(d, id[i], 2); *d++ = ' '; }
    d = s_(d, " R2 "); for (int i = 0; i < 3; i++) { d = x_(d, r2[i], 2); *d++ = ' '; }
    d = s_(d, " ERR "); d = x_(d, (u32)vru_last_error(), 3);
    d = s_(d, "  TRY "); d = n_(d, vru_combo() + 1, 0); *d++ = '/'; d = n_(d, vru_combo_count(), 0); d = s_(d, vru_is_us() ? " US C" : " C"); d = n_(d, cl, 0); d = s_(d, " W");
    if (nw) d = s_(d, "-"); else d = n_(d, w, 0);
    d = s_(d, " S"); n_(d, sv, 0);
    line(fb, 0, 7, b, 0xA0C0FF);

    if (nres) {
        Res *x = &res[nres - 1];
        d = b; d = s_(d, "LAST RESULT #"); d = n_(d, total_res, 0); d = s_(d, "  "); d = s_(d, seg_label(x->seg));
        if (x->on_ms >= 0 && x->end_ms >= 0) { d = s_(d, "  BUSY "); d = n_(d, x->end_ms - x->on_ms, 0); s_(d, " MS"); }
        line(fb, 0, 9, b, 0xFFFFFF);
        for (int rr = 0; rr < 4; rr++) {
            d = b; d = x_(d, (u32)(rr * 9), 2); d = s_(d, ": ");
            for (int i = 0; i < 9; i++) { d = x_(d, x->raw[rr * 9 + i], 2); *d++ = ' '; *d = 0; }
            line(fb, 2, 10 + rr, b, 0xE0E0E0);
        }
        d = b; d = s_(d, big_endian ? "BE16 " : "LE16 ");
        for (int i = 0; i < 8; i++) { d = n_(d, word(x->raw, i), 0); *d++ = ' '; *d = 0; }
        line(fb, 0, 14, b, 0x90D0FF);
        d = b; d = s_(d, "     ");
        for (int i = 8; i < 18; i++) { d = n_(d, word(x->raw, i), 0); *d++ = ' '; *d = 0; }
        line(fb, 0, 15, b, 0x90D0FF);
    } else line(fb, 0, 9, "NO RESULT YET (MAKE A SOUND, THEN 0.5 S OF SILENCE)", 0x808080);
    if (st < 0 && vru_port() >= 0 && (vru_id()[2] & 2)) {      /* status byte bit 1: VRU busy */
        line(fb, 0, 11, "THE VRU REPORTS ITSELF BUSY (ID BYTE 3 BIT 1),", 0xFF6060);
        line(fb, 0, 12, "SO IT CANNOT START. WITH ITS MICROPHONE IN, SWITCH", 0xFF6060);
        line(fb, 0, 13, "THE N64 OFF, UNPLUG THE VRU FOR 10 S, REPLUG, BOOT.", 0xFF6060);
    }
    for (int i = 0; i < 4; i++) line(fb, 0, 17 + i, cancel_log[i], 0xFFB060);
    for (int i = 0; i < 2; i++) line(fb, 0, 21 + i, vru_log_line(i + 2), 0x80A0A0);
}

static void page_sum(int fb) {
    int w3[3];
    if (wsel < 0) pick_words(w3); else for (int j = 0; j < 3; j++) w3[j] = (wsel + j) % 18;
    char b[64], *d = b;
    d = s_(d, "## SOUND          ON EN CA BUSY");
    for (int j = 0; j < 3; j++) { d = s_(d, "   W"); d = n_(d, w3[j], 0); if (w3[j] < 10) d = s_(d, " "); }
    line(fb, 0, 3, b, 0xFFE060);
    d = b; d = s_(d, wsel < 0 ? "W# = RESULT WORD # (AUTO: THE MOST VARIED)" : "W# = RESULT WORD # (CHOSEN WITH C-L/C-R)");
    line(fb, 0, 4, b, 0x808080);
    int rows = 18;
    if (scroll > LAB_NSEG - rows) scroll = LAB_NSEG - rows;
    if (scroll < 0) scroll = 0;
    for (int k = 0; k < rows && scroll + k < LAB_NSEG; k++) {
        int s = scroll + k;
        d = b; d = n_(d, s + 1, 2); *d++ = ' '; *d = 0;
        char *l0 = d; d = s_(d, lab_seg[s].label); d = pad_(d, l0, 15);
        d = n_(d, seg_on[s], 2); *d++ = ' '; d = n_(d, seg_end[s], 2); *d++ = ' '; d = n_(d, seg_can[s], 2); *d++ = ' '; *d = 0;
        int fi = seg_first[s];
        if (fi >= 0) {
            Res *x = &res[fi];
            d = n_(d, (x->on_ms >= 0 && x->end_ms >= 0) ? x->end_ms - x->on_ms : 0, 5);
            for (int j = 0; j < 3; j++) d = n_(d, word(x->raw, w3[j]), 6);
        } else d = s_(d, seg_on[s] ? "  (NO RESULT)" : "    -");
        u32 col = fi >= 0 ? 0xFFFFFF : seg_can[s] ? 0xFFB060 : seg_on[s] ? 0xFFFF80 : 0x808080;
        line(fb, 0, 5 + k, b, col);
    }
    line(fb, 0, 23, "ON=SOUND STARTS  EN=RESULTS  CA=REJECTED AS NOISE", 0x808080);
}

static void page_res(int fb) {
    int per = 4;                                   /* results per screen, 5 lines each */
    int maxs = nres > per ? nres - per : 0;
    if (scroll > maxs) scroll = maxs;
    if (scroll < 0) scroll = 0;
    if (!nres) { line(fb, 0, 3, "NO RESULTS YET", 0x808080); return; }
    for (int k = 0; k < per && scroll + k < nres; k++) {
        Res *x = &res[scroll + k];
        char b[64], *d = b;
        d = s_(d, "#"); d = n_(d, scroll + k + 1 + (total_res - nres), 0); d = s_(d, " ON "); d = ms_(d, x->on_ms);
        d = s_(d, " END "); d = ms_(d, x->end_ms); d = s_(d, "  "); s_(d, seg_label(x->seg));
        line(fb, 0, 3 + k * 5, b, 0xFFFFFF);
        for (int rr = 0; rr < 4; rr++) {
            d = b;
            for (int i = 0; i < 9; i++) { d = x_(d, x->raw[rr * 9 + i], 2); *d++ = ' '; *d = 0; }
            line(fb, 2, 4 + k * 5 + rr, b, 0xD0D0D0);
        }
    }
}

static void page_bus(int fb) {
    line(fb, 0, 3, "AGE MS  ST  TX                     RX          RC", 0xFFE060);
    u32 now = plat_ticks();
    for (int k = 0; k < 19; k++) {
        const VruBus *x = vru_bus(k);
        if (!x->tl) break;
        char b[64], *d = b;
        d = n_(d, (s32)((u32)(now - x->t) / TICKS_PER_MS), 6); d = s_(d, "  "); d = n_(d, x->state, 2); d = s_(d, "  ");
        char *l0 = d;
        for (int i = 0; i < x->tl && i < 7; i++) { d = x_(d, x->tx[i], 2); *d++ = ' '; *d = 0; }
        if (x->tl > 7) d = s_(d, "..");
        d = pad_(d, l0, 23);
        for (int i = 0; i < x->rl && i < 4; i++) { d = x_(d, x->rx[i], 2); *d++ = ' '; *d = 0; }
        d = pad_(d, l0, 35); d = n_(d, x->rc, 0);
        if (x->rep > 1) { d = s_(d, "  X"); n_(d, x->rep, 0); }   /* same status poll repeated */
        line(fb, 0, 4 + k, b, x->rc ? 0xFF6060 : 0xD0D0D0);
    }
}

static void page_help(int fb) {
    static const char *const t[] = {
        "1. VRU IN CONTROLLER PORT 4, MIC PLUGGED IN.",
        "2. WAIT FOR STATE LISTEN (LIVE PAGE).",
        "3. PRESS A, THEN PLAY VRULAB_TRACK.MP3 INTO THE MIC.",
        "   THE FIRST SOUND (A BEEP) BECOMES TIME 0.",
        "4. DON'T TOUCH THE VOLUME UNTIL THE TRACK ENDS (3 MIN).",
        "5. PHOTOGRAPH BOTH SUMMARY SCREENS (D-DOWN SCROLLS)",
        "   AND RECORD A VIDEO OF THE RESULTS PAGE SCROLLING.",
        "",
        "A  ARM (CLEARS RESULTS)     B  SYNC NOW",
        "L/R  PAGE      D-UP/DOWN  SCROLL",
        "C-LEFT/RIGHT  SUMMARY WORDS (AUTO <-> MANUAL)",
        "C-UP  BYTE ORDER (LE/BE)    Z  RESTART THE VRU",
        "",
        "STATUS: 1 WAITING  5 HEARING  3 NOISE  7 RESULT",
        "THE VRU ENDS A SOUND AFTER 0.4 S OF SILENCE AND",
        "TREATS ANYTHING LONGER THAN ABOUT 10 S AS NOISE.",
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) line(fb, 0, 3 + (int)i, t[i], 0xE0E0E0);
}

/* ------------------------------------------------------------------ frame */
void app_frame(void) {
    u32 now = plat_ticks();
    tick_rem += now - last_now; last_now = now;
    clk += tick_rem / TICKS_PER_MS; tick_rem %= TICKS_PER_MS;
    vru_poll(now);
    on_events(now);
    hist[hist_pos] = (s8)vru_raw_status(); hist_pos = (hist_pos + 1) % HIST;

    u32 pad = plat_pad() >> 16, press = pad & ~pad_prev; pad_prev = pad;
    if (press & B_A) { clear_results(); sync_state = 1; scroll = 0; }
    if (press & B_B) { sync_state = 2; t0 = clk; }
    if (press & (B_R | B_DR)) { page = (page + 1) % P_N; scroll = 0; }
    if (press & (B_L | B_DL)) { page = (page + P_N - 1) % P_N; scroll = 0; }
    if (press & B_DD) scroll += page == P_RES ? 1 : 6;
    if (press & B_DU) scroll -= page == P_RES ? 1 : 6;
    if (press & B_CR) wsel = wsel < 0 ? 0 : (wsel + 1) % 18;
    if (press & B_CL) wsel = wsel <= 0 ? -1 : wsel - 1;
    if (press & B_CU) big_endian ^= 1;
    if (press & B_Z) vru_init();

    int fb = FB0 + disp;
    plat_fb_format(fb, SCR_W, SCR_H, 1);
    for (int y = 0; y < SCR_H; y++) {
        u32 *row = (u32 *)plat_fb_row16(fb, y);
        if (row) for (int x = 0; x < SCR_W / 2; x++) row[x] = 0x00010001u;
        else for (int x = 0; x < SCR_W; x++) plat_fb_put(fb, x, y, 0);      /* PC harness */
    }
    header(fb, now);
    switch (page) {
    case P_LIVE: page_live(fb, now); break;
    case P_SUM: page_sum(fb); break;
    case P_RES: page_res(fb); break;
    case P_BUS: page_bus(fb); break;
    default: page_help(fb); break;
    }
    plat_fb_flush(fb);
    plat_present(fb);
    disp = (disp + 1) % 3;
}

/* harness hooks (host build) */
void app_debug_select(int idx, int soft) { (void)idx; (void)soft; }
void app_debug_lock(int on) { (void)on; }
void app_debug_quality(int q) { (void)q; }
volatile u32 g_dbg_preset;

/* Voice Recognition Unit (NUS-020, "Hey You, Pikachu!") driver.
 *
 * The VRU never sends audio to the console; it reports a recognition status
 * (listening / hearing sound / noise rejected / finished) and, after each sound,
 * a result block with the input level.  We only use it as a "sound present" sensor.
 *
 * The joybus protocol is not publicly documented. This is a reconstruction:
 *   0x00 identify -> 00 01 xx            (device type 0x0001)
 *   0x0D swrite   tx: d, crc5(d*8)       rx: 1   (A/D converter setup; init uses 1E 6E 08 56 03)
 *   0x0B read2    tx: addr(2, pak-style CRC)          rx: 2 data + crc8
 *   0x0C write4   tx: addr(2) + 4 data                rx: crc8
 *   0x0A write20  tx: addr(2) + 20 data               rx: crc8
 *   0x09 read36   tx: addr(2)                         rx: 36 data + crc8
 *   read2(0): byte0 & 7 = recognition status (0 ready, 1 start, 3 cancel, 5 busy, 7 end), byte1 = error code
 * Parts we are unsure of (byte order of the command words, the word upload layout) are
 * auto-probed: each variant is tried and checked against the status/error the VRU returns.
 * Everything is logged for the on-screen diagnostics page (C-Right).
 */
#include "vru.h"
#include "plat.h"

enum { S_PROBE, S_RESET, S_ADC, S_INIT4, S_CHECK1, S_CLEAR, S_WORD, S_CHECK2, S_START, S_CHECK3, S_LISTEN, S_RESULT, S_FAIL,
       S_CLEARCHK, S_STOP };
static const char *const sname[] = { "PROBE", "RESET", "ADC", "INIT", "CHECK", "CLEARDIC", "SETWORD", "CHECKWORD",
                                     "START", "CHECKSTART", "LISTEN", "RESULT", "FAILED", "CHECKCLEAR", "STOP" };
static int state, port = -1, step, found;
static u32 t_next, t_state;
static int word_var, start_var, clear_var, attempts, word_rej, word_skip, n_results, tries, combo;
static u32 t_last_tx;               /* time of the last transaction: a US VRU needs ~50 ms between them */
static int hearing_on, cur_status = -1, prev_status = -1;
/* "sound present" lasts until hearing_until (CP0 ticks): just past the next poll while the VRU reports
   busy, longer while it is being re-armed. It used to be held 20 frames (0.7-1 s) after every busy poll
   and again after the end report, which itself comes 0.4 s after the sound stops, so any gap in the
   music shorter than about 1.1 s never showed (Nov 23). Now the end report clears it at once. */
static u32 hearing_until;
static int onset;
static float lvl_avg, level = 0.4f;          /* until the first result (music often never gives one) */
static u8 id_bytes[3], last_r2[3], last_r36[37];
/* re-arming (after a cancel or a chop) makes the VRU report a new sound although the music just went on:
   such onsets are not reported until suppress_until */
static u32 suppress_until, t_busy, chop_ticks;
#define SUPPRESSED(now) (suppress_on && (s32)((now) - suppress_until) < 0)
#define SUPPRESS(now) do { suppress_on = 1; suppress_until = (now) + TPS * 3 / 2; } while (0)
static int fast_loop, suppress_on, chop_pending, last_from_chop, n_chop, n_chop_res, n_rearm;
static int is_us, stop_next, last_err, n_busy, n_end, n_cancel, n_err, n_polls, crc_bad;
static char log_line[4][40];

#define TPS TICKS_PER_SEC
static void logf_(const char *s) {
    for (int i = 0; i < 3; i++) for (int j = 0; j < 40; j++) log_line[i][j] = log_line[i + 1][j];
    int k = 0; while (s[k] && k < 39) { log_line[3][k] = s[k]; k++; } log_line[3][k] = 0;
    plat_log(s);
}

static u8 addr_crc(u16 addr) {             /* 5-bit CRC of an 11-bit address (controller-pak style) */
    u32 ret = 0;
    for (u32 bit = 0x400; bit; bit >>= 1) {
        ret <<= 1;
        if (addr & bit) { if (ret & 0x20) ret ^= 0x14; else ret++; }
        else if (ret & 0x20) ret ^= 0x15;
    }
    for (int i = 0; i < 5; i++) { ret <<= 1; if (ret & 0x20) ret ^= 0x15; }
    return (u8)(ret & 0x1F);
}
static u8 data_crc(const u8 *d, int n) {
    u32 ret = 0;
    for (int i = 0; i <= n; i++)
        for (int b = 7; b >= 0; b--) {
            u32 x = (ret & 0x80) ? 0x85 : 0;
            ret <<= 1;
            if (i < n && (d[i] & (1 << b))) ret |= 1;
            ret ^= x;
        }
    return (u8)ret;
}
static void put_addr(u8 *p, u16 addr) { p[0] = (u8)(addr >> 3); p[1] = (u8)((addr << 5) | addr_crc(addr)); }

/* last joybus transactions, for the VRU lab's bus page */
static VruBus bus_log[VRU_BUS_N];
static int bus_head;
static int jb(const u8 *tx, int tl, u8 *rx, int rl) {
    int r = plat_joybus(port, tx, tl, rx, rl);
    t_last_tx = plat_ticks();
    if (r) n_err++;
    VruBus *pb = &bus_log[(bus_head + VRU_BUS_N - 1) % VRU_BUS_N];
    if (tl == 1 && tx[0] == 0x00 && pb->tl == 1 && pb->tx[0] == 0x00 && pb->rc == (u8)r && pb->state == (u8)state &&
        (r || (pb->rx[0] == rx[0] && pb->rx[1] == rx[1] && pb->rx[2] == rx[2]))) {
        pb->t = plat_ticks(); if (pb->rep < 255) pb->rep++;   /* same status poll again: count it, keep the log readable */
        return r;
    }
    VruBus *b = &bus_log[bus_head]; bus_head = (bus_head + 1) % VRU_BUS_N; b->rep = 1;
    b->t = plat_ticks(); b->tl = (u8)tl; b->rl = (u8)rl; b->rc = (u8)r; b->state = (u8)state;
    for (int i = 0; i < 8; i++) { b->tx[i] = i < tl ? tx[i] : 0; b->rx[i] = (i < rl && !r) ? rx[i] : 0; }
    return r;
}
static int vru_swrite(u8 d) {
    u8 tx[3] = { 0x0D, d, addr_crc((u16)(d * 8)) }, rx[1];
    return jb(tx, 3, rx, 1);
}
static int vru_read2(u16 addr, u8 *out) {
    u8 tx[3] = { 0x0B }, rx[3];
    put_addr(tx + 1, addr);
    int r = jb(tx, 3, rx, 3);
    if (!r) { for (int i = 0; i < 3; i++) out[i] = rx[i]; if (data_crc(rx, 2) != rx[2]) crc_bad++; }
    return r;
}
static int vru_write4(u16 addr, const u8 *d) {
    u8 tx[7] = { 0x0C }, rx[1];
    put_addr(tx + 1, addr);
    for (int i = 0; i < 4; i++) tx[3 + i] = d[i];
    int r = jb(tx, 7, rx, 1);
    if (!r && rx[0] != data_crc(d, 4)) crc_bad++;
    return r;
}
static int vru_write20(u16 addr, const u8 *d) {
    u8 tx[23] = { 0x0A }, rx[1];
    put_addr(tx + 1, addr);
    for (int i = 0; i < 20; i++) tx[3 + i] = d[i];
    int r = jb(tx, 23, rx, 1);
    if (!r && rx[0] != data_crc(d, 20)) crc_bad++;
    return r;
}
static int vru_read36(u16 addr, u8 *out) {
    u8 tx[3] = { 0x09 };
    put_addr(tx + 1, addr);
    return jb(tx, 3, out, 37);
}
/* status + error from read2(0); returns -1 on transport error */
static int check(int *err) {
    u8 b[3];
    if (vru_read2(0, b)) return -1;
    last_r2[0] = b[0]; last_r2[1] = b[1]; last_r2[2] = b[2];
    if (b[1] & 0x01) is_us = 1;                 /* Zoinkity's notes: bit 0x0100 of the status word = US unit */
    *err = (b[1] & 0xFE) | ((b[0] & 0x40) ? 0x100 : 0);
    return b[0] & 7;
}

/* "music" in katakana / hiragana (SJIS) */
static const u8 word_kata[] = { 0x83, 0x49, 0x83, 0x93, 0x83, 0x4B, 0x83, 0x4E };
static const u8 word_hira[] = { 0x82, 0xA8, 0x82, 0xF1, 0x82, 0xAA, 0x82, 0xAD };
#define N_WORD_VAR 6                       /* word layouts 0-3: US, 4-5: Japanese (libultra) */
static int vru_jp;                         /* 0: US VRU (default), 1: Japanese VRS (experimental) */
#define N_WORD_TYPE (vru_jp ? 2 : 4)       /* layouts tried for the chosen unit */
#define N_START_VAR 1                      /* libultra (decompiled): start = 05 00 00 00 */
#define N_CLEAR_VAR 1                      /* libultra: clear = 02 00 nn 00 */
#define N_COMBO (N_CLEAR_VAR * (N_WORD_TYPE + 1) * N_START_VAR)
/* US VRU: the 80-byte buffer (four 20-byte chunks) is read as 16-bit little-endian words,
   right-aligned and ending in 0000, like libultra's Japanese layout:
       0003 0000 | frames, count, sound indices..., check | 0000
   (Zoinkity: "3 marker at 0x4A - len"; mupen64plus: the index count is the 4th word after the 0003).
   "check" makes frames + count + indices + check = 0 (mod 65536); this matches the Chk column of
   Hey You, Pikachu!'s word table (sorry: 9 frames, 3 indices 03FC 023A 0024, check F99A).
   Variants: 0 as above; 1 big-endian words; 2 shifted to the very end (no closing 0000);
   3 without the 0000 after the 0003. */
static int send_word_us(int var) {
    static const u16 ph[3] = { 0x03FC, 0x023A, 0x0024 };
    u16 w[16]; int n = 0;
    w[n++] = 3;
    if (var != 3) w[n++] = 0;
    int str = n;
    w[n++] = 9; w[n++] = 3;
    for (int i = 0; i < 3; i++) w[n++] = ph[i];
    u16 sum = 0; for (int i = str; i < n; i++) sum = (u16)(sum + w[i]);
    w[n++] = (u16)(0x10000u - sum);
    u8 buf[80];
    for (int i = 0; i < 80; i++) buf[i] = 0;
    int end = var == 2 ? 80 : 78;                      /* byte after the last word */
    int o = end - 2 * n;
    for (int i = 0; i < n; i++) {
        u8 lo = (u8)w[i], hi = (u8)(w[i] >> 8);
        buf[o + 2 * i] = var == 1 ? hi : lo; buf[o + 2 * i + 1] = var == 1 ? lo : hi;
    }
    for (int c = 0; c < 4; c++) if (vru_write20(0, buf + 20 * c)) return -1;
    return 0;
}
static int send_word(int var) {
    if (var < 4) return send_word_us(var);
    var -= 4;                              /* 0: katakana, 1: hiragana, both libultra layout */
    const u8 *w = (var & 1) ? word_hira : word_kata;
    int k = 8;
    u8 buf[40];
    for (int i = 0; i < 40; i++) buf[i] = 0;
    if (var < 2) {                         /* exactly libultra's osVoiceSetWord (decompiled) */
        int i;
        for (i = 0; i < k; i += 2) { buf[39 - k + i] = w[i]; buf[39 - k + i - 1] = w[i + 1]; }
        buf[39 - i - 5] = 3;
    } else {                               /* right-aligned in natural order */
        for (int j = 0; j < k; j++) buf[40 - k + j] = w[j];
        buf[40 - k - 2] = 3;
    }
    if (k >= 15 && vru_write20(0, buf)) return -1;
    return vru_write20(0, buf + 20);
}
/* clear dictionary: 02 00 nn 00 (osVoiceClearDictionary) */
static int send_clear(int var, int words) {
    u8 d[4] = { 0x02, 0, (u8)words, 0 };
    (void)var;
    return vru_write4(0, d);
}
/* start recognition: 05 00 00 00 (osVoiceStartReadData) */
static int send_start(int var) {
    static const u8 d[4] = { 5, 0, 0, 0 };
    (void)var;
    return vru_write4(0, d);
}
/* the search order: clear layout, then word layout (the last "word" variant = no word and a word
   count of 0), then start layout; start varies fastest */
static void set_combo(int c) {
    combo = c % N_COMBO;
    start_var = combo % N_START_VAR;
    int w = (combo / N_START_VAR) % (N_WORD_TYPE + 1);
    word_skip = w == N_WORD_TYPE; word_var = word_skip ? 0 : w + (vru_jp ? 4 : 0);
    clear_var = combo / (N_START_VAR * (N_WORD_TYPE + 1));
}

static int gate_ok, gate_n, init_errs;
static u8 id_stat = 0xFF;
static void go(int s, u32 now, u32 delay) { state = s; t_state = now; t_next = now + delay; step = 0; gate_ok = 0; gate_n = 0; }

void vru_init(void) {
    state = S_PROBE; port = -1; found = 0; t_next = 0; suppress_on = 0; hearing_on = 0; chop_pending = 0; fast_loop = 0;
    set_combo(0); attempts = 0; word_rej = 0; tries = 0; init_errs = 0; id_stat = 0xFF; is_us = 0; stop_next = 0;
    for (int i = 0; i < 4; i++) log_line[i][0] = 0;
}

#define GAP (TPS * 60 / 1000)          /* minimum time between two transactions */
#define HEAR(now, ms) do { hearing_on = 1; hearing_until = (now) + TPS / 1000 * (ms); } while (0)

static void fail_retry(u32 now, const char *why) {
    logf_(why);
    attempts++;
    if (attempts > 40) { go(S_FAIL, now, 0); return; }
    go(S_RESET, now, TPS / 5);
}
/* a transaction failed on the wire: try the same step again a few times before resetting */
static int retry_same(u32 now, const char *why) {
    if (++tries <= 3) { t_next = now + GAP; return 1; }
    tries = 0; fail_retry(now, why); return 0;
}
/* the command was understood but the VRU refused this layout: try the next one, no reset needed */
static void next_combo(u32 now, const char *why) {
    logf_(why);
    if (combo + 1 >= N_COMBO) { set_combo(0); fail_retry(now, "NO LAYOUT WORKED, RESETTING"); return; }
    set_combo(combo + 1);
    go(S_CLEAR, now, GAP);
}
static void go2(int s, u32 now, u32 delay) { tries = 0; go(s, now, delay < GAP ? GAP : delay); }

/* libultra asks the VRU for its status (the identify command) before every command and does not
   send while the status byte has bit 1 set.  On the US unit that byte read 03 right after a reset,
   and every command sent while it was set came back with error 01.  So: poll the status until
   (byte & mask) == 0, then send on the next call.  Returns 1 when the caller may send now. */
static int gate_timed_out;
static int gate(u32 now, int mask, int limit) {
    if (gate_ok) { gate_ok = 0; return 1; }
    u8 tx[1] = { 0x00 }, rx[3];
    t_next = now + GAP;
    gate_timed_out = 0;
    if (jb(tx, 1, rx, 3) || rx[1] != 0x01) {
        if (++gate_n > 40) { gate_n = 0; logf_("NO STATUS REPLY, SENDING ANYWAY"); gate_ok = 1; }
        return 0;
    }
    id_bytes[0] = rx[0]; id_bytes[1] = rx[1]; id_bytes[2] = rx[2]; id_stat = rx[2];
    if (rx[2] & 4) return 0;                               /* libultra: "controller fail", ask again */
    if (rx[2] & mask) {
        if (limit >= 0 && ++gate_n > limit) { gate_n = 0; gate_timed_out = 1; gate_ok = 1; }
        return 0;
    }
    gate_n = 0; gate_ok = 1;
    return 0;
}
/* libultra: bit 1 of the status byte = busy, no command may be sent; bit 0 = no answer ready yet,
   the status word (read2) may not be read */
#define GATE_CMD()  do { if (!gate(now, 2, 50)) return; } while (0)   /* gives up after ~3 s */
#define GATE_READ() do { } while (0)   /* bit 0 only means "status read since the last write": no wait */

void vru_poll(u32 now) {
    if (hearing_on && (s32)(now - hearing_until) >= 0) hearing_on = 0;
    if ((s32)(now - t_next) < 0) return;
    if (state != S_PROBE && (u32)(now - t_last_tx) < GAP) { t_next = t_last_tx + GAP; return; }
    int err = 0, st;
    switch (state) {
    case S_PROBE: {
        u8 tx[1] = { 0x00 }, rx[3];
        for (int p = 3; p >= 0; p--) {
            port = p;
            if (plat_joybus(p, tx, 1, rx, 3) == 0 && rx[0] == 0x00 && rx[1] == 0x01) {
                t_last_tx = now;
                id_bytes[0] = rx[0]; id_bytes[1] = rx[1]; id_bytes[2] = rx[2];
                found = 1; logf_(p == 3 ? "VRU FOUND ON PORT 4" : "VRU FOUND (NOT PORT 4)");
                go2(S_RESET, now, TPS / 10);
                return;
            }
        }
        port = -1; found = 0;
        go(S_PROBE, now, TPS / 2);          /* re-probe twice a second (hot-plug) */
    } break;
    case S_RESET: {
        u8 tx[1] = { 0xFF }, rx[3];
        if (jb(tx, 1, rx, 3)) { if (retry_same(now, "RESET FAILED")) return; go(S_PROBE, now, TPS / 2); return; }
        id_bytes[0] = rx[0]; id_bytes[1] = rx[1]; id_bytes[2] = rx[2]; id_stat = rx[2];
        go2(S_ADC, now, TPS / 5);
    } break;
    case S_ADC: {
        static const u8 seq[5] = { 0x1E, 0x6E, 0x08, 0x56, 0x03 };
        if (step == 0 && !gate(now, 2, 10)) return;   /* libultra doesn't wait here; a short wait costs nothing */
        if (vru_swrite(seq[step])) { retry_same(now, "ADC WRITE FAILED"); return; }
        tries = 0;
        if (++step >= 5) go2(S_INIT4, now, GAP); else t_next = now + GAP;
    } break;
    case S_INIT4: {
        static const u8 d[4] = { 0, 0, 1, 0 };    /* osVoiceInit: 0C 00 00 | 00 00 01 00, VRU answers 97 */
        if (!gate(now, 2, 25)) {
            if (gate_timed_out) { gate_ok = 0; fail_retry(now, "BUSY AFTER SETUP: VRU MIC IN?"); }
            return;
        }
        if (vru_write4(0, d)) { retry_same(now, "INIT WRITE FAILED"); return; }
        go2(S_CHECK1, now, GAP);
    } break;
    case S_CHECK1:
        GATE_READ();
        st = check(&err);
        if (st < 0) { retry_same(now, "NO REPLY TO READ2"); return; }
        last_err = err;
        if ((err & 0xFF) && ++init_errs <= 3) { fail_retry(now, "INIT ERROR, RESETTING"); return; }
        if (err & 0xFF) logf_("INIT ERROR KEEPS COMING, GOING ON");
        logf_(is_us ? "VRU SET UP (US FLAG SEEN)" : "VRU SET UP");
        if (st == 1 || st == 3 || st == 5) { stop_next = S_CLEAR; go2(S_STOP, now, GAP); return; }  /* US game: stop first */
        go2(S_CLEAR, now, GAP);
        break;
    case S_CLEAR:
        GATE_CMD();
        if (send_clear(clear_var, word_skip ? 0 : 1)) { retry_same(now, "CLEAR FAILED"); return; }
        go2(S_CLEARCHK, now, GAP);
        break;
    case S_CLEARCHK:
        GATE_READ();
        st = check(&err); last_err = err;
        if (st < 0) { retry_same(now, "NO REPLY AFTER CLEAR"); return; }
        if (err & 0xFF) { next_combo(now, "CLEAR REFUSED, NEXT LAYOUT"); return; }
        if (word_skip && (last_r2[0] & 0xC0) && ++step < 20) { t_next = now + GAP; return; }   /* still busy */
        /* with words to come, 80 00 is the VRU waiting for them */
        go2(word_skip ? S_START : S_WORD, now, GAP);
        break;
    case S_WORD:
        GATE_CMD();
        if (send_word(word_var)) { retry_same(now, "WORD WRITE FAILED"); return; }
        go2(S_CHECK2, now, TPS / 10);
        break;
    case S_CHECK2:
        GATE_READ();
        st = check(&err); last_err = err;
        if (st < 0) { retry_same(now, "NO REPLY AFTER WORD"); return; }
        if (!(err & 0xFF) && (last_r2[0] & 0xC0) && ++step < 10) { t_next = now + GAP; return; }   /* still taking the word */
        if ((err & 0xFF) || (last_r2[0] & 0x80)) {
            static char m[] = "WORD n REFUSED: .. ..";
            static const char *hx = "0123456789ABCDEF";
            m[5] = (char)('0' + word_var);
            m[16] = hx[last_r2[0] >> 4]; m[17] = hx[last_r2[0] & 15]; m[19] = hx[last_r2[1] >> 4]; m[20] = hx[last_r2[1] & 15];
            next_combo(now, m); return;
        }
        logf_(word_var < 4 ? "US WORD ACCEPTED" : "JAPANESE WORD ACCEPTED");
        go2(S_START, now, GAP);
        break;
    case S_START:
        if (!fast_loop) GATE_CMD();
        if (send_start(start_var)) { retry_same(now, "START WRITE FAILED"); return; }
        go2(S_CHECK3, now, GAP);
        break;
    case S_CHECK3:
        GATE_READ();
        st = check(&err); last_err = err;
        if (st < 0) { retry_same(now, "NO REPLY AFTER START"); return; }
        if (st == 1 || st == 5) {
            logf_("LISTENING"); attempts = 0; go2(S_LISTEN, now, GAP);
            /* a sound already playing when listening starts is a new sound too (stabs, phrases),
               unless listening was only re-armed in the middle of one */
            prev_status = 1; cur_status = 1;
            if (st == 5) {
                /* already playing when listening started: a new sound, but it began some time ago, so
                   its timing is not used for the beat (onset 2 = late) */
                t_busy = now; cur_status = 5; HEAR(now, 300);
                if (SUPPRESSED(now)) n_rearm++; else { if (!onset) onset = 2; n_busy++; }
            }
            fast_loop = 1;
            return;
        }
        if (!(err & 0xFF) && ++step < 6) { t_next = now + GAP; return; }   /* give it ~0.4 s */
        next_combo(now, "START REFUSED, NEXT LAYOUT");
        break;
    case S_LISTEN:
        st = check(&err); n_polls++;
        if (st < 0) { if (++tries <= 3) { t_next = now + GAP; return; } logf_("VRU LOST"); go(S_PROBE, now, TPS / 2); return; }
        tries = 0;
        prev_status = cur_status; cur_status = st;
        if (st == 5) {
            if (prev_status != 5) {
                t_busy = now;
                if (SUPPRESSED(now)) n_rearm++;   /* the same sound, heard again after re-arming */
                else { onset = 1; n_busy++; }
            }
            HEAR(now, 300);
            if (chop_ticks && (u32)(now - t_busy) >= chop_ticks) {   /* chop: stop now and fetch a result */
                n_chop++; chop_pending = 1; HEAR(now, 1000);   /* sound goes on while it re-arms */
                SUPPRESS(now);
                stop_next = S_RESULT; go2(S_STOP, now, GAP);
                return;
            }
        } else if (st == 3) {               /* noise rejected: there WAS sound */
            if (prev_status != 3) { n_cancel++; onset |= (prev_status != 5) && !SUPPRESSED(now); }
            HEAR(now, 1000);
            SUPPRESS(now);
            stop_next = S_START; go2(S_STOP, now, GAP);    /* re-arm: stop, then start again */
            return;
        } else if (st == 7) {
            n_end++; hearing_on = 0;          /* the sound stopped 0.4 s ago */
            go2(S_RESULT, now, GAP);
            return;
        } else if (st == 0) {
            if (prev_status == 5) { n_end++; hearing_on = 0; go2(S_RESULT, now, GAP); return; }   /* libultra fetches a result on READY too */
            go2(S_START, now, GAP);
            return;
        }
        t_next = now + GAP;
        break;
    case S_RESULT:
        if (step == 0) {
            static const u8 d[4] = { 0, 0, 6, 0 };     /* "send me the result" */
            if (!fast_loop) GATE_CMD();   /* once listening works, the busy bit never shows: re-arm faster */
            if (vru_write4(0, d)) { retry_same(now, "RESULT REQUEST FAILED"); return; }
            tries = 0; step = 1; t_next = now + GAP; return;
        }
        if (step >= 2) {                                /* result read; wait for the VRU to report READY */
            GATE_READ();
            st = check(&err);
            if (st == 1 || st == 5) { go2(S_LISTEN, now, GAP); return; }
            if (st != 0 && st > 0 && ++step < 22) { t_next = now + GAP; return; }
            go2(S_START, now, GAP);
            return;
        }
        GATE_READ();
        if (vru_read36(0, last_r36) == 0) {
            n_results++;
            last_from_chop = chop_pending; if (chop_pending) n_chop_res++;
            chop_pending = 0;
            /* voice_level, little-endian (osVoiceGetReadData). Measured on a US VRU with its microphone
               (Nov 23): about 180 for drums and chords, 267-482 for a 1 kHz tone from -30 to 0 dB
               (roughly 7 per dB), up to 1100 for a loud chirp. Map 150..800 to 0..1. */
            /* the level depends a lot on the input: 180-1100 through the microphone, 1100-3600 through a
               line input at 35-40% volume (Nov 23). So it is scaled against the running average:
               an average sound gives 0.5, twice as loud 1.0 */
            u32 lv = (u32)last_r36[8] | ((u32)last_r36[9] << 8);
            float lvf = (float)(s32)lv;
            if (lvl_avg <= 0.0f) lvl_avg = lvf; else lvl_avg += (lvf - lvl_avg) * 0.15f;
            float q = lvl_avg > 1.0f ? 0.5f * lvf / lvl_avg : 0.5f;
            level = q < 0.0f ? 0.0f : q > 1.0f ? 1.0f : q;
            if (last_r36[34] & 7) { step = 2; t_next = now + GAP; return; }
        } else { if (retry_same(now, "RESULT READ FAILED")) return; chop_pending = 0; }
        go2(S_START, now, GAP);
        break;
    case S_STOP:                                        /* osVoiceStopReadData: 00 00 07 00 */
        if (step == 0) {
            static const u8 d[4] = { 0, 0, 7, 0 };
            if (!fast_loop) GATE_CMD();
            if (vru_write4(0, d)) { retry_same(now, "STOP FAILED"); return; }
            tries = 0; step = 1; t_next = now + GAP; return;
        }
        GATE_READ();
        st = check(&err);
        if (st != 0 && st != 7 && st >= 0 && ++step < 21) { t_next = now + GAP; return; }
        go2(stop_next ? stop_next : S_START, now, GAP);
        break;
    case S_FAIL:
        go(S_PROBE, now, TPS * 5);          /* try the whole thing again later */
        attempts = 0;
        break;
    }
}

int vru_found(void) { return found; }
int vru_ready(void) { return state == S_LISTEN || state == S_RESULT; }
int vru_hearing(void) { return hearing_on; }
float vru_level(void) { return level; }
int vru_take_onset(void) { int o = onset; onset = 0; return o; }

static void hex2(char *p, u8 v) { const char *h = "0123456789ABCDEF"; p[0] = h[v >> 4]; p[1] = h[v & 15]; }
static void put(char *d, const char *s) { int i = 0; while (s[i] && i < 39) { d[i] = s[i]; i++; } d[i] = 0; }
static void putnum(char *d, int v) { char t[12]; int n = 0; if (v < 0) v = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 11); int i = 0; while (d[i]) i++; while (n) d[i++] = t[--n]; d[i] = 0; }

int vru_diag_lines(char (*o)[40], int max) {
    int n = 0;
    if (max < 12) return 0;
    put(o[n], "STATE "); { int i = 0; while (o[n][i]) i++; put(o[n] + i, sname[state]); while (o[n][i]) i++; put(o[n] + i, vru_jp ? "  JAPANESE (EXP)" : "  US VRU"); } n++;
    if (port >= 0 && found) { put(o[n], "PORT "); putnum(o[n], port + 1); }
    else put(o[n], "NO VRU DETECTED (USE PORT 4)");
    n++;
    put(o[n], "ID   .. .. .."); hex2(o[n] + 5, id_bytes[0]); hex2(o[n] + 8, id_bytes[1]); hex2(o[n] + 11, id_bytes[2]); n++;
    put(o[n], "R2   .. .. ..  ERR ...."); hex2(o[n] + 5, last_r2[0]); hex2(o[n] + 8, last_r2[1]); hex2(o[n] + 11, last_r2[2]);
    hex2(o[n] + 19, (u8)(last_err >> 8)); hex2(o[n] + 21, (u8)last_err); n++;
    put(o[n], "VAR W"); putnum(o[n], word_var); { int i = 0; while (o[n][i]) i++; put(o[n] + i, " S"); } putnum(o[n], start_var);
    { int i = 0; while (o[n][i]) i++; put(o[n] + i, " C"); } putnum(o[n], clear_var);
    { int i = 0; while (o[n][i]) i++; put(o[n] + i, " TRY "); } putnum(o[n], attempts); n++;
    put(o[n], "BUSY "); putnum(o[n], n_busy); { int i = 0; while (o[n][i]) i++; put(o[n] + i, " END "); } putnum(o[n], n_end);
    { int i = 0; while (o[n][i]) i++; put(o[n] + i, " CANCEL "); } putnum(o[n], n_cancel); n++;
    put(o[n], "POLLS "); putnum(o[n], n_polls); { int i = 0; while (o[n][i]) i++; put(o[n] + i, " ERR "); } putnum(o[n], n_err);
    { int i = 0; while (o[n][i]) i++; put(o[n] + i, " CRC "); } putnum(o[n], crc_bad); n++;
    put(o[n], "R36 "); for (int i = 0; i < 12; i++) hex2(o[n] + 4 + i * 2, last_r36[i]); o[n][28] = 0; n++;
    put(o[n], "    "); for (int i = 0; i < 12; i++) hex2(o[n] + 4 + i * 2, last_r36[12 + i]); o[n][28] = 0; n++;
    for (int i = 0; i < 4 && n < max; i++) { put(o[n], log_line[i]); n++; }
    return n;
}

/* ---- VRU lab access (raw view of the driver) */
int vru_raw_status(void) { return (state == S_LISTEN || state == S_RESULT) ? cur_status : -1; }
const char *vru_state_name(void) { return sname[state]; }
int vru_port(void) { return found ? port : -1; }
const u8 *vru_id(void) { return id_bytes; }
int vru_id_status(void) { return id_stat; }
const u8 *vru_last_read2(void) { return last_r2; }
int vru_last_error(void) { return last_err; }
int vru_result_count(void) { return n_results; }
const u8 *vru_result_raw(void) { return last_r36; }
void vru_counts(int *busy, int *end, int *cancel, int *errs, int *crc) { *busy = n_busy; *end = n_end; *cancel = n_cancel; *errs = n_err; *crc = crc_bad; }
void vru_variants(int *w, int *st, int *cl, int *noword, int *tries) { *w = word_var; *st = start_var; *cl = clear_var; *noword = word_skip; *tries = attempts; }
int vru_combo(void) { return combo; }
int vru_combo_count(void) { return N_COMBO; }
void vru_set_type(int jp) { jp = jp ? 1 : 0; if (jp != vru_jp) { vru_jp = jp; vru_init(); } }
int vru_type(void) { return vru_jp; }
void vru_set_chop(int ms) { chop_ticks = ms > 0 ? (u32)ms * (TPS / 1000) : 0; }
void vru_chop_counts(int *chops, int *chop_results, int *rearms) { *chops = n_chop; *chop_results = n_chop_res; *rearms = n_rearm; }
int vru_last_from_chop(void) { return last_from_chop; }
int vru_is_us(void) { return is_us; }
const char *vru_log_line(int i) { return log_line[i & 3]; }
const VruBus *vru_bus(int back) { return &bus_log[(bus_head - 1 - back + 2 * VRU_BUS_N) % VRU_BUS_N]; }

/* Simulated VRU following the protocol as reconstructed in src/vru.c.
   Used by the PC harness and the test emulator to exercise the driver + mode logic.
   sound(t) comes from a schedule (seconds on/off). */
#include <stdint.h>
#include <string.h>
#include "fakevru.h"

static int status;            /* 0 ready 1 start 3 cancel 5 busy 7 end */
static double busy_since, quiet_since, now_s;
static int (*sound_fn)(double);
static int dict_ok, err_code, busy_reads;
/* FAKEVRU_START_POS=n: only a 05 in byte n of the start command is accepted (otherwise error 04,
   like a real US VRU refusing our first layouts); each word write leaves 0x80 set for 2 reads */
static int start_pos = 0;
/* FAKEVRU_US=1: like the US unit on Nov 23: the status byte reads 03 for 0.4 s after a reset, and a
   setup command sent in that time leaves error 01 on every read until the next reset */
static int us_mode, init_bad, cable, want_result, words_set, words_cleared, chunks; static uint8_t wbuf[80]; static double reset_at = -10, cmd_at = -10;
#include <stdlib.h>
int fakevru_present = 1;

void fakevru_init(int (*fn)(double)) { sound_fn = fn; status = 0; dict_ok = 0; const char *e = getenv("FAKEVRU_START_POS"); if (e) start_pos = atoi(e); e = getenv("FAKEVRU_US"); us_mode = e && atoi(e); e = getenv("FAKEVRU_CABLE"); cable = e && atoi(e); }
void fakevru_time(double t) {
    now_s = t;
    int s = sound_fn ? sound_fn(t) : 0;
    switch (status) {
    case 1: if (s) { status = 5; busy_since = t; } break;
    case 5:
        if (s) { quiet_since = -1; if (t - busy_since > 10.0) status = 3; }
        else { if (quiet_since < 0) quiet_since = t; if (t - quiet_since > 0.4) status = 7; }
        break;
    case 3: if (!s) status = 0; break;
    default: break;
    }
}
static uint8_t crc8(const uint8_t *d, int n) {
    uint32_t ret = 0;
    for (int i = 0; i <= n; i++) for (int b = 7; b >= 0; b--) {
        uint32_t x = (ret & 0x80) ? 0x85 : 0; ret <<= 1;
        if (i < n && (d[i] & (1 << b))) ret |= 1; ret ^= x;
    }
    return (uint8_t)ret;
}
/* returns 0 ok, 1 no device */
int fakevru_cmd(const uint8_t *tx, int tl, uint8_t *rx, int rl) {
    if (!fakevru_present) return 1;
    memset(rx, 0, (size_t)rl);
    switch (tx[0]) {
    case 0x00: case 0xFF:
        if (tx[0] == 0xFF) { status = us_mode ? 1 : 0; reset_at = now_s; init_bad = 0; err_code = 0; chunks = 0; }
        rx[0] = 0x00; rx[1] = 0x01;
        rx[2] = cable ? 0x03 : 0x01;
        break;
    case 0x0D: rx[0] = 0; break;
    case 0x0B: { uint8_t d[2] = { (uint8_t)(status | (busy_reads > 0 || (us_mode && chunks > 0 && chunks < 4) ? 0x80 : 0)),
                         (uint8_t)(init_bad ? 1 : err_code) }; if (busy_reads > 0) busy_reads--; rx[0] = d[0]; rx[1] = d[1]; rx[2] = crc8(d, 2); } break;
    case 0x0C: {
        const uint8_t *d = tx + 3;
        err_code = 0; cmd_at = now_s;
        if (cable) init_bad = 1;
        if (d[0] == 0 && d[1] == 0 && d[2] == 6 && d[3] == 0) want_result = 1;
        else if (d[0] == 0 && d[1] == 0 && d[2] == 7 && d[3] == 0) status = 0;
        else if (d[0] == 2) { if (status != 0) err_code = 0x40; else { dict_ok = 1; words_cleared = d[2]; words_set = 0; chunks = 0; } }
        else if (d[start_pos] == 5 && dict_ok && words_set == words_cleared) { status = 1; quiet_since = -1; }
        else if (d[0] == 5 || d[1] == 5 || d[2] == 5 || d[3] == 5) err_code = 4;
        rx[0] = crc8(d, 4); } break;
    case 0x0A: rx[0] = crc8(tx + 3, 20); cmd_at = now_s;
        if (!us_mode) { busy_reads = 2; if (tx[3 + 6] == 3) words_set++; else err_code = 2; break; }
        if (chunks == 0 && tx[3 + 6] == 3 && !tx[3]) { err_code = 4; break; }   /* a one-chunk (Japanese) word */
        memcpy(wbuf + 20 * chunks, tx + 3, 20);
        if (++chunks == 4) {           /* 16-bit LE words: 0003 0000 frames count idx... check, then 0000 */
            uint16_t w[40]; for (int i = 0; i < 40; i++) w[i] = (uint16_t)(wbuf[2 * i] | (wbuf[2 * i + 1] << 8));
            int o = 0; while (o < 40 && !w[o]) o++;
            if (o >= 40 || w[o] != 3) err_code = 0x40;
            else {
                int cnt = o + 3 < 40 ? w[o + 3] : 0, endw = o + 4 + cnt + 1;
                uint16_t sum = 0; for (int i = o + 2; i < endw && i < 40; i++) sum = (uint16_t)(sum + w[i]);
                if (w[o + 1] != 0 || endw != 39 || sum != 0 || w[39]) err_code = 0x04; else words_set++;
            }
            chunks = 0;
        }
        break;
    case 0x09: {
        uint8_t d[36]; memset(d, 0, sizeof d);
        d[8] = 0xDC; d[9] = 0x05;     /* level 1500 */
        if (!want_result) d[8] = d[9] = 0;
        want_result = 0;
        memcpy(rx, d, 36); rx[36] = crc8(d, 36);
        status = 0; } break;
    default: return 1;
    }
    (void)tl; (void)rl;
    return 0;
}

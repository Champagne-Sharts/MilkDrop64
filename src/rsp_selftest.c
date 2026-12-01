/* RSP self-test: inputs and CPU-side expected results for rsp/selftest.S.
   Integer-only except the reciprocal checks, which use single-precision ratios. */
#include "rsp_selftest.h"
#include "plat.h"
#include "rsp_selftest_ucode.h"

const char *const rsp_selftest_names[RSPST_NTESTS] = {
    "RUN/DMA", "VMULF", "VMUDN/VMADH", "VCH", "VADDC/VADD", "VRCP", "VRSQ", "VLT/VGE",
    "LQV/LRV", "LUV/LPV", "MFC2/MTC2", "SCALAR", "VMACF", "VMUDM/VMUDL" };

static u32 lcg;
static u32 rnd(void) { lcg = lcg * 1664525u + 1013904223u; return lcg >> 8; }
static void w16(u8 *p, int off, u32 v) { p[off] = (u8)(v >> 8); p[off + 1] = (u8)v; }
static s32 r16(const u8 *p, int off) { return (s16)(u16)((p[off] << 8) | p[off + 1]); }
static u32 u16at(const u8 *p, int off) { return (u32)((p[off] << 8) | p[off + 1]); }
static u32 r32(const u8 *p, int off) { return ((u32)p[off] << 24) | ((u32)p[off + 1] << 16) | ((u32)p[off + 2] << 8) | p[off + 3]; }
static s32 clamp16(s32 v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }

void rsp_selftest_make_input(u8 *in) {
    lcg = 12345;
    for (int i = 0; i < RSPST_IN_BYTES; i++) in[i] = (u8)rnd();
    static const s32 a_fix[4] = { -32768, 32767, 0, -1 }, b_fix[2] = { -32768, 32767 };
    static const s32 c_fix[5] = { 1, 32767, 3, 2, 1000 };
    for (int i = 0; i < 8; i++) {
        w16(in, 0x00 + i * 2, (u32)(i < 4 ? a_fix[i] : (s32)(rnd() & 0xFFFF) - 32768));
        w16(in, 0x10 + i * 2, (u32)(i < 2 ? b_fix[i] : (s32)(rnd() & 0xFFFF) - 32768));
        w16(in, 0x20 + i * 2, (u32)(i < 5 ? c_fix[i] : (s32)(rnd() % 32767u) + 1));
        w16(in, 0x30 + i * 2, (u32)((s32)(rnd() % 32000u) - 16000));       /* Ahi */
        w16(in, 0x40 + i * 2, rnd() & 0xFFFF);                              /* Alo */
        w16(in, 0x50 + i * 2, (u32)((s32)(rnd() % 32000u) - 16000));       /* Bhi */
        w16(in, 0x60 + i * 2, rnd() & 0xFFFF);                              /* Blo */
    }
}

u32 rsp_selftest_check(const u8 *in, const u8 *o) {
    u32 fail = 0;
    if (r32(o, 0x1FC) != 0xC0DE600Du) return 1;
    for (int i = 0; i < 8; i++) {
        s32 a = r16(in, i * 2), b = r16(in, 0x10 + i * 2), c = r16(in, 0x20 + i * 2);
        s32 ahi = r16(in, 0x30 + i * 2), bhi = r16(in, 0x50 + i * 2);
        u32 alo = u16at(in, 0x40 + i * 2), blo = u16at(in, 0x60 + i * 2);
        /* T1 VMULF: (a*b*2 + 0x8000) >> 16, clamped */
        { s64 p = (s64)a * b * 2 + 0x8000; s32 v = (s32)(p >> 16); if (v > 32767) v = 32767; if (r16(o, 0x00 + i * 2) != clamp16(v)) fail |= 1u << 1; }
        /* T2: A32 * b, bits 47..32 and 31..16 */
        { s32 a32 = (s32)(((u32)ahi << 16) | alo); s64 p = (s64)a32 * b;
          if (u16at(o, 0x10 + i * 2) != (u32)((u64)p >> 32 & 0xFFFF) || u16at(o, 0x20 + i * 2) != (u32)((u64)p >> 16 & 0xFFFF)) fail |= 1u << 2; }
        /* T3: VCH clamp to [-c, c] */
        { s32 v = a < -c ? -c : a > c ? c : a; if (r16(o, 0x30 + i * 2) != v) fail |= 1u << 3; }
        /* T4: 32-bit add */
        { u32 lo = alo + blo; s32 hi = ahi + bhi + (s32)(lo >> 16);
          if (u16at(o, 0x50 + i * 2) != (lo & 0xFFFF) || r16(o, 0x60 + i * 2) != clamp16(hi)) fail |= 1u << 4; }
        /* T5: reciprocal, about 2^31 / c */
        { u32 res = (u16at(o, 0x80 + i * 2) << 16) | u16at(o, 0x70 + i * 2);
          float q = (float)(s32)(res >> 1) * (float)c * (2.0f / 2147483648.0f);
          if (!(q > 0.997f && q < 1.003f)) fail |= 1u << 5;          /* table-based: ~10-bit accurate */ }
        /* T6: inverse square root, about 2^31 / sqrt(c) */
        { u32 res = (u16at(o, 0xA0 + i * 2) << 16) | u16at(o, 0x90 + i * 2);
          float f = (float)(s32)(res >> 1) * (2.0f / 2147483648.0f);
          float q = f * f * (float)c;
          if (!(q > 0.994f && q < 1.006f)) fail |= 1u << 6; }
        /* T7: min / max */
        if (r16(o, 0xB0 + i * 2) != (a < b ? a : b) || r16(o, 0xC0 + i * 2) != (a >= b ? a : b)) fail |= 1u << 7;
        /* T12: VMULF then VMACF */
        { s64 p = (s64)a * b * 2 + 0x8000 + (s64)a * c * 2; s32 v = (s32)(p >> 16);
          if (r16(o, 0x110 + i * 2) != clamp16(v)) fail |= 1u << 12; }
        /* T13: VMUDM (a * unsigned c) >> 16, VMUDL (unsigned a * unsigned c) >> 16 */
        { s32 m = (s32)(((s64)a * (s64)(u32)(u16)c) >> 16); u32 l = ((u32)(u16)a * (u32)(u16)c) >> 16;
          if (r16(o, 0x120 + i * 2) != m || u16at(o, 0x130 + i * 2) != l) fail |= 1u << 13; }
    }
    /* VCC after VCH: low byte = "le", high byte = "ge" */
    { u32 cc = 0;
      for (int i = 0; i < 8; i++) {
          s32 a = r16(in, i * 2), c = r16(in, 0x20 + i * 2);
          if (a < 0) { if (a + c <= 0) cc |= 1u << i; }
          else { if (a - c >= 0) cc |= 0x100u << i; }
      }
      if ((r32(o, 0x40) & 0xFFFF) != cc) fail |= 1u << 3; }
    /* T8: misaligned copy of 16 bytes from input 0x75 */
    for (int i = 0; i < 16; i++) if (o[0xD0 + i] != in[0x75 + i]) fail |= 1u << 8;
    /* T9: byte round trips */
    for (int i = 0; i < 16; i++) if (o[0xE0 + i] != in[0x70 + i]) fail |= 1u << 9;
    /* T10 */
    if ((s32)r32(o, 0xF0) != r16(in, 6)) fail |= 1u << 10;
    for (int i = 0; i < 8; i++) if (u16at(o, 0x100 + i * 2) != (i == 5 ? 0x1234u : 0u)) fail |= 1u << 10;
    /* T11 */
    { u32 s = 0; for (int i = 0; i < 32; i++) s += in[0x70 + i]; if (r32(o, 0xF4) != s) fail |= 1u << 11; }
    return fail;
}

/* run the microcode on the RSP and check it: 0 = all good; bit 31 = timed out */
u32 rsp_selftest_run(void) {
    u32 phys; u8 *buf = plat_rsp_buf(&phys);
    rsp_selftest_make_input(buf);
    for (int i = 0; i < RSPST_OUT_BYTES; i++) buf[0x400 + i] = 0;
    plat_cache_writeback(buf, 0x400 + RSPST_OUT_BYTES);
    static u32 data[2] __attribute__((aligned(16)));
    data[0] = phys; data[1] = phys + 0x400;
    int to = plat_rsp_run(rsp_selftest_text, RSP_SELFTEST_TEXT_SIZE, data, 8, TICKS_PER_SEC / 50);
    plat_cache_invalidate(buf + 0x400, RSPST_OUT_BYTES);
    if (to) return 0x80000001u;
    return rsp_selftest_check(buf, buf + 0x400);
}

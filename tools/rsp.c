/* rsp: Reality Signal Processor interpreter (see rsp.h).
 * Vector-unit semantics follow the publicly documented behaviour used by accurate emulators
 * (accumulator layout, clamping, VCO/VCC/VCE flags, reciprocal tables). */
#include "rsp.h"
#include <string.h>

rsp_stats_t rsp_stats;
static rsp_host_t H;

/* ------------------------------------------------------------------ state */
static uint32_t r[32];
static uint32_t pc, npc;                 /* byte addresses in IMEM (0..0xFFC) */
static uint16_t vr[32][8];
static int64_t acc[8];                   /* 48-bit signed, kept sign-extended */
static uint16_t vco, vcc; static uint8_t vce;
static int32_t div_in, div_out; static int div_in_loaded;
/* SP registers */
static uint32_t sp_mem_addr, sp_dram_addr, sp_rd_len, sp_wr_len, sp_status = 1, sp_sema;
/* DMA queue: current + one pending */
typedef struct { int active, write; uint32_t mem, dram, len_reg; long remain; } dma_t;
static dma_t dma[2];

static uint16_t rcp_rom[512], rsq_rom[512];

/* status bits (read) */
#define ST_HALT 0x0001
#define ST_BROKE 0x0002
#define ST_DMABUSY 0x0004
#define ST_DMAFULL 0x0008
#define ST_IOFULL 0x0010
#define ST_SSTEP 0x0020
#define ST_INTBREAK 0x0040
#define ST_SIG0 0x0080

void rsp_init(const rsp_host_t *h) {
    H = *h;
    for (int i = 0; i < 512; i++) {
        uint64_t a = (uint64_t)(i + 512), b = ((uint64_t)1 << 34) / a;
        uint64_t rv = (b + 1) >> 8; rcp_rom[i] = (uint16_t)(rv >= 0x20000 ? 0xFFFF : (rv & 0xFFFF));   /* implied leading 1; entry 0 saturates */
        uint64_t aa = (uint64_t)(i + 512) >> ((i % 2 == 1) ? 1 : 0), bb = (uint64_t)1 << 17;
        while (aa * (bb + 1) * (bb + 1) < ((uint64_t)1 << 44)) bb++;
        rsq_rom[i] = (uint16_t)((bb >> 1) & 0xFFFF);
    }
    rsp_reset();
}
void rsp_reset(void) {
    memset(r, 0, sizeof r); memset(vr, 0, sizeof vr); memset(acc, 0, sizeof acc);
    vco = vcc = 0; vce = 0; div_in = div_out = 0; div_in_loaded = 0;
    pc = 0; npc = 4; sp_status = ST_HALT; sp_sema = 0; memset(dma, 0, sizeof dma);
}
int rsp_halted(void) { return (sp_status & ST_HALT) != 0; }
uint16_t rsp_vreg(int rr, int lane) { return vr[rr & 31][lane & 7]; }
uint32_t rsp_gpr(int rr) { return r[rr & 31]; }

/* ------------------------------------------------------------------ DMA */
static void dma_do(dma_t *d) {
    uint32_t len = (d->len_reg & 0xFFF) | 7; len += 1;
    uint32_t count = ((d->len_reg >> 12) & 0xFF) + 1, skip = (d->len_reg >> 20) & 0xFFF;
    uint8_t *spm = (d->mem & 0x1000) ? H.imem : H.dmem;
    uint32_t ma = d->mem & 0xFF8, da = d->dram & 0xFFFFF8;
    if ((d->mem & 7) || (d->dram & 7)) rsp_stats.bad_dma++;
    for (uint32_t c = 0; c < count; c++) {
        for (uint32_t i = 0; i < len; i++) {
            uint32_t m = (ma + i) & 0xFFF, a = da + i;
            if (a >= H.rdram_size) { rsp_stats.bad_dma++; continue; }
            if (d->write) H.rdram[a] = spm[m]; else spm[m] = H.rdram[a];
        }
        ma = (ma + len) & 0xFFF; da += len + skip;
    }
    rsp_stats.dma_bytes += (long)(len * count);
    sp_mem_addr = (d->mem & 0x1000) | ma; sp_dram_addr = da;
    if (d->write) sp_wr_len = 0xFF8; else sp_rd_len = 0xFF8;
}
static void dma_start(int write, uint32_t len_reg) {
    dma_t *d = dma[0].active ? &dma[1] : &dma[0];
    if (d->active) { rsp_stats.bad_dma++; return; }        /* queue overflow: real hardware would hang */
    d->active = 1; d->write = write; d->mem = sp_mem_addr; d->dram = sp_dram_addr; d->len_reg = len_reg;
    uint32_t len = ((len_reg & 0xFFF) | 7) + 1, count = ((len_reg >> 12) & 0xFF) + 1;
    d->remain = 16 + (long)(len * count) / 4;               /* ~250 MB/s plus setup */
}
static void dma_tick(long n) {
    while (n > 0 && dma[0].active) {
        if (dma[0].remain > n) { dma[0].remain -= n; return; }
        n -= dma[0].remain;
        dma_do(&dma[0]);
        dma[0] = dma[1]; memset(&dma[1], 0, sizeof dma[1]);
    }
}

/* ------------------------------------------------------------------ SP registers */
static uint32_t status_read(void) {
    uint32_t s = sp_status & ~(ST_DMABUSY | ST_DMAFULL);
    if (dma[0].active) s |= ST_DMABUSY;
    if (dma[1].active) s |= ST_DMAFULL;
    return s;
}
static void status_write(uint32_t v) {
    if (v & 0x0001) sp_status &= ~ST_HALT;
    if (v & 0x0002) sp_status |= ST_HALT;
    if (v & 0x0004) sp_status &= ~ST_BROKE;
    if (v & 0x0008) { /* clear SP interrupt: handled by the host's MI model via sp_interrupt(0) */ }
    if (v & 0x0020) sp_status &= ~ST_SSTEP;
    if (v & 0x0040) sp_status |= ST_SSTEP;
    if (v & 0x0080) sp_status &= ~ST_INTBREAK;
    if (v & 0x0100) sp_status |= ST_INTBREAK;
    for (int i = 0; i < 8; i++) {
        if (v & (0x200u << (2 * i))) sp_status &= ~(ST_SIG0 << i);
        if (v & (0x400u << (2 * i))) sp_status |= (ST_SIG0 << i);
    }
}
uint32_t rsp_reg_read(int reg) {
    switch (reg & 7) {
    case 0: return sp_mem_addr;
    case 1: return sp_dram_addr;
    case 2: return sp_rd_len;
    case 3: return sp_wr_len;
    case 4: return status_read();
    case 5: return dma[1].active ? 1 : 0;
    case 6: return dma[0].active ? 1 : 0;
    case 7: { uint32_t s = sp_sema; sp_sema = 1; return s; }
    }
    return 0;
}
void rsp_reg_write(int reg, uint32_t v) {
    switch (reg & 7) {
    case 0: sp_mem_addr = v & 0x1FF8; break;
    case 1: sp_dram_addr = v & 0xFFFFF8; break;
    case 2: sp_rd_len = v; dma_start(0, v); break;
    case 3: sp_wr_len = v; dma_start(1, v); break;
    case 4: status_write(v); break;
    case 7: sp_sema = 0; break;
    }
}
uint32_t rsp_pc_read(void) { return pc & 0xFFC; }
void rsp_pc_write(uint32_t v) { pc = v & 0xFFC; npc = (pc + 4) & 0xFFC; }

/* ------------------------------------------------------------------ scalar memory (DMEM, unaligned ok) */
static inline uint8_t dm8(uint32_t a) { return H.dmem[a & 0xFFF]; }
static inline void dm8w(uint32_t a, uint8_t v) { H.dmem[a & 0xFFF] = v; }
static inline uint32_t dm16(uint32_t a) { return ((uint32_t)dm8(a) << 8) | dm8(a + 1); }
static inline uint32_t dm32(uint32_t a) { return ((uint32_t)dm8(a) << 24) | ((uint32_t)dm8(a + 1) << 16) | ((uint32_t)dm8(a + 2) << 8) | dm8(a + 3); }

/* ------------------------------------------------------------------ vector helpers */
static const uint8_t esel[16][8] = {
    {0,1,2,3,4,5,6,7}, {0,1,2,3,4,5,6,7}, {0,0,2,2,4,4,6,6}, {1,1,3,3,5,5,7,7},
    {0,0,0,0,4,4,4,4}, {1,1,1,1,5,5,5,5}, {2,2,2,2,6,6,6,6}, {3,3,3,3,7,7,7,7},
    {0,0,0,0,0,0,0,0}, {1,1,1,1,1,1,1,1}, {2,2,2,2,2,2,2,2}, {3,3,3,3,3,3,3,3},
    {4,4,4,4,4,4,4,4}, {5,5,5,5,5,5,5,5}, {6,6,6,6,6,6,6,6}, {7,7,7,7,7,7,7,7} };
static inline uint8_t vb(int rr, int b) { uint16_t w = vr[rr][(b >> 1) & 7]; return (b & 1) ? (uint8_t)w : (uint8_t)(w >> 8); }
static inline void vbw(int rr, int b, uint8_t v) {
    uint16_t *w = &vr[rr][(b >> 1) & 7];
    *w = (b & 1) ? (uint16_t)((*w & 0xFF00) | v) : (uint16_t)((*w & 0x00FF) | (v << 8));
}
static inline int64_t sext48(int64_t x) { return (int64_t)((uint64_t)x << 16) >> 16; }
static inline void acc_set_l(int i, uint16_t v) { acc[i] = sext48((acc[i] & ~(int64_t)0xFFFF) | v); }
static inline uint16_t acc_h(int i) { return (uint16_t)(acc[i] >> 32); }
static inline uint16_t acc_m(int i) { return (uint16_t)(acc[i] >> 16); }
static inline uint16_t acc_l(int i) { return (uint16_t)acc[i]; }
static inline uint16_t clamp_s16(int32_t v) { return (uint16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
static inline uint16_t sclamp(int i) { int64_t v = acc[i] >> 16; return (uint16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
static inline uint16_t uclamp_mid(int i) { int64_t v = acc[i] >> 16; return (uint16_t)(v < 0 ? 0 : v > 32767 ? 0xFFFF : v); }
static inline uint16_t lclamp(int i) { int64_t v = acc[i] >> 16; return (uint16_t)(v < -32768 ? 0 : v > 32767 ? 0xFFFF : acc_l(i)); }

static int32_t do_div(int32_t input, int sqrt) {
    int32_t mask = input >> 31, data = input ^ mask;
    if (input > -32768) data -= mask;
    if (data == 0) return 0x7FFFFFFF;
    if (input == -32768) return (int32_t)0xFFFF0000;
    int shift = __builtin_clz((uint32_t)data);
    uint32_t index = (uint32_t)(((uint64_t)(uint32_t)data << shift) & 0x7FC00000u) >> 22;
    uint32_t res;
    if (!sqrt) { res = ((uint32_t)0x10000 | rcp_rom[index]) << 14; res >>= (31 - shift); }
    else { res = ((uint32_t)0x10000 | rsq_rom[(index & 0x1FE) | (uint32_t)(shift & 1)]) << 14; res >>= ((31 - shift) >> 1); }
    return (int32_t)(res ^ (uint32_t)mask);
}
static void unimpl(uint32_t op) { rsp_stats.unimpl++; rsp_stats.last_unimpl_pc = pc; rsp_stats.last_unimpl_op = op; }

/* ------------------------------------------------------------------ vector compute */
static void vu_op(uint32_t op) {
    int fn = op & 0x3F, e = (op >> 21) & 15, vt = (op >> 16) & 31, vs = (op >> 11) & 31, vd = (op >> 6) & 31;
    uint16_t S[8], T[8], D[8];
    for (int i = 0; i < 8; i++) { S[i] = vr[vs][i]; T[i] = vr[vt][esel[e][i]]; }
    rsp_stats.vector_instrs++;
    switch (fn) {
    case 0x00: case 0x01:                                         /* VMULF / VMULU */
        for (int i = 0; i < 8; i++) {
            acc[i] = sext48((int64_t)(int16_t)S[i] * (int16_t)T[i] * 2 + 0x8000);
            D[i] = fn ? uclamp_mid(i) : sclamp(i);
        } break;
    case 0x04:                                                    /* VMUDL */
        for (int i = 0; i < 8; i++) { acc[i] = (int64_t)(((uint32_t)S[i] * T[i]) >> 16); D[i] = lclamp(i); } break;
    case 0x05:                                                    /* VMUDM */
        for (int i = 0; i < 8; i++) { acc[i] = sext48((int64_t)(int16_t)S[i] * (int64_t)T[i]); D[i] = sclamp(i); } break;
    case 0x06:                                                    /* VMUDN */
        for (int i = 0; i < 8; i++) { acc[i] = sext48((int64_t)S[i] * (int16_t)T[i]); D[i] = lclamp(i); } break;
    case 0x07:                                                    /* VMUDH */
        for (int i = 0; i < 8; i++) { acc[i] = sext48(((int64_t)(int16_t)S[i] * (int16_t)T[i]) * 65536); D[i] = sclamp(i); } break;
    case 0x08: case 0x09:                                         /* VMACF / VMACU */
        for (int i = 0; i < 8; i++) {
            acc[i] = sext48(acc[i] + (int64_t)(int16_t)S[i] * (int16_t)T[i] * 2);
            D[i] = fn == 0x09 ? uclamp_mid(i) : sclamp(i);
        } break;
    case 0x0C:                                                    /* VMADL */
        for (int i = 0; i < 8; i++) { acc[i] = sext48(acc[i] + (int64_t)(((uint32_t)S[i] * T[i]) >> 16)); D[i] = lclamp(i); } break;
    case 0x0D:                                                    /* VMADM */
        for (int i = 0; i < 8; i++) { acc[i] = sext48(acc[i] + (int64_t)(int16_t)S[i] * (int64_t)T[i]); D[i] = sclamp(i); } break;
    case 0x0E:                                                    /* VMADN */
        for (int i = 0; i < 8; i++) { acc[i] = sext48(acc[i] + (int64_t)S[i] * (int16_t)T[i]); D[i] = lclamp(i); } break;
    case 0x0F:                                                    /* VMADH */
        for (int i = 0; i < 8; i++) { acc[i] = sext48(acc[i] + ((int64_t)(int16_t)S[i] * (int16_t)T[i]) * 65536); D[i] = sclamp(i); } break;
    case 0x10:                                                    /* VADD */
        for (int i = 0; i < 8; i++) {
            int32_t x = (int16_t)S[i] + (int16_t)T[i] + ((vco >> i) & 1);
            acc_set_l(i, (uint16_t)x); D[i] = clamp_s16(x);
        } vco = 0; break;
    case 0x11:                                                    /* VSUB */
        for (int i = 0; i < 8; i++) {
            int32_t x = (int16_t)S[i] - (int16_t)T[i] - ((vco >> i) & 1);
            acc_set_l(i, (uint16_t)x); D[i] = clamp_s16(x);
        } vco = 0; break;
    case 0x13:                                                    /* VABS */
        for (int i = 0; i < 8; i++) {
            int16_t s = (int16_t)S[i], t = (int16_t)T[i];
            if (s < 0) { if (T[i] == 0x8000) { acc_set_l(i, 0x8000); D[i] = 0x7FFF; } else { D[i] = (uint16_t)-t; acc_set_l(i, D[i]); } }
            else if (s == 0) { D[i] = 0; acc_set_l(i, 0); }
            else { D[i] = T[i]; acc_set_l(i, D[i]); }
        } break;
    case 0x14: {                                                  /* VADDC */
        uint16_t c = 0;
        for (int i = 0; i < 8; i++) { uint32_t x = (uint32_t)S[i] + T[i]; D[i] = (uint16_t)x; acc_set_l(i, D[i]); if (x >> 16) c |= (uint16_t)(1 << i); }
        vco = c; } break;
    case 0x15: {                                                  /* VSUBC */
        uint16_t c = 0;
        for (int i = 0; i < 8; i++) {
            int32_t x = (int32_t)S[i] - (int32_t)T[i]; D[i] = (uint16_t)x; acc_set_l(i, D[i]);
            if (x < 0) c |= (uint16_t)(1 << i);
            if (x != 0) c |= (uint16_t)(0x100 << i);
        }
        vco = c; } break;
    case 0x1D:                                                    /* VSAR */
        for (int i = 0; i < 8; i++) D[i] = e == 8 ? acc_h(i) : e == 9 ? acc_m(i) : e == 10 ? acc_l(i) : 0;
        break;
    case 0x20: case 0x21: case 0x22: case 0x23: {                /* VLT VEQ VNE VGE */
        uint16_t cc = 0;
        for (int i = 0; i < 8; i++) {
            int16_t s = (int16_t)S[i], t = (int16_t)T[i];
            int eq = s == t, ne = (vco >> (8 + i)) & 1, cy = (vco >> i) & 1, c;
            if (fn == 0x20) c = s < t || (eq && ne && cy);
            else if (fn == 0x21) c = eq && !ne;
            else if (fn == 0x22) c = !eq || ne;
            else c = s > t || (eq && !(ne && cy));
            if (c) cc |= (uint16_t)(1 << i);
            D[i] = (fn == 0x21) ? T[i] : (c ? S[i] : T[i]);
            acc_set_l(i, D[i]);
        }
        vcc = cc; vco = 0; } break;
    case 0x24: {                                                  /* VCL */
        uint16_t ncc = vcc;
        for (int i = 0; i < 8; i++) {
            uint16_t s = S[i], t = T[i];
            int sign = (vco >> i) & 1, ne = (vco >> (8 + i)) & 1;
            if (sign) {
                int le;
                if (ne) le = (vcc >> i) & 1;
                else {
                    uint32_t sum = (uint32_t)s + t; int carry = sum > 0xFFFF; uint16_t s16 = (uint16_t)sum;
                    le = ((vce >> i) & 1) ? (s16 == 0 || !carry) : (s16 == 0 && !carry);
                }
                ncc = (uint16_t)((ncc & ~(1 << i)) | (le << i));
                D[i] = le ? (uint16_t)-t : s;
            } else {
                int ge;
                if (ne) ge = (vcc >> (8 + i)) & 1;
                else ge = (int32_t)s - (int32_t)t >= 0;
                ncc = (uint16_t)((ncc & ~(0x100 << i)) | (ge << (8 + i)));
                D[i] = ge ? t : s;
            }
            acc_set_l(i, D[i]);
        }
        vcc = ncc; vco = 0; vce = 0; } break;
    case 0x25: {                                                  /* VCH */
        uint16_t ncc = 0, nco = 0; uint8_t nce = 0;
        for (int i = 0; i < 8; i++) {
            int16_t s = (int16_t)S[i], t = (int16_t)T[i];
            int sign = (s ^ t) < 0, le, ge, ce, ne;
            if (sign) {
                int32_t sum = s + t;
                ge = t < 0; le = sum <= 0; ce = sum == -1; ne = sum != 0 && sum != -1;
                D[i] = le ? (uint16_t)-t : (uint16_t)s;
            } else {
                int32_t dif = s - t;
                le = t < 0; ge = dif >= 0; ce = 0; ne = dif != 0;
                D[i] = ge ? (uint16_t)t : (uint16_t)s;
            }
            ncc |= (uint16_t)((le << i) | (ge << (8 + i)));
            nco |= (uint16_t)((sign << i) | (ne << (8 + i)));
            nce |= (uint8_t)(ce << i);
            acc_set_l(i, D[i]);
        }
        vcc = ncc; vco = nco; vce = nce; } break;
    case 0x26: {                                                  /* VCR */
        uint16_t ncc = 0;
        for (int i = 0; i < 8; i++) {
            int16_t s = (int16_t)S[i], t = (int16_t)T[i];
            int sign = (s ^ t) < 0, le, ge;
            if (sign) { ge = t < 0; le = s + t + 1 <= 0; D[i] = le ? (uint16_t)~t : (uint16_t)s; }
            else { le = t < 0; ge = s - t >= 0; D[i] = ge ? (uint16_t)t : (uint16_t)s; }
            ncc |= (uint16_t)((le << i) | (ge << (8 + i)));
            acc_set_l(i, D[i]);
        }
        vcc = ncc; vco = 0; vce = 0; } break;
    case 0x27:                                                    /* VMRG */
        for (int i = 0; i < 8; i++) { D[i] = ((vcc >> i) & 1) ? S[i] : T[i]; acc_set_l(i, D[i]); }
        break;
    case 0x28: for (int i = 0; i < 8; i++) { D[i] = S[i] & T[i]; acc_set_l(i, D[i]); } break;
    case 0x29: for (int i = 0; i < 8; i++) { D[i] = (uint16_t)~(S[i] & T[i]); acc_set_l(i, D[i]); } break;
    case 0x2A: for (int i = 0; i < 8; i++) { D[i] = S[i] | T[i]; acc_set_l(i, D[i]); } break;
    case 0x2B: for (int i = 0; i < 8; i++) { D[i] = (uint16_t)~(S[i] | T[i]); acc_set_l(i, D[i]); } break;
    case 0x2C: for (int i = 0; i < 8; i++) { D[i] = S[i] ^ T[i]; acc_set_l(i, D[i]); } break;
    case 0x2D: for (int i = 0; i < 8; i++) { D[i] = (uint16_t)~(S[i] ^ T[i]); acc_set_l(i, D[i]); } break;
    case 0x30: case 0x31: case 0x32: case 0x34: case 0x35: case 0x36: case 0x33: {   /* divide unit, VMOV */
        int de = vs & 7;                                          /* destination element */
        uint16_t tin = vr[vt][esel[e][de]];
        for (int i = 0; i < 8; i++) acc_set_l(i, T[i]);
        memcpy(D, vr[vd], sizeof D);
        if (fn == 0x33) { D[de] = tin; break; }
        if (fn == 0x32 || fn == 0x36) {                           /* VRCPH / VRSQH */
            div_in = (int32_t)((uint32_t)tin << 16); div_in_loaded = 1;
            D[de] = (uint16_t)(div_out >> 16);
            break;
        }
        int32_t in; int l = (fn == 0x31 || fn == 0x35);
        if (l && div_in_loaded) in = (int32_t)((uint32_t)div_in | tin);
        else in = (int16_t)tin;
        div_in_loaded = 0;
        int32_t res = do_div(in, fn >= 0x34);
        div_out = res;
        D[de] = (uint16_t)res;
        } break;
    case 0x37: memcpy(D, vr[vd], sizeof D); break;                /* VNOP */
    default:
        unimpl(op); return;
    }
    memcpy(vr[vd], D, sizeof D);
}

/* ------------------------------------------------------------------ vector loads / stores */
static void vu_load(uint32_t op) {
    int base = (op >> 21) & 31, vt = (op >> 16) & 31, sub = (op >> 11) & 31, e = (op >> 7) & 15;
    int32_t off = (int32_t)((op & 0x7F) << 25) >> 25;
    static const int sz[12] = { 1, 2, 4, 8, 16, 16, 8, 8, 16, 16, 16, 16 };
    if (sub > 11) { unimpl(op); return; }
    uint32_t a = (r[base] + (uint32_t)(off * sz[sub])) & 0xFFF;
    switch (sub) {
    case 0: case 1: case 2: case 3: {                             /* LBV LSV LLV LDV */
        int n = sz[sub];
        for (int i = 0; i < n && e + i < 16; i++) vbw(vt, e + i, dm8(a + (uint32_t)i));
        } break;
    case 4: {                                                     /* LQV */
        int n = 16 - (int)(a & 15);
        for (int i = 0; i < n && e + i < 16; i++) vbw(vt, e + i, dm8(a + (uint32_t)i));
        } break;
    case 5: {                                                     /* LRV */
        int n = (int)(a & 15); uint32_t st = a & ~15u;
        for (int i = 0; i < n; i++) { int b = 16 - n + e + i; if (b < 16) vbw(vt, b, dm8(st + (uint32_t)i)); }
        } break;
    case 6: case 7: {                                             /* LPV LUV */
        uint32_t st = a & ~7u; int sh = sub == 6 ? 8 : 7;
        for (int i = 0; i < 8; i++) vr[vt][i] = (uint16_t)(dm8(st + (uint32_t)((i - e + (int)(a & 7)) & 15)) << sh);
        } break;
    case 8: {                                                     /* LHV */
        uint32_t st = a & ~7u;
        for (int i = 0; i < 8; i++) vr[vt][i] = (uint16_t)(dm8(st + (uint32_t)(((int)(a & 7) - e + i * 2) & 15)) << 7);
        } break;
    case 11: {                                                    /* LTV: transposed load into 8 registers */
        uint32_t st = a & ~7u; int vtb = vt & ~7;
        for (int i = 0; i < 8; i++) {
            int reg = vtb + ((i + e / 2) & 7);
            int b = (int)((a & 8) + (uint32_t)(e + i * 2)) & 15;  /* byte offset in the 16-byte line */
            vr[reg][i] = (uint16_t)((dm8(st + (uint32_t)b) << 8) | dm8(st + (uint32_t)((b + 1) & 15)));
        }
        } break;
    default: unimpl(op); break;
    }
}
static void vu_store(uint32_t op) {
    int base = (op >> 21) & 31, vt = (op >> 16) & 31, sub = (op >> 11) & 31, e = (op >> 7) & 15;
    int32_t off = (int32_t)((op & 0x7F) << 25) >> 25;
    static const int sz[12] = { 1, 2, 4, 8, 16, 16, 8, 8, 16, 16, 16, 16 };
    if (sub > 11) { unimpl(op); return; }
    uint32_t a = (r[base] + (uint32_t)(off * sz[sub])) & 0xFFF;
    switch (sub) {
    case 0: case 1: case 2: case 3: {                             /* SBV SSV SLV SDV */
        int n = sz[sub];
        for (int i = 0; i < n; i++) dm8w(a + (uint32_t)i, vb(vt, (e + i) & 15));
        } break;
    case 4: {                                                     /* SQV */
        int n = 16 - (int)(a & 15);
        for (int i = 0; i < n; i++) dm8w(a + (uint32_t)i, vb(vt, (e + i) & 15));
        } break;
    case 5: {                                                     /* SRV */
        int n = (int)(a & 15); uint32_t st = a & ~15u;
        for (int i = 0; i < n; i++) dm8w(st + (uint32_t)i, vb(vt, (e + 16 - n + i) & 15));
        } break;
    case 6: case 7: {                                             /* SPV SUV */
        for (int i = 0; i < 8; i++) {
            int lane = (e + i) & 15; int hi = sub == 6 ? lane < 8 : lane >= 8;
            dm8w(a + (uint32_t)i, (uint8_t)(hi ? vr[vt][lane & 7] >> 8 : vr[vt][lane & 7] >> 7));
        }
        } break;
    case 8: {                                                     /* SHV */
        uint32_t st = a & ~7u;
        for (int i = 0; i < 8; i++) {
            int b = (e + i * 2) & 15;
            uint8_t v = (uint8_t)((vb(vt, b) << 1) | (vb(vt, (b + 1) & 15) >> 7));
            dm8w(st + (uint32_t)(((int)(a & 7) + i * 2) & 15), v);
        }
        } break;
    case 11: {                                                    /* STV: transposed store from 8 registers */
        uint32_t st = a & ~7u; int vtb = vt & ~7;
        for (int i = 0; i < 8; i++) {
            int reg = vtb + ((i + e / 2) & 7);
            int b = (int)((a & 8) + (uint32_t)(i * 2)) & 15;
            uint16_t w = vr[reg][i];
            dm8w(st + (uint32_t)b, (uint8_t)(w >> 8)); dm8w(st + (uint32_t)((b + 1) & 15), (uint8_t)w);
        }
        } break;
    default: unimpl(op); break;
    }
}

/* ------------------------------------------------------------------ COP0 */
static uint32_t cop0_read(int reg) {
    if (reg < 8) return rsp_reg_read(reg);
    return H.dp_read ? H.dp_read(reg - 8) : 0;
}
static void cop0_write(int reg, uint32_t v) {
    if (reg < 8) { rsp_reg_write(reg, v); return; }
    if (H.dp_write) H.dp_write(reg - 8, v);
}

/* ------------------------------------------------------------------ main loop */
static int step(void) {
    uint32_t op = ((uint32_t)H.imem[pc] << 24) | ((uint32_t)H.imem[pc + 1] << 16) | ((uint32_t)H.imem[pc + 2] << 8) | H.imem[pc + 3];
    uint32_t cur = pc;
    pc = npc; npc = (npc + 4) & 0xFFC;
    rsp_stats.instrs++;
    int rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31, sa = (op >> 6) & 31;
    uint32_t imm = op & 0xFFFF, simm = (uint32_t)(int32_t)(int16_t)imm;
    uint32_t btarget = (cur + 4 + (simm << 2)) & 0xFFC;
    #define W(reg, val) do { uint32_t _v = (val); if (reg) r[reg] = _v; } while (0)
    switch (op >> 26) {
    case 0x00:
        switch (op & 0x3F) {
        case 0x00: W(rd, r[rt] << sa); break;
        case 0x02: W(rd, r[rt] >> sa); break;
        case 0x03: W(rd, (uint32_t)((int32_t)r[rt] >> sa)); break;
        case 0x04: W(rd, r[rt] << (r[rs] & 31)); break;
        case 0x06: W(rd, r[rt] >> (r[rs] & 31)); break;
        case 0x07: W(rd, (uint32_t)((int32_t)r[rt] >> (r[rs] & 31))); break;
        case 0x08: npc = r[rs] & 0xFFC; break;
        case 0x09: { uint32_t t = r[rs] & 0xFFC; W(rd, (cur + 8) & 0xFFC); npc = t; } break;
        case 0x0D:                                                /* BREAK */
            sp_status |= ST_HALT | ST_BROKE; rsp_stats.breaks++;
            if ((sp_status & ST_INTBREAK) && H.sp_interrupt) H.sp_interrupt();
            return 0;
        case 0x20: case 0x21: W(rd, r[rs] + r[rt]); break;
        case 0x22: case 0x23: W(rd, r[rs] - r[rt]); break;
        case 0x24: W(rd, r[rs] & r[rt]); break;
        case 0x25: W(rd, r[rs] | r[rt]); break;
        case 0x26: W(rd, r[rs] ^ r[rt]); break;
        case 0x27: W(rd, ~(r[rs] | r[rt])); break;
        case 0x2A: W(rd, (int32_t)r[rs] < (int32_t)r[rt] ? 1u : 0u); break;
        case 0x2B: W(rd, r[rs] < r[rt] ? 1u : 0u); break;
        default: unimpl(op); break;
        }
        break;
    case 0x01: {
        int cond = (rt & 1) ? ((int32_t)r[rs] >= 0) : ((int32_t)r[rs] < 0);
        if (rt & 0x10) W(31, (cur + 8) & 0xFFC);
        if (cond) npc = btarget;
        } break;
    case 0x02: npc = (op << 2) & 0xFFC; break;
    case 0x03: W(31, (cur + 8) & 0xFFC); npc = (op << 2) & 0xFFC; break;
    case 0x04: if (r[rs] == r[rt]) npc = btarget; break;
    case 0x05: if (r[rs] != r[rt]) npc = btarget; break;
    case 0x06: if ((int32_t)r[rs] <= 0) npc = btarget; break;
    case 0x07: if ((int32_t)r[rs] > 0) npc = btarget; break;
    case 0x08: case 0x09: W(rt, r[rs] + simm); break;
    case 0x0A: W(rt, (int32_t)r[rs] < (int32_t)simm ? 1u : 0u); break;
    case 0x0B: W(rt, r[rs] < simm ? 1u : 0u); break;
    case 0x0C: W(rt, r[rs] & imm); break;
    case 0x0D: W(rt, r[rs] | imm); break;
    case 0x0E: W(rt, r[rs] ^ imm); break;
    case 0x0F: W(rt, imm << 16); break;
    case 0x10:                                                    /* COP0 */
        if (rs == 0) W(rt, cop0_read(rd & 15));
        else if (rs == 4) cop0_write(rd & 15, r[rt]);
        else unimpl(op);
        break;
    case 0x12:                                                    /* COP2 */
        if (op & (1u << 25)) { vu_op(op); break; }
        {
            int e = (op >> 7) & 15;
            switch (rs) {
            case 0: W(rt, (uint32_t)(int32_t)(int16_t)((vb(rd, e) << 8) | vb(rd, (e + 1) & 15))); break;     /* MFC2 */
            case 2: { uint32_t v = rd == 0 ? vco : rd == 1 ? vcc : vce; W(rt, (uint32_t)(int32_t)(int16_t)v); } break;  /* CFC2 */
            case 4: vbw(rd, e, (uint8_t)(r[rt] >> 8)); if (e + 1 < 16) vbw(rd, e + 1, (uint8_t)r[rt]); break;   /* MTC2 */
            case 6: if (rd == 0) vco = (uint16_t)r[rt]; else if (rd == 1) vcc = (uint16_t)r[rt]; else vce = (uint8_t)r[rt]; break;
            default: unimpl(op);
            }
        }
        break;
    case 0x20: W(rt, (uint32_t)(int32_t)(int8_t)dm8(r[rs] + simm)); break;
    case 0x21: W(rt, (uint32_t)(int32_t)(int16_t)dm16(r[rs] + simm)); break;
    case 0x23: W(rt, dm32(r[rs] + simm)); break;
    case 0x24: W(rt, dm8(r[rs] + simm)); break;
    case 0x25: W(rt, dm16(r[rs] + simm)); break;
    case 0x27: W(rt, dm32(r[rs] + simm)); break;                  /* LWU */
    case 0x28: dm8w(r[rs] + simm, (uint8_t)r[rt]); break;
    case 0x29: { uint32_t a = r[rs] + simm; dm8w(a, (uint8_t)(r[rt] >> 8)); dm8w(a + 1, (uint8_t)r[rt]); } break;
    case 0x2B: { uint32_t a = r[rs] + simm; dm8w(a, (uint8_t)(r[rt] >> 24)); dm8w(a + 1, (uint8_t)(r[rt] >> 16)); dm8w(a + 2, (uint8_t)(r[rt] >> 8)); dm8w(a + 3, (uint8_t)r[rt]); } break;
    case 0x32: vu_load(op); break;
    case 0x3A: vu_store(op); break;
    default: unimpl(op); break;
    }
    #undef W
    r[0] = 0;
    return 1;
}

long rsp_run(long cycles) {
    long used = 0;
    while (used < cycles) {
        if (sp_status & ST_HALT) { dma_tick(cycles - used); return cycles; }
        if (!step()) { used++; dma_tick(1); continue; }
        used++; dma_tick(1);
        if (sp_status & ST_SSTEP) { sp_status |= ST_HALT; }
    }
    return used;
}

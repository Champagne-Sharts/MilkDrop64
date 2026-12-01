/* emu: test emulator for MilkDrop64 ROMs.
 * VR4300 interpreter (MIPS II + COP0 + COP1 single, branch-likely), write-back D-cache WITH DATA
 * (missing writebacks show up as corruption, like on hardware), I-cache timing, PI/SI(PIF joybus:
 * pad on port 1, simulated VRU on port 4)/VI/MI/DP. DP chunks run at the time the RDP would
 * fetch them (reference rasterizer), with a throughput estimate. Reports fps, exceptions, FPU
 * traps, odd-FPR usage, RDP timeouts; dumps frames; PC sampling profile.
 * usage: emu rom.z64 [--secs S] [--dump dir] [--dump-every N] [--sound a-b,..] [--pad t:hex,..]
 *        [--novru] [--prof file] [--quiet] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <sys/stat.h>
#include "rdp_ref.h"
#include "rsp.h"
#include "../host/fakevru.h"

#define RAMSZ (8u << 20)
static uint8_t *ram, *rom; static uint32_t romsz;
static uint8_t dmem[4096], imem[4096], pif[64];
static uint32_t gpr[32], hi, lo, pc, npc, cur_pc; static int in_delay, next_delay;
static uint32_t fpr[32], fcr31;
static uint32_t c0_status, c0_cause, c0_epc, c0_badv, c0_compare, c0_taglo;
static uint64_t cycles;
static const double CPU_HZ = 93750000.0;
/* stats */
static long n_fpe, n_oddfpr, n_double, n_exc, n_unaligned_dma, n_badaddr, n_uncached;
static long dmiss, imiss, presents;
static int stop; static char stop_msg[256];
static int quiet;

/* ------------------------------------------------------------------ D-cache with data */
typedef struct { int valid, dirty; uint32_t tag; uint8_t d[16]; } dline_t;
static dline_t dc[512];
static long prof[1 << 18], dprof[1 << 18], iprof[1 << 18];
static uint32_t cur_pc_g; static long n_fpe_nan;
#ifndef DMISS_CYC
#define DMISS_CYC g_dmiss_cyc
#endif
static int last_load_reg = -1;   /* load-use interlock: next instruction reading it stalls a cycle */
static uint32_t ic_tag[512]; static uint8_t ic_valid[512];

static void ram_rd(uint32_t a, uint8_t *b, int n) { for (int i = 0; i < n; i++) b[i] = (a + i < RAMSZ) ? ram[a + i] : 0; }
static void ram_wr(uint32_t a, const uint8_t *b, int n) { for (int i = 0; i < n; i++) if (a + i < RAMSZ) ram[a + i] = b[i]; }
static int g_dmiss_cyc = 52; static int g_dwb_cyc = 0, g_cont_cyc = 0; static long dwb_n;
static uint64_t rdp_busy_until_fwd(void);
static void dc_wb(dline_t *l) { if (l->valid && l->dirty) { ram_wr(l->tag, l->d, 16); l->dirty = 0; cycles += g_dwb_cyc; dwb_n++; } }
static dline_t *dc_get(uint32_t phys) {
    uint32_t line = phys & ~15u; dline_t *l = &dc[(phys >> 4) & 511];
    if (!(l->valid && l->tag == line)) {
        dc_wb(l); l->valid = 1; l->dirty = 0; l->tag = line; ram_rd(line, l->d, 16);
        cycles += DMISS_CYC; if (cycles < rdp_busy_until_fwd()) cycles += g_cont_cyc; dmiss++; { uint32_t o = (cur_pc_g - 0x80000000u) >> 2; if (o < (1u << 18)) dprof[o]++; }
    }
    return l;
}

/* ------------------------------------------------------------------ devices */
static uint32_t dp_start, dp_end, dp_current; static int dp_intr;
typedef struct { uint32_t s, e; int xbus; } chunk_t;
static int dp_xbus;
static double dp_pipe_ctr, dp_tmem_ctr; static uint64_t dp_clock_base;   /* DPC busy counters (RDP cycles) */
static chunk_t dpq[4]; static int dpq_n;
static uint64_t rdp_busy_until, dp_intr_at = ~0ull;
static uint64_t rdp_busy_until_fwd(void) { return rdp_busy_until; }
static uint32_t vi_regs[16], pi_dram, pi_cart, si_dram, si_status; static uint64_t pi_busy_until, si_busy_until;
static uint32_t mi_mode;
static long rdp_cycles_total; static double rdp_busy_frame;

static void rdp_run_pending(void) {
    while (dpq_n && cycles >= rdp_busy_until) {
        chunk_t c = dpq[0];
        memmove(dpq, dpq + 1, sizeof(chunk_t) * (size_t)(--dpq_n));
        rdpref_stats_t before = rdpref_stats;
        uint32_t n = (c.e - c.s) / 4;
        uint32_t *w = malloc(n * 4 + 8);
        for (uint32_t i = 0; i < n; i++) { uint32_t a = c.s + i * 4; const uint8_t *m = c.xbus ? dmem : ram; if (c.xbus) a &= 0xFFF;
            w[i] = ((uint32_t)m[a] << 24) | ((uint32_t)m[(a + 1) & (c.xbus ? 0xFFF : 0xFFFFFF)] << 16) | ((uint32_t)m[(a + 2) & (c.xbus ? 0xFFF : 0xFFFFFF)] << 8) | m[(a + 3) & (c.xbus ? 0xFFF : 0xFFFFFF)]; }
        int done = rdpref_exec(w, (int)n);
        if ((uint32_t)done != n && !quiet) fprintf(stderr, "emu: DP chunk ends mid-command (%d/%u)\n", done, n);
        int syncfull = rdpref_stats.sync_full != before.sync_full;
        free(w);
        /* RDP time in RDP cycles (62.5 MHz), fitted to the console's RDP benchmark (Nov 2026,
           240x180): 32-bit writes ~2.5 cycles/pixel, 16-bit ~1.7; blending adds ~2.2 (32-bit) or ~0.3
           (16-bit) per pixel plus ~36 per span (the framebuffer span is read first); blended
           shaded triangles cost ~420 to set up, unblended ~100 (+16 per span); texture loads
           ~1.45 cycles per texel when the window starts on an even texel, ~3.2 otherwise (+40 per load); texture rectangles ~8 per span. */
        #define D(f) (double)(rdpref_stats.f - before.f)
        double b32 = D(px_blend) - D(px_blend16);
        double rc = D(px32) * 2.5 + D(px16) * 1.7 + b32 * 2.2 + D(px_blend16) * 0.3 + D(fill_px) * 0.6 +
                    D(tris_blend) * 420.0 + (D(tris) - D(tris_blend)) * 100.0 +
                    D(spans_tri_blend) * 36.0 + D(spans_tri) * 16.0 + D(spans_rect_blend) * 36.0 + D(spans_rect) * 8.0 +
                    D(rects) * 30.0 + D(loads) * 40.0 + (D(load_texels) - D(load_texels_aligned)) * 3.2 + D(load_texels_aligned) * 1.45 + D(syncs) * 10.0 + D(cmds) * 2.0;
        #undef D
        #define D2(f) (double)(rdpref_stats.f - before.f)
        uint64_t start = cycles > rdp_busy_until ? cycles : rdp_busy_until;
        rdp_busy_until = start + (uint64_t)(rc * 1.5);
        dp_pipe_ctr += rc; dp_tmem_ctr += D2(loads) * 40.0 + (D2(load_texels) - D2(load_texels_aligned)) * 3.2 + D2(load_texels_aligned) * 1.45;
        rdp_cycles_total += (long)(rc * 1.5);
        dp_current = c.e;
        if (syncfull) dp_intr_at = rdp_busy_until;
    }
}

static uint8_t pad_hi, pad_lo; static uint32_t pad_buttons;
static void joybus(void) {
    int ch = 0, i = 0;
    while (i < 63 && ch < 6) {
        uint8_t b = pif[i];
        if (b == 0xFE) break;
        if (b == 0xFF) { i++; continue; }
        if (b == 0x00) { ch++; i++; continue; }
        int tl = b & 0x3F, rl = pif[i + 1] & 0x3F;
        if (i + 2 + tl + rl > 64) break;
        uint8_t *tx = &pif[i + 2], *rx = &pif[i + 2 + tl];
        int ok = 0;
        if (ch == 0) {
            if (tx[0] == 0x00 || tx[0] == 0xFF) { rx[0] = 0x05; rx[1] = 0x00; rx[2] = 0x02; ok = 1; }
            else if (tx[0] == 0x01) { rx[0] = (uint8_t)(pad_buttons >> 8); rx[1] = (uint8_t)pad_buttons; rx[2] = 0; rx[3] = 0; ok = 1; }
        } else if (ch == 3) {
            ok = fakevru_cmd(tx, tl, rx, rl) == 0;
        }
        if (!ok) pif[i + 1] |= 0x80;
        i += 2 + tl + rl; ch++;
    }
    pif[63] = 0;
    (void)pad_hi; (void)pad_lo;
}

static int dump_every = 0; static const char *dump_dir = 0; static long dumped;
static void dump_frame(uint32_t origin) {
    /* what the VI shows: buffer of VI_WIDTH x (240*Y_SCALE/1024), 16 or 32 bpp, scaled to 320x240 */
    char path[512]; snprintf(path, sizeof path, "%s/e%05ld.ppm", dump_dir, dumped++);
    FILE *f = fopen(path, "wb"); if (!f) return;
    int b16 = (vi_regs[0] & 3) == 2, w = (int)(vi_regs[2] & 0xFFF), h = (int)((vi_regs[13] & 0xFFF) * 240 / 1024);
    if (w <= 0 || w > 640) w = 320;
    if (h <= 0 || h > 480) h = 240;
    fprintf(f, "P6\n320 240\n255\n");
    for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) {
        int sx = x * w / 320, sy = y * h / 240; uint8_t p[3];
        if (b16) { uint32_t a = ((origin & 0xFFFFFF) + (uint32_t)(sy * w + sx) * 2) % RAMSZ; uint32_t v = ((uint32_t)ram[a] << 8) | ram[a + 1];
                   p[0] = (uint8_t)(((v >> 11) & 31) << 3); p[1] = (uint8_t)(((v >> 6) & 31) << 3); p[2] = (uint8_t)(((v >> 1) & 31) << 3); }
        else { uint32_t a = ((origin & 0xFFFFFF) + (uint32_t)(sy * w + sx) * 4) % RAMSZ; p[0] = ram[a]; p[1] = ram[a + 1]; p[2] = ram[a + 2]; }
        fwrite(p, 1, 3, f);
    }
    fclose(f);
}
static double present_t[200000]; static long npres_t; static uint32_t watch_addr; static int present_tag[200000];

/* ------------------------------------------------------------------ DP registers (CPU and RSP COP0 8..15) */
static uint32_t dp_reg_read(int reg) {
    rdp_run_pending();
    switch (reg & 7) {
    case 0: return dp_start; case 1: return dp_end; case 2: return dp_current;
    case 4: return (uint32_t)((cycles * 2 / 3) - dp_clock_base) & 0xFFFFFF;
    case 6: return (uint32_t)dp_pipe_ctr & 0xFFFFFF;
    case 7: return (uint32_t)dp_tmem_ctr & 0xFFFFFF;
    case 3: { uint32_t s = 0x80 | (dp_xbus ? 1u : 0u); if (dpq_n) s |= 0x400 | 0x40 | 0x20; if (cycles < rdp_busy_until) s |= 0x40 | 0x20 | 0x100; return s; }
    }
    return 0;
}
static void dp_reg_write(int reg, uint32_t v) {
    switch (reg & 7) {
    case 0: dp_start = v & 0xFFFFF8; dp_current = dp_start; break;
    case 1: dp_end = v & 0xFFFFF8;
        if (dpq_n < 4) { dpq[dpq_n].s = dp_start; dpq[dpq_n].e = dp_end; dpq[dpq_n].xbus = dp_xbus; dpq_n++; }
        else { stop = 1; snprintf(stop_msg, sizeof stop_msg, "DP queue overflow (START written while pending)"); }
        rdp_run_pending(); break;
    case 3: if (v & 1) dp_xbus = 0; if (v & 2) dp_xbus = 1;
        if (v & 0x40) dp_tmem_ctr = 0; if (v & 0x80) dp_pipe_ctr = 0; if (v & 0x200) dp_clock_base = cycles * 2 / 3; break;
    }
}
/* ------------------------------------------------------------------ RSP glue: runs at 2/3 of the CPU clock */
static uint64_t rsp_t; static int sp_intr; static long rsp_busy_cycles;
static void rsp_catchup(void) {
    uint64_t target = cycles * 2 / 3;
    if (target > rsp_t) {
        long n = (long)(target - rsp_t);
        if (!rsp_halted()) { long before = rsp_stats.instrs; rsp_run(n); rsp_busy_cycles += rsp_stats.instrs - before; }
        else rsp_run(n);
        rsp_t = target;
    }
}
static uint32_t rsp_dp_read(int reg) { return dp_reg_read(reg); }
static void rsp_dp_write(int reg, uint32_t v) { dp_reg_write(reg, v); }
static void rsp_irq(void) { sp_intr = 1; }

static uint32_t io_read(uint32_t a) {
    cycles += 20;
    if (a >= 0x04000000 && a < 0x04100000) rsp_catchup();
    if (a >= 0x04000000 && a < 0x04001000) { uint32_t o = a & 0xFFC; return ((uint32_t)dmem[o] << 24) | (dmem[o + 1] << 16) | (dmem[o + 2] << 8) | dmem[o + 3]; }
    if (a >= 0x04001000 && a < 0x04002000) { uint32_t o = a & 0xFFC; return ((uint32_t)imem[o] << 24) | (imem[o + 1] << 16) | (imem[o + 2] << 8) | imem[o + 3]; }
    if (a >= 0x04040000 && a < 0x04040020) return rsp_reg_read((int)((a >> 2) & 7));
    if (a == 0x04080000) return rsp_pc_read();
    if (a >= 0x04100000 && a < 0x04100020) { rsp_catchup(); return dp_reg_read((int)((a >> 2) & 7)); }
    if (a == 0x04300008) { rdp_run_pending(); if (cycles >= dp_intr_at) { dp_intr = 1; dp_intr_at = ~0ull; } rsp_catchup(); return (dp_intr ? 0x20u : 0u) | (sp_intr ? 1u : 0u); }
    if (a == 0x04300004) return 0x02020102;
    if (a >= 0x04400000 && a < 0x04400038) {
        if ((a & 0x3F) == 0x10) { double per = CPU_HZ / 60.0; return (uint32_t)(fmod((double)cycles, per) / per * 525.0) & ~1u; }
        return vi_regs[(a & 0x3F) >> 2];
    }
    if (a >= 0x04500000 && a < 0x04500018) return 0;
    if (a == 0x04600010) return cycles < pi_busy_until ? 1 : 0;
    if (a >= 0x04700000 && a < 0x04700020) return 0x14;
    if (a == 0x04800018) return (cycles < si_busy_until ? 1 : 0) | si_status;
    if (a >= 0x1FC007C0 && a < 0x1FC00800) { uint32_t o = a - 0x1FC007C0; return ((uint32_t)pif[o] << 24) | (pif[o + 1] << 16) | (pif[o + 2] << 8) | pif[o + 3]; }
    if (a >= 0x10000000 && a < 0x10000000 + romsz) { uint32_t o = a - 0x10000000; return ((uint32_t)rom[o] << 24) | (rom[o + 1] << 16) | (rom[o + 2] << 8) | rom[o + 3]; }
    n_badaddr++;
    return 0;
}
static void io_write(uint32_t a, uint32_t v) {
    cycles += 8;
    if (a >= 0x04000000 && a < 0x04100000) rsp_catchup();
    if (a >= 0x04000000 && a < 0x04001000) { uint32_t o = a & 0xFFC; dmem[o] = v >> 24; dmem[o + 1] = v >> 16; dmem[o + 2] = v >> 8; dmem[o + 3] = v; return; }
    if (a >= 0x04001000 && a < 0x04002000) { uint32_t o = a & 0xFFC; imem[o] = v >> 24; imem[o + 1] = v >> 16; imem[o + 2] = v >> 8; imem[o + 3] = v; return; }
    if (a >= 0x04040000 && a < 0x04040020) {
        int reg = (int)((a >> 2) & 7);
        if (reg == 4) { if (v & 0x08) sp_intr = 0; if (v & 0x10) sp_intr = 1; }
        rsp_reg_write(reg, v); return;
    }
    if (a == 0x04080000) { rsp_pc_write(v); return; }
    if (a >= 0x04100000 && a < 0x04100020) { rsp_catchup(); dp_reg_write((int)((a >> 2) & 7), v); return; }
    if (a == 0x04300000) { if (v & 0x800) dp_intr = 0; mi_mode = v; return; }
    if (a >= 0x04400000 && a < 0x04400038) {
        int r = (a & 0x3F) >> 2; vi_regs[r] = v;
        if (r == 1) {
            presents++;
            if (npres_t < 200000) { if (watch_addr) { uint32_t a = watch_addr & 0xFFFFFF; dline_t *l = &dc[(a >> 4) & 511];
                    uint8_t *b = (l->valid && l->tag == (a & ~15u)) ? l->d + (a & 15) : ram + a;
                    present_tag[npres_t] = (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]; }
                present_t[npres_t++] = (double)cycles / CPU_HZ; }
            if (dump_dir && dump_every && presents % dump_every == 0) dump_frame(v);
        }
        return;
    }
    if (a >= 0x04500000 && a < 0x04500018) return;
    if (a >= 0x04600000 && a < 0x04600014) {
        switch (a & 0x1F) {
        case 0x00: pi_dram = v & 0xFFFFFF; break;
        case 0x04: pi_cart = v; break;
        case 0x0C: { uint32_t len = v + 1, src = pi_cart - 0x10000000;
            if ((pi_dram & 7) || (len & 1)) n_unaligned_dma++;
            for (uint32_t i = 0; i < len; i++) if (pi_dram + i < RAMSZ) ram[pi_dram + i] = (src + i < romsz) ? rom[src + i] : 0;
            pi_busy_until = cycles + 200 + (uint64_t)len * 19; } break;
        case 0x10: break;
        }
        return;
    }
    if (a >= 0x04800000 && a < 0x0480001C) {
        switch (a & 0x1F) {
        case 0x00: si_dram = v & 0xFFFFFF; break;
        case 0x10: memcpy(pif, ram + si_dram, 64); joybus(); si_busy_until = cycles + 30000; si_status = 0x1000; break;
        case 0x04: memcpy(ram + si_dram, pif, 64); si_busy_until = cycles + 3000; si_status = 0x1000; break;
        case 0x18: si_status = 0; break;
        }
        return;
    }
    if (a >= 0x1FC007C0 && a < 0x1FC00800) { uint32_t o = a - 0x1FC007C0; pif[o] = v >> 24; pif[o + 1] = v >> 16; pif[o + 2] = v >> 8; pif[o + 3] = v; return; }
    n_badaddr++;
}

/* ------------------------------------------------------------------ memory access */
static void exception(int code, uint32_t badv);
static int translate(uint32_t va, uint32_t *pa, int *cached) {
    if (va >= 0x80000000u && va < 0xA0000000u) { *pa = va & 0x1FFFFFFF; *cached = 1; return 1; }
    if (va >= 0xA0000000u && va < 0xC0000000u) { *pa = va & 0x1FFFFFFF; *cached = 0; return 1; }
    return 0;
}
static uint32_t mem_r(uint32_t va, int size, int *ok) {
    uint32_t pa; int c;
    *ok = 1;
    if ((size == 4 && (va & 3)) || (size == 2 && (va & 1))) { exception(4, va); *ok = 0; return 0; }
    if (!translate(va, &pa, &c)) { exception(2, va); *ok = 0; return 0; }
    if (pa < RAMSZ) {
        uint8_t b[4];
        if (c) { dline_t *l = dc_get(pa); memcpy(b, l->d + (pa & 15), (size_t)size); }
        else { ram_rd(pa, b, size); cycles += 30; n_uncached++; }
        if (size == 4) return ((uint32_t)b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3];
        if (size == 2) return (uint32_t)((b[0] << 8) | b[1]);
        return b[0];
    }
    uint32_t w = io_read(pa & ~3u);
    if (size == 4) return w;
    if (size == 2) return (w >> (16 - 8 * (pa & 2))) & 0xFFFF;
    return (w >> (24 - 8 * (pa & 3))) & 0xFF;
}
static void mem_w(uint32_t va, uint32_t v, int size) {
    uint32_t pa; int c;
    if ((size == 4 && (va & 3)) || (size == 2 && (va & 1))) { exception(5, va); return; }
    if (!translate(va, &pa, &c)) { exception(3, va); return; }
    if (pa < RAMSZ) {
        uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
        if (size == 2) { b[0] = (uint8_t)(v >> 8); b[1] = (uint8_t)v; }
        if (size == 1) b[0] = (uint8_t)v;
        if (c) { dline_t *l = dc_get(pa); memcpy(l->d + (pa & 15), b, (size_t)size); l->dirty = 1; }
        else { ram_wr(pa, b, size); cycles += 4; n_uncached++; }
        return;
    }
    if (size == 4) io_write(pa, v);
    else if (pa >= 0x1FC007C0 && pa < 0x1FC00800) pif[pa - 0x1FC007C0] = (uint8_t)v;
    else n_badaddr++;
}
static uint32_t fetch(uint32_t va, int *ok) {
    uint32_t pa; int c;
    *ok = 1;
    if (va & 3) { exception(4, va); *ok = 0; return 0; }
    if (!translate(va, &pa, &c)) { exception(2, va); *ok = 0; return 0; }
    if (c) { uint32_t idx = (pa >> 5) & 511, tag = pa & ~31u; if (!ic_valid[idx] || ic_tag[idx] != tag) { ic_valid[idx] = 1; ic_tag[idx] = tag; cycles += 44; imiss++; { uint32_t o = (va - 0x80000000u) >> 2; if (o < (1u << 18)) iprof[o]++; } } }
    else cycles += 30;
    if (pa < RAMSZ) return ((uint32_t)ram[pa] << 24) | (ram[pa + 1] << 16) | (ram[pa + 2] << 8) | ram[pa + 3];
    return io_read(pa);
}
static void cache_op(int op, uint32_t va) {
    uint32_t pa; int c;
    if (!translate(va, &pa, &c)) return;
    int target = op & 3, type = op >> 2;
    if (target == 0) {                 /* I-cache */
        uint32_t idx = (va >> 5) & 511;
        if (type == 0 || type == 2) ic_valid[idx] = 0;
        else if (type == 4 && ic_tag[idx] == (pa & ~31u)) ic_valid[idx] = 0;
        return;
    }
    if (target != 1) return;
    dline_t *l;
    switch (type) {
    case 0: l = &dc[(va >> 4) & 511]; dc_wb(l); l->valid = 0; break;      /* Index_WB_Inv */
    case 2: l = &dc[(va >> 4) & 511]; l->valid = 0; l->dirty = 0; break; /* Index_Store_Tag */
    case 3: dc_get(pa)->dirty = 1; break;                                /* Create_Dirty */
    case 4: l = &dc[(pa >> 4) & 511]; if (l->valid && l->tag == (pa & ~15u)) { l->valid = 0; l->dirty = 0; } break; /* Hit_Inv */
    case 5: l = &dc[(pa >> 4) & 511]; if (l->valid && l->tag == (pa & ~15u)) { dc_wb(l); l->valid = 0; } break;    /* Hit_WB_Inv */
    case 6: l = &dc[(pa >> 4) & 511]; if (l->valid && l->tag == (pa & ~15u)) dc_wb(l); break;                     /* Hit_WB */
    }
}

static void exception(int code, uint32_t badv) {
    if (code != 15) {
        n_exc++;
        if (!stop) { stop = 1; snprintf(stop_msg, sizeof stop_msg, "EXCEPTION code %d at pc %08x badv %08x ra %08x", code, cur_pc, badv, gpr[31]); }
    }
    c0_cause = (uint32_t)(code << 2) | (in_delay ? 0x80000000u : 0);
    c0_epc = in_delay ? cur_pc - 4 : cur_pc;
    if (code >= 1 && code <= 5) c0_badv = badv;
    c0_status |= 2;
    pc = 0x80000180; npc = pc + 4; next_delay = 0;
}

/* ------------------------------------------------------------------ FPU */
static inline float F(int r) { union { uint32_t i; float f; } u; u.i = fpr[r]; return u.f; }
static inline void SF(int r, float f) { union { uint32_t i; float f; } u; u.f = f; fpr[r] = u.i; }
static void fpu_cvt_w(int fd, int fs, int mode) {
    float f = F(fs);
    if (!(f > -2147483648.0f && f < 2147483648.0f)) { n_fpe++; exception(15, 0); return; }
    double r = mode == 0 ? nearbyint(f) : mode == 1 ? trunc(f) : mode == 2 ? ceil(f) : floor(f);
    fpr[fd] = (uint32_t)(int32_t)r;
}
static void cop1(uint32_t in) {
    int fmt = (in >> 21) & 31, ft = (in >> 16) & 31, fs = (in >> 11) & 31, fd = (in >> 6) & 31, fn = in & 63;
    if (fmt == 0) { gpr[ft] = fpr[fs]; return; }                  /* mfc1 */
    if (fmt == 4) { fpr[fs] = gpr[ft]; return; }                  /* mtc1 */
    if (fmt == 2) { gpr[ft] = (fs == 31) ? fcr31 : 0x0B00; return; }   /* cfc1 */
    if (fmt == 6) { if (fs == 31) fcr31 = gpr[ft]; return; }      /* ctc1 */
    if (fmt == 8) {                                               /* bc1 */
        int cond = (fcr31 >> 23) & 1, tf = ft & 1, likely = (ft >> 1) & 1;
        uint32_t target = pc + ((uint32_t)(int32_t)(int16_t)in << 2);
        if (cond == tf) { npc = target; next_delay = 1; }
        else if (likely) { pc = npc; npc = pc + 4; }
        else next_delay = 1;
        return;
    }
    if (fmt == 17) { n_double++; if (!stop) { stop = 1; snprintf(stop_msg, sizeof stop_msg, "double-precision FPU op at %08x", cur_pc); } return; }
    if (fmt == 20) {                                              /* .w source */
        if (fn == 32) { SF(fd, (float)(int32_t)fpr[fs]); cycles += 4; return; }
        n_double++; return;
    }
    if (fmt != 16) { stop = 1; snprintf(stop_msg, sizeof stop_msg, "bad cop1 fmt %d at %08x", fmt, cur_pc); return; }
    int arith = !(fn >= 12 && fn <= 15) && fn != 36;
    if (((fs | fd) & 1) || (((fn < 4) || (fn >= 48)) && (ft & 1))) { if (arith || 1) n_oddfpr++; }
    if (fn <= 7 && fn != 6) {   /* VR4300: a NaN or denormal operand raises Unimplemented Operation */
        float a = F(fs), b = F(ft); int two = fn <= 3;
        if (isnan(a) || (a != 0 && fabsf(a) < 1.17549435e-38f) || (two && (isnan(b) || (b != 0 && fabsf(b) < 1.17549435e-38f)))) {
            n_fpe++; n_fpe_nan++; exception(15, 0); return;
        }
    }
    switch (fn) {
    case 0: SF(fd, F(fs) + F(ft)); cycles += 2; break;
    case 1: SF(fd, F(fs) - F(ft)); cycles += 2; break;
    case 2: SF(fd, F(fs) * F(ft)); cycles += 4; break;
    case 3: SF(fd, F(ft) == 0.0f ? (F(fs) == 0 ? NAN : (signbit(F(fs)) ^ signbit(F(ft)) ? -INFINITY : INFINITY)) : F(fs) / F(ft)); cycles += 28; break;
    case 4: SF(fd, sqrtf(F(fs))); cycles += 28; break;
    case 5: SF(fd, fabsf(F(fs))); break;
    case 6: fpr[fd] = fpr[fs]; break;
    case 7: SF(fd, -F(fs)); break;
    case 12: fpu_cvt_w(fd, fs, 0); cycles += 4; break;
    case 13: fpu_cvt_w(fd, fs, 1); cycles += 4; break;
    case 14: fpu_cvt_w(fd, fs, 2); cycles += 4; break;
    case 15: fpu_cvt_w(fd, fs, 3); cycles += 4; break;
    case 33: n_double++; break;
    case 36: fpu_cvt_w(fd, fs, 0); cycles += 4; break;
    default:
        if (fn >= 48) {
            float a = F(fs), b = F(ft); int un = isnan(a) || isnan(b), c = 0;
            int cc = fn & 15;
            if ((cc & 1) && un) c = 1;
            if ((cc & 2) && !un && a == b) c = 1;
            if ((cc & 4) && !un && a < b) c = 1;
            if (c) fcr31 |= 1u << 23; else fcr31 &= ~(1u << 23);
        } else { stop = 1; snprintf(stop_msg, sizeof stop_msg, "bad cop1 fn %d at %08x", fn, cur_pc); }
    }
}

/* ------------------------------------------------------------------ CPU */
static void step(void) {
    int ok;
    cur_pc = pc; cur_pc_g = pc; in_delay = next_delay; next_delay = 0;
    uint32_t in = fetch(pc, &ok);
    if (!ok) return;
    pc = npc; npc = pc + 4;
    cycles += 1;
    uint32_t op = in >> 26, rs = (in >> 21) & 31, rt = (in >> 16) & 31, rd = (in >> 11) & 31, sa = (in >> 6) & 31, fn = in & 63;
    if (last_load_reg >= 0) {
        int u = last_load_reg;
        if (u < 32 ? (u != 0 && (u == (int)rs || u == (int)rt)) : (op == 0x11 && ((int)rt + 32 == u || (int)rd + 32 == u))) cycles += 1;
        last_load_reg = -1;
    }
    if (op >= 0x20 && op <= 0x27) last_load_reg = (int)rt;
    else if (op == 0x31) last_load_reg = (int)rt + 32;
    int32_t imm = (int16_t)in; uint32_t uimm = in & 0xFFFF;
    uint32_t a, v;
    #define BR(cond, likely) do { if (cond) { npc = pc + ((uint32_t)imm << 2); next_delay = 1; } else if (likely) { pc = npc; npc = pc + 4; } else next_delay = 1; } while (0)
    switch (op) {
    case 0:
        switch (fn) {
        case 0: gpr[rd] = gpr[rt] << sa; break;
        case 2: gpr[rd] = gpr[rt] >> sa; break;
        case 3: gpr[rd] = (uint32_t)((int32_t)gpr[rt] >> sa); break;
        case 4: gpr[rd] = gpr[rt] << (gpr[rs] & 31); break;
        case 6: gpr[rd] = gpr[rt] >> (gpr[rs] & 31); break;
        case 7: gpr[rd] = (uint32_t)((int32_t)gpr[rt] >> (gpr[rs] & 31)); break;
        case 8: npc = gpr[rs]; next_delay = 1; break;
        case 9: v = gpr[rs]; gpr[rd] = pc + 4; npc = v; next_delay = 1; break;
        case 12: stop = 1; snprintf(stop_msg, sizeof stop_msg, "syscall at %08x", cur_pc); break;
        case 13: stop = 1; snprintf(stop_msg, sizeof stop_msg, "break at %08x", cur_pc); break;
        case 15: break;  /* sync */
        case 16: gpr[rd] = hi; break; case 17: hi = gpr[rs]; break;
        case 18: gpr[rd] = lo; break; case 19: lo = gpr[rs]; break;
        case 24: { int64_t r = (int64_t)(int32_t)gpr[rs] * (int32_t)gpr[rt]; lo = (uint32_t)r; hi = (uint32_t)(r >> 32); cycles += 4; } break;
        case 25: { uint64_t r = (uint64_t)gpr[rs] * gpr[rt]; lo = (uint32_t)r; hi = (uint32_t)(r >> 32); cycles += 4; } break;
        case 26: if (gpr[rt]) { if (!((int32_t)gpr[rs] == INT32_MIN && (int32_t)gpr[rt] == -1)) { lo = (uint32_t)((int32_t)gpr[rs] / (int32_t)gpr[rt]); hi = (uint32_t)((int32_t)gpr[rs] % (int32_t)gpr[rt]); } } cycles += 36; break;
        case 27: if (gpr[rt]) { lo = gpr[rs] / gpr[rt]; hi = gpr[rs] % gpr[rt]; } cycles += 36; break;
        case 32: case 33: gpr[rd] = gpr[rs] + gpr[rt]; break;
        case 34: case 35: gpr[rd] = gpr[rs] - gpr[rt]; break;
        case 36: gpr[rd] = gpr[rs] & gpr[rt]; break;
        case 37: gpr[rd] = gpr[rs] | gpr[rt]; break;
        case 38: gpr[rd] = gpr[rs] ^ gpr[rt]; break;
        case 39: gpr[rd] = ~(gpr[rs] | gpr[rt]); break;
        case 42: gpr[rd] = (int32_t)gpr[rs] < (int32_t)gpr[rt]; break;
        case 43: gpr[rd] = gpr[rs] < gpr[rt]; break;
        case 52: if (gpr[rs] == gpr[rt]) exception(13, 0); break;  /* teq */
        default: stop = 1; snprintf(stop_msg, sizeof stop_msg, "unknown SPECIAL fn %d at %08x", fn, cur_pc);
        }
        break;
    case 1:
        switch (rt) {
        case 0: BR((int32_t)gpr[rs] < 0, 0); break;
        case 1: BR((int32_t)gpr[rs] >= 0, 0); break;
        case 2: BR((int32_t)gpr[rs] < 0, 1); break;
        case 3: BR((int32_t)gpr[rs] >= 0, 1); break;
        case 16: v = (int32_t)gpr[rs] < 0; gpr[31] = pc + 4; BR(v, 0); break;
        case 17: v = (int32_t)gpr[rs] >= 0; gpr[31] = pc + 4; BR(v, 0); break;
        default: stop = 1; snprintf(stop_msg, sizeof stop_msg, "unknown REGIMM %d at %08x", rt, cur_pc);
        }
        break;
    case 2: npc = (pc & 0xF0000000u) | ((in & 0x3FFFFFF) << 2); next_delay = 1; break;
    case 3: gpr[31] = pc + 4; npc = (pc & 0xF0000000u) | ((in & 0x3FFFFFF) << 2); next_delay = 1; break;
    case 4: BR(gpr[rs] == gpr[rt], 0); break;
    case 5: BR(gpr[rs] != gpr[rt], 0); break;
    case 6: BR((int32_t)gpr[rs] <= 0, 0); break;
    case 7: BR((int32_t)gpr[rs] > 0, 0); break;
    case 8: case 9: gpr[rt] = gpr[rs] + (uint32_t)imm; break;
    case 10: gpr[rt] = (int32_t)gpr[rs] < imm; break;
    case 11: gpr[rt] = gpr[rs] < (uint32_t)imm; break;
    case 12: gpr[rt] = gpr[rs] & uimm; break;
    case 13: gpr[rt] = gpr[rs] | uimm; break;
    case 14: gpr[rt] = gpr[rs] ^ uimm; break;
    case 15: gpr[rt] = uimm << 16; break;
    case 16:
        if (rs == 0) { /* mfc0 */
            switch (rd) { case 9: v = (uint32_t)(cycles / 2); break; case 12: v = c0_status; break; case 13: v = c0_cause; break;
                          case 14: v = c0_epc; break; case 8: v = c0_badv; break; case 11: v = c0_compare; break; case 15: v = 0x0B22; break; default: v = 0; }
            gpr[rt] = v;
        } else if (rs == 4) { /* mtc0 */
            switch (rd) { case 12: c0_status = gpr[rt]; if (c0_status & 0x04000000) { stop = 1; snprintf(stop_msg, sizeof stop_msg, "FR=1 set"); } break;
                          case 13: break; case 14: c0_epc = gpr[rt]; break; case 11: c0_compare = gpr[rt]; break; case 28: c0_taglo = gpr[rt]; break; default: break; }
        } else if (rs == 16 && fn == 24) { pc = c0_epc; npc = pc + 4; c0_status &= ~2u; }   /* eret */
        else if (rs == 16) { /* tlb ops: ignore */ }
        break;
    case 17: cop1(in); break;
    case 20: BR(gpr[rs] == gpr[rt], 1); break;
    case 21: BR(gpr[rs] != gpr[rt], 1); break;
    case 22: BR((int32_t)gpr[rs] <= 0, 1); break;
    case 23: BR((int32_t)gpr[rs] > 0, 1); break;
    case 32: a = gpr[rs] + (uint32_t)imm; v = mem_r(a, 1, &ok); if (ok && rt) gpr[rt] = (uint32_t)(int8_t)v; break;
    case 33: a = gpr[rs] + (uint32_t)imm; v = mem_r(a, 2, &ok); if (ok && rt) gpr[rt] = (uint32_t)(int16_t)v; break;
    case 34: case 38: { /* lwl / lwr */
        a = gpr[rs] + (uint32_t)imm; uint32_t al = a & ~3u; v = mem_r(al, 4, &ok); if (!ok) break;
        int sh = (int)(a & 3);
        if (op == 34) { uint32_t m = sh ? (0xFFFFFFFFu >> (32 - 8 * sh)) : 0; gpr[rt] = (v << (8 * sh)) | (gpr[rt] & m); }
        else { int s2 = 3 - sh; uint32_t m = s2 ? (0xFFFFFFFFu << (32 - 8 * s2)) : 0; gpr[rt] = (v >> (8 * s2)) | (gpr[rt] & m); }
    } break;
    case 35: a = gpr[rs] + (uint32_t)imm; v = mem_r(a, 4, &ok); if (ok && rt) gpr[rt] = v; break;
    case 36: a = gpr[rs] + (uint32_t)imm; v = mem_r(a, 1, &ok); if (ok && rt) gpr[rt] = v; break;
    case 37: a = gpr[rs] + (uint32_t)imm; v = mem_r(a, 2, &ok); if (ok && rt) gpr[rt] = v; break;
    case 40: mem_w(gpr[rs] + (uint32_t)imm, gpr[rt], 1); break;
    case 41: mem_w(gpr[rs] + (uint32_t)imm, gpr[rt], 2); break;
    case 42: case 46: { /* swl / swr */
        a = gpr[rs] + (uint32_t)imm; uint32_t al = a & ~3u; v = mem_r(al, 4, &ok); if (!ok) break;
        int sh = (int)(a & 3);
        if (op == 42) { uint32_t m = sh ? (0xFFFFFFFFu << (32 - 8 * sh)) : 0; v = (v & m) | (gpr[rt] >> (8 * sh)); }
        else { int s2 = 3 - sh; uint32_t m = s2 ? (0xFFFFFFFFu >> (32 - 8 * s2)) : 0; v = (v & m) | (gpr[rt] << (8 * s2)); }
        mem_w(al, v, 4);
    } break;
    case 43: mem_w(gpr[rs] + (uint32_t)imm, gpr[rt], 4); break;
    case 47: cache_op((int)rt, gpr[rs] + (uint32_t)imm); break;
    case 49: a = gpr[rs] + (uint32_t)imm; v = mem_r(a, 4, &ok); if (ok) fpr[rt] = v; break;          /* lwc1 */
    case 53: a = gpr[rs] + (uint32_t)imm; v = mem_r(a, 4, &ok); if (ok) { fpr[rt | 1] = v; v = mem_r(a + 4, 4, &ok); fpr[rt & ~1u] = v; } break;  /* ldc1, FR=0 */
    case 57: mem_w(gpr[rs] + (uint32_t)imm, fpr[rt], 4); break;                                      /* swc1 */
    case 61: a = gpr[rs] + (uint32_t)imm; mem_w(a, fpr[rt | 1], 4); mem_w(a + 4, fpr[rt & ~1u], 4); break;  /* sdc1 */
    default: stop = 1; snprintf(stop_msg, sizeof stop_msg, "unknown opcode %d at %08x (%08x)", op, cur_pc, in);
    }
    gpr[0] = 0;
}

/* ------------------------------------------------------------------ main */
static double snd[64][2]; static int nsnd;
static int sound_at(double t) { for (int i = 0; i < nsnd; i++) if (t >= snd[i][0] && t < snd[i][1]) return 1; return 0; }
static double padev[256][2]; static int npad;


static uint32_t peek_addr, peek_len;
int main(int argc, char **argv) {
    if (getenv("DMISS")) g_dmiss_cyc = atoi(getenv("DMISS")); if (getenv("DWB")) g_dwb_cyc = atoi(getenv("DWB")); if (getenv("CONT")) g_cont_cyc = atoi(getenv("CONT"));
    if (argc < 2) { fprintf(stderr, "usage: emu rom.z64 [opts]\n"); return 1; }
    double secs = 10; const char *profp = 0; int elfboot = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--secs")) secs = atof(argv[++i]);
        else if (!strcmp(argv[i], "--dump")) dump_dir = argv[++i];
        else if (!strcmp(argv[i], "--dump-every")) dump_every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--prof")) profp = argv[++i];
        else if (!strcmp(argv[i], "--quiet")) quiet = 1;
        else if (!strcmp(argv[i], "--elfboot")) elfboot = 1;
        else if (!strcmp(argv[i], "--peek")) { peek_addr = (uint32_t)strtoul(argv[++i], 0, 16); peek_len = (uint32_t)strtoul(argv[++i], 0, 0); }
        else if (!strcmp(argv[i], "--watch")) watch_addr = (uint32_t)strtoul(argv[++i], 0, 16);
        else if (!strcmp(argv[i], "--novru")) fakevru_present = 0;
        else if (!strcmp(argv[i], "--sound")) { char *s = argv[++i]; while (*s && nsnd < 64) { snd[nsnd][0] = strtod(s, &s); if (*s == '-') s++; snd[nsnd][1] = strtod(s, &s); nsnd++; if (*s == ',') s++; else break; } }
        else if (!strcmp(argv[i], "--pad")) { char *s = argv[++i]; while (*s && npad < 256) { padev[npad][0] = strtod(s, &s); if (*s == ':') s++; padev[npad][1] = (double)strtol(s, &s, 16); npad++; if (*s == ',') s++; else break; } }
    }
    if (dump_dir) mkdir(dump_dir, 0755);
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); romsz = (uint32_t)ftell(f); fseek(f, 0, SEEK_SET);
    rom = malloc(romsz); if (fread(rom, 1, romsz, f) != romsz) return 1; fclose(f);
    if (!(rom[0] == 0x80 && rom[1] == 0x37)) { fprintf(stderr, "not a .z64\n"); return 1; }
    ram = calloc(1, RAMSZ);
    if (getenv("GARBAGE")) { srand(atoi(getenv("GARBAGE"))); for (uint32_t i = 0; i < RAMSZ; i++) ram[i] = (uint8_t)rand(); }
    rdpref_init(ram, RAMSZ);
    fakevru_init(sound_at);
    memcpy(dmem, rom, 4096);                      /* PIF: ROM 0..0xFFF -> DMEM */
    gpr[29] = 0xA4001FF0; gpr[22] = 0x3F; gpr[20] = 1;
    pc = 0xA4000040; npc = pc + 4;
    c0_status = 0x34000000;
    if (elfboot) {   /* like libdragon IPL3 stage 2: first ELF at a 256-byte boundary from 0x1000 */
        uint32_t off = 0;
        for (uint32_t o = 0x1000; o + 52 < romsz; o += 256) if (!memcmp(rom + o, "\x7f" "ELF", 4)) { off = o; break; }
        if (!off) { fprintf(stderr, "elfboot: no ELF\n"); return 1; }
        #define R32(x) (((uint32_t)rom[x] << 24) | ((uint32_t)rom[(x) + 1] << 16) | ((uint32_t)rom[(x) + 2] << 8) | rom[(x) + 3])
        #define R16(x) (((uint32_t)rom[x] << 8) | rom[(x) + 1])
        uint32_t entry = R32(off + 24), phoff = R32(off + 28), phn = R16(off + 44), phs = R16(off + 42);
        for (uint32_t k = 0; k < phn; k++) {
            uint32_t ph = off + phoff + k * phs;
            if (R32(ph) != 1) continue;
            uint32_t po = R32(ph + 4), va = R32(ph + 8), fsz = R32(ph + 16), msz = R32(ph + 20);
            for (uint32_t i = 0; i < msz; i++) ram[(va & 0x1FFFFFFF) + i] = i < fsz ? rom[off + po + i] : 0;
            printf("elfboot: ELF @0x%x segment %08x filesz %u memsz %u\n", off, va, fsz, msz);
        }
        pc = entry; npc = pc + 4; gpr[29] = 0x803FFFF0;
    }
    { rsp_host_t h = { dmem, imem, ram, RAMSZ, rsp_dp_read, rsp_dp_write, rsp_irq }; rsp_init(&h); }
    uint64_t end = (uint64_t)(secs * CPU_HZ);
    uint64_t next_slow = 0;
    while (cycles < end && !stop) {
        step();
        if (!rsp_halted() || (cycles & 255) < 8) rsp_catchup();
        if (cycles >= next_slow) {
            next_slow = cycles + 20000;
            double t = (double)cycles / CPU_HZ;
            fakevru_time(t);
            pad_buttons = 0;
            for (int k = 0; k < npad; k++) if (t >= padev[k][0] && t < padev[k][0] + 0.1) pad_buttons = (uint32_t)padev[k][1];
            rdp_run_pending();
            if (cycles >= dp_intr_at) { dp_intr = 1; dp_intr_at = ~0ull; }
        }
        if (profp && (cycles & 1023) < 2) { uint32_t o = (cur_pc - 0x80000000u) >> 2; if (o < (1u << 18)) prof[o]++; }
    }
    double t = (double)cycles / CPU_HZ;
    /* fps from presents after boot (skip first second) */
    long nfr = 0; double t0 = -1, t1 = 0;
    for (long i = 0; i < npres_t; i++) if (present_t[i] > 2.0) { if (t0 < 0) t0 = present_t[i]; t1 = present_t[i]; nfr++; }
    double fps = (nfr > 1) ? (double)(nfr - 1) / (t1 - t0) : 0;
    printf("emu: %.1f s emulated, %ld presents, fps %.1f\n", t, presents, fps);
    printf("emu: fpu nan/denorm traps %ld\n", n_fpe_nan); printf("emu: exceptions %ld, fpu traps %ld, odd-FPR ops %ld, double ops %ld, bad addr %ld, unaligned DMA %ld\n",
           n_exc, n_fpe, n_oddfpr, n_double, n_badaddr, n_unaligned_dma);
    printf("emu: dcache misses %ld, icache misses %ld, uncached %ld, RDP busy %.0f%%\n", dmiss, imiss, n_uncached, 100.0 * rdp_cycles_total / (double)cycles);
    printf("emu: rdp tris %ld rects %ld errors %ld unknown %ld tmem_overflow %ld bad_writes %ld\n", rdpref_stats.tris, rdpref_stats.rects,
           rdpref_stats.errors, rdpref_stats.unknown, rdpref_stats.tmem_overflow, rdpref_stats.bad_writes);
    { double pf = presents ? (double)presents : 1; rdpref_stats_t *q = &rdpref_stats;
      printf("emu: rdp per frame: cmds %.0f tris %.0f rects %.0f spans %.0f px %.0f (tex %.0f blend %.0f 32b %.0f 16b %.0f fill %.0f) loads %.0f rows %.0f texels %.0f syncs %.0f\n",
             q->cmds / pf, q->tris / pf, q->rects / pf, q->spans / pf, q->pixels / pf, q->px_tex / pf, q->px_blend / pf, q->px32 / pf, q->px16 / pf, q->fill_px / pf,
             q->loads / pf, q->load_rows / pf, q->load_texels / pf, q->syncs / pf); }
    if (rsp_stats.instrs || rsp_stats.dma_bytes)
        printf("emu: rsp instrs %ld (vector %ld), busy %.1f%%, dma %ld bytes, breaks %ld, unimplemented %ld (last %08x @%03x), bad dma %ld\n",
               rsp_stats.instrs, rsp_stats.vector_instrs, 100.0 * rsp_busy_cycles / (cycles * 2.0 / 3.0 + 1), rsp_stats.dma_bytes, rsp_stats.breaks,
               rsp_stats.unimpl, rsp_stats.last_unimpl_op, rsp_stats.last_unimpl_pc, rsp_stats.bad_dma);
    {   /* what the TV shows: an origin write is latched at the next vertical blank */
        double per = 1.0 / 60.0, ph = 0.0;   /* origin picked up at the field start */ long hist[6] = {0}; long shown = 0; long prevv = -1;
        for (long i = 0; i < npres_t; i++) {
            if (present_t[i] < 2.0) continue;
            long v = (long)ceil((present_t[i] - ph) / per);          /* index of the latching blank */
            if (i + 1 < npres_t) { long v2 = (long)ceil((present_t[i + 1] - ph) / per); long d = v2 - v; if (d < 0) d = 0; if (d > 5) d = 5; hist[d]++; }
            if (v != prevv) shown++;
            prevv = v;
        }
        printf("emu: shown-for fields: 0:%ld 1:%ld 2:%ld 3:%ld 4:%ld 5+:%ld  (displayed %.1f fps)\n", hist[0], hist[1], hist[2], hist[3], hist[4], hist[5],
               shown / (t - 2.0));
    }
    if (watch_addr) {
        static double tsum[4096], worst[4096]; static long cnt[4096];
        for (long i = 1; i < npres_t; i++) { if (present_t[i] < 2.0) continue; int tg = (present_tag[i] & 0x7FF) | ((present_tag[i] >> 5) & 0x800); double d = present_t[i] - present_t[i - 1];
            tsum[tg] += d; cnt[tg]++; if (d > worst[tg]) worst[tg] = d; }
        long tot = 0; for (int k = 0; k < 4096; k++) tot += cnt[k]; printf("emu: watch tagged %ld of %ld presents\n", tot, npres_t);
        for (int k = 0; k < 4096; k++) if (cnt[k] > 3) printf("emu: preset %4d%s fps %5.1f  worst frame %5.1f ms  (%ld frames)\n", k & 0x7FF, k & 0x800 ? "+blend" : "      ", cnt[k] / tsum[k], worst[k] * 1000, cnt[k]);
    }
    if (peek_len) { for (uint32_t i = 0; i < peek_len; i++) { if (i % 16 == 0) printf("\npeek %06x:", (peek_addr & 0xFFFFFF) + i); printf(" %02x", ram[((peek_addr & 0xFFFFFF) + i) % RAMSZ]); } printf("\n"); }
    if (stop) printf("emu: STOPPED: %s\n", stop_msg);
    if (profp) {
        FILE *pf = fopen(profp, "w");
        for (uint32_t i = 0; i < (1u << 18); i++) if (prof[i]) fprintf(pf, "%08x %ld\n", 0x80000000u + i * 4, prof[i]);
        fclose(pf);
        char p2[512]; snprintf(p2, sizeof p2, "%s.d", profp); pf = fopen(p2, "w");
        for (uint32_t i = 0; i < (1u << 18); i++) if (dprof[i]) fprintf(pf, "%08x %ld\n", 0x80000000u + i * 4, dprof[i]);
        fclose(pf);
        snprintf(p2, sizeof p2, "%s.i", profp); pf = fopen(p2, "w");
        for (uint32_t i = 0; i < (1u << 18); i++) if (iprof[i]) fprintf(pf, "%08x %ld\n", 0x80000000u + i * 4, iprof[i]);
        fclose(pf);
    }
    return stop ? 2 : 0;
}

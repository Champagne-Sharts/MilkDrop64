/* rsptest: runs the RSP self-test microcode on the RSP interpreter alone, through the same
   plat_rsp_* path the ROM uses, and prints which parts pass. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "rsp.h"
#include "../src/plat.h"
#include "../src/rsp_selftest.h"

static uint8_t dmem[4096], imem[4096], *rdram;
static int ready;
u8 *plat_rsp_buf(u32 *phys) { *phys = 0x340000; return rdram + 0x340000; }
void plat_cache_writeback(const void *p, u32 len) { (void)p; (void)len; }
void plat_cache_invalidate(void *p, u32 len) { (void)p; (void)len; }
int plat_rsp_run(const u32 *text, u32 tlen, const u32 *data, u32 dlen, u32 timeout) {
    if (!ready) { rsp_host_t h = { dmem, imem, rdram, 8u << 20, 0, 0, 0 }; rsp_init(&h); ready = 1; }
    rsp_reg_write(4, 0x2);
    for (u32 i = 0; i < tlen; i += 4) { u32 w = text[i / 4]; imem[i] = w >> 24; imem[i + 1] = w >> 16; imem[i + 2] = w >> 8; imem[i + 3] = w; }
    for (u32 i = 0; i < dlen; i += 4) { u32 w = data[i / 4]; dmem[i] = w >> 24; dmem[i + 1] = w >> 16; dmem[i + 2] = w >> 8; dmem[i + 3] = w; }
    rsp_pc_write(0);
    rsp_reg_write(4, 0x1 | 0x4 | 0x8 | 0x20 | 0x80);
    long budget = (long)timeout * 4 / 3, used = 0;
    while (!rsp_halted() && used < budget) used += rsp_run(1);
    printf("rsptest: microcode ran %ld RSP cycles (%.1f us)\n", used, used / 62.5);
    return rsp_halted() ? 0 : 1;
}

int main(void) {
    rdram = calloc(1, 8 << 20);
    u32 fail = rsp_selftest_run();
    printf("rsptest: %ld instrs (%ld vector), dma %ld bytes, unimplemented %ld, bad dma %ld\n",
           rsp_stats.instrs, rsp_stats.vector_instrs, rsp_stats.dma_bytes, rsp_stats.unimpl, rsp_stats.bad_dma);
    for (int t = 0; t < RSPST_NTESTS; t++) printf("  T%-2d %-12s %s\n", t, rsp_selftest_names[t], (fail >> t) & 1 ? "FAIL" : "ok");
    if (fail & 0x80000000u) printf("  TIMEOUT\n");
    return fail ? 1 : 0;
}

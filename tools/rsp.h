/* rsp: Reality Signal Processor interpreter for the MilkDrop64 test tools.
 * Scalar unit (MIPS subset), COP0 (SP + DP registers), vector unit (COP2) with accumulator and
 * flags, DMA between RDRAM and DMEM/IMEM. Timing: 1 instruction per RSP cycle (62.5 MHz), DMA
 * completes after a modelled transfer time (data lands at completion, like hardware). */
#ifndef MD64_RSP_H
#define MD64_RSP_H
#include <stdint.h>

typedef struct {
    /* memory (owned by the caller) */
    uint8_t *dmem, *imem;        /* 4 KB each */
    uint8_t *rdram; uint32_t rdram_size;
    /* hooks: DP registers seen by RSP COP0 regs 8..15, and the SP interrupt line */
    uint32_t (*dp_read)(int reg);
    void (*dp_write)(int reg, uint32_t v);
    void (*sp_interrupt)(void);
} rsp_host_t;

void rsp_init(const rsp_host_t *h);
void rsp_reset(void);
/* CPU-side registers: 0x04040000 + 4*reg (reg 0..7), and the PC (0x04080000) */
uint32_t rsp_reg_read(int reg);
void rsp_reg_write(int reg, uint32_t v);
uint32_t rsp_pc_read(void);
void rsp_pc_write(uint32_t v);
/* run until halted or `cycles` RSP cycles have elapsed; returns cycles used */
long rsp_run(long cycles);
int rsp_halted(void);

typedef struct {
    long instrs, vector_instrs, dma_bytes, breaks;
    long unimpl;                  /* unimplemented opcodes executed (bug in microcode or emulator) */
    uint32_t last_unimpl_pc, last_unimpl_op;
    long bad_dma;                 /* misaligned / out-of-range DMA */
} rsp_stats_t;
extern rsp_stats_t rsp_stats;

/* direct state access for tests */
uint16_t rsp_vreg(int r, int lane);
uint32_t rsp_gpr(int r);
#endif

/* MilkDrop64 entry point (loaded at 0x80000400 by the IPL3 / boot stub) */
    .set noreorder
    .set mips3
    .section .text.entry, "ax"
    .global _start
_start:
    lui     $t0, 0x2000             /* Status: CU1, FR=0, BEV=0, interrupts off */
    mtc0    $t0, $12
    nop
    lui     $t0, 0x0100             /* FCSR: flush denormals to zero, no traps */
    ctc1    $t0, $31
    lui     $t0, 0xBFC0             /* tell the PIF boot is done (else it resets after ~5 s) */
    li      $t1, 8
    sw      $t1, 0x7FC($t0)
    lui     $sp, 0x803F             /* stack at the top of the first 4 MB */
    ori     $sp, $sp, 0xFFF0
    la      $t0, __bss_start        /* clear BSS */
    la      $t1, __bss_end
1:  beq     $t0, $t1, 2f
    nop
    sw      $zero, 0($t0)
    b       1b
    addiu   $t0, $t0, 4
2:
    lui     $t0, 0x8000             /* write back + invalidate the whole D-cache */
    ori     $t1, $t0, 0x2000
3:  cache   0x01, 0($t0)
    addiu   $t0, $t0, 16
    bne     $t0, $t1, 3b
    nop
    jal     main
    nop
4:  b       4b
    nop

/* ---------------------------------------------------------------- exceptions */
    .global exc_stub, exc_stub_end
exc_stub:                           /* copied to 0x80000000/080/100/180 */
    lui     $k0, %hi(exc_entry)
    addiu   $k0, $k0, %lo(exc_entry)
    jr      $k0
    nop
exc_stub_end:

    .global exc_entry
exc_entry:
    mfc0    $k0, $13                /* Cause */
    nop
    andi    $k0, $k0, 0x7C
    li      $k1, (15 << 2)          /* FPE: clear cause bits, skip the instruction */
    bne     $k0, $k1, 5f
    nop
    cfc1    $k0, $31
    li      $k1, 0xFFFC0FFF
    and     $k0, $k0, $k1
    ctc1    $k0, $31
    mfc0    $k0, $14                /* EPC */
    mfc0    $k1, $13
    nop
    bltz    $k1, 6f                 /* BD set: faulting insn in a delay slot -> skip branch+slot */
    addiu   $k0, $k0, 4
    b       7f
    nop
6:  addiu   $k0, $k0, 4
7:  mtc0    $k0, $14
    nop
    nop
    eret
5:  /* fatal: hand over to C with a fresh stack */
    lui     $sp, 0x803F
    ori     $sp, $sp, 0xFF00
    mfc0    $a0, $13
    mfc0    $a1, $14
    mfc0    $a2, $8
    move    $a3, $ra
    la      $k0, crash_handler
    jr      $k0
    nop

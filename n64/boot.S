/* Emulator-only boot stub (ROM 0x40, runs from DMEM 0xA4000040). Real consoles need a
   CIC-signed IPL3 instead: see tools/patch_ipl3.py. Params at ROM 0xFF0: src, len. */
    .set noreorder
    .set mips3
    .text
    .global boot
boot:
    mtc0    $zero, $28              /* TagLo */
    mtc0    $zero, $29              /* TagHi */
    lui     $t0, 0x8000
    ori     $t1, $t0, 0x4000        /* I-cache 16 KB, 32 B lines */
1:  cache   0x08, 0($t0)            /* Index_Store_Tag_I */
    addiu   $t0, $t0, 32
    bne     $t0, $t1, 1b
    nop
    lui     $t0, 0x8000
    ori     $t1, $t0, 0x2000        /* D-cache 8 KB, 16 B lines */
2:  cache   0x09, 0($t0)            /* Index_Store_Tag_D */
    addiu   $t0, $t0, 16
    bne     $t0, $t1, 2b
    nop
    lui     $t2, 0xA400
    lw      $t3, 0xFF0($t2)         /* ROM source offset */
    lw      $t4, 0xFF4($t2)         /* length */
    lui     $t5, 0xA460             /* PI */
    li      $t6, 0x400
    sw      $t6, 0x00($t5)          /* DRAM addr */
    lui     $t6, 0x1000
    addu    $t6, $t6, $t3
    sw      $t6, 0x04($t5)          /* cart addr */
    addiu   $t4, $t4, -1
    sw      $t4, 0x0C($t5)          /* WR_LEN: cart -> RAM */
3:  lw      $t6, 0x10($t5)
    andi    $t6, $t6, 3
    bnez    $t6, 3b
    nop
    lui     $t0, 0x8000
    ori     $t0, $t0, 0x0400
    jr      $t0
    nop

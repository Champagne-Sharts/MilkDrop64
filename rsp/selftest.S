; MilkDrop64 RSP self-test microcode.
; The CPU puts two RDRAM addresses at DMEM 0x000 (input, 256 bytes) and 0x004 (output, 512 bytes),
; starts the RSP at 0 and waits for BREAK. Each block below exercises one part of the RSP; the CPU
; checks the results (src/rsp_selftest.c) and reports which parts disagree.
.data
.org 0
dram_in:  .word 0
dram_out: .word 0

.text
start:
    ; ---- DMA 256 bytes in: RDRAM -> DMEM 0x100
    lw      $t0, 0($zero)
    li      $t1, 0x100
    mtc0    $t1, $c0                ; SP_MEM_ADDR
    mtc0    $t0, $c1                ; SP_DRAM_ADDR
    li      $t2, 255
    mtc0    $t2, $c2                ; SP_RD_LEN: starts the transfer
wait_in:
    mfc0    $t3, $c6                ; SP_DMA_BUSY
    bnez    $t3, wait_in
    nop

    li      $s0, 0x100              ; inputs
    li      $s1, 0x200              ; outputs
    lqv     $v1[0], 0x00($s0)       ; A
    lqv     $v2[0], 0x10($s0)       ; B
    lqv     $v3[0], 0x20($s0)       ; C (1..32767)

    ; T1: VMULF  (A*B*2 + 0x8000) >> 16
    vmulf   $v4, $v1, $v2
    sqv     $v4[0], 0x00($s1)

    ; T2: 32x16 multiply  A32 * B via VMUDN/VMADH, read back with VSAR
    lqv     $v5[0], 0x30($s0)       ; Ahi
    lqv     $v6[0], 0x40($s0)       ; Alo
    vmudn   $v7, $v6, $v2
    vmadh   $v7, $v5, $v2
    vsar    $v8, ACC_H
    vsar    $v9, ACC_M
    sqv     $v8[0], 0x10($s1)
    sqv     $v9[0], 0x20($s1)

    ; T3: VCH clamp A to [-C, C], plus the VCC flags it leaves
    vch     $v10, $v1, $v3
    sqv     $v10[0], 0x30($s1)
    cfc2    $t0, VCC
    sw      $t0, 0x40($s1)

    ; T4: 32-bit add with VADDC / VADD (carry through VCO)
    lqv     $v11[0], 0x50($s0)      ; Bhi
    lqv     $v12[0], 0x60($s0)      ; Blo
    vaddc   $v13, $v6, $v12
    vadd    $v14, $v5, $v11
    sqv     $v13[0], 0x50($s1)
    sqv     $v14[0], 0x60($s1)

    ; T5: VRCP of each lane of C (low half in v15, high half in v16)
    vrcp    $v15[0], $v3[0]
    vrcph   $v16[0], $v3[0]
    vrcp    $v15[1], $v3[1]
    vrcph   $v16[1], $v3[1]
    vrcp    $v15[2], $v3[2]
    vrcph   $v16[2], $v3[2]
    vrcp    $v15[3], $v3[3]
    vrcph   $v16[3], $v3[3]
    vrcp    $v15[4], $v3[4]
    vrcph   $v16[4], $v3[4]
    vrcp    $v15[5], $v3[5]
    vrcph   $v16[5], $v3[5]
    vrcp    $v15[6], $v3[6]
    vrcph   $v16[6], $v3[6]
    vrcp    $v15[7], $v3[7]
    vrcph   $v16[7], $v3[7]
    sqv     $v15[0], 0x70($s1)
    sqv     $v16[0], 0x80($s1)

    ; T6: VRSQ of each lane of C
    vrsq    $v17[0], $v3[0]
    vrsqh   $v18[0], $v3[0]
    vrsq    $v17[1], $v3[1]
    vrsqh   $v18[1], $v3[1]
    vrsq    $v17[2], $v3[2]
    vrsqh   $v18[2], $v3[2]
    vrsq    $v17[3], $v3[3]
    vrsqh   $v18[3], $v3[3]
    vrsq    $v17[4], $v3[4]
    vrsqh   $v18[4], $v3[4]
    vrsq    $v17[5], $v3[5]
    vrsqh   $v18[5], $v3[5]
    vrsq    $v17[6], $v3[6]
    vrsqh   $v18[6], $v3[6]
    vrsq    $v17[7], $v3[7]
    vrsqh   $v18[7], $v3[7]
    sqv     $v17[0], 0x90($s1)
    sqv     $v18[0], 0xA0($s1)

    ; T7: min / max with VLT / VGE
    vlt     $v19, $v1, $v2
    vge     $v20, $v1, $v2
    sqv     $v19[0], 0xB0($s1)
    sqv     $v20[0], 0xC0($s1)

    ; T8: misaligned 16-byte load (LQV + LRV) from 0x175
    li      $t0, 0x175
    lqv     $v21[0], 0($t0)
    lrv     $v21[0], 16($t0)
    sqv     $v21[0], 0xD0($s1)

    ; T9: packed byte loads/stores (LUV/SUV, LPV/SPV)
    li      $t0, 0x170
    luv     $v22[0], 0($t0)
    suv     $v22[0], 0xE0($s1)
    lpv     $v23[0], 8($t0)
    spv     $v23[0], 0xE8($s1)

    ; T10: MFC2 / MTC2
    mfc2    $t0, $v1[6]             ; lane 3 of A
    sw      $t0, 0xF0($s1)
    vxor    $v24, $v24, $v24
    li      $t1, 0x1234
    mtc2    $t1, $v24[10]           ; lane 5
    sqv     $v24[0], 0x100($s1)

    ; T11: scalar loop in a subroutine (delay slots, JAL/JR)
    jal     sumbytes
    nop
    sw      $2, 0xF4($s1)

    ; T12: VMULF then VMACF
    vmulf   $v25, $v1, $v2
    vmacf   $v25, $v1, $v3
    sqv     $v25[0], 0x110($s1)

    ; T13: VMUDM / VMUDL
    vmudm   $v26, $v1, $v3
    sqv     $v26[0], 0x120($s1)
    vmudl   $v27, $v1, $v3
    sqv     $v27[0], 0x130($s1)

    ; sentinel: the microcode ran to the end
    li      $t0, 0xC0DE600D
    sw      $t0, 0x1FC($s1)

    ; ---- DMA 512 bytes out: DMEM 0x200 -> RDRAM
    lw      $t0, 4($zero)
    li      $t1, 0x200
    mtc0    $t1, $c0
    mtc0    $t0, $c1
    li      $t2, 511
    mtc0    $t2, $c3                ; SP_WR_LEN
wait_out:
    mfc0    $t3, $c6
    bnez    $t3, wait_out
    nop
    break
    nop

sumbytes:                           ; sum of the 32 bytes at DMEM 0x170 -> $2
    li      $t0, 0x170
    li      $t1, 32
    li      $2, 0
sum_loop:
    lbu     $t2, 0($t0)
    addu    $2, $2, $t2
    addiu   $t1, $t1, -1
    bnez    $t1, sum_loop
    addiu   $t0, $t0, 1             ; (delay slot)
    jr      $ra
    nop

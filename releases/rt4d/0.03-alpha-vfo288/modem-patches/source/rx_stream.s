@ SPDX-License-Identifier: MIT
    .syntax unified
    .arm
    .text
    .global _start
/* Continuous P25/NXDN RX symbol tap for the HF6853.
   Hooks the DMR receive state machine entry (original instruction ldrsh r3,[r8]).
   When the B5 option 6 enable flag is set in TX_SYM_STATE and calibration digital
   RX is active (0x41c06b == 2), slices one 30 ms block of ring samples into a
   5F 5F 00 26 D1 06 <36 packed dibits> 55 AA frame:
     4800 sym/s: 144 symbols, stride 5, 36 bytes
     2400 sym/s:  72 symbols, stride 10, first 18 bytes valid (tail zeroed)
   Samples are linearly interpolated at half-sample offset (filter group delay).
   HF_RING_BASE / HF_RING_WR / HF_CAL_STATE are supplied by build_patch.py's
   per-version profile; RING_WR is the ring write-pointer global that advances
   in 720-sample blocks, not the stock DMR read pointer.
   Symbol-timing recovery:
     4800 sym/s scans all 5 half-sample phases on every block (reliable with
     the squared-magnitude metric).
     2400 sym/s acquires with a full 10-phase scan, then tracks last phase
     +/-1 phase per block. Tracking state lives in TX_SYM_STATE+0x98:
     bit 8 = acquired, bits 16..23 = previous phase. B5 opt 6 rewrites +0x98,
     so enabling/disabling the stream clears the tracker. */
_start:
    push    {r0-r12, lr}
    sub     sp, sp, #32             /* [sp]=stride, [sp, #4]=symbols, [sp, #8]=recip, [sp,#12]=block, [sp,#16]=start */

    ldr     r3, =0x0043f000
    ldr     r0, [r3]
    ldr     r1, =0x50323554
    cmp     r0, r1
    bne     done
    ldr     r0, [r3, #0x98]         /* rx stream enable */
    cmp     r0, #0
    beq     done
    ldr     r3, =HF_CAL_STATE
    ldrb    r3, [r3]
    cmp     r3, #2                  /* calibration digital RX active */
    bne     done

    ldr     r3, =0x0043f000
    ldr     r2, [r3, #0x9c]         /* rx symbol rate mode */
    cmp     r2, #2                  /* 2 = 12 kSa/s 4-bit discriminator samples */
    beq     sample_mode

    mov     r0, #44
    bl      malloc
    cmp     r0, #0
    beq     done
    mov     r7, r0

    ldr     r3, =0x0043f000
    ldr     r2, [r3, #0x9c]
    cmp     r2, #0
    bne     mode_2400
    mov     r0, #5
    mov     r1, #144
    mov     r2, #114                /* 1/144 scaled by 2^14 */
    b       mode_set
mode_2400:
    mov     r0, #10
    mov     r1, #72
    mov     r2, #228                /* 1/72 scaled by 2^14 */
mode_set:
    str     r0, [sp]
    str     r1, [sp, #4]
    str     r2, [sp, #8]

    ldr     r6, =HF_RING_BASE        /* ring base (profile) */
    /* Read the newest complete 720-sample block ending at the ring write
       pointer (0x41a93a), not the stock DMR read pointer (0x41a938), which
       advances by DMR timing and is not aligned to our 3x240-sample blocks. */
    ldr     r3, =HF_RING_WR
    ldrsh   r4, [r3]
    cmp     r4, #720
    blt     blk_low
    cmp     r4, #1440
    movlt   r4, #0                  /* newest complete block starts at 0 */
    movge   r4, #720                /* newest complete block starts at 720 */
    b       blk_done
blk_low:
    mov     r4, #1440               /* newest complete block starts at 1440 */
blk_done:
    str     r4, [sp, #12]           /* block start */
    ldr     r12, [sp]               /* stride */

    /* Phase search with tracking: first block scans all half-sample phases;
       later blocks search only previous-1..previous+1 (mod stride) so a
       noisy block cannot jump to a spurious phase. Tracking state is packed in
       TX_SYM_STATE+0x98: bit 8 = acquired, bits 16..23 = last phase. */
    ldr     r3, =0x0043f000
    ldr     r2, [r3, #0x98]
    cmp     r12, #5
    beq     phase_full              /* 4800 sym/s: full scan is reliable */
    tst     r2, #0x100
    beq     phase_full
    mov     r4, r2, lsr #16
    and     r4, r4, #0xff
    subs    r4, r4, #1
    addlt   r4, r4, r12
    mov     r10, #3
    b       phase_init
phase_full:
    mov     r4, #0                  /* phase offset k */
    mov     r10, r12
phase_init:
    mov     r8, #0                  /* best phase */
    mov     r9, #0                  /* best metric, low word */
    str     r9, [sp, #20]          /* best metric, high word */
phase_outer:
    mov     r0, #0                  /* metric, low word */
    mov     r11, #0                 /* metric, high word */
    ldr     r1, [sp, #4]            /* symbols */
    ldr     r2, [sp, #12]
    add     r2, r2, r4
phase_inner:
    add     r3, r6, r2, lsl #1
    ldrsh   r3, [r3]
    add     r5, r2, #1
    cmp     r5, #2160
    subge   r5, r5, #2160
    add     r5, r6, r5, lsl #1
    ldrsh   r5, [r5]
    add     r3, r3, r5
    asr     r3, r3, #1
    asr     r3, r3, #2
    smlal   r0, r11, r3, r3         /* 144 squared samples may exceed 32 bits */
    add     r2, r2, r12
    cmp     r2, #2160
    subge   r2, r2, #2160
    subs    r1, r1, #1
    bne     phase_inner
    ldr     r5, [sp, #20]
    cmp     r11, r5
    cmpeq   r0, r9
    strhi   r11, [sp, #20]
    movhi   r9, r0
    movhi   r8, r4
    add     r4, r4, #1
    cmp     r4, r12
    subge   r4, r4, r12
    subs    r10, r10, #1
    bne     phase_outer
    ldr     r3, =0x0043f000
    ldr     r2, [r3, #0x98]
    bic     r2, r2, #0x00ff0000
    bic     r2, r2, #0x0000ff00
    orr     r2, r2, #0x100
    orr     r2, r2, r8, lsl #16
    str     r2, [r3, #0x98]
    ldr     r4, [sp, #12]
    add     r4, r4, r8
    str     r4, [sp, #16]           /* chosen block index */

    /* mean: half-sample interpolation over one block */
    mov     r0, #0
    ldr     r1, [sp, #4]
    ldr     r2, [sp, #16]
    ldr     r12, [sp]
mean_loop:
    add     r3, r6, r2, lsl #1
    ldrsh   r3, [r3]
    add     r9, r2, #1
    cmp     r9, #2160
    subge   r9, r9, #2160
    add     r9, r6, r9, lsl #1
    ldrsh   r9, [r9]
    add     r3, r3, r9
    asr     r3, r3, #1
    add     r0, r0, r3
    add     r2, r2, r12
    cmp     r2, #2160
    subge   r2, r2, #2160
    subs    r1, r1, #1
    bne     mean_loop
    ldr     r3, [sp, #8]
    mul     r0, r3, r0
    asr     r5, r0, #14             /* mean */

    /* mean absolute deviation */
    mov     r0, #0
    ldr     r1, [sp, #4]
    ldr     r2, [sp, #16]
    ldr     r12, [sp]
abs_loop:
    add     r3, r6, r2, lsl #1
    ldrsh   r3, [r3]
    add     r9, r2, #1
    cmp     r9, #2160
    subge   r9, r9, #2160
    add     r9, r6, r9, lsl #1
    ldrsh   r9, [r9]
    add     r3, r3, r9
    asr     r3, r3, #1
    sub     r3, r3, r5
    cmp     r3, #0
    rsblt   r3, r3, #0
    add     r0, r0, r3
    add     r2, r2, r12
    cmp     r2, #2160
    subge   r2, r2, #2160
    subs    r1, r1, #1
    bne     abs_loop
    ldr     r3, [sp, #8]
    mul     r0, r3, r0
    asr     r0, r0, #14             /* absmean */
    add     r10, r5, r0
    sub     r11, r5, r0

    /* frame header */
    mov     r3, #0x5F
    strb    r3, [r7, #0]
    strb    r3, [r7, #1]
    mov     r3, #0
    strb    r3, [r7, #2]
    mov     r3, #0x26
    strb    r3, [r7, #3]
    mov     r3, #0xD1
    strb    r3, [r7, #4]
    mov     r3, #0x06
    strb    r3, [r7, #5]

    /* zero 36 data bytes (so 2400-sym/s tail is clean) */
    mov     r1, #6
    mov     r2, #0
zero_loop:
    strb    r2, [r7, r1]
    add     r1, r1, #1
    cmp     r1, #42
    bne     zero_loop

    ldr     r4, [sp, #16]           /* chosen block index */
    mov     r1, #6
    mov     r2, #0
    mov     r3, #0
    ldr     r12, [sp, #4]
sym_loop:
    add     r0, r6, r4, lsl #1
    ldrsh   r8, [r0]
    add     r9, r4, #1
    cmp     r9, #2160
    subge   r9, r9, #2160
    add     r9, r6, r9, lsl #1
    ldrsh   r9, [r9]
    add     r8, r8, r9
    asr     r8, r8, #1
    cmp     r8, r10
    bgt     code1
    cmp     r8, r11
    blt     code3
    cmp     r8, r5
    bgt     code0
    mov     r0, #2
    b       pack
code1:
    mov     r0, #1
    b       pack
code0:
    mov     r0, #0
    b       pack
code3:
    mov     r0, #3
pack:
    lsl     r2, r2, #2
    orr     r2, r2, r0
    add     r3, r3, #1
    cmp     r3, #4
    bne     next_sym
    strb    r2, [r7, r1]
    add     r1, r1, #1
    mov     r2, #0
    mov     r3, #0
next_sym:
    ldr     r0, [sp]                /* stride */
    add     r4, r4, r0
    cmp     r4, #2160
    subge   r4, r4, #2160
    subs    r12, r12, #1
    bne     sym_loop
    mov     r3, #0x55
    strb    r3, [r7, #42]
    mvn     r3, #0x55
    strb    r3, [r7, #43]
    mov     r0, r7
    mov     r1, #44
    bl      submit_direct
    mov     r0, r7
    bl      free_buffer
    b       done

/* D1 07 discriminator sample mode (B5 opt 6 mode 2): one 30 ms block = 360 samples at 12 kSa/s,
   4-bit signed two's-complement nibbles, high nibble first, packed in 180 bytes:
     5F 5F 00 B6 D1 07 <180 bytes> 55 AA
   The cave removes the block mean, scales each block by a power of two chosen so the mean absolute
   deviation is 2..4 nibble units (nominal 750 Hz/LSB for a 4-level +-750/+-2250 Hz signal), averages
   pairs of 24 kSa/s ring samples down to 12 kSa/s, and clamps to -8..7. The AT32 soft modem tracks
   the resulting level and offset (rx_counts_per_khz = 0). */
sample_mode:
    mov     r0, #188
    bl      malloc
    cmp     r0, #0
    beq     done
    mov     r7, r0

    ldr     r6, =HF_RING_BASE
    ldr     r3, =HF_RING_WR
    ldrsh   r4, [r3]
    cmp     r4, #720
    blt     sm_blk_low
    cmp     r4, #1440
    movlt   r4, #0
    movge   r4, #720
    b       sm_blk_done
sm_blk_low:
    mov     r4, #1440
sm_blk_done:
    /* r4 = start index of the newest complete 720-sample ring block */

    /* block mean: sum over 720 samples, mean = ((sum >> 4) * 364) >> 14 (364/16384 ~ 1/45, 720=16*45) */
    mov     r5, #0
    mov     r1, #720
    mov     r2, r4
sm_sum_loop:
    add     r3, r6, r2, lsl #1
    ldrsh   r3, [r3]
    add     r5, r5, r3
    add     r2, r2, #1
    cmp     r2, #2160
    subge   r2, r2, #2160
    subs    r1, r1, #1
    bne     sm_sum_loop
    asr     r0, r5, #4
    ldr     r3, =364
    mul     r0, r3, r0
    asr     r5, r0, #14             /* r5 = block mean */

    /* block mean absolute deviation around the mean */
    mov     r0, #0
    mov     r1, #720
    mov     r2, r4
sm_abs_loop:
    add     r3, r6, r2, lsl #1
    ldrsh   r3, [r3]
    sub     r3, r3, r5
    cmp     r3, #0
    rsblt   r3, r3, #0
    add     r0, r0, r3
    add     r2, r2, #1
    cmp     r2, #2160
    subge   r2, r2, #2160
    subs    r1, r1, #1
    bne     sm_abs_loop
    asr     r0, r0, #4
    ldr     r3, =364
    mul     r0, r3, r0
    asr     r0, r0, #14             /* r0 = mean absolute deviation */

    /* step = 2^r8 with mad/step in [2,4) (mad = 0/1 -> step 1) */
    mov     r8, #0
    mov     r3, #1
    cmp     r0, #0
    beq     sm_step_done
sm_step_loop:
    cmp     r0, r3, lsl #2
    blt     sm_step_done
    mov     r3, r3, lsl #1
    add     r8, r8, #1
    b       sm_step_loop
sm_step_done:
    mov     r9, r3, lsr #1          /* r9 = step / 2, for rounding */

    /* frame header: 5F 5F 00 B6 D1 07 */
    mov     r3, #0x5F
    strb    r3, [r7, #0]
    strb    r3, [r7, #1]
    mov     r3, #0
    strb    r3, [r7, #2]
    mov     r3, #0xB6
    strb    r3, [r7, #3]
    mov     r3, #0xD1
    strb    r3, [r7, #4]
    mov     r3, #0x07
    strb    r3, [r7, #5]

    /* 180 packed bytes: each byte holds two 12 kSa/s samples, each the average of a pair of 24 kSa/s samples */
    mov     r10, #0                 /* byte index 0..179 */
    add     r11, r7, #6             /* output data pointer */
sm_pack_loop:
    add     r2, r4, r10, lsl #2     /* first raw sample index of this byte's two pairs */
    add     r0, r6, r2, lsl #1
    ldrsh   r12, [r0]               /* x0 */
    ldrsh   r1, [r0, #2]            /* x1 */
    add     r12, r12, r1
    asr     r12, r12, #1
    sub     r12, r12, r5            /* delta around block mean */
    add     r12, r12, r9
    mov     r12, r12, asr r8        /* round(delta / step) */
    cmp     r12, #7
    movgt   r12, #7
    cmn     r12, #8
    mvnlt   r12, #7                 /* clamp at -8 */
    and     r12, r12, #0x0f
    mov     r12, r12, lsl #4        /* high nibble = even sample */

    ldrsh   r1, [r0, #4]            /* x2 */
    ldrsh   r3, [r0, #6]            /* x3 */
    add     r1, r1, r3
    asr     r1, r1, #1
    sub     r1, r1, r5
    add     r1, r1, r9
    mov     r1, r1, asr r8
    cmp     r1, #7
    movgt   r1, #7
    cmn     r1, #8
    mvnlt   r1, #7
    and     r1, r1, #0x0f           /* low nibble = odd sample */
    orr     r12, r12, r1
    strb    r12, [r11], #1
    add     r10, r10, #1
    cmp     r10, #180
    bne     sm_pack_loop

    mov     r3, #0x55
    strb    r3, [r7, #186]
    mvn     r3, #0x55
    strb    r3, [r7, #187]
    mov     r0, r7
    mov     r1, #188
    bl      submit_direct
    mov     r0, r7
    bl      free_buffer
done:
    add     sp, sp, #32
    pop     {r0-r12, lr}
    ldrsh   r3, [r8]
    bx      lr
    .ltorg

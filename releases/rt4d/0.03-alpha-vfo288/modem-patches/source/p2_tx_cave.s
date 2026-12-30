@ SPDX-License-Identifier: MIT
    .syntax unified
    .arm
    .text
    .global _start
_start:
    /* P25 Phase 2 TX cave (B5 opt 5 mode 2): 6000 sym/s H-CPM, 24 kSa/s.
       Called by tx_cave.s at the stock 0x5071C modulator hook (r6 points at
       the 360-sample / 15 ms s16 deviation buffer). Each modulator call is one
       15 ms half-slot = 90 symbols = 22.5 packed FIFO bytes; two calls form a
       30 ms slot = 180 symbols = 45 packed bytes (one P25 Phase 2 burst).

       Table-driven H-CPM (aligns with core/p25/p25p2_tx.h):
         h = 1/3, L = 4 symbols, lambda = 3/4, G = 4.3455e-4.
         g(x) from p25p2_hcpm_g(); coefficients are
           round(4000 * 4 * g(p/4 + j)) = round(16000 * g(...))
         at 4 samples/symbol, phase p=0..3, symbol delay j=0..3 (Q4).
         Output sample = (sum_j level_{k-j} * coef[p][j] + 8) >> 4.
         Sample domain is 2 x Hz, matching the stock 4FSK LUT convention;
         the stock FM modulator integrates frequency into phase.
       Input FIFO (B5 opt 2) is the shared 4-dibits/byte map:
         00=+1, 01=+3, 10=-1, 11=-3 (first symbol bits 7-6).
       History is the previous three signed levels (+0xAC/+0xB0/+0xB4), so
       phase/frequency is continuous across 15 ms half-slot calls.

       TX_SYM_STATE (+0xA4) p2_state:
         byte 0 = current FIFO byte, left-shifted by 2 bits per symbol
         byte 1 = symbols consumed in current byte (0..3; 0 = load next)
         byte 2 = half-slot index 0..3 (0,1 = slot 0; 2,3 = slot 1)
       TX_SYM_STATE (+0xA8) p2_cfg:
         bit 0 = TDMA gate (alternate 30 ms slots on a 60 ms frame)
         bit 1 = active slot parity (0 = half-slots 0/1, 1 = half-slots 2/3)
         bit 2 = 1 ms raised-cosine edge envelope (24 samples at active slot
                 boundaries; effective when the gate is enabled)
         bit 3 = P25 inbound guard symbols: symbols 0..5 and 174..179 of each
                 30 ms burst forced to level 0 and history cleared (matches
                 p25p2_in_burst_levels()/p25p2_hcpm_burst()).
       Inactive gated slots emit 360 zero-deviation samples and leave FIFO and
       history untouched. Empty FIFO at a symbol boundary emits zero deviation
       for the remaining half-slot and clears history (reader state kept). */
    push    {r0, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, lr}
    mov     r1, r6                  /* output ptr = stock 360-sample buffer */
    ldr     r10, =0x0043F000
    ldr     r9, [r10, #0xa8]        /* p2_cfg */
    ldr     r8, [r10, #0xa4]        /* cur | phase<<8 | half<<16 */
    and     r7, r8, #0xff
    mov     r8, r8, lsr #8
    mov     r8, r8, lsl #16
    mov     r8, r8, lsr #16         /* phase low byte, half high byte */
    ldr     r5, [r10, #8]           /* rd_idx */
    ldr     r12, [r10, #0xac]       /* history previous level 1 */
    ldr     r3, [r10, #0xb0]        /* history previous level 2 */
    ldr     lr, [r10, #0xb4]        /* history previous level 3 */

    /* TDMA gate: if enabled, only the selected 30 ms slot is active. */
    tst     r9, #1
    beq     active
    mov     r0, r8, lsr #8          /* half-slot 0..3 */
    and     r0, r0, #0xff
    mov     r0, r0, lsr #1          /* slot parity 0/1 */
    mov     r2, r9, lsr #1
    and     r2, r2, #1
    cmp     r0, r2
    bne     inactive

active:
    mov     r4, #90                 /* 90 symbols = 360 samples = 15 ms */
sym_loop:
    /* Fetch next packed FIFO byte at phase 0; extract dibit. */
    mov     r0, r8
    ands    r0, r0, #0xff
    bne     have_byte
    ldr     r6, [r10, #4]           /* wr_idx */
    cmp     r5, r6
    beq     underrun
    add     r2, r10, #0x14
    ldrb    r7, [r2, r5]
    add     r5, r5, #1
    and     r5, r5, #0x7f
have_byte:
    mov     r2, r7, lsr #6          /* dibit 0..3 */
    mov     r7, r7, lsl #2
    and     r7, r7, #0xff
    add     r0, r0, #1
    and     r0, r0, #3
    bic     r8, r8, #0xff
    orr     r8, r8, r0
    /* dibit 00,01,10,11 -> level +1,+3,-1,-3 */
    mov     r0, #1
    tst     r2, #1
    orrne   r0, r0, #2
    tst     r2, #2
    rsbne   r0, r0, #0

    /* Inbound guard symbols (cfg bit 3): 0..5 in first half, 174..179
       (call-local 84..89) in second half. Force level 0 and clear history. */
    tst     r9, #8
    beq     no_guard
    mov     r2, r8, lsr #8          /* half 0..3 */
    tst     r2, #1
    bne     guard_second_half
    cmp     r4, #84                 /* first half: r4 90..85 => pos 0..5 */
    ble     no_guard
    b       do_guard
guard_second_half:
    cmp     r4, #6                  /* second half: r4 6..1 => pos 174..179 */
    bgt     no_guard
do_guard:
    mov     r0, #0
    mov     r12, #0
    mov     r3, #0
    mov     lr, #0
no_guard:
    /* Four output samples at phases 0..3, 4-tap dot product. */
    adr     r11, hcpm_taps
    ldrsh   r2, [r11], #2
    mul     r2, r0, r2
    ldrsh   r6, [r11], #2
    mla     r2, r12, r6, r2
    ldrsh   r6, [r11], #2
    mla     r2, r3, r6, r2
    ldrsh   r6, [r11], #2
    mla     r2, lr, r6, r2
    add     r2, r2, #8
    mov     r2, r2, asr #4
    strh    r2, [r1], #2
    ldrsh   r2, [r11], #2
    mul     r2, r0, r2
    ldrsh   r6, [r11], #2
    mla     r2, r12, r6, r2
    ldrsh   r6, [r11], #2
    mla     r2, r3, r6, r2
    ldrsh   r6, [r11], #2
    mla     r2, lr, r6, r2
    add     r2, r2, #8
    mov     r2, r2, asr #4
    strh    r2, [r1], #2
    ldrsh   r2, [r11], #2
    mul     r2, r0, r2
    ldrsh   r6, [r11], #2
    mla     r2, r12, r6, r2
    ldrsh   r6, [r11], #2
    mla     r2, r3, r6, r2
    ldrsh   r6, [r11], #2
    mla     r2, lr, r6, r2
    add     r2, r2, #8
    mov     r2, r2, asr #4
    strh    r2, [r1], #2
    ldrsh   r2, [r11], #2
    mul     r2, r0, r2
    ldrsh   r6, [r11], #2
    mla     r2, r12, r6, r2
    ldrsh   r6, [r11], #2
    mla     r2, r3, r6, r2
    ldrsh   r6, [r11], #2
    mla     r2, lr, r6, r2
    add     r2, r2, #8
    mov     r2, r2, asr #4
    strh    r2, [r1], #2
    /* Shift symbol history: hist1=cur, hist2=old hist1, hist3=old hist2. */
    mov     lr, r3
    mov     r3, r12
    mov     r12, r0
    subs    r4, r4, #1
    bne     sym_loop
    b       finish

underrun:
    /* FIFO empty at a symbol boundary: zero deviation remainder, clear
       history so a later top-up does not resume a stale pulse tail. */
    mov     r12, #0
    mov     r3, #0
    mov     lr, #0
    mov     r0, #0
underrun_loop:
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    subs    r4, r4, #1
    bne     underrun_loop
    b       finish

inactive:
    mov     r0, #0
    mov     r4, #360
idle_loop:
    strh    r0, [r1], #2
    subs    r4, r4, #1
    bne     idle_loop

finish:
    /* Envelope mode from old cfg + half-slot parity: 1 = up, 2 = down. */
    mov     r2, #0
    and     r0, r9, #5              /* gate + envelope */
    cmp     r0, #5
    bne     no_ramp_cfg
    mov     r0, r8, lsr #8
    and     r0, r0, #0xff
    tst     r0, #1
    moveq   r2, #1
    movne   r2, #2
no_ramp_cfg:
    /* Advance half-slot 0..3 and commit p2_state, rd_idx and history. */
    mov     r0, r8, lsr #8
    and     r0, r0, #0xff
    add     r0, r0, #1
    and     r0, r0, #3
    bic     r8, r8, #0xff00
    orr     r8, r8, r0, lsl #8
    and     r7, r7, #0xff
    orr     r0, r7, r8, lsl #8
    str     r0, [r10, #0xa4]
    str     r5, [r10, #8]
    str     r12, [r10, #0xac]
    str     r3, [r10, #0xb0]
    str     lr, [r10, #0xb4]
    cmp     r2, #0
    beq     done
    adr     r11, hcpm_ramp
    mov     r4, #24
    cmp     r2, #2
    beq     ramp_down
    sub     r2, r1, #720            /* first half-slot: first 24 samples */
    b       ramp_up
ramp_down:
    sub     r2, r1, #48             /* second half-slot: last 24 samples */
    add     r11, r11, #46
    mvn     lr, #1                  /* -2: descending gain table */
    b       ramp_loop
ramp_up:
    mov     lr, #2                  /* +2: ascending gain table */
ramp_loop:
    ldrsh   r0, [r2]
    ldrsh   r3, [r11]
    mul     r0, r3, r0
    mov     r0, r0, asr #15
    strh    r0, [r2], #2
    add     r11, r11, lr
    subs    r4, r4, #1
    bne     ramp_loop
done:
    mov     r1, #0
    pop     {r0, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, pc}
    .ltorg
    .align  1
hcpm_taps:
    /* round(16000*g(p/4+j)), p=0..3 rows, j=0..3 columns, int16 Q4. */
    .hword 0, 3683, 24546, 3683
    .hword -188, 9419, 22270, 502
    .hword -389, 16431, 16431, -389
    .hword 502, 22270, 9419, -188
hcpm_ramp:
    /* sin^2(pi/2 * (i+0.5)/24), Q15, i=0..23: 1 ms raised-cosine edge. */
    .hword 35, 315, 869, 1690, 2761, 4066, 5581, 7281
    .hword 9137, 11117, 13187, 15312, 17455, 19580, 21650, 23630
    .hword 25486, 27186, 28701, 30006, 31077, 31898, 32452, 32732

@ SPDX-License-Identifier: MIT
    .syntax unified
    .arm
    .text
    .global _start
_start:
    /* Hooked at 0x50718 (before the 0x50734 modulator scaling loop).
       Mode at TX_SYM_STATE+0x94: 0 = 4800 sym/s (5 samples/symbol, 18 B/15 ms),
       1 = 2400 sym/s (10 samples/symbol, 9 B/15 ms). */
    push    {r0, r2, r3, r4, r5, r7, r8, lr}
    ldr     r0, =0x0043F000
    ldr     r2, [r0, #0]
    ldr     r3, =0x50323554
    cmp     r2, r3
    bne     done

    ldr     r4, [r0, #4]            /* wr_idx */
    ldr     r5, [r0, #8]            /* rd_idx */
    add     r7, r0, #0x0c           /* s16 lut_4fsk[4] */
    add     r8, r0, #0x14           /* fifo[128] */
    mov     r1, r6                  /* write ptr into r6[0..359] */
    ldr     r2, [r0, #0x94]         /* mode */
    cmp     r2, #0
    bne     mode_2400

    /* --- 4800 sym/s: 18 bytes * 4 dibits = 72 symbols, 5 samples/symbol --- */
    mov     lr, #18
byte_loop:
    cmp     r5, r4
    beq     underrun_byte
    ldrb    r2, [r8, r5]
    add     r5, r5, #1
    and     r5, r5, #0x7f
    mov     r3, #6
sym_loop:
    mov     r0, r2, lsr r3
    and     r0, r0, #3
    lsl     r0, r0, #1
    ldrh    r0, [r7, r0]
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    subs    r3, r3, #2
    bge     sym_loop
    b       next_byte

underrun_byte:
    mov     r2, #0
    mov     r3, #0
    mov     r0, #20
zloop:
    strh    r3, [r1], #2
    subs    r0, r0, #1
    bne     zloop

next_byte:
    subs    lr, lr, #1
    bne     byte_loop
    b       store_rd

    /* --- 2400 sym/s: 9 bytes * 4 dibits = 36 symbols, 10 samples/symbol --- */
mode_2400:
    mov     lr, #9
byte_loop2:
    cmp     r5, r4
    beq     underrun_byte2
    ldrb    r2, [r8, r5]
    add     r5, r5, #1
    and     r5, r5, #0x7f
    mov     r3, #6
sym_loop2:
    mov     r0, r2, lsr r3
    and     r0, r0, #3
    lsl     r0, r0, #1
    ldrh    r0, [r7, r0]
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    strh    r0, [r1], #2
    subs    r3, r3, #2
    bge     sym_loop2
    b       next_byte2

underrun_byte2:
    mov     r2, #0
    mov     r3, #0
    mov     r0, #40
zloop2:
    strh    r3, [r1], #2
    subs    r0, r0, #1
    bne     zloop2

next_byte2:
    subs    lr, lr, #1
    bne     byte_loop2

store_rd:
    ldr     r0, =0x0043F000
    str     r5, [r0, #8]

done:
    mov     r1, #0
    pop     {r0, r2, r3, r4, r5, r7, r8, pc}
    .ltorg

@ SPDX-License-Identifier: MIT
    .syntax unified
    .arm
    .text
    .global _start
_start:
    /* Hooked at 0x50718 (before the 0x50734 modulator scaling loop).
       Mode at TX_SYM_STATE+0x94: 0 = 4800 sym/s (5 samples/symbol, 18 B/15 ms),
       1 = 2400 sym/s (10 samples/symbol, 9 B/15 ms),
       2 = P25 Phase 2 6000 sym/s shaped 24 kSa/s (4 samples/symbol, handled
           by p2_tx_cave.s; 90 symbols / 15 ms half-slot, 180 / 30 ms slot). */
    push    {r0, r2, r3, r4, r5, r7, r8, lr}
    ldr     r0, =0x0043F000
    ldr     r2, [r0, #0]
    ldr     r3, =0x50323554
    cmp     r2, r3
    bne     done

    ldr     r2, [r0, #0xa0]         /* audio bridge mode */
    cmp     r2, #0
    bne     audio_mode

    ldr     r4, [r0, #4]            /* wr_idx */
    ldr     r5, [r0, #8]            /* rd_idx */
    add     r7, r0, #0x0c           /* s16 lut_4fsk[4] */
    add     r8, r0, #0x14           /* fifo[128] */
    mov     r1, r6                  /* write ptr into r6[0..359] */
    ldr     r2, [r0, #0x94]         /* mode */
    cmp     r2, #2
    bne     not_p2
    pop     {r0, r2, r3, r4, r5, r7, r8, lr}
    b       P2_CAVE                 /* 6000 sym/s P25 Phase 2 shaped cave */
not_p2:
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
    b       done

    /* --- playback bridge: 8 kSa/s G.711 mu-law bytes -> 24 kSa/s DAC samples ---
       One B5 half-slot is 360 samples = 120 mu-law bytes, each held 3 samples.
       State +0xa0 selects this mode; the feeder B5 opt 7 fills the FIFO. */
audio_mode:
    add     r7, r0, #0x14            /* fifo[128] */
    mov     r1, r6                   /* 360-sample half-slot buffer */
    ldr     r4, [r0, #4]             /* wr_idx */
    ldr     r5, [r0, #8]             /* rd_idx */
    mov     lr, #120
audio_byte:
    cmp     r5, r4
    beq     audio_silence
    ldrb    r2, [r7, r5]
    add     r5, r5, #1
    and     r5, r5, #0x7f
    mvn     r2, r2
    and     r2, r2, #0xff            /* inverted G.711 code */
    mov     r3, r2, lsr #4
    and     r3, r3, #7               /* segment */
    and     r8, r2, #0x0f
    lsl     r8, r8, #3
    add     r8, r8, #132
    mov     r8, r8, lsl r3           /* (mant<<3 + 132) << seg */
    sub     r8, r8, #132
    tst     r2, #0x80
    rsbne   r8, r8, #0               /* sign */
    strh    r8, [r1], #2
    strh    r8, [r1], #2
    strh    r8, [r1], #2
    b       audio_next
audio_silence:
    mov     r8, #0
    strh    r8, [r1], #2
    strh    r8, [r1], #2
    strh    r8, [r1], #2
audio_next:
    subs    lr, lr, #1
    bne     audio_byte
    str     r5, [r0, #8]
    b       done

done:
    mov     r1, #0
    pop     {r0, r2, r3, r4, r5, r7, r8, pc}
    .ltorg

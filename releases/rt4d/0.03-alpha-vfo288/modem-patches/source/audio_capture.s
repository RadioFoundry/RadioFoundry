@ SPDX-License-Identifier: MIT
    .syntax unified
    .arm
    .text
    .global _start
/* Prototype HF6853 ADC microphone capture cave.
   Hooked at label 0x3E4B0 (cmp r4,r6) after the stock staging loop packed
   240 s16 mono samples at [r4-960] and sent them to the DMR ring writer.
   Emits one 5F5F D1 08 frame per 240-sample/10 ms ADC block:
     5F 5F 00 52 D1 08 <80 x 8-bit companded/linear samples> 55 AA
   Prototype uses linear signed>>8 + 0x80 (8-bit PCM) and 1-of-3 decimation
   to 8 kSa/s; real bridge will use mu-law/A-law and version profiles. */
_start:
    push    {r0-r12, lr}
    /* Gate until the B5 feeder cave has initialised our custom state block;
       the stock staging loop also runs during boot before the heap is ready. */
    ldr     r0, =0x0043F000
    ldr     r1, [r0]
    ldr     r0, =0x50323554
    cmp     r1, r0
    bne     done
    /* B5 opt 6 mode 2 (D1 07 discriminator samples) owns the 115200 UART budget:
       D1 07 is 188 B/30 ms (62.7 kbps 8N1), which with D1 08 capture (88 B/10 ms,
       70.4 kbps) would exceed the link, so suppress capture frames in sample mode.
       Also suppress when bit31 of +0x98 is set: standalone VFO symbol
       calibration sets it via the optional 4th B5 opt 6 payload byte so D1 08
       audio capture stays quiet while real P25/NXDN air sessions (3-byte opt 6)
       keep audio enabled. */
    ldr     r2, =0x0043F000
    ldr     r3, [r2, #0x98]
    cmp     r3, #0
    blt     done
    ldr     r2, [r2, #0x9c]
    cmp     r2, #2
    beq     done
    sub     r5, r4, #960            /* packed 240-sample block start */
    mov     r0, #92
    bl      malloc
    cmp     r0, #0
    beq     done
    mov     r7, r0
    mov     r3, #0x5F
    strb    r3, [r7, #0]
    strb    r3, [r7, #1]
    mov     r3, #0
    strb    r3, [r7, #2]
    mov     r3, #0x52
    strb    r3, [r7, #3]
    mov     r3, #0xD1
    strb    r3, [r7, #4]
    mov     r3, #0x08
    strb    r3, [r7, #5]
    mov     r8, #0
    mov     r9, r5
loop:
    ldrsh   r1, [r9], #6            /* every third 24 kSa/s sample */
    /* G.711 mu-law encode, same as core/usbaudio/usrp.c usrp_ulaw_encode */
    mov     r2, #0
    cmp     r1, #0
    rsblt   r1, r1, #0
    movlt   r2, #0x80               /* sign */
    ldr     r6, =32635
    cmp     r1, r6
    movgt   r1, r6
    add     r1, r1, #132            /* ULAW_BIAS */
    mov     r3, #7                  /* seg */
    mov     r4, #0x4000             /* bit */
seg_loop:
    tst     r1, r4
    bne     seg_done
    cmp     r3, #0
    beq     seg_done
    lsr     r4, r4, #1
    sub     r3, r3, #1
    b       seg_loop
seg_done:
    add     r5, r3, #3
    mov     r5, r1, lsr r5
    and     r5, r5, #0x0f           /* mantissa */
    lsl     r3, r3, #4
    orr     r2, r2, r3
    orr     r2, r2, r5
    mvn     r2, r2
    and     r2, r2, #0xff
    add     r0, r7, #6
    strb    r2, [r0, r8]
    add     r8, r8, #1
    cmp     r8, #80
    bne     loop
    mov     r3, #0x55
    strb    r3, [r7, #86]
    mvn     r3, #0x55
    strb    r3, [r7, #87]
    mov     r0, r7
    mov     r1, #88
    bl      submit_direct
    mov     r0, r7
    bl      free_buffer
done:
    pop     {r0-r12, lr}
    cmp     r4, r6
    bx      lr
    .ltorg

@ SPDX-License-Identifier: MIT
    .syntax unified
    .arm
    .text
    .global _start
_start:
    /* Hooked at 0x34050 (B5 dispatcher shim). r4 = parsed 0x68 frame. */
    ldrb    r0, [r4, #8]            /* payload[0] = opt */
    cmp     r0, #2
    beq     handle_cmd
    cmp     r0, #3
    beq     handle_cmd
    cmp     r0, #4
    beq     handle_cmd
    cmp     r0, #5
    beq     handle_cmd
    cmp     r0, #6
    beq     handle_cmd
    cmp     r0, #7
    beq     handle_cmd
    /* Stock B5 (opt 0 stop / opt 1 start): restore r1 and resume at 0x34054 */
    ldr     r1, =HF_B5_START_ARG
    b       stock_b5_resume

handle_cmd:
    push    {r0, r1, r2, r3, r5, r6, r7, lr}
    ldr     r6, =0x0043F000         /* TX_SYM_STATE */

    ldrb    r0, [r4, #8]            /* opt */
    cmp     r0, #4
    bne     not_disable
    /* opt 4: disable custom TX and clear indices */
    mov     r2, #0
    str     r2, [r6, #0]            /* magic_enable = 0 */
    str     r2, [r6, #4]            /* wr_idx */
    str     r2, [r6, #8]            /* rd_idx */
    str     r2, [r6, #0x94]         /* mode = 4800 sym/s */
    str     r2, [r6, #0xa0]         /* audio bridge mode = 0 */
    b       ack
not_disable:
    /* Lazy init if magic != "P25T" */
    ldr     r2, [r6, #0]
    ldr     r3, =0x50323554
    cmp     r2, r3
    beq     init_done
    mov     r2, #0
    str     r2, [r6, #4]            /* wr_idx = 0 */
    str     r2, [r6, #8]            /* rd_idx = 0 */
    str     r2, [r6, #0x94]         /* mode = 4800 sym/s */
    str     r2, [r6, #0x98]         /* rx stream enable = 0 */
    str     r2, [r6, #0x9c]         /* rx symbol rate mode = 0 */
    str     r2, [r6, #0xa0]         /* audio bridge mode = 0 */
    ldr     r3, =1200
    strh    r3, [r6, #0x0c]         /* lut[0] = +1200 */
    ldr     r3, =3600
    strh    r3, [r6, #0x0e]         /* lut[1] = +3600 */
    ldr     r3, =-1200
    strh    r3, [r6, #0x10]         /* lut[2] = -1200 */
    ldr     r3, =-3600
    strh    r3, [r6, #0x12]         /* lut[3] = -3600 */
    ldr     r3, =0x50323554
    str     r3, [r6, #0]            /* magic_enable last */
init_done:
    /* payload length = BE16 [r4+6..7] */
    ldrb    r1, [r4, #6]
    ldrb    r2, [r4, #7]
    orr     r1, r2, r1, lsl #8
    subs    r1, r1, #1              /* bytes after opt */
    ble     ack
    ldrb    r0, [r4, #8]
    cmp     r0, #3
    beq     do_lut
    cmp     r0, #5
    beq     do_mode
    cmp     r0, #6
    beq     do_rx
    cmp     r0, #7
    beq     do_audio
    b       do_push

    /* opt 3: update lut_4fsk[4] from up to 8 payload bytes */
do_lut:
    cmp     r1, #8
    movhi   r1, #8
    add     r5, r4, #9              /* payload data */
    add     r3, r6, #0x0c           /* lut */
    mov     r2, #0
lut_loop:
    ldrb    r7, [r5, r2]
    strb    r7, [r3, r2]
    add     r2, r2, #1
    cmp     r2, r1
    bne     lut_loop
    b       ack

do_mode:
    /* opt 5: payload[1] = mode (0 = 4800 sym/s, nonzero = 2400 sym/s) */
    ldrb    r7, [r4, #9]
    str     r7, [r6, #0x94]
    b       ack

do_rx:
    /* opt 6: payload[1] = rx stream enable, payload[2] = mode (0=4800, 1=2400 sym/s) */
    ldrb    r7, [r4, #9]
    str     r7, [r6, #0x98]
    ldrb    r7, [r4, #10]
    str     r7, [r6, #0x9c]
    b       ack

do_push:
    /* opt 2: append payload[1..len-1] to fifo[128], symbol mode */
    mov     r7, #0
    str     r7, [r6, #0xa0]         /* audio bridge mode = 0 */
    b       push_begin
do_audio:
    /* opt 7: append G.711 mu-law audio bytes to fifo[128], playback mode */
    mov     r7, #1
    str     r7, [r6, #0xa0]         /* audio bridge mode = 1 */
push_begin:
    ldr     r2, [r6, #4]            /* wr_idx */
    add     r3, r6, #0x14           /* fifo */
    add     r5, r4, #9              /* src */
push_loop:
    ldr     r7, [r6, #8]            /* rd_idx */
    add     r0, r2, #1
    and     r0, r0, #0x7f
    cmp     r0, r7
    beq     push_done               /* full: stop cleanly */
    ldrb    r7, [r5], #1
    strb    r7, [r3, r2]
    add     r2, r2, #1
    and     r2, r2, #0x7f
    subs    r1, r1, #1
    bne     push_loop
push_done:
    str     r2, [r6, #4]            /* commit wr_idx */

ack:
    /* Extended ACK: 68 b5 00 00 CK CK 00 01 <free> 10 */
    ldr     r1, [r6, #4]            /* wr_idx */
    ldr     r2, [r6, #8]            /* rd_idx */
    sub     r7, r2, r1
    sub     r7, r7, #1
    and     r7, r7, #0x7f           /* free_bytes = (rd - wr - 1) & 0x7f */
    mov     r0, #10
    bl      malloc
    cmp     r0, #0
    beq     ack_done
    mov     r5, r0
    mov     r3, #0x68
    strb    r3, [r5, #0]
    mov     r3, #0xb5
    strb    r3, [r5, #1]
    mov     r3, #0
    strb    r3, [r5, #2]
    strb    r3, [r5, #3]
    ldr     r3, =0x68c6
    add     r3, r3, r7, lsl #8
    mvn     r3, r3
    mov     r3, r3, lsl #16
    mov     r3, r3, lsr #16         /* checksum */
    mov     r2, r3, lsr #8
    strb    r2, [r5, #4]
    strb    r3, [r5, #5]
    mov     r3, #0
    strb    r3, [r5, #6]
    mov     r3, #1
    strb    r3, [r5, #7]
    strb    r7, [r5, #8]            /* free bytes */
    mov     r3, #0x10
    strb    r3, [r5, #9]
    mov     r0, r5
    mov     r1, #10
    bl      submit_direct
    mov     r0, r5
    bl      free_buffer
ack_done:
    pop     {r0, r1, r2, r3, r5, r6, r7, lr}
    b       dispatcher_done
    .ltorg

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
    str     r2, [r6, #0xa4]         /* p2_state = 0 */
    str     r2, [r6, #0xa8]         /* p2_cfg = 0 */
    str     r2, [r6, #0xac]         /* H-CPM history = 0 */
    str     r2, [r6, #0xb0]
    str     r2, [r6, #0xb4]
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
    str     r2, [r6, #0xa4]         /* p2_state = 0 */
    str     r2, [r6, #0xa8]         /* p2_cfg = 0 */
    str     r2, [r6, #0xac]         /* H-CPM history = 0 */
    str     r2, [r6, #0xb0]
    str     r2, [r6, #0xb4]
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
    /* opt 5: payload[1] = mode (0 = 4800 sym/s, 1 = 2400 sym/s, 2 = P25
       Phase 2 6000 sym/s shaped). Optional payload[2] = p2_cfg when r1 >= 2:
       bit 0 TDMA gate, bit 1 active slot parity, bit 2 1 ms edge envelope.
       [5,2] repeated preserves p2_cfg/reader state (mode/free refresh);
       [5,2,cfg] or transition from another mode initializes p2_state. */
    ldrb    r7, [r4, #9]
    ldr     r2, [r6, #0x94]         /* previous mode */
    str     r7, [r6, #0x94]
    cmp     r7, #2
    bne     mode_done
    mov     r3, #0
    str     r3, [r6, #0xa0]         /* audio bridge off in P2 mode */
    cmp     r1, #2
    blo     mode2_no_cfg
    ldrb    r5, [r4, #10]
    str     r5, [r6, #0xa8]         /* p2_cfg from payload[2] */
    str     r3, [r6, #0xa4]         /* reset reader/slot phase */
    str     r3, [r6, #0xac]         /* reset H-CPM history */
    str     r3, [r6, #0xb0]
    str     r3, [r6, #0xb4]
    b       mode_done
mode2_no_cfg:
    cmp     r2, #2
    beq     mode_done               /* already P2: keep cfg/reader state */
    mov     r3, #0
    str     r3, [r6, #0xa8]         /* default continuous, no gate/env */
    str     r3, [r6, #0xa4]         /* reset reader/slot phase */
    str     r3, [r6, #0xac]         /* reset H-CPM history */
    str     r3, [r6, #0xb0]
    str     r3, [r6, #0xb4]
mode_done:
    b       ack

do_rx:
    /* opt 6: payload[1] = rx stream enable, payload[2] = mode
       (0 = 4800 sym/s D1 06, 1 = 2400 sym/s D1 06, 2 = 12 kSa/s 4-bit D1 07 samples).
       Optional payload[3] = standalone calibration suppress flag: nonzero sets
       bit31 of +0x98 (used by audio_capture to suppress D1 08); absent or zero
       leaves bit31 clear because +0x98 is stored fresh as zero-extended enable. */
    ldrb    r7, [r4, #9]
    mov     r5, #0
    cmp     r1, #3
    ldrbhs  r5, [r4, #11]           /* optional payload[3] */
    cmp     r5, #0
    orrgt   r7, r7, #0x80000000     /* bit31 = standalone calibration suppress */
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

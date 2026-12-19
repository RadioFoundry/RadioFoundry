<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
# Option board link

`drivers/optboard/optb_link.c`. Some radios carry an option board on a UART: a noise-reduction processor, an APRS
demodulator and a Bluetooth module. RadioFoundry uses the board's APRS receiver: the board decodes the packets and
sends each one up as an AX.25 frame. Which radios have the board: [feature-matrix.md](../feature-matrix.md).

## 1. Frames

Both ways, 115200 baud 8N1:

| byte | value |
|---|---|
| 0, 1 | `A5 5A` |
| 2 | TYPE |
| 3 | LEN, 0-255 |
| 4.. | DATA, LEN bytes |
| last | `06` |

The receiver drops bytes until `A5 5A`, and a frame whose end byte is not `06` (counted in `bad`).

## 2. Radio to board

| TYPE | DATA | when |
|---|---|---|
| 0x02 hello | the radio's 4-character name | first; every 100 ms until answered, 25 tries |
| 0x0D state | 12 bytes: byte 0 = 1 while the radio wants APRS decoded, byte 5 = 1 while it transmits, the rest 0 | after the hello's answer, then on every change |
| 0x12 setup | 14 bytes: byte 0 = 1 (board features on), byte 12 = 0, the rest `FF` | after the first state frame |
| 0x01 ack | 5 bytes: the board frame's TYPE, then 4 zero bytes | for each board 0x03 and 0x0B frame |
| 0x10 text | text for the Bluetooth module (an AT line, or a tunnel send with its bytes), up to 255 bytes | at any time after the setup frame's ack (`optb_send_text`); never acknowledged |

One frame other than an ack is out at a time. The board answers each with an ack (TYPE 0x01, DATA[0] = the TYPE
acknowledged); without one the frame goes again every 250 ms, 20 tries (`resends`, `give_ups`). A state change while
a state frame is out goes in the next one. No hello answer after 25 tries: the board is absent, and nothing else is
sent until the next start.

## 3. Board to radio

| TYPE | DATA | handling |
|---|---|---|
| 0x01 ack | DATA[0] the TYPE acknowledged; for the hello, DATA[1..4] the board's version | ends that frame's resends |
| 0x03 status | 8 bytes | acknowledged, ignored |
| 0x0B packet | `7E`, the AX.25 frame (unstuffed bytes, addresses in on-air form), FCS low byte, FCS high byte, `7E` | FCS (CRC-16/X.25) checked; acknowledged even when dropped |
| 0x11 text | the Bluetooth module's text: its lines and tunnel payloads, split anywhere | to the text callback (`optb_set_text`); never acknowledged |
| other | | ignored |

The opening flag is the first `7E` in the first 10 bytes, the closing flag the last byte `7E`; an information field
may hold `7E` itself. A frame shorter than 16 bytes or with a wrong FCS is dropped (`fcs_errors`). One packet is held
until the radio task takes it; a second one meanwhile is dropped (`overruns`).

## 4. The radio side

The board gives `hal_afsk_t.rx_frame` ([aprs.md](aprs.md) 5.1). `rx_start` starts the link and sets state byte 0;
`rx_stop` clears it. The UART's receive interrupt fills a ring that the radio task drains on each `rx_frame` call;
sends go through a transmit ring that the UART's transmit interrupt drains, so no sender waits on the UART. With the
debug link over Bluetooth, the host link task uses the same link for the module's text: a lock keeps the two tasks
apart. A board absent after its hello may fall back to another receive path.

The board decodes the receiver's audio output. That output must stay on while the path runs, with the squelch closed
too (`hal_afsk_t.rx_ungated`): the tones at 1.5 kHz deviation and more can read as noise and close the squelch inside a
packet, and the board then sends the frame with bits missing (`fcs_errors`). Only the speaker follows the squelch.

## 5. Not used

The noise-reduction levels (state bytes 1, 2, 8), the receive side and digital flags (bytes 3, 4, 10), the
Bluetooth link flag (byte 9) and the remaining setup bytes. Their meanings are open. The module's text frames carry
the debug link over Bluetooth ([debuglink.md](debuglink.md) 8).

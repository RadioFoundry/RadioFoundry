<!-- SPDX-License-Identifier: MIT -->

# Gotchas 8: Hotspot / MMDVM

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**8.1 The host's terminator ends the call.** The old hotspot ignored terminators and ran a 360 ms network timeout plus a
720 ms stop delay. A call shorter than the buffering minimum starts on its terminator.

**8.2 Type frames from the burst, not the control byte.** A host may write control byte 0 on every frame; typing from
it sent data as voice, ignored terminators, and NAKed the 6 idle frames before each call. Terminator / start detection
by slot type only matched color code 1. Rule: classify from the sync (BS, MS, TS1, TS2; voice or data) and the slot
type's systematic bits; ACK and drop idle frames. A PI header is sent on air: without it an encrypted call from the
network names its key and MI nowhere (#2183). One that comes after the call's first voice burst is dropped: sent
between two voice bursts, it would shift the rest of the superframe.

**8.3 Back-to-back network calls.** A new call's header while the last call was still going out was merged into one
transmission under the old LC. Hold the new call's voice behind the old call, end the old call with its terminator,
then key again with the new headers. Another call's header while buffering must replace the LC.

**8.4 Never overwrite unsent frames.** A full voice buffer overwrote the oldest frames and the status space went
negative (255); the serial / UDP receive ring overwrote unread frames on bursts over about 2 KB. NAK (5) or drop and
count.

**8.5 RF uplink: every header, late entry, fill, LOST.** A sender may send up to 8 headers; sending one and
then a 300 ms timer produced DMR_LOST mid-call and two network calls. Send every header; late entry gets a header made
from the embedded LC, and the superframe so far as silence from A so the voice sync resets the host's sequence (a host
drops the rest of a superframe after a gap); one terminator; DMR_LOST 500 ms after the last burst; keep FID and service
options from the heard header.

**8.6 Status semantics.** GET_STATUS transmitting stays set from buffering until the modem's last burst is on air and
while data is queued or on air (bit clears 0.70-0.73 s after the host's terminator); the free space is the smaller of
voice buffer and data list; carrier detect (0x40) from the receiver noise level while not transmitting. SET_FREQ resets
the hotspot state, so a host must wait for idle.

**8.7 Out-of-band frequencies.** The amateur band check rejected SET_FREQ outside amateur bands (435-438 MHz always
refused); commercial use needs a configurable band plan.

**8.8 Shared buffers.** The RF uplink frames and the network voice queue shared one buffer, and RF frames survived a
transmission (stale headers later). Separate the RX queue (lock-free from the ISR) from the TX buffer and clear per
direction change.

**8.10 MMDVM over a UART has no packet boundaries.** Frame by the 0xE0 start byte and the length byte and resync on
0xE0; a request starting with 0xE0 switches the port to hotspot mode. A 39-byte frame takes about 3 ms at 115200, so
write replies from the main task, not an ISR.

**8.11 Sizes and suffixes.** GET_VERSION's description buffer had one byte left with a long build ID and a client
suffix; size it for any suffix (SFR adds " SFR TS1>TS2 TS"). The hotspot reuses the data service's TX burst list, which
is only safe because the two modes exclude each other: make that explicit. An RX overflow flag that compares bytes with frames is never true.

**8.12 SFR enable is evaluated after both SET_CONFIG and SET_FREQ** (duplex flag clear and RX = TX), in either order;
the uplink uses the inbound slot's command (DMR_DATA1 / DMR_LOST1 for TS1).

**8.13 CW ID side effect.** The HR_C6000 tone configuration must be restored after a CW ID or DMR
fails until a power cycle.

**8.14 A ring buffer needs storage for every place it counts.** The split duplex TX half's per-slot ring had
`HRC6000_BS_Q + 1` places (so full and empty differ) but `HRC6000_BS_Q` entries. At the spare place the queue stored
nothing and the ISR read past the array, so every fourth TS2 burst went out as a zeroed burst, a PI header on air
(TS1's overrun landed in TS2's first entry and looked right). `hrc6000BsTest` test_ring_wrap queues through many wraps.

**8.15 The HR_C6000's layer 2 BS framing sends an empty CACH.** Writing the CACH inputs the manual names (AT / TC in
0x52, the short LC in TX RAM 0x24) changes nothing on air: TC never alternates, so a radio can't tell TS1 from TS2 on
the split duplex outbound. The physical layer mode (0x10 LayerMode 00) sends TX RAM as given, from two 36-byte halves
(0x00, 0x24) in alternate slots; a frame written only to 0x00 goes out in every other slot. Build the whole slot and
write it to both halves (`modem-hrc6000.md` 9.1, 9.2).

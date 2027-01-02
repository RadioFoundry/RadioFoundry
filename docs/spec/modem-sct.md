<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# SCT DMR basebands

Sicomm's SCT3258 and SCT3288 run DMR layers 1 and 2 and an AMBE+2 vocoder inside the chip. The MCU sends and
receives packets of typed fields; the voice goes between the chip and the audio codec without passing through the
MCU. `drivers/modem/sct` drives both chips: a packet layer (`sct_pkt`), the transport and boot (`sct_host`) and a
layer 2 engine that implements `hal_dmr_modem_t` (`sct_dmr`). The board supplies the bus and the reset sequence.
[feature-matrix.md](../feature-matrix.md) lists which radios have one.

Sources: the chip's datasheet and its "Packet Interface" document (cite them, don't copy them into this repository),
and the radios that carry the chips. `(unverified)` marks what no radio has confirmed yet.

## 1. Chips and host link

| Item | SCT3258 | SCT3288 |
| --- | --- | --- |
| Host link | 8-bit asynchronous parallel port (HPI), Intel or Motorola timing; strap PIO1 low at reset = Intel | SPI mode 0, at most 2 MHz (500 ns cycle) |
| Word order | 16-bit mode, low byte first | 16-bit words; the host clocks the packet's bytes in order, in 8-bit frames |
| Data waiting (HOBIB) | active low | active high |
| Boot | the host sends a 1024-word boot block after every reset | boot ROM in the chip |
| Firmware | application and vocoders in the chip's flash, enabled per chip by activation files | the same |

Both speak the packet protocol in section 3. The board says which link and which boot its chip takes
(`sct_host_t`): `write` sends an even number of bytes, `read` returns what is waiting (0 while HOBIB says nothing
is), `reset` runs the board's power and reset sequence, `boot` is `SCT_BOOT_BLOCK` or `SCT_BOOT_ROM`.

The SCT3288's SPI link is shared (`sct_spi`): the board gives an SPI master (`spi_bus_t`) and the data-waiting line.

| Transfer | Sequence |
| --- | --- |
| Write | chip select low, the packet's bytes, chip select high |
| Read | while the data-waiting line is high: chip select low, then two bytes (one word) at a time. The bytes clocked out repeat the last byte written. Chip select stays low across reads until the line falls, so a packet longer than one read is read under one select; a write ends such a read first |

The byte order within a word and whether the chip needs whole words on a read are not confirmed on a radio
(unverified).

| Rule | Detail |
| --- | --- |
| Byte period | Bytes at least 7.5 us apart, start to start (`SCT_SPI_BYTE_NS`). Faster bytes outrun the chip's send FIFO: a stale byte goes out in place of the next and the rest of the packet is one byte late. Slips measured at 6.5 us and less (2 MHz with a 2.5 us gap, 4 MHz with up to 3.75 us), none at 7 us and more. A faster clock gains nothing; a board sets its master's inter-byte gap from its clock (`SCT_SPI_GAP_CLOCKS`: 7 clocks at 2 MHz). A master that can't make the gap itself runs at `SCT_SPI_GAPLESS_HZ` or below, where a byte alone takes the period: no gap, so blocks go by DMA while the task sleeps (a CPU loop that waits out each gap spent a third of a 120 MHz processor on a P25 call) |
| Framed read | Where the board wires the chip's packet line (GPIO 7): the line is high while packets are queued. The sync and LEN bytes come one at a time, each once the data-waiting line is high; the rest of the packet (TYPE, body, pad) in one transfer, which the board may move by DMA |
| Bulk read | `read_bulk`: n bytes in one transfer without a mark per byte, for a caller that knows how many are queued (the tap's replies to its own request). n is even: an odd count leaves every later packet a byte out of step, and the chip refuses each one |
| Bus | The board's `spi_bus_t.xfer` moves the bytes by DMA, a CPU loop or bit-banged pins, whatever its MCU has on that controller; each way keeps the byte period. A transfer that times out restarts the controller, so a stalled or suspended master doesn't hold the link |
| Write with a packet queued | A write that begins while the packet line is high is taken a byte short: the chip's word framing moves by a byte, and the chip answers every later packet with `ACK_MESSAGE` 0x0F, as a READ (`SCT_ACK_SLIPPED`). On a framed link `sct_spi_write` first reads the packets the chip has queued and keeps them for the next `read`. A DMR test suite had 6 to 14 slips without that and none with it |
| Realign | Any 0x0F answer: one byte clocked under its own select moves the chip's framing back (`sct_host_t.realign`, through `sct_link`). The answers to packets sent before it still come back as 0x0F, so none moves the framing again for 200 ms (`SCT_LINK_REALIGN_HOLD_MS`). Section 11 has what the engine sends again |

## 2. Boot

`sct_host_boot` resets the chip and waits for its application, once at start-up. Packets that arrive with the boot
answer are dropped.

| Boot | Sequence | Success |
| --- | --- | --- |
| `SCT_BOOT_BLOCK` | the board's reset, then exactly 2048 bytes (the boot block) | `ACK_MESSAGE` 0x01 (reset ready) |
| `SCT_BOOT_ROM` | the board's reset, then wait for the ROM's greeting. 0x01: the chip started its application itself. 0x0E (not loaded): send the start command, wait for 0x01 | `ACK_MESSAGE` 0x01 |

The start command is `74 A9 01 hi lo 00`: the flash address of the image to run, divided by 256, big-endian
(`sct_host_t.app_addr`). The SCT3288 holds two images: the main application at 0x000100 (`00 01`, the default when
`app_addr` is 0) and NXDN at 0x077000 (`07 70`). The NXDN image speaks the same packets with TYPE 0x06; it runs
NXDN's air interface and voice itself ([nxdn.md](nxdn.md) 7.1). Changing images takes a chip reset and a boot.

Then the voice set-up, when the board gives one (`sct_host_t.voice`, an `sct_voice_t`). Each packet waits for its
answer before the next:

| Step | Packet | Answer, wait |
| --- | --- | --- |
| 1 | TYPE 0x00, CODEC_SELECT (the board's `codec`; 0 skips the step) | `2D 00`, 1 s |
| 2 | TYPE 0x00, VOCODER_SEL (the board's `vocoder`; 0 skips the step) | `10 00`, 3 s |
| 3 | TYPE 0x00, one packet per entry of the board's `fields`, in order (control fields such as DIGI_SPEAKER_GAIN and DIGI_MIC_GAIN) | `ID 00`, 200 ms |
| 4 | TYPE 0x40, `00 page register value 00 00` (LEN 6), one packet per entry of the board's `codec_writes`, in order | `17 00`, 200 ms |

The waits are the Packet Interface document's field timeouts; the document gives none for the control field and the
codec write. A field of the wrong length is not sent and fails the set-up.
An `ACK_MESSAGE` with an error code answers any step and fails it.

Results (`sct_boot_result_t`): `OK`, `BUS` (a write failed), `NO_APP` (the chip
answered, but its application didn't start), `SILENT` (no answer in time), `NO_VOICE` (the application runs, but a
voice set-up step was refused or not answered).

RadioFoundry boots the SCT3258 with its own boot block, `sct3258_dmr_boot` (`drivers/modem/sct/sct3258_boot.c`),
built into the image. The board passes the block in `sct_host_t.boot_block`; the install needs nothing from the
original firmware file.

## 3. Packets

```
84 A9 61  LEN_hi LEN_lo  TYPE  fields...  [2F parity]  [00]
```

- LEN counts the bytes after TYPE, the parity marker and byte included when parity is on.
- An odd-length packet gets one `00` pad that LEN doesn't count.
- The parallel port can lose a word when the chip writes during a read. The packet's end is then the pad and the start
  of the next packet's sync, and `sct_rx_feed` goes on from that sync, so the next packet isn't lost too. The packet
  itself is handed out with those bytes at its end: dropped, a block of voice frames would put the frames after it out
  of step. In a block of samples the last sample repeats in their place (a loud click otherwise), and a block that lost
  its field ID or count is dropped. `sct_rx_t.lost` counts the odd packets, which show the loss for certain. Two lost
  words, or a lost header word, still cost packets after it.
- A field is its ID byte and its data. Most IDs have a fixed data length (`sct_field_len`); a few carry a length
  byte. The engine sends parity off.

TYPE:

| Value | Meaning |
| --- | --- |
| 0x00 | control |
| 0x03 / 0x05 | dPMR / DMR fields |
| 0x04 | program (flash) |
| 0x10 | bit: to the far end |
| 0x20 | bit: read (a query, and every report from the chip) |
| 0x40 | codec bypass: the body goes to the codec chip on the baseband's I2C; answered by `ACK_MESSAGE`. For the TLV320AIC3204 it is `00 page register value 00 00`; another length is refused with ACK 0x05 |
| 0x80 | AMBE bypass: the packet goes to an external vocoder chip. Not a path to the baseband's own vocoder frames (section 7) |

The engine sends each field in the TYPE of the Packet Interface's table: `WORK_MODE`, `PROCESS_MODE`, `REPORT_FIELD`, the gains and `SQ_LEVEL` are control, 0x6E, 0x6F and 0x76-0x7F DMR. For a transmission `DMR_CALL_SLOT` goes before `WORK_MODE`.

A write is answered with a packet without the read bit whose fields are `ID status`. A report has the read bit and
the fields as written. `sct_fields_next` walks either; an unknown ID or a field cut short stops the walk with bytes
left over, and the engine counts the packet as bad.

Fields the driver uses:

| ID | Name | Data |
| --- | --- | --- |
| 0x10 | VOCODER_SEL | the vocoder: 4 AMBE+2 (the chip's default), 16 analog |
| 0x17 | ACK_MESSAGE | status code (0x00 OK, 0x01 reset ready, 0x02-0x06 errors, 0x0A far-end message sent, 0x0C-0x0E not activated / unsupported / not loaded) |
| 0x18 | WORK_MODE | 0x01 receive, 0x02 transmit, 0x03 both (full duplex, section 7.6) |
| 0x1A | PROCESS_MODE | 0x02 layer 2 |
| 0x1B | NEW_EVENT | 1 data sync with FEC error, 4 data sync, 5 voice sync, 8 sync lost, 12 carrier, 13 carrier lost, 14 unsupported call, 15 wrong vocoder, 17 sync lost on slot 2 (a port with `slot_sync`) |
| 0x19 | CARRIER_READY | bits 1-0: 0 carrier lost (the default), 1 carrier ready, 2 ready with the demodulated phase reversed; bit 2 mute on a code mismatch (never set by the driver) |
| 0x1C | DEMOD_GAIN | 2 bytes, MSB first: the demodulator's gain in Q16.11 (2048 = 0 dB); 0 auto calibration (the default) |
| 0x1D | REPORT_FIELD | which fields the chip reports. In DMR: bit 7 NEW_EVENT, bit 6 DMR_FLC, bit 5 CSBK, bit 0 slot type and EMB, bits 4-1 reserved. The chip's default is 0x70 |
| 0x2C | MOD_GAIN | 2 bytes, MSB first: the modulator's gain in Q16.11 (2048 = 0 dB). It sets the DMR transmit deviation when sent as a control field, in the voice set-up (section 2) or before a transmission (section 5); in the DMR start it changed nothing (measured) |
| 0x2D | CODEC_SELECT | the codec chip: 1 TLV320AIC3204, 2 WM8758B (the chip's default), 3 ES8338 |
| 0x41 | MODOUT_CONFIG | 5 bytes: the delay between the two outputs of two-point modulation (signed, 10.4 µs steps, ±40), then 4 reserved bytes. Default all 0 |
| 0x43 | DIGC_DATA_FRAME | PROP, LEN, data (section 4) |
| 0x68 | DIGI_MIC_GAIN | 2 bytes, MSB first: the microphone gain in digital mode, Q16.11 (2048 = 0 dB) |
| 0x69 | DIGI_SPEAKER_GAIN | 2 bytes, the speaker gain in digital mode, the same format |
| 0x6C | SQ_LEVEL | 12 bytes, the chip's squelch: gain adjustment (dB, signed), external LNA, forced RF gain, OOBE interval (1.333 ms units), then four u16 OOBE thresholds MSB first: digital high and low, analog high and low. Default 0, 0, 0, 90, 0x4000, 0x0400, 0x4000, 0x0400. Read with the read bit, it reports RSSI and OOBE instead |
| 0x6F | DMR_CALL_SLOT | bit 7 transmit, bit 6 aligned to the received slot timing, bits 1-0 slot (3 = both, receive only; 0 for a direct mode call) |
| 0x77 | DMR_CC | color code |
| 0x79 | DMR_CALL_OPTION | 5 bytes, below |
| 0x7A | DMR_OFFSET | 8 bytes. The Packet Interface document gives 4: the RF_TIMING output's offset against the slot timing (signed, MSB first, 41.7 µs units, ±720) and its length (240-1200, default 720). The boards send 8 |
| 0x7B | DMR_SLOT_TYPE | the received slot type |
| 0x7E | DMR_OWN_ID_BCD | 8-digit BCD |
| 0x7F | DMR_SLOT_FOUND | sync family and slot of a received burst |

DMR_CALL_OPTION, from the Packet Interface document (default all 0):

| Byte | Bits |
| --- | --- |
| 0 | 7 unused slot filled with random bits (else 0); 6 squelch (carrier) detection by the chip; 5 IF IQ receive (else baseband); 4 the chip controls the RF chip; 3 RF slot timing control; 2 RF_TIMING also in receive; 1-0 traffic mode: 0 continuous, 1 direct without the reverse channel, 2 direct with it |
| 1 | 7 IQ transmit; 6 reserved; 5-0 voice delay, 40 ms steps |
| 2 | 7-4 good CACH before DMR_SLOT_FOUND reports a verified slot; 3-0 LC header repeats |
| 3 | 7-6 reserved; 5 report frames that fail their FEC or CRC (else dropped without a report); report every one, not only the first, of identical: bit 4 SLC, 3 idle frames, 2 CSBKs, 1 LC headers, 0 terminators |
| 4 | reserved |

Without squelch detection by the chip (byte 0 bit 6), the chip looks for sync only after CARRIER_READY says the
carrier is there. A board that detects the carrier itself gives the engine its value at each status poll
(`sct_dmr_carrier`: 0 lost, 1 ready, 2 ready with the phase reversed). The engine sends a change while it receives,
the current value again after each `WORK_MODE` receive, and nothing while it transmits. A loss goes out only once it
has lasted `SCT_DMR_CR_HOLD_MS` (360 ms): a direct-mode station is silent between its bursts; a reading taken while
transmitting counts as lost. Once ready has stood for `SCT_DMR_CR_REARM_MS` (2 s) with nothing from the chip (no
slot found, frame or color code) and no call playing, the engine sends lost and then ready again: the chip seems to
set itself up on what it hears when ready goes out (below), and a ready sent on noise left it deaf to a later call
until a transmission. The chip says nothing during a call it plays, so only the board's loss ends one, and a board
still reports its carrier. A board that never calls it gets no CARRIER_READY and sets bit 6. The chip's squelch then
works with SQ_LEVEL's thresholds, its defaults unless the board sends its own.

On a direct mode channel, with the board's ready sent, the terminator of the only call playing sends lost once
nothing of our color code was decoded for `SCT_DMR_END_QUIET_MS` after it, and ready follows at the board's next
reading. A receiver ends a call by dropping the carrier, which makes the chip look for sync again. A sender keyed right
after the call kept the carrier up, so the chip stayed on the ended call's sync and timing and heard the next call
late, or missed it. The wait keeps the sync for what the same sender may send after its terminator on the same keying
(a data header a slot later): lost at once would miss it.

A port whose carrier reading stays steady while the chip squelches itself sets `cr_steady`. The engine then never
restarts the receiver on that reading: no re-arm after `SCT_DMR_CR_REARM_MS`, no deaf-outbound and no stalled-hunt
restart.

A port whose chip reports sync lost per slot sets `slot_sync`: NEW_EVENT 8 is then slot 1's loss and 17 slot 2's. A
loss on one slot while the other carries a call ends only that slot's call. The receiver keeps its sync and the stack
its call. Without a call on the other slot the loss is the receiver's, as NEW_EVENT 8 on other ports. On a direct
channel the chip searches both slots and the engine doesn't know which one carries the call, so a loss on either slot
during a call leaves it: the call's terminator or NEW_EVENT 13 (carrier lost) ends it.

A port whose chip the board keeps in another mode between DMR uses (FM audio through the chip) gives `enter` and
`leave`. The engine calls `enter` before its first packet of a DMR start, a play, a recording, a PCM stream or a ring
session, and again after a chip boot. A refused `enter` fails that start with nothing sent, except the DMR start
the engine repeats after a chip boot: that one stands as a fault (section 11). The engine calls `leave` once none
of them is left. Both run with the engine's lock held.

A chip that drops a GPS Info LC given mid-call, and with it the over's terminator and the next overs' headers, is
built with `SCT_NO_GPS_LC=1` (a `board.mk` flag). The modem's `hal_dmr_modem_t.tx_no_gps_lc` then says so, and the core
leaves the position out of our overs. It says so too on a chip whose software version isn't one the driver knows to
send it, or before the version has answered (section 8). Receiving a caller's GPS Info is unchanged. A transmission
without a position, voice or data, leaves none from an earlier over on the air, from its first burst.

After a transmission the chip looks for sync only once CARRIER_READY says ready, and a direct-mode reply (a link ACK,
a response header) can start 30 ms after this radio's last burst, before the board's first carrier reading. A port
sets `rx_ready`, the value that says ready (1, or 2 with the phase reversed), and `rx_settle_ms`, its receiver's
settle time after a transmission. The engine then sends `rx_ready` `rx_settle_ms` after each return to receive from a
transmission, and nothing before it whatever the board reads; the board's readings go out from there as above.

The chip takes its correction for a DC offset on the demodulator input (AIN) when it locks after CARRIER_READY, and
follows a later change only slowly (measured with a known offset added by DC_OFFSET, about +-12,000 counts being the
signal's own swing):

| Offset | Frames |
| --- | --- |
| 12,000 counts, there before CARRIER_READY | decode |
| changes by 3,000 counts after the lock | decode |
| changes by 6,000 counts or more after the lock | fail their check, the same wrong bytes each time |

So the demodulator's output must keep its DC level through a transmission. The chip's reference circuit has a capacitor
in that line (datasheet). An output that is switched off in transmit comes back with an offset that decays, most likely
through that capacitor (inferred): on one board 59,000 counts with a time constant of 37 ms, over 6,000 until 85 ms after the return to receive. A
chip that locked in that time failed every frame until its next CARRIER_READY. A board keeps the RF chip's audio output
on in transmit; the offset is then gone in about 15 ms.

CARRIER_READY has its own start-up, with no transmission or offset involved: of the frames after a lost and a ready
sent at random times in a steady outbound, the first failed its check in 43 of 83 when the first slot report came less
than 48 ms after ready, and in none of 37 when it came later. The next frames decoded.

With the chip's squelch on (bit 6), a lone burst soon after a
transmission went undecoded on a board whose own carrier reading was off (measured); with it off and `rx_ready`, it
decoded once CARRIER_READY went out 10-15 ms or more before the burst.

That ready goes out on noise when nothing answers at once, and it stands until the hold sends the loss. The chip still
hears a station that starts inside the hold. A lost and a ready at the station's first carrier reading would come after
its first burst began, and the chip would miss that burst: a lone link ACK, or a data header and with it the packet.
Measured on one board, by whether the ready stood or a lost and a ready went out at the carrier:

| Reply, started 100-360 ms after ready | Ready kept | Sent again |
| --- | --- | --- |
| data packet, a header and four blocks | 30 of 30 | 4 of 29 |
| lone link ACK | 28 of 28 | 2 of 27 |

(A few of the lone ACKs were too short for the board's carrier reading to see.)

Byte 3: an engine at the burst level takes every repeat as a burst modem gives it, so a board sets bits 1 and 0
(LC headers and terminators). With them clear the chip reports a header identical to the last one once; if it keeps
the last one from the previous call, a second call with the same LC is not reported (section 9).

## 4. Layer 2 engine

`sct_dmr` gives the core `hal_dmr_modem_t`. The chip does FEC, burst building, sync and slot timing; the stack hands
over each burst's information bits as one `DIGC_DATA_FRAME`.

PROP byte: bit 4 a voice burst (the data is the 9-byte LC for the embedded signaling), bits 3-0 the data type
(the TS 102 361-1 slot type, the same numbers as the stack's data burst kinds). Received under base station sync, bit 7 is the
burst's slot: set for TS 2 (reserved in the Packet Interface document; seen on a repeater's outbound). Received, bit
6 says the frame failed its FEC or CRC check; such frames come only with DMR_CALL_OPTION byte 3 bit 5.

Frame lengths by kind:

| Kind | Bytes |
| --- | --- |
| voice LC header, terminator (LC kinds) | 9 |
| voice burst F's embedded field (PROP 0x1F) | 2 |
| PI header, CSBK, MBC header, data header | 10 (9 for a PI header is refused, NAK 06) |
| MBC continuation, rate 1/2 data, idle | 12 |
| rate 3/4 data | 18 |
| rate 1 data | 24 |

USBD, empty and short bursts are not sent.

Start (`start`), all packets TYPE 0x05 (the voice set-up of section 2 ran once at boot):

| Field | Value |
| --- | --- |
| VOCODER_SEL | only when the board's `start_fields` hold one (a board whose FM uses the analog vocoder). First: a vocoder change puts the chip back in its default processing mode, and a transmission's layer 2 frames are then refused (status 6). Leaving FM, the board first sets CARRIER_READY 0 and WORK_MODE idle, as its analog set-up does: a vocoder change with the analog receiver running goes unanswered now and then, and the chip then needs a restart |
| PROCESS_MODE | 2 |
| REPORT_FIELD | 0xE1 (NEW_EVENT, FLC, CSBK, slot type and EMB) OR the board's `report_field` |
| DMR_CALL_OPTION | the board's `call_option`, byte 0 bits 1-0 set to traffic mode 1, byte 3 bit 5 set (failed frames reported). With `call_option_at_boot`, never: the board sends it when it sets the chip up, and a chip that refuses it once set up drops the whole packet |
| DMR_CC, DMR_OWN_ID_BCD | the channel's |
| the board's other `start_fields` | in order, as given (MODOUT_CONFIG, DMR_OFFSET, SQ_LEVEL, DEMOD_GAIN and the like) |

Then a further packet each for WORK_MODE receive and DMR_CALL_SLOT: 3 or the locked slot on a repeater channel, the
port's `direct_slot` in direct mode (0 unless a chip wants 3). A start field of the wrong length fails `start`. A slot locked before the chip answered the start's
DMR_CALL_SLOT goes out after that answer: the chip refuses a second one sent sooner, which would fail the start.

A field of the start the chip refuses gets one more start, from the poll. The chip answers the start and a new
configuration with `ACK_MESSAGE` 0x01 (measured). Later than a second after either (a start counts from the first poll
or packet after it: the first start waits out the boot), 0x01 means the chip restarted and
lost what the start set: the start runs again and any transmission is refused (`chip_restarts`).

Reports with IDs the engine doesn't use (DMR_CALLED_ID, DMR_OWN_ID, DMR_EMB) are walked past. An ID the length table
doesn't know stops the walk: the rest of that packet is lost and counted as bad, but for the answer to a raw field
write (section 8).

Every entry point takes the board's recursive lock (`sct_dmr_port_t.lock`), so the stack's task and the board's
modem task can both call in. No RTOS calls and no waits: the host tests run the engine against a fake chip
(`tests/host/sctTest.c`).

## 5. Transmit

1. `tx_begin`: the board's `tx_fields` (when given) as one control packet (TYPE 0), such as a modulator gain for
   the band being keyed; then its `codec_tx` (when given), then DMR_CALL_SLOT `0x80 | aligned 0x40 | slot` (slot 0
   in direct mode), then WORK_MODE transmit, in the Packet Interface's order. No frame goes before WORK_MODE is
   answered, or 40 ms without an answer (`mode_timeouts`). WORK_MODE refused: `TX_REJECTED`. The queue holds 8 bursts.
2. Each frame is sent, then the engine waits for its answer (`43 00` or ACK 0x0A), at most a slot (60 ms). The next
   frame goes 60 ms after the one before. A chip may answer no frame with `43 00` and send ACK 0x0A only once its
   frames are on the air, about two slots after the send and once for frames sent back to back: waiting for that
   answer put the voice LC headers one slot in four (measured).
   Each frame is one burst on air: the three LC headers the stack queues arrive as three, the chip adds none.
3. A frame unanswered within its slot is counted (`tx_timeouts`); a NAK frees the slot at once. A NAK of the frame
   that starts the call's voice ends the transmission with `TX_REJECTED`: none of the call would go out.
   When the link doesn't take the frame that starts or ends the voice, the transmission ends the same way and the start
   packets go again.
4. Voice: the first voice burst of a call (and burst A after `set_embedded_lc`) sends `43 11 09 LC`. Later voice
   bursts carry nothing for the chip; they are taken one per 60 ms and reported as sent. The PROP must be 0x11 (a
   voice burst, data type 1): the chip answers 0x10 with ACK 0x01 and then sends no traffic at all, though it keys its
   burst timing (the LC headers before it are acknowledged as sent but never go on the air).
   An aligned start waits for `DMR_SLOT_FOUND` with the verified flag since the last return to receive, as the Packet
   Interface's mobile station procedure says (`slot_verified`, about 200-380 ms after the return to receive). Keyed
   before that, the chip can take the other slot for the whole call. A hunt that reaches 12 reports without the
   flag is started over, once (`rehunts`), on a repeater channel only: every call that went out on the other slot followed a hunt of 18 or more
   reports, and calls after 7 or fewer were right. It costs that key-up up to about 0.8 s, most visible right after a
   channel change. With it, 1 call of 180 in a run against a repeater in its hang time still took the other slot,
   after a hunt that verified at its 5th report (section 10). On a simplex channel a direct mode sender with base
   station sync has no CACH, never verifies, and a restart cut its call.
   Voice burst F's embedded field (the ALG and key ID of the PI header sent, for late entry) goes once the headers are
   answered, before the voice's slot, as `43 1F 02 info`: its 11 information bits, big endian. The chip encodes them
   and sends them in every superframe. It is no burst of its own: no slot is counted for it, and the voice starts when
   the chip refuses it or gives no answer in `SCT_DMR_F_WAIT_MS` (20 ms). The first frame answer after that wait is
   still this packet's, so a late refusal doesn't end the call as a refused voice start does. If the chip never
   answers this packet and then refuses the voice start, the two can't be told apart, and the call goes on without
   voice. The next call without a PI header sends 0, until the chip answers that packet in time. Measured on the SDR
   bench: the chip accepted each packet within 2 ms, the AES overs had the field in every burst F and the clear overs
   a null message.
5. `TX_DONE` comes on the first ACK 0x0A at least a slot after the last frame (an earlier one is another frame's),
   also when it comes before the queue has drained, or `SCT_DMR_DONE_MS` (600 ms) after it. Then WORK_MODE
   receive. `tx_abort` goes back to receive without `TX_DONE`.
   A port with `burst_edges` (the count of the chip's burst line edges, from the board's interrupt; a board whose RF
   outlasts the line's fall counts that fall once the burst is off the air) ends a
   transmission sooner: each frame goes out in a burst of its own, in order, so once the queue is empty the fall that
   brings the edges since `tx_begin` to twice the frames sent is the end of the last burst. ACK 0x0A comes about 17 ms
   after that fall (measured), so the receiver is back that much sooner for a reply 30 ms after it. The chip's own voice
   bursts carry no frame, and it sends the terminator only after a whole superframe. Waiting for ACK 0x0A after voice
   sometimes let one more burst with nothing in it out, 30 ms after the terminator. A terminator that comes too late for
   its burst goes six bursts later (measured). How late is too late differs between calls: 65 to 95 ms before the
   burst's fall. So the engine sends the terminator by the burst line, not in its slot: at once when
   `SCT_DMR_TERM_BURSTS` (3) or more falls are left to the end of its burst, which is 120 ms or more before it, less the
   few ms by which a board's count runs behind the line. With fewer left it waits for the next superframe, at most
   `SCT_DMR_TERM_HOLD_MS`. When the voice bursts taken since the voice's start don't fill a whole superframe, it waits
   for its slot first. Its burst is then known, and that burst's fall ends the call. The count can be off when a
   frame with a burst of its own was refused, when a frame before the voice, or the voice's start, went more than
   `SCT_DMR_LATE_MS` behind the first frame's 60 ms grid, or when a chip that answers frames with 43 00 still owes one
   (ACK 0x0A for a frame doesn't count): the terminator then goes in its slot, and ACK 0x0A ends the call (`tx_early`
   counts the early ends). A late answer counts too: the chip answers an LC header 36 to 84 ms after it came, often once
   the next one went, the voice's start within 6 ms and the terminator 94 to 144 ms after it came, a burst before its
   own (measured, 24 calls). The voice's start gets an ACK 0x0A of its own up to 150 ms after it
   (`SCT_DMR_VOICE_DONE_MS`), which doesn't end the call.
6. After `codec_tx`, the return to receive (`TX_DONE`, `tx_abort`, `stop`) sends the board's `codec_rx` once,
   after WORK_MODE. A board whose codec is the chip's own (CODEC_SELECT 4) sets `codec_internal`: each of its codec
   writes (`codec_tx`, `codec_rx`, `codec_rec`, `codec_rec_end`) then goes as a TYPE 0x40 packet with a two-byte body,
   register and value, the form the boot uses for that codec.
7. `start` also sends the `tx_fields` once, after the start packet. When a transmission's `tx_fields` were the
   chip's first since its boot, the bursts of that transmission went out 0.65 ms late against the repeater's slot
   grid; every later transmission was on time, also after a change of the fields' values. Sent at start, the first
   transmission is on time too (measured through a repeater).
8. Where the inbound burst falls in the slot also depends on the codec and the modulator outputs: the chip times
   the transmission from the slot timing it receives, and its 4FSK reaches the RF through the codec's DAC. A DAC
   interpolation filter with fewer samples of delay moves the burst earlier. The MODOUT_CONFIG delay byte moves it
   later in 10.4 µs steps when it delays the output that carries the 4FSK; the other sign moved it by less than a
   sample. A board sets them with `codec_start` and `tx_fields` (section 8).

A codec write is answered by a TYPE 0x40 packet holding an `ACK_MESSAGE`. The engine skips TYPE 0x40 packets, so
the answer is never taken as a frame's answer or a NAK, OK or not. The one exception is a codec write sent through
the field access (section 8): while one waits, a TYPE 0x40 packet's `ACK_MESSAGE` is its answer.

## 6. Receive

| Report | Engine |
| --- | --- |
| DMR_CC | the burst's color code |
| DMR_SLOT_FOUND | sync family and slot: base station sync gives the slot from the TC bit, mobile sync from TDMA slot 1 or 2. Under base station sync it comes only now and then: each frame's slot is its PROP bit 7 Bit 5 is slot verified, bit 6 that earlier reports had the slots swapped: the Packet Interface's table has the two the other way round, its example and the chip have them so. Unverified reports come per CACH, then one verified after DMR_CALL_OPTION's count |
| Slot numbers, base station sync | from the TC bit and PROP bit 7 on a repeater channel only. On a simplex channel each burst goes up with `ts` 0 ([dmr-modem.md](dmr-modem.md) 2.3). A direct mode sender framed with base station sync (one burst every other slot, no CACH; a simplex hotspot may send this) gives junk in both: numbered from them, its bursts landed on the other slot and the stack dropped them. The verified flag does not tell a CACH is on air: it came once or twice a call from such a sender |
| Color code of a played call | the one reported at the call's start (its header's slot type, or the LC's that started it), kept for every voice burst the engine reports for that call. The chip reports a junk data burst now and then during a call (an idle or MBC frame, with base station sync about one a call), and its slot type carries a junk color code: taken for the call, every later burst went to the stack as another color code's and was dropped |
| DMR_SLOT_FOUND, base station sync | also `DMR_EV_SLOT_TICK` with the slot from the TC bit (`ts` 0 with no CACH on air). A repeater's idle output reports no frames, so these keep it counted as up while a transmission waits for the verified report. The tick carries `DMR_TICK_CC_OTHER` once two DMR_CC or DMR_SLOT_TYPE reads in a row gave the same other color code (one alone can be a misread as a signal comes up; a burst can report both, so the reads between two burst marks, DMR_SLOT_FOUND or NEW_EVENT 1, 4 or 5, count as one), until the channel's is read twice with the board's carrier present (a lone read of another code between them doesn't count, two of the same do). A sync or carrier loss, or a receive restart, starts that count again, because the chip reads color codes from the noise as an outbound ends. A move to another frequency (`rx_moved`) forgets the other outbound. The board's carrier back `SCT_DMR_CR_LATE_MS` or more after a loss is a new outbound, and its ticks count until another color code is read in it, since the chip's first read can come 300 ms late. A carrier back after this radio's transmission is the outbound that was there before, unless the carrier had been lost `SCT_DMR_CR_LATE_MS` or more when the transmission began (a wake-up) |
| A voice burst the engine plays, base station sync with the CACH on air | also `DMR_EV_SLOT_TICK` for its slot, when played on time, within a quarter of its 60 ms frame (not caught up after a stall, nor held for its voice frames): the chip reports no slot during a call, so what waits for a slot (a Tier III disconnect) would wait for the call's end |
| AT bit, base station sync | bit 3, the AT bit of the CACH, kept for the slot its TC names; each slot tick after it carries it (`DMR_TICK_AT_KNOWN`, `DMR_TICK_AT_BUSY`), on a repeater channel only. Once the slot is verified the chip reports a CACH only when it differs from one reported before, so a reading stands until the next report. The Packet Interface document doesn't say which earlier report it is compared with: an idle report also ends the other slot's busy, so a slot withdrawn from random access ([dmr-trunking.md](dmr-trunking.md) 7) doesn't stay busy. A busy reading not reported again for 1 s (`SCT_DMR_AT_BUSY_MS`) is dropped, and the slot counts as not read: if the idle report was lost, no other would end it, and a Tier III request would time out. A verified report with the inverted flag swaps the two readings; a restart of the receiver, a lost sync or carrier and a transmission forget them. The conventional channel check doesn't use them (the stack's own, the same on every modem) |
| Color code, base station sync with no CACH | the chip also decodes the empty slot of a direct mode sender framed with base station sync, and reports noise there as frames with junk color codes, LC headers among them. With a color code to match (`set_cc_filter`), a frame of another color code neither starts a voice call nor keeps the carrier counted as heard: such a header started a second call, and its made-up voice bursts went to the stack |
| NEW_EVENT 1 | the next frame is reported with its CRC failed |
| NEW_EVENT 8 or 13 | `SYNC_LOST`; receive voice stops. With `slot_sync`, NEW_EVENT 8 (slot 1) or 17 (slot 2) while the other slot carries a call ends only the lost slot's voice |
| NEW_EVENT 14 or 15 | counted (`rx_unsupported`): a call the chip can't play |
| DIGC_DATA_FRAME | a burst event to the stack |

- LC kinds are reported with `lc_valid` and 9 bytes. A voice burst's LC (PROP bit 4, a superframe's embedded LC)
  is reported as a voice burst with the LC embedded, as a burst-level modem reports it, so the stack takes the call
  as a late entry. Reported as a header, the call showed as heard from its start. The chip reports a call's LC once (a
  header or the first embedded LC), not each superframe. After a change from one slot to the other, nothing more came of
  a call on the slot left, its terminator included. Locked to one slot of a repeater, the chip did report the LC and the
  terminator of a call on the other, never its voice frames, so code must not count on either. On `rx_call_ended` (a slot or channel change, digital monitor off, a fade) while it still plays a call, or
  cut one within `SCT_DMR_REJOIN_MS` (the chip can answer the new slot lock first), the engine ends the calls it
  plays and restarts the receiver. A call still on the air comes again with its LC, which the stack takes as a late
  entry. Without the restart the rest of the call stayed silent, and a call kept on a slot the channel left played on
  after it ended.
- CSBK, MBC header, MBC continuation and data header come with the CRC the chip already checked (an MBC continuation
  as 12 octets with the CRC zeroed). The engine rebuilds the CRC-CCITT with its mask (none for an MBC continuation), so
  the stack sees 12 bytes as from a burst-level modem. An MBC's CRC is in its last block (LB set) and covers every
  continuation: a continuation before the last goes up as its 12 data octets, and the last block's CRC is rebuilt over
  all of them. This assumes the chip passes a middle continuation as 12 data octets. A PI header comes the same way
  (10 bytes, mask 0x6969). A frame with PROP bit 6 (or after NEW_EVENT 1) goes up with its CRC failed, the CRC rebuilt
  inverted so the stack's own check fails too and the same octets give the same 12 bytes. Without byte 3 bit 5 the chip
  drops such a frame with no report: a trunked control channel whose CSBKs all fail the standard CRC looked silent, so
  Accept invalid CRC had nothing to accept. Of the PROP bit 6 frames only a CSBK or MBC block goes up, and only while
  no call plays (on the frame's own slot, with a CACH); the engine drops the rest, as the chip did. A dropped frame
  still takes its NEW_EVENT 1, so the next frame keeps its own check. Framed with base station sync and no CACH, the empty slot
  between a direct mode call's bursts comes up as such frames, and passed up they stepped the call's burst count.
- The chip reports a voice call by its header (each repeat, when the board has DMR_CALL_OPTION report them), or by
  the first superframe's LC on a late entry. From there the engine reports a voice burst without payload every
  60 ms, from burst A (a late entry's LC is burst A itself), at most 4 catching up at once, until the terminator,
  sync lost or carrier lost, or until a board that reports its carrier (`sct_dmr_carrier`) sends `CARRIER_READY`
  lost, which then also reports sync lost: on a weak signal the chip missed every terminator and said sync lost only
  about 2 s later (measured), and the stack held the call that long. After a header, the bursts are counted half a slot after their time on air (burst A at 90 ms): the terminator comes 61 slots after the last header, and a count on the slot boundary reported a 61st burst when the terminator's report came a little late. None is reported for 210 ms after a header (`SCT_DMR_HDR_HOLD_MS`), and the ones due by then (A, B, C) go together: the chip misses a header of the lead-in now and then, and bursts counted in the gap before the next header were too many. A repeated header starts the count again, and so does a PI header before the first voice burst: an encrypted call's burst A comes a burst after its PI header, not after the last voice header (issue 1731); a superframe's LC
  during the call doesn't. The call's own LC from a superframe isn't reported at all: it brings nothing new. A
  different LC (a new talker without a header) takes the place of the next voice burst, and the count goes on from
  it. The stack holds the call as on other modems.
- The chip counts no slots, so the engine gives each burst event a slot count of its own (the `DMR_EV_BURST_RX`
  arg, [dmr-modem.md](dmr-modem.md)): one per 30 ms on a running clock, odd on TS2, rising on each slot. A frame the
  chip reports counts from its time on air. The voice bursts of a call, and any frame on that slot while the call
  runs, step by exactly one burst from the header or LC that started the call, even when a stalled task sends several
  together or gives up catching up. The stack then neither drops them as the other slot's nor reads a gap as lost
  bursts, and a privacy or AES call's key stream stays in step. A stall longer than the received frame ring holds
  (about 640 ms) still drops frames without telling the stack. With an event counter instead, every other voice
  burst landed on the other slot and was dropped.
- An LC after NEW_EVENT 1 (with PROP bit 6 the engine drops it, as above) starts no call and isn't kept as the call's LC. A header
  goes to the stack with its CRC failed and `lc_valid` false, which the stack ignores; a superframe's LC is dropped; a
  terminator, named by its slot type, still ends the call (also `lc_valid` false). The
  call starts from the next LC the chip reports, a superframe later at most, as a late entry. Kept, that LC would
  hold back the chip's next report of it as a repeat, and the call would never show.
- An embedded LC whose checksum fails is not reported, with byte 3 bit 5 set too: of a call joined late whose embedded
  LCs all fail, only the terminator comes (measured). Accept invalid CRC has nothing to accept there, so such a call
  plays only from its header.
- After a data header with A set (response requested), the chip reports every data block as a confirmed one: it clears
  the 9 bits it takes for the serial number's CRC-9 (octet 0 bit 0 and octet 1) and keeps the rest. In a confirmed
  packet PROP bit 6 marks a doubtful block, good ones among them, and the serial number (kept) places it (`dmr-data.md`
  12.3). In a defined short data packet with a response requested (an ETSI text message asking for an ACK) those bits
  are user data instead, so its CRC-32 fails. The same message without A decodes. No setting in the Packet Interface document
  changes this. The stack recovers the bits of a rate 1/2 packet of up to 3 blocks (`dmr-data.md` 5.2); a longer one
  is lost. Some chips also fail such a packet's last block (PROP bit 6): outside base station sync without a CACH, the
  engine passes a failed data block to the stack, which checks the packet's own CRC-32.
- A repeater's outbound brings both slots' frames in turn, idle bursts too when DMR_CALL_OPTION byte 3 reports
  every idle frame (the stack takes a repeater as up only for a moment after its last burst). Each frame goes to
  the stack in its own slot, and each slot's call has its own voice bursts, from its own header or LC to its own
  terminator: a call starting in one slot while the other's runs neither restarts nor ends that one. A control,
  idle or data burst (its CRC good, the channel's color code) on a slot whose call is played ends that call, as a
  slot carries one burst at a time: its terminator was missed, or the call was a lost slot's under this label.
  Otherwise its voice bursts went on with nothing on the air to end them.
  With `slot_sync`, after a slot's sync loss beside a call on the other slot, the chip can report the lost call's
  terminators labeled with the other slot (measured, with the site's bursts all on their own slots). For 2 s from
  the loss (`SCT_DMR_OTHER_LC_MS`; each such terminator starts it again), a terminator with the lost call's LC and
  not the other slot's call's goes to the stack in the lost call's slot, also once the other slot's call has ended;
  its header or superframe LC so labeled is dropped. The lost slot's call coming back on its own label, a receiver
  restart for a retune or a new configuration ends the window; the restart after the stack ends a call
  (`rx_call_ended`), a later loss of the whole receiver's sync or of the board's carrier, or a transmission doesn't. So does the other slot's own call with the
  same LC (one talkgroup on both slots) ending on its own terminator, as the two can't be told apart. Without a loss, a frame goes to the slot it is labeled with. The
  match is on the LC alone, so a new call with that same source and destination on the other slot within the window
  is missed until it ends.

## 7. Voice on the baseband (`CAP_MODEM_VOICE`)

A board whose baseband plays and records the voice sets `CAP_MODEM_VOICE` (`hal/board.h`). The core then gives the
DMR call a voice sink and source that do nothing: no PCM, no vocoder, no `board.vocoder`. Consequences:

| Feature | With `CAP_MODEM_VOICE` |
| --- | --- |
| Voice calls, data, CSBK, SMS | work: the modem takes and reports bursts in their slots |
| Privacy (voice bit scrambling) | nothing to work on |
| Call recording, voice prompts in a call | nothing to work on |
| Hotspot voice | the frames go through the MCU for the hotspot (7.5) |
| The store-and-forward repeater | needs the AMBE frames on the MCU in every call (not written, section 10) |

The board turns those switches off in its `config.mk` ([build-config.md](../build-config.md)).

The speaker: the core opens the board's receive audio (`hal_radio_t.audio`) while it plays a DMR call (RDMR_RX), as
it does for an FM signal, and closes it at the call's end; a call it doesn't play (RDMR_RX_OTHER) and a hotspot don't
open it. The board routes its speaker to the baseband's voice in DMR. Beeps have no PCM path either; such a board plays
them through `beep_tone` ([radio-features.md](radio-features.md) 4). Where that tone shares a line with the baseband's
modulation, a beep during DMR TX goes on air and the bursts under it don't decode. Such a board sets
`CAP_BEEP_NOT_ON_AIR`: the core plays the short talk permit before the key-up, in the stack's permit hold.

The vocoder's frames can be routed through the MCU. The driver uses this for two cases with the DMR side stopped:
playback (7.1) and the encoder's frames for another air mode's transmission (7.2). The hotspot routes them in a DMR
call (7.5); other DMR calls keep the chip's own routing.

| Item | What is known |
| --- | --- |
| Routing | `VOCODER_IO_SET` (0x3E, control, one byte): bit 6 the modulator takes frames from the MCU, bits 5-4 the encoder's output to the modem (00), the MCU (01) or both (10), bit 3 the decoder takes frames from the MCU, bit 2 the demodulator's frames also go to the MCU. 0 restores the normal path. Sent at any time, so it can be set per call |
| Transport | `CHAN_D` (0x01): `01 LEN data`, a whole number of 9-byte frames, one frame per 20 ms. The chip sends its frames as reports and wants no answer: the demodulator's with TYPE 0x30 (far, read bit), and with bit 3 set TYPE 0x20. Frames from the MCU go with TYPE 0 and are answered |
| Block size | In DMR receive the chip reports 36 bytes (four frames, 80 ms). A control `CHAN_D` with length 0xFF and one control byte sets it: bit 1 set selects 27 bytes (three frames, one DMR burst), clear 36; `01 FF 00` selects 36 |
| Frame content | The 72 bits of the DMR air interface's AMBE frame, FEC included, in air order: a received call's frames matched the frames sent, byte for byte, but for bit errors on the air. So a DMR or NXDN stack hands the chip the same 9-byte frames it carries, with no bit mapping |
| Receive, MCU in the loop | 0x0C (bits 3 and 2): the demodulator's frames go to the MCU, and the decoder plays what the MCU sends. Checked on a radio: during a received call of silence frames the speaker played speech fed as `CHAN_D`. With 0x08 alone the chip answers the frames but plays the call's own; with 0x04 alone it plays the call and copies its frames to the MCU |
| No DMR call | With no call in progress the chip refuses `CHAN_D` under 0x0C, and under 0x08 alone it answers but plays nothing. It plays with the vocoder looped back (below) |

### 7.1 Playback with the DMR side stopped

A voice mode the baseband doesn't demodulate (NXDN, [nxdn.md](nxdn.md) 5) hands its 72-bit frames to the modem's
optional `play_begin`, `play_frame` and `play_end` hooks (`hal_dmr_modem_t`). The driver accepts `play_begin` only
while its DMR engine is stopped and the chip is booted; a DMR start ends a playback first.

| Step | Packets |
| --- | --- |
| Begin | DMR: `CARRIER_READY` 0, `WORK_MODE` 00 00 00, `PROCESS_MODE` 2; then DMR: `WORK_MODE` 03 03 00 (the vocoder looped back on itself); then control: `VOCODER_IO_SET` 0x08 |
| Frames | control: `CHAN_D` with 36 bytes, four frames (80 ms), sent as the fourth frame arrives (`play_blocks` counts them) |
| End | a partial block padded with the silence frame and sent; control: `VOCODER_IO_SET` 0; DMR: `WORK_MODE` 00 00 00 |

In a ring session (section 8.2) the play leaves the chip's receive as it is, so the ring keeps the channel:

| Step | Packets |
| --- | --- |
| Begin | control: `VOCODER_IO_SET` 0x0C, `CHAN_D` 0xFF 0x00 (blocks of four frames), MEMORY_RW 0x3D61 = 0x000C and 0xF006 = 2 |
| Frames | control: `CHAN_D` with 36 bytes and the same two MEMORY_RW writes (the chip clears both on its own events); the first block also writes MEMORY_RW 0x2A93, 0x2A96 and 0x36CE = 0 |
| End | the held frames, padded with the silence frame, then one silent block; then as above, with MEMORY_RW 0xF006 = 0 and no work mode change while the ring runs |

The chip plays a ring play's blocks from two buffers in turn, one each 80 ms, from the play's begin; a block written
while its buffer plays garbles both blocks. The driver holds the frames (`PLAY_Q`, 16) and starts at 12 (`PLAY_START`,
past one YSF burst of five), sends the first two blocks together, then one block 5 ms (`PLAY_SYNC_MS`) after each
36-byte `CHAN_D` report the chip sends as it starts a block (the second report after the opening pair). A block short
of frames is padded with silence (`play_late`); a frame past a full queue drops the oldest (`play_lost`). Checked on a
radio: NXDN at 4800 and 9600 played clean speech, and a fixed 80 ms clock instead of the report gave garbled calls at
4800, where the chip's delay in applying a block varies from call to call.

0xF006 = 2 has the decoder take a frame every 20 ms; 0x3D61 holds the `VOCODER_IO_SET` value the decoder reads. A
ring that starts during a loop-back play takes the play over the same way. Checked on a radio: NXDN at both rates
decoded from the ring as well as with no play while the chip consumed every block.

Checked on a radio: speech frames from a bench NXDN call played at the speaker, and the same call carrying silence
frames left the speaker at its noise floor. Outside a ring session blocks go as the frames arrive, at the air rate,
and the chip keeps them in order. The core opens the speaker path as for a played DMR call.

### 7.2 Encoder to the MCU

A voice mode the baseband doesn't modulate (NXDN, [nxdn.md](nxdn.md) 6) takes its 72-bit frames from the modem's
optional `rec_begin`, `rec_frame` and `rec_end` hooks (`hal_dmr_modem_t`): the chip encodes the microphone and hands
the MCU the frames, which the MCU's own modem sends. The driver accepts `rec_begin` only while its DMR engine is
stopped, no playback is on and the chip is booted; a DMR start ends a recording first, and a playback is refused
during one.

| Step | Packets |
| --- | --- |
| Begin | the board's `codec_rec` writes; control: `CHAN_D` `FF 00` (36-byte blocks) and the board's `VOCODER_SEL` start field, if it has one; DMR: `CARRIER_READY` 0, `WORK_MODE` 00 00 00, `PROCESS_MODE` 2; in a ring session the ring's receive (section 8.2); DMR: `WORK_MODE` 03 03 00; control: `VOCODER_IO_SET` 0x10; in a ring session DMR: `CARRIER_READY` at the ring's value |
| Frames | the chip reports `CHAN_D` with TYPE 0x20, 36 bytes (four frames) every 80 ms, and wants no answer. The driver keeps the last 8 frames; a full ring drops the oldest (`rec_lost`). `rec_frame` takes the oldest, one per 20 ms of air |
| End | control: `VOCODER_IO_SET` 0; DMR: `WORK_MODE` 00 00 00, or in a ring session the ring's receive; the board's `codec_rec_end` writes |

The encoder reports only in the looped-back work mode (`03 03 00`) with `VOCODER_IO_SET` 0x10 and a digital vocoder
selected; the receive work mode never encodes. On an SCT3288 an FM channel's set-up leaves the analog vocoder
selected, so the board's digital `VOCODER_SEL` goes at the encoder's start, and at a ring session's start too. The symbol ring holds its requests while the encoder runs
(`sct_dmr_recording`): its re-arm writes the receive work mode into 0x1072, which stops the encoder. No call is started, so the chip's modulator stays idle and keys nothing. The loop-back plays the
encoded microphone on the codec's outputs, so a board whose codec output reaches the RF chip's modulation mutes it
with `codec_rec` (`sct_dmr_port_t`) while the encoder runs. Checked on a radio with the outputs left on: the over
carried about 2 dB more FM audio below 2 kHz and the off-air receiver lost sync. With them muted, NXDN at 4800 bit/s
decoded off air with no CRC failures, every frame the chip's. The core calls `rec_end` once the transmitter is off
(`tx_clear`): `codec_rec_end` restores those outputs, and an End at the release, with a queue of samples still going
out, corrupted the last two frames of a 9600 bit/s over.

### 7.3 PCM stream to the MCU

A board with no PCM path of its own (`BOARD_NO_PCM`) whose baseband can carry the microphone and the speaker as PCM
sets `BOARD_MODEM_PCM` ([build-config.md](../build-config.md)). The full-rate voice codec on the MCU (P25's,
[p25.md](p25.md), and YSF VW's, [ysf.md](ysf.md) 5.5) then runs on the modem's optional `pcm_start` and `pcm_stop`
hooks (`hal_dmr_modem_t`, `core/radio/radio_imbe.c`), in a block of the running mode's memory: the chip
sends each 20 ms microphone block, the callback turns it into a speaker block, and the chip plays that. The radio core
opens the board's speaker path for a call heard (`radio_p25_modem_pcm`), as for NXDN on a modem that plays the voice. The driver
accepts `pcm_start` only while its DMR engine is stopped, no playback or recording is on, and the chip is booted; a
DMR start ends the stream first. A board gives the data memory word of the chip's PCM switch in `pcm_ctl`
(`sct_dmr_port_t`), or, without one, the `VOCODER_IO_SET` value of the chip's own microphone recorder in
`pcm_rec_io`; both 0 means no stream.

The recorder (`pcm_rec_io`, bit 0 of `VOCODER_IO_SET` with bit 7 clear) runs in the looped-back work mode
(`WORK_MODE` 03 03 00) with no call. The chip sends each 20 ms block of its decimated 8 kHz microphone input in the
same report as the switch's (field 0x00, TYPE 0x20, `00 A0` and 160 words, LSB first), 50 a second. It sends no
speaker requests: the stream is the microphone only. Begin sends the same packets as with the switch, with
`WORK_MODE` 03 03 00 and `VOCODER_IO_SET` `pcm_rec_io` in place of 03 00 00, 0 and the switch write; End sends
`VOCODER_IO_SET` 0 in place of the switch write.

A board whose chip can also play the MCU's blocks without the switch gives that `VOCODER_IO_SET` value in
`pcm_play_io` (bit 7 on the SCT3288). Playback and the recorder share the chip's buffer, so the driver runs one at a
time: playback outside a transmission, the recorder from `pcm_tx(true)` to `pcm_tx(false)`. Playback sends no
microphone. The chip asks for a block (field 0x00, one byte) only after it has taken one, so the driver sends a silent
block when playback starts, and each request runs the callback on a silent microphone; the block it makes answers the
request. Begin and each return to playback send `VOCODER_IO_SET` `pcm_play_io` and the silent block.

| Step | Packets |
| --- | --- |
| Begin | DMR: `CARRIER_READY` 0, `WORK_MODE` 00 00 00, `PROCESS_MODE` 2; DMR: `WORK_MODE` 03 00 00 (full duplex, modulator idle, no loop-back); control: `VOCODER_IO_SET` 0; control: `MEMORY_RW` (0x3F) of `pcm_ctl` to 3 (bit 0 the microphone to the MCU, bit 1 the MCU's blocks to the speaker) |
| Microphone | a report (TYPE 0x20) of field 0x00: `00 A0` (160 words) and the samples, LSB first |
| Speaker | the chip asks for each block with a report of field 0x00 and one byte. The MCU answers with a control write (TYPE 0) of field 0x00: `00 A0` and the samples, MSB first, and one pad byte. One block per request: a second write before the chip took the first replaces it, and both are lost. With `pcm_ctl`, a request within 5 ms (`PCM_SPK_MIN_MS`) of the previous write waits (`spk_held`) and gets its block at the first poll after that window. A request for the half just answered is still turned away |
| Transmit | `pcm_tx(true)`, from before key-up to after release: the board's `codec_rec` writes (7.2) and `rec_fields`, once. With `spk_pull`, switching between receive and transmit also clears any pending callback speaker block or request (resetting the expected half when an unanswered request is dropped) while keeping the `PCM_SPK_MIN_MS` double-write guard |
| Release | `pcm_tx(false)`: the board's `codec_rec_end` writes and `rec_end_fields` |
| End | control: `MEMORY_RW` of `pcm_ctl` to 0; DMR: `WORK_MODE` 00 00 00; during a transmission, then `codec_rec_end` |
| Chip restart | the switch clears: the driver sends Begin again, after `codec_rec` during a transmission |
| Stall | no microphone block or speaker request for 200 ms (`PCM_STALL_MS`): the driver sends Begin again and counts `pcm_stalls` and a miss (section 11). The third stall in a row is a stream fault: the driver then sends nothing more and leaves the stream to the restart |
| Speaker stall | in a transmission on the board's speaker feed (`spk_pull`), no block taken for 100 ms (`SCT_DMR_SPK_STALL_MS`) while the microphone's still come: the driver writes `pcm_ctl` again and counts `spk_stalls`. After two such writes with no block taken (`SCT_DMR_SPK_SWITCHES`), the next stall sends the stream's whole setup (Begin) instead and counts `spk_setups`. The carrier has no modulation meanwhile. The board ends the transmission (`tx_failed`) only after 600 ms |

In this work mode the codec's outputs carry more than the MCU's speaker blocks. Where those outputs also feed the RF
chip's modulation, the room's sound went out with a transmission at about three times the normal deviation while the
callback wrote silence. The full-rate voice path therefore calls the optional `pcm_tx` hook (`hal_dmr_modem_t`) for each
transmission on the stream's microphone, and the driver mutes the outputs with the record path's codec writes. A board
whose modulation input is the chip's own DAC mutes it with control fields instead (`rec_fields`, `rec_end_fields`,
`rec_field_count` of each), for example `DIGI_SPK_GAIN` 0: the looped-back work mode plays the microphone on the DAC,
and over an air modem's symbols the sum dropped about one P25 LDU an over.
Receive keeps the outputs, since the speaker plays the stream. A DMR start clears the transmission with the stream.

A speaker block made before its request waits for it; a request before the block is answered by the next block
made. The counters are `pcm_mic`, `pcm_spk`, `pcm_spk_lost` (made, replaced before a request) and `pcm_spk_wait`
(`sct_dmr_stats_t`).

The callback runs on a task of the board's own (`pcm_wake` and `pcm_wait`, `sct_dmr_port_t`; without them
`pcm_start` fails): an IMBE block takes about 8.5 ms on a GD32F303, too long for the 2 ms packet poll. The driver
wakes the task for each microphone block, and the task calls `sct_dmr_pcm_run`, which runs the callback without the
driver's lock, so packets keep flowing. The task runs below the one that polls the packets and feeds the modulator:
at the same priority the two take turns a tick at a time, and a poll held off past the modulator's look-ahead would
leave the modulator without symbols. A microphone block that arrives while the callback still runs is dropped
(`pcm_mic_lost`). `pcm_stop` waits for a running callback to end, so the caller's buffer is free when it returns.

### 7.4 NXDN on the NXDN image (`sct_nxdn.c`)

On an SCT3288 the chip can run NXDN itself from its second image (section 2): air interface, FEC, SACCH superframe
and voice, both ways. The MCU sees layer 3 messages only; the driver is the board's `hal_nxdn_modem_t`
([nxdn.md](nxdn.md) 7.1). The modem's `begin` asks the board for the NXDN image and `end` for the main one; the board
resets and boots the chip in its link task, drops the DMR engine's packets meanwhile and restarts the DMR engine after.
Packets keep the frame and field layout of section 3; most go with TYPE 0x06.

| Step | Packets (TYPE, fields) |
|---|---|
| After the boot | the board's set-up (codec, vocoder paths and levels, equalizer filters, demodulator words), then 0x03 `47 40 00 00 00 00`; 0x06 `2f 01`; 0x00 `46 00 02`; 0x06 `19 00`, `18 00 00 00`, `1a 02`, `77 00` (any RAN: the engine filters), `2b` (1: 4800 bit/s, 0: 9600), `18 01 00 00`, `19 02` |
| A received frame | TYPE 0x30, `77 RAN 43 PROP 00 LEN payload`: payload[0] the LICH (7 bits), payload[1] the SR. LEN 30: FACCH1 messages at payload[10] and [20], in the halves the LICH names; PROP bit 5 and bit 4 flag a failed CRC in each. LEN 23: one message at payload[1] (LICH 0x48/0x49/0x4e/0x4f) |
| The superframe's SACCH | `77 RAN 43 00 00 0A kind <9 bytes>`, once all four parts arrived |
| Transmit | 0x06 `77 RAN`, `18 02 00 00`, then one frame per request: two preamble frames (LICH 0x48, message 0x0F), the header (`43 f0 00 1e`, LICH 0x40, SR, VCALL at [10] and [20]), voice frames (LICH 0x56; the chip adds the voice), TX_REL (LICH 0x48); then `18 00 00 00`, `77 00`, `18 01 00 00` |
| A request | `43` alone with TYPE 0x20: the chip took the last frame and wants the next. None for 1 s ends the transmission |

The chip does no group or unit filtering: every call comes through and the engine applies the squelch. No signal for
400 ms ends a call without its release. Unverified on a radio: the report layout, the transmit frames' payload bytes
2-9, the voice frames' content and the modulation level the RF chip needs at each rate.

### 7.5 Voice frames through the MCU (`voice_frames`)

`hal_dmr_modem_t.voice_frames` takes a mode. The driver sets the route from the mode and the transmit state, and
resends it only when it changes; `01 FF 00` goes ahead of each nonzero value.

| Mode | Used by | Receive | Transmit |
| --- | --- | --- | --- |
| `HAL_VF_RELAY` | the hotspot, for its session; a test's voice copy (debug link setting 40, [debuglink.md](debuglink.md)) | 0x04: the frames go into the received voice bursts, and the chip still plays them | 0x40: the queued bursts' frames go to the modulator |
| `HAL_VF_CODEC` | a channel with privacy or an AES key (`radio_sm`) | 0x0C: the frames go into the voice bursts, and the decoder plays only what `play_frame` gives it | 0x50: the encoder's frames come to the MCU (`rec_frame`), and the queued bursts' frames go to the modulator |
| `HAL_VF_REPEAT` | a single frequency repeater's role ([sfr.md](sfr.md) 4), section 7.6 | 0x44, as while it transmits: the frames go into the received voice bursts | 0x44: the queued bursts' frames go to the modulator |
| `HAL_VF_OFF` | everything else | 0 | 0 |

| Step | What the driver does |
| --- | --- |
| Receive | The 36-byte `CHAN_D` reports go into a ring of 32 frames (full: the oldest is dropped, `vf_lost`). Each voice burst reported takes three frames from the ring for its payload; the burst waits up to 120 ms for them (`VF_RX_WAIT_MS`: one 80 ms block, as the chip reports four frames a block and a burst takes three, plus 40 ms for the chip's delay; 70 ms worst case measured on a radio), and a short ring fills the rest with the silence frame (`vf_rx_short`). A filled burst moves every later frame of the call to an earlier position: basic privacy, one key for every frame, hides it; AES, whose keystream is per frame, plays noise (issue 1731). Locked to one slot of a repeater, the chip still reports a call on the other but no frames of it, so that call's bursts take none from the ring and carry the silence frame. A call with no slot number yet takes the frames until the locked slot has a call of its own. In codec mode, `play_frame` collects four frames into one `CHAN_D` block for the decoder (`play_blocks`) |
| Transmit | From `tx_begin`. Each queued voice burst puts its three frames into the ring. At the first voice burst two 36-byte blocks go to the chip, then one each 80 ms; a short ring pads a block with the silence frame (`vf_tx_short`). In codec mode, the encoder's `CHAN_D` reports fill the `rec_frame` ring instead of the receive ring |
| End | back to the receive route at the end of the transmission; 0 when the mode is off or the engine stops. A mode change clears both rings |

Checked on a radio. Relay: a bench call's frames reached the host bit for bit in order, and the frames a host sent were
heard on air bit for bit in order. Codec: a basic privacy over, descrambled, matches a clear over; a received privacy
call's frames all reach the decoder; an AES over carries the PI header and its frames. Debug link:
`sct_vf=io,rx,rx_short,tx_blocks,tx_short,lost` and `play=blocks,lost,late` (section 8).

### 7.6 Repeater role: both ways at once (`HAL_VF_REPEAT`)

The chip runs in full duplex (WORK_MODE 3) from the start of the role to its stop, so a transmission changes nothing
for the receiver. A second receiver of the board stays on for it ([sfr.md](sfr.md) 3 item 8). Measured on a radio, with
a recording of what went on the air:

| What the chip does | What the driver does |
| --- | --- |
| One slot clock serves both ways. DMR_CALL_SLOT 0xC2 (transmit, aligned, slot 2) puts a burst 30.5 ms after the talker's. 0x82 leaves it on the chip's own clock | aligned while a talker is heard (`DMR_TIMING_ALIGNED`), else its own clock, and always for a repeat on another band (`sfrConfig_t.otherBand`), where each new search took the transmission along. No WORK_MODE at a key-up: the frames go once the slot is answered |
| The modulator takes the MCU's voice frames only behind a voice LC header. Behind a voice start alone it takes none and sends silence for the whole call | a call that comes without its header (joined late) gets one, made from its embedded LC |
| It wants the voice in blocks of four frames, ahead of the bursts, and puts one silent frame before a call's first | `voice_ahead` 3: the runner has three voice bursts in before the call's header goes out. The first voice burst waits until its two blocks are queued. Every frame goes out one place later in the superframe, so a call encrypted frame by frame isn't repeated ([sfr.md](sfr.md) 3 item 8) |
| It ends a call's voice with the superframe, then sends the terminator. With no more frames it sends silence | the end of one call and the start of the next are kept apart in the ring of frames, so a block never takes the next call's. Calls and gaps follow each other in one transmission, so its bursts aren't counted (section 5, step 5): the terminator goes in its slot, 115 to 141 ms before the end of its burst (measured) |
| It looks for a talker once CARRIER_READY goes from lost to ready, and after a call not again until then | lost goes out with the call's terminator, not after `SCT_DMR_CR_HOLD_MS`: a reply can come sooner |
| It reports each burst of a data call, but a voice call's LC only once | while ours go out, the board reads the carrier only in between: a gap of 125 ms, more than `SCT_DMR_CR_LATE_MS`, was no new talker, but the search for one lost five bursts of a data call. So the bursts reported count as the carrier too, for the late carrier and for the hold |
| Each new search stops what it sends for 180 to 240 ms and starts the superframe again. A frame it holds by then stays in it, and from there on each frame goes out in the next one's place | the search waits until the chip holds no frame. Two terminators end a voice call, and the rest of a hang time passes without a burst, after data as well. A beacon's idle bursts stop once a carrier is there |

So a reply within about half a second is joined late: its first 0.3 to 0.7 s are lost, the rest is repeated. A call is
repeated about 0.45 s behind the talker. Its voice frames go out as they were heard, bit for bit.

Every burst goes out with the mobile station sync (`ms_sync_only`): the role's framing is that one whatever the
channel asks for.

In full duplex the codec's left channel plays the received voice and its right one carries the modulation. A board
whose left output reaches the RF chip's modulation mutes it for the role (`codec_repeat`, section 8).

The first voice call after the chip's start begins with one or two garbled frames (20 to 40 ms), the later ones don't.

Not checked on a radio: confirmed data and its answers, an inbound slot 2, the idle beacon, a talker that uses the
direct mode sync of a TDMA slot.

### 7.7 The vocoder on other signals (`sct_dmr_codec_route`)

The encoder takes the codec's left input, the decoder plays on its left output data, whatever the board has on those pins. A
board may move them with codec writes: to encode what its receiver hears, or to modulate its transmitter with the decoded
voice (crossband repeat between FM and DMR, [radio-features.md](radio-features.md) 2.3). `sct_dmr_codec_route` sends the
writes and repeats them after a start, as a chip that was reset has lost them. The driver does nothing else: a call is
sent and received as always.

## 8. Board glue

| Board part | Notes |
| --- | --- |
| Bus | the parallel port is bit-banged on GPIO where the board wires it to plain GPIO: data direction per transfer, strobes with a short settle, reads while HOBIB says data waits |
| Reset | supply on, strobes idle, boot strap, RSTN pulse, then the chip's start-up time (about 0.7 s) |
| Boot block | RadioFoundry's own, built into the image (section 2) |
| Modem task | shared (`sct_board.h`): boots the chip, restarts one that stopped answering (section 11), polls the link every 2 ms under the lock the engine sends under (`sct_link`, each packet to the board's hook, then `sct_dmr_packet`), then calls `sct_dmr_poll` and the identity step. The board gives its link, its port, its stack and priority (its own `RTOS_TASK` of `sct_board_task`, [`rtos_static.h`](../../core/app/rtos_static.h)) and hooks for what only it does: a second image, a step before or after the poll, a step every pass. The port's send, ready, lock and unlock and the field slot are shared too |
| Air task | shared (`sct_board_air_task`, `CONFIG_AIR`): polls the air tap and the soft modem (`sct_air`) every 2 ms while a session is open, else every 20 ms. A frame's receive hooks can take several ms (an NXDN call's start reads the codeplug), too long to hold the chip's link, so the task has a lock of its own (`sct_board_air_lock`), which the board's tap configuration takes too. The symbol ring's reads (`sct_board_ring_*`) go under the link's lock. The board gives the stack and priority |
| Vocoder task | shared (`sct_board_vocoder_task`, `CONFIG_IMBE`): runs `sct_dmr_pcm_run` when the PCM stream wakes it (`sct_board_pcm_wake`, `pcm_wait`), just below the modem task's priority, so the poll and the air task preempt an encode |
| `rec_fields`, `rec_end_fields` | control fields sent with `codec_rec` when the PCM stream records the microphone, and their undo after, such as the chip's speaker gain set to 0 where the looped work mode would play the microphone into the modulation |
| Debug link | the CHIP_REG chips (`sct_board_chip_reg`, `chip_reg_bytes`): `SCT_BOARD_CHIP` (5) the fields, page the packet TYPE and register the field ID, page 0xFF the report log (below); `SCT_BOARD_CHIP_OPTION` (6) the bytes of DMR_CALL_OPTION. The view lines (`sct_board_view_line`), after the board's own in its section, at fixed positions (a line a build lacks reads `<key>.built=0`, one the board lacks `<key>=none`): `sct_boot`, `sct` (the engine's counters; `b` the board's burst count, `e` the port's burst edges), `pcm`, `rec`, `play`, `sct_vf`, `ring`, `sct_nxdn`, `sct_tx_early` |
| SPI chip | shared power-up, reset, start pulse and SPI bus from a const table of the board's pins (`sct_spi_pins_t`), on a platform with an SPI master |
| Health | the host port is polled, so no interrupt can be lost; `hal_dmr_modem_t.health` counts the same harm seen from the driver. `stalls`: transmissions with frames sent that ended on the drain time-out with no packet from the chip meanwhile. `stuck`: received voice bursts skipped because a poll came too late for the four bursts one poll catches up (a stalled task). The first one's four words: the transmission state, its queued frames, the last event and NAK codes |
| `call_option` | DMR_CALL_OPTION, all five bytes but the traffic mode and the failed-frame report (byte 3 bit 5), which the engine sets: how the chip is wired (who keys the RF, baseband or IQ, squelch by the chip), CACH count and LC header repeats, which repeats are reported (every LC header and terminator, section 3) |
| `report_field` | REPORT_FIELD bits added to the engine's 0xE1 |
| `start_fields` | more start fields, such as MODOUT_CONFIG, DMR_OFFSET and the squelch's SQ_LEVEL, with calibrated values where the radio's calibration has them. Without calibration the board sends the factory default |
| `codec_tx`, `codec_rx` | a codec write at the start of a transmission and its undo on the return to receive, such as an output muted while transmitting |
| `codec_mic_off`, `codec_mic_on` | a codec write that silences the microphone when the call is ending (`tx_release`) and its undo on the return to receive |
| `tx_fields` | control fields sent at each start and before each transmission, such as a modulator gain by band or a two-point modulation delay (section 5) |
| `codec_repeat`, `codec_repeat_end` | codec writes for `HAL_VF_REPEAT` at the role's start and their undo at its stop, such as an output of the left channel muted (section 7.6) |
| `codec_start` | codec writes sent at each start, after the start packet: a codec setting the chip's own set-up doesn't make, such as a DAC filter with less delay (section 5) |
| Voice set-up | `sct_voice_t`: CODEC_SELECT and VOCODER_SEL for the board's chips, control `fields` (the digital mode microphone and speaker gains), then the codec writes (gains and routing for the board's audio wiring). Calibrated values where the radio's calibration has them |

The field access `sct_dmr_field_begin/poll/cancel` and `sct_dmr_call_option` give a board a read or write of any
baseband field: the debug link's checks of a driver value against the chip, and a board's own queries, such as the
baseband identity a diagnostics page shows. The engine has one field slot, so a board with more than one user
makes them take turns.

The identity queries (Q_SW_VER, Q_PRO_STR, Q_HW_VER, Q_CID_SN, TYPE 3 with the read bit) are shared
(`sct_ident.h`): the board calls `sct_ident_init` with its chip's prefix (`sct3258-`) and `sct_ident_step` from its
modem task, and passes its field slot lock as two callbacks, so the module makes no RTOS calls. The software version
is asked once the engine runs, for the debug link's `codec=` (`board_t.modem_codec`, `<chip>-unknown` until
answered); the other three only once something reads them (`sct_ident_get`). A board can also name a data memory word and the value a supported software version holds there (`sct_board_t.ident_word` and `ident_word_ok`): the word is read with the software version, and `sct_ident_version_unsupported` (`board_t.modem_version_unsupported`) reports a different value, so the air modes refuse PTT. Without a word the version counts as supported. One query is out at a time; one left
unanswered for 200 ms is asked again a second later, three times, then waits 30 s for the next pass. A field doesn't start while the engine has a packet of its own out or queued (a frame, the start,
WORK_MODE), and the chip's general-error ACK, which doesn't say which packet it answers, is the field's only while the
engine has nothing out; otherwise the engine takes it and the field times out. A field with a length byte (`CHAN_D`)
takes data of any length, and a write of an ID the length table doesn't know goes out as the ID and the bytes given,
so the bench can send a field the engine never sends. Such a write can be a request the chip answers with a report of
the same ID, such as a data memory read (TYPE 0x20, `3F` and an address, MSB first, answered with the 16-bit word):
the parser can't size an ID it doesn't know, so while that write waits, the rest of the report's packet is its
answer, and the field ends with those bytes. Anywhere else an unknown ID stays a bad packet (section 4). A codec write (TYPE
0x40: the register and one value) is answered by an `ACK_MESSAGE` in a TYPE 0x40 packet, not by its own ID: status
0 completes the write, any other status refuses it.

The field access never writes toward the chip's flash. It refuses TYPE 0x03 writes (the flash erase and write class;
its queries, such as the identity answers, go out) and anything with TYPE 0x04 (the program class). It refuses a
MEMORY_RW write (`3F`) at 0xF000 and above, where the I/O registers start (the flash port among them). And it refuses
a write of an unknown ID whose bytes hold `3F`, since the chip could read a memory write inside them. A MEMORY_RW read
reaches any address.

The report log (`sct_dmr_report_log`) shows the bench what the chip reports: each field it reports whose ID is on a
list of up to four (or every field) goes to the debug link's log as hex lines, `sct <type> <id> <len>+<offset>
<bytes>`, 24 bytes a line. Answers to the host's packets aren't logged. The list is empty at the engine's init. A
received call reports a field every burst, so with every field logged the log ring overflows unless the host reads it
often (GET_LOG counts the lines lost). A board offers both through the debug link's CHIP_REG
([debuglink.md](debuglink.md) 3.24) on the chip number its hardware page gives the baseband.

### 8.1 Receive tap

`sct_tap.c`, driven by `sct_link.c`. The baseband's input samples read over the host link, for a board whose MCU has
no ADC on the discriminator: a last resort, as the reads take most of the link. Boards with an ADC input sample there
instead.

| Item | Value |
| --- | --- |
| Source | The receive ADC's two 480-word halves at 24 kHz (data memory 0x0350 and 0x0710), filled one after the other; the fill pointer at 0x10E4 |
| Reads | One MEMORY_RW read field (TYPE 0x30, `3F` and an address) per word, every third sample just behind the fill pointer: 8 kHz out |
| Request | Up to 80 samples, the fill pointer read last; at most 253 bytes a packet. The replies (10 link bytes each) come in one bulk read |
| Rate | 13 link bytes a sample; at 7.5 us a byte the link carries about 8,300 samples a second, about 4 % over the tap's 8,000 |
| Input routing | With work mode 0, the tap writes the task-half word (0x1071) to 0x0170 so the receiver's audio reaches the ADC halves, after reading the word and the work mode (0x1072); checked once a second. At the stop it writes 0x0350 back, and only over its own value. A receive work mode owns the word: nothing is written |
| Timing | Each sample's time is set back from the fill pointer's read, and held to a running count that slews 1 sample's worth at most a request, for the two crystals' drift |
| Use | APRS audio (`hal_afsk_t.rx_read`) and the air tap's soft modem (`hal_baseband_t`). The soft modem's P25 receiver needs 8 kHz at least; NXDN at 8 kHz is marginal (about 1.7 samples a symbol at 4800 symbols/s) |

Counters: samples, gaps, reader overruns, lost requests (`timeouts`), refusals, task-half writes (`redirects`),
`stalls`. A refusal (an ACK with an error code) drops the request and the pointer: a chip that refuses every read is
seen as one that doesn't answer. A stall is a fill pointer outside both halves, or one that stood still for 100 ms
(`SCT_TAP_STALL_US`; the pointer moves every sample).

### 8.2 Symbol ring

`sct_ring.c`, driven by `sct_link.c`, and the provider around it, `sct_air.c`. The chip's own 4-level demodulator
slices every symbol into a ring when it runs without a DMR sync, so a P25 or NXDN session receives hard symbols for
about an eighth of the receive tap's link use, and the MCU runs no soft modem.

| Item | Value |
| --- | --- |
| Chip state | DMR receive (`sct_dmr_raw_rx`): the board's `VOCODER_SEL` start field first, if it has one (section 7.2), layer 2, REPORT_FIELD 0, DMR_CALL_OPTION byte 0 bit 6 clear (the chip's squelch off), WORK_MODE 1, CARRIER_READY held at the board's ready value. Only while the DMR engine is stopped. Off: WORK_MODE 0 |
| Demodulator words | 0x1072 = 1, the work mode the demodulator sees: the PCM stream's work mode 3 turns the timing loop off, and the stream plays on with 1; 0x3DD6 = 1 holds the timing loop on; 0x342A = 0 for 2400 symbols/s (the half-rate path), 1 for 4800 (written for both: the chip keeps the last session's); 0x3DE8 the gain; 0x3DE7 = 1 opens the symbol strobe, last. Written in that order, each acknowledged. All in data memory below 0xF000, lost at a chip reset |
| Gain | 0x5A00 at 1800 Hz outer deviation, scaled by the deviation's inverse, 4/3 higher for a root raised cosine pulse (C4FM as is), at most 0x7F00. The slicer is fixed at ±0x2000 |
| Ring | Data memory 0x2BAE-0x2C19, 108 words, 4 dibits a word in bits 7-0 (the first in bits 7-6; bits 15-13 are the chip's own marks). The write pointer at 0x2BA8 holds the address of the word the chip fills next or is filling: every word before it is whole. 90 ms at 4800 symbols/s |
| Request | Up to 76 words and the write pointer, read last (TYPE 0x30, one MEMORY_RW field a word); every 100 ms also 0x3DE7, 0x3DD6, 0x3DE8, 0x1072 and 0x342A. Replies in one bulk read, as the tap's |
| Rate | 13 link bytes a word: about 15.6 kB/s at 4800 symbols/s, 7.8 kB/s at 2400 |
| Timing | The first word read is timed back from the write pointer's reply; a running count slews 8 us at most a request. Accurate to a word |
| Re-arm | Any word read back other than written (a mode change, a carrier loss or the chip's own DMR sync search): the words written again. A write pointer still for 100 ms: the same, and counted as a stall |
| Call start | The symbol timing starts at random, and the chip's loop takes up to 300 ms to correct it. So the first sync of a call sets it: the profile's `AIR_SYNC_START_ONLY` pattern, or a frame sync of 24 symbols or more (P25). Once a call is in, neither sets the timing again until 400 ms pass without a frame sync, or the receive channel changes. An error of a tenth of a symbol or less is left to the loop: a sample is a fifth of a symbol |
| Stop | 0x3DE7 = 0, 0x3DD6 = 0, 0x3DE8 = 0x0800, 0x342A = 1, then WORK_MODE 0, or the PCM stream's work mode while the stream runs |
| With the PCM stream | Either may start first. The stream's set-up goes over the ring's receive (WORK_MODE 1 first, then the stream's), then CARRIER_READY at the ready value again: the set-up's CARRIER_READY 0 stops the demodulator. The stream's stop goes back to the ring's receive, and the ring's stop to the stream's work mode The exception is playback without the switch (`pcm_play_io`) started once the ring has received for 500 ms, as YSF VW does at a call's header: only `VOCODER_IO_SET` and the silent block go out, since a work mode change loses part of the call. Started together with the ring (a mode's entry), the whole set-up goes out: with the short one the chip stopped answering in 6 of 60 entries. The ring's stop at a key-up then sets the stream's work mode |
| Transmit | The ring stops at the transmission's start (`tx_begin`), before the settle, and starts again once the base no longer transmits, or 2 s after a start that never reached the air. The receive work mode written to 0x1072 keeps the PCM stream's microphone recorder off; what the ring held is dropped |

`sct_air` fits the ring to a 4-level continuous profile at 4800 or 2400 symbols/s with a raised-cosine family pulse
(the chip's matched filter is root raised cosine, roll-off 0.2), hard symbols only. Transmit, and receive for any
other profile, go to the board's sample-tap provider (`air_tap`), which the board opens with its receive tap held
off while the ring receives. When the chip's receiver can't start, the session falls back to the receive tap.

The vocoder's loop-back play (section 7.1) feeds the demodulator from the vocoder, not the air, and the receive
tap's fill pointers stand still (no samples) while it runs. In a ring session the play runs beside the ring instead
(section 7.1), so a mode whose voice the chip decodes from the MCU's frames (NXDN) keeps the ring for the whole
session, as a mode whose voice the MCU decodes (P25) does.

Counters: words, gaps (the ring went round between two reads), reader overruns, lost requests, refusals, re-arms,
stalls, timing moves. Lost requests, refusals and stalls count against the chip's health like the tap's (section 11), but for
stalls during a play.

## 9. Packet Interface options not taken

| Item | Packet Interface | Engine | Why |
| --- | --- | --- | --- |
| CARRIER_READY 0 after a terminator | the host can send it | sent from the board's carrier reading only | a board's reading already covers the end of a call |
| DMR_CALL_SLOT Direct TDMA bit | enables two-slot direct mode | clear | the stack's direct mode uses one slot |
| SYNC_MISS_COUNT | threshold for NEW_EVENT 8 | not sent: the manual's default, 255, never reports | NEW_EVENT 13 and the board's carrier reading end a call; a threshold was not tried |

## 10. Open

- A long hunt is started over (section 5), but 1 aligned start of 180 still went out on the other slot after a hunt
  that verified at its 5th report. No report value told it apart from the calls that were right: the verified flag and
  bit 6 looked the same. The cause is unknown.
- Whether the SCT3288 boot ROM starts the application by itself after reset, or always waits for the start command
  (both are handled) (unverified).
- DMR_CALL_OPTION byte 3 with bits 1 and 0 clear reports identical LC headers and terminators once. Whether the
  chip forgets the last one between calls is open (unverified); boards set both bits (section 3). What the reserved
  bits boards set (bit 6 of bytes 1 and 3, byte 4, REPORT_FIELD bits 4-1) do is unknown.
- The SQ_LEVEL thresholds and the digital mode gains a board sends: whether the chip's
  squelch opens on weak signals with them, and the audio levels they give, are unverified.
- EQUALIZER_FILTER: the chip enables no filter by default, so the driver sends nothing. A user equalizer preset is not written.
- The vocoder's frames on the MCU (section 7). Still open:
  - how much the decoder buffers in playback (section 7.1), and whether its answers to the blocks should pace them;
  - whether a block lines up with a burst and its place in the superframe (A-F);
  - with the modulator fed by the MCU: how many blocks the chip buffers and what it sends when a block is late. The
    driver paces blocks by its own timer (7.5, 7.6);
  - the encoder's latency from the microphone to the first frame reported (section 7.2).
  Each needs the chip and the SDR bench, through the debug link's raw field access (section 8).
- Timing of `TX_DONE` against the last burst on air; checked against a fake chip only.

## 11. Health and recovery

A chip that booted can stop answering later. Every request then times out: the radio can't transmit DMR, plays
nothing, and the boot's result still says the chip runs. The engine tracks the chip's answers (`sct_health.h`) and
the board restarts the chip when they stop.

| Event | Effect |
|---|---|
| Any packet from the chip (an ack, a field answer) | Ends a silent fault; resets the miss count |
| The DMR start answered | Ends any fault, a mode fault included |
| A request unanswered in its time (a mode change, a drain, a field read) | One miss |
| The PCM stream stalled (section 7.3) | One miss; the third stall in a row is a stream fault. Stalls after that send nothing and count no miss |
| A microphone block or speaker request | Ends a stream fault. A mode or boot fault the stream fault took the place of comes back; other answers don't end a stream fault |
| The PCM stream closed (a mode or channel change, a trunked call changing phase) | Ends a stream fault, so a chip that answers everything else is not restarted in the next mode. The fault it took the place of comes back, a silent one included. A fault soon after keeps the restart time the ended one had |
| A request the board waited on outside DMR (analog mode, a codec write: `sct_dmr_board_answer`), answered or not | An answer or a miss as above: in analog mode the engine sends nothing |
| 3 misses in a row (`SCT_HEALTH_MISSES`) | Silent fault |
| The DMR start unsent, or unanswered for 1 s (`SCT_DMR_START_WAIT_MS`, from the first poll or packet after the start) | Mode fault at once |
| A restart's boot failed | Boot fault |
| The receive tap's request answered in full (section 8.1) | An answer |
| A tap request lost, refused or answered with a stalled fill pointer | One miss: in FM the tap's reads are the only requests, and a chip that answers reads but no longer samples is restarted too |

A start that the chip refuses or never answers, or that comes while the chip boots again, still counts as started:
the core treats DMR as on and reports the fault, and DMR comes up after the restart. Only a start packet the board's
fields make invalid, or an `enter` the port refuses on the core's own start, fails the start.

While a fault stands:

- A key-up of an air mode (P25, NXDN, YSF) is refused with `tx_deny=modem_fault` where the modem carries the voice: its
  encoder gives none, so the over would be silent.
- A DMR key-up is refused: `dmr.tx_error=modem_fault`, `tx_deny=modem_fault`, and the screen says "DMR modem is
  restarting". A data send (`dmr_call_data_tx`) is refused too.
- The board's modem task restarts the chip (its reset line and the boot, section 2) when `sct_dmr_restart_due`
  says so: never while transmitting—DMR, the PCM stream (`pcm_tx`), and encoder-loopback transmit (`rec_begin`)
  included—and never while an unlocked PCM callback (`sct_dmr_pcm_run`) is in flight. While a restart is due on an
  open PCM stream (outside `pcm_tx`), PCM reports stop waking the vocoder task so it cannot starve the restart.
  Restarts back off: at once, then after 1 s, 5 s, and every 30 s after that. While the PCM stream is open (P25, NXDN
  or YSF voice), the first 6 restarts (`SCT_HEALTH_SOON_TRIES`) wait no more than 2 s after the last one
  (`SCT_HEALTH_SOON_MS`), so the voice comes back sooner. A failed boot keeps the back-off's waits.
- After the restart the board calls `sct_dmr_restarted`. A transmission begun during the boot is rejected. If the boot
  went through and the engine was started, the engine starts DMR again with its last configuration and slot lock, and
  the fault ends when the chip answers. If the port's `enter` refuses, that start is a fault too and the next restart
  tries again. If the engine was stopped (FM), the boot ends the fault: nothing else would be answered.

A slipped link (section 1) loses packets without a fault:

| Event | Effect |
|---|---|
| A 0x0F answer | The packet it answers was lost: a transmission frame waited on counts as refused, any other a NAK |
| No 0x0F for 60 ms after the last (`SCT_DMR_RESYNC_MS`), in receive | The DMR start again (section 4) with the last configuration: the configuration, work mode and slot sent meanwhile may be lost or taken for another field. A start refused twice restarts the chip as above |
| Nothing sent or heard for `sct_port_t.probe_ms`, in receive, with no call, carrier or wait | A READ of `WORK_MODE` (answered `20 18 01 00 00` in receive). A framing that slipped while the link was quiet shows in the answer, and the realign comes before the next transmission needs the link. 0: no probe |

A fault within 60 s (`SCT_HEALTH_STABLE_MS`) of the last one's end continues that one's back-off, so a chip that
boots and fails again at once is not restarted in a loop. A restart after which the chip answers counts in
`dmr.modem_recovers`. `dmr.modem_fault` is 1 while a fault stands.

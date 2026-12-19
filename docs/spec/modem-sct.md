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
| Host link | 8-bit asynchronous parallel port (HPI), Intel or Motorola timing; strap PIO1 low at reset = Intel | SPI mode 0, 16-bit transfers |
| Word order | 16-bit mode, low byte first | 16-bit transfers |
| Data waiting (HOBIB) | active low | active high |
| Boot | the host sends a 1024-word boot block after every reset | boot ROM in the chip |
| Firmware | application and vocoders in the chip's flash, enabled per chip by activation files | the same |

Both speak the packet protocol in section 3. The board says which link and which boot its chip takes
(`sct_host_t`): `write` sends an even number of bytes, `read` returns what is waiting (0 while HOBIB says nothing
is), `reset` runs the board's power and reset sequence, `boot` is `SCT_BOOT_BLOCK` or `SCT_BOOT_ROM`.

## 2. Boot

`sct_host_boot` resets the chip and waits for its application, once at start-up. Packets that arrive with the boot
answer are dropped.

| Boot | Sequence | Success |
| --- | --- | --- |
| `SCT_BOOT_BLOCK` | the board's reset, then exactly 2048 bytes (the boot block) | `ACK_MESSAGE` 0x01 (reset ready) |
| `SCT_BOOT_ROM` | the board's reset, then wait for the ROM's greeting. 0x01: the chip started its application itself. 0x0E (not loaded): send `74 A9 01 00 01 00`, wait for 0x01 | `ACK_MESSAGE` 0x01 |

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
| 0x18 | WORK_MODE | 0x01 receive, 0x02 transmit |
| 0x1A | PROCESS_MODE | 0x02 layer 2 |
| 0x1B | NEW_EVENT | 1 data sync with FEC error, 4 data sync, 5 voice sync, 8 sync lost, 12 carrier, 13 carrier lost, 14 unsupported call, 15 wrong vocoder |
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
still reports its carrier. A carrier reading that stands on noise never says lost, though, and the chip, set up on
noise, can report a call that isn't there: on the bench one ran from 01:00 to 07:00 (2026-12-10), its paced voice
bursts on color code 0, and the chip heard nothing else, the net's data and a real call included. So a call with no
header or LC of it from the chip for `SCT_DMR_CR_CALL_REARM_MS` (30 s) gets lost, then ready too: a real one is
reported again as a late entry (its LC within a superframe or two); one not reported within
`SCT_DMR_CR_CALL_CHECK_MS` (1.5 s) ends with sync lost (`rx_calls_noise`). A real call longer than 30 s loses a
superframe or so of voice at each such re-arm. A board that never calls it gets no CARRIER_READY and sets bit 6. The chip's squelch then
works with SQ_LEVEL's thresholds, its defaults unless the board sends its own.

After a transmission the chip looks for sync only once CARRIER_READY says ready, and a direct-mode reply (a link ACK,
a response header) can start 30 ms after this radio's last burst, before the board's first carrier reading. A port
sets `rx_ready`, the value that says ready (1, or 2 with the phase reversed), and `rx_settle_ms`, its receiver's
settle time after a transmission. The engine then sends `rx_ready` `rx_settle_ms` after each return to receive from a
transmission, and nothing before it whatever the board reads; the board's readings go out from there as above. Sent
before the receiver had settled, CARRIER_READY left the chip without a slot in a call it then heard: the chip seems to
calibrate on what it hears from that point (inferred). With the chip's squelch on (bit 6), a lone burst soon after a
transmission went undecoded on a board whose own carrier reading was off (measured); with it off and `rx_ready`, it
decoded once CARRIER_READY went out 10-15 ms or more before the burst.

That ready goes out on noise when nothing answers at once, and the chip then stays deaf to a station that starts
inside the hold. So when the board's first carrier after it comes `SCT_DMR_CR_LATE_MS` (100 ms) or more later, the
engine sends lost, then ready again at the next step (counted in `carrier_rearms`), as for a fresh call. A reply inside
that time keeps the first ready. Measured: an IP gateway answering 100-370 ms after the radio's packet lost every
second answer before this, none after.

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
| PI header, CSBK, MBC header, data header | 10 (9 for a PI header is refused, NAK 06) |
| MBC continuation, rate 1/2 data, idle | 12 |
| rate 3/4 data | 18 |
| rate 1 data | 24 |

USBD, empty and short bursts are not sent.

Start (`start`), all packets TYPE 0x05 (the voice set-up of section 2 ran once at boot):

| Field | Value |
| --- | --- |
| PROCESS_MODE | 2 |
| REPORT_FIELD | 0xE1 (NEW_EVENT, FLC, CSBK, slot type and EMB) OR the board's `report_field` |
| DMR_CALL_OPTION | the board's `call_option`, byte 0 bits 1-0 set to traffic mode 1, byte 3 bit 5 set (failed frames reported) |
| DMR_CC, DMR_OWN_ID_BCD | the channel's |
| the board's `start_fields` | in order, as given (MODOUT_CONFIG, DMR_OFFSET, SQ_LEVEL, DEMOD_GAIN and the like) |

Then a further packet each for WORK_MODE receive and DMR_CALL_SLOT: 3 or the locked slot on a repeater channel, 0
in direct mode. A start field of the wrong length fails `start`.

A field of the start the chip refuses gets one more start, from the poll. The chip answers the start and a new
configuration with `ACK_MESSAGE` 0x01 (measured). Later than a second after either, 0x01 means the chip restarted and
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
5. `TX_DONE` comes on the first ACK 0x0A at least a slot after the last frame (an earlier one is another frame's),
   also when it comes before the queue has drained, or `SCT_DMR_DONE_MS` (600 ms) after it. Then WORK_MODE
   receive. `tx_abort` goes back to receive without `TX_DONE`.
   A port with `burst_edges` (the count of the chip's burst line edges, from the board's interrupt; a board whose RF
   outlasts the line's fall counts that fall once the burst is off the air) ends a
   transmission without voice sooner: each frame goes out in a burst of its own, in order, so once the queue is
   empty the fall that brings the edges since `tx_begin` to twice the frames sent is the end of the last burst. ACK
   0x0A comes about 17 ms after that fall (measured), so the receiver is back that much sooner for a reply 30 ms
   after it. Not with voice: the chip's own voice bursts carry no frame. A refused frame has no burst, so its
   transmission ends the usual way (`tx_early` counts the early ends).
6. After `codec_tx`, the return to receive (`TX_DONE`, `tx_abort`, `stop`) sends the board's `codec_rx` once,
   after WORK_MODE.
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
the answer is never taken as a frame's answer or a NAK, OK or not.

## 6. Receive

| Report | Engine |
| --- | --- |
| DMR_CC | the burst's color code |
| DMR_SLOT_FOUND | sync family and slot: base station sync gives the slot from the TC bit, mobile sync from TDMA slot 1 or 2. Under base station sync it comes only now and then: each frame's slot is its PROP bit 7 Bit 5 is slot verified, bit 6 that earlier reports had the slots swapped: the Packet Interface's table has the two the other way round, its example and the chip have them so. Unverified reports come per CACH, then one verified after DMR_CALL_OPTION's count |
| Slot numbers, base station sync | from the TC bit and PROP bit 7 on a repeater channel only. On a simplex channel each burst goes up with `ts` 0 ([dmr-modem.md](dmr-modem.md) 2.3). A direct mode sender framed with base station sync (one burst every other slot, no CACH; a simplex hotspot may send this) gives junk in both: numbered from them, its bursts landed on the other slot and the stack dropped them. The verified flag does not tell a CACH is on air: it came once or twice a call from such a sender |
| Color code of a played call | the one reported at the call's start (its header's slot type, or the LC's that started it), kept for every voice burst the engine reports for that call. The chip reports a junk data burst now and then during a call (an idle or MBC frame, with base station sync about one a call), and its slot type carries a junk color code: taken for the call, every later burst went to the stack as another color code's and was dropped |
| DMR_SLOT_FOUND, base station sync | also `DMR_EV_SLOT_TICK` with the slot from the TC bit (`ts` 0 with no CACH on air). A repeater's idle output reports no frames, so these keep it counted as up while a transmission waits for the verified report |
| NEW_EVENT 1 | the next frame is reported with its CRC failed |
| NEW_EVENT 8 or 13 | `SYNC_LOST`; receive voice stops |
| NEW_EVENT 14 or 15 | counted (`rx_unsupported`): a call the chip can't play |
| DIGC_DATA_FRAME | a burst event to the stack |

- LC kinds are reported with `lc_valid` and 9 bytes. A voice burst's LC (PROP bit 4, a superframe's embedded LC)
  is reported as a voice burst with the LC embedded, as a burst-level modem reports it, so the stack takes the call
  as a late entry. Reported as a header, the call showed as heard from its start. The chip reports a call's LC once (a
  header or the first embedded LC), not each superframe, and nothing of a slot it no longer receives, terminators
  included. On `rx_call_ended` (a slot or channel change, digital monitor off, a fade) while it still plays a call, or
  cut one within `SCT_DMR_REJOIN_MS` (the chip can answer the new slot lock first), the engine ends the calls it
  plays and restarts the receiver. A call still on the air comes again with its LC, which the stack takes as a late
  entry. Without the restart the rest of the call stayed silent, and a call kept on a slot the channel left played on
  after it ended.
- CSBK, MBC header, MBC continuation and data header come with the CRC the chip already checked (an MBC continuation
  as 12 octets with the CRC zeroed). The engine rebuilds the CRC-CCITT with its mask (none for an MBC continuation), so the stack sees 12 bytes as from a burst-level modem. A PI header comes the same way (10 bytes,
  mask 0x6969). A frame with PROP bit 6 (or after NEW_EVENT 1) goes up with its CRC failed, the CRC rebuilt inverted
  so the stack's own check fails too and the same octets give the same 12 bytes. Without byte 3 bit 5 the chip drops
  such a frame with no report: a trunked control channel whose CSBKs all fail the standard CRC looked silent, so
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
- After a data header with A set (response requested), the chip reports every data block as a confirmed one: it
  clears the 9 bits it takes for the serial number's CRC-9 (octet 0 bit 0 and octet 1) and keeps the rest. That
  harms nothing in a confirmed packet (the stack lets the CRC-32 decide), but in a defined short data packet with a
  response requested (an ETSI text message asking for an ACK) those bits are user data, so its CRC-32 fails. The same
  message without A decodes. No setting in the Packet Interface document changes this. The stack recovers the bits
  of a rate 1/2 packet of up to 3 blocks (`dmr-data.md` 5.2); a longer one is lost.
- A repeater's outbound brings both slots' frames in turn, idle bursts too when DMR_CALL_OPTION byte 3 reports
  every idle frame (the stack takes a repeater as up only for a moment after its last burst). Each frame goes to
  the stack in its own slot, and each slot's call has its own voice bursts, from its own header or LC to its own
  terminator: a call starting in one slot while the other's runs neither restarts nor ends that one.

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
them through `beep_tone` ([radio-features.md](radio-features.md) 4).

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

Checked on a radio: speech frames from a bench NXDN call played at the speaker, and the same call carrying silence
frames left the speaker at its noise floor. Blocks go as the frames arrive, at the air rate; the chip's buffering
and what it does on a late block are not measured. The core opens the speaker path as for a played DMR call.

### 7.2 Encoder to the MCU

A voice mode the baseband doesn't modulate (NXDN, [nxdn.md](nxdn.md) 6) takes its 72-bit frames from the modem's
optional `rec_begin`, `rec_frame` and `rec_end` hooks (`hal_dmr_modem_t`): the chip encodes the microphone and hands
the MCU the frames, which the MCU's own modem sends. The driver accepts `rec_begin` only while its DMR engine is
stopped, no playback is on and the chip is booted; a DMR start ends a recording first, and a playback is refused
during one.

| Step | Packets |
| --- | --- |
| Begin | the board's `codec_rec` writes; control: `CHAN_D` `FF 00` (36-byte blocks); DMR: `CARRIER_READY` 0, `WORK_MODE` 00 00 00, `PROCESS_MODE` 2; DMR: `WORK_MODE` 03 03 00; control: `VOCODER_IO_SET` 0x10 |
| Frames | the chip reports `CHAN_D` with TYPE 0x20, 36 bytes (four frames) every 80 ms, and wants no answer. The driver keeps the last 8 frames; a full ring drops the oldest (`rec_lost`). `rec_frame` takes the oldest, one per 20 ms of air |
| End | control: `VOCODER_IO_SET` 0; DMR: `WORK_MODE` 00 00 00; the board's `codec_rec_end` writes |

The encoder reports only in the looped-back work mode (`03 03 00`) with `VOCODER_IO_SET` 0x10; the receive work mode
never encodes. No call is started, so the chip's modulator stays idle and keys nothing. The loop-back plays the
encoded microphone on the codec's outputs, so a board whose codec output reaches the RF chip's modulation mutes it
with `codec_rec` (`sct_dmr_port_t`) while the encoder runs. Checked on a radio with the outputs left on: the over
carried about 2 dB more FM audio below 2 kHz and the off-air receiver lost sync. With them muted, NXDN at 4800 bit/s
decoded off air with no CRC failures, every frame the chip's. The core calls `rec_end` once the transmitter is off
(`tx_clear`): `codec_rec_end` restores those outputs, and an End at the release, with a queue of samples still going
out, corrupted the last two frames of a 9600 bit/s over.

### 7.3 PCM stream to the MCU

A board with no PCM path of its own (`BOARD_NO_PCM`) whose baseband can carry the microphone and the speaker as PCM
sets `BOARD_MODEM_PCM` ([build-config.md](../build-config.md)). A voice codec on the MCU (P25's,
[p25.md](p25.md)) then runs on the modem's optional `pcm_start` and `pcm_stop` hooks (`hal_dmr_modem_t`): the chip
sends each 20 ms microphone block, the callback turns it into a speaker block, and the chip plays that. The radio core
opens the board's speaker path for a call heard (`radio_p25_modem_pcm`), as for NXDN on a modem that plays the voice. The driver
accepts `pcm_start` only while its DMR engine is stopped, no playback or recording is on, and the chip is booted; a
DMR start ends the stream first. A board gives the data memory word of the chip's PCM switch in `pcm_ctl`
(`sct_dmr_port_t`); 0 means no stream.

| Step | Packets |
| --- | --- |
| Begin | DMR: `CARRIER_READY` 0, `WORK_MODE` 00 00 00, `PROCESS_MODE` 2; DMR: `WORK_MODE` 03 00 00 (full duplex, modulator idle, no loop-back); control: `VOCODER_IO_SET` 0; control: `MEMORY_RW` (0x3F) of `pcm_ctl`, the switch on |
| Microphone | a report (TYPE 0x20) of field 0x00: `00 A0` (160 words) and the samples, LSB first |
| Speaker | the chip asks for a block with a report of field 0x00. The MCU answers with a control write (TYPE 0) of field 0x00: `00 A0` and the samples, MSB first, and one pad byte |
| Transmit | `pcm_tx(true)`, from before key-up to after release: the board's `codec_rec` writes (7.2), once |
| Release | `pcm_tx(false)`: the board's `codec_rec_end` writes |
| End | control: `MEMORY_RW` of `pcm_ctl` to 0; DMR: `WORK_MODE` 00 00 00; during a transmission, then `codec_rec_end` |
| Chip restart | the switch clears: the driver sends Begin again, after `codec_rec` during a transmission |
| Stall | no microphone block or speaker request for 200 ms (`PCM_STALL_MS`): the driver sends Begin again and counts `pcm_stalls` and a miss (section 11). The third stall in a row is a stream fault: the driver then sends nothing more and leaves the stream to the restart |

In this work mode the codec's outputs carry more than the MCU's speaker blocks. Where those outputs also feed the RF
chip's modulation, the room's sound went out with a transmission at about three times the normal deviation while the
callback wrote silence. The P25 voice path therefore calls the optional `pcm_tx` hook (`hal_dmr_modem_t`) for each
transmission on the stream's microphone, and the driver mutes the outputs with the record path's codec writes.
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

### 7.5 Voice frames through the MCU (`voice_frames`)

`hal_dmr_modem_t.voice_frames` takes a mode. The driver sets the route from the mode and the transmit state, and
resends it only when it changes; `01 FF 00` goes ahead of each nonzero value.

| Mode | Used by | Receive | Transmit |
| --- | --- | --- | --- |
| `HAL_VF_RELAY` | the hotspot, for its session | 0x04: the frames go into the received voice bursts, and the chip still plays them | 0x40: the queued bursts' frames go to the modulator |
| `HAL_VF_CODEC` | a channel with privacy or an AES key (`radio_sm`) | 0x0C: the frames go into the voice bursts, and the decoder plays only what `play_frame` gives it | 0x50: the encoder's frames come to the MCU (`rec_frame`), and the queued bursts' frames go to the modulator |
| `HAL_VF_OFF` | everything else | 0 | 0 |

| Step | What the driver does |
| --- | --- |
| Receive | The 36-byte `CHAN_D` reports go into a ring of 32 frames (full: the oldest is dropped, `vf_lost`). Each voice burst reported takes three frames from the ring for its payload; the burst waits up to 120 ms for them (`VF_RX_WAIT_MS`: one 80 ms block, as the chip reports four frames a block and a burst takes three, plus 40 ms for the chip's delay; 70 ms worst case measured on a radio), and a short ring fills the rest with the silence frame (`vf_rx_short`). A filled burst moves every later frame of the call to an earlier position: basic privacy, one key for every frame, hides it; AES, whose keystream is per frame, plays noise (issue 1731). In codec mode, `play_frame` collects four frames into one `CHAN_D` block for the decoder (`play_blocks`) |
| Transmit | From `tx_begin`. Each queued voice burst puts its three frames into the ring. At the first voice burst two 36-byte blocks go to the chip, then one each 80 ms; a short ring pads a block with the silence frame (`vf_tx_short`). In codec mode, the encoder's `CHAN_D` reports fill the `rec_frame` ring instead of the receive ring |
| End | back to the receive route at the end of the transmission; 0 when the mode is off or the engine stops. A mode change clears both rings |

Checked on a radio. Relay: a bench call's frames reached the host bit for bit in order, and the frames a host sent were
heard on air bit for bit in order. Codec: a basic privacy over, descrambled, matches a clear over; a received privacy
call's frames all reach the decoder; an AES over carries the PI header and its frames. Debug link:
`sct_vf=io,rx,rx_short,tx_blocks,tx_short,lost,play_blocks`, where the board shows it.

## 8. Board glue

| Board part | Notes |
| --- | --- |
| Bus | the parallel port is bit-banged on GPIO where the board wires it to plain GPIO: data direction per transfer, strobes with a short settle, reads while HOBIB says data waits |
| Reset | supply on, strobes idle, boot strap, RSTN pulse, then the chip's start-up time (about 0.7 s) |
| Boot block | RadioFoundry's own, built into the image (section 2) |
| Modem task | shared (`sct_board.h`): boots the chip, restarts one that stopped answering (section 11), polls the link every 2 ms under the lock the engine sends under (`sct_link`, each packet to the board's hook, then `sct_dmr_packet`), then calls `sct_dmr_poll` and the identity step. The board gives its link, its port, its stack and priority (its own `xTaskCreate` of `sct_board_task`) and hooks for what only it does: a second image, a step before or after the poll, a step every pass. The port's send, ready, lock and unlock and the field slot are shared too |
| Health | the host port is polled, so no interrupt can be lost; `hal_dmr_modem_t.health` counts the same harm seen from the driver. `stalls`: transmissions with frames sent that ended on the drain time-out with no packet from the chip meanwhile. `stuck`: received voice bursts skipped because a poll came too late for the four bursts one poll catches up (a stalled task). The first one's four words: the transmission state, its queued frames, the last event and NAK codes |
| `call_option` | DMR_CALL_OPTION, all five bytes but the traffic mode and the failed-frame report (byte 3 bit 5), which the engine sets: how the chip is wired (who keys the RF, baseband or IQ, squelch by the chip), CACH count and LC header repeats, which repeats are reported (every LC header and terminator, section 3) |
| `report_field` | REPORT_FIELD bits added to the engine's 0xE1 |
| `start_fields` | more start fields, such as MODOUT_CONFIG, DMR_OFFSET and the squelch's SQ_LEVEL, with calibrated values where the radio's calibration has them. Without calibration the board sends the factory default |
| `codec_tx`, `codec_rx` | a codec write at the start of a transmission and its undo on the return to receive, such as an output muted while transmitting |
| `codec_mic_off`, `codec_mic_on` | a codec write that silences the microphone when the call is ending (`tx_release`) and its undo on the return to receive |
| `tx_fields` | control fields sent at each start and before each transmission, such as a modulator gain by band or a two-point modulation delay (section 5) |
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
answer, and the field ends with those bytes. Anywhere else an unknown ID stays a bad packet (section 4).

The report log (`sct_dmr_report_log`) shows the bench what the chip reports: each field it reports whose ID is on a
list of up to four (or every field) goes to the debug link's log as hex lines, `sct <type> <id> <len>+<offset>
<bytes>`, 24 bytes a line. Answers to the host's packets aren't logged. The list is empty at the engine's init. A
received call reports a field every burst, so with every field logged the log ring overflows unless the host reads it
often (GET_LOG counts the lines lost). A board offers both through the debug link's CHIP_REG
([debuglink.md](debuglink.md) 3.24) on the chip number its hardware page gives the baseband.

## 9. Packet Interface options not taken

| Item | Packet Interface | Engine | Why |
| --- | --- | --- | --- |
| DMR_SLOT_FOUND AT bit | check that the inbound channel is idle before a call | not read | the stack has its own channel check, the same on every modem |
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
    hotspot paces blocks by its own timer (7.5); the store-and-forward repeater needs the frames of a burst on air in
    that burst's slot;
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
| The DMR start unsent, or unanswered for 1 s (`SCT_DMR_START_WAIT_MS`, from the first poll after the start) | Mode fault at once |
| A restart's boot failed | Boot fault |

A start that the chip refuses or never answers, or that comes while the chip boots again, still counts as started:
the core treats DMR as on and reports the fault, and DMR comes up after the restart. Only a start packet the board's fields make invalid fails the start.

While a fault stands:

- A DMR key-up is refused: `dmr.tx_error=modem_fault`, `tx_deny=modem_fault`, and the screen says "DMR modem is
  restarting". A data send (`dmr_call_data_tx`) is refused too.
- The board's modem task restarts the chip (its reset line and the boot, section 2) when `sct_dmr_restart_due`
  says so: never while transmitting, on the PCM stream (`pcm_tx`) included. Restarts back off: at once, then after
  1 s, 5 s, and every 30 s after that. While the PCM stream is open (P25 or NXDN voice), the first 6 restarts
  (`SCT_HEALTH_SOON_TRIES`) wait no more than 2 s after the last one (`SCT_HEALTH_SOON_MS`), so the voice comes back
  sooner. A failed boot keeps the back-off's waits.
- After the restart the board calls `sct_dmr_restarted`. A transmission begun during the boot is rejected. If the boot
  went through and the engine was started, the engine starts DMR again with its last configuration and slot lock, and
  the fault ends when the chip answers. If the engine was stopped (FM), the boot ends the fault: nothing else would be
  answered.

A fault within 60 s (`SCT_HEALTH_STABLE_MS`) of the last one's end continues that one's back-off, so a chip that
boots and fails again at once is not restarted in a loop. A restart after which the chip answers counts in
`dmr.modem_recovers`. `dmr.modem_fault` is 1 while a fault stands.

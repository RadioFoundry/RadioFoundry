<!-- SPDX-License-Identifier: MIT -->

# Gotchas 14: SFR (single frequency repeater)

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**14.1 An HRC modem's RX status is unreliable while it transmits.** The HR_C6000's CRC flag, color code (reg 0x52), sync type
(reg 0x5F), data type (a second Sys interrupt) and a header or terminator's info bytes 5-11 come out wrong while
keyed; CSBK and data headers heard while keyed failed CRC by 11-23 bits. Rule: check bursts heard while keyed with
their own checksum (RS(12,9), CRC-CCITT with masks CSBK 0xA5A5, data header 0xCCCC); rebuild headers and terminators
from the call's LC; hold data calls and repeat them whole after 130 ms quiet. The HR_C7000 can report fresh voice
with F's number or no number, then repeat the last voice RAM after the caller leaves. Its driver numbers fresh voice
by slot cadence and drops unchanged RAM. Measured on air, for an unexplained reason, while keyed it can also stop
updating voice RAM for about 540 ms about 1.3 s into a repeated over: reports continue with the same stale RAM and
checksum, and up to about nine inbound bursts are not repeated. The driver drops those stale reports. The SFR runner
uses the open call's color code while keyed; after a longer stale-RAM gap, it does so while the RF call's LC remains
known and the last accepted inbound burst is no more than 2 s old.

**14.2 Own echo and phantom voice.** The chip reports voice in empty inbound slots with what we sent. Drop voice or
data matching anything we sent in the last 250 ms; voice counts only within a voice call; after a terminator, ignore
headerless voice for 10 s; a stale voice A after F with recent AMBE is dropped. Only the sending chip echoes: with
the repeat on a second transmitter (`tx_split`) there is no check, else a call of silence repeated 180 ms late is lost.

**14.3 Repeat timing.** A burst is ready just after the timeslot interrupt that sets up the next outbound slot, so the
repeat goes out 90 ms later (measured 90.02-90.05 ms). Read bursts at their Sys interrupt (deferred reads found reg 0x51
cleared). The raw 264-bit RX RAM areas (0x30 / 0x60) only held a fill pattern in this mode.

**14.4 Call gaps stay empty; voice call hang repeats its Terminator with LC.** A missed inbound burst leaves the
outbound slot empty so the repeater can receive there. After an ended voice call, the configured call hang carries
Terminator-with-LC bursts with that call's LC. Idle bursts are only for network gaps, non-voice hang and beacons, and
are sent without CRC_MCU_Control.

**14.5 Late entry needs A then B 60 ms later** (a lone voice A is noise).

**14.6 A synthesizer retuned per burst** has about 1.25 ms of guard time; the HR_C5000 isn't ported
(register page 0 and no CRC_MCU_Control). The HR_C7000 is (14.11). On an HR_C6000 board with one synthesizer for
receive and transmit, the end of each burst (the engine's `rf(false)`) retunes to the receive LO without waiting, and
the RF TX interrupt retunes to the carrier and waits for the lock before the PA. RF_TX_INTER's advance (0x12 bits
5-0) gives that time. On the HR_C5000 a step is half a symbol (104.17 us), counted from the value the chip runs with
(10), not from 0: a wait figured as 100 us from 0 keys the PA about 0.9 ms late (`hrc5000_tx_lead_us`). The lead is
set only while the transmission listens (`tx_listen`) and cleared after. Too much lead cuts the end of the inbound
burst: its last voice frame takes the errors (`sfr.rx_fec_pos`). The board's hardware page has the values.

**14.6.1 A transmission that listens holds its timing.** In passive timing (0x40 = 0xC3) the chip follows the
outbound heard in the listen slots, and moved its own bursts every few seconds (104 us, half a symbol, on the
HR_C5000; about 63 us on the HR_C6000), each step away from the repeater's slot grid, not toward the grid. The burst
at a step, or one or two after the step, reached the repeater with bit errors: about one burst in a hundred, every bad
burst at a step (issue 609).
The SDR bench took those bursts for a carrier a few hundred Hz off, so the retune looked like the cause. Rule: a
transmission aligned to a repeater that listens sets MasterMode (0xE3) with its first burst and goes passive again at
its end ([modem-hrc6000.md](../modem-hrc6000.md) 6.2). Held, the bench's timing error stayed within 10 us over a 9 s
over. A wide split can still leave single bits in a burst's first frame while the carrier settles after the retune;
the board's hardware page has the figures.

**14.7 SFR channels never switch to repeater mode on BS sync.** RMO slot lock needs a CACH every slot and an SFR sends
none. On an MK22 board the repeater ends its own burst at the RF RX interrupt once the PA has been on 20 ms.

**14.8 The idle message's info bits come from table D.2, I(95) first.** `SFR_IDLE_INFO` once had bytes 8 and 11 as
`CF` and `41`; table D.2 gives `FF 83 DF 17 32 09 4E D1 E7 CD 8A 91`. The BPTC round trip passed anyway, so only a
check against the table catches it (sfrTest).

**14.9 Hearing the inbound slot while keyed (HR_C6000 + AT1846S, on air).** Three things, each lost most of the call on air: the slot
between our bursts must be written "receive" (0x41 = 0x50), not 0x00; the AT1846S must go back to RX as it goes to TX,
through receiver off (reg 0x30 idle), the RX frequency, the band's RX supply, then RX on (one write straight from DMR TX
to RX on heard 6-36 of a call's bursts, varying run to run; the RX supply goes off while the PA is up); and a gap in
the inbound call leaves our slot empty, never an idle burst (14.4: one missed burst then cascaded into DMR_LOST).
HIL.

**14.10 Repeat latency and header runs.** The runner keeps two outbound slots queued in the modem; in a call's gap
those are placeholders, and a burst heard next queued behind them went out 210 ms after the inbound one instead of
90 ms. Rule: a burst heard while placeholders wait takes the oldest one's place (`tx_fill`). A caller's header run is
identical copies: the own-echo rule (same kind and payload within 250 ms) dropped 6 of the bench's 8 headers. Rule:
in an open inbound call, voice headers and terminators are never echo-checked (the SFR glue never did). A header copy
heard while the same one waits to go on air isn't repeated: the HR_C7000's first burst goes out 150 ms after the header, and
with all three headers queued the whole call ran 150 ms behind the caller, not 90 (measured).

**14.11 HR_C7000 SFR (on the SDR bench).** Four things, each lost the call or part of it:
- Writing LAYER2_CONTROL to key up (0xC3, or 0xC4 for TX slots that follow the receiver) left the receiver without slot
  sync for about 1 s: 5 of the bench's 8 headers and the first 10 voice bursts were never heard. Rule: leave it passive
  and start the TX slot from the receive slot (LAYER2_SLOTON b5), then send in the slot numbered for our TS
  (modem-hrc7000.md 2.5).
- `DMR_BURST_EMPTY` was armed as a burst, so a gap in the inbound call went on air as data type 15. Rule: an empty slot
  arms nothing and is received.
- Without `tx_fill` the repeat after a gap ran 210 ms late (14.10), and the bench's silent call (the same AMBE every
  superframe) then matched our own copy in the 250 ms echo window: 3 bursts dropped as echo.
- Every terminator heard while keyed came with the chip's RS flag and was dropped in the driver. Rule: while sending,
  the driver passes headers and terminators on with `crc_ok` false and the runner checks them itself (14.1).

**14.12 An HR_C6000 SFR user hears one copy of a call (SDR bench).** In direct mode the chip
decodes the voice stream of the slot it locked onto. Reports for the other slot during the call are stale status
(class 0, the same values again and again), not the other copy. So the user modes "First copy" and "Dual-path RX" only fall
over from one copy to the other between calls or after a loss, never take frames from both. Not timing (the repeat
sat 0.13 ms off the talker's slot grid) and not the repeat's sync (clean TS2 voice sync); a stronger repeat made it
worse. Rule: don't count on both copies from an HR_C6000; hearing both needs the raw RX RAM path (sfr.md 3). Dropping
the talker's copy, as the mode "Repeater" does on other modems, left the whole call silent wherever the talker was in
range, clear or encrypted. So a modem with `rx_one_copy` plays the copy it found in every mode.

**14.13 The HR_C7000 repeat carries bit errors (SDR bench).** The repeater's own receiver takes errors while it switches
TX/RX every burst: on air 212 of 216 repeated voice frames needed Golay corrections and 4 were uncorrectable, where
the talker's direct copy was clean. It plays, but it is the reason a user would want the direct copy (sfr.md 4).

**14.14 An AT1846S SFR keys straight from RX (SDR bench).** For any radio with an AT1846S and an HR_C6000
([feature-matrix.md](../../feature-matrix.md)):
- Going through idle (reg 0x30) at every switch (14.9) makes the synthesizer settle again each slot. The repeat then
  lost 5-10 of 72 inbound frames, with about 190 bit errors. With RX and TX on one frequency, switching 0x30 straight
  between RX and DMR TX keeps it locked: no frames lost, 48-68 bits. The band's RX supply still follows the PA.
- Straight from RX the carrier is about 3.07 kHz low, and a frequency write can't correct it ([3.5](03-tx-rx-pa.md)). The SFR raises the
  HR_C6000 MOD1 offset (4:0x04, about 75 Hz a step at 461 MHz) for the burst and restores it for RX: 42 steps over the
  calibrated value on the board measured near 461 MHz (41: -57..-15 Hz, 42: +16..+60 Hz). On two other units of the
  same radio at 433.45 MHz it missed by 178 and 449-554 Hz, so only the SFR keys this way; everything else goes
  through idle (each board's hardware page has its keying sequences). Measure the correction per radio and frequency
  before using it more widely.
- Key 1 ms after the RF TX interrupt, which comes about 1.28 ms before the slot. 0.6-1.2 ms all did the same; keying
  at the interrupt lost frames. Dropping the PA earlier (28.5-30 ms) changed nothing.
- VHF and split frequencies keep the idle sequence (not measured).

**14.15 An HR_C7000 SFR user needs the voice-access flag on both slots.** The chip writes the voice RAM only for a
slot decided with TXRX_CTRL 0x8040; with 0x40 the burst is reported, but its voice RAM still holds the last burst
decoded. The driver gave the flag to the chip slot of the last voice burst only. A user hearing both copies gets voice
on both slots in turn, so the flag was always on the other slot, and every burst read the same stale bytes: the
listener played the call's first decoded burst over and over while every counter looked clean (frames, bursts, no
loss). That is the hand test (an HR_C7000 repeater and two users, 1 clean call of about
30). Rule: each chip slot with a voice header, PI header or voice burst in the last 390 ms gets the flag; a terminator clears its
own slot (`hrc7000DmrTest` test_rx_sfr_both_copies). The frame counters can't show this: an HIL check has to look at
the payloads (or the audio) the listener plays.

This rule picks which slots carry a call; 14.16 picks which slot an interrupt decides. They compose at each RX slot
interrupt: the decided slot is LAYER2_STATUS b30 (XOR 0), and it gets 0x8040 if that slot is in the voice set, else
0x40. The test models the chip the same way (b30 names the slot about to be decided), so it fails both on a flag that
follows the last voice burst and on the old polarity.

**14.16 HR_C7000 voice-access slot polarity.** The RX timeslot interrupt decides the slot LAYER2_STATUS b30 shows
then (`HRC7000_RX_NEXT_SLOT_XOR` 0), not the one after it. With the flag on the other slot the chip never writes the
voice RAM, and every frame of every call reads the same stale bytes: silence (`voice.rx_peak` about 6), exactly 3 bit
errors a frame, every other counter clean. Two boards found it and set 0 in their board config; a third kept the driver's
old default of 1 and played every DMR call silent (bench speech: peak 6 with 1, 32768 with 0). Rule: 0 is the driver default; `test_dmr_voice_speech` checks the peak, a frame counter can't.

**14.17 The repeater keys after a PI header, not before.** A repeater that keys 90 ms after the first voice LC header
hears the PI header while it sends, and the info bytes can come out wrong (14.1). The key ID and MI are nowhere else in
the repeater, so the repeat had no PI header, burst F named no key, and a receiver hearing only the repeat had to join
as a late entry. Rule: a voice LC header with the privacy bit in its service options is held, and the repeater keys at
the PI header, or at the first voice burst if no PI header was read, or 240 ms after the last header if neither came
(`SFR_PI_HOLD_MS`). A repeater in its hang time stops sending for it. Three things follow:

- The repeater keys 330 ms after the first of three headers, not 150, and the voice runs 210 ms behind the caller, not 90
  (measured on an HR_C7000). So a lost burst must keep its slot: bursts waiting in the queue would close up, and a
  receiver counts the superframe on and decrypts with the wrong part of the keystream. A lost burst leaves the queue
  shorter than before. With a longer queue the burst's number is wrong, and no slot is left empty for it.
- Our copy is up to 210 ms old when the same voice can come again (silence, a keystream that restarts at each
  superframe), so the echo rule (14.2) looks back 130 ms in such a call, not 250 ms.
- The call's first burst A comes in the slot before our first burst. An HR_C7000 that misses it gives no voice for
  0.8 s, so its driver opens that slot at the key-up ([modem-hrc7000.md](../modem-hrc7000.md) 5.3).

Clear calls, calls heard from the middle and a repeat through a second transmitter (`tx_split`) are not held.

**14.18 A receiver that settles after each of our bursts** costs a repeater about one voice frame in seven of every
call. Clear voice hides it: the frames are concealed. Rule: check a repeater with the voice frames lost and an encrypted
call, not only with audio that plays, and with callers off frequency by up to 1 kHz both ways (one caller lost nothing
where another, 300 Hz lower, lost every third frame); such a board sets `BOARD_RX_SETTLES`, and `hrc7000_t.rx_settles`
at start-up ([modem-hrc7000.md](../modem-hrc7000.md) 5.4).

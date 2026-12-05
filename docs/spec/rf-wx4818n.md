<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# WX4818N-class RF transceiver

The WX4818N class is a VHF/UHF FM transceiver on the same 3-wire bus as the QA4818N class (`drivers/rf/qa4818`), with
a different address format and register set. The driver is `drivers/rf/wx4818n`. A radio uses each chip as a
transceiver (receives at an IF, transmits on the channel) or as a local oscillator (LO) for one, as with the QA4818N.
Which radios carry the chip: [feature matrix](../feature-matrix.md).

No data sheet was found. Each register's meaning below is inferred from the values written and read, and marked
"(inferred)" where the use is not certain. Section 9 lists what is still unknown.

| Section | |
|---|---|
| 1 | Bus and probe |
| 2 | Run states and frequency |
| 3 | Init |
| 4 | Receive |
| 5 | Transmit |
| 6 | Sub-audio |
| 7 | Status, beep, outputs |
| 8 | Superhet plan |
| 9 | Open questions |

## 1. Bus and probe

| | QA4818N class | WX4818N class |
|---|---|---|
| Wires and timing | enable, clock, data; 8-bit address, 16 data bits, MSB first | the same |
| Address byte, write | `reg & 0x7F` | `(reg & 0x7F) << 1` |
| Address byte, read | `reg & 0x7F \| 0x80` | `(reg & 0x7F) << 1 \| 1` |
| rfbus attach | `rfbus_3w_attach` | `rfbus_3w_attach_lsb` |

A board whose slots may hold either class probes each chip alone, the QA4818N class first:

| Step | Writes and reads | Answer |
|---|---|---|
| QA4818N (`qa4818_probe`) | 0x7F = 0, then up to 101 times: read 0x00, 1 ms | 0x7813 |
| WX4818N (`wx4818n_probe`) | 0x50 = 1, 0x58 = 0xF1F0, then up to 101 times: 0x57 = 0xA888, 1 ms, read 0x57, 1 ms | 0xA888 read back |

A chip that answers the first probe answers at once (one read). The worst case, an empty slot, costs about 300 ms.

## 2. Run states and frequency

Register 0x56 holds the run state. A retune or a mode change takes effect on 0x56 = 0 then the state again
(`wx4818n_restart`).

| 0x56 | State |
|---|---|
| 0 | off |
| 1 | receive (a transceiver) |
| 2 | transmit (a transceiver) |
| 6 | LO running |

| Register | Use |
|---|---|
| 0x69, 0x68 | frequency in Hz: high 16 bits to 0x69 first, then the low 16 bits to 0x68. The value is rounded to 10 Hz |
| 0x5E, 0x60 | VCO range for an LO or a transmitter: below 390 MHz 0x5E = 0x0468, 0x60 = 0x0306; from 390 MHz 0x5E = 0x0569, 0x60 = 0x0309. Written before the frequency |
| 0x58, 0x5F, 0x60 | the receive range of a transceiver at the IF: 0xF1F0, 0x0768, 0x0302 |
| 0x5C | output stage: 1 transmitting, 0 receiving or an LO |

An LO starts with 0x5C = 0, 0x56 = 0, 0x56 = 6. A transceiver's receiver starts with the receive range, 0x5C = 0,
0x56 = 1.

## 3. Init

The board supplies the init tables (`wx4818n_init_t`). The values are calibration and differ between radios; the
order is the driver's:

| Step | Writes |
|---|---|
| 1 | 0x50 = 1, 0x58 = 0xF1F0 |
| 2 | the board's first table (0x40 written as eight steps, the 0x53 band table, 0x41 to 0x46) |
| 3 | read 0x51 (a revision code); 0x47 = the board's value for code 3, else the other value |
| 4 | the board's second table, usually ending 0x56 = 0 |

The revision code also selects the IF on some boards (section 8), so `wx4818n_init` returns the value read.

## 4. Receive

| Register | Use |
|---|---|
| 0x20-0x23, 0x1C-0x1F | receive equalizer, analog only (`wx4818n_path`) |
| 0x2A | audio mode: 0x1081 analog, 0x108C digital |
| 0x19 | mode bits: 0x03A1 analog, 0x0385 digital |
| 0x48, 0x49, 0x43 | channel words; 0x48 differs between narrow and wide analog and digital (inferred: the receive bandwidth) |
| 0x49 | squelch threshold, the gain code the board compares the RSSI with |
| 0x29 | demodulator polarity for digital: 0x10B0 below 300 MHz, 0x1090 from 300 MHz, swapped where the LO changed side (section 8). Analog uses 0x1090 |
| 0x1A, 0x1B | compander (`wx4818n_compander`) |

## 5. Transmit

The transmit sequence, in order:

| Step | Writes |
|---|---|
| 1 | frequency (0x69, 0x68), the board's 0x53 band table |
| 2 | transmit path (`wx4818n_path(tx)`): equalizer rows for analog |
| 3 | mode words (0x2A, 0x19) and channel words |
| 4 | 0x5C = 1 |
| 5 | microphone: analog 0x10 = 0xA380 \| level, 0x11 = 0x041A, 0x18 = 0x006E; digital 0x10 = 0xA3E0, 0x11 = 0x0423 |
| 6 | sub-audio (section 6) |
| 7 | analog: compander off, then the drive: 0x31 = level \| 0x1000 (0 = off) and the sub-audio level 0x2E = level \| 0xC000. Digital: 0x31 = 0 |
| 8 | VCO range, 0x2B = 0x708D analog or 0xF08D digital, 0x56 = 2 |

**The drive and the tone level are 16-bit words,** not the QA4818N class's calibration bytes: with bytes that small a second
radio never decoded the transmitted tone. The chip's own calibration block holds them: three drive words (above 300 MHz,
below 200 MHz, 200 to 300 MHz), the CTCSS and no-tone level, the DCS level, and a validity mark. The key-up writes
`0x31 = drive | 0x1000` and `0x2E = level | 0xC000`; a board gives the words in `wx4818n_board_t.tx_cal` and the driver
falls back to the bytes when there is none. Where a radio keeps the block, and what it reads, is on its hardware page.
Deviation is not measured.

The VCO needs a relock near 409.5 + 13n MHz (n = 0 to 6): within 150.01 kHz of a point, but not on the point itself,
the key-up continues 0x60 = 0x000F, 2 ms, 0x56 = 0, 0x56 = 2, 2 ms, then 0x60 back to the range value.

### 5.1 Transmit audio input pin (line-in)

The audio input pin carries audio the microcontroller synthesizes on a timer DAC (DTMF, APRS and other FM tones); the
microphone is muted by the board. A WX4818N selects the source and sets the drive (`wx4818n_tx_aux`), in order:

| Step | Writes |
|---|---|
| 1 | 0x10 = 0x0041, 0x11 = 0x000A, 0x18 = 0x2068 (transmit audio source select) |
| 2 | 0x31 = drive \| 0x1000 (the board's calibrated line level; 0 = off) |
| 3 | 0x19 = 0x03A5 (the tone / line-in transmit path: base 0x0381 \| transmit 0x04 \| tone 0x20) |

The level is the board's calibrated line drive; a WX4818N takes it directly on 0x31, as its voice drive does, and the
per-band base the QA4818N class forms a 0x40 deviation word from does not apply.

This is a **different sequence** from the QA4818N class, not the same registers. The stock routine branches on the
chip class: a WX4818N selects the source on 0x10 / 0x11 / 0x18 and uses no register page; the QA4818N class writes
0x18 = 0x4125 then a page-1 0x17 source word. The transmit path (tone vs voice) is not a separate register on a
WX4818N: it is the 0x19 mode bit 0x20 (set for tone / line-in, clear for voice — section 5.2), where the QA4818N
class uses page-1 0x1B (0x05 tone, 0x04 voice).

### 5.2 Microphone again after the input pin

Returning from the input pin to the microphone mid-transmission (`wx4818n_tx_mic`, the counterpart of the QA4818N
class's `qa4818_tx_mic`) writes the real microphone words (`wx4818n_mic`, the board's mic word), the voice drive on
0x31 (the board's voice calibration, not the line level) and the 0x19 voice path (0x0385 = base 0x0381 \| transmit
0x04, bit 0x20 clear). It must restore the real microphone words, not the input pin's source select
(`wx4818n_tx_aux`'s 0x10 = 0x0041, 0x18 = 0x2068): a plain voice key-up (below) never used that select, so a return
from the input pin that left the chip on it found no audio at all (the MCU had stopped driving the pin) until the
next key-up reset it (bench-found).

The key-up microphone words in section 5 step 5 (0x10 = 0xA380 \| level, 0x18 = 0x006E) are the microphone
pre-amplifier set-up, and `wx4818n_tx_run` leaves them alone for a plain voice key-up: overwriting them with the
source select on every key-up broke mic gain on the bench. That select is only `wx4818n_tx_aux`'s, for the input
pin; `wx4818n_tx_mic` undoes it. DTMF and APRS transmit (the input pin, section 5.1) are written and tested on air
(an IRLP repeater linked and unlinked by DTMF; APRS packets reached a digipeater and aprs.fi), but the line level's
deviation is not measured.

On air, the microphone sounds noticeably quieter after a DTMF digit than before one, for the rest of that
transmission (not a gradual recovery: stays low until the next key-up). The register state after
`wx4818n_tx_mic` matches a fresh key-up's exactly (checked word for word), and the compander is off for analog voice
either way, so this is not a register this driver writes — some other chip-internal state (a gain or limiter loop)
seems to not reset from a register rewrite alone. Not understood yet; a reset of the chip's run state
(`wx4818n_run`) around the return, instead of just the registers above, is untried.

## 6. Sub-audio

Registers 0x2C to 0x2F carry the CTCSS and DCS encoder and decoder. 0x2E is a data port: the top bits tag what the low
bits are.

| Item | Value |
|---|---|
| CTCSS word | trunc(Hz × 10 × 2^21 / 10^6), so Hz × 20.97152 (67.0 Hz gives 1405) |
| 0x2D mode, CTCSS | 0x0215 for a word below 0x0ACD, else 0x3215; receive at 259.2 Hz uses 0x2215, at 100.0 Hz 0x3215 |
| Receive CTCSS | detector threshold (0x2E, tag 0xE000) per standard tone, the word, 0x2485, word + 0x50 \| 0x4000, word - 0x50 \| 0x6000, 0x2C = 0x3850, then the 0x2D mode |
| DCS words | (w & 0xFFF) \| 0x8000, ((w >> 12) & 0x7FF) \| 0xA000, 0x0B03, 0x2B03, with w from `subaudio_dcs_word` |
| DCS inversion | by the 0x2D mode word (0x3294 inverted, 0x3214 normal); the code is never complemented |
| Tone off (transmit) | 0x2F = 0x0A0F, 0x2D = 0x3205 |
| Detector restart | 0x2F = 0x8A0F, then 0x0A0F |

## 7. Status, beep, outputs

| Register | Use |
|---|---|
| 0x0E | bit 14 carrier; bit 0 CTCSS heard; bit 6 DCS heard, normal; bit 7 DCS heard, inverted |
| 0x01 | bits 15:8 noise; the squelch closes above 0x50. With no signal in FM it wanders around a level 1 squelch (measured), so a board takes it as full in FM unless 0x0E has the carrier |
| 0x02 | bits 9:0 RSSI, on the scale of the 0x49 gain code (inferred) |
| 0x14 | tone generator: Hz × 0x28F5 / 1000. A beep: 0x14, 0x3C = 0x00FC, 0x3F = 0x3232, 0x2A = 0x1085, 0x16 = 0xB000, 0x18 = 0x2868; stop: the channel's mode words (0x2A, 0x19), 0x16 = 0, 0x3F = 0x3232, then the receive 0x18 (0x006E analog, 0x026E digital) |
| 0x52 | one output a write: index << 12 \| 0x40 \| level. The index is the bit number of the same output in the QA4818N class's 0x25 |

The driver keeps a shadow of the outputs and writes an output only when the output changes, each output's first
write always.

## 8. Superhet plan

`superhet_rx_plan` (shared with the QA4818N class, `drivers/rf/superhet/superhet.h`) places the LO for receiving a
frequency at an IF: below (frequency - IF) when that is at least 300 MHz, else above. Each IF has a spur band where the LO below lands on a spur: inside that band the LO goes above,
and the board swaps the digital polarity (section 4). The board gives the IF and the spur band; the IF can depend on
the revision code (section 3) and on which class holds the transceiver slot.

## 9. Jobs

A board sets a chip up for its role in one call. The sequences are the driver's; what differs between radios comes
from the board in `wx4818n_board_t` (the band table, 0x48 by channel, the microphone word).

| Job | Writes |
|---|---|
| `wx4818n_rx_run` | 0x56 = 0, the IF, band table, receive path, mode, 0x48 / 0x49 / 0x43, squelch (0x49), sub-audio, compander off, polarity (0x29), receiver on |
| `wx4818n_lo_run` | 0x56 = 0, VCO range and frequency, LO on |
| `wx4818n_tx_run` | the frequency, band table, transmit path, mode, channel words, 0x5C = 1, microphone, sub-audio, drive (0x31), keyed |

Analog transmit takes the calibrated drive with the tone's level. Digital transmit writes 0x31 = 0, as the QA4818N
class does for DMR: the baseband modulates.

The audio input pin's source select, path and drive (`wx4818n_tx_aux`, section 5.1 — DTMF, APRS) and the counterpart
that returns to the microphone mid-transmission (`wx4818n_tx_mic`, section 5.2 — the real microphone words, the
voice drive and the 0x19 voice path) are written and wired into a board; DTMF and APRS are tested on air. A plain
voice key-up (`wx4818n_tx_run`) never touches the source select, keeping the microphone words from section 5 step 5,
so the microphone and the input pin do not share one register state: the board's microphone-mute line picks which
audio physically reaches the chip, but `wx4818n_tx_mic` must still put the chip's own registers back to the
microphone state, not just unmute.

Not written yet for this class: the keyed-tone generator in FM transmit (the 1750 Hz burst). `wx4818n_beep` is the
generator, but the stock's transmit-tone set-up (its path, deviation and the mid-tone key) sits inside a larger
signalling state machine still to be reverse-engineered. The voice level for VOX has no known register (the stock
reads only RSSI, noise and the carrier flag at run time, never a voice level), so VOX stays off. Air band AM is not
this chip's: it is a separate receiver (a KTMicro part, or an RDA5807 that does FM broadcast only); the main chip has
no AM demodulator, so an air band channel plays as FM. A board refuses the unwritten transmit features with a
WX4818N in the slot instead of sending a carrier without its audio.

## 10. Open questions

| Item | Status |
|---|---|
| Upper bits of 0x56 | other values with high bits set were seen in use; their meaning is unknown |
| 0x0E bits 1-5, 0x01 bits 7:0 | unknown |
| Transmit bandwidth | no register found; 0x48 differs by bandwidth in receive |
| Noise and RSSI scale | inferred from the squelch comparisons, not measured |
| Microphone level table | five levels seen; a sixth may exist |
| 0x10 = 0x41 source select | the transmit audio source select (sections 5.1, 5.2) is 0x10 = 0x0041, 0x11 = 0x000A, 0x18 = 0x2068; the 0x10 value is the chip-class flag (1) left in the argument register, so its exact meaning (a source index?) is inferred, not measured |
| 0x19 transmit path bit | base 0x0381 (the stock writes this, and the clean 0x03A1 / 0x0385 mode words agree on it); bit 0x04 marks transmit active, bit 0x20 selects tone / line-in (set) over voice (clear). So voice transmit = 0x0385, tone / line-in = 0x03A5. Bit 0x20 overlaps the receive analog-mode bit (section 4), so the path is set after the mode. From the stock, untested on hardware |
| Key-up vs mid-transmission microphone | **Resolved** on the bench: a plain voice key-up keeps the key-up microphone words (0x10 = 0xA380 \| level, 0x18 = 0x006E, the pre-amplifier set-up) — overwriting them with the source select broke mic gain. The source select (0x10 = 0x41, 0x18 = 0x2068) and the 0x19 path bit (tone 0x03A5, voice 0x0385) are only `wx4818n_tx_aux`'s, for the input pin; `wx4818n_tx_mic` puts the real microphone words back instead (sections 5.1, 5.2). Open: on air the mic sounds quieter after a DTMF digit than before one, for the rest of that transmission, though the registers after `wx4818n_tx_mic` match a fresh key-up's exactly |
| VOX voice level | no microphone / voice amplitude register was found for this class. The stock's runtime register reads are all RSSI (0x02), noise (0x01) and the carrier flag (0x0E) for squelch; none reads a voice level. The QA4818N class reads 0x64 (the BK4819 voice amplitude); the WX4818N / BK4818 equivalent, if any, needs the data sheet or a bench probe (read candidate registers while the microphone has signal). VOX stays off for this class |
| Tone generator enable (0x16) | the beep / keyed-tone generator enable is 0x16 = 0xC800 (the stock value); an earlier 0xB000 was a guess. 0x16 = 0 stops it |

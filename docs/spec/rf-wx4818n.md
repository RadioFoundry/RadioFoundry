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
| 0x58, 0x5F, 0x60 | the receive range of a receiver tuned to the channel (no IF): 0xF1F0; 0x5F = 0x0468 below 390 MHz, 0x0569 from 390 MHz; 0x0309 |
| 0x5C | output stage: 1 transmitting, 0 receiving or an LO |

An LO starts with 0x5C = 0, 0x56 = 0, 0x56 = 6. A transceiver's receiver starts with the receive range, 0x5C = 0,
0x56 = 1. A receiver tuned to the channel starts with its receive range, then 0x56 = 1; its 0x5C value is the
board's (`wx4818n_rx_on_direct`).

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
| 0x48, 0x49, 0x43 | channel words, in receive and transmit; 0x48 is 0x082E on narrow FM, 0x9826 on wide FM and 0x09EE on a digital channel (`WX4818N_R48_*`): the bandwidth. In FM transmit 0x9826 doubles the deviation of all that is sent, the sub-audio too (a 1750 Hz tone 1.5 and 3.0 kHz, CTCSS 396 and 793 Hz), so the sub-audio level keeps its narrow word on both. Measured on a direct-conversion receiver: a carrier 6.25 kHz off a digital channel reads 24 dB lower with 0x09EE than with 0x9826, and with 0x9826 a strong signal 12.5 kHz off stops a DMR call. The wide FM value is unverified in receive |
| 0x49 | squelch threshold, the gain code the board compares the RSSI with |
| 0x29 | demodulator polarity for digital: 0x1090 normal, 0x10B0 where the IF spectrum is reversed (a superhet's LO above the signal, section 8). A direct-conversion receiver always takes 0x1090. Analog uses 0x1090 |
| 0x1A, 0x1B | compander (`wx4818n_compander`) |

## 5. Transmit

The transmit sequence, in order:

| Step | Writes |
|---|---|
| 1 | frequency (0x69, 0x68), the board's 0x53 band table |
| 2 | transmit path (`wx4818n_path(tx)`): equalizer rows for analog |
| 3 | mode words (0x2A, 0x19) and channel words |
| 4 | 0x5C = 1 |
| 5 | microphone: analog 0x10 = 0xA380 \| level, 0x11 = 0x0000, 0x18 = 0x0068 (0x041A and 0x006E are the receive words); digital 0x10 = 0xA3E0, 0x11 = 0x0423 |
| 6 | sub-audio (section 6) |
| 7 | analog: compander off, then the drive: 0x31 = level \| 0x1000 (0 = off) and the sub-audio level 0x2E = level \| 0xC000. Digital: 0x31 = 0 |
| 8 | VCO range, 0x2B = 0x708D analog or 0xF08D digital, 0x56 = 2 |

**The drive and the tone level are 16-bit words,** not the QA4818N class's calibration bytes: with bytes that small a second
radio never decoded the transmitted tone. The chip's own calibration block holds them: three drive words (above 300 MHz,
below 200 MHz, 200 to 300 MHz), the CTCSS and no-tone level, the DCS level, and a validity mark. The key-up writes
`0x31 = drive | 0x1000` and `0x2E = level | 0xC000`; a board gives the words in `wx4818n_board_t.tx_cal` and the driver
falls back to the bytes when there is none. `wx4818n_tx_words` picks the drive by band and the tone's level, the same
on both bandwidths, for every board that keys from the words. Where a radio keeps the block, and what it reads, is on
its hardware page. Measured on one radio, CTCSS deviates 396 Hz at 12.5 kHz and 793 Hz at 25 kHz.

The VCO needs a relock near 409.5 + 13n MHz (n = 0 to 6): within 150.01 kHz of a point, but not on the point itself,
the key-up continues 0x60 = 0x000F, 2 ms, 0x56 = 0, 0x56 = 2, 2 ms, then 0x60 back to the range value.

## 6. Sub-audio

Registers 0x2C to 0x2F carry the CTCSS and DCS encoder and decoder. 0x2E is a data port: the top bits tag what the low
bits are.

| Item | Value |
|---|---|
| CTCSS word | trunc(Hz × 10 × 2^21 / 10^6), so Hz × 20.97152 (67.0 Hz gives 1405) |
| 0x2D mode, CTCSS | 0x0215 for a word below 0x0ACD, else 0x3215; receive at 259.2 Hz uses 0x2215, at 100.0 Hz 0x3215 |
| Receive CTCSS | detector threshold (0x2E, tag 0xE000) per standard tone, the word, 0x2485, word + 0x50 \| 0x4000, word - 0x50 \| 0x6000, 0x2C = 0x3850, then the 0x2D mode |
| DCS words | (w & 0xFFF) \| 0x8000, ((w >> 12) & 0x7FF) \| 0xA000, 0x0B03, 0x2B03, with w from `subaudio_dcs_word` |
| Transmit level | 0x2E tag 0xC000, bits 9:7 an octave and bits 6:0 a mantissa: deviation about 17 Hz × 2^octave × (1 + mantissa / 128), bits above 9 ignored. The level is the same on a 25 kHz channel: 0x48 doubles the deviation |
| DCS inversion | by the 0x2D mode word (0x3294 inverted, 0x3214 normal); the code is never complemented |
| Tone off (transmit) | 0x2F = 0x0A0F, 0x2D = 0x3205 |
| Detector restart | 0x2F = 0x8A0F, then 0x0A0F |

## 7. Status, beep, outputs

| Register | Use |
|---|---|
| 0x0E | bit 14 carrier; bit 0 CTCSS heard; bit 6 DCS heard, normal; bit 7 DCS heard, inverted |
| 0x01 | bits 15:8 noise; the squelch closes above 0x50. With no signal in FM it reads 72-85; it starts to fall near -140 dBm (VHF) and -136 dBm (UHF) and reaches 0 within 30-35 dB, faster at VHF than at UHF. `wx4818n_noise_db` straightens it by a curve per band onto the core's squelch scale, so the levels sit at even steps of quieting; the squelch never reads the RSSI. On the radio measured, level 1 opened at -133 dBm, just over the floor, and level 9 at -117 dBm, 2 dB a level; a radio with another sensitivity opens at its own levels: a whole-number reading near 0 is a few dB a step, so a wider span would put two levels on one reading. A board without the conversion takes it as full in FM unless 0x0E has the carrier |
| 0x02 | bits 9:0 RSSI: quarter-dB steps, dBm = (word - 652) / 4. Measured within 0.5 dB from -115 to -50 dBm; below about -115 dBm the receiver's noise holds the word up |
| 0x14 | tone generator: Hz × 0x28F5 / 1000. A beep: 0x14, 0x3C = 0x00FC, 0x3F = 0x3232, 0x2A = 0x1085, 0x16 = 0xB000, 0x18 = 0x2868; stop: the channel's mode words (0x2A, 0x19), 0x16 = 0, 0x3F = 0x3232, then the receive 0x18 (0x006E analog, 0x026E digital) |
| 0x52 | one output a write: index << 12 \| 0x40 \| level. The index is the bit number of the same output in the QA4818N class's 0x25 |

The driver keeps a shadow of the outputs and writes an output only when the output changes, each output's first
write always.

## 8. Superhet plan

`superhet_rx_plan` (shared with the QA4818N class, `drivers/rf/superhet/superhet.h`) places the LO for receiving a
frequency at an IF: below (frequency - IF) when that is at least 300 MHz, else above. Each IF has a spur band where the LO below lands on a spur: inside that band the LO goes above,
and the board swaps the digital polarity (section 4). The board gives the IF and the spur band; the IF can depend on
the revision code (section 3) and on the transceiver's class. A unit can mix the classes, with QA4818N transceivers
behind WX4818N LOs. The LO's class doesn't set the IF: the IF belongs to the receiver's filters, which can differ
between models built with the same chips, so the board takes the IF from the model where it can tell. At the wrong IF a
radio hears only strong signals nearby (one measured about 57 dB low). Which model has which IF is on the radio's
hardware page.

## 9. Jobs

A board sets a chip up for its role in one call. The sequences are the driver's; what differs between radios comes
from the board in `wx4818n_board_t` (the band table, 0x48 by channel, the microphone word).

| Job | Writes |
|---|---|
| `wx4818n_rx_run` | 0x56 = 0, the IF, band table, receive path, mode, 0x48 / 0x49 / 0x43, squelch (0x49), sub-audio, compander off, polarity (0x29), receiver on |
| `wx4818n_lo_run` | 0x56 = 0, VCO range and frequency, LO on |
| `wx4818n_tx_run` | the frequency, band table, transmit path, mode, channel words, 0x5C = 1, microphone, sub-audio, drive (0x31), keyed |

Analog transmit takes the calibrated drive with the tone's level. Digital transmit writes 0x31 = 0, as the QA4818N
class does for DMR: the baseband modulates. P25, NXDN and YSF transmit the same way, with the soft modem's samples on the
baseband's DAC.

The audio input pin (`wx4818n_line_in`) replaces the microphone in FM transmit:

| Register | Line in | Line out |
|---|---|---|
| 0x10 | 0xA0A3, the line's gain at its linear top | kept until the next microphone set-up: the gain settles over hundreds of ms |
| 0x11 | 0x000A | 0x0000 |
| 0x18 | 0x2068: bit 13 takes the pin around the voice filters | 0x0068 |
| 0x19 | 0x03A5, the analog mode word with bit 2 | 0x03A1 |

With bit 5 of 0x19 set, the chip gates the microphone in FM transmit, which chops the voice. A board can write 0x0385
with the microphone and 0x03A5 with the line in.

FM transmit's tones (the 1750 Hz burst, keyed tones, DTMF, the roger beep) and APRS go into the pin from the MCU, on a
board that drives the pin (a PWM pin through the shared sample tap). The tone generator (0x14) is not used in
transmit. Because the gain on 0x10 settles slowly, a board that switches between tones within one transmission (DTMF
digits) keeps the line word until the transmission ends. APRS takes one coarse drive step up (0x31 + 0x0100) while
the tones play.

Not written yet for this class: the voice level for VOX. VOX never keys with a WX4818N transceiver.

As an air band LO, `wx4818n_lo_run` runs above the signal (137-166 MHz, inside the range its VHF LOs use). Below
it (79-108 MHz) is untested on this class.

## 10. Open questions

| Item | Status |
|---|---|
| Upper bits of 0x56 | other values with high bits set were seen in use; their meaning is unknown |
| 0x0E bits 1-5, 0x01 bits 7:0 | unknown |
| Noise scale | measured in FM on one radio at 155.1 and 440 MHz from -150 dBm; in DMR, P25 and NXDN the reading is raw and its curve not measured. The RSSI slope (quarter-dB steps) is measured on both bands; the offset depends on the board's front end, so a board adds its own correction by frequency (`drivers/rf/rssi_cal`) |
| Microphone level table | five levels seen; a sixth may exist |

<!-- SPDX-License-Identifier: MIT -->
# Retevis RT10 hardware

A DMR and FM handheld for 902-928 MHz on the HR_C7000 SoC, with an FD6818 or a BK4829 RF chip, no display and a 16-position channel
knob. A value marked `(measured)` was checked on a radio running RadioFoundry, `(unverified)` is not confirmed on a radio,
and `(?)` is not determined. Unmarked values come from the radio's observed operation and the board's
markings.

## 1. Chips

| Part | Marking | Role |
| --- | --- | --- |
| SoC | HR_C7000 | C-SKY CK803S core and DMR baseband |
| RF transceiver | FD6818, or BK4829 on some units | receive and transmit, on a two-wire bus (section 7); the ID in register 0x00 tells them apart (7.5) |
| Reference | 26 MHz TCXO | the FD6818's reference; the modem's DC bias sets its frequency (section 4.1). Marking unverified |
| SoC crystal | unmarked | 24 MHz (unverified: the PLL settings give 168 MHz only from 24 MHz) |
| Program flash | GD25Q16C, JEDEC C8 40 15 (measured) | 2 MB, execute in place at 0x03000000 |
| Data flash | GD25Q16C | 2 MB on SPI0 (section 4) |
| Audio | NJM2904 dual op amp | analog, no control lines |
| Clock | SoC RTC, no backup cell | no coin cell or backup capacitor on either side of the board. The SoC RTC is on I2C2 (address 0x70). The long two-pad crystal marked `EAUE` beside the SoC is probably its 32.768 kHz crystal (from the package; not measured). Not measured: whether the RTC stays on the main battery with the radio off. RadioFoundry doesn't use the RTC on this radio |

## 2. Boot and program flash

There is no vendor loader. After reset the boot ROM offers its serial download window on UART0 (the accessory jack's
programming cable; measured), then reads the flag at flash 0 and jumps to the address it names.

| Range (flash offset) | Content |
| --- | --- |
| 0x000000 | ROM flag `74 68 64 0C` (`thd\x0c`), then the entry address, little endian |
| 0x001000-0x00BFFF | unused by RadioFoundry |
| 0x00C000 | the RadioFoundry application (linked for 0x0300C000) |
| 0x0E8000-0x0FFFFF | the codec slot |
| 0x100000-0x1FFFFF | unused |

- RadioFoundry's flag names 0x0300C000. When the board profile has `rom_entry` (board.toml `[flash.stub]`),
  `stub/stubtool.py --write-app` erases the application's start sector first, writes and verifies the rest of the
  application, then the flag sector, and the start sector last, its first page after the rest of that sector. The
  radio reads committed only when the application's first page is not blank and sector 0 holds a flag naming an entry, so no restart leaves the loader over a half-written image. A flag naming
  the original firmware's entry counts too (a radio never installed, or restored); the install verifies the flag
  sector after writing. A rerun keeps the flag sector the first run planned.
- The original image starts at 0x1000 and runs to about 0x78000, so installing RadioFoundry overwrites it. Only a full
  2 MB backup (`stubtool --progmem FILE` with the board profile, or the web flasher's backup) puts it back: the web
  flasher's restore of that backup writes the application area, with the backup's flag sector before the start sector
  ([web-flasher.md](../dev/web-flasher.md#a-board-the-boot-rom-starts-directly)).
- The web flasher installs as stubtool does: the flag sector just before the start sector, which goes last.
- The boot ROM's window is the recovery path: with the radio off, `stubtool PORT --write-app IMAGE`, then switch it on.
- When no answer to its greeting reaches it, the ROM sends the address it starts, little endian, and starts it:
  `00 c0 00 03` with RadioFoundry's flag, seen 79 ms after the greeting (one power-on, through a PL2303 cable).

Start-up state: the boot ROM leaves the SoC on the 24 MHz oscillator and the XIP controller in single-bit mode. The
platform's clock set-up (platform/hrc7000/clock.c) starts the PLL at 168 MHz CPU and 84 MHz APB.

## 3. Pins

Index = GPIO pin index (0-31 PTA, 32-63 PTB, 64-95 PTC). The IO mux stays at its reset default except SPI0 (IO_DIPLEX1
bits 8:3 cleared, bits 29:27 set).

| Pin | Index | Use | Level |
| --- | --- | --- | --- |
| PTA0-PTA4 | 0-4 | JTAG (unverified: the unpopulated 7-pad header) | |
| PTA5 / PTA6 | 5 / 6 | a second two-wire bus, no device found | |
| PTA7 / PTA8 | 7 / 8 | FD6818 clock / data | bit-banged |
| PTA18 | 18 | data flash chip select | low = selected |
| PTA20-22 | 20-22 | SPI0 clock, MOSI, MISO (unverified) | |
| PTB0 | 32 | TX supply | high = on |
| PTB1, PTB2, PTB6, PTB21 | 33, 34, 38, 53 | channel knob code bits 2, 1, 3, 0 | |
| PTB3 | 35 | PA select | high = on |
| PTB4 | 36 | RX supply | high = on |
| PTB5, PTB7 | 37, 39 | LEDs: PTB5 green, PTB7 red (measured: red at power-up and in TX, green on MON) | high = on |
| PTB8 | 40 | speaker amplifier | high = on |
| PTB9, PTB10 | 41, 42 | side keys | low = pressed (unverified) |
| PTB11 | 43 | PTT; also the cable's serial line | low = pressed |
| PTB12 | 44 | power latch | high = stay on |
| PTB13 | 45 | the FD6818's AF into the amplifier: high with an open squelch, low for beeps and DMR voice | high = passes |
| PTB17 | 49 | power switch sense | high = off (measured) |
| PTB26 | 58 | FD6818 GPIO6, its squelch output (measured) | high = open; low with PTB27 high: a held match (section 7) |
| PTB27 | 59 | FD6818 GPIO0, the sub-audio compare result (measured) | high = the tone or code is heard |
| PTB28 / PTB29 | 60 / 61 | voice prompt chip clock / data | |
| DAC B | | PA control, after IO_DIPLEX2 bit 28 is cleared | 0 = off |
| DAC C | | routed to its pin (IO_DIPLEX2 bit 29), 1762 at start-up: the modem's AF ADC bias (7.1) | |
| ADC channel 2 | | battery | divider: ? |
| UART0 | | programming cable, 115200 8N1 under RadioFoundry | |

The transmitter is off with PTB0 and PTB3 low, PTB4 high and DAC B at 0 (`board_rf_safe`).

### 3.1 The cable line

PTT (PTB11) and UART0's RX pad are one line on the K-type jack (two prongs); the PTT gate is in
[gotchas](gotchas/16-input.md) 16.2. UART0's TX is a separate line: the radio doesn't receive its own characters.

The line can't take both directions at once (measured, with a K-type FTDI cable). When the radio starts sending
while the host is still sending, the line is clamped low within milliseconds and stays low until the power is
switched off ([gotchas](gotchas/16-input.md) 16.5):

| Check, the line latched | Result |
| --- | --- |
| The radio | runs on: keys, LEDs, the host link task's loop |
| The host | receives nothing more from the radio; the radio receives nothing |
| PTB11 driven high by the SoC, read while driven | low |
| The cable unplugged; its USB-serial chip reset | low |
| The SoC reset by the watchdog | low |
| A power cycle | released |
| Trigger | pppd: LCP's ConfAck and an Echo-Request back to back; debug link requests sent without waiting for the answers (15 ms). Requests answered in turn never latched it |

RadioFoundry: a host port write waits for 2 ms with no received character first (`HRC_HOST_TX_IDLE_MS` in
`boards/rt10/board.mk`), and PPP is off (`boards/rt10/config.mk`). The MMDVM hotspot and KISS hosts also send at
any time; unchecked. A latched line doesn't count as PTT, and the LEDs flash red and green fast to ask for a power cycle
([gotchas](gotchas/16-input.md) 16.5). Checked, with TX inhibited, on a radio latched with debug link requests sent without waiting for the answers: the link died within a second, the LEDs alternated red and green, the PTT key did nothing, and a power cycle restored the link.

Cables by USB-serial chip, one cable each:

| Chip | RT10 |
| --- | --- |
| FTDI (K-type) | works: boot ROM load, stub, debug link, every HIL run |
| CH340 (K-type, Linux) | no answer to the debug link and no byte received, also after a replug and a power cycle; the same cable works with a DM-32UV |
| PL2303 (K-type, macOS) | the adapter stops sending (below); a PL2303 in a good state is not checked |

The RT10 needs an FTDI cable until another chip is shown to work.

A cable whose adapter stopped sending ([gotchas](gotchas/16-input.md) 16.6), measured with one K-type PL2303 cable on macOS:

| Check | Result |
| --- | --- |
| Radio to host | works: the boot ROM's greeting arrives intact at 115200 baud |
| Host to radio | nothing: the ROM takes no answer and starts the firmware; RadioFoundry answers no debug link request |
| The host's port | takes about 1 KB and sends none of it, also with the cable pulled out of the radio |
| Break, DTR and RTS, flow control, baud rates, the port reopened | no change |
| The cable's USB end unplugged and plugged back in | sends again, until a port is closed with data still going out |
| The LEDs, that cable in | flash red and green fast from 2 s after the start; they stop when the cable is pulled out of the radio (no latch) |
| A power cycle without the cable | no flash |

## 4. Data flash (2 MB, SPI0)

SPI0, mode 0, chip select PTA18 by GPIO. Read 0x03, page program 0x02, 4 KB erase 0x20, status 0x05, write enable 0x06.

| Range | Content |
| --- | --- |
| 0x001300-0x031FFF | the original firmware's settings and channels (kept, never written by RadioFoundry) |
| 0x100000-0x1FDFFF | RadioFoundry: settings, journal, open-firmware codeplug images, native codeplug (`boards/rt10/board.c`) |
| 0x1FE000-0x1FEFFF | activation block tied to the SoC's eFuse ID: never written |
| 0x1FF000-0x1FFFFF | factory calibration (section 4.1): never written |

### 4.1 Factory calibration

Byte tables of 15 entries, one per 10 MHz step. The step for a frequency is (frequency / 10 MHz) minus the base byte,
held between 0 and 14. Offsets are from 0x1FF000. 0xFF is an entry the factory didn't fill. RadioFoundry copies the
tables at start-up (`boards/rt10/calibration_rt10.c`) and transmits only with a valid base.

| Offset | Content |
| --- | --- |
| 0x1A9 | the modem's TX center (SIG_CENTER), one byte: the TCXO's tune (below) |
| 0x470 | base: the first step's frequency / 10 MHz (90 on the radio checked; 80-95 accepted) |
| 0x51D / 0x52C | PA control level / 16 (DAC B), high / low power |
| 0x559 | 15 pairs: the first byte the modulation balance (the modem's MOD_BIAS), the second not used |
| 0x5B5 / 0x5C4 | FD6818 PA gain (0x28), high / low power; the high one is capped at 7 |
| 0x5D3 / 0x5F1 | key-up delay / 10 us, high / low power: RX supply off to the TX state |
| 0x600 | key-down delay / 10 us, before the ramp down |

The TX center and the step's modulation byte go into the modem's SIG_CENTER and RF_MOD_BIAS_CTRL at start-up and at
every receive set-up, as on the other HR_C7000 radios (`boards/rt10/radio_rt10.c`). The modem's MOD1 DC level is the
TCXO's control voltage, so these bytes set the frequency of receive and transmit alike. With the modem never powered,
the radio measured 28.2 ppm low: its carrier at 927.4738 MHz for 927.5, and its receiver's peak 25 kHz low. With them
written, the carrier measured +0.47 ppm (section 5) and the receiver peaks on the bench's frequency.

## 5. Power and transmitter

| Item | Value |
| --- | --- |
| Power latch | PTB12 high from start-up; low lets the radio turn off |
| Power switch | PTB17, high = off (measured). RadioFoundry switches off as on every knob radio ([radio-features.md](radio-features.md) 5.5) |
| Battery | ADC channel 2; scale ? |
| PA | DAC B drives the PA's power control; levels per frequency step come from the calibration (section 4.1) |
| Power levels | L and H: the calibration's low and high sets |

FM key-up, in order. Measured: the chip's TX state and frequency, the pin levels and the
signal on air (927.5 MHz at L, the modem's bias written as in section 4.1: the carrier 436 Hz high, +0.47 ppm, on
the SDR bench, whose own correction is good to about 0.5 ppm).

1. The FD6818's TX words while it still receives (0x40 0x3AD0 with or without sub-audio, the sub-audio, PA gain 0x28
   with the gain in both 3-bit fields), the speaker off, PTB3 and PTB0 low.
2. The key-up delay, then PTB4 (RX supply) low.
3. The FD6818 to the TX frequency, idle, then TX state 0xC1FE (0xC1FA for a tone).
4. DAC B powered, PTB3 and PTB0 high, DAC B ramped to the calibration's level: 180 steps of 2 us on a smoothstep curve.

The voice doesn't use the RF chip's microphone input, on either chip. The microphone goes to the HR_C7000's codec
(`FM_MIC_DB`, 11 dB, matching the other HR_C7000 radios), and its FM transmitter modulates the reference on MOD1, as
DMR's 4FSK does (`fm_voice` in `boards/rt10/radio_rt10.c`). The chip's microphone stays off; its sub-audio and tone
generator work as before. The microphone is muted under a tone burst, DTMF and the sub-audio's tail. `fm_tx_limit` is
3 at 12.5 kHz and 8 at 25 kHz. Measured on the FD6818 (927.5 MHz, L):

| Check | Deviation |
| --- | --- |
| 1200 Hz on the cable's line, chip's microphone input | 6 Hz; 10 Hz with PTB13 high |
| The same tone, HR_C7000 at 23 dB | 300 Hz at 12.5 kHz, 268 Hz at 25 kHz |
| CTCSS 100.0 Hz with it | 342 Hz at 12.5 kHz, 684 Hz at 25 kHz |
| DCS 023 normal and inverted, with the turn-off code | 257 Hz, decoded |
| 1750 Hz burst | 1948-2201 Hz |
| Speech, 11 dB, limiter 0x0F (open), 12.5 kHz, no CTCSS | 4766 Hz max peak, 3538 Hz p90, 549 Hz voiced rms |
| Speech, 15 dB, limiter 4, 12.5 kHz, no CTCSS | 2309 Hz max peak, 2029 Hz p90, 545 Hz voiced rms |

Per [modem-hrc7000.md](modem-hrc7000.md) 8.4 (ceiling = limiter x TX coef x ~12.9 Hz), the RT10 runs ~1.21x above the
nominal rule (2309 Hz measured vs 1910 Hz nominal at limiter 4). Limiter 3 at 12.5 kHz targets ~1.7 kHz voice (~2.1 kHz
with 342 Hz CTCSS, under 2.5 kHz) and limiter 8 at 25 kHz targets ~4.0 kHz voice (~4.7 kHz with 684 Hz CTCSS, under
5 kHz); those final pairs remain to be confirmed with one clean speech capture per bandwidth.

Key-down: the FD6818 back to receive, the key-down delay, the ramp down, DAC B 0, PTB0 and PTB3 low, DAC B powered
down, 100 us, the receiver retuned, PTB4 high.

## 6. Keys and knob

Two side keys and PTT are direct inputs. The 16-position channel knob gives a 4-bit code on four inputs (bits 3..0 on
PTB6, PTB1, PTB2, PTB21, read high = 1). The code is not the position in order and not a Gray code (measured, one
position at a time from the counterclockwise stop):

| Position | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Code | 6 | 2 | 9 | 12 | 5 | 1 | 10 | 14 | 15 | 7 | 0 | 8 | 13 | 4 | 3 | 11 |

Between positions 3 and 4 the code read 13 (position 13) for up to about 100 ms (measured), so the firmware takes a
code once it has held 150 ms. The knob is read as a position, not as steps: position N selects the zone's channel N,
at power-on too ([ui.md](ui.md) 3). The diagnostics page shows the raw code (`knob raw`), the debug link view the
position (`input.switch_pos`, 0-based).

## 7. FD6818 bus

A two-wire bus (I2C style) on PTA7 (clock) and PTA8 (data), device address 0xE2 write / 0xE3 read, 16-bit registers,
bit-banged (measured). The register map is the FD6818's (`drivers/rf/fd6818/fd6818.h`): state 0x03, page select
0x7F. On this bus page 1's registers are addressed from 0x80 (0x7F = 1, then register | 0x80).

| Item | Value |
| --- | --- |
| ID (0x00) | 0x6818 (measured); 0x4829 on a radio with a BK4829 (7.5) |
| States (0x03) | receive 0xBFF1 (reads back 0xBFF5), TX 0xC1FE, TX with a tone 0xC1FA; every change through 0 |
| Band | 902-928 MHz is the chip's band from 740 MHz: 0x1A = 0x1F80, 0x40 = 0x3AD0; other receive frequencies take the driver's word for their band (`fd6818.c`) (measured: -34 dBm read from a signal the band word 0xBF24 left at the floor) |
| Bandwidth (0x43) | 0x4048 at 12.5 kHz, 0x3028 at 25 kHz |
| Receive set | the power-on tables and the analog words in `boards/rt10/radio_rt10.c` |
| AF output (0x47) | 0x7140 receive, 0x7040 mute (TX) |
| GPIO | 0x25-0x27: GPIO0 the sub-audio compare, to PTB27; GPIO6 squelch, to PTB26 (measured) |
| Noise (0x65) | no signal: 38-44 raw at 904-927.5 MHz (measured), inside the core's squelch range, so the driver adds the FD6818 offset (`bk48xx_noise`) |

Sub-audio decode (measured with CTCSS 100.0 Hz and DCS 023N): the right tone or code raises PTB27, a wrong one and no
carrier leave it low. A match with CTCSS is held: PTB27 stays high after the carrier (9 s watched) and through the next
carrier, even one with another tone (131.8 Hz after 100.0 Hz, 4.6 s). Writing the sub-audio word (0x51) again clears
it, and a new match then takes about 120 ms. The driver counts PTB27 only with PTB26 (squelch) high, and writes the
sub-audio set again when it finds PTB26 low with PTB27 high. The chip doesn't tell DCS polarity apart: 023N is heard with 023 set normal or inverted.

### 7.1 DMR

The HR_C7000's 4FSK goes on the TCXO through MOD1 (section 4.1), and each burst runs the FM key-up and key-down,
started by the modem's RF TX interrupt. RadioFoundry runs the bursts from the shared RF-burst task
([modem-hrc7000.md](modem-hrc7000.md) 3.1a) with the sequences in `boards/rt10/radio_rt10.c`. The values:

| Item | Value |
| --- | --- |
| FD6818 digital set | the DMR entry: 0x04 = 0x0300, 0x48 = 0x6C5C, 0x4B = 0xE442, 0x73 = 0x569A (AFC off), 0x7E = 0x349E (TX DC filter bypassed), 0x23 = 0x8F87 (AF DAC level 7), then 0x43 = 0x7E08 and 0x77 = 0xC0FF (the analog set writes 0x80EF). Without the 0x77 word the speaker hisses through a DMR key-up, with a pulse at the burst rate; with it the speaker is silent (listened to). The FD6818 guide's DMR bypass mode lists the same 0x48, 0x4B, 0x73 and 0x7E words ("cic mode"). Leaving DMR, the analog set writes the power-on words back (0x48 = 0x6C4C) |
| 0x7D | 0x4000 in the digital set, 0x8000 in FM. Bit 15 is an automatic digital gain: with it on, bits 12:8 read back changing. It follows the envelope of a P25 Phase 2 signal, which isn't constant, and holds its signal-to-noise ratio at 15 dB however strong it is. With a fixed gain it is 23.5 dB at -60 dBm and 21.5 dB at -76 dBm, the same for gain 0 and 8 (measured) |
| 0x4B | 0xE442 puts the demodulated 4FSK on the AF output. With the power-on 0x223C the modem's PHASE_OUT range stays within about ±40 counts of its center during a call (a few millivolts at its AF ADC) and the modem never syncs; with 0xE442 it reaches the ±2432 limit (measured) |
| AF output (0x47) | receive 0x4140 (to the modem; analog 0x7140); at a burst's TX 0x6740, written before the tune |
| 0x40 | 0x3AD0: the band select in every tune writes it, so a burst transmits with it |
| States (0x03) | receive 0xBFF1, TX 0xC1FE, each through 0 |
| Modem RF_MODE | 0x034C9860: AF gain 0x4C, TX symbol mapping not inverted (bit 7 clear) |
| RF TX interrupt lead | RF_CONTROL b13:8 = 0x1A (2.6 ms) |
| Modem ADC gain (GCR_ADCL) | 23 dB, listened to through a parrot. The other HR_C7000 radios use 11 dB. `make RT10_DMR_MIC_DB=N` |
| DAC C | the modem's AF ADC bias (its N input): each step moves the PHASE_OUT center about 9 counts. The set-up level is 1762; RadioFoundry writes 1850 (the BK4829: 1620, 7.5) entering DMR and 1762 leaving it. With the FD6818, AMBE bits corrected per frame on a bench voice call (234 frames each, measured): 1762 0.83-0.86, 1800 0.51, 1825 0.45, 1850 0.05, 1875 0.09, 1900 0.16, 1950 0.50, 2050 0.89; at 1680 no sync. `make RT10_DMR_DAC_C=N` |

Burst TX on, from the RF TX interrupt: the calibration's key-up delay (section 4.1), PTB4 (RX supply) low, the
FD6818 to the TX frequency in its TX state, PTB3 and PTB0 high, DAC B ramped to the calibration's level. TX off: the
ramp down, PTB0 and PTB3 low, 100 us, the FD6818 back to the receive frequency (0x4140, 0xBFF1), 100 us, PTB4 high.
The calibration's key-down delay is counted from the modem's RF RX interrupt; RadioFoundry holds the TX until the
burst's last symbol instead.

RadioFoundry's lead is not a fixed 2.6 ms: it is the shortest 100 us step that has the PA up for the first
symbol, 0.85 ms after the lead (`rt10_dmr_rf_tx_lead`, `boards/rt10/rt10.h`). After the RF TX interrupt plus the
calibration's key-up delay, the TX on sequence has the PA within 1 dB of the plateau at 2.53-2.66 ms and its ramp done
at 3.0-3.12 ms; the model takes 2.9 ms, which puts the 1 dB point at least 0.24 ms ahead of the first symbol. With the
low set's 450 us key-up delay at 927.5 MHz the lead is 2.5 ms, and the receiver goes off 2.9-3.0 ms before the first
symbol whatever the key-up delay. The ramp's 180 steps of 2 us take about 0.5 ms with the level's arithmetic, which
is 32-bit (`core/radio/apc_ramp.h`); a 64-bit divide per step made it 0.7 ms.

The key-up delay counts from the RF TX interrupt, not from the RF task's wake (up to 0.42 ms later), and a burst
whose interrupt came late (up to 0.32 ms: the modem's interrupts are masked while the slot engine holds its lock) is
timed from the 60 ms frame grid of the burst before (modem-hrc7000.md 3.1a). Before both, one or two bursts in 35
started their TX on 0.3-0.5 ms late, with the PA coming up in their first symbols. The first burst of a transmission
has no grid yet: its interrupt comes about 0.25 ms late, which the lead's margin covers.

Measured (927.5 MHz, lowest power, 2 s key-ups, against the first symbol; PA within 1 dB of the plateau):

| Build | PA up | Carrier gone after the last symbol |
| --- | --- | --- |
| 64-bit ramp, lead 2.6 ms | -0.31..-0.27 ms | +0.62..+0.69 ms |
| 32-bit ramp, lead 2.6 ms | -0.48..-0.40 ms | +0.23..+0.40 ms |
| 32-bit ramp, lead 2.3 ms | -0.12..+0.02 ms, late bursts to +0.35 ms | +0.12..+0.40 ms |
| Timed from the interrupt and the grid, lead 2.3 ms (3 key-ups, 114 bursts) | -0.23..-0.04 ms | median +0.41 ms |
| Timed from the interrupt and the grid, lead 2.5 ms (5 key-ups, 190 bursts) | -0.48..-0.30 ms; the first burst of a key-up -0.06..-0.02 ms | median +0.40 ms; the first burst of a key-up up to +0.73 ms |

Measured on the SDR bench (927.5 MHz, lowest power):

| Test | Result |
| --- | --- |
| DMR transmit, 6 s key-up, decoded by the bench | 106 bursts at 60.0 ms: 3 LC headers, 17 superframes, terminator; CC 2; group voice from the radio's ID; every FEC check passed, 0 AMBE bits corrected; deviation 1904-1913 Hz, frequency error within ±60 Hz. The diagnostics line: 106 keyed, 106 ended, none late |
| DMR receive, a bench group call of recorded speech (78 voice bursts, 234 AMBE frames) | the call decoded (source, talkgroup, group, CC 2); 78 of 78 voice bursts, 3 headers, 2 terminators, no CRC errors; 234 of 234 frames played, none concealed or lost, 4 and 5 bits corrected on two calls; PCM peak 16707 |

### 7.2 APRS

The FD6818 has no AFSK path of its own, so APRS goes through the HR_C7000 (`platform/hrc7000/hrc_afsk.c`):

| Direction | Path |
| --- | --- |
| Transmit | The voice's path (section 5): the RF chip keys up with its microphone off, and the HR_C7000's FM transmitter plays the AFSK from its prompt FIFO onto MOD1 (the TCXO, as DMR does). Ring play alone sent a bare carrier, so the tones take the codec mixer (`hrc7000_codec_dac_to_tx`, [modem-hrc7000.md](modem-hrc7000.md) 8.4), which also keeps the microphone out. The FM limiter (`fm_tx_limit`) goes to 0x0F at both bandwidths for the packet; the default 4 held the peak to 1.66 kHz. Level: `amp_per_level` 55 in `boards/rt10/radio_rt10.c` |
| Receive | The HR_C7000 in FM receive copies the FD6818's AF output (0x47 = 0x7140) to the CPU (`fm_rx_audio.c`). The AF output stays on while APRS listens; the modem's FM_PLAY stays off |

Measured on air (927.5 MHz, lowest power): the frames decode with a valid FCS, 3.0 kHz peak deviation at the default
level, 2.8 dB less at the 1200 Hz tone than at the 2200 Hz tone. Receive is not yet measured on air.

### 7.3 Air interface (`CONFIG_P25`, `CONFIG_NXDN`, `CONFIG_YSF`)

`board.air` and `board.baseband` are the HR_C7000's provider and receive tap ([modem-hrc7000.md](modem-hrc7000.md) 10),
under `CONFIG_DMR`. A session runs in DMR: the FD6818 keeps its DMR set-up (7.1), so the receive copy carries the 4FSK
the modem's AF ADC sees, and a transmission keys the RF through the burst sequences of 7.1 once for its whole length.
The radio has no VFO, so the modes run on stored channels.

The receive copy's response, measured (dB, 0 at 1 kHz): 0 to 1.5 kHz, -0.2 at 2.0, -1.6 at 2.4, -4.3 at 2.75, -7.3 at
3.0, -11.7 at 3.25, -17.8 at 3.5; its phase is linear within about 2 degrees. It doesn't change with the level. The
receive table (`rx_eq`) in `boards/rt10/dmr_rt10.c` corrects it. The table is chosen for the fewest wrong symbols in all
modes, weak signals included, not for the flattest response: a flatter table lost more NXDN 9600 and Phase 2 frames on
the same recordings, and P25 Phase 1 was the same with both. Without a table no P25 Phase 2 call decodes and NXDN at
9600 bit/s loses most weak calls. Phase 2 also needs the fixed digital gain of 7.1 (0x7D). A call of 2000 Phase 2 voice
frames on a trunked site, by the level the radio reads: at -61, -71 and -81 dBm all received, none bad; at -91 dBm 73 %.

Checked on air inside 902-928 MHz against the SDR bench, lowest power, the radio on its antenna:

| What | Test | Result |
| --- | --- | --- |
| P25 transmit on a stored channel | `test_p25_stored_channel_tx` | decoded off air: the channel's NAC, talk group and unit ID |
| P25 receive | `test_p25_scan_from_bench` (zone, dual) | a bench call stops a zone scan and dual watch on the P25 channel |
| P25 trunked receive | `test_p25_trunk_rx` | the control channel found, the grant followed and the call decoded |
| P25 trunked transmit ([p25-trunking.md](p25-trunking.md)) | `test_p25_trunk_tx` | control channel at 927.0, inbound 927.5: registration, affiliation, a voice request, and a call on the granted voice channel (927.25), twice |
| NXDN transmit, 4800 bit/s, stored channel | `test_nxdn_stored_channel_tx` | decoded off air: the channel's RAN, unit and group |
| NXDN receive, 4800 bit/s | `test_nxdn_scan_from_bench` (zone, dual) | a bench call stops a zone scan and dual watch on the NXDN channel |
| NXDN, 4800 and 9600 bit/s | `test_nxdn.py` | 14 tests passed |
| YSF | `test_ysf.py` | 15 tests passed. The refusal to transmit DN without the codec is not checked |
| DMR Tier III trunking | `test_t3_site.py` | 19 tests passed. The site's order to stop transmitting is not obeyed within 4 s, and too few control blocks with a bad checksum are taken when the channel accepts them. The other HR_C7000 radio tested has both faults |

P25 Phase 1 beside a second carrier of the same level, one 10.4 s call per run (RSSI as the radio reads it):

| RSSI | Carrier 12.5 kHz above | Carrier 12.5 kHz below |
| --- | --- | --- |
| about -13 dBm | 16-18 of about 510 voice frames bad | nothing decoded |
| -54 dBm | 4 of 513 bad | nothing decoded |
| -79 dBm | 0 of 522 bad | 0 of 522 bad |

A very strong carrier 12.5 kHz below the channel therefore blocks P25. A narrower receive filter (0x43 = 0x4808) makes
no difference. The receiver is centered: P25 decodes from 4 kHz below to 4 kHz above the channel's frequency, with
errors toward the edges.

Not checked: a radio of another make, a live trunked system, sensitivity.

### 7.4 Receive past the rated band

16-575, 719-823.9875, 849.0125-868.9875, 894.0125-902 and 928-999.99999 MHz. Receive only, in every mode the radio
receives, always on: the radio has no VFO or menu, so only a channel programmed there tunes there
([radio-features.md](radio-features.md) 6.2). 902-928 MHz is still the only range that transmits.

| Range | Basis |
|---|---|
| 16-575 MHz | The synthesizer's lower half ([rf-fd6818.md](rf-fd6818.md#synthesizer-lock)), which locks from 15.0 MHz to 576.25 MHz |
| 575-719 MHz | Not listed: neither half locks from 576.5 to 717.75 MHz |
| 719-999.99999 MHz | The upper half, which locks from 718.0 MHz to 1152.25 MHz. A channel record holds eight digits in 10 Hz units, so no channel can be programmed higher |
| 824-849 and 869-894 MHz | Not listed, although the synthesizer locks there: the US cellular telephone bands. The ranges beside them end 12.5 kHz short, so a 25 kHz channel's passband stays outside too |

The edges are measured on one unit in 0.25 MHz steps, with 0x1A = 0x2F50 at the top of the lower half and 0x1F80 in the
upper half. Programmed channels from 16 to 999.9875 MHz tune and lock (16 frequencies tried). The 1 MHz margin is for
temperature. The band word matters on this radio: with 0x1A = 0 the synthesizer didn't lock anywhere tried (540-580 and
720-780 MHz).

Not measured: the sensitivity and the spurs. Expect only strong signals far from 902-928 MHz. The lock watch
(radio-features.md 6.2.1) refuses to transmit when the synthesizer has no lock.

### 7.5 BK4829

Some RT10s carry a BK4829 ([rf-bk4829.md](rf-bk4829.md)) on the same bus: a user's support info showed the RF ID
0x4829, and that radio had no receive or transmit while RadioFoundry drove only the FD6818. RadioFoundry reads registers
0x00 and 0x01 at start-up: 0x6818 takes the FD6818 path of section 7, 0x4829 the BK4829 one, and any other ID leaves
the radio undriven and refuses every transmission. The board lists both in `BOARD_RF_CHIPS := fd6818 bk4829`
([rf-bk48xx.md](rf-bk48xx.md#accepted-chips)). The support info's RF line names the chip (`BK4829 id 4829 rev XXXX`),
and the diagnostics line shows the ID.

A user's RT10 with this chip (revision 238B) sends and receives DMR, P25 and NXDN and receives FM with the DAC C value
below. With the FD6818's 1850 it received none of the three. Its FM transmissions had no microphone audio through the
chip's own input; the route through the HR_C7000 (section 5) hasn't run on that radio yet.

The BK4829 runs on the `bk48xx.h` engine with the board's own set-up, `rt10_bk4829_setup` (`boards/rt10/bk4829_rt10.c`):
state at 0x30, no page select, no 0x1A band word. The board's per-chip layer (`boards/rt10/rfchip_rt10.c`) writes the
calibrated words; the tone generator and the sub-audio steps are the driver's (`drivers/rf/bk4829/bk4829_setup_tx.c`).

| Item | Value |
| --- | --- |
| Power-on | 0x00 = 8000 then 0000; 0x37 9D1F, AGC table 0x10-0x14 = 0318 033A 03DB 03DF 0210, 0x49 AAB2, 0x7B 73DC, 0x7D E920, 0x48 338F, 0x40 34F0, 0x1C 07C0, 0x1D E555, 0x1E 4C58, 0x1F C65A, 0x3E 94C6, 0x73 4691 (AFC off), 0x77 88EF, 0x19 1041, 0x28 0B40, 0x29 AA00, 0x2A 6600, 0x2C 1822, 0x2F 9890, 0x53 2028, 0x7E 303E, 0x46 600A, 0x4A 5430; then 0x4D and 0x4E with their low bytes set to 0xFF |
| FM | 0x3F 0000, 0x48 B180 + the level nibble, 0x28 0B00 + the noise level, 0x32 0244, 0x47 4142, 0x7D E920, 0x2B 0000 (AF filters on), 0x7E 303E, 0x19 1041 |
| DMR | 0x32 0244, 0x47 6943, 0x7E 3006 (AGC automatic, TX DC filter bypassed), 0x28 0B40, 0x48 B384, 0x19 9041, 0x7D E960, 0x2B 0707 (every AF filter off), 0x52 028F |
| RX / TX | RX: 0x32 0244, 0x37 9D1F, 0x52 028F, 0x37 9F1F, 0x30 0000, 0x30 BFF1. TX: 0x37 9D1F, 0x52 028F, 0x28 0B40, 0x30 0000, 0x30 C1FE. 0x37 bit 9 is set in RX only |
| DMR bursts | through idle, the DMR 0x47 / 0x7E / 0x28 words with each switch, then the RX or TX steps above |
| Bandwidth (0x43) | 0x4008 at 12.5 kHz and in DMR, 0x3028 at 25 kHz and for C4FM |
| 0x40 | 0x34F0 on every tune; FM transmit 0x1500 + the calibration's deviation byte |
| 0x36 (PA gain) | 0x80 + g + g << 3 at each key-up, g the calibration's PA gain (section 4) |
| Sleep | idle only; 0x37 keeps 9F1F |
| Modem RF_MODE bit 15 (receive IQ invert) | clear (`BK4829_SETUP_HRC7000_RX_INVERT`): 0x47 = 6943 inverts the AF output instead |
| DAC C in DMR | 1620, from another HR_C7000 radio's BK4829 with this table's DMR words; works on a user's RT10, not swept there (below) |

**DAC C.** A BK4829's audio rests at another level than the FD6818's, so the FD6818's 1850 doesn't fit it. Measured on
another HR_C7000 radio with this chip (revision 238B) and the DMR words, bandwidth and RF_MODE above, one bench voice call
of 234 frames a value at about -81 dBm:

| DAC C | 1540 | 1601 | 1662 | 1700 | 1762 | 1800 | 1850 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Frames received | 234 | 234 | 234 | 234 | 234 | 234 | 0 |
| Frames the FEC couldn't correct | 0 | 0 | 0 | 0 | 9 | 25 | - |
| AMBE bits corrected per frame | 0.49 | 0.10 | 0.28 | 0.70 | 2.46 | 3.93 | - |

With the carrier 500 Hz low, on frequency and 500 Hz high: 0.27, 0.12 and 0.38 at 1610; 0.39, 0.18 and 0.30 at 1630.
1620 lies between them. The RT10's own circuit between the chip and the ADC may move the best value.

Calibration bytes for this chip, in the sector of section 4 (offsets from 0x1FF000, per 10 MHz step unless noted; where
two, the first for 25 kHz channels, the second for 12.5 kHz). A byte of 0xFF leaves the chip's word:

| Offset | Word |
| --- | --- |
| 0x212 / 0x213 (no step) | FM receive 0x48 level nibble |
| 0x478 + 10 per step | 0x51 CTCSS level (low 7 bits); the step's first byte |
| 0x50E | 0x51 DCS level |
| 0x577 / 0x586 | FM transmit 0x40 low byte |
| 0x612 (no step) | 0x28 noise level, 0x0A-0xFA (else 0x40) |

| Item | RadioFoundry | Checked |
| --- | --- | --- |
| Transmit audio (0x50) | muted in every transmission (0xBB18), on (0x3B18) while the chip's tone generator runs | voice, the 4FSK and the APRS tones go on the reference (section 5, 7.1, 7.2); not measured |
| Sub-audio | receive and CTCSS transmit as the engine sends them; DCS transmit through 0x51 bit 15; the tail only after DCS (134.4 Hz), `bk4829_setup_tx_tone` / `bk4829_setup_tx_tail` | not measured on an RT10 |
| Tones, DTMF, CW | the BK4829 driver's tone generator (`bk4829_tone`, `bk4829_tones`); 0x40 back to 0x34F0 at the stop (`bk4829_setup_tone_end`) | not measured on an RT10 |
| Receive tone check | the status register 0x0C, read in each status reading | not measured on an RT10 |
| Battery save | idle and PTB4 low, as with the FD6818 | not measured |
| Debug link CHIP_REG | chip 0, page 0 only | |
| P25 and NXDN receive | the C4FM bandwidth for P25 Phase 1, the DMR one for the others; the receive table (7.3) is the FD6818's | work on a user's RT10, not measured |

`tests/host` `rt10RfchipTest` drives the path on a fake bus, and checks every frame of the
FD6818 path.

## 8. Codec

The AMBE+2 vocoder is part of the original image: its code runs from RAM, its tables are copied to modem SRAM. No
vendor file is published, so the codec comes from a read of the radio's program flash (V1.1.2, the build name in the
image). RadioFoundry hosts it in the codec slot like the other HR_C7000 radios (`boards/rt10/memory.ld`): the firmware
copies the code to the codec window and moves the words its codec map lists ([codec-placement.md](codec-placement.md)).
No codec bytes are in the repository or in a release.

| Item | Value |
| --- | --- |
| Code start (the two signature words) | flash 0x0305E438 |
| Code | 0x12FFC bytes (77,820), sha256 `3f3b8740df14c81b44f53f984e4e570a609ec467233341729157f5c176cc3c15`. The window ends where `memcpy` starts |
| Code run address | 0x16DD8: the start-up code copies flash 0x03057A60 to RAM 0x10400..0x2E324 |
| Compile | The DB25-D 020 compile, with one function inside the window (at +0x614) 20 bytes shorter: the codec code past it sits 20 bytes lower. The same 153 functions are reachable from the entry points |
| Entry points (offsets) | decode 0, encode 0x294, dec_init 0xE8, dec_set 0xA4, enc_init 0x400, enc_set 0x32C, fec_init 0x1CD0 |
| Init | The order, arguments and state offsets `platform/hrc7000/vocoder.c` uses |
| Tables | flash 0x0303C76C, 0x2D50 bytes (11,600), sha256 `e1e435822471894c437048396f2ea96bea5803acc08446b8f1073714978e219e` (the DB25-D's tables). The start-up code copies flash 0x03038D60 to modem SRAM 0x18000800, so they run at 0x1800420C..0x18006F5C |
| Codec map | `rt10-112` (`tools/rfoundry/rfoundry/codec_maps/rt10/`): 3 self-referencing words (one reachable from the entry points), 69 table words (52 targets), no instruction pairs, no references outside the code and table windows. Measured: the merged codec decodes bench speech and encodes the radio's transmissions (7.1) |

`memory.ld` reserves modem SRAM 0x1800420C..0x18007184, 0x228 bytes more than the tables. `tools/hrc7000_codec.py
--board rt10 --stock READ` merges the codec into a built image; READ is a 1 MB or the whole 2 MB program flash read
(`stub/stubtool.py --progmem`), and the codec is found by its hashes. The slot's stock tag is 112.

## 9. Bring-up state

| Item | State |
| --- | --- |
| Boot from the ROM flag at 0x0300C000 | written |
| Host link on UART0, stub entry, watchdog, crash log | measured: the hang and stall checks keep their records and the radio restarts by itself (`test_crash.py`). The restart is a watchdog reset: a reboot answers again after 3 s, and every crash and watchdog test passes through it (`test_crash.py`, `test_watchdog.py`, 12 of 12) |
| Battery scale, key levels, knob map | open |
| FD6818 two-wire bus, FM receive, sub-audio decode | measured |
| BK4829 in place of the FD6818 (7.5) | DMR, P25 and NXDN both ways and FM receive work on a user's radio; FM voice through the HR_C7000 untested there |
| Factory calibration read | measured (the radio's own sector) |
| FM transmit | measured on air (section 5); the voice level isn't set against speech yet |
| Battery save | measured: asleep is the FD6818 idle and PTB4 (RX supply) low; waking retunes the receiver |
| Reference | measured: the modem's bias from the calibration puts receive and transmit on frequency (section 4.1) |
| Reference trim | written: the trim moves the synthesizer frequency at the next tune; the modem's bias stays the factory's tune. Untested on air |
| DMR transmit and receive, codec | measured on air (7.1): voice both ways with the codec map `rt10-112` (section 8) |
| DMR microphone | measured: a 7 s spoken key-up, received on the SDR bench, decoded as speech (351 of 360 AMBE frames distinct, the parameters spread as speech spreads them) |
| Speaker | listened to: the amplifier is PTB8 (section 3); FM monitor, the talk permit and deny tones and a parrot reply play, FM squelch stays closed after an unkey, no hiss in a DMR key-up |
| IP data over the air | measured on air: UDP to and from the radio, compressed and full headers, off-net, confirmed, bursts from the radio. The IP gateway is off with PPP (3.1) |
| IP link to the computer | written: PPP on the host link (UART0, 115200 baud), off: pppd sends while the radio sends, which latches the cable line low until a power cycle (3.1). It builds with `CONFIG_NET_PPP=y`, for a check with another cable |
| P25, P25 trunked, NXDN | measured on air (7.3): P25 both ways and trunked transmit; NXDN both ways at 4800 and 9600 bit/s; P25 trunked receive, Phase 1 and Phase 2 |
| YSF, DMR Tier III trunking | measured on air (7.3), with two faults on Tier III |
| Receive past the rated band, synthesizer lock watch | measured: the lock edges and the lock watch (`test_synth_lock.py`). Sensitivity and spurs open (7.4) |
| APRS | written (7.2): the radio keys up and sends its frames; deviation, twist and decoding on air not yet measured |
| Hotspot | written, off: the MMDVM host sends at any time, as pppd does, so it may latch the cable line (3.1). It builds with `CONFIG_HOTSPOT=y`, for that check |
| Hotspot split | not written: no continuous base-station outbound |
| USRP | written, off by default for RAM, and needs PPP (3.1): the audio goes as IMA ADPCM on the PPP link ([usrp-adpcm.md](usrp-adpcm.md)), 16-bit PCM needs more than 115200 baud |
| Screen-only features | left out: no display (`boards/rt10/config.mk`) |
| Microphone through the programming cable's line | measured: 0x55 at 2400 baud on the line gives a 1200 Hz tone of 300 Hz deviation in FM through the HR_C7000 (section 5). `tests/hil/test_mic_uart_inject.py` leaves the RT10 out |

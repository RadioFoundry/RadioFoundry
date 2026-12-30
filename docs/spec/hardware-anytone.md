<!-- SPDX-License-Identifier: MIT -->
# Anytone AT-D868UV / AT-D878UV / AT-D578UV hardware

Status: the AT-D578UV runs RadioFoundry (boards `d578uv` for the GD32F303 and `d578uva` for the AT32F43x; what works
is in [docs/feature-matrix.md](../feature-matrix.md)). The AT-D868UV and AT-D878UV have no board yet. This page
collects what is known about the family and what a port to the other models would need. The survey entry is in [radios.md](radios.md). The AT-D868UV pin map in section 4 is not confirmed on a radio (unverified).

**Summary.** These radios are a GD32F303 (or, on late D578UVs, an AT32F43x) MCU driving a Sicomm SCT3258 DMR
baseband over an 8-bit parallel host port. The SCT3258 runs DMR layers 1 and 2 and the AMBE+2 vocoder itself, and
voice audio goes codec ↔ SCT3258 over I2S without passing through the MCU. The handhelds' RF chip is the AT1846S,
which RadioFoundry already drives; the AT-D578UV has four QA4818N / WX4818N chips with a different register set.
Each AT-D578UV slot holds a QA4818N or a WX4818N; the Artery builds probe every slot at start-up and drive each chip
by its class ([rf-wx4818n.md](rf-wx4818n.md); diagnostics line 13 and the
support info show the result, `qa|wx|no` per chip 0-3). The
probe runs once a boot, the two classes in turn per slot. With a WX4818N as side A's transceiver the radio refuses the
transmit audio not yet written for that class (1750 Hz and keyed tones, DTMF, APRS, P25, NXDN and YSF transmit), and VOX
never keys. With a WX4818N as side B's LO (chip 3) the air band LO runs above the signal; with a QA4818N in slot 1
it also stops that chip's tone generator.
The broadcast FM receiver plays through the speaker gate side A uses, so side A's chips are switched off while it plays
(`bc_power`); `boards/d578uva/hil/test_bcast_side_a.py` reads chip 0's run state around the broadcast band.
On the AT-D868UV, every bus (the SCT3258 host port, the LCD, the SPI NAND, the AT1846S and I2C) is bit-banged on GPIO; no bus uses an SPI, I2C or EXMC peripheral. Loading our firmware looks possible: native USB, a documented vendor
update mode, and SWD pads with no read-out protection on the units documented so far. The cost is the baseband:
it runs the DMR voice itself, so the boards drive it as a packet modem with its own vocoder (`CAP_MODEM_VOICE`,
[modem-sct.md](modem-sct.md)), and features that need the AMBE bits on the MCU (privacy, the hotspot voice bridge) are
left out.

A value marked `(datasheet)` is from the Sicomm CT3258 / SCT3258 datasheet and "Packet Interface of CT3258" v1.0 (2015), copies of which are mirrored on hackaday.io; their license is unclear, so cite them, don't copy them into this repository. `(unverified)` is not confirmed on a radio or in a datasheet.

---

## 1. Models and chips

| Item | AT-D868UV | AT-D878UV / UV PLUS, 878UVII PLUS | AT-D578UV / PLUS / PRO (mobile) |
| --- | --- | --- | --- |
| MCU | GD32F303VET6 (512 KB flash, 64 KB RAM) on V1 and early V2 boards; GD32F303VGT6 (1 MB, 96 KB) on late V2 | GD32F303VGT6. 878UVII: not found | GD32F303VKT6 (3 MB flash, 96 KB RAM) until 2022-07-01, then AT32F435/437 |
| DMR baseband | Sicomm SCT3258 (CML Microcircuits sells it as SCT3258TD) | SCT3258 | SCT3258 |
| Vocoder | AMBE+2 inside the SCT3258. No separate DVSI chip | same | same |
| Audio codec | TI TLV320AIC3204, I2S to the SCT3258 | same | same |
| RF transceiver | AT1846S, 26 MHz TCXO | AT1846S | 4× QA4818N / WX4818N, the same 3-wire bus as the AT1846S but BK4819-like registers: two as the side A/B local oscillators, two as receivers. True dual receive |
| External flash | 1 Gbit SPI NAND, Toshiba TC58CVG0S3HRAIG (V2) | 1 Gbit; 878UVII: 2 Gbit (the vendor firmware won't boot on 1 Gbit) | 2 Gbit TC58CVG1S3HRAIG |
| FM broadcast | RDA5802N | RDA5802N | RDA5802N |
| PA | 2× NXP AFT05MS006 | same | 2× AFT05MP075N |
| Audio amp | HM8872 | HM8872 | 2× YD1517P, push-pull |
| GPS | Fitted on some units (community pages say some have none). USART1, 9600 baud, NMEA | ATGM336H or T3RV1 (GPS + BDS) | ATGM336H |
| Bluetooth | none | PLUS: Beken BK3260 module. 878UVII: a daughter board with Bluetooth and an FSK receiver for APRS, with its own firmware ("BHT_BOARD") | PLUS: the same daughter board; "BT01" module |
| Display | ST7735S-compatible, 128×160, RGB565, 8-bit 8080 parallel bus (section 4.2) | 1.77" color TFT, 160×128 (unverified, from the size); controller not found | not found |
| Accelerometer | NXP MMA8653FC (I2C 0x1D, WHO_AM_I 0x5A). The firmware probes for it, so it may not be fitted | not checked | not checked |
| Other MCUs | none known | the BT/APRS daughter board | the BT/APRS board and a small MCU in the handheld microphone |

The 868UV ships two firmware lines, 1.xx and 2.xx (package "D868UVE-FW-1.40&2.40"). Which hardware each line is
for isn't stated in the package. The line probably follows the board version (unverified).

## 2. SCT3258 baseband

### 2.1 Chip

| Item | Finding |
| --- | --- |
| Package | QFN64. Core 1.2 V, I/O 2.5–3.3 V (datasheet) |
| Clock | 12.288 MHz input; on-chip PLL up to 110.592 MHz (datasheet) |
| Host port (HPI) | 8-bit asynchronous parallel bus, Intel or Motorola timing. PIO1 at reset selects which (low = Intel). HOBIB is a handshake line for the host. 64-word FIFOs (datasheet) |
| Audio | Two serial ports: one for the codec (I2S, 16-bit stereo, 24 kHz), one for an optional external vocoder (AMBE-3000 timing modes) (datasheet) |
| Firmware | Held in the chip's own flash: application ("UserFlash") and several vocoder images (the vendor tool loads "Vocoder1, 2, 4, 5"). The vocoders are enabled per chip by separate "Activation" and "Voice Activation" files |
| Slot timing | PIO3 can output a 60 ms slot signal (high = slot 1) (datasheet) |

### 2.2 Boot

After every reset the chip waits for **exactly 1024 16-bit words** over the HPI (16-bit mode, low byte first). It
runs them at once. That block normally holds a second-stage loader, which starts the application from the chip's
flash. DMR and dPMR use different boot blocks, and the block chosen sets the chip's mode. On success the chip sends
the packet `84 A9 61 00 02 20 17 01` (datasheet).

The MCU sends the block at every power-on. RadioFoundry sends its own block, built into the image
([modem-sct.md](modem-sct.md) 2).

Reset sequence on the 868: two enable outputs go high, the PIO1 strap line is driven low (Intel mode), RSTN is
pulsed high for 100 ms and then held low for at least 500 ms. RSTN then goes high, the strap line is released to a
pulled-down input, and the boot block follows over the host port.

### 2.3 Packet interface

Commands and reports are packets with a header (`84 A9 61 ...`), a TYPE byte and fields. TYPE bits: 7 external
vocoder bypass, 6 codec bypass (the bytes go straight to the codec), 5 read/write, 4 near/far end, 3–0 packet type.
Fields cover vocoder selection (`VOCODER_SEL`: 4 = AMBE+2, 16 = analog), mode (`PROCESS_MODE`), color code,
call options, slot, work mode (RX / TX / duplex), gains, BER test, tones, record and playback, and calibration (datasheet).

Two DMR modes (DS, packet interface 2.3):

| Mode | The chip does | The MCU does |
|---|---|---|
| Easy mode (layer 3) | Layers 1–3 per TS 102 361: dialing, ID and group matching, call setup | `DMR_CALL_START`, `CALL_STOP`; reacts to match reports |
| Layer 2 mode | Layers 1 and 2: FEC, burst building, 4FSK, sync, slot timing | Layer 3 and up, through `DIGC_DATA_FRAME`: LC headers, terminators, the LC for voice superframes, data blocks. Frames must go to the chip every 60 ms, no more and no less often |

Voice in layer 2 mode: the MCU sends the full LC (9 bytes, without CRC) for the voice header, terminator and voice
bursts. The AMBE bits come from the chip's own vocoder (datasheet). Encoded voice passes over the packet interface
(`CHAN_D`, 36 bytes per 80 ms) **in dPMR mode only** (datasheet). The manual also has base station activation (continuous
outbound with CACH) and listen-before-transmit (DS 2.3.4–2.3.5).

### 2.4 Fit with RadioFoundry

RadioFoundry's `hal_dmr_modem` takes bursts and gives burst events. `hal_vocoder` converts PCM frames to and from 49-bit
frames. On the SCT3258:

| RadioFoundry function | Layer 2 mode |
| --- | --- |
| Voice calls, group and private, talker alias, embedded GPS | Yes: the stack builds the LC; the chip does the bursts and voice |
| CSBK, data headers, rate 1/2, 3/4, 1 data (SMS, IP over DMR, LRRP, ARS) | Likely, through `DIGC_DATA_FRAME` data types. Needs confirming per data type |
| Basic privacy (Motorola, Anytone BP) | Not by RadioFoundry: it XORs the AMBE bits, which the MCU never sees. The chip may have its own scrambler (not checked) |
| Hotspot / MMDVM voice bridge, voice relay from the network | Not unless AMBE frames can be passed through in DMR mode |
| RadioFoundry's own FEC and burst code (`core/dmr/fec`, `ambeFec`) | Unused: the chip does it |
| Split duplex, the hotspot's BS outbound | Maybe, through base station activation; voice still needs the AMBE bits |
| The software vocoder (`hal_vocoder`) | Not needed. A stub reports the vocoder as hosted by the modem |

A port therefore needs a modem driver that turns the burst queue into `DIGC_DATA_FRAME` commands, plus a way for the
core to know that voice frames don't pass through the MCU on this radio, so the features above are hidden
(a `board_t` capability, so other radios are unaffected).

### 2.5 What the vendor firmware does

| Item | Finding |
|---|---|
| DMR mode | Layer 3 easy mode for voice: the firmware sets `DMR_FLC`, `DMR_CC`, `DMR_CALLED_ID_BCD`, `DMR_OWN_ID_BCD`, `DMR_CALL_OPTION`, `DMR_CALL_SLOT`, `DMR_OFFSET` and starts calls with `DMR_CALL_START`. `DIGC_DATA_FRAME` is used only in a small group of functions (data services) |
| Encoded voice to and from the MCU | Used in DMR mode for call recording and playback. `VOCODER_IO_SET` is sent with values 0x04, 0x08, 0x10, 0x20 and 0x40 (0 to end), and voice moves in `CHAN_D` fields with 36-byte payloads, stored in and read back from the NAND. 0x40 feeds the modulator from the MCU, so a recorded call can be transmitted. So the v1.0 manual's "dPMR only" note doesn't hold for the chip firmware these radios run. 36 bytes per 80 ms fits four 72-bit (FEC-coded) AMBE+2 frames (unverified) |
| Codec | Programmed through the SCT3258: about 20 small codec-bypass packets (TYPE bit 6), plus `CODEC_SELECT`, `SET_I2C_ADDRESS` and `I2C_OPERATION`. The MCU has no direct link to the codec |
| Scrambler | `SCRAMBLER_SEED` is used (the radio's basic privacy, unverified) |
| Other fields | Gains (`MOD_GAIN`, `DEMOD_GAIN`, `DIGI_MIC_GAIN`, `DIGI_SPEAKER_GAIN`, `MISC_GAIN`), `ANALOG_CONFIG`, `CTC_PARAM`, `ANALOG_SUBAUDIO`, `DC_OFFSET`, `IQCOMP_COEF`, `AFC_CONFIG`, `MODOUT_CONFIG`, `EQUALIZER_FILTER`, `SQ_LEVEL`, `BER_REPORT`, `PARITY_ENABLE`. Two field IDs, 0x2B and 0x3B, aren't in the v1.0 manual |

This changes the fit in 2.4: if `CHAN_D` carries the AMBE frames in DMR mode, privacy and the hotspot voice bridge
are possible on this baseband, either in easy mode with the vocoder routed through the MCU or in layer 2 mode. To
confirm on the radio: the `CHAN_D` frame format in DMR mode and its timing against the 60 ms slots.

## 3. Update and recovery

| Item | Finding |
| --- | --- |
| PC link | Native USB on the MCU, a CDC serial port (`/dev/ttyACM*`). The cable is a plain USB cable; the baud setting makes no difference |
| MCU update mode, 868/878 | Hold PTT + PF3 (top key) at power-on; the red LED blinks |
| MCU update mode, 578 | Hold MENU + EXIT at power-on (or while switching off); the status LED blinks. The radio stays in update mode until an update is written. The bootloader reads it. With the application erased (an install cut short) the bootloader starts nothing, shows nothing and doesn't come up on USB until the keys (measured on a GD32 radio), so the radio looks dead. On an AT32 radio the keys did nothing while the USB cable stayed connected. Recovery on both: remove the supply and the USB cable for 15 s, hold MENU + EXIT while the supply is connected, then, still holding them, press the power key if the radio is not in update mode already; the red LED blinks |
| Vendor tool | CPS → Tool → Firmware and Icon Update ("QX_Firmware_Update"): opens a `.spi` file, shows model and version, 921600 baud, a "Duplex" option and a grayed-out "Encrypt" option |
| Update files | Three per update: `.spi` (14 or 51 bytes, the file the user opens), `.CDI` (278 bytes for firmware, about 11 KB for icon sets), `.CDD` (the payload). The icon (graphics) update uses the same tool and file set |
| Image sizes (.CDD) | D878UV 3.08n: 939,168 bytes. D878UVII 3.08n: 939,240. D578UV2 GD 2.08: 1,020,408. D578UV2 AT 2.08: 1,040,008. Icon sets: 3.7 MB (878), 2.1–7.3 MB (578) |
| Model check | The 578 has separate GD and AT images, and the CPS refuses the wrong one, so the files carry a model / MCU identity |
| Transfer | The host sends "UPDATE", then the .CDD in 32-byte packets with an additive checksum. The image is staged in the external flash and installed on the next boot |
| After the update | "MCU reboot": PTT + PF1 at power-on (578: P2 + channel knob), confirm, set the date and time. This initializes the radio and erases the codeplug |
| Encryption, signing | None on the images examined: each .CDD is a plain Cortex-M image starting with its vector table. The tool's grayed "Encrypt" option shows the format can carry encryption |
| Bootloader | Anytone's own, internal flash 0x08000000–0x08003FFF; application from 0x08004000 |
| SWD | Pads marked "AF" beside the MCU. A documented 868 → 878 conversion read and wrote internal flash with an ST-LINK, so read-out protection was off on those radios. Recovery from a bad write: hold NRST (MCU pin 14) low |
| SWD while running | The vendor application turns SWJ off early in its init (AFIO remap: SWJ fully disabled) and reuses PA13/PA14 as inputs. A debugger must connect under reset (NRST held low) |
| SCT3258 update | Separate "Boot Mode for Sct": hold # + the top key at power-on. Sicomm's SCT_PORT tool talks to the chip through the radio's COM port (9600 shown) and writes an Intel-hex file (`SCT3258TD_UpdateFlash_V2_01_07BF.hex` in the 578 package) |
| SCT pass-through | In that mode the MCU is a transparent bridge: USB OUT data is written to the host port unchanged, and whenever HOBIB signals data the MCU reads the FIFO and returns it over USB. The PC tool speaks the SCT3258 packet protocol itself |
| MCU ROM bootloader | Whether BOOT0 is reachable on the board is not known (GD32F303 and AT32F43x both have a ROM USB/UART loader) |

## 4. AT-D868UV pin map

On the 868 (V2.40). V1.40 drives the same buses on the same pins; it differs in a few key
inputs (pull-down instead of pull-up, not yet confirmed) and adds outputs PC10 and PC11. All buses are bit-banged:
the firmware sets and clears pins one at a time. RadioFoundry can do the same, or move a bus to a hardware peripheral where
the pins allow it (the NAND, LCD and host port pins don't match the GD32F303 SPI or EXMC pin options).

### 4.1 Buses

| Bus | Pins | Notes |
|---|---|---|
| SCT3258 host port (HPI) | Data PD8–PD15. HCSN PD2, HWRN PD3, HRDN PD4 (active low). HOBIB PD5 (input, low = data waiting) | Intel mode. The data pins switch between push-pull output and input (whole PD8–15 group). Single-byte and block reads and writes, with a short busy-wait between strobes |
| SCT3258 control | RSTN PD6. PIO1 strap PC12. Enables PA8, PC6 (both high before reset) | Sequence in 2.2 |
| LCD (8080, 8-bit) | Data PE7–PE14 (bit 0 on PE7). RS/DC PB10 (low = command). CS PB12, WR PB13 (active low). RD PE15 (held high). RESET PB11 | Section 4.2 |
| Keypad | Drive lines PE7–PE14 (shared with the LCD data bus). Sense inputs with pull-ups: PA10, PA14, PE1, PB1, PB2, PC5 | Scanned between LCD writes |
| Channel knob | PC8, PC9 (quadrature, EXTI on both) | Direction from comparing the two pins at each edge |
| AT1846S | SCLK PB3, SDIO PB4 (bidirectional), SEN PB5 (active low) | 3-wire: 8-bit address (bit 7 set = read) then 16-bit data, MSB first |
| SPI NAND | CS PB8, CLK PB14, MOSI/IO0 PB15, MISO/IO1 PA15 | Mode 0, MSB first. Reads use dual output (two bits per clock on PA15 and PB15). JEDEC ID 0x9F: the firmware accepts manufacturer 0xC8 (GigaDevice) and 0x98 (Toshiba) |
| I2C | SCL PB6, SDA PB7 | Devices: 0x10 (RDA5802 FM receiver, sequential register writes), 0x1D (MMA8653FC accelerometer) |
| GPS UART | USART1: TX PA2, RX PA3, 9600 baud | NMEA parser present ($GPRMC, $GNRMC, $GPGGA, $GPGSV, $PMTK commands). Some 868 units have a GPS fitted |
| USB | PA11, PA12 (USB FS device) | CDC serial |

The audio codec is not on the MCU's I2C bus. The SCT3258's PIO0/PIO1 are an I2C master in its preloaded firmware
(datasheet), so the codec is probably set up by the baseband (unverified, not confirmed).

### 4.2 Display

The vendor init sequence is an ST7735S-class controller: reset low 100 ms, then 500 ms; SLPOUT, 120 ms; frame
rate B1/B2/B3 = 01 01 01; inversion B4 = 03; power C0 = 28 08 84, C1 = C0, C2 = 0C 00, C3 = 8C 2A, C4 = 8A EE;
VCOM C5 = 0C; MADCTL = 0x88; gamma E0/E1; COLMOD = 0x55 (16-bit RGB565); column 0–0x80, row 0–0xA0. That is a
128×160 panel addressed in portrait. RadioFoundry's `st7735` driver covers the controller; it needs a parallel-bus
transport instead of SPI.

### 4.3 Other I/O

| Pin | Use |
| --- | --- |
| PA4 | DAC channel 1 (12-bit): TX power level. Value from the calibration tables (4.4) by power level and frequency |
| PA5 | DAC channel 2 (configured, use not seen) |
| PA6 | 12-bit PWM (TIMER2 channel 0) |
| PB0 | 12-bit PWM (TIMER2 channel 2) or plain output |
| PB9 | PWM (TIMER3 channel 3), switched off to analog when idle; probably the tone output |
| PC0, PC1, PC2 | ADC channels 10, 11, 12 (battery voltage and others). PC0: demodulated receive audio, side A's with chip 1's output bit 6 set, side B's with it clear, also while side A transmits (measured on an AT-D578UVIII Plus, AT32) |
| PD0 | Input with interrupt, acted on only while transmitting: high → PC4 and PE6 on and DAC0 at the power level; low → all off. Most likely the SCT3258 PIO3 slot-timing output, so the PA is keyed per TDMA slot |
| PA0 | Input, pull-up, read at start-up (power key or wake, unverified) |
| PA7, PE0 | Outputs switched with the tone generator and on RX/TX changes. PA7 is the speaker amplifier's mute, high = muted; PE0 is the switched rail |
| PA1, PC3, PC4, PC13, PD1, PD7, PC7, PE2–PE6 | Outputs; function not identified. PE3–PE5 are turned off in the SCT pass-through mode |

The two PWM outputs (PA6, PB0) are probably the LCD backlight and a tuning voltage; not checked (unverified).

### 4.4 Calibration and settings in the NAND

The radio's calibration is in the SPI NAND: a primary copy at byte address 0x02F60000 and a fallback at
0x02F80000, used when the primary fails its check. It is about 1.5 KB of small blocks at fixed offsets. Two of them
match the bands: four 81-byte tables (one value per MHz, 400–480 MHz) and four 39-byte tables (136–174 MHz), one
of each per TX power level. The TX power DAC value is taken from them. The radio settings are a 34-byte record
with an A/B pair at 0x02501000 and 0x02521000.

A port must read this calibration from the radio's own NAND and never overwrite it. If the vendor programming protocol
addresses the NAND directly (the public flash-tool notes use 32-bit addresses in this range), the calibration can
be read over USB before RadioFoundry is installed. Not yet confirmed.

### 4.5 AT1846S setup

The vendor firmware programs the AT1846S with a common table, two band and bandwidth tables (each with two variants)
and the AGC gain table on register page 1. TX and RX switch through register 0x30. The values are kept in the
reference directory notes, not here. RadioFoundry's AT1846S driver already covers the chip; the per-radio values come from
the user's radio and its calibration.

## 5. What a port needs

The AT-D578UV port has the GD32F30x platform, the SCT driver, the SPI NAND storage and the update tool. The rest
of this table is what the handhelds still need.

| Part | RadioFoundry has | New work |
|---|---|---|
| MCU | `platform/stm32f4` (a different family) | `platform/gd32f30x` (clock tree, GPIO, timers, DAC, ADC, USART, USB FS device). The AT32F43x for late 578s is a second platform |
| Baseband | `drivers/modem/sct` ([modem-sct.md](modem-sct.md)): packets, boot, layer 2, 60 ms pacing | Per radio: the bit-banged HPI on GPIO, the reset sequence, calibration |
| Boot block | RadioFoundry's own, built into the image (2.2) | — |
| RF | `drivers/rf/at1846s` | A bit-banged 3-wire transport; per-radio tuning tables; on the 578 a driver for the QA4818N, whose registers differ |
| Audio codec | none | Codec setup sent through the SCT3258 (codec-bypass packets or `I2C_OPERATION`); register values to work out from the TLV320AIC3204 datasheet |
| Storage | `spi_nand` (Toshiba and GigaDevice) and `nand_sectors` | Per radio: the bit-banged bus and a NAND range RadioFoundry may use |
| Display | `st7735`, `st7789` | An 8080 parallel transport for `st7735`, sharing its data lines with the keypad scan |
| Flashing | The AnyTone update protocol (`tools/anytone_update.py`) | The handhelds' model names; SWD under reset for a first bring-up |
| Calibration | per-radio readers | A reader for the NAND calibration block (4.4), read-only |
| Core | `CAP_MODEM_VOICE`: the voice stays in the modem ([modem-sct.md](modem-sct.md) 7) | — |

## 6. Open questions

1. **Board version**: the 868UV's version and MCU (VET6 with 64 KB RAM, or VGT6). Read the MCU marking, or read the
   ID code over SWD. The 868 images of both lines fit 64 KB RAM.
2. **The unidentified 868 outputs** (4.3) and the DAC and PWM roles. Next step: confirm on the radio with a meter.
3. **878 pin map**: not yet recorded. The 878 has a larger display. The 578's (GD32F303 radios) is in its
   board files (`boards/d578uv/pins.h`).
4. **The .CDD format**: plain, a Cortex-M image linked at 0x08004000 (868/878) or 0x08006000 (578). Still open:
   the 878 trailer after the stated length, how the identity check works, and whether the vendor update mode loads
   any image. The update protocol lives in the bootloader, which isn't in the update files.
6. **AMBE pass-through in DMR mode.** The vendor firmware uses `VOCODER_IO_SET` and `CHAN_D` in its DMR build
   (2.5). Still to confirm on the radio: the 36-byte `CHAN_D` format and timing in DMR. It decides whether privacy
   and the hotspot voice bridge are possible.
7. **Data types** that `DIGC_DATA_FRAME` accepts in layer 2 mode (CSBK, rate 1/2, 3/4, 1, UDT) and whether
   the chip filters any of them. (The vendor firmware uses easy mode for voice, 2.5.)
10. **Calibration over USB**: whether the vendor programming protocol reads NAND addresses directly (4.4).
8. **Read-out protection** on current production radios, and whether BOOT0 is reachable for recovery.
9. **878UVII MCU**, and **the AT32F43x pin map** on late 578s.

## Sources

- CT3258 datasheet (2015): <https://cdn.hackaday.io/files/1642237026116832/CT3258_datasheet.pdf>
- SCT3258 datasheet v2.0: <https://cdn.hackaday.io/files/1642237026116832/SCT3258_datasheet_v2_0.pdf>
- Packet Interface of CT3258 v1.0: <https://cdn.hackaday.io/files/1642237026116832/CT3258_Packet_Interface.pdf>
- CML Microcircuits SCT3258TD: <https://www.cmlmicro.com/products/sct3258td-dmr-dpmr-analog-processor/>
- D878UV technical mods: <https://hamradiosouthernrepeaters.co.uk/images/878Mods/878techmods.html>
- D578UV technical mods: <https://www.hamradiosouthernrepeaters.co.uk/images/578Mods/578techmods.html>
- 868UV mods: <http://members.optuszoo.com.au/jason.reilly1/868mods.htm>
- F5UII, converting an AT-D868UV to an AT-D878UV over SWD:
  <https://www.f5uii.net/en/convert-at-d868uv-to-at-d878uv-analog-aprs-roaming/amp/>
- anytone-flash-tools protocol notes (prose only):
  <https://github.com/reald/anytone-flash-tools/blob/master/at-d878uv_protocol.md>
- Vendor update packages (Anytone / BridgeCom): D868UVE FW 1.40 and 2.40, D878UV PLUS and D878UVII PLUS 3.08N
  (2025-06-14), D578UV PLUS 2.08 (2024-06-19), AT-D578 PRO 1.21; their "Firmware Update Instructions", "D878UV IC
  3258 Base Band Update" and "D578UV FW Update Including MCU Reboot" PDFs

### First IF by model (AT-D578UV)

The PLUS and the other AT-D578UV models have different first IFs, on the GD32 and the AT32 builds alike. In MHz
(the last column: what a radio of that kind has shown):

| Model | Transceiver | Side A | Side B | Checked on a radio |
|---|---|---|---|---|
| PLUS | QA4818N, WX4818N LOs | 49.95 | 46.35 | AT32: receives; about 57 dB low at 38.85 / 38.55 |
| PLUS | QA4818N, QA4818N LOs | 49.95 | 46.35 | AT32: receives on both sides; weak at 38.85 / 38.55 |
| PLUS | WX4818N | 49.95 | 46.35 | AT32: receives |
| AT-D578UV, UVIII, PRO | QA4818N, QA4818N LOs | 38.85 | 38.55 | GD32: receives |
| AT-D578UV, UVIII, PRO | QA4818N, WX4818N LOs | 38.85 | 38.55 | AT32: receives on both sides; weak at 49.95 / 46.35 |
| AT-D578UV, UVIII, PRO | WX4818N | 49.95 | 46.35 | (unverified) |

A WX4818N on side B whose revision code (0x51) reads 3 takes 49.65. When the model is known, the LO chips' class
changes only the spur bands ([rf-wx4818n.md](rf-wx4818n.md) section 8), not the IF; with no name it decides (below).

A PLUS's QA4818N transceivers also take other values. What each does is (unverified): on one AT32 PLUS (WX4818N
LOs), four weather stations on side A read the same with either set. The GD32's are (unverified) on any radio:

| Setting | PLUS | Other models |
|---|---|---|
| VCO sub-band for the IF, side A / side B | 6 / 7 | 7 / 7 |
| 0x49 | 0x29AA | 0x26AC |
| 0x13, analog | GD32: 0x0396; AT32: 0x0396 below 400 MHz, 0x0376 from there | 0x0396 |
| 0x13, digital | GD32: 0x0375; AT32: 0x0376 | 0x0375 |

On every model, register 0x3A is 0xE0 when receiving 25 kHz FM and 0x40 otherwise, transmitting included. What
0xE0 changes isn't known; on one GD32 PRO a 25 kHz FM signal read 4 to 6 dB higher with it.

The RF chips and the calibration don't tell the models apart. The update mode does: it answers with a name, which lies
in the program flash below our image, where no install writes. `d578uv_model_find` reads the name at start-up
(`boards/d578uv/rf_plan.h`). A name shorter than its 7 bytes ends in a NUL; one that fills them has the version straight
after it (`578UV2AV100`). A name counts only at the start of a string, and names of both models count as none (shown as
`??`, and no name as `?`). All but `D578UV2` have been found on a radio:

| Name | Model |
|---|---|
| `D578UV2` | PLUS, GD32 |
| `578UV2A` | PLUS, AT32 |
| `D578UV` | AT-D578UV, UVIII or PRO, GD32 |
| `D578UVA` | AT-D578UV, UVIII or PRO, AT32 |

With no name found, a side goes by its RF chips. A QA4818N behind a WX4818N LO is set up as a PLUS, with the PLUS's IF
and values; any other side as the other models, so a WX4818N transceiver has 49.95 / 46.35 and a QA4818N 38.85 / 38.55.
The diagnostics' last line and the support info show the name and the IFs in use (`578UV2A IF 49.95/46.35`).
The debug link's `board` section has one key of the radio's own, `board.sct_tx_early`: transmissions ended by the
baseband's burst line ([modem-sct.md](modem-sct.md) section 5).

### Standby (AT-D578UV)

The radio can't cut its own supply, so "off" is a standby that ends when the power button is held for a second. The
switched rail (PE0) carries the RF chips, the backlight and part of the audio. The baseband has its own supply enable
(PA8), so the rail going down doesn't stop it. Switching off (`boards/d578uv/power_d578uv.c`) does this in order:

1. Transmitter off, speaker amplifier muted (PA7 high, held through the standby).
2. Baseband supply off, its lines low.
3. Shift register outputs off, then the rail.
4. The lines to the RF chips, the serial device beside them, the broadcast receiver, the GPS receiver, the Bluetooth
   module and the baseband's burst line are released, so that no high level feeds an unpowered chip through its input.
   The shift register's latch line stays high, which keeps its outputs off. The hand microphone's lines keep their
   levels: whether the microphone keeps its supply in the standby isn't known.

The second-stage bootloader (GD32 builds) keeps the baseband's supply off from its first step, because the enable floats
after a reset. Its own switch-off, with no application to start, turns the rail off and drives the chip selects low. It
ends when a USB cable is plugged in, not with the power button ([fota.md](fota.md)).

### Start (AT-D578UV)

The mute line of the speaker amplifier (PA7) floats after a reset, so the amplifier can be on when the rail comes up
and pop. The second-stage bootloader mutes the amplifier in its first step, and the application does so again, with
the shift register's audio gate shut, before raising the rail. The gate on side A's RF chip audio (chip 1 GPIO bit 1)
stays shut through the start, so the RF chips' set-up isn't heard. The gate opens for FM audio, beeps and the
broadcast receiver; the baseband's voice doesn't pass it.

The backlight level is register 8 of the serial device beside the RF chips (chip select PA5). The device ignores the
level until its registers 9, 3 and F are set, so `aux_start` (`boards/d578uv/front_io.h`) sends the whole set-up once,
right after the rail comes up and before the first level. The second-stage bootloader's screens do the same.

### WX4818N calibration block (D578UV PLUS)

The WX4818N has its own calibration block, in the same NAND calibration copy as the rest: copy base + `0x680`, 0x30 bytes,
16-bit little-endian words. Words 0 to 2 are the transmit drive (above 300 MHz, below 200 MHz, 200 to 300 MHz), word 3 the
CTCSS and no-tone level, word 4 the DCS level; the byte at `0x2E` is `U` when the block is valid. The layout is from the
discussion on #291, and the values below were read back on one AT-D578UVIII PLUS (AT32, `rf wx wx wx wx`):
`046C 046C 046C 02AD 0253`, valid. The firmware writes them at key-up (`0x31 = drive | 0x1000`, `0x2E = level | 0xC000`,
[rf-wx4818n.md](rf-wx4818n.md) section 5); the diagnostics `nand` line shows the first five.

With the QA4818N's bytes instead (drive `0x69`, level `0x48`) the transmitted CTCSS tone never decoded on a second radio, at
any level or microphone word tried; with these words a second radio's tone squelch opened on 15 of 15 polls, three
keys in a row, and not at all without the tone (simplex, 1 W, CTCSS 103.5 Hz); the repeater a channel names answered, and
the same worked on 2 m. Deviation is not measured.

The drive word is a calibration, not a level: at `0x360` the voice was gone while the tone still opened a second radio.
The analog microphone word (`0x10` low bits) is `0x25` at the default gain; the gain steps are `0x1F`, `0x22`, `0x25`,
`0x2C` and `0x2F`.

### Single frequency repeater (AT-D578UV with WX4818N chips)

Side B hears the talker, and chip 0, the only transmitter, repeats on the same frequency between the talker's bursts
([sfr.md](sfr.md) 3 item 8, [modem-sct.md](modem-sct.md) 7.6). The baseband runs in step with the talker, so in a frame
counted from the rise of its burst line (PD0) our symbols go from 7.0 to 34.5 ms, the talker's last one is at 4.0 ms
and the first of the next burst at 36.5 ms. In the 2 ms between, side B has to hear again. What is switched, in
`boards/d578uv/duplex_frame.h`, on TIM3 beside the PA's gate (`pa_gate.h`):

| At (ms) | Step | Why |
|---|---|---|
| 3.5 | chip 0's run state (0x56) to transmit | 2.25 ms ahead of the PA (5.75 ms): the burst goes out on frequency and whole |
| 4.5 | side B's front end off (chip 0 output 4 on VHF, 7 on UHF) | with it on, our own signal at side B (-11 dBm at 1 W) costs it 5 ms to get over |
| 6.2 | the baseband to chip 0's demodulator (shift register bit 0x04) | chip 0 is silent while it transmits. Side B gives noise with its front end off, and the baseband lost 0.2 s (VHF) to 0.4 s (UHF) of the talker each time we began to send |
| 34.6 | the PA's level to 0 | ahead of the PA's gate, which ends a burst 0.4 ms later |
| 34.7 | the PA off (PE6) | |
| 34.75 | chip 0's run state to off | with the PA off, chip 0 alone still covered the talker's first 2 ms on VHF: with speech every third voice frame was lost. Its output stage off (0x5C) wasn't enough |
| 35.0 | side B's front end on | |
| 37.0 | the baseband back to side B | earlier it hears the noise before the talker's carrier, later it misses the first symbols: 36.5 to 37.5 ms gave the fewest errors |

After the key-up chip 0 rests until the first burst. A step whose lines a task is using (a register write, the status
LED) comes again 15 µs later: 0.13 ms at most on the radio (`dup` in the diagnostics' `burst` line, in µs). A level reading between a rise and 37 ms isn't the
talker's, so the last one stands. The fan runs while the repeater sends and for 10 s after, then by the PA's
temperature.

Measured on an AT-D578UVIII PLUS at 1 W, a handheld with a dummy load beside it (about -60 dBm at side B), with a test
build of the same steps:

| | 2 m | 70 cm |
|---|---|---|
| Three calls of speech | 1170 voice frames: none lost, no bit wrong | 1170 voice frames: none lost, 140 bits corrected |
| Our own bursts on the air | bit for bit, full level to the last symbol | the same |

The repeater's role itself, in the same place: sixteen calls of up to a minute, 6048 voice frames, none lost; six text
messages of 19 to 30 bursts, their text whole.

**Two channels on one band** (crossband repeat between two DMR channels) use all of the steps above, as one frequency
does: our bursts go between the talker's, side B's front end is off meanwhile, and chip 0 is off for the talker's. On
the air at 1 W, two 70 cm channels 25 kHz apart: 3792 voice frames of speech, none lost; 28 short calls, about 2100 voice
frames, 6 lost; a text message each way, whole.

**Crossband.** With side B on the other band it hears the talker all along, so only two of the steps remain: chip 0 to
transmit at 3.5 ms, and off at 36.2 ms, once the PA's gate has ended the burst (35.8 ms). The PA's own times are those of
any DMR transmission. A test build that left chip 0 on throughout repeated a call from 2 m to 70 cm at 1 W with every
voice bit right (448 frames). The code here, which switches chip 0, on the air at 1 W: 2 m to 70 cm about 8000 voice
frames, 8 lost; 70 cm to 2 m 2688 frames in one call of 54 s, 3 lost; a text message each way, whole.

### Crossband repeat between FM and DMR (AT-D578UV with WX4818N chips)

`hal_rx2_t.relay` in DMR and `hal_rx2_t.voice` ([radio-features.md](radio-features.md) 2.3). Side B hears, chip 0 sends on
the other band, and the baseband's codec (TLV320AIC3204; its registers from TI's datasheet SLOS602E and reference guide SLAA557) joins the two. Register numbers are page/register:

| | FM to DMR | DMR to FM |
|---|---|---|
| Baseband hears | side B (shift register bit 0x04 clear), side A with side B's squelch shut: chip 0 is silent while it transmits | side B, as for any call there |
| Codec | left amplifier from the microphone (IN1L, 1/52 = 0x80, 1/54 = 0x80) to the receiver: IN2L against IN2R, 1/52 = 1/54 = 0x20. The encoder takes the left input | right DAC on the left channel's data (0/63 = 0xDA for 0xD6), which has the decoded voice; LOR (1/19), the 4FSK's way to chip 0, sets the deviation |
| Chip 0 | sends a DMR call as always | a steady carrier on the 4FSK entry, as in P25 |

Measured on an AT-D578UVIII PLUS, a test build with the same settings, at 1 W between 2 m and 70 cm, a handheld on a dummy load beside it:

- The receiver's audio is on IN2R: noise at 6600 of 32767 rms, 2 with either register alone.
- FM to DMR: 126 voice bursts of speech on the air, all 378 frames readable, no bit wrong, clear by ear.
- DMR to FM: LOR sets the deviation dB for dB: DTMF frames give 80 Hz rms at 4 dB, 157 at 10, 386 at 18, 1373 at 29. LOL, the
  left line output, changes nothing at 8 or 29 dB. Speech at 27 dB: 0.9 kHz rms, 4.6 kHz peak. LOR at 29 dB (23 dB for a 12.5 kHz channel,
  calculated) with the processing below.
- LOR also moves the carrier, by 0.3 kHz at 27 dB: its idle level is DC on the entry.

The decoded voice as it comes is dull on an FM radio, and a quiet talker's is weak. So the right DAC runs processing block PRB_P18
(0/60) instead of PRB_P17: its first-order filter gives the 750 us pre-emphasis (page 46), the digital volume lifts
everything by 18 dB (0/66), and the compressor takes that back above -24 dBFS (0/68 = 0x3F, 0/69 = 0, 0/70 = 0xA4). The same speech, sent with and without at the same peak
deviation (5 kHz): quiet parts 5 to 7 dB louder, loud ones 2 dB, and better by ear. The coefficients take only with the DACs off.

Open: a CTCSS or DCS on this entry; a radio with QA4818N chips, where both refuse; DCS and tones of an FM talker into the encoder.

For the repeater and the relays between DMR channels: open: more than 1 W, weak and distant talkers, a radio with QA4818N chips (their run state and outputs are other
registers: the role refuses there, and the channel is an ordinary one), calls longer than 60 s.

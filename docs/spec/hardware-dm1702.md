<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Baofeng DM-1702 / DM-X hardware

The Baofeng DM-1702 (FCC ID 2AJGM-DM1702), the Baofeng DM-X / DM-1702B (a GPS case variant) and the Retevis RT72 are
one radio family: a dual-band (VHF/UHF) DMR Tier I/II handheld with a 160 x 128 color LCD, a 4 x 4 keypad, a micro USB
port and a K1 accessory jack. This page collects what is known from public sources, without the radio on the bench.
Nothing here was measured by RadioFoundry yet; section 12 lists what must be, and section 13 how to check it without
writing to the radio.

Conventions:

| Item | Convention |
|---|---|
| Numbers | Hex unless noted; multi-byte values little endian unless noted |
| "(unverified)" | From a forum post, a photo too small to read, or inferred from a tool's behavior; no datasheet, filing text or measurement confirms it |
| `?` | Not found or contradictory |
| "The tool" | OK2MOP's MD1702-tools (Python, 2019-2021, <https://github.com/OK2MOP/MD1702-tools>). It has no license file, so its code is not used here; only facts about the radio are taken from it. File names are cited as "MD1702-tools `<file>`" |
| V02, L02, L05 | Stock firmware branches, by the prefix of the version string the radio reports (section 9.2) |

Sources, cited by short name below:

| Short name | Source |
|---|---|
| FCC | FCC ID 2AJGM-DM1702, granted 2018-12-21, internal photos exhibit (public; block diagram, schematics, parts list and operational description are long-term confidential), <https://fccid.io/2AJGM-DM1702> |
| Issue 2, 4, 5, 7 | MD1702-tools GitHub issues, <https://github.com/OK2MOP/MD1702-tools/issues/7> (and /2, /4, /5) |
| TWRF | twowayradioforum thread "Baofeng DM-X DMR", <https://www.twowayradioforum.com/t/baofeng-dm-x-dmr/7249> |
| Miklor | <https://miklor.com/COM/Review_DM1702.php> |
| Manual | the owner's manual in the same FCC filing (user manual exhibit, 2018-12-21; the OEM named in it is Volthink), <https://fccid.io/2AJGM-DM1702/User-Manual/User-manual-4113234> |
| DS | STMicroelectronics STM32F405xx/STM32F407xx datasheet (LQFP100 pinout) and RM0090 reference manual |

---

## 1. MCU, clocks, memory

### 1.1 Part

**Verdict: STMicroelectronics STM32F4, 1 MB flash, 128 KB SRAM, LQFP100; very likely STM32F405VGT6.** Confidence: high
for "STM32F4 with 1 MB of flash", medium-high for the exact part (F405 rather than F407, F415 or a pin-compatible clone).

| Evidence | Source |
|---|---|
| The largest package on the logic side of the main board carries the ST logo and the ARM logo; its size against the ruler fits LQFP100 (about 16 mm over the leads). The photo is 550 x 550 pixels, too small to read the part number | FCC internal photos, page 3, middle photo (board "DM-1702-V1.3") |
| "It looks like DM-1702 (DM-X) has onboard STM32F405VGT6, HRC6000, AT1846S" | Issue 7, SP2ONG (owns a DM-X), citing an OpenGD77 forum discussion |
| "ARM CPU photo is incomplete but it should be STM32F405"; "CPU was the same as in RT3s if memory serves me right" | Issue 7, OK2MOP (the tool's author, owns several revisions) |
| The tool's author suggests ST's DFU tooling to put "the CPU" into the internal STM32 bootloader | MD1702-tools `README.md` |
| USB vendor ID 0x0483 is STMicroelectronics' | MD1702-tools `md1702_dfu.py`, `udev/rules.d/59-baofeng-1702.rules` |
| Program flash readable through the stock firmware spans 0x08004000 to 0x08100000: the flash ends at 1 MB | MD1702-tools `md1702_dfu.py` (firmware read length 0xF8000 from offset 0x4000 of a window based at 0x08004000; see 1.3) |
| The firmware image check requires an initial stack pointer of 0x2000xxxx or 0x2001xxxx and Thumb vectors 0x08xxxxxx: SRAM at 0x20000000, at most 128 KB | MD1702-tools `DM1702_DFU.py` (section 10.3) |
| Bootloader 0x08000000-0x08003FFF and configuration block 0x08004000-0x08007FFF, application from 0x08008000: exactly the first two 16 KB sectors of an STM32F4 | Issue 7, OK2MOP |

What it leaves open: F405 vs F407 (same die, same IDCODE 0x413, the F407 adds Ethernet and the camera interface; a
board with neither can carry either), and an APM32F407 or GD32F405 substitute. Section 13 says how to tell.

If it is an STM32F405VGT6, the part facts are those of the datasheet: Cortex-M4F, 1 MB flash in 12 sectors (4 x 16 KB,
1 x 64 KB, 7 x 128 KB), 128 KB SRAM (112 KB + 16 KB) at 0x20000000, 64 KB CCM RAM at 0x10000000, 4 KB backup SRAM, OTG_FS
USB with embedded PHY on PA11/PA12, 96-bit unique ID at 0x1FFF7A10, flash size register at 0x1FFF7A22, DBGMCU_IDCODE at
0xE0042000.

### 1.2 Clocks

| Item | Value |
|---|---|
| HSE | ? (not visible in the photos at this resolution). The STM32 relatives in RadioFoundry feed 8 MHz in bypass mode from the RF section's reference; measure |
| LSE | ? A 32.768 kHz crystal is likely: the stock firmware keeps a real time clock that the tool sets over USB (section 9.6) |
| RTC backup | A round two-pin part beside the MCU on the logic side looks like a coin cell or supercapacitor (FCC page 3) (unverified) |

### 1.3 Internal flash layout

| Address | Size | Content | Source |
|---|---|---|---|
| 0x08000000 | 16 KB (sector 0) | Vendor bootloader ("MD1702-V1", "MD1702-V2" or "MD1706-V2", section 10). Not readable over USB: neither the stock firmware's read command nor the bootloader can read it | Issue 7 |
| 0x08004000 | 16 KB (sector 1) | Configuration block. Holds an anti-cloning value: a checksum derived from the MCU's unique ID. The stock firmware's read command can read it (the tool's `readcfg`); the first 256 bytes go into the CPS data file (section 11.1) | Issue 7; MD1702-tools `md1702_dfu.py` |
| 0x08008000 | up to 0xF8000 (992 KB) | Application (stock firmware). Updates erase and write from here | Issue 7; MD1702-tools `DM1702_DFU.py` |

Consequences for RadioFoundry: the image starts at 0x08008000 (`APP_BASE`), its vector table there (VTOR). Sectors 0
and 1 must never be erased: losing sector 1 loses the anti-cloning value, which stock firmware checks (what it does
on a mismatch is ?), and nothing on USB can restore sector 0. Keep a readout of sector 1 (section 13) before anything
is written.

**Sector 1 as read on the owner's unit** (2026-11-19, through the stock firmware's program flash read, normal mode;
the values are unit specific and kept private, only the structure is recorded): 16,384 bytes, no 0xFF byte at all,
16,277 bytes 0x00. Everything nonzero lies in the first 0x210 bytes:

| Offset | Size | Shape |
|---|---|---|
| 0x000 | 16 | ASCII "MD1702-", six digits, "-V2" |
| 0x040 | 8 | ASCII, eight digits (not a date) |
| 0x050 | 8 | ASCII "V1.00.00" |
| 0x060 | 12 | ASCII free text (looks user or dealer entered, not a factory code) |
| 0x072 | 2 | binary |
| 0x077 | 1 | ASCII "G" |
| 0x080 | 4 | binary |
| 0x090 | 4 | binary |
| 0x0A0, 0x0A3 | 1 each | binary |
| 0x0C0 | 2 | binary |
| 0x0D0 | 12 | ASCII, digits and hyphens, form 9999-99-9999 |
| 0x10C | 4 | binary |
| 0x150 | 9 | binary (nonzero at 0x150-0x154 and 0x156-0x158) |
| 0x180 | 15 | ASCII, digits and hyphens, form 9999-99-9999-99 |
| 0x200 | 9 | binary |

Neither the 12-byte device ID (info item 2, 9.4) nor its byte-reversed form appears in the block, so the anti-cloning
value is derived from the unique ID, not a copy of it (Issue 7 says a checksum). The binary fields at 0x150 and 0x200
(9 bytes each, different from each other) are the likeliest place for it (unverified). The "-V2" at 0x000 is
**not** the bootloader version: this unit has it with an "MD1702-V1" bootloader (10.1). What it and the "V1.00.00"
at 0x050 name (a board or model revision?) is ?. A
RadioFoundry tool must treat the whole sector as opaque: never erase or rewrite it, and keep the user's readout.

Zero fill: the read path doesn't pad (each reply carries its own address and length, which the reader checks), so the
zeros are what the stock firmware returned. Erased STM32F4 flash reads 0xFF, so either the factory programmed the
whole sector from a zero-filled 16 KB buffer, or the read command answers from a RAM copy of the block rather than
from flash (?). An SWD read of 0x08004000 (13, step 6) settles it; until then, don't treat 0x00 there as "erased".

The size of a stock image is between 0x9EF00 (the smallest the tool knows) and 0xF7000 bytes (its upper limit, which
leaves the last 4 KB of flash unused). Where in the image the AMBE codec lives is ? (section 8).

### 1.4 RAM

Nothing is known beyond the part (1.1). The stock image's initial stack pointer (its first word) shows the top of the
RAM it uses; read it from a firmware readout (section 13).

---

## 2. Boards and revisions

| Board | Silkscreen | Date code | Source |
|---|---|---|---|
| Main (RF + logic), FCC sample | DM-1702-V1.3 | 180511 | FCC internal photos |
| Main (RF + logic), owner's unit | DM-1702-V1.4, also "1808"; carries a GPS module, so this unit is the GPS variant | 180629 | owner's photos and report (measured, owner's unit) |
| Keypad / display board, FCC sample | DM-1702 KEY V1.2 | | FCC internal photos |
| DM-X keypad board (GPS case) | DM-1702-B KEY V1.1GPS | 180903 | TWRF, CT1DGC |

"There are several hardware revisions which seem to be incompatible to a degree (especially with different bootloaders
present)" (Issue 7, OK2MOP). Which bootloader goes with which board revision is ?.

The FCC sample: the main board carries the RF section on one side and the logic (MCU, DMR chip, SPI flash, FPC
connector to the keypad board) on the other, in an aluminum chassis. The keypad board carries the LCD, the 16-key
matrix and the microphone. One CT1DGC teardown found no shield cans over the RF section (TWRF).

---

## 3. Chips

| Function | Part | Source |
|---|---|---|
| MCU | STM32F405VGT6: the package reads "STM32F405 VGT6" with the ST and ARM logos (measured, owner's unit, photo); 1.1 | owner's photos; 1.1 |
| DMR baseband / codec interface | HR_C6000, marked "HR_C6000" and a "SCP2017…" lot line, LQFP, above the MCU (measured, owner's unit, photo) | owner's photos; Issue 7 |
| HR_C6000 clock | a 4-pad metal-lid oscillator marked "29.49T" / "D903" beside the HR_C6000: 29.4912 MHz, most likely a TCXO for the HR_C6000 (and possibly the RF IC); its frequency is above the F405's 4-26 MHz HSE crystal range, so it is not a crystal for the MCU (it could still feed OSC_IN in bypass mode, unverified) | owner's photos | high (marking), medium (role) |
| RF transceiver | AT1846S, marked "AT 1846S D979S824", 32-pin QFN, on the other face of the main board (measured, owner's unit, photo) | owner's photos (set 2); Issue 7 |
| AT1846S reference | a 4-pad metal-lid oscillator marked "26.00AN" / "D827" beside the AT1846S: 26 MHz, most likely its reference (the AT1846S datasheet's clock mode setting covers 25.6/26 MHz). A SOT-23-6 marked "SC" sits next to it (unread) | owner's photos (set 2) | high (marking), medium (role) |
| SPI NOR flash | Winbond W25Q128JV: marked "winbond 25Q128JVSQ 1841" (date code 2018 week 41), SOIC-8 208-mil, on the other face (measured, owner's unit, photo). Per the W25Q128JV datasheet: 128 Mbit = 16 MB, JEDEC ID 0xEF 0x40 0x18, standard/dual/quad SPI in modes 0 and 3, 3-byte addresses, 256-byte pages, 4 KB sector erase, three 256-byte security registers. Matches the 16 MB the tool reads (0x000000-0xFFFFFF, MD1702-tools `md1702_dfu.py`) | owner's photos (set 2); W25Q128JV datasheet |
| Op-amp by the flash | SOIC-8 class part marked "2100 / H35C / JRC": New Japan Radio, most likely the NJM2100 dual op-amp (an audio-path part, not a logic device) | owner's photos (set 2); NJM2100 datasheet | medium |
| Display | 160 x 128 color TFT, about 1.8" (Miklor gives the window as 1.1" x 1.4"); 22-pin FPC marked "SLH1826" and "FPC-HIB018A010-A1"; controller ? | MD1702-tools `md1702_gfx.py` (160 x 128); Issue 7 (FPC markings); Miklor |
| GPS (DM-X / DM-1702B) | ATGM336H on board V1.1GPS (Issue 7). Owner's unit: "ATGM336H 5N-31", lot or date code 805015 (measured, owner's report). Per the module's manual: 5N-31 = AT6558 platform, GPS + BDS, hardware version 1; supply 2.7-3.6 V (3.3 V typical, 100 mA peak, under 25 mA running); NMEA 0183 on its UART, 9600 baud 8N1 by default (4800-115200 configurable, 1 Hz fixes by default); 1PPS output on module pin 4 (rising edge aligned to UTC); ON/OFF input on pin 5 (low = off); nRESET pin 9 (low active, may float); VBAT pin 6 (1.5-3.6 V backup for hot start); module pins 2 TXD, 3 RXD, 8 VCC | Issue 7; owner; ATGM336H-5N User Manual v1.2, Hangzhou ZhongKe Microelectronics (<https://wiki.millerjs.org/_media/atgm336h-5n_datasheet.pdf>) |
| Audio amplifiers | TDA2822M ("YCC 1912A"); two 3PEAK LM2904B dual op-amps on the owner's unit (Issue 7 reports LM2904D on another unit) | owner's photos; Issue 7 |
| HSE candidate | a small 4-pad dark-lid part marked "D089A" left of the MCU, the side where pins 12-13 (OSC_IN/OUT) would be if pin 1 is at the top left; frequency not in the visible marking (a second line may exist) | owner's photos | medium (it is the HSE crystal), none (frequency) |
| LSE candidate | a long 2-pad part marked "EAML" near the MCU's left side: the shape of a 32.768 kHz tuning-fork crystal | owner's photos | medium |
| RTC backup | a coin cell next to a "3V3" test pad, a SOT-23 marked "4G8" and a part marked "UF" (probably the VBAT supply and a diode) | owner's photos | medium |
| Other small parts | SOT-23-6 marked "1820" between the HR_C6000 and the MCU (a regulator or load switch, unverified); several SOT-23 "A2SHB" (the usual marking of an SI2302-class N-MOSFET) in the audio area; three 0.39 ohm ("R390") resistors; two small parts beside the volume pot that looked like LEDs (the owner reports only one LED, the top indicator, so at most one of them is an LED) | owner's photos and report | low-medium |
| Other face, unread | SOT-23 parts marked "550" (ON Semiconductor logo), "6N" (two), "SY", "LY"; a second square IC and a small pink square part in the neighboring compartment (IMG_4661, too blurred to read) | owner's photos (set 2) | none (identities) |
| Not seen | SWD pads, USB D+/D- traces (the board can't be fully removed from the case; set 2 is angled shots) | | |

The HR_C6000 and AT1846S pairing and the STM32F405 match the radios on the `stm32f4` platform. The register-level
behavior of both chips is in `modem-hrc6000.md`, `hrc6000-registers.md` and the AT1846S data of the platform's
radios; this page doesn't repeat it. Their wiring to the MCU (SPI ports, chip selects, I2S, interrupt lines, the
AT1846S bus) is ? and must be traced or measured.

---

## 4. Pin assignments

? None are known. Section 12 lists what to trace. Do not assume the pin map of another STM32 radio: this is a separate board
design, and whether any of its wiring matches another radio's is ?.

---

## 5. RF

| Item | Value | Source |
|---|---|---|
| Bands (FCC grant) | 136-174, 400-406, 406.1-470 MHz | FCC grant |
| Power (FCC grant) | 5 W and 1 W | FCC grant |
| Emissions | 7K60FXD (DMR data), 7K60FXW (DMR voice); FM emissions are not in this grant | FCC grant |
| Frequency tolerance | 0.08 ppm (as filed) | FCC grant |
| PA, LNA, band switching | ? | |

---

## 6. Display

| Item | Value | Source |
|---|---|---|
| Resolution | 160 x 128, landscape | MD1702-tools `md1702_gfx.py`, `doc/logo_format.md` |
| Colors | color; the boot logo is stored as 8-bit RGB 3-3-2 (11.6), what the controller is driven with is ? | MD1702-tools `doc/logo_format.md` |
| Controller | **Sitronix ST7735S**: RDDID (0x04) returns 7C 89 F0 after the dummy byte, and RDID1-3 (0xDA, 0xDB, 0xDC) return 7C, 89, F0. RDDST (0x09) reads 00 61 00 00 cold and 80 63 00 00 after a software reset (0x01) and sleep out (0x11). 0xD3 is not supported (it returns 66 35 30, meaningless) | display probe image (measured, owner's unit); high confidence |
| Bus | FSMC bank 1, 8-bit 8080: D0-D7 = PD14, PD15, PD0, PD1, PE7, PE8, PE9, PE10; RD = NOE PD4; WR = NWE PD5; CS = NE1 PD7 (the panel answers with NE1 and nothing else); RS (D/C) = FSMC A17 = PD12, so data is at bank 1 base + 0x20000 and commands at the base. A16 (PD11) and A18 (PD13) as RS got no answer. The data lines double as the keypad's return lines (14.5) | display probe image (measured, owner's unit); high confidence |
| Reset | **hardware reset on PD13, active low; required.** Nothing drives PD13 before RadioFoundry runs, so it floats and the panel sits half in reset: it stays white and RDDID (0x04) reads 54 5F 5F, even after a software reset at slow bus timing (ADDSET 15, DATAST 60, BUSTURN 15). From cold starts: pulsing PD11 before every reset and read (20 tries over 5.2 s) never helped; adding a PD13 low-high pulse made RDDID read 7C 89 F0 and the screen draw; with PD13 as the reset and PD11 untouched, the first try (260 ms after the display init started) read 7C 89 F0. An earlier result that credited PD11 was a reboot with PD13 still floating high from an earlier pulse, and the second probe's static test pulsed PD13 (an RS candidate there), which is why it got answers and the first probe got none through A17. PD11 is a free pin that follows either weak pull; its role is ?. PE3, PE4 and PE5 have no effect on the panel or the bus | display/keypad image and debug link (measured, owner's unit); high confidence |
| Orientation, color order | **MADCTL 0xA0** (MY and MV: landscape, 160 wide), RGB order, no inversion, column and row offsets 0. The owner confirmed orientation and colors right and saw no edge artifacts | display/keypad image (measured, owner's unit); high confidence |
| Write timing | 6 + 9 + 2 HCLK per byte (address set-up, data phase, turnaround; about 100 ns a byte at 168 MHz) works, measured from a cold start. The earlier white screen was the missing PD13 reset, not the timing | display/keypad image (measured, owner's unit); high confidence |
| Start-up sign | the screen flashes once at power-on when the image resets the controller and sends sleep out (owner) | measured, owner's unit |
| Firmware quirk | With the stock firmware, one line between the light blue background and the soft key area is not drawn and shows what the boot logo left there | MD1702-tools `md1702_gfx.py` (author's note) |

---

## 7. Keys and controls

| Item | Value | Source |
|---|---|---|
| Keypad | 16 keys, 4 x 4: 0-9, MENU, up (▲), down (▼), EXIT/BACK, \*, # | FCC internal photos (keypad board and rubber mat); Manual, "Description of Buttons" (the 16 names) |
| Side keys | PTT, SK1, SK2 on the side; one orange top key ("TK1", alarm by default). Owner's unit: the two arrow keys below PTT are SK1 (upper, strobe PD3 / D5 PE8) and SK2 (lower, strobe PD3 / D7 PE10), in the keypad matrix; PTT is on its own pin (PE12) | Manual; GPIO probe (measured, owner's unit) |
| Channel knob | none: channels change with ▲/▼; the only knob is volume with the power switch | Manual; FCC external photos show one knob (unverified count) |
| Power | Volume knob with a power switch that clicks: clockwise on, counterclockwise off | MD1702-tools `README.md`; Manual, "Power on and off" |
| LED | exactly one LED, the top indicator: red (transmit), green (receive), orange flash (scan). A two-color LED: **green PE0, red PE1, both active high**; both on gives orange (owner's unit: owner saw each) | Manual, "LED Indicators"; GPIO probe (measured, owner's unit); high confidence |
| Flashlight | **none** on this model (owner). The manual's "flashlight" key function (programmable functions, item 24) is presumably a generic feature of the firmware family (inference), not hardware on this radio | owner's report; Manual |
| Backlight | screen and keypad backlight switch together (one setting covers both). Pin: **PD8, active high** (lit when PD8 is pulled up, dark at rest) | Manual, "Set backlight"; GPIO probe (measured, owner's unit, seen by the owner) |
| PTT | **PE11 or PE12, active low**, each with the internal pull-up, either one low being PTT, as the stock firmware reads it (15.15). On the owner's unit, after reassembly, the side PTT pulls **PE11** low (every press, with PE11's pull-up on) and PE12 doesn't move; the first probe's PE12 reading was made with PE11 floating | GPIO probe (measured, owner's unit); stock firmware analysis (15.15); high confidence |
| Keypad wiring | a matrix whose return lines are the FSMC data lines D0-D5 and D7 (PD14, PD15, PD0, PD1, PE7, PE8, PE10), read with pull-ups, active low; strobes PA6, PD2 and PD3 drive one column low at a time. See 14.5 | GPIO probe (measured, owner's unit) |
| Volume knob | **PA0 (ADC1_IN0)**, the pot's wiper, powered by **PE13 high**. With PE13 low (as under the first images) PA0 sits at 3.3 V and no channel moves; with PE13 high PA0 follows the knob from about 32 mV (min) to 1665 mV (max), an audio (log) taper. The stock firmware drives PE13 high at boot (15.8). The power switch on the same knob is a separate contact (Manual) | ADC sweep with PE13 driven (measured, owner's unit) |
| Beeper | a short beep at power on comes through the speaker path (no separate buzzer is mentioned) | Manual |
| Speaker | owner's unit: desoldered during disassembly, so audio output is untested | owner's report |
| Update mode | Hold **#** while switching on with the volume knob; the screen stays black | MD1702-tools `README.md`; TWRF (pm_cz) |
| Factory menu | Hold the bottom side key while switching on: a password prompt, then a Chinese factory calibration menu. Changing values there can make the radio unusable | TWRF (pm_cz) |

---

## 8. Calibration, codec, audio data

### 8.1 Calibration

Calibration is a 4 KB codeplug block with ID 0x02 in the SPI flash codeplug area (section 11), placed in data file
sector 2 of the CPS file. The tool writes it only with an explicit "write calibration" command; its normal codeplug
write leaves it alone (MD1702-tools `doc/codeplug.md`, `md1702_dfu.py`). The table layout is ? beyond the
fields the stock firmware reads: the TX power, modulation, deviation, sub-audio, AT1846S 0x11, battery and squelch
fields are listed by offset in 15.14 (stock firmware V02.02.023 analysis). Offsets not listed there are unknown.

### 8.2 AMBE codec

**Located in V02.02.023 (15.16):** a software AMBE+2 codec in the application image, code window from 0x0806BED0
with the DM-1701 family's ten entry offsets (encode +0x130 ... fec_decode +0xB54), tables at 0x0808423C-0x080A9EC7,
no fixed RAM and no calls out of the window. The background below is kept for context.

**Placement (RadioFoundry):** the vendor update pads every image to at least 0x9EF00 bytes, over the stock table
window, and takes at most 0xF7000 (10.2, 10.3), so the codec can't be kept across an update: the flashing tools merge
it into every image from a readout of the radio's flash on its stock firmware (`rfoundry flash --stock FILE`, the file
`rfoundry stock-read` writes from 0x08008000). The table window, moved as one block, goes to 0x080C000C (the start of
sector 10 plus the stock address modulo 16), the code to 0x080E6000 and the descriptor to 0x080F6000, so a merged image
ends at 0x080F6080, below the update's limit. The application gets sectors 2-9 (736 KB). Profile `dm1702-v020223-s10`
(tools/rfoundry/rfoundry/stockfw.py, boards/dm1702/vocoder_dm1702.c, memory.ld).

**Codec map:** `tools/rfoundry/rfoundry/codec_maps/dm1702/dm1702-v020223.json` (profile `dm1702-v020223`). It was made
by static analysis of the owner's V02.02.023 read, outside this repository, and holds addresses, offsets, lengths and
hashes only.
- **Stock hash:** `stock.sha256` is the hash of the internal-flash read as it is: the application area from 0x08008000
  to the end of flash, with the erased flash after the image (all 0xFF from 0x080AB04C) included.
- **Code window:** 0x0806BED0, 61788 bytes, reachable length the same.
- **Code structure:** one self reference (+0xF64), two island pointers (+0xF68, +0x3BD8), 70 table references, two
  islands (1992 and 240 bytes) with 4 island references and 12 calls into the code, 54 data objects in 6 groups.
  Nothing points outside the windows.
- **Table window:** the minimal window is 0x0808423C, 154771 bytes. It is larger than the DM-1701's, because other
  stock data lies between the codec's tables. The carved window in the map is the same as the minimal one.
- **Verification** (host emulator, 2026-11-20):
  - The codec was moved with `codecmap.move_window`, once with the code moved and the tables left in place, once with
    both moved, and mapped with only the moved windows.
  - A 300-frame run (encode, encode ECC, FEC decode with 0-4 injected bit errors, decode) gave air bits, FEC results
    and PCM bit-identical to the stock-placed codec.
  - The DM-1701 init values and per-frame arguments (codec-dm1701.md "Codec state init and calls") work unchanged:
    a 1 kHz tone survives the round trip, and the AMBE silence frame decodes with 0 FEC errors to near silence.
  - State sizes measured as on the DM-1701: encoder 0x16E0, decoder 0x7EC, FEC 0x44 each.
  - Not compared against the DM-1701 build's output, and not run on the radio.

The stock firmware decodes voice and stores recordings as raw AMBE+2 frames with FEC (3600 bit/s; Issue 4, section
11.7), so a vocoder runs somewhere. The HR_C6000 has no vocoder, so it is most likely a software codec in the
application image, as in the other STM32 + HR_C6000 radios (unverified). OK2MOP describes the firmware as "more
similar to" the TYT MD-380 firmware family than to the MK22 radios (Issue 2), which supports a software codec but
does not locate it. A codec map for each stock build has to be made from the user's own readout (section 13).

### 8.3 Fonts and voice prompts

The SPI flash holds a 16-pixel "HZK" bitmap font (named after a similar public font format; Issue 4) and voice
prompts. A voice prompt file from the vendor's CPS begins with 4 KB of 0xFF and has the text "1.txt" at file offset
0x1016; the tool strips the first 4 KB before writing it (MD1702-tools `md1702_dfu.py`). The tool's resources are a
font of 267,616 bytes, voice prompt files of 237,568 and 47,072 bytes, and a boot logo of 20,496 bytes
(MD1702-tools `resources/`, sizes only).

---

## 9. USB and the stock firmware's PC protocol

### 9.1 USB identity

| Item | Value | Source |
|---|---|---|
| VID:PID | 0x0483:0x5780, the same in normal mode and in the bootloader | MD1702-tools `md1702_dfu.py`, udev rule |
| Configuration | 1; interface 0 has one OUT and one IN endpoint (the tool takes the first of each); bulk OUT 0x01 and bulk IN 0x82, 64 bytes each (measured, owner's unit, normal mode; below) | MD1702-tools `DM1702_DFU.py` |
| Interface class | Printer (class 7, subclass 1, protocol 2; measured, owner's unit). Linux binds `usblp` to it, and Windows 10 lists the radio as "universal printer usb" | MD1702-tools `README.md`; TWRF (161wt001) |
| Reply size | each reply is read with the IN endpoint's maximum packet size; a long reply spans several reads | MD1702-tools `DM1702_DFU.py` |
| Connector | micro USB on the radio (some cases needed trimming for the plug); the K1 jack is a separate serial programming path through a UART in the radio | Miklor |

Measured on the owner's unit in normal mode (2026-11-19, read from the device's standard descriptors through Linux
sysfs and `lsusb -v`; the menu shows firmware 02.02.023 and no bootloader version):

| Item | Value |
|---|---|
| Device | USB 2.00, full speed, bcdDevice 0x0200, bMaxPacketSize0 64, self powered, MaxPower 300 mA, one configuration (value 1) |
| Device class | 0x02 (Communications) at device level, although the only interface is a printer: the vendor reused ST's virtual COM port descriptor and changed the interface |
| Strings | manufacturer (index 1) "STMicroelectronics", product (index 2) "STM32 Virtual ComPort in FS Mode" (the defaults of ST's USB device library); serial (index 3) 12 hex digits, unit specific (value not recorded) |
| Interface 0 | class 7 Printer, subclass 1, protocol 2 (bidirectional), no string, 2 endpoints |
| Endpoints | bulk IN 0x82, 64 bytes; bulk OUT 0x01, 64 bytes |

The device node is owned by group `lp` with mode 0664, so an ordinary user can't open it without a udev rule or group
membership. On the measuring host `usblp` loaded and bound the interface after the node was opened up; detaching it
through libusb from the user's own process was enough, no unbinding by root.

**The Linux usblp issue.** Linux binds `usblp` to the radio, which takes the interface, so a user-space libusb client
can't claim it. The tool's fixes: unload the module (`modprobe -r usblp`) when no other printer is in use, or a udev
rule for 0483:5780 that sets group `dialout`, mode 0660, and runs a script that writes each usblp-bound interface of
this product to `/sys/bus/usb/drivers/usblp/unbind` (MD1702-tools `README.md`, `udev/`, `linux_remove_usblp.sh`).
RadioFoundry's flasher must do the same, or detach the kernel driver before claiming the interface.

### 9.2 Session (normal mode)

The radio, switched on normally, answers a command protocol in ASCII and binary frames. There is no USB class
protocol (no DFU requests): everything is bulk data on the two endpoints. A session that reads memory runs as follows
(MD1702-tools `DM1702_DFU.py`).

| Step | Host sends | Radio answers | Note |
|---|---|---|---|
| 1 | "PSEARCH" | 0x06 then the model string: "DMR1702" (V02 firmware) or "DM1702S" (L02 firmware, also the RT72) | anything else: stop. The model string selects the frame format (9.3) |
| 2 | "PASSSTA" | 0x50 0x00 0x00 | anything else means the radio has a programming password; the tool stops |
| 3 | "SYSINFO" | 0x06 | enters the information mode |
| 4 | info query, item 10 (9.4) | codeplug area bounds | |
| 5 | info query, item 13, address 0x10, length 10; then the same at 0x20 | 10 bytes each | the tool stops if byte 1 of the 0x20 reply is not 0xFF |

"ACK" below is the single byte 0x06. After each read reply the host sends ACK and the radio answers ACK; the tool
stops on any other answer. A lone ACK outside that exchange makes the radio leave PC mode and restart normally (the
tool's `reboot`).

**End of a session (measured, owner's unit).** When a session ends the radio leaves PC mode and restarts, so it drops
off the USB bus and enumerates again a moment later. This happened after every session, with or without the closing
ACK (with the tool's `versions`, which sends none, it happened a few minutes later; with a closing ACK at once).
Expected behavior, not a fault. A host must reopen the device for the next session; a USB pass-through (WSL's
usbipd) must re-attach it (its auto-attach option does that).

Measured on the owner's unit: step 1 returns "DMR1702", which selects one-byte lengths and 40-byte chunks (9.3).

### 9.3 Frames

A command frame is: command byte, three address bytes, a length, then data (writes only). The length is one byte in
the "DMR1702" protocol and two bytes, little endian, in the "DM1702S" protocol. A read reply has the same header
shape (reply command, the three address bytes, the length) followed by the data.

| Command | Byte | Address bytes | Reply | Use |
|---|---|---|---|---|
| Read program flash | 'G' (0x47) | byte 0 = address bits 16-19 shifted into the top nibble, byte 1 = bits 8-15, byte 2 = bits 0-7 (an offset from 0x08004000) | 'S' (0x53) + header + data | config block and application readout |
| Read SPI flash | 'R' (0x52) | 24-bit address, little endian | 'W' (0x57) + header + data | codeplug, font, logo, voice, recordings |
| Write SPI flash | 'W' (0x57) | 24-bit address, little endian | ACK | codeplug, font, logo, voice |
| Info query | 'V' (0x56) | special (9.4) | 'V', one byte, a length byte, data | identity and memory map |
| Set time | 'T' (0x54) | 0, 0, 0 | ACK | 9.6 |

Chunk size per read or write: 40 bytes in the "DMR1702" protocol, 256 bytes in the "DM1702S" protocol (64 when the
tool hasn't identified the model). The tool reads and writes the SPI flash 4 KB sector by sector and never sends an
erase: whether the firmware erases a sector when the first chunk of it is written is ? (the tool's writes are always
whole, sector-aligned 4 KB blocks, so either behavior works for it). Reading all 16 MB takes about an hour
(MD1702-tools `md1702_dfu.py`).

The address encoding of 'G' allows offsets up to 0xFFFFF from 0x08004000; the tool reads at most 0xFC000 bytes
(to 0x08100000). The bootloader sector can't be reached (Issue 7).

### 9.4 Information queries

An info query frame is 'V', the address high byte, the address low byte, a length, the item number. The reply is 'V',
one byte, a length, then that many bytes of data; then ACK and ACK as for reads.

| Item | Meaning | Reply | L02 radio (Issue 5) | Owner's unit, V02 (measured) |
|---|---|---|---|---|
| 1 | firmware version | text | L02.02.001 (other builds: "1702.02.v014", 2.2.019, L05.00.05; TWRF, Issue 5) | V02.02.023 (the menu shows 02.02.023) |
| 2 | device ID | bytes | | 12 bytes, unit unique (the size of the STM32 96-bit unique ID; not recorded here) |
| 3 | reference date | text | 2018-07-10 | 2018-07-10 |
| 4 | data format | text | D1.00.02.002 | D1.00.01.001 |
| 5 | GPS format | text | S1.00.01.001 | S1.00.01.001 |
| 6 | voice prompt area | start, end | 0x14B000 - 0x159FFF | 0x14B000 - 0x185FFF |
| 7 | font area | start, end | 0x0FB000 - 0x141FFF | 0x0FB000 - 0x141FFF |
| 8 | unknown area | start, end | 0x142000 - 0x144FFF | 0x142000 - 0x144FFF |
| 9 | recording area | start, end | 0x000000 - 0x000000 (none; probably because this firmware stores CSV contacts instead) | 0x186000 - 0xFFFFFF |
| 10 | codeplug ("settings") area | start, end | 0x001000 - 0x0FAFFF | 0x001000 - 0x0C8FFF |
| 11 | CPS format | text | C1.00.01.001 | C1.00.01.001 |
| 13 | "custom" data: an addressed read, the address in query bytes 1-2 and the length in byte 3; the tool reads 10 bytes at each of 0x00, 0x10 and 0x20 | bytes | | address 0x00 begins 03 5E 03 00; everything else zero except 0xFF at 0x21, the byte the tool checks (9.2 step 5) |
| 14 | boot logo area | start, end | 0x145000 - 0x14AFFF | 0x145000 - 0x14AFFF |
| 15 | CSV contact area ("DM1702S" only) | start, end | 0x246000 - 0xFFFFFF | refused: the radio answers the single byte 0x00 instead of a 'V' reply |

Owner's unit: measured 2026-11-19 with the tool's `versions` command and again with RadioFoundry's read-only
identity query, in normal mode (9.7). Both agree.

Item 13 is a small addressed store the stock firmware calls "custom"; the CPS data file keeps the three 10-byte replies
in its sector 0 (11.2). What the bytes mean is ?. The 0xFF at 0x21 is the condition the tool requires before it goes
on; on a radio where it isn't 0xFF the tool stops (an unknown state, possibly a lock or a different layout), and
RadioFoundry should stop too.

Item 15 exists only in the L02 ("DM1702S") firmware, which added the CSV contact area. V02 doesn't know the item and
answers 0x00 (the status the tool's tables call "none"; 0x02 would be "error"). Ask it only when the model string is
"DM1702S"; on "DMR1702" a 0x00 answer means "not supported", not a fault.

Area replies are 8 bytes: start and end, each a 32-bit little endian SPI flash address, end inclusive. Items 6-10, 14
and 15 are areas; the others are text or bytes. The boot logo bounds must be read before entering SPI mode (the tool's
note: they aren't available there). The tool's default codeplug bounds, before it asks, are 0x001000 - 0x0C8FFF,
which is what the owner's V02 radio reports.

### 9.5 SPI mode

Before SPI flash reads and writes the host switches the radio to SPI mode: it sends the five bytes FF FF FF FF 0C, then
the model string from step 1; the radio answers ACK. Then the byte 0x02; the radio answers eight bytes of 0xFF. Then
ACK and ACK. (MD1702-tools `DM1702_DFU.py`.)

### 9.6 Time setting

No session is needed. The host sends "RTCITEM", the radio answers ACK; then a 'T' frame with address 0, 0, 0, length 7
and the data year (16-bit little endian), month, day, hour, minute, second; the radio answers ACK (MD1702-tools
`DM1702_DFU.py`).

### 9.7 Which operations write

| Read only | Writes |
|---|---|
| version and identity queries; config block read; application readout; SPI flash reads (codeplug, font, logo, voice, recordings, whole chip); the bootloader handshake (10.2 steps 1-3) | SPI writes (codeplug, calibration, font, logo, voice); time setting (writes the RTC only); firmware update (10.2 from step 4 on) |

---

## 10. Bootloader and firmware images

### 10.1 Variants

| Bootloader string | Firmware branch | Status with the tool | Source |
|---|---|---|---|
| MD1702-V1 | V02 ("DMR1702"), L02, also runs L05.00.05 | update and codeplug writes work | `README.md`, Issue 5; the owner's unit (V02.02.023) has this bootloader (measured) |
| MD1702-V2 | ? | accepted by the tool. Updates to it were disabled on 2019-09-08 after a user's update failed ("protocol probably differs") and re-enabled on 2019-09-10 with the full-last-block change (10.2); whether that change was the fix is ? | git history of MD1702-tools |
| MD1706-V2 | L05.00.05 (new radios from about 2021) | **do not write**: one radio stopped working after codeplug read/write attempts and a firmware reflash; OK2MOP concluded the firmware works with the CPS but "the bootloader for MD1706-V2 is not supported, flashing of the firmware is broken". The tool's version check (prefix "MD1702-V") refuses this bootloader | `README.md`, Issue 5 |

Other radios said to share the code base: the DM-X, the Retevis RT72 (L02, "DM1702S"), the DM-1703 (unverified)
(`README.md`, commit "Added support for RT72 L02 firmware"). Old firmware on an L05 radio, or L05 on an old radio, can
leave it dead (Issue 6, OK2MOP).

### 10.2 Update protocol (bootloader)

Enter with **#** held at power-on (7). The bootloader enumerates with the same VID:PID as normal mode. Its exchange is
YMODEM-like (MD1702-tools `DM1702_DFU.py`); timeouts must be long, the tool allows 60 s per reply because the erase
takes a while (commit "Increase firmware flashing timeout to 60 seconds").

| Step | Host sends | Radio answers |
|---|---|---|
| 1 | 'R' | ACK (otherwise the radio is not in the bootloader) |
| 2 | 'M', 0, 0, 0, 1 (a frame of the "DMR1702" shape, length 1) | 'M', 0x01, 0x09 |
| 3 | ACK | the version text, e.g. "MD1702-V1" (the tool accepts only "MD1702-V" followed by 1 or 2) |
| 4 | 'E', 0, 0, 0, 0 | ACK |
| 5 | '1' | 'C' |
| 6 | 0x01 | 'C' |
| 7 | a 130-byte header: 0x00, 0xFF, the file name, 0x00, the image length in decimal ASCII, zero padded; then, as a separate transfer, the CRC of header bytes 2-129 | ACK then 'C' |
| 8 | for each 1024-byte block: 0x02, then (radio 'C') the block number (from 1, modulo 256), its complement (0xFF minus the number), the 1024 data bytes; then, as a separate transfer, the CRC of the 1024 data bytes | 'C' after 0x02; ACK after the CRC |
| 9 | 0x04 | 'C'; the user switches the radio off and on |

The CRC is CRC-16/XMODEM (polynomial 0x1021, initial value 0, no reflection), sent high byte first. Steps 1-3 change
nothing (the tool's `upgrade_check` stops there); step 4 erases the application.

The image goes to 0x08008000 onward (Issue 7). Before sending, the image is padded with 0xFF to a multiple of 4096
bytes, so every block is a full 1024 bytes and whole 4 KB units are written (commit "Changed FW upgrade to always upload
1k last block"; earlier versions sent a short last block, which failed). Which sectors the bootloader erases (all of
2-11, or only as many as the length in the header) is ?: if all, the bootloader can't preserve a codec region
RadioFoundry wants to leave alone, and the image must carry the codec.

Further details of the transfer, as the tool sends them on an MD1702-V1 bootloader (MD1702-tools `DM1702_DFU.py`):

| Detail | What the tool does | Measured? |
|---|---|---|
| Length field of the 'M' and 'E' frames | one byte: the tool never runs the normal-mode session in update mode, so it keeps the "DMR1702" shape | no (only through the tool's success on V1) |
| 'M' reply | must be exactly 'M', 0x01, 0x09; the meaning of 0x01 and 0x09 is ?, and whether other bootloaders send another third byte is ? | no |
| Header length field | the length of the file as given, **before** the 0xFF padding to 4 KB, while the data sent is the padded length | no |
| Header padding | zeros to 130 bytes in all; the CRC covers bytes 2-129 | no |
| File name | the base name of the file the user gave (the tool's example names "1702_v02_..."); whether the bootloader checks it is ? | no |
| Block and CRC | sent as two separate USB transfers; whether the bootloader needs that split is ? (keep it) | no |
| Block number | modulo 256, wrapping during a long image | no |
| Erase | 'E' frame, then '1', then 0x01; the replies can take tens of seconds (60 s timeout) | no |

Nothing more is known to stand between a V02 radio on MD1702-V1 and an update through this protocol. Still ?: which
sectors the erase covers and whether the bootloader checks the image or sector 1 before it jumps to 0x08008000. Read
the application out (13, step 5) before the first update: with sector 0 never touched, the bootloader stays usable,
and the readout is the only way back to stock.

### 10.3 Image format

Over USB the application image is **plain**: the vendor's firmware files are encrypted, and the vendor CPS decrypts
them on the PC before sending (Issue 7, Issue 6). The tool therefore refuses a file that doesn't look like a plain
Cortex-M vector table:

| Check | Rule |
|---|---|
| Size | from 0x9EF00 to 0xF7000 bytes |
| Byte 3 | 0x20 (initial SP in SRAM) |
| Byte 2 | 0x00 or 0x01 (initial SP below 0x20020000) |
| Bytes 7, 0x0B, 0x0F | 0x08 (reset, NMI and HardFault vectors in flash) |

No header, wrapper or checksum is added beyond the transfer's per-block CRC (MD1702-tools `DM1702_DFU.py`). The vendor
encryption is ? (not needed: the bootloader takes plain images).

### 10.4 Stock firmware safety checks the tool performs

1. Model string must be "DMR1702" or "DM1702S" (9.2).
2. No programming password (9.2).
3. Item 13 address 0x20 must have 0xFF at byte 1 (9.2).
4. Bootloader string must be "MD1702-V1" or "MD1702-V2" (10.2).
5. Image size and vector checks (10.3).
6. CPS data file writes: the file must be exactly 0x3C000 bytes; each sector's ID byte must match the expected ID
   (11.1); unlisted sectors must have ID 0; each ID must exist on the radio. A RAW codeplug of exactly 0x3C000 bytes is
   refused by the RAW write (it's a CPS file).
7. Calibration (sector 2) is not written unless asked.

---

## 11. SPI flash

### 11.1 Map

The layout is reported by the radio (9.4) and differs by firmware branch. V02 is measured on the owner's unit
(V02.02.023, 2026-11-19); L02 is from one radio in Issue 5:

| SPI address | V02 (measured, owner's unit) | L02 (Issue 5) |
|---|---|---|
| 0x000000 - 0x000FFF | ? (outside every reported area) | ? |
| 0x001000 | codeplug area to 0x0C8FFF (800 KB) (11.2) | codeplug area to 0x0FAFFF (1000 KB) |
| 0x0FB000 - 0x141FFF | font (HZK, 16 px), 284 KB | the same |
| 0x142000 - 0x144FFF | ? (item 8), 12 KB | the same |
| 0x145000 - 0x14AFFF | boot logo (11.6), 24 KB | the same |
| 0x14B000 | voice prompts to 0x185FFF (236 KB) | voice prompts to 0x159FFF (60 KB); 0x15A000 - 0x245FFF ? |
| 0x186000 - 0xFFFFFF | recordings (11.7), about 14.5 MB | from 0x246000: CSV contacts, about 13.7 MB |

On V02, 0x0C9000 - 0x0FAFFF lies between the codeplug and the font and no reported area covers it, yet a full read of
the owner's unit shows data in 35 of its 50 sectors (measured, owner's unit). What it holds and which firmware writes it
is ? (open question 17). Treat it as stock data: RadioFoundry must not use it.

RadioFoundry's own storage must live where no stock firmware branch writes, or the stock areas must be declared
foreign (the foreign-region guard of `settings-store.md`).

### 11.2 Codeplug blocks

The codeplug is a set of 4 KB sectors anywhere in the codeplug area. The last byte of each sector (offset 0xFFF) is a
block ID; 0xFF and 0x00 mark a sector that holds none. A reader scans the area for IDs; IDs are unique. The CPS file
("`.data`", 0x3C000 bytes, 60 sectors) stores the same blocks in a fixed order (MD1702-tools `doc/codeplug.md`,
`DM1702_data_maps.py`):

| CPS file sector | Block ID | Content |
|---|---|---|
| 0 | none | the three 10-byte item 13 replies at 0x00, 0x10, 0x20, zero padded |
| 1 | none | 16 zero bytes, then the first 256 bytes of the config block (program flash 0x08004000), zero padded |
| 2 | 0x02 | calibration |
| 3 | 0x16 | channels, first block |
| 4 | 0x24 | channel names, first block. The vendor CPS overwrites this sector's ID byte with name text; the tool restores 0x24 at 0xFFF and 0x00 at 0xFFE before writing |
| 5 | 0x04 | configuration (0x000-0x4FF), GPS systems (0x500-0x5FF) |
| 6 | 0x45 | zones, first block |
| 7 | 0x0B | contact indexes (11.4) |
| 8 | 0x11 | RX group lists (0x000-0x605), systems (0x606-0x6AB), lone worker (0x700-0x7FF), privacy keys (0x800-0xBFF) |
| 9 | 0x01 | two-tone systems and calls (hidden in CPS, probably unused) |
| 10 | 0x0A | message templates (11.5) |
| 11 | 0x13 | scan lists |
| 12 | 0x12 | RX group lists, continued (0x000-0x73C) |
| 13 | 0x03 | all zero |
| 14 | 0x06 | phone systems (hidden in CPS) |
| 15-26 | 0x17-0x22 | channels, continued |
| 27 | 0x23 | VFO channels (0xF9F-0xFFE) |
| 28-29 | 0x25-0x26 | channel names, continued |
| 30 | 0x27 | TX contact per channel (0x000-0x7FF) and one-touch key contacts (0x800-0x81D) (11.4) |
| 31-35 | 0x28-0x2C | contacts (11.3) |
| 36 | none | all zero |
| 37 | 0x3F | five-tone system (hidden) |
| 38 | 0x40 | analog contact lists (hidden, looks broken) |
| 39 | 0x41 | ? (hidden) |
| 40 | 0x42 | all zero |
| 41 | 0x43 | status lists (hidden) |
| 42 | 0x44 | all zero |
| 43-59 | 0x46-0x56 | zones, continued |

Blocks on the radio but not in the CPS file: received SMS 0x08 then 0x2D-0x32, sent SMS 0x09 then 0x33-0x38, missed
calls 0x0E, answered calls 0x0F, outgoing calls 0x10, drafts 0x14 (works as a ring when more than 12, a firmware
bug). Unused IDs: 0x05, 0x07, 0x0C-0x0D, 0x15, 0x39-0x3E, 0x57-0xA4, 0xA7-0xFE. 0xA5 and 0xA6 appear only in the
recording area (11.7). Up to 1024 channels (Miklor; 2 bytes per channel in block 0x27). Channel and zone record
layouts are ?.

### 11.3 Contact record (blocks 0x28-0x2C)

24 bytes per record, 170 records in the first 0xFF0 bytes of each block, records numbered from 1 across the five
blocks; at most 800 contacts are used (MD1702-tools `DM1702_contact.py`).

| Offset | Size | Meaning |
|---|---|---|
| 0x00 | 2 | 0xFF 0xFF |
| 0x02 | 16 | name (alias), NUL padded |
| 0x12 | 1 | 0xFF |
| 0x13 | 4 | bits 0-23 DMR ID; bits 24-27 call type: 3 private, 4 group, 5 all call |
| 0x17 | 1 | 0xFF |

### 11.4 Contact indexes and contact references

Block 0x0B (MD1702-tools `DM1702_contact.py`, `doc/codeplug.md`):

| Offset | Size | Meaning |
|---|---|---|
| 0x000 | 2 | number of contacts |
| 0x002 | 2 | number of group contacts |
| 0x004 | 1 | 1 if an all-call contact exists |
| 0x005 | 11 | 0xFF |
| 0x010 | 100 | allocation bitmap, one bit per record slot, least significant bit first; **0 = used** |
| 0x100 | 0x640 | 800 16-bit entries in name order: bits 0-11 the record number (from 1), bits 12-15 the call type; 0xF000 = empty |
| 0x740 | 0x640 | the same, in ID order |

Block 0x27: the TX contact of each channel is 2 bytes at 0x000 + 2 x (channel - 1): the record number's bits 8-11 in
the top nibble of the first byte, bits 0-7 in the second byte (the bottom nibble of the first byte is a flag, meaning
?); 0 = none, 0xFFF / 0xFFFF = unused. The one-touch key contacts at 0x800 are 16-bit little endian record numbers.

### 11.5 Messages

Templates (block 0x0A): byte 0 the count; template n (from 0) at 0x10 + n x 0x81: a length byte, then up to 0x80
bytes of text.

Sent and received SMS (chains of blocks, 11.2): 0x00-0x2F a usage bitmap; 0x30-0x10F the list of message numbers (from
1, 0xFF ends it); message n at 0x130 + (n - 1) x 0x110 in the chain:

| Offset | Size | Meaning |
|---|---|---|
| 0x00 | 1 | status: 1 read, 3 unread, 5 read (group), 7 unread (group) |
| 0x01 | 1 | length of the text plus 3 |
| 0x0D | 3 | DMR ID of the other party |
| 0x10 | | text |

(MD1702-tools `DM1702_codeplug.py`. The tool notes a firmware bug that misplaces messages near the block ends.)

### 11.6 Boot logo

16-byte header 02 A0 80 00 50 00 then ten zero bytes; then 20,480 bytes, one per pixel, 160 x 128 row by row from the
top left, RGB 3-3-2 (bits 7-5 red, 4-2 green, 1-0 blue). The header's 0x0080 is the height; 0x0050 is half the width
(MD1702-tools `doc/logo_format.md`, `md1702_gfx.py`).

### 11.7 Recordings (V02 firmware)

The recording area (item 9) is a sector store (MD1702-tools `md1702_rec.py`):

| Area sector | Use |
|---|---|
| 0-2 | allocation bitmaps |
| 3-5 (3-8 from firmware build 22) | lists of each recording's first sector: 16-bit sector numbers relative to the area, 0xFFFF unused, up to 2047 per sector |
| the rest | recording data |

Byte 0xFFF of each map sector is its state: 0xA5 in use, 0xA6 backup, 0xFF empty, 0x00 default. The first sector of a
recording:

| Offset | Size | Meaning |
|---|---|---|
| 0x00 | 1 | bit 0 transmit (else receive); bit 4 complete |
| 0x01 | 1 | bits 4-5 call type (0 private, 1 group, 2 all call); bit 7 bank B |
| 0x02 | 3 | source ID: a 16-bit low part, then the high byte |
| 0x05 | 3 | destination ID, the same way |
| 0x08 | 1 | zone |
| 0x09 | 1 | channel in zone |
| 0x0A | 1 | ? |
| 0x0B | 2 | year: byte 0x0B the year in the century, byte 0x0C the century |
| 0x0D | 5 | month, day, hour, minute, second |
| 0x12 | 2 | duration in 0.1 s, signed |
| 0x20 | 480 | up to 240 16-bit numbers of continuation sectors, 0xFFFF unused |
| 0x200 | | voice data |

Bytes 0xFFE-0xFFF of each data sector hold the number of voice bytes in it (at most 0xDFE in a first sector, 0xFFE in
a continuation sector, which holds data from offset 0). The data are AMBE+2 voice frames with FEC, 3600 bit/s (Issue 4).

---

## 12. Open questions

To answer on the radio before a port starts, roughly in order:

1. MCU marking (F405 or F407, or a clone) and its IDCODE and flash size (13). Owner's unit: marking reads STM32F405VGT6
   (photo); IDCODE and flash size register not read yet.
2. Bootloader string of the user's radio (10.1): MD1702-V1, V2 or MD1706-V2. A port can't install on a bootloader whose
   protocol isn't known. **Closed for the owner's unit: "MD1702-V1"** (measured 2026-11-19 in update mode with
   RadioFoundry's read-only loader handshake, 10.2 steps 1-3; nothing erased or written). This agrees with the
   owner's earlier flashing with the tool. The "-V2" in its configuration block (1.3) is something else. The firmware branch
   is V02, model "DMR1702": not the L02 branch ("DM1702S", RT72) and not L05. V02 is the branch the tool was written
   on and for which its reads, SPI writes and updates are tested; the brick report (10.1) is L05 on an MD1706-V2
   bootloader. Whether a firmware update is safe depends on the bootloader, not on the running firmware, so read the
   bootloader string before any update.
3. Firmware version string and the memory map the radio reports (9.4). Owner's unit: done (V02.02.023; 9.4, 11.1).
4. HSE frequency and source; LSE present. **HSE closed for the owner's unit: an 8 MHz crystal** (crystal mode, not
   bypass; measured by the first RadioFoundry image, 14.4), most likely the "D089A" part. LSE still open: candidate
   "EAML" (3). The 29.4912 MHz oscillator belongs to the HR_C6000 (3).
5. SPI flash part (JEDEC ID) and its bus. Owner's unit: W25Q128JV (marking, 3). Its bus is ?: under RadioFoundry's
   image, JEDEC Read ID on every SPI1/2/3 pin set, with every free or held-high pin as chip select, read FF FF FF or 00
   (14.5), though the stock firmware reads the flash. Working hypothesis: the flash's supply is switched and off under
   the image (see 18). Cheapest check: the voltage on the flash's pin 8 (VCC) with the stock firmware running, then
   with RadioFoundry's image. **Bus closed by stock firmware V02.02.023 analysis (15.2):** bit-banged SPI, SCK PB3,
   MOSI PB5, MISO PB4, /CS PD7, mode 0; the flash is dead under the image because a boot-enabled rail is missing, not
   the bus.
6. Display controller, bus and panel orientation. **Closed for the owner's unit**: ST7735S on FSMC bank 1, 8-bit
   8080, CS NE1 PD7, RS A17 PD12, hardware reset PD13 active low (required), MADCTL 0xA0, RGB, no inversion, offsets
   0 (6).
7. HR_C6000 wiring: config SPI, voice port, I2S, interrupt lines, reset, power. **Partly closed by stock firmware
   V02.02.023 analysis (15.4):** the firmware's only unaddressed-chip bus is hardware I2C1 (PB6 SCL, PB7 SDA) to a
   slave at 7-bit 0x3D, most likely the HR_C6000 control port (medium-low); no config-SPI to it was seen. Voice/I2S,
   interrupts, reset and power still open. **Corrected by the receive-path analysis (15.11):** the HR_C6000 control
   port is a bit-banged SPI on PE2 (/CS), PE3 (SCK), PE4 (MOSI), PE5 (MISO), command 0x04 write / 0x84 read (high);
   PE6 is most likely its reset (medium-low); the I2C1 0x3D slave is something else. Voice/I2S and interrupts still
   open.
8. RF transceiver part and its bus; PA, band and LNA control lines; TX power control. Owner's unit: AT1846S
   (marking, 3) with a 26 MHz oscillator beside it; its bus (I2C or 3-wire) and address pin state are ?. **Bus closed
   by stock firmware V02.02.023 analysis (15.3):** bit-banged I2C, SCL PA8, SDA PC9, 7-bit address 0x2E, 16-bit
   registers; PE6 is the likely enable/reset. PA, band, LNA and TX-power control lines still open (not reached in the
   boot trace; 15.8). **Closed by the receive-path analysis (15.10):** receive path enables PA2 (UHF) / PA5 (VHF),
   both low at boot and in TX, which explains the weak receive under RadioFoundry; no AT1846S GPIO (0x1F) or per-band
   register switching besides spur-avoidance values of 0x05; TX lines PC4, PC5, PC6 (TX band) and the DAC1 (PA4)
   power-control ramp; PB1 is the squelch/carrier-detect input. PE6 is more likely the HR_C6000 reset (15.11).
9. Keypad matrix lines, side keys, PTT, channel knob (encoder or switch?), volume pot and power latch. Owner's unit:
   **keypad, SK1, SK2 and PTT closed** (14.5; every key confirmed by the owner): return lines D0-D5 and D7 on the FSMC
   data pins, strobes PA6, PD2 and PD3; SK1 and SK2 on strobe PD3 (D5, D7); PTT on PE12, active low. LED green PE0, red PE1.
   Still open: the volume knob (no ADC channel or PB10/PB11 response under the image; probably read on a rail the
   stock firmware enables, 7) and the orange top key (registered nothing, possibly misaligned). **Stock firmware
   V02.02.023 analysis (15.5):** the firmware's only ADC analog inputs are PA0, PA1, PA3 (ADC1), and PA4 is the DAC1
   output; so the volume pot, if ADC-read, is on channel 0, 1 or 3, read only once its reference rail is enabled.
   PA3 (ADC1_IN3) is the leading volume candidate (low-medium). **Volume closed (bench, 7; stock behavior 15.10):**
   PA0 with PE13 high; the stock firmware turns it into a step with hysteresis and writes AT1846S 0x44 in FM (HR_C6000
   0x37 in DMR). Speaker amplifier: PB9 power, PB8 mute (high = muted), PE15 high in FM (15.10).
10. Battery ADC channel and divider. Candidate: PA1 (ADC1 channel 1), 2.65 V at rest, about a third of a 7.4-8.4 V
    pack. Unconfirmed: needs a second reading at a different charge level (14.5). **Confirmed as an analog input by
    stock firmware V02.02.023 analysis (15.5):** PA1 = ADC1_IN1 is one of the three pins the firmware puts in analog
    mode; divider ~1:3 (medium), the exact scaling constant still needs the second charge reading.
11. GPS UART and power (DM-X / DM-1702B). Owner's unit has the GPS (ATGM336H-5N-31, 3). Unknown: which MCU USART and
    pins carry the module's TXD/RXD, whether the MCU can switch its VCC or drive its ON/OFF pin, and whether 1PPS
    reaches an MCU pin. The GPS feature stays not written until these are measured. **Stock firmware V02.02.023
    analysis (15.6):** the firmware brings up USART1 on PA9 (TX) / PA10 (RX) at 9600 8N1, which serves the K1 jack
    and/or the GPS; which connector it reaches is not decided from the binary. **Closed by the GPS pass (15.19):**
    USART1 (PA9 TX, PA10 RX, 9600 8N1, RXNE interrupt) serves only the GPS; PD9 high powers the module (the only pin
    the GPS code drives; no ON/OFF or reset pin); the firmware sends six "$PCAS" configuration sentences once at boot;
    no 1PPS input is used. Whether 1PPS is wired to the MCU at all is still open (bench).
12. Which sectors the bootloader erases on an update (10.2), whether it boots an image of any length, and the open
    transfer details of 10.2 (the 'M' reply bytes, the header length field, the file name).
13. What stock firmware does with a bad anti-cloning value in sector 1, and what the bootloader checks before jumping
    to the application (vector table, a checksum?). **Partly closed by stock firmware V02.02.023 analysis (15.9):** on
    a unique-ID / sector-1 mismatch the application steers into dead spin loops, i.e. it hangs rather than reporting an
    error. What the bootloader checks before the jump is still open.
14. Where the codec lives in each stock build (8.2). **Closed for V02.02.023 (15.16):** application image, code
    window 0x0806BED0, DM-1701-family entry offsets; other stock builds unchecked.
15. Calibration block layout (8.1). **Partly closed by stock firmware V02.02.023 analysis (15.14):** the TX power
    points (5 per band and power level), modulation, deviation, sub-audio deviation, AT1846S 0x11, battery-scale and
    squelch fields are located; other offsets are unknown.
16. Whether the radio has SWD pads and the read-out protection level.
17. What 0x0C9000 - 0x0FAFFF of the SPI flash holds (data in 35 of 50 sectors on the owner's V02 unit, outside every
    reported area; 11.1).
18. What PB6 and PB7 drive. **Closed by stock firmware V02.02.023 analysis (15.4): they are the STM32 hardware I2C1
    bus (PB6 SCL, PB7 SDA, AF4, open-drain), a master to one real I2C slave at 7-bit address 0x3D** (most likely the
    HR_C6000, medium-low; **15.11 corrects this: the HR_C6000 is on a PE2-PE5 bit-banged SPI, so the 0x3D slave is
    another device**). They are **not** a shift register; the walking-bit scan results below are an artifact of
    poking an I2C slave, and the "no I2C scans" caution is withdrawn. The shift-register hypothesis that follows is
    kept only as the superseded prior reasoning.
    **Superseded hypothesis (medium-low confidence): a serial-in shift register** (74HC595- or
    74HC164-class) clocked by PB6 with data on PB7, setting control lines such as rail enables, mute or RF switching.
    Evidence (firmware I2C at 100 kHz, 14.5): a scan "finds" five consecutive addresses 0x3D-0x41; reads of 0x3D return
    00, 02, 08, 20, 80, NACK, repeating, with or without a register byte, a single bit moving two places per
    transaction; writes don't read back; 0x3E and 0x40 NACK when read directly. No I2C chip behaves like that. The
    earlier "I2C device at 0x3D" readings, and their I/O-expander interpretation, are an artifact of clocking this
    register. If the stock firmware shifts an enable pattern in at boot, that would explain the dead SPI flash, volume
    pot and probably RF section under RadioFoundry's image (items 5, 9). Not seen in the photos: no legible 16-pin logic
    part; one unread square IC with leads on two sides in the compartment beside the SPI flash (set 2, IMG_4661) is the
    only candidate. Public datasheet facts that matter:
    - 74HC595: serial in (SER/DS), shift clock (SRCLK/SHCP), a separate storage latch (RCLK/STCP), output enable /OE
      (high = outputs high-impedance), shift-register clear /SRCLR (/MR, clears the shift stage only), serial out
      QH'. The outputs change only on an RCLK rising edge, so a third MCU pin (or a tie) is needed; until the first
      latch the storage register, and so the outputs, power up undefined unless /OE holds them off. With this part, the
      I2C traffic so far moved only the shift stage, not the outputs, unless RCLK is tied to a line that also toggled.
    - 74HC164: serial inputs A and B (ANDed), clock, /CLR; no latch, so the outputs follow every clock edge at once and
      power up undefined until /CLR or eight clocks. With this part, every I2C transfer on PB6/PB7 has already been
      toggling its outputs.
    **Caution:** until the part and its outputs are known, don't clock PB6/PB7 (no I2C scans): the outputs may drive
    supply, PA or antenna-switch enables. Next measurements: find the part (photo or continuity from PB6/PB7), its latch
    or /OE pin if a 595, and with a logic analyzer the pattern the stock firmware shifts in at power-on.

## 13. Confirming on the radio (read-only)

Nothing here writes to the radio. Do them in this order; stop at the first that answers the question.

1. **Open it and read the markings.** The back and chassis come off without lifting a shield over the logic side (FCC
   photos; TWRF reports no shield cans). Photograph the MCU (expect "STM32F405VGT6" or "STM32F407VGT6" and a date
   code), the second QFP (expect "HR_C6000"), the SPI flash (8-pin), the crystal(s) near the MCU and the RF IC, at a
   resolution that reads the text.
2. **USB descriptors.** With the radio on normally, and again in update mode (# held), list the full descriptors of
   0483:5780 (manufacturer, product and serial strings, bcdDevice, interface class, endpoint addresses and types,
   wMaxPacketSize). Reading descriptors sends nothing to the firmware. Status: normal mode done on the owner's unit
   (9.1). In update mode the unit stayed at 0483:5780; the other descriptor fields there were not compared (?).
3. **Firmware and memory map.** The tool's `versions` command (read only, 9.7) prints items 1, 3, 4, 5, 11 and the
   areas; the issue 5 reporter, whose radio later failed, could read these and the firmware safely. Remove the
   device ID from anything published. Status: done on the owner's unit (9.4). On a host where `usblp` is bound,
   detaching the kernel driver from interface 0 through libusb (no root needed once the device node is writable)
   is enough; the tool itself only fails with "Resource busy". The model string the radio returned in step 1 of 9.2
   wasn't printed by the tool; the session worked with the tool's frame handling, and the V02 firmware branch is the
   one the tool calls "DMR1702" (one-byte lengths, 40-byte chunks); RadioFoundry's identity query confirmed the model
   string "DMR1702". The radio restarts at the end of every session (9.2), so the next one needs it re-enumerated.
4. **Bootloader string.** The tool's `upgrade_check` in update mode runs only the handshake (10.2 steps 1-3) and prints
   the bootloader string; then switch the radio off. It refuses an MD1706-V2 bootloader before erasing anything.
   Status: done on the owner's unit ("MD1702-V1", 10.1).
5. **Firmware and config block readouts.** The tool's `readfw` and `readcfg` save the application and sector 1. Keep
   both private (never commit them, AGENTS.md rule 2). The application's first word is the stock initial stack
   pointer, the second the reset vector; sector 1 is needed to restore the radio's anti-cloning value. Status:
   sector 1 read on the owner's unit (1.3); the application not yet.
6. **SWD, if pads exist.** Connect under reset and read only: DBGMCU_IDCODE at 0xE0042000 (DEV_ID 0x413 = STM32F405/407/
   415/417; a clone may differ in REV_ID or the debug port IDCODE), the flash size register at 0x1FFF7A22 (0x0400 = 1 MB),
   the unique ID at 0x1FFF7A10 and the option bytes at 0x1FFFC000 (the RDP byte is at 0x1FFFC001: 0xAA none, 0xCC level 2, else level 1).
   Level 1 blocks flash reads by the debugger but should still let these registers be read (unverified); level 2
   disables SWD. **Never** run a mass erase or lower RDP: that
   erases sectors 0 and 1 (the bootloader and the anti-cloning value).
7. **ST's ROM bootloader** (BOOT0 high, if the pin is reachable) enumerates as 0483:DF11 and its alt 0 string names the
   flash layout (a 1 MB F4 reads "@Internal Flash /0x08000000/04*016Kg,01*064Kg,07*128Kg"); reading descriptors only.
   This needs a hardware change, so it comes last.

---

## 14. First boot: known facts and needed measurements

What a first RadioFoundry image needs to start and show that it runs. Confidence: **high** = datasheet or measured;
**medium** = public source or strong inference; **low** = guess; **none** = unknown. Nothing below comes from the
stock firmware's code: where only disassembly would tell, the item is listed as a measurement.

### 14.1 Facts

| Fact | Value | Source | Confidence |
|---|---|---|---|
| Image start, vector table | 0x08008000; set VTOR there yourself (whether the bootloader sets it is unknown) | Issue 7; 1.3 | high (start), none (bootloader's VTOR) |
| Initial SP accepted | the tool's checks want 0x2000xxxx or 0x2001xxxx and Thumb vectors 0x08xxxxxx (10.3); whether the bootloader itself checks is ? | MD1702-tools `DM1702_DFU.py` | medium |
| Clock state at the jump | ? (PLL on or off, the HSE in use, flash wait states). Not needed any more: the first image switches to HSI, then starts the HSE and PLL itself, and reached 168 MHz (14.4) | first image | none (bootloader's state) |
| HSE frequency | **8 MHz crystal** (crystal mode; measured 8,034,485 Hz against the HSI, rounded to 8 MHz; the 0.43% offset is the HSI's own tolerance). The PLL runs from it at SYSCLK 168 MHz with no fallback to the HSI. The part is most likely "D089A" (unmarked frequency; traces not followed) | first RadioFoundry image (build of commit 93d6589e), debug link board view, 14.4 (measured, owner's unit) | high (frequency, mode), medium (which part) |
| MCU orientation | pin-1 dot at the package's top-left in the upright photo (marking text rotated 90 degrees clockwise); with standard counterclockwise LQFP numbering, pins 1-25 run down the left edge. "D089A" sits beside that edge at about pins 14-20 (near PH0/PH1, pins 12/13, not exactly level); "EAML" further up, toward pins 3-9 (PC14/PC15 are 8/9). Consistent with HSE and LSE on that edge; traces not followed | owner's photo IMG_4654 | medium |
| HSE pins | PH0/OSC_IN pin 12, PH1/OSC_OUT pin 13 | DS | high |
| LSE pins, RTC | PC14 pin 8, PC15 pin 9; an "EAML" tuning-fork-shaped crystal near the MCU and a coin cell beside a "3V3" pad (likely VBAT backup) | DS; owner's photos | high (pins), medium (crystal, cell on VBAT) |
| Power switch | mechanical, in the volume knob; it **cuts the radio's whole supply**: turned off with USB attached the radio went dark at once, and the battery sense (PA1) read a steady 8.06 V to the last reading about 150 ms before (bench 2026-11-22). No power hold, no "switched off" reading | Manual; bench | high |
| Power hold (latch) | **No latch needed while USB is attached**: the first image drove no board pin and the radio stayed up (187 s, no reset). On battery alone, without USB power, it is not measured: USB's 5 V could be feeding the regulator. Until it is, an image should still leave GPIO ports it doesn't know as the bootloader left them | first RadioFoundry image (measured, owner's unit) | high (with USB), none (battery only) |
| USB | **OTG_FS on PA11/PA12 (pins 70/71)**: the first image enumerated there (as 1FC9:0094 "DM-1702", a CDC serial port), so the micro USB connector's D-/D+ reach PA11/PA12. VBUS sensing pin ? | first RadioFoundry image (measured, owner's unit) | high |
| SWD | PA13/SWDIO pin 72, PA14/SWCLK pin 76, NRST pin 14, BOOT0 pin 94. Test pads: none seen on the photographed face (only a "3V3" pad); the other face is ? | DS; owner's photos | high (pins), none (pads) |
| UART | the K1 accessory jack is a serial programming port served by a UART in the radio (Miklor); which USART and pins is ?. The GPS module (owner's unit: ATGM336H-5N-31, NMEA at 9600 baud 8N1 by default, 3) uses a UART too, which one is ? | Miklor; Issue 7; module manual | medium (exists), none (pins) |
| Watchable outputs | **backlight: PD8, active high** (measured, owner's unit, 14.5). **Top LED: green PE0, red PE1, both active high** (orange = both). The speaker's path: ? (and the speaker is desoldered on the owner's unit). A drive test of 32 free pins (each high, then low, 0.5 s) lit or moved nothing else. No flashlight on this model | Manual; GPIO probe (measured, owner's unit) | high |
| Display | 160 x 128 color, FPC "FPC-HIB018A010-A1" (Issue 7) or "-A2" (owner's unit). **ST7735S on FSMC bank 1, 8-bit 8080: D0-D7 PD14, PD15, PD0, PD1, PE7, PE8, PE9, PE10; NOE PD4, NWE PD5, NE1 PD7; RS = A17 PD12; backlight PD8, active high.** Hardware reset PD13, active low, required. MADCTL 0xA0 (landscape, 160 wide), RGB, no inversion, offsets 0 | display probe and display/keypad images, 6 (measured, owner's unit) | high |
| Keypad matrix | shares the display's FSMC data lines D0-D5 as return lines, strobed by PD2, PD3 and one more pin (14.5) | GPIO probe (measured, owner's unit) | high (return lines, PD2/PD3), medium (third strobe) |
| SPI flash, HR_C6000, AT1846S buses | parts known (W25Q128JV, HR_C6000, AT1846S; 3); the MCU pins of each bus are ? | owner's photos | high (parts), none (pins) |

### 14.2 Proving that the image runs, with the least knowledge

Done on the owner's unit with the first RadioFoundry image: USB enumeration on OTG_FS and the clock readings of 14.4.
The text below is how it was planned.

USB is the one interface whose pins the chip fixes (14.1). An image that leaves every unknown pin alone, starts the
HSE, measures its frequency against the HSI (a timer can capture HSE/RTC divider pulses) to pick PLL settings for
48 MHz, and then enumerates on OTG_FS (or, failing that, OTG_HS on PB14/PB15) shows it runs without any board wiring.
If the HSE won't start, the image can still enumerate from the HSI, but the 1% HSI is outside USB's tolerance and may
fail; treat that as a fallback. A blinking LED or backlight needs the pin measurements below first.

### 14.3 Measurements needed from the owner

All with the stock firmware running or the radio off; nothing writes to the radio.

| # | What | How |
|---|---|---|
| M1 | MCU and crystal markings | partly done (owner's photos, 3; "D089A" has no further marking; pin 1 found, 14.1). Still needed: a continuity check from "D089A" to pins 12/13 and from "EAML" to pins 8/9, the "EAML" part close up, the other face of the main board, and under any removable shield (AT1846S, SPI flash, SWD pads) |
| M2 | HSE frequency | **done**: 8 MHz crystal, measured by firmware (14.4) |
| M3 | Power hold | partly done: no latch needed with USB attached (14.1). Still needed: the same first image on battery only (USB unplugged, the radio's LED or display giving the sign of life once those pins are known), or with a meter: radio off, battery in, check with a meter whether the knob switch connects the battery directly to the 3.3 V regulator's input. Then, radio on, measure whether removing the switch's path (knob off) leaves the regulator fed; if it does, find the MCU pin driving that path (continuity to an MCU pin) |
| M4 | LED and backlight pins | **done**: backlight PD8, LED green PE0 and red PE1, all active high |
| M5 | SWD | look for test pads near the MCU; otherwise, continuity from pins 72, 76 and 14 to any pad. Report RDP after a read-only connection (13 step 6) |
| M6 | Display | **done** (6): controller, bus, reset PD13, orientation and colors |
| M7 | Keypad and side keys | **done** (14.5; every key confirmed by the owner). The orange top key is PB10, active low, outside the matrix (bench 2026-11-22, below) |
| M8 | K1 jack UART | continuity from the jack's data contacts to MCU pins |
| M9 | USB core | **done**: OTG_FS, PA11/PA12 (14.1) |
| M10 | SPI flash, HR_C6000, AT1846S | parts identified (3). Still needed: continuity from the W25Q128JV's pins 1 (/CS), 6 (CLK), 5 (DI) and 2 (DO) and from the two chips' bus pins to MCU pins (lower priority). The flash and AT1846S sit on the face away from the MCU, so the nets cross through vias |
| M11 | GPS wiring | continuity from module pins 2 (TXD), 3 (RXD), 4 (1PPS), 5 (ON/OFF) and 8 (VCC, through any switch transistor) to MCU pins; with the stock firmware, whether VCC drops when GPS is turned off in the menu (lower priority; the GPS feature stays not written until done) |

M1-M4 and M9 are enough for a first image that keeps power, starts the right clocks and proves itself over USB or an
LED. Record each result here, marked "(measured, owner's unit)".

### 14.4 Debug link board view

The board view (`board` in [debuglink.md](debuglink.md), the view key list) sends these keys, each as `board.<key>`.
The clock keys are the STM32F4 platform's ([stm32f4-startup.md](stm32f4-startup.md) 4); this board adds none of its own
yet.

| Key | Meaning | Owner's unit, first image (build of commit 93d6589e, through MD1702-V1) |
|---|---|---|
| `board.name` | the board's name | "DM-1702" |
| `board.clock` | the clock that started: `pll_crystal`, `pll_bypass`, `pll_hsi` (no usable HSE) or `hsi` (the PLL didn't lock) | `pll_crystal` |
| `board.hse_hz` | the HSE the PLL runs from, whole MHz in Hz; 0 when none | 8000000 |
| `board.hse_measured_hz` | the HSE as measured against the HSI, in Hz; 0 when none started | 8034485 |
| `board.hse_mode` | `crystal`, `bypass` or `none` | `crystal` |
| `board.hse_fallback` | 1 when the PLL had to run from the HSI | 0 |
| `board.sysclk_hz` | SYSCLK in Hz | 168000000 |

Uptime at the reading: 187,453 ms with no reset, USB attached (measured, owner's unit).

The display probe image (the second one; `platform/stm32f4/fsmc_lcd_probe`) adds its keys before the clock keys, each
as `board.lcd.<key>`. The probe reads the ST7735-family ID registers over FSMC bank 1 with each RS candidate (A16 PD11,
A17 PD12, A18 PD13) and each enable candidate (PE3, PE4, PE5) held low, then high; first cold, then after a software
reset and sleep out.

| Key | Meaning |
|---|---|
| `board.lcd.static` | D0-D7 read as GPIO inputs with pull-ups and no bus cycle (hex), then for each RS candidate `name:low/high`: the same with that pin driven low, then high |
| `board.lcd.none` | the ID read with no address line as RS and no enable pin driven: one hex byte when every byte read the same, otherwise `r<n>`, a full result printed below |
| `board.lcd.pe3l`, `board.lcd.pe3h` (and pe4, pe5) | with that enable pin held low (`l`) or high (`h`): for each RS candidate `name:cold>woken`, each a uniform byte or `r<n>` |
| `board.lcd.r<n>` | a distinct non-uniform result, all its ID bytes in hex (up to six) |
| `board.lcd.rmore` | 1 when there were more distinct results than printed |
| `board.lcd.pass` | first probe version only, no longer reported: `cold` (reads only) or `wake` (the reset and sleep-out pass ran because every read was 0xFF). The current probe's per-combination `cold>woken` results replace it |

Owner's unit: the answers came only through NE1 with RS on A17, and were the same with PE3-PE5 low or high (6).

The display init adds:

| Key | Meaning |
|---|---|
| `board.lcd.wait_ms` | `<ms>,tries=<n>`: time from the start of the display init until RDDID answered, and the number of tries |
| `board.lcd.ids` | RDDID as read on each try, up to 8 |

CHIP_REG numbering (debuglink.md 3.24): the bench I2C bus on PB6 (SCL) and PB7 (SDA), open drain, 100 kHz, driven by
the firmware.

| Field | Meaning |
|---|---|
| page | the 7-bit I2C address |
| chip 0 | 8-bit registers. reg 0xFF is the bare byte for a part with no register pointer: a read is address+R and one byte, a write is address+W and that byte. Any other reg: a read writes reg, then a repeated START and reads 1 byte; a write sends reg and the value |
| chip 1 | 16-bit registers, high byte first: a read writes reg, then reads 2 bytes; a write sends reg, high, low (the AT1846S's format) |

The keypad adds one key:

| Key | Meaning |
|---|---|
| `board.keypad` | `<idle>,<pa6>,<pd2>,<pd3>`: raw reads of the return lines with no strobe low, then with each strobe low in turn; a closed key reads as 1, bit n = Dn (14.5) |

### 14.5 Pin probe results (owner's unit)

Taken 2026-11-19/20 with the first RadioFoundry image running (it drives only USB and doesn't reset GPIO), through the
debug link with `tools/stm32_gpio_probe.py`: weak pulls only, except that the strobe search drove free pins low for
0.15 s at a time. All rows are measured on the owner's unit.

State the bootloader leaves (seen because the image keeps it):

| Pins | State |
|---|---|
| PD14, PD15, PD0, PD1, PE7, PE8, PE9, PE10 (FSMC D0-D7) | input with pull-up |
| PD2, PD3 | input with pull-up |
| PA6, PE0 | output low |
| all others | reset state |

Pins held by something outside the MCU (neither weak pull changes them):

| Level | Pins |
|---|---|
| held high | PA0, PB6, PB7, PB10, PC0, PC1, PC2, PC3, PE2, PE6 |
| held low | PA9, PA10, PB2, PC10, PC12, PC13, PE1 |

Outputs:

| Function | Pin | Polarity | Confidence |
|---|---|---|---|
| LCD and keypad backlight | PD8 | active high | high (owner saw it) |
| LCD bus (ST7735S, 8080) | D0-D7 PD14, PD15, PD0, PD1, PE7, PE8, PE9, PE10; NOE PD4; NWE PD5; NE1 PD7; RS A17 PD12 | CS, RD, WR active low (FSMC) | high (display probe, 6) |
| LED green | PE0 | active high (bootloader leaves it output low: off) | high (owner saw it) |
| LED red | PE1 | active high; reads held low at rest, probably a driver's base resistor | high (owner saw it) |
| LCD hardware reset | PD13 | active low; floats until driven, so a low-high pulse before init is required | high |
| PD11 | free | follows either weak pull; no effect on the panel; role ? | high (free), none (role) |
| No effect on the LCD | PE3, PE4, PE5 | held low or high | high |

Keypad (return lines read with pull-ups, a pressed key reads low):

| Strobe (driven low) | D0 PD14 | D1 PD15 | D2 PD0 | D3 PD1 | D4 PE7 | D5 PE8 | D7 PE10 |
|---|---|---|---|---|---|---|---|
| PA6 | 1 | 4 | 7 | \* (lock) | up | MENU | ? |
| PD2 | 2 | 5 | 8 | 0 | down | BACK (EXIT) | ? |
| PD3 | 3 | 6 | 9 | # | empty | SK1 (upper arrow below PTT) | SK2 (lower arrow below PTT) |

Every named key was confirmed working by the owner with the display/keypad image (5, 6, 8, 9 and 0, first inferred
from the layout, included); "?" cells weren't checked. Confidence: high.

The strobe the bootloader leaves low is PA6: over three rounds with key 1 held, releasing PA6 (output low to input
with pull-up) made D0 read released, and releasing PE0 left it pressed. PE0 is not a strobe; it is the LED's
green (active high), which the bootloader leaves output low, so off. RadioFoundry drives PA6 like PD2 and PD3: an input with
pull-up between scans, low only during its own column's scan, so no strobe is low while the LCD drives the data lines.

Other inputs:

| Input | Pins | Notes | Confidence |
|---|---|---|---|
| Volume knob | PA0, PE13 enable | PA0 (ADC1_IN0) follows the knob, about 32-1665 mV, only with PE13 high; PE13 low leaves PA0 at 3.3 V. Earlier "no channel moves" was with PE13 low | high |
| PTT | PE12 | active low, idle high (pulled up outside the MCU or idle-high source); reads 1 -> 0 while PTT is held (owner, guided key tool). This also explains the earlier watch run (PE12 low for 1.5 s) and the strobe run made with PTT held | high |
| Orange top key (emergency key in the stock firmware) | **PB10**, active low, an external pull-up (reads high with either internal pull) | bench 2026-11-22 under RadioFoundry: no keypad line moved (228 reads, five presses); a watch of every GPIO input showed PB10 low for as long as the key was held (1.6-2.1 s holds), nothing else but PB11, which dipped for about 0.35 s at most presses and stays unexplained | `PIN_KEY_TOP`, `input_dm1702.c` |
| PE11 | none | floating: it follows either weak pull, so its drift in a watch run was not a key | high |
| SK1, SK2 | keypad matrix, strobe PD3: SK1 on D5 (PE8), SK2 on D7 (PE10) | the two arrow keys under PTT, upper and lower | high |

ADC survey at rest (ADC1 channels 0-15, each pin put in analog mode for its read; a pin in input mode reads about
0.03 V on every channel, so analog mode is required). VREFINT read 1482, so VDDA is about 3.34 V.

| Pin (channel) | Volts | Notes |
|---|---|---|
| PA0 (0) | 3.30 | held high (also in the pull test) |
| PA1 (1) | 2.65 | battery divider candidate, about 1:3 (unconfirmed) |
| PA2 (2), PA3 (3) | 0 | |
| PA4 (4) | 0.24 | |
| PA5 (5) | 0 | |
| PA6 (6) | not read | keypad strobe |
| PA7 (7) | 1.85 | drifted slightly during the volume sweep |
| PB0 (8) | 0.90 | drifted slightly during the volume sweep |
| PB1 (9) | 0.78 | |
| PC0-PC3 (10-13) | 3.30 | held high (also in the pull test) |
| PC4 (14), PC5 (15) | 0 | |

PB6 / PB7 (measured, owner's unit). Both lines are held high by external pull-ups. **These results are an artifact**:
the lines most likely clock a shift register, not an I2C device (12 item 18).

| Run | Result |
|---|---|
| Host bit-banged I2C (each edge milliseconds apart over USB) | one "ack" at 0x3D; reads cycling 00 00, 02 02, 08 08, 3F FF; an expander experiment whose readbacks didn't match its writes and that NACKed from bit 3 on. Unreliable |
| Firmware I2C, 100 kHz (CHIP_REG, 14.4) | "acks" at 0x3D, 0x3E, 0x3F, 0x40, 0x41; reads of 0x3D: 00, 02, 08, 20, 80, NACK, repeating, register byte or not; writes don't read back; 0x3E and 0x40 NACK when read directly |

SPI flash search under the image (measured, owner's unit): JEDEC Read ID (0x9F), mode 0, bit-banged on PB3/PB4/PB5,
PA5/PB4/PA7, PA5/PB4/PB5, PB3/PB4/PA7, PB13/PB14/PB15, PB10/PC2/PC3, PB13/PC2/PC3 and PC10/PC11/PC12, with chip select
on every free pin and on the held-high pins (PA0, PB6, PB7, PC0-PC3, PE2, PE6, PB10): every read FF FF FF or 00. The
stock firmware reads the same flash (the 16 MB readout), so either its supply or a select is switched, or its bus uses
pins outside these sets (12 item 5).


---

## 15. Stock firmware behavior (V02.02.023)

From a static + emulated analysis of the owner's private readout of the stock application
(firmware V02.02.023, loaded at 0x08008000). Source for every row: "stock firmware V02.02.023 analysis". The firmware's
own GPIO, bus and peripheral register writes were observed directly; roles are inferred from the pins and the register
values addressed. Confidence per fact: **high** = seen directly as the firmware's register writes or decoded cleanly
against a known chip; **medium** = inferred from use; **low** = weak inference. No unit-unique value (serial, device ID,
anti-cloning checksum) is recorded here.

This section settles several open items in section 12 (5, 8, 9, 10, 11, 13, 18) and the UART and power lines in 14.1;
each is cross-referenced below.

### 15.1 Boot GPIO configuration (pin table)

Order of bring-up: the firmware first switches SYSCLK to the 8 MHz HSE / PLL at 168 MHz (matching 14.4), enables the
GPIO port clocks, then configures the pins below roughly in port order, then the FSMC, the bit-banged buses, the DAC,
USART1, the ADC and finally (late, after the RF bring-up) hardware I2C1. Unless noted, outputs are push-pull with the
internal pull-up also enabled, at medium/high speed. **"Driven high at boot"** marks the pins the stock firmware sets
high early and keeps high; these are the rail / enable / chip-select lines that RadioFoundry's first image leaves
floating, and are the reason the SPI flash, the volume reading and the RF section are dead under that image (12 items
5, 9). Confidence high for mode/pull/level (seen as the firmware's own writes), and as noted for role.

| Pin | Stock config | Boot level | Role (confidence) |
|---|---|---|---|
| PA0 | analog | - | ADC1_IN0 (high); survey 3.30 V, held high |
| PA1 | analog | - | ADC1_IN1; battery sense, ~1:3 divider (medium; 15.5) |
| PA2 | output | low | unknown enable/control (low) |
| PA3 | analog | - | ADC1_IN3 (high); survey 0 V |
| PA4 | analog | - | **DAC1_OUT1**, analog audio out: the firmware enables DAC channel 1 and writes it (high) |
| PA5 | output | low | unknown enable/control (low) |
| PA6 | (left as bootloader set it: output, used as a keypad strobe) | low | keypad column strobe (high; see 7, 14.5) |
| PA7 | output | **driven high** | rail/enable candidate (medium that it is driven high; role low) |
| PA8 | output | high (idle) | **AT1846S bit-banged I2C SCL** (high; 15.3) |
| PA9 | AF7 | - | **USART1_TX** (high; 15.6) |
| PA10 | AF7 | - | **USART1_RX** (high; 15.6) |
| PA11 | output low early, later OTG_FS | low | USB D- (high; reconfigured to the USB core after boot) |
| PA12 | output low early, later OTG_FS | low | USB D+ (high) |
| PB0 | AF2 (TIM3_CH3) | PWM | timer PWM output, likely a brightness or bias drive (medium) |
| PB1 | input, pull-up | - | input (medium); survey 0.78 V |
| PB3 | output | toggles | **SPI-flash SCK** (bit-banged) (high; 15.2) |
| PB4 | input, pull-up | - | **SPI-flash MISO** (high; 15.2) |
| PB5 | output | toggles | **SPI-flash MOSI** (bit-banged) (high; 15.2) |
| PB6 | AF4, open-drain | - | **I2C1 SCL** (configured late) (high; 15.4) |
| PB7 | AF4, open-drain | - | **I2C1 SDA** (high; 15.4) |
| PB8 | output | **driven high** | rail/enable candidate (medium driven high; role low) |
| PB9 | output | low | unknown (low) |
| PC0, PC1, PC2 | input, pull-up (configured late) | - | inputs (medium); survey held high |
| PC4 | output | (unchanged) | unknown enable (low) |
| PC5 | output | low | unknown (low) |
| PC6 | output | (unchanged) | unknown enable (low) |
| PC9 | output | high (idle) | **AT1846S bit-banged I2C SDA** (high; 15.3) |
| PC13 | output | low | unknown (low) |
| PD0, PD1 | AF12 | - | FSMC D2, D3 (high; matches 6) |
| PD4 | AF12 | - | FSMC NOE / RD (high) |
| PD5 | AF12 | - | FSMC NWE / WR (high) |
| PD6 | output | pulsed | **LCD chip-select / per-access strobe**: pulsed once per LCD byte (high that it is pulsed; see 15.7 caveat) |
| PD7 | output | framing | **SPI-flash chip-select (/CS)**, active low (high; 15.2, 15.7) |
| PD8 | output | low then high | LCD/keypad backlight, set high once the UI starts (high; matches 7) |
| PD9 | output | low | unknown (low) |
| PD12 | AF12 | - | FSMC A17 = LCD RS/DC (high; matches 6) |
| PD13 | output | low, then low-high pulse | LCD hardware reset, active low (high; matches 6) |
| PD14, PD15 | AF12 | - | FSMC D0, D1 (high) |
| PE0 | output | low | green LED, active high (high; matches 7) |
| PE1 | output | low | red LED, active high (high; matches 7) |
| PE2 | output | **driven high** | rail/enable candidate (medium); also reads held-high under the RF image |
| PE3 | output | **driven high** | rail/enable candidate (medium) |
| PE4 | output | low | unknown (low) |
| PE5 | input, pull-up | - | input (medium) |
| PE6 | output | high, then **driven low just before AT1846S init** | AT1846S enable/reset candidate (medium; 15.3) |
| PE7, PE8, PE9, PE10 | AF12 | - | FSMC D4, D5, D6, D7 (high; matches 6) |
| PE11 | input, pull-up | - | input, floats (high; matches 14.5) |
| PE12 | input, pull-up | - | PTT, active low (high; matches 7, 14.5) |
| PE13 | output | **driven high** | rail/enable or power-hold candidate (medium driven high; role low) |
| PE15 | output | low | unknown (low) |

Pins not in this list are left in their reset/bootloader state by the stock firmware during early boot.

### 15.2 SPI flash (W25Q128JV) — closes 12 item 5

The stock firmware reads and writes the flash over a **software (bit-banged) SPI bus**, not an STM32 SPI peripheral
(no SPI1/2/3 register traffic appears):

- **SCK = PB3, MOSI = PB5, MISO = PB4, chip-select /CS = PD7** (active low). Confidence high: the byte stream decodes
  cleanly against the owner's 16 MB flash readout with this mapping.
- **SPI mode 0** (clock idle low, data sampled on the rising edge). MSB first, 3-byte addresses. Confidence high.
- Commands seen at boot: Read Data (0x03) with a 3-byte address for large sequential reads; Write Enable (0x06),
  Sector Erase (0x20) and Page Program (0x02) during a codeplug write; Read Status Register-1 (0x05) polled for the
  busy bit between writes. Standard W25Q128JV command set.
- **Why the flash is dead under RadioFoundry's image:** the flash answers the stock firmware, so the bus pins are
  right; the difference is that the stock firmware drives several enable/rail lines high at boot (15.1) that the
  RadioFoundry image leaves floating. At least one of those (a switched VCC or a hold line to the flash) must be
  asserted before the flash powers up. No dedicated "flash power" write was isolated to a single pin; the candidates
  are the boot-driven-high outputs PA7, PB8, PE2, PE3, PE13 (and the externally-held PE2/PE6). Confidence: high that
  the bus pins are PB3/PB5/PB4/PD7 mode 0; medium that a boot-enabled rail (not the bus) is what RadioFoundry is
  missing; low on which single pin is that rail.

### 15.3 AT1846S (RF transceiver) — closes 12 item 8

- **Control bus: software (bit-banged) I2C.** **SCL = PA8, SDA = PC9**, both push-pull GPIOs idling high, clocked by
  the firmware (no I2C peripheral). Confidence high (clean I2C decode, canonical AT1846S init).
- **7-bit device address 0x2E** (write byte 0x5C, read byte 0x5D). Confidence high. This answers the AT1846S address
  question: it is addressed on a GPIO-banged I2C bus at 0x2E, not on the hardware I2C1 that PB6/PB7 carry.
- **Register format: 16-bit, high byte first** (address byte, register byte, data-high, data-low), the AT1846S
  convention. Confidence high.
- **Power-up order:** the firmware writes register 0x30 twice first (the soft-reset / chip-enable register), then runs
  the standard AT1846S bring-up over registers 0x04, 0x0A, 0x13, 0x1F, 0x31, 0x33, 0x34, 0x41, 0x44, 0x47, 0x4F,
  0x53-0x58, 0x5A, 0x63, 0x67-0x7A, 0x7F, then the band/mode block (0x05-0x17) and a final 0x30/0x1F. Register
  **0x30 = 0x0001** is the first value written. Confidence high for the register order; the exact values are the
  standard AT1846S init table.
- **PE6** is driven high at boot and then taken **low immediately before** the AT1846S I2C init begins; it is the most
  likely AT1846S enable or reset line (medium confidence; role inferred from timing). No other reset pulse precedes
  the bus.
- RX/TX switching, PA key and antenna-switch control were **not** reached in the emulated boot window (they key only on
  PTT / channel activity, which did not occur); see 15.8. The AT1846S's own TX/RX is set through its registers over
  this same bus.

### 15.4 PB6 / PB7 — hardware I2C1, not a shift register — closes 12 item 18

**PB6 and PB7 are the STM32 hardware I2C1 bus** (alternate function AF4, open-drain, external pull-ups; **PB6 = SCL,
PB7 = SDA**). The firmware configures the I2C1 peripheral and runs it as a master. This **refutes the shift-register
hypothesis** (12 item 18): the walking-bit "00, 02, 08, 20, 80, NACK" pattern the bench saw was an artifact of poking
a real I2C slave with an ad-hoc scan, not a 74xx shift register. **Do not treat PB6/PB7 as a shift-register clock/data
pair, and the earlier caution about clocking enable patterns into them does not apply** — they are an I2C bus.

- **One slave at 7-bit address 0x3D** is addressed (write byte 0x7A, read byte 0x7B). Confidence high that a single
  real I2C slave sits at 0x3D. The bench's extra "acks" at 0x3E-0x41 were scan artifacts.
- Protocol: a register-pointer byte then multi-byte blocks. Observed: block writes to register 0x30 and register 0x40
  (16-plus data bytes each) and block reads of registers 0x73, 0x74, 0x75, 0x76 (8 bytes each). The access happens
  after the RF bring-up and alongside the firmware's unique-ID / anti-cloning code.
- **Device identity: most likely the HR_C6000** DMR baseband. It is the only major chip on the board (section 3) not
  otherwise addressed in the boot trace, the I2C1 bus is clearly aimed at a DMR-side chip, and no SPI traffic to the
  HR_C6000 appears. Confidence: high that it is hardware I2C1 to a 0x3D slave; **medium-low that the slave is the
  HR_C6000** — the identity is not proven from the binary and should be confirmed on the board (continuity from PB6/PB7
  to the HR_C6000, or the slave's response). This leaves 12 item 7 (HR_C6000 wiring) partly answered: its control port
  is the PB6/PB7 I2C1 bus at 0x3D (medium-low), with no config-SPI seen.

### 15.5 Volume knob and battery — bears on 12 items 9 and 10

- The firmware puts **exactly three pins in ADC analog mode: PA0 (ADC1_IN0), PA1 (ADC1_IN1), PA3 (ADC1_IN3)**, and
  uses **ADC1** (single conversions, software start). **PA4 is NOT an ADC input — it is the DAC1 output** (15.1).
  Confidence high (seen as the firmware's own analog-mode and DAC writes).
- **Battery: PA1 = ADC1_IN1.** This matches the §12 item 10 candidate and the survey (2.65 V at rest, about a third of
  a 7.4-8.4 V pack, i.e. a roughly 1:3 resistor divider). The exact scaling constant was not reachable in the emulated
  boot (the conversion routine runs on a periodic task that did not fire in the window); so the **divider is ~1:3
  (medium)** but the precise multiply/shift the firmware applies to the raw count is **still open**. Measure a second
  charge level on the radio to fix it (14.3 M-series already notes this).
- **Volume knob: still open.** No ADC conversion for the volume was reached in the boot window, and the firmware never
  drove an encoder. Given the analog-input set, if the pot is read by the ADC it is on **channel 0, 1 or 3** (PA0/PA1/
  PA3), read only after the boot-enabled rail (15.2) powers its reference end — which is why it reads dead under the
  RadioFoundry image. PA0 reads a steady 3.30 V and PA1 is the battery, so **PA3 (ADC1_IN3) is the leading volume
  candidate** (low-medium). Confirm by sweeping the knob with the rail enabled.

### 15.6 UART — closes the 14.1 UART line, bears on 12 item 11

**USART1 on PA9 (TX) / PA10 (RX), 9600 baud, 8N1** (AF7). The baud divider the firmware writes (BRR) gives 9600 against
the 84 MHz APB2 clock. Confidence high. This is the serial port behind the K1 accessory jack and/or the GPS module
(both default to 9600 8N1); which connector it reaches is not decided from the binary — trace it on the board. No
second USART/UART was brought up in the boot window.

### 15.7 Display chip-select — caveat against section 6

The stock firmware uses the FSMC (bank 1) for the panel with the data and control pins exactly as in section 6
(D0-D7, NOE, NWE, A17 = RS all as listed), **but it does not use an FSMC NEx as the panel chip-select**: it pulses
**PD6 as a GPIO chip-select/strobe once per LCD access** and keeps **PD7 for the SPI-flash /CS** (15.2). RadioFoundry's
display probe (6) drove the panel through FSMC NE1 on PD7 and the panel answered. These two facts conflict over what
PD7 does: stock = flash /CS, RadioFoundry probe = LCD NE1. **The implementer must re-check PD6 vs PD7** before relying
on PD7 as the LCD chip-select, because driving PD7 as FSMC NE1 while the flash also uses PD7 as /CS would collide on
the bus. Getting this wrong is a display/flash-contention bug, not a hazard. Confidence: high that the stock firmware
drives PD6 per LCD access and PD7 as the flash /CS.

### 15.8 Power, PA-key and TX safety — bears on 12 item 7 and hazards

- **Power / rail enables:** the stock firmware drives **PA7, PB8, PE2, PE3 and PE13 high at boot** and keeps them high
  (15.1). One or more are rail enables (the flash, the RF section and the pot reference all depend on them). No single
  pin was proven to be a master power-hold latch; **PE13 and PA7 (set high earliest and never cleared) are the
  power-hold candidates** (low confidence). An image that wants the flash, RF or volume to work must reproduce these
  boot-high outputs; an image that wants to stay safe should leave unknown pins as the bootloader left them (as 14.1
  already says).
- **PA key / TX enable: not reached in the boot trace.** The firmware did not key the PA during the emulated power-up
  (no PTT, no channel activity), so the specific PA-enable / TX-enable / RX-TX-switch pins were **not** identified from
  this analysis. They are set either through AT1846S registers over the PA8/PC9 bus (15.3) or on one of the
  unidentified boot outputs (PA2, PA5, PC4, PC5, PC6, PD9, PE4, PE15). **Hazard note for the implementer:** because the
  TX/PA control pins are not yet known, several unidentified push-pull outputs could key the PA or switch the antenna
  if driven to the wrong level. Until these are traced on the board, do not drive the unidentified outputs
  (PA2, PA5, PA7, PB8, PC4-PC6, PD9, PE2-PE4, PE13, PE15) blindly, and never with an antenna-less PA powered.

### 15.9 Anti-cloning enforcement — partly closes 12 item 13

The stock firmware computes a value from the MCU's 96-bit unique ID and compares it against the configuration block in
internal-flash sector 1 (section 1.3). On a **match** the check returns and boot continues; on a **mismatch** the
firmware steers execution, via a small value derived from the unique ID, into one of several **dead spin loops**
(tight "branch-to-self" traps) — i.e. a mismatched or missing sector-1 anti-cloning value **hangs the radio** rather
than printing an error. Confidence high that the traps exist and are reached on a unique-ID / sector-1 mismatch. This
is why sector 1 must never be erased or rewritten (1.3), and it is a concrete answer to part of 12 item 13: bad
anti-cloning value => hang. What the bootloader checks before jumping to the application is still open.

### 15.10 Receive path, audio and TX switching — bears on 12 items 7, 8, 9 and the 15.8 hazards

Static analysis of the code the stock firmware runs on a channel load, on RX and TX start and end, on squelch open and
close, and on a volume change (not only the boot path). "Seen" below means the firmware's own GPIO or chip-register
writes were read directly; roles are inferred from when the writes happen. This section supersedes the parts of 15.3,
15.5 and 15.8 it contradicts, as noted.

**Receive front end (GPIO).** The stock firmware selects the receive path with two MCU pins, one per band, and drives
neither at boot (both low, 15.1). They are set only when a receive frequency is tuned:

| Pin | Level in receive | When | Role | Confidence |
|---|---|---|---|---|
| PA2 | high on UHF, low on VHF | every RX start, just after the AT1846S is tuned to the RX frequency | UHF receive path enable (front end / LNA supply or band filter select) | high (writes), medium (role) |
| PA5 | high on VHF, low on UHF | same | VHF receive path enable | high (writes), medium (role) |
| PA2 and PA5 | both low | at the start of every transmit, and at boot | receive path off | high |

"UHF" is a flag the firmware sets when the receive frequency lies inside the codeplug's UHF band limits (or, in one
code path, when it is 200 MHz or higher); "VHF" otherwise. **RadioFoundry's weak receive (12 item 8, bench: about
40-50 dB low on UHF, almost nothing on VHF) matches both pins being left low**: drive PA2 high for 400-480 MHz or PA5
high for 136-174 MHz (and the other low) after tuning. Confidence high that the stock firmware does this, medium that
it closes the sensitivity gap. Both pins are receive-only and were never seen high during transmit; they are not a TX
hazard.

**AT1846S on a frequency change.** Beyond 0x29/0x2A (frequency) and 0x30, a receive tune writes (seen, high):

- **0x05** = 0x8763 normally. Within about 0.3 MHz windows near 136.5, 159.2 and 409.5, 455.0 MHz, and at a few exact
  UHF frequencies, the firmware writes 0x8543 instead, and near 147.8, 170.6 and 432.2 MHz (and other exact UHF
  frequencies) 0x8643. These are spur-avoidance values for specific frequencies, **not a VHF/UHF band switch**: both
  bands use 0x8763 elsewhere. RadioFoundry can write 0x8763 always and lose only those spur fixes (medium).
- **0x11** = 0x3C17 with a 5-bit calibration value placed in bits 9-5 (separate values for RX and TX, read from the
  calibration data; the firmware substitutes 9 if the stored value is 32 or more). A per-radio calibration, not a
  per-band constant (high for the formula; the stored value is per unit and isn't recorded here).
- **0x30** is rebuilt from a base of **0x4006** (DMR, and FM 12.5 kHz) or **0x7006** (FM 25 kHz): RX DMR = base +
  0x0020 (0x4026); RX FM = base + 0x00A0 (0x40A6 / 0x70A6), i.e. receive on with bit 7 set; TX = base + 0x0040 with
  bit 7 clear. Bit 7 behaves as the AT1846S audio mute: set at the RX tune, **cleared when the squelch opens, set
  again when it closes** (high for the bit pattern, medium for the name).
- FM receive also writes **0x44** (RX volume, below), **0x58** = 0x8401 when the channel has a CTCSS/DCS tone, 0x8400
  when not (DMR uses 0xBCFD), **0x3A** with bit 5 set, and the squelch thresholds **0x49** = (open << 7) | (open - 1),
  i.e. the close threshold one step below the open threshold, the level coming from the squelch setting.
- FM mode (entered once on a mode change) writes 0x44 (volume), 0x33 = 0x44A5, 0x58 as above, and clears bit 0 of 0x40;
  DMR mode writes 0x44 = 0x0AF9, 0x33 = 0x45F5, 0x58 = 0xBCFD, 0x40 = 0x0031. Bandwidth changes write the usual wide /
  narrow blocks over 0x11, 0x12, 0x15, 0x32, 0x34, 0x3A, 0x3C, 0x3F, 0x48, 0x60, 0x62, 0x65, 0x66.
- **0x1F (AT1846S GPIO control)** is written only during init: 0x0001 early, then **0x1001** at the end of the init,
  and never again. With the datasheet's two bits per GPIO, 0x1001 puts GPIO6 and GPIO0 in their function mode and
  forces no pin high or low. So **the AT1846S GPIO pins are not used as band or T/R switches** on this radio (high
  that 0x1F is never written on a tune; medium for the bit reading). There are **no other per-band AT1846S register
  values**: VHF and UHF differ only in the MCU pins above (high).

**Squelch detect.** The firmware polls **PB1** (input with pull-up) as a carrier-detect line: high = signal above the
AT1846S squelch threshold, debounced over about four polls, then (when a tone is set) checked against the AT1846S
tone-compare flags in register 0x1C. PB1 is most likely the AT1846S squelch output enabled by 0x1F = 0x1001 (high that
PB1 is polled this way, medium for its source). RadioFoundry can use PB1 for squelch, or read the AT1846S status
registers instead.

**Speaker amplifier and audio switching:**

| Pin | Stock use | Confidence |
|---|---|---|
| PB9 | amplifier power: high to turn the speaker path on | high (writes), medium (role) |
| PB8 | amplifier mute: high = muted. Configured as output and **set high (muted) at boot**. Unmute sequence: PB9 high, wait 20 ms, PB8 low. Mute sequence: PB8 high, wait 10 ms, PB9 low | high (sequence), medium (role) |
| PE15 | **high on an FM channel, low on a DMR channel**, set on every channel load (the factory menu also sets it high in FM). Most likely an analog switch that routes the FM audio (or the FM/DMR baseband) | high (writes), medium-low (role) |

The bench's "PB8 high" test therefore held the speaker muted; FM audio needs **PB9 high, then PB8 low, and PE15
high**, plus AT1846S 0x30 bit 7 clear and a non-zero 0x44 volume. Squelch open, in order: the HR_C6000 codec inputs
(0xE0 bits 6, 5, 2, 1) cleared, AT1846S 0x30 bit 7 cleared, amplifier on (PB9, 20 ms, PB8 low), backlight on (PD8).
Squelch close: HR_C6000 0xE0 bit 6 (LINEIN1) set, AT1846S 0x30 bit 7 set, amplifier off (PB8 high, 10 ms, PB9 low).
The amplifier is also switched on for tones and prompts and off at power-down.

**FM receive audio route.** The squelch-open path never touches the HR_C6000's "FM RX voice to codec" control (0x36
bit 1), while the knob sets the AT1846S RX volume in FM. So FM receive audio most likely runs **AT1846S audio output
-> PE15 switch -> amplifier**, not through the HR_C6000 codec (medium). The HR_C6000 codec output still matters for
DMR voice and tones: its LINEOUT2 enable (0xE0 bit 3) is set when the volume step is above zero and cleared at zero,
each change done with the amplifier briefly off (high for the writes).

**Volume (closes the 12 item 9 volume question; supersedes the PA3 guess in 15.5).** The knob is read on **ADC1
channel 0 (PA0)**, 12-bit, and turned into a step with hysteresis: rising thresholds of about 80, 100, 125, 155, 206,
266, 327, 398, 474, 559, 640, 880, 1350, 1830, 2370, 2840, 3235, 3585, 3920 counts, falling thresholds a little lower.
With the pot's measured 32-1665 mV (7) the knob reaches about step 14. In **FM** the step is applied as **AT1846S
register 0x44 = 0x0A00 | v**, v for steps 0-15 being 0x00, 0x2B, 0x3D, 0x4E, 0x5E, 0x6E, 0x9D, 0xBD, 0xBE, 0xBF, 0xDE,
0xFC, 0xDF, 0xFD, 0xEF, 0xFF (low nibble and high nibble are the AT1846S's two RX volume fields). In **DMR** the step
sets the HR_C6000 DAC data level (0x37) instead. Step 0 also disables the HR_C6000 LINEOUT2. So volume is digital
(no analog volume pot in the audio path), applied by the MCU to the AT1846S in FM (high).

**PA4 (DAC1) is the transmit power control, not a beep output.** During transmit the firmware ramps DAC1 up in 40 short
steps (microsecond-scale waits) to a calibrated level after the TX enables below, ramps it down at the end of transmit and
leaves it at 0 otherwise (high for the ramp, medium that it drives the PA's power-control input). Beeps and prompts
appear to come from the HR_C6000 with the amplifier on (low).

**Transmit switching (hazards).** Seen at TX start, in this order: PA2 and PA5 low (RX off); AT1846S tuned to the TX
frequency with 0x30 bit 6 (TX on); **PC4 high**; a short timer wait; **PC5 high** with **PC6 high for a UHF
TX frequency, low for VHF**; then the PA4 DAC ramp. At TX end: DAC ramp down, PC4 low, PC5 low, AT1846S back to RX,
then the receive pin. PB0 (TIM3 channel 3) output is also switched on at DMR transmit start (and on carrier detect in
receive); its role is unknown (low).

| Pin / register | Stock use | Hazard |
|---|---|---|
| PC4 | high only while transmitting (T/R antenna switch or TX supply) | yes: keep low |
| PC5 | high only while transmitting (PA / TX enable) | yes: keep low |
| PC6 | TX band select, set with PC5 (high = UHF) | keep low (harmless alone, low confidence) |
| PA4 / DAC1 | PA power-control ramp | yes: keep DAC1 off or at 0 |
| AT1846S 0x30 bit 6 | TX on | yes: never set without the owner's `--allow-rf` |
| PB0 (TIM3 CH3) | switched on at DMR TX start | unknown: leave alone |

Confidence: high that these are driven only on the transmit paths (seen), medium for each pin's exact function. This
replaces the 15.8 list of unknown outputs: PA2, PA5 (receive), PB8, PB9 (amplifier), PE15 (FM/DMR switch) are now known
and safe to drive as above; PC4, PC5, PC6 and PA4 are the TX lines to avoid.

**Other pins seen on these paths:** PD9 is switched on together with the USART1 receive interrupt (most likely the
GPS module's power or the serial accessory enable; medium-low). PC13 is a user-toggled output, cleared at power-off,
with no RF or audio role found (low). PE13 and PA7 are set high once at boot and never cleared (15.8; PE13 powers the
volume pot, 7).

### 15.11 HR_C6000 control bus — supersedes the identity guess in 15.4

**The HR_C6000 is on a bit-banged SPI bus on port E**, not on I2C1: **/CS = PE2, SCK = PE3, MOSI = PE4, MISO = PE5**
(input with pull-up), MSB first, clock idle low; the firmware changes MOSI while SCK is high and drops SCK after it,
and samples MISO while SCK is high. Each access is /CS low, a command byte, a register byte, then data. Command bytes
seen: **0x04 write / 0x84 read for the main register page** (the page every register in `hrc6000-registers.md`
refers to), 0x01, 0x02, 0x03 block writes to other pages, and 0x82 reads. Confidence high (seen: the GPIO writes
decode cleanly, and the register numbers and values match the HR_C6000 register map). **PE6** is configured with this
group, pulsed high for 100 ms and left low before the RF bring-up; it is most likely the HR_C6000 reset (medium-low);
the AT1846S answers with PE6 low (bench). Consequently the I2C1 slave at 0x3D (15.4) is **not** the HR_C6000; it is
accessed beside the unique-ID / anti-cloning code and is most likely a security or EEPROM device (low).

Init facts from the stock bring-up (main page unless noted; high for the values, the block-loaded tables are not
reproduced): 0x00 = 0x00, 0x0B = 0x28, 0x0C = 0x33, 0xB9 = 0x05, 0x0A = 0x00; block writes over 0x00-0x09 and
0x0D-0x3F, and over five ranges of page 1; codec block **0xE0-0xE5 = 0x8B, 0x0F, 0x06, 0x52, 0x08, 0x1A** (0xE0:
MCU-controlled codec, LINEOUT2 on, MIC_P on, I2S slave; 0xE2: anti-pop and DAC-to-output on, codec powered); then
0x3D = 0x0A, 0x5F = 0xC0, 0x64 = 0x10, 0x65 = 0x0A, 0x81 = 0xFF, 0x85 = 0xCF, 0x87 = 0xFA, 0xC6 = 0x64, 0xC3 = 0x08
(other 0xC0-0xD0 zero), 0xA0 = 0x06, 0xD1 = 0xC4, 0x12 = 0x3C, 0x13 = 0x00, 0x3F = 0x03, 0x3E = 0x35, 0x35 = 0x38,
0x06 = 0x21, 0x22 = 0x86, 0x2F = 0x0B, 0x32 = 0x02, 0x33 = 0xFF, 0x21 bits 1-0 set, 0x36 = 0x00, 0x10 = 0x6A,
0x11 = 0x80, 0x40 = 0x43, 0x41 = 0x40, finally 0x00 = 0x3F. On each channel load: FM sets 0x34 = 0x30 (25 kHz) or
0x20 (12.5 kHz), DMR sets 0x34 = 0xA0. For FM receive audio, under 15.10's route, the HR_C6000 is probably not needed
(medium); it is needed for DMR voice, beeps and prompts.

### 15.12 FM receive audio: full stock sequence and register state — corrects 15.10 on PB0

Follow-up to 15.10 after the bench reported silence with the 15.10 pins set. Same method: static reading of the stock
firmware's own register and GPIO writes. Items marked **new** are not in 15.10.

**PB0 is an input, not an output (new; supersedes the PB0 rows of 15.1 and 15.10).** PB0 is in alternate-function
mode for TIM3 channel 3, but the firmware sets that channel up as **input capture** (direct input, rising edge, no
prescaler or filter), with the capture and update interrupts enabled. TIM3 counts at 100 kHz (prescaler from the
84 MHz timer clock), period 0xFFFF in FM receive (about 0.66 s), 0x0C80 or 0x0CB2 ticks (32.0 or 32.5 ms) when set on
the DMR transmit path. In FM receive, at carrier detect the firmware sets the period to 0xFFFF, forces an update,
starts the counter and enables capture; the capture interrupt measures the period of the signal on PB0, which is how
the stock firmware decodes CTCSS/DCS; the update interrupt opens the squelch when the channel has no receive tone.
When the carrier drops it disables capture and stops the timer. So PB0 is most likely the AT1846S sub-audio/tone
output (enabled with GPIO0 by 0x1F = 0x1001, 15.10). It is not an amplifier enable, clock or beep generator, and it
needs no output drive (high for capture mode and the interrupt use, medium for the signal's source). It is not a TX
hazard; remove it from the 15.10 hazard table.

**Complete FM receive sequence, in order** (high for each write, as seen):

1. Channel load (FM): HR_C6000 0x34 = 0x30 (25 kHz) or 0x20 (12.5 kHz); **PE15 high**; HR_C6000 0xE0 bit 6
   (LINEIN1) set; HR_C6000 0xE4 bits 7-6 cleared (LINEOUT gain 0 dB), bits 5-0 from the mic gain setting;
   HR_C6000 mode set (below); **amplifier off, AT1846S 0x30 bit 7 set (muted), HR_C6000 0x36 = 0x00**, green LED off;
   AT1846S FM mode and bandwidth blocks (15.10); then the receive tune: AT1846S 0x05, 0x11, 0x29, 0x2A, 0x30 base, CTCSS
   registers, 0x44 = 0x0A00 | volume, 0x58, **0x3A**, 0x30 with RX on and bit 7 set; then the squelch thresholds 0x49
   and the receive-path pin (PA2 or PA5).
2. Carrier poll: PB1 high on about four consecutive polls. With a receive tone, AT1846S 0x1C bit 5 is checked.
3. Carrier detect (FM): TIM3 set as above, PB0 capture on, **AT1846S 0x7A = (0x7A & 0xFF00) | 0x8018** (bit 15 set,
   low byte 0x18; **new**). With no receive tone the "open" flag is set at once.
4. Squelch open: HR_C6000 0xE0 read, bits 6, 5, 2, 1 cleared, written back; AT1846S 0x30 bit 7 cleared; amplifier on
   (PB9 high, 20 ms, PB8 low; skipped if already on or if a silent-mode flag is set); PD8 (backlight) high; screen icon.
   Nothing else: **no timer, DAC, HR_C6000 0x36/0x37/0x10 or other GPIO write happens at squelch open** (high).
5. Squelch close: HR_C6000 0xE0 bit 6 set (bits 5, 2, 1 clear); AT1846S 0x30 bit 7 set; amplifier off (PB8 high,
   10 ms, PB9 low).
6. Carrier lost (PB1 low): capture off, TIM3 stopped, squelch close as above, then **AT1846S 0x30 bit 5 (RX on)
   cleared, 5 ms wait, 0x30 written again with bit 5 set** (a receiver restart; **new**), then **0x7A bit 15 cleared**
   (**new**).

No separate "monitor" path was found; the stock firmware opens audio only through steps 3-4 (medium).

**AT1846S 0x3A in receive (new, likely relevant to the bench).** The firmware keeps a copy of 0x3A: **0x44C3 for
25 kHz, 0x40C3 for 12.5 kHz** (from the bandwidth block), then the receive tune ORs in 0x0020, so normal FM receive
runs with **0x3A = 0x44E3 (25 kHz) or 0x40E3 (12.5 kHz)**; with a receive CTCSS the low five bits become 0x11
instead (0x44F1 / 0x40F1). Bits 14-12 are a three-bit field the firmware switches: **100 in normal receive**, 000
before transmit and around tone/prompt playback, 011 in the tone-sidetone routines (below), 001 in one
transmit-side path. The bench's **0x00E3 has bits 14-12 = 000** (and bit 10 clear), the value the stock firmware
uses only when receive audio is not wanted. Set 0x3A to the stock value (high that the stock uses these values;
medium that bits 14-12 = 100 is what routes the receive audio out).

**HR_C6000 state during stock FM receive** (main page; high for the values; registers not listed keep their init
values from 15.11 and its block-loaded table):

| Reg | Stock value in FM receive | Bench value | Notes |
|---|---|---|---|
| 0x10 | init 0x6A, FM sets bit 7: **0xEA** (bit 0 may also be set, 0xEB, depending on a channel option) | 0x80 | stock keeps bits 6, 5, 3, 1 from the init value |
| 0x11 | 0x80 | ? | from the init block |
| 0x81 | 0x7D in FM (0xFF in DMR) | ? | interrupt mask |
| 0x60 | 0x00 | ? | receive |
| 0x36 | **0x00** (set at every channel load and kept in FM receive) | 0x02 | stock sets 0x02 only in the sidetone routines (below) |
| 0x37 | **0x00** in FM (the volume table goes to 0x37 only in DMR) | 0x9E | from the init block |
| 0x34 | 0x30 (25 kHz) / 0x20 (12.5 kHz) | 0x3C | init block value 0xBE is replaced on the channel load |
| 0x25 | 0x0E | 0x0E | init block |
| 0x26 | 0x7D | 0xFD | init block; 0x27 = 0x40, 0x28 = 0x7D |
| 0x06 | 0x21 | ? | set during init; bit 1 is pulsed during the boot prompt load |
| 0xE0 | 0x8B at init; bit 6 set while the squelch is closed, cleared when open; bit 3 on while volume > 0 | 0x89 | |
| 0xE1-0xE5 | 0x0F, 0x06, 0x52, 0x08 (bits 7-6 kept 00, low bits = mic gain), 0x1A | E2-E5 = 0x06, 0x52, 0x27, 0x1A | |

**Evidence on whether the HR_C6000 is in the speaker path (new, medium-low).** The stock firmware's tone routines with
a local sidetone (they end with HR_C6000 0x60 = 0x80, the FM transmit path, so most likely DTMF or tone sending while
keyed) do: AT1846S 0x3A bits 14-12 = 011, AT1846S **0x57 = 0x1C01** (bit 0 set;
normally 0x1C00), HR_C6000 **0x36 = 0x02**, HR_C6000 0x60 = 0x00, HR_C6000 0xE0 inputs cleared, TIM6 started, AT1846S
tone registers (0x35, 0x36, 0x79, 0x7A = 0xA04B) written, amplifier on; afterwards amplifier off, 0x7A = 0x204B, 0x57 = 0x1C00,
0x36 = 0x00, 0x60 = 0x80, 0x3A bits 14-12 = 100. The tone is generated in the AT1846S and looped
back (0x57 bit 0), and the HR_C6000's "FM RX voice to codec" bit is set for it, which suggests that **the speaker can
be fed from the HR_C6000 codec output** (LINEOUT2) for that path. Normal FM receive, though, runs with 0x36 = 0x00
and the AT1846S volume register in use, so the normal FM receive audio most likely comes from the AT1846S's own
audio output (15.10). The board wiring is the only way to settle this. Recommendation for the clean side: reproduce
the stock state exactly (0x3A = 0x44E3 / 0x40E3, 0x36 = 0x00, 0x37 = 0x00, 0x10 = 0xEA, 0x81 = 0x7D, 0x26 = 0x7D, 0xE0
per the squelch state) before trying other combinations.

**Speaker caveat.** Section 7 records that the owner's speaker was desoldered during disassembly. Total silence,
with no hiss at all, under every combination is what a disconnected speaker gives. Check the speaker connection
(or listen on the accessory jack) before chasing more registers (high that the note exists; whether the speaker is
reconnected now is unknown).

**Audio-adjacent pins at boot and on these paths** (stock boot levels seen in the boot trace, 15.1; high):

| Pin | Boot state | Later use |
|---|---|---|
| PB0 | alternate function (TIM3 CH3), pull-up | input capture, above |
| PB1 | input, pull-up | carrier detect, polled |
| PB8 | output, **high** (muted) | amplifier mute |
| PB9 | output, low (configured with PB8, never written at boot) | amplifier power |
| PE15 | output, low | high on an FM channel load, low on DMR |
| PC13 | output, low | toggled by a programmable key function (possibly the generic flashlight function; no flashlight is fitted, 7); cleared at power-off; not in the audio path (medium) |
| PD9 | output, low; set high at the end of boot only when a configuration option is on, together with the USART1 setup | GPS/serial enable (medium-low); not in the audio path |
| PE13, PA7 | output, high | PE13 powers the volume pot (7) |
| PA13 | left in its debug (SWDIO) function: never configured as a GPIO | the firmware writes PA13's output bit on the transmit and prompt paths, but with the pin left in its debug function those writes have no effect (high that the pin is never reconfigured; low on what the writes were meant for) |

No other GPIO is written on the FM receive, squelch or volume paths, and the amplifier routine touches only PB8 and
PB9. There is no separate amplifier regulator, second mute line or jack-switch output on these paths (high for the
paths read; a supply switched by hardware alone cannot be seen in the firmware).

### 15.13 HR_C6000 audio, voice port and interrupts (V02.02.023)

Same method as 15.10-15.12 (the stock firmware's own register writes, read statically and in a boot emulation in
which the anti-cloning checks were forced to pass). **Caution:** the peripheral and pin assignments for I2S and the
voice SPI are stored in a RAM table whose initial values name other peripherals and pins (SPI2/I2S2 on port B). The
boot code tied to the anti-cloning check rewrites the table before these peripherals are set up. The values below are
what the firmware programs on that passing path, so on a genuine radio. They agree with the bench pin states (14.5:
PC10 and PC12 held low, PC0-PC2 held high). Confidence high for the register values, medium-high that they are the
ones a genuine unit uses.

**I2S link to the HR_C6000 (question 1).** The MCU uses **SPI3/I2S3 with its I2S3ext full-duplex partner**, as an I2S
**slave on both halves**. The HR_C6000 supplies the bit clock and word select (it is the master on this link):

| Signal | Pin | AF | MCU direction |
|---|---|---|---|
| I2S3_WS | PA15 | AF6 | input (slave) |
| I2S3_CK | PC10 | AF6 | input (slave) |
| I2S3_SD | PC12 | AF6 | **I2S3 = slave receive**: audio from the HR_C6000 into the MCU (microphone / codec ADC) |
| I2S3ext_SD | PC11 | AF5 | **I2S3ext = slave transmit**: audio from the MCU to the HR_C6000 (codec DAC) |
| MCK | not used (MCKOE = 0) | | |

- Format: Philips (I2S) standard, 16-bit data in a 32-bit channel frame (DATLEN = 16, CHLEN = 32), clock idle low
  (CKPOL = 0). The register values are I2SCFGR = 0x0901 (SPI3) and 0x0801 (I2S3ext), with I2SE set later when audio
  starts.
- I2SPR = 0x0002 (the default). The init structure asks for 8000 Hz, but as a slave the MCU's divider and PLLI2S are
  unused. PLLI2SCFGR is never written. So the sample rate is set by the HR_C6000's clocks: **8 kHz** (medium-high;
  the beep generator below also assumes 8 kHz).
- **DMA (DMA1)**, both circular, 16-bit peripheral and memory size, memory increment, high priority, FIFO mode with
  full threshold, half-transfer and transfer-complete interrupts:
  - receive: **stream 2, channel 0** (SPI3_RX), peripheral to memory, 320 half-words;
  - transmit: **stream 5, channel 2** (I2S3_EXT_TX), memory to peripheral, 320 half-words.

  So each half buffer is 160 half-words (80 stereo frames, 10 ms at 8 kHz).
- SPI3 CR2: RXDMAEN and the error interrupt. I2S3ext CR2: TXDMAEN and the error interrupt.
- NVIC priority 0 (highest) for DMA1 stream 2, DMA1 stream 5 and SPI3. The SPI3 error handler disables the
  receiver or transmitter, waits until the WS pin reads high, then re-enables, a standard way to re-align a slave
  I2S with the frame.
- HR_C6000 side: 0xE0 bit 0 is set (0x8B at init). The manual's wording ("the chip works as slave") refers to the
  codec's internal interface. The MCU side is definitely slave, so the HR_C6000 drives CK and WS. Its I2S-related
  values at init: 0x2F = 0x0B, 0x30 = 0x00, 0x31 = 0x17, 0x32 = 0x02 (0x05 in the block, then 0x02), 0x33 = 0xFF,
  0x36 = 0x00 (bit 7 = 0: BCLK and LRCK running), 0x06 = 0x21, 0xE0-0xE5 = 0x8B, 0x0F, 0x06, 0x52, 0x08, 0x1A
  (15.11). High for the values, medium for which ones set the I2S clocks.

**Beeps, key tones and prompts (question 2).** These do **not** use I2S. The MCU sends 16-bit PCM over the control bus
(the PE2-PE5 bit-banged SPI of 15.11) into the HR_C6000's **page 3 buffer**, with HR_C6000 **0x06 bit 1** set (the
manual's "prompt tone path"). High for the mechanism. Tone routine sequence, in order:

1. Look up the two tones.
2. HR_C6000 0x36 = 0x00.
3. HR_C6000 0x06 read, bit 1 set, written back.
4. Amplifier on (PB9 high, 20 ms, PB8 low; 15.10).
5. Start TIM6 as a tick of about 1 ms (about 1 MHz count, period 1000).
6. Generate the samples, in blocks of **32 samples = 64 bytes**:
   - each sample is the sum of two sines at half amplitude each, from a 2048-entry sine table;
   - samples are sent **most significant byte first**;
   - each block is written with command 0x03, address 0x00 (page 3).
   - Between blocks the firmware polls HR_C6000 **0x88 bit 0** (buffer ready) on each 1 ms tick.
   - The tone length is a sample count: 1000 samples = 125 ms.
7. Amplifier off.
8. 0x06 bit 1 cleared.

The phase steps match **8000 samples/s**: 178, 197, 218, 241 for 697, 770, 852, 941 Hz and 309, 342, 378, 418 for
1209-1633 Hz, step = f x 2048 / 8000. So these are the DTMF key tones.

- The voice prompt routines use the same page-3 mechanism (blocks written with command 0x03, address 0x00, gated by
  0x88 bit 0, amplifier on around them). Their data is read and converted by the MCU first, most likely from the SPI
  flash prompt area (low for the source).
- At boot the firmware sets 0x06 bit 1, writes 128 bytes of filler to page 3, clears 0x06 bit 1, and writes
  0x23 = 0x3B and 0x24 = 0xF8.
- This differs from the AT1846S tone with loopback of 15.12. That one (0x57 = 0x1C01, HR_C6000 0x36 = 0x02) is the
  sidetone of a tone being **transmitted** (DTMF while keyed).

**Voice port, V_SPI (question 3).** **Hardware SPI2**, master:

| Signal | Pin | AF |
|---|---|---|
| SCK | PB13 | AF5 |
| MISO | PB14 | AF5 |
| MOSI | PB15 | AF5 |
| /CS | **PB12**, GPIO output (software chip select) | - |

- SPI mode 1 (CPOL = 0, CPHA = 1), 8-bit, MSB first, software NSS.
- Baud rate prescaler /128: about 330 kHz from the 42 MHz APB1 clock.
- SPI register values: CR1 = 0x0375 once enabled, CRCPR = 7.
- Polled, not DMA: each byte waits for TXE, writes DR, waits for RXNE and reads DR (0xFF is sent when reading).
- Framing is the same as the control bus: /CS low, command byte, address byte, data, /CS high.
- Seen uses, all **27 bytes** at a time (one DMR voice burst, three 9-byte AMBE+2 frames):
  - **writes: command 0x03, address 0x00**, from the transmit voice path;
  - **reads: command 0x83, address 0x00**, from the receive voice path.

High for the pins, mode and transfers; medium for which path each routine belongs to.

**Interrupt lines (question 4).** Three HR_C6000 interrupt outputs go to **PC0, PC1 and PC2**:

- Configured as inputs with pull-up, routed by SYSCFG EXTICR1 to EXTI0-2 (value 0x0222).
- **Falling edge** (FTSR = 0x7, RTSR = 0), unmasked (IMR = 0x7), pending bits cleared at setup.
- NVIC priority 15 (0xF0, the lowest) for all three IRQs.
- Each handler only clears its pending bit and signals an RTOS semaphore; a task does the work.

| Line | Task it wakes | Most likely HR_C6000 signal | Confidence |
|---|---|---|---|
| **PC1 / EXTI1** | the main interrupt task: **reads 0x82 first** (interrupt status), handles each set bit, and acknowledges by writing 0x83 with that bit (0x20, 0x10, 0x08, 0x01 seen) | system interrupt (SYS_INTER) | high (behavior), medium (name) |
| **PC0 / EXTI0** | the slot task: reads 0x52 first, then reads/rewrites 0x40 | timeslot interrupt | medium |
| **PC2 / EXTI2** | in DMR mode, runs the **DMR transmit-start sequence** (15.10: RX path off, AT1846S to TX, PC4, PC5/PC6, DAC ramp) | RF transmit request (RF_TX_INTER) | medium. **Hazard:** enabling EXTI2 with a handler that keys the radio transmits |

**Microphone (question 5, medium-low).**
- The microphone enters the **HR_C6000 codec on MIC_P**: 0xE0 bit 1 is set at init, and 0xE4 bits 5-0 (mic gain)
  are loaded from the mic-gain setting on every channel load.
- Microphone audio reaches the MCU as PCM on the I2S3 receive side above.
- The MCU's only other audio-related analog input is **PA3 (ADC1_IN3)**. It is compared against a threshold picked
  from a table by a level setting, most likely the **VOX** level detector (low). This corrects the 15.5 guess that
  PA3 might be the volume input; volume is PA0.

**Pins newly identified here:** PA15, PC10, PC11, PC12 (I2S3), PB12-PB15 (SPI2 V_SPI) and PC0-PC2 (HR_C6000
interrupts). None of them is a transmit enable. The transmit risk is in what the PC2 handler does.

### 15.14 FM transmit path and calibration fields (V02.02.023)

Same method as 15.10-15.13. Calibration offsets are byte offsets inside codeplug block 0x02 (8.1). No per-unit values
are recorded here. **Bench rule:** transmit only into a dummy load and only with the owner's `--allow-rf`.

**PA power control (PA4 / DAC1).**

DAC setup (high):
- DAC channel 1, software trigger, output buffer **enabled**.
- Written as **8-bit right-aligned** (DHR8R1, value 0-255 of VDDA), with a software trigger after each write.
- Channel 2 is unused.
- At boot PA4 is put in analog mode and the DAC starts at 0.

Target value: one byte, 0-255, worked out on every channel load from the TX frequency, band and power level (high):
- **Band** is the UHF/VHF flag of the TX frequency (15.10; also selects PC6).
- **Points:** five calibration points per band and power level, evenly spaced across the band's calibration range:
  - point *i* sits at low edge + *i* x (high edge - low edge) / 4;
  - the TX frequency is clamped into the range;
  - the target is a **linear interpolation** between the two nearest points, truncated to an integer.
- **No range check:** the byte is used as it is. A blank calibration (0xFF) gives the full-scale DAC value, 255.

| Calibration offset | Size | Meaning |
|---|---|---|
| 0x00-0x01, 0x02-0x03 | 2 + 2 bytes | UHF calibration range: low and high edge, BCD with the **last byte most significant**, in units of 0.1 MHz, truncated to whole MHz |
| 0xCC-0xCD, 0xCE-0xCF | 2 + 2 bytes | VHF calibration range, same format |
| 0x40-0x44 | 5 bytes | UHF **low** power, DAC value at points 0-4 |
| 0x45-0x49 | 5 bytes | UHF **high** power, points 0-4 |
| 0xD0-0xD4 | 5 bytes | VHF **low** power, points 0-4 |
| 0xD5-0xD9 | 5 bytes | VHF **high** power, points 0-4 |

**Power levels:** two, low and high. The channel's 2-bit power field: 0 = low, any other value = high (high for the
lookup, medium that the CPS writes only 0 and 1). This matches the FCC grant's 5 W / 1 W (5).

**Ramp up**, run as the last step of TX start (high):
- Each step writes round(shape[i] x target / 248) to the DAC, where shape is a fixed 40-entry rising curve from 1 to
  248, close to an S-curve.
- **High power:** all 40 steps, about **3 µs** each.
- **Low power:** steps 15-39 only (25 steps), about **15 µs** each.
- Then the DAC is set to the target.

So the ramp takes a fraction of a millisecond. The waits are busy loops scaled to the CPU clock (medium on the exact
microseconds).

**Ramp down:** FM and DMR end transmit differently (high).
- **FM** transmit end does **no ramp**: it writes DAC = 0 at once.
- **DMR** end ramps down in 20 steps:
  - each step subtracts (step x d) / 19, where d = target - 55 if the target is 56 or more, else 19;
  - each step waits about 15 µs (a busy loop of 500 counts);
  - then the DAC is written 0.

**FM transmit start, in order** (high for each write, as seen):

1. The **amplifier is switched off** if it was on: there is no sidetone in plain FM transmit.
2. AT1846S **0x3A** bits 14-12 cleared (the receive value 100 becomes 000; 15.12).
3. HR_C6000 **0xE0**: bit 6 (LINEIN1) set, bits 5, 2, 1 (LINEIN2, MIC_N, MIC_P) cleared.
4. HR_C6000 **0x60 = 0x80** (FM transmit path open).
5. Receive path off: **PA2 and PA5 low**.
6. HR_C6000 **0x34** = 0x30 (25 kHz) or 0x20 (12.5 kHz).
7. **PC4 high**.
8. **PC5 high**, with **PC6** = TX band (high = UHF), set just before PC5. **In FM there is no wait between PC4,
   PC5 and the AT1846S tune.** The 600 µs and 400 µs timer waits of 15.10 belong to the DMR path.
9. TX sub-audio:
   - **none:** AT1846S 0x4A = 0x157C, 0x4E = 0x26C2.
   - **CTCSS:** 0x4A = tone frequency x 100 (0.01 Hz units). 0x4E is written twice; the pair depends on the CTCSS
     tail-elimination setting: 0x60C2 then 0x66C2, or 0xA0C2 then 0xA6C2, or (with 0x4D = 0x157C) 0x20C2 then
     0x26C2. The default is 0x20C2 then 0x26C2.
   - **DCS:** the 23-bit code word bit-reversed into 0x4B (high bits) and 0x4C (low 16 bits), 0x4A = 0x3480,
     0x4E = 0x2082 then 0x2482 (normal) or 0x2582 (inverted).
10. AT1846S **0x59** = (0x40 << 6) | sub-audio deviation: **0x1000** with no tone, else 0x1000 | the calibration
    byte at **0x201 (CTCSS)** or **0x202 (DCS)**.
11. AT1846S TX tune:
    - **0x05** spur value for the TX frequency (15.10);
    - **0x29 / 0x2A** = TX frequency;
    - **0x11** = 0x3C17 | (TX calibration value << 5), the TX value being calibration byte 0x204 (15.10);
    - **0x58 = 0x800D**;
    - **0x30** = base (0x4006 for 12.5 kHz, 0x7006 for 25 kHz), then **0x30 = base | 0x0040** (**0x4046 /
      0x7046**, TX on, bit 7 clear).
12. **PA4 DAC ramp up** to the target.

AT1846S 0x44 (FM: 0x0A00 | volume), 0x41, 0x42, 0x43 and 0x0A are **not** written for transmit; they keep their
FM-mode and init values (15.10, 15.3). HR_C6000 0x10 stays in FM mode (0x10 bit 7 set) from the channel load; 0x36
stays 0x00.

**Optional tone at TX start** (a channel or radio option, probably the DTMF/ID burst): after step 12 the firmware
sets HR_C6000 0x36 = 0x02 and 0x60 = 0x00, AT1846S 0x35 = 0x445C, 0x3A bits 14-12 = 001, 0x79 = 0xD932,
0x57 = 0x1C01, and turns the amplifier on (sidetone). It is undone at TX end. Not needed for plain FM.

**FM transmit end, in order** (high):

1. If the start tone was used: HR_C6000 0x36 = 0x00, AT1846S 0x79 = 0x1932, amplifier off, 0x57 = 0x1C00.
2. AT1846S 0x3A bits 14-12 cleared.
3. **CTCSS tail elimination** (only on a normal PTT release with CTCSS). AT1846S 0x4E is switched (for example
   0x2082, or 0x26C2 with 0x59 changed) and the carrier is held for **300 ms** (twice in one mode, with a 200 ms wait
   between) while 0x30 is rewritten. This keeps the radio keyed for up to about 0.8 s after release. A clean
   implementation may skip it.
4. **DAC = 0** (no ramp).
5. **PC4 low**.
6. Wait **30 ms**.
7. **PC5 low** (PC6 left as it was).
8. The FM receive start of 15.10: squelch thresholds, RX tune (0x30 back to the receive value), PA2 or PA5 high.
9. HR_C6000 0x60 is returned to 0x00 by the PTT-release handler (medium).

**FM transmit audio path (question 3, medium).** The microphone goes into the **HR_C6000 on LINEIN1**: transmit
start sets 0xE0 bit 6 and clears MIC_P, and squelch open in receive clears it. This corrects the MIC_P statement of
15.13. The HR_C6000 FM transmit chain (0x34 filters and pre-emphasis, **0x35 deviation coefficient**) then drives
its **two-point modulation** outputs:
- the init sets **0x01 = 0xF0**, bits 5-4 = 11, two-point mode;
- MOD1/MOD2 amplitudes are **0x46 / 0x45**;
- the bias is **0x47 / 0x48**;
- the output offsets are **0x02 / 0x04**.

The AT1846S's own voice-deviation field (0x59 bits 15-6) is fixed at 0x40, and only its sub-audio field comes from
calibration. So the AT1846S supplies the carrier and the CTCSS/DCS, and the voice deviation is set in the HR_C6000.

| HR_C6000 register | Value | Calibration source |
|---|---|---|
| 0x35 (FM deviation coefficient) | interpolated, written on every channel load | three points per band: **UHF 0x1C-0x1E, VHF 0xAB-0xAD** (low, middle, high of the band, linear between them) |
| 0x45 and 0x46 (MOD2, MOD1 amplitude) | the same value in both | five points per band: **UHF 0x17-0x1B, VHF 0xA6-0xAA**, spaced and interpolated like the power points. In FM the result is scaled: **x1.5 for 25 kHz, x0.8 for 12.5 kHz UHF, x0.7 for 12.5 kHz VHF**, capped at 255 (DMR uses it unscaled) |
| 0x47, 0x48 bits 1-0 (two-point bias) | 10-bit value | **0x27-0x28**, low byte first |
| 0x02 and 0x04 (output offsets) | calibration byte + 1, or 0 if the byte is 0xFF | **0x16** |

The mic gain is HR_C6000 0xE4 bits 5-0, from the radio's mic-gain setting (15.12). It is not calibration.

**Other calibration fields seen** (offsets in block 0x02; high for the offset and use, medium for the meaning):

| Offset | Size | Use |
|---|---|---|
| 0x04-0x07, 0x08-0x0B | 4 + 4 bytes | two frequencies, BCD **first byte most significant**, in units of 10 Hz (purpose not traced) |
| 0x0C, 0x0D | 1 + 1 | two small values; 6 is used if a value is 0 or 32 or more |
| 0x0E-0x0F | 2 bytes, low byte first, low 12 bits | **battery ADC reading at 7.5 V**: battery voltage = 7.5 V x reading / this value (closes the scaling question of 12 item 10) |
| 0x24-0x25 | 2 bytes | a value valid from 1200 to 2050 (default 2050), stored minus 20 (an ADC threshold, purpose not traced) |
| 0x4E | 1 | a level, 0-9 (default 4) |
| 0x180-0x183, 0x184-0x187, 0x208-0x20B | 4 bytes each | frequencies, BCD last byte most significant, in units of 10 Hz |
| 0x188 | 1 | option flags (low nibble 9, high nibble 0xA each set a flag) |
| 0x201, 0x202 | 1 + 1 | sub-audio deviation for CTCSS and DCS (AT1846S 0x59 bits 5-0) |
| 0x203, 0x204 | 1 + 1 | AT1846S 0x11 RX and TX values (5 bits; 9 used if 32 or more) |
| 0x205 | 1 | high nibble 8-11 stored as a mode value (0xB if outside) |
| 0x210-0x212, 0x213-0x215 | 3 + 3 | squelch threshold points per band (interpolated like 0x35) |

None of the TX fields is checked for a blank or erased block. **Hazard:** with an erased calibration block (all 0xFF)
the stock firmware would run the PA DAC at full scale (255) and the modulation registers at maximum. The band edges
would decode from the 0xF digits to meaningless frequencies. A clean implementation must refuse to transmit, or use
a safe low default, when these bytes are 0xFF.

**Safety checks before keying (question 4).**
- **Battery:** measured as above.
  - Below about **6.1 V** a flag blocks transmit (PTT shows a message instead).
  - At **9.0 V or more** (over-voltage) another flag blocks transmit and also the speaker amplifier.
  - Between them it sets the battery bars, with thresholds near 6.4, 6.8, 7.0, 7.8 and 8.1 V.
  - High for the flags, medium for the exact volt values (they follow from the formula).
- **Band edges:** transmit/receive band limits come from settings block **0x04** (not calibration):
  - offsets **0x04 / 0x08 = UHF low / high**, **0x24 / 0x28 = VHF low / high**;
  - 4-byte BCD, last byte most significant, in units of 10 Hz.
  - A TX frequency outside both ranges sets an "out of band" flag. I did not find that flag tested on the PTT path
    (low), so do not rely on the stock behavior here.
  - Such a frequency also counts as VHF for PC6 and the calibration lookups (PC6 low).
- **Time-out timer:** not located in this pass (open).
- **PC2 (HR_C6000 RF transmit interrupt):** its task acts only when the channel is DMR. **In FM it does nothing**
  (high). PB0, PA13 and the other pins seen on these paths do not key anything (15.12, 15.13).
- **Pins and register that key the transmitter:** PC4, PC5, PC6, the PA4 DAC and AT1846S 0x30 bit 6. Keep the DAC
  at 0 and PC4/PC5 low unless transmitting deliberately.

### 15.15 How the stock firmware reads PTT (V02.02.023)

Same method as 15.10-15.14 (the firmware's own GPIO writes and reads; boot emulation for the configuration).

**Read method (high).**
- PTT is two plain GPIO inputs on port E: **PE11 and PE12**, read through the GPIO input data register.
- **PTT is pressed when PE11 reads low or PE12 reads low.** PE12 is the side PTT (7, 14.5). PE11 is a second,
  equivalent PTT input, most likely the accessory-jack (speaker-mic) PTT (medium for that role).
- Neither pin is read through the keypad matrix, an EXTI interrupt (EXTI is used only for PC0-PC2, 15.13), an ADC,
  the HR_C6000 or the I2C1 device at 0x3D.

**Pin configuration (high).**
- PE11 and PE12 are left in **input mode** (the reset mode).
- The firmware only sets their **internal pull-up**, early in the boot GPIO set-up. It writes no speed, output type
  or alternate function for them and never reconfigures them afterwards.
- The keypad scan reconfigures PA6, PD0-PD3, PD14, PD15 and PE7-PE10 between scans, but not PE11 or PE12.

**Polling (high).**
- TIM4 runs a 1 ms tick; every 10th tick it sets an RTOS event flag.
- The key task then polls PTT (and next the keypad matrix) **every 10 ms**, holding the same mutex as the keypad and
  display bus.
- A change is acted on when the new reading differs from the stored one.
- During boot PTT is also sampled five times, 10 ms apart, before the main loop starts.
- Polling is skipped only in a few firmware states (for example while a mode flag blocks keys).

**Nothing enables PTT (high for what the firmware does).** No pin is driven before or around the PTT read to power a
pull-up, a side-key board or a transistor. No timer capture, SYSCFG remap or EXTI routing involves PE11 or PE12, and
there is no wait for any rail. In the stock firmware a PTT press must therefore pull PE12 (or PE11) low by itself,
against the internal pull-up.

**FSMC (high).**
- The stock firmware programs FSMC bank 1 as an **8-bit bus**: BCR1 ends as 0x1005 (bank enabled, PSRAM-type memory,
  8-bit width, write enable), BTR1 = 0x10280502, BWTR1 left at 0x0FFFFFFF.
- Its FSMC alternate-function pins are only PD0, PD1, PD4, PD5, PD12 (A17), PD14, PD15 and PE7-PE10.
- **D8-D15 (PD8-PD10, PE11-PE15) are never FSMC pins**: PE12 is never FMC D9, and PD8 is the backlight output.
- **PD11 (A16) is never configured** by the stock firmware, and PE14 is not configured either.
- PTT is read with the display bus idle, because the poll holds the bus mutex (medium for the mutex's exact scope).

**What this means for the bench result (inference, low-medium).** The stock firmware does nothing that a plain
"input with pull-up" image doesn't do for PE12. A PE12 that never moves under RadioFoundry, with no pin changing at
all on a PTT press, points to one of two things:
- **a hardware path:** the PTT contact or its flex/connector after reassembly, or the PTT common not being ground on
  this unit;
- **a pin RadioFoundry drives that the stock firmware leaves alone or drives differently**, and that sits on the PTT
  circuit.

Pins where the two differ, worth setting to the stock state one at a time with PTT held:
- PD11: stock never configures it; RadioFoundry may drive it as FSMC A16.
- PD6 and PD7: stock pulses PD6 per display access and uses PD7 as the flash /CS; RadioFoundry holds both high.
- PE14: stock leaves it unconfigured.
- PE3: stock drives the HR_C6000 SCK high after its SPI init.
- Pins stock drives and RadioFoundry doesn't: **PA7 high**, PB6/PB7 as I2C1 open-drain, PC13, PD9 and PE4 output low.

Also check PE11: if the speaker-mic jack or its switch shorts PE11, stock would treat that as PTT too.

### 15.16 AMBE+2 codec location and DMR paths (V02.02.023)

Same method as 15.10-15.15. Addresses are in the running application (linked at 0x08008000). The **image offset** is
the address minus 0x08008000 (the owner's internal-flash readout and the application image share that origin).
These are facts about the owner's own binary; no codec bytes are in this repository.

**Where the codec lives (question 1).** The AMBE+2 codec is a software codec **in the MCU application image**, not in
the SPI flash.

- **Code window start: 0x0806BED0** (image offset 0x63ED0), a `push.w {r4-r11, lr}` function start.
- The ten entry points sit at **exactly the same offsets from the window start as in the DM-1701 / MD-380 / MD-9600
  family maps** (codec-dm1701.md); all ten land on function starts here:

| Entry | Offset | Address |
|---|---|---|
| encode | +0x130 | 0x0806C000 |
| enc_set | +0x1C0 | 0x0806C090 |
| enc_init | +0x284 | 0x0806C154 |
| fec_init | +0x4CC | 0x0806C39C |
| encode_ecc | +0x4E8 | 0x0806C3B8 |
| decode | +0x5D8 | 0x0806C4A8 |
| dec_set | +0x688 | 0x0806C558 |
| dec_init | +0x6D0 | 0x0806C5A0 |
| enc_params | +0x848 | 0x0806C718 |
| fec_decode | +0xB54 | 0x0806CA24 |

Confidence high for the entry addresses: the offset pattern is matched exactly, and the stock firmware calls them
with the roles below. Other properties of the window:

- **Code extent:** the functions reachable from the entries end before **0x0807B060** (the last reachable function
  starts at 0x0807B008). The window is therefore about 0xF190 bytes, compared with 0x1021C carved for the DM-1701.
- **Not byte-identical to any existing RadioFoundry codec map.** The code's one literal that points back into the
  code sits at window offset +0x57BD, not where the DM-1701 maps have it. A DM-1702 map has to be generated from the
  owner's file, as the other boards' maps were.
- Like the DM-1701, the window also holds non-codec stock code (GPIO, timer and RTOS calls, at about
  0x0806CF50-0x0806DE80). The codec entries never reach it.
- **Calls out:** none. Nothing reachable from the ten entries calls outside the window (static call graph; indirect
  calls not followed, medium).
- **Tables:** reached through 50 distinct absolute literals (79 sites) between **0x0808423C and 0x080A9EC7**. The
  set includes two island function pointers, to code at 0x0808B2B4 and 0x0809FB30 inside that range, as in the
  DM-1701 layout. The minimal table window must be cut from the data objects as for the DM-1701 (high for the
  literal range, medium that every target belongs to the codec).
- **RAM:** the reachable codec code loads **no fixed RAM address** literal (high, static). All state is passed in by
  the caller.

How the stock firmware uses it (the RadioFoundry codec interface's conventions, high for the call pattern):

- **Init**, once:
  - enc_init(encoder state, 1, 1);
  - fec_init(encoder FEC state, 1);
  - dec_init(decoder state, 1);
  - fec_init(decoder FEC state, 1);
  - then enc_params / enc_set on the encoder state and dec_set on the decoder state;
  - a first decode with 80 samples.
- **Transmit**, per 20 ms frame:
  - **encode is called twice with 80 samples** (8 kHz 16-bit PCM, 160 samples per frame);
  - then **encode_ecc** produces the 72-bit FEC frame;
  - three frames are packed into the 27-byte burst written to the HR_C6000 voice port (15.13).
- **Receive**, per 27-byte burst:
  - each 9-byte frame is unpacked to 72 one-bit-per-byte values;
  - **fec_decode** corrects them to the 49-bit frame (it returns the error count);
  - the 49 bits are stored;
  - **decode is called twice with 80 samples** per frame to produce the PCM.
- **State areas** in the stock RAM (caller-owned; sizes are upper bounds from the spacing, not measured):

| Area | Stock address | Upper bound |
|---|---|---|
| encoder state | 0x2000680C | 0x16E4 |
| encoder FEC state | 0x20007EF0 | 0x1B8 |
| decoder state | 0x2000B7FC | 0x7F8 |
| decoder FEC state | 0x2000BFF4 | |

**DMR channel set-up (question 2).** Channel load in DMR (high):

- HR_C6000 **0x34 = 0xA0**.
- **PE15 low**.
- HR_C6000 **0x10** = the current value with bit 7 cleared (DMR). From the init value 0x6A this gives **0x6A**, or
  **0x6E** when the bit-2 (repeater) variant is chosen. Bit 0 (slot) is set from a channel option.
- **0x81 = 0xFF** (all interrupts unmasked; FM uses 0x7D).
- Then one of two variants, chosen from the channel's RX/TX frequency difference and a channel option:
  - **0x56 = 0x04, 0x5C = 0x10 or 0x00, 0x5F = 0x30**; or
  - a 6-byte page-1 block write at page-1 register 0x04, then **0x56 = 0x00, 0x5C = 0x10 or 0x00, 0x5F = 0xC0**.

  0x5C follows an option bit.
- **Color code: 0x1F = CC << 4**.
- 0xE0 bit 6 (LINEIN1) set.
- The calibrated 0x35, 0x45 / 0x46 (**unscaled** in DMR) and 0x47 / 0x48 as in 15.14.
- The local and destination DMR ID registers were not traced in this pass (open).

AT1846S DMR mode (once on a mode change), as 15.10: 0x44 = 0x0AF9, 0x33 = 0x45F5, 0x58 = 0xBCFD, 0x40 = 0x0031. No
other AT1846S register is DMR-specific apart from the 25/12.5 kHz blocks; DMR uses the 12.5 kHz value of 0x30.

DMR receive tune, the same function as FM:
- 0x05, 0x11, 0x29/0x2A, 0x30 base 0x4006 then **0x30 = 0x4026**, 0x58 = 0xBCFD;
- then the receive-path pin: **PA2 (UHF) / PA5 (VHF)**, exactly as in FM.

**There is no DMR receive frequency offset.** Both the RX and TX frequency words are frequency (MHz) x 16000, with
no mode-dependent term (high).

**Per-burst receive (question 3).**
- The **PC1 system interrupt** task reads **0x82** and handles these bits:
  - **bit 5 (TX end)**: reads 0x86;
  - **bit 4 (late entry)**: reads 0x5F, 0x51, 0x52;
  - **bit 3 (burst parsed)**: reads **0x51** (data type; voice when bit 7 is set, bits 6-4 = burst A-F), 0x52
    (received color code), 0x57, 0x5F;
  - **bit 0**: page-2 reads and 0x51.

  Each handled bit is acknowledged by writing it to 0x83. Bits 7, 6, 2 and 1 are acknowledged without action.
- The **PC0 timeslot** task reads **0x52** and reads/rewrites **0x40**.
- Voice reaches the codec through a separate voice task: it reads the **27-byte burst with command 0x83, address 0x00
  over the V_SPI** (15.13), FEC-decodes three frames and queues the PCM to the I2S transmit DMA.

High for the reads, medium for the role names.

**DMR transmit (question 4).** The **PC2 (RF transmit request) interrupt** runs the DMR transmit start when the
channel is DMR (high). In order:

1. TIM3 period set to **0x0C80 (32.0 ms) for high power, 0x0CB2 (32.5 ms) for low power** at the 100 kHz tick, an
   update forced, TIM3 started.
2. Receive path off (PA2 / PA5 low).
3. **600 µs** wait (TIM7 one-shot at about 1 MHz).
4. AT1846S TX tune: **0x30 = 0x4046**, 0x58 = 0x800D, plus 0x05, 0x11 and the frequency.
5. **PC4 high**.
6. **400 µs** wait.
7. **PC5 high with PC6** (TX band).
8. PA4 DAC ramp up (15.14).
9. A "transmitting" flag set.

In DMR the **TIM3 update interrupt** marks the end of the burst: it posts an event, and the TX-end task then runs:

1. DAC ramp down (20 steps, 15.14).
2. PC4 low.
3. PC5 low.
4. AT1846S back to receive (0x30 = 0x4026).
5. About 50 µs wait.
6. Receive path on (PA2 / PA5).
7. About 50 µs wait.

So **every DMR transmit burst is keyed and unkeyed separately**: PC2 fires once per 30 ms TX slot, the radio
transmits for about 32 ms, then returns to receive for the other slot (medium on the exact per-slot timing; high
on the sequence). The full transmit path (HR_C6000 transmit request, burst loading, repeater wake-up) is in 15.17.

**Hazards (question 5).**
- **Any falling edge on PC2 while the channel is DMR keys the transmitter** through the stock-style handler, with no
  PTT check in the handler itself. The HR_C6000 asserts it when it has been asked to transmit (0x60 TX request), but a
  mis-set HR_C6000 or a floating PC2 would do the same.
- The TIM3 update path only ever ends a transmission.
- A clean implementation should arm the PC2 path only between its own TX request and TX end, and refuse PC2 when no
  transmit is pending.
- The PC4 / PC5 / PC6, PA4 DAC and AT1846S 0x30 bit 6 rules of 15.14 apply unchanged.

### 15.17 DMR transmit path (V02.02.023)

Same method as 15.10-15.16: a static reading of the stock firmware's own register writes (the transmit path was not
emulated in this pass). Extends 15.14 and 15.16. Calibration offsets are byte offsets in codeplug block 0x02 (8.1); no
per-unit values are recorded. "Slot interrupt" is PC0, "system interrupt" PC1 and "RF transmit interrupt" PC2
(15.13). Sync patterns are named by their ETSI TS 102 361-1 names. **Bench rule:** transmit only into a dummy load and
only with the owner's `--allow-rf`.

**Corrects 15.16:** the stock firmware never uses HR_C6000 **0x60** in DMR (it stays 0x00; 0x80 is the FM transmit
path of 15.14). The DMR transmit request is **0x40 bit 5** plus a burst loaded through **0x50, page 2 and 0x41 bit 7**,
as below.

**How a DMR transmission works (high for the writes, medium for the register roles).**
- The MCU never times a burst itself. It sets HR_C6000 **0x40 bit 5** (0x40 = 0xE3, transmit enabled), loads the next
  burst on every slot interrupt and marks the slot for transmit with **0x41 bit 7**. The chip then raises **PC2** for
  each burst it sends, and the MCU keys the RF stage for that one burst (15.16).
- The firmware builds the **LC and CSBK contents itself** and writes them **unencoded** (no CRC, no FEC) to page 2. The
  chip adds the CRC, the FEC, the slot type, the sync and the embedded LC fragments. Medium: the firmware computes no
  CRC or FEC on any of these paths, so the chip must.
- Voice payload goes separately over the voice port (V_SPI, 15.13).

**DMR channel modes.** Chosen on every channel load. A channel is "simplex" when its RX and TX frequencies differ by
less than 0.0001 MHz (high):

| Mode | When | 0x10 | Page 1, 0x04-0x09 (sync) | 0x56 | 0x5F |
|---|---|---|---|---|---|
| simplex | RX = TX, direct-TDMA flag clear | bit 7 clear, **bit 2 clear** | **MS-sourced data sync** D5 D7 F7 7F D7 57 | 0x00 | 0xC0 |
| repeater | RX ≠ TX | bit 7 clear, **bit 2 set** | MS-sourced data sync | 0x00 | 0xC0 |
| direct TDMA (dual-slot direct) | RX = TX, a channel flag set | bit 2 clear | rewritten before each transmitted burst: **TDMA direct mode TS1 data** F7 FD D5 DD FD 55 for slot 0, **TS2 data** D7 55 7F 5F F7 F5 for slot 1 | 0x04 | 0x30 |

- 0x10 starts from 0x6A, so simplex gives 0x6A / 0x6B and repeater **0x6E / 0x6F**. **Bit 0 is the channel's
  timeslot flag** (high for the bit, medium that 0 = TS1).
- The page-1 sync write is a 6-byte block at page-1 register 0x04. The boot init loads the same MS-sourced data sync
  there.
- **Color code: 0x1F = CC << 4**. It is rewritten with each voice burst A and, in direct-TDMA mode, with each data
  burst.
- One option bit sets **0x5C = 0x10** and **0x41 bit 3** together, else 0x5C = 0x00 and bit 3 clear (high for the
  pairing, low for which setting it is; default clear, medium).
- The voice transmit code also has a fourth mode value, not set by the channel load. Direct-TDMA was not traced in
  depth (medium-low for its details).

**HR_C6000 state on a DMR channel (stock), for comparison** (high for the values):

| Register | DMR value | Notes |
|---|---|---|
| 0x01 | 0xF0 | init, never rewritten |
| 0x10, 0x1F, 0x56, 0x5C, 0x5F, page 1 0x04-0x09 | as above | channel load |
| 0x20, 0x21, 0x22 | 0xAA, 0xA3, 0x86 | init (0x22 = 0x26, a 2 ms wait, then 0x86). Not touched on the transmit path |
| **0x26-0x29** | **0x7D, 0x40, 0x7D, 0x40** | one 4-byte block write at boot and after channel changes, for FM and DMR alike (medium for when). While the DMR engine is stopped the block is 0xFE, 0x10, 0xFE, 0x10 |
| 0x34 | 0xA0 | channel load (15.16) |
| 0x36 | 0x00 | |
| 0x40 | **0xC3** idle (receive), **0xE3** transmit enabled | below |
| 0x41 | **0x40** idle (0x48 with the option bit) | bits 7-6 rewritten every slot, below |
| 0x60 | 0x00 | never 0x80 in DMR |
| 0x81 | **0xFF** | FM 0x7D |
| 0xE0 | **0xC9** | LINEIN1 on; MIC_P, MIC_N, LINEIN2 off. Set at channel load, not changed at PTT |
| **0xE4** | **0x33** | channel load; FM gets 0x30. This overwrites the settings value at every channel load, so the mic-gain reading of 15.13 does not hold for the channel-load value (medium) |
| 0x35, 0x45 / 0x46, 0x47 / 0x48, 0x02 / 0x04 | calibration | below |

- **DMR engine start** (at boot and after a channel change; medium for when): 0x00 = 0x3F, transmit queues emptied, then **0x41 = 0x20, 0x40 =
  0xC3, 0x41 = 0x40** (| 0x08 with the option bit).
- **DMR engine stop:** 0x41 = 0x20, 0x40 = 0x03, 0x41 = 0x00, and the 0x26 block becomes 0xFE, 0x10, 0xFE, 0x10.
- Init tables that 15.11 did not reproduce (high for the values, block writes in this order):

| Page, range | Values |
|---|---|
| main, 0x00-0x09 | FF F0 00 00 00 00 00 0B B8 00 |
| main, 0x0D-0x3F | 10 8E B8 68 80 05 00 00 00 00 33 EF 00 01 00 00 FF FF 10 AA A0 01 3B F8 0E 7D 40 7D 40 0B 0B 17 05 04 F0 00 17 05 FF BE 28, then 0x36-0x3D zero, 0x3E = 28, 0x3F = 10 |
| page 1, 0x04-0x09 | D5 D7 F7 7F D7 57 (MS-sourced data sync) |
| page 1, 0x10-0x2F | 69 69 96 96 96 99 99 99 A5 A5 AA AA CC CC 00 F0 01 FF 01 0F 00 00 00 00 10 70 00 00 00 00 00 00 |
| page 1, 0x30-0x3F | 00 00 14 1E 1A FF 3F 50 07 60 00 00 00 00 00 00 |
| page 1, 0x40-0x46 | 00 03 01 02 05 1E F0 |
| page 1, 0x51-0x55 | 00 08 EB 78 67 |
| page 1, 0x60-0xBF | 32 triples (n, 0xEF, 0x00) for n = 0x10 to 0x2F |

  The single-register writes listed in 15.11 then override some of the main-page values.

**Question 1: HR_C6000 writes on the transmit path.**

*At PTT* (high for the writes):
- A simplex channel, or a repeater channel not yet synchronized to its repeater: **0x40 = 0xE3, then 0x41 = 0x40**
  (| 0x08). That is all; nothing is keyed until PC2.
- A repeater channel already synchronized: no write at PTT. The slot task sets 0x40 bit 5 (read-modify-write) at the
  first slot interrupt with a queued burst, and clears it once the queue is empty.
- Direct TDMA: 0x40 = 0xE3 under one channel-state condition, otherwise state flags only (medium-low).
- No AT1846S write and no other HR_C6000 write happens at PTT. 0xE0, 0x34, 0x60, 0x36 and 0x06 are left alone, unlike
  FM (15.14).

*Calls queued at PTT* (high for the structure, medium for the field names):
- **Voice call:** three **voice LC headers** (data type 1), plus a privacy (PI) header (data type 0) when privacy is
  on. Then one voice entry that runs superframes A-F until PTT release, then a **terminator with LC** (data type 2).
- The 9-byte LC is **FLCO** (0x00 group, 0x03 private), **FID** (0x00; 0x10 with privacy or one option), **service
  options**, **destination ID** (3 bytes), **source ID** (3 bytes), most significant byte first. The firmware keeps it
  for the embedded LC and the terminator.
- With talker alias enabled the embedded LC alternates, superframe by superframe, with talker-alias LCs (FLCO 0x04-0x07)
  (medium).
- **Private calls** are preceded by **preamble CSBKs** (CSBKO 0x3D). Their count is settings block 0x04 offset 0x43,
  plus 2 (medium).

*Every slot interrupt (PC0 task), in order* (high for the writes):
1. **Slot tracking.** Simplex, or a repeater not yet synchronized: the slot number toggles at each interrupt (the
   chip's own timing). A synchronized repeater channel: the slot comes from **0x52 bit 2** (medium: it reflects the
   repeater's slot). Here the task also toggles 0x40 bit 5 as above.
2. **0x41 bit 4** is set or cleared from a per-slot receive flag (low on the meaning).
3. If the current slot is the channel's transmit slot and a burst is queued:
   - **Voice burst A:** page 2 at offset 0 ← the 9-byte LC; **0x1F = CC << 4** (0x08 is added in one alternating-LC
     case); **0x50 = 0x08**.
   - **Voice bursts B-F:** **0x50 = 0x19, 0x2B, 0x3B, 0x4A, 0x58**. No page-2 write.
   - **Headers, terminator, CSBK, data:** **0x50 = data type << 4** (PI header 0x00, voice LC header 0x10, terminator
     0x20, CSBK 0x30). Then page 2 at offset 0 ← **24 bytes**: the 9-byte LC or the 10-byte CSBK, zero filled. Direct
     TDMA also rewrites 0x1F.
   - Then **0x41 = (0x41 & 0x3F) | 0x80**.
4. If nothing is queued for this slot: **0x41 = (0x41 & 0x3F) | 0x40**, written only when bit 6 is clear. So 0x41 bits
   7-6 read 10 before a slot the radio sends in, and 01 before a slot it only receives.
5. **Idle stop.** While the queue stays empty, a counter runs. After **3** slot interrupts (a repeater channel not
   synchronized, transmit requested), **5** (any other transmit request) or **13** (no transmit request) the task runs
   **0x41 = 0x20, 0x40 = 0xC3, 0x41 = 0x40** (| 0x08): back to receive.

The 0x50 codes for voice decode as: bits 7-4 the burst (A-F = 0-5), bit 3 voice, bits 1-0 the embedded LC fragment
position (B first, C and D continuation, E last, A and F none). Medium for the field meaning, high for the values.
Another transmit path (not traced) uses 0x50 = 0x68 with a 24-byte page-2 payload.

*Per burst at PC2 and at the TIM3 end:* **no HR_C6000 write** (high). Only the RF steps of 15.16 run.

*At transmission end* (high for the writes):
1. PTT release queues the terminator with LC.
2. After it is sent the queue is empty, so 0x41 gets bit 6 in each slot.
3. The idle stop above then sets 0x40 = 0xC3. On a synchronized repeater channel, the slot task has already cleared
   0x40 bit 5.

**Question 2: calibration in DMR (high).** DMR uses **the same block-0x02 fields as FM**. There are no separate DMR
modulation points.
- **0x45 and 0x46** get the same value, interpolated at the **TX frequency** from the five points (UHF 0x17-0x1B,
  VHF 0xA6-0xAA, 15.14). In DMR it is written **unscaled**: the x1.5 / x0.8 / x0.7 step runs only when the channel is
  FM.
- **0x35:** the three-point value (UHF 0x1C-0x1E, VHF 0xAB-0xAD), written for DMR too.
- 0x45, 0x46 and 0x35 are written on every channel load, not at PTT.
- **0x47 / 0x48** (from 0x27-0x28) and **0x04 then 0x02** (both from 0x16 + 1, or 0 if 0xFF) are written once at boot.
- Apart from these calibration writes, no modulation-related register (0x01, the 0x26 block, 0x47 / 0x48) is
  rewritten on any DMR path.
- The AT1846S deviation register 0x59 is not written in DMR.

**Question 3: AT1846S on DMR transmit (high, from every AT1846S write the firmware makes).**
- **Each burst, at PC2 + 600 µs**, in order:
  - **0x05** (the spur value for the TX frequency);
  - **0x29 / 0x2A** = TX frequency x 16000;
  - **0x11** = 0x3C17 | (calibration 0x204 << 5);
  - **0x58 = 0x800D**;
  - **0x30 = 0x4006**, then **0x30 = 0x4046**.
- **Each burst end:** the DMR receive tune:
  - **0x05** (RX value);
  - **0x11** from calibration 0x203;
  - **0x29 / 0x2A** = RX frequency;
  - **0x30 = 0x4006**, then **0x30 = 0x4026**;
  - **0x58 = 0xBCFD**.
- **Per transmission:** nothing more.
- **On a mode change to DMR only:** 0x44 = 0x0AF9, 0x33 = 0x45F5, 0x58 = 0xBCFD, 0x40 = 0x0031 (15.16).
- **Never written on the DMR path:**
  - 0x3A;
  - 0x41 (written only by the init, 0x060F);
  - 0x42 and 0x43 (written nowhere in the firmware);
  - 0x44 beyond the mode change;
  - 0x4A-0x4E;
  - 0x57, 0x79, 0x7A;
  - **0x59** (written only on FM transmit, so in DMR it holds whatever the last FM transmit or the chip's default left).
- **Compared with FM transmit:** DMR does no 0x3A clear, no sub-audio, no 0x59, and adds the two waits. Compared with
  DMR receive, only the frequency, 0x05, 0x11, 0x58 and the 0x30 bits differ.

**Question 4: timing from PC2.** High for the order and the fixed waits. The AT1846S write times are an estimate from
the firmware's bit-bang delay loop (about 13 µs per I2C bit, about 0.5 ms per 16-bit register write), not measured.

| Step | Time after the PC2 task starts |
|---|---|
| TIM3 armed: ARR 3200 (high power) or 3250 (low power) at 100 kHz, update forced (counter to 0), enabled | 0 |
| PA2 / PA5 low | about 0 |
| TIM7 wait | 0.6 ms |
| TX tune, 7 AT1846S writes, the last one 0x30 = 0x4046 | to about 4 ms (estimate) |
| PC4 high | about 4 ms (estimate) |
| TIM7 wait, then PC6 and PC5 high | about 4.5 ms (estimate) |
| DAC ramp to full power: 40 steps of about 3 µs (high power) or 25 of about 15 µs (low power) | about 4.6-4.9 ms (estimate) |
| TIM3 update, the TX-end task starts | 32.0 ms (high power) or 32.5 ms (low power) |
| Ramp down, 20 steps of about 15 µs | about +0.3 ms |
| PC4 low, PC5 low, RX tune (6 writes), 50 µs, PA2 / PA5 high, 50 µs | about +3 ms (estimate) |

- **What starts TIM3:** only the PC2 task. **Nothing stops it** on the DMR path. Each PC2 re-arms it from zero, and
  after the last burst its further updates are ignored because the "transmitting" flag is clear (medium-high).
- The interrupt-to-task latency of PC2 and of the TIM3 update was not measured.
- **Where the burst sits (inference, low-medium):** the stock firmware holds full power from about PC2 + 4.7 ms to
  PC2 + 32 ms. That window is about 27.5 ms, the length of one DMR burst. So the HR_C6000 probably raises PC2 about
  4-5 ms before its burst starts, and the stock keying fits the burst with little margin. Keying earlier and holding to
  32-32.5 ms covers the same burst.
- **Bench check that settles it:** on the stock firmware, probe PC2, PC4 and the RF envelope during a DMR
  transmission.

**Question 5: repeater wake-up and "repeater answered"** (high for the sequence, medium for the interpretation).

On a repeater channel the call starts only once the radio is synchronized to the repeater. If it is not:
1. **Up to N attempts**, N = settings block 0x04 **offset 0x3D** (0 is used as 1, values above 8 as 8).
2. **Each attempt queues one CSBK, BS Outbound Activation** (CSBKO 0x38). Its 10 bytes are **B8 00 00 00, 00 00 01,
   then the radio's own ID**:
   - the own ID is 3 bytes, most significant first, from settings block 0x04 offset 0x30 (1 if that is 0 or out of
     range);
   - the 24-bit target field holds the constant **1** (the caller passes 0xFFFFFF, but the routine stores 1; high for
     the stored value);
   - then **0x40 = 0xE3, 0x41 = 0x40** (| 0x08).
3. The CSBK goes out on the chip's **own timing**, in the next slot that matches the channel's slot. It is a data burst
   of type CSBK (0x50 = 0x30, payload on page 2) with the **MS-sourced data sync** of page 1, the color code from 0x1F
   and 0x10 bit 2 set.
4. Afterwards the queue is empty, so after **3 slot interrupts** (about 90 ms) the chip is back in receive (0x40 =
   0xC3).
5. The firmware **waits for "repeater answered"** for **270 + 30 x v** ticks, v = settings block 0x04 **offset 0x3C**
   (0 is used as 1). The ticks are most likely milliseconds, so 300 ms at minimum. If the time runs out, it tries again.
6. **"Repeater answered"** is a system interrupt (PC1, 0x82 bit 3, burst received) on a repeater channel that is not
   yet synchronized, with **0x5F bits 1-0 = 1**, **0x51 bits 1-0 = 2** and **0x51 bits 7-4 = 9**. Read as a received
   **Idle** data burst with **BS-sourced sync** (medium). A second path sets the same event from received short-LC
   content (page 2 at 0x2B) when a trunking-type option is on (low).
7. **Synchronization.** The slot task then reads 0x52 bit 2 at each slot interrupt. When the last four values
   alternate (1010 or 0101), the radio counts as synchronized to the repeater's slots. The firmware waits for this with
   a second time-out (its value was not traced) and then admits the call.
8. N attempts without an answer, or the second time-out, end in the **"no repeater" result**.

Once synchronized, PTT queues the call directly and the slot task drives 0x40 bit 5.

**Question 6: payloads (high for where, medium for who builds what).**
- **Voice:** 27 bytes (three AMBE+2 frames) written to the **voice port, command 0x03, address 0x00** (15.13). The
  encoder task writes them. It is woken by the I2S receive DMA every 10 ms (80 samples) and writes one burst per three
  20 ms frames (every 60 ms). It is **not** triggered by PC0 or PC2. The firmware writes no voice to page 2.
- **LC and CSBK:** built by the firmware as unencoded bytes and written to **page 2 at offset 0**:
  - the 9-byte LC at voice burst A, used by the chip for the embedded LC;
  - 24 bytes (LC or CSBK, zero filled) for header, terminator, CSBK and data bursts.

  The chip adds the CRC, FEC, slot type and sync (medium, see above).
- The privacy paths and the channel load also make 27-byte writes with an extended command (**0x42 / 0x46**, 16-bit
  address **0x0495**); with privacy off the channel load fills them with zeros (low; not on the plain voice path).

**Points to check against a clean implementation (inference from the stock values above, medium).** Where the stock
DMR set-up differs from the clean-side set-up described for this analysis:
- **Page 1 0x04-0x09 = MS-sourced data sync**, and the other page-1 init tables.
- **0x26-0x29 = 7D 40 7D 40** written as a block (not 0x26 = 0xFD).
- **0x81 = 0xFF**, **0xE4 = 0x33**, **0x56 = 0x00**, **0x5F = 0xC0** on a repeater or simplex channel.
- **0x10 bit 0** set to the channel's timeslot.
- The per-slot **0x50 / page 2 / 0x41 bits 7-6** sequence.
- **0x40 = 0xE3** to request transmit and **0xC3** to return to receive.
- No use of 0x60.
- The keying window relative to PC2 above.

**Not determined in this pass:**
- the exact lead of PC2 before the burst, and the RTOS latencies;
- the RTOS tick unit and the second wake-up time-out;
- the meaning of 0x10 bit 1, 0x1F bit 3, 0x41 bits 3-5 and 0x00 = 0x3F;
- whether the slot number at a slot interrupt names the slot just starting or the next one;
- the direct-TDMA details;
- the 0x50 = 0x68 path.

### 15.18 Receive audio to the MCU (V02.02.023)

Same method as 15.10-15.17: static reading of the stock firmware's own peripheral, GPIO and chip-register accesses.
The question behind this pass: does any audio-band copy of the FM receive signal (AT1846S audio or discriminator)
reach an MCU input, so that a software demodulator could sample it at 8 kHz or more. **Short answer: no.** The stock
firmware never samples receive audio in the MCU, and PA3 is a slow level detector, not an audio input (details and
confidence below).

**ADC usage, complete.** Only **ADC1** is used: no access to ADC2, ADC3 or the analog watchdog was found, and no DMA
stream or timer is tied to an ADC (high). Set-up, done once at boot:

| Item | Stock setting | Confidence |
|---|---|---|
| Analog pins | PA0, PA1, PA3 only (15.5) | high |
| Common | independent mode, prescaler /2 (42 MHz ADC clock from the 84 MHz APB2; above the F405's 36 MHz rating), no DMA mode | high |
| ADC1 | 12-bit, right aligned, single conversion, scan off, continuous off, no external trigger (software start only), one regular conversion | high |
| Per read | one shared routine, under an RTOS mutex: select the channel as regular rank 1 with a **3-cycle sample time**, software start, wait for end of conversion, return the raw count | high |

Callers of that routine: channel 0 (volume knob, 15.10), channel 1 (battery: a periodic read every 100 ms, and a
4-sample average on a factory screen), channel 3 (PA3, below). No other channel number is ever passed (high).

**PA3 / ADC1_IN3: the VOX level detector.**
- **Rate:** the key task (10 ms loop, 15.15) runs a block every 10th pass, i.e. **every 100 ms**. That block reads the
  battery and then, if allowed, takes **one PA3 conversion**. No averaging, peak hold or filtering is applied to the
  readings in software (high). About the first second of evaluations after start-up is skipped (medium).
- **Use:** the raw count is compared with **one threshold picked from a 9-entry table by the VOX level setting**:
  244, 336, 509, 668, 1078, 1305, 1497, 1789, 2084 counts (0.20 to 1.68 V at 3.3 V full scale). These values are in
  the image, not the calibration data (high).
  - **Above the threshold on two consecutive evaluations** (about 200 ms), and with no PTT or other transmission
    running, the firmware passes its transmit-permission check and raises a "VOX key" event (high).
  - **Below the threshold:** a hang counter counts evaluations. When it reaches the **VOX delay setting** (in 100 ms
    units), a "VOX release" event ends the transmission. A DMR-specific variant clears a flag instead (medium).
  - Any reading above the threshold resets the hang counter.
- **When it runs:** only with VOX enabled in the settings, in FM and DMR alike. The firmware does not start VOX while
  a PTT transmission or a DMR receive state is active (medium for the flag names). **The whole VOX evaluation is
  skipped while the speaker amplifier is on** (the amplifier routine of 15.10 sets the flag tested here; high). So the
  stock firmware never reads PA3 while the radio is sounding receive audio, tones or prompts.
- **Factory screen:** one factory/calibration screen does one PA3 conversion and shows the raw count as a "current
  value". Before the read it writes PA13's output bit high; PA13 stays in its debug function (15.12), so that write
  has no effect on a genuine unit (high for the sequence; low on what PA13 was meant to switch, possibly a mic-bias
  enable on another board revision).
- No tone, CTCSS, DCS, DTMF or two-tone decoding uses PA3 or any ADC reading (high).

**What PA3 carries (inference).**
- **A rectified and smoothed level, not raw audio** (medium-high). Reasons:
  - the firmware's use: one 3-cycle sample every 100 ms against a fixed threshold only works on an envelope;
  - the bench readings (RadioFoundry, debug link): about 0 counts at rest, so the line has no mid-rail bias as an
    AC-coupled audio input would. With monitor noise on the speaker it read a steady 545-744 counts (mean 633, standard
    deviation 50) at about 10 reads per second, where random samples of a raw waveform would spread down to zero.
- **Source: the microphone** (VOX), most likely after a mic amplifier and a peak or average detector (medium).
- **Why it follows receive audio on the bench** (medium-low): it rose only while the speaker was sounding (squelch
  open, or monitor). This is speaker sound reaching the microphone, acoustically or through shared ground or bias
  wiring. The stock firmware's suspension of VOX while the amplifier is on fits exactly that coupling.
- **Bench checks that settle it:**
  - Squelch closed: speak or blow into the microphone and watch PA3 rise.
  - Monitor noise playing: mute the amplifier (PB8 high), keep the AT1846S audio on, and watch PA3. If it falls to
    about 0, the receive-audio content came through the speaker.
- **For a demodulator, PA3 is unusable either way:** its bandwidth is that of an envelope detector (tens of hertz at
  most), and its source is the microphone.

**Other paths from the receiver to the MCU (question 2).** None carries receive audio as samples (medium-high overall):

| Path | Stock use | Carries audio? | Confidence |
|---|---|---|---|
| TIM3 CH3 input capture on PB0 | period of the AT1846S sub-audio output, for CTCSS/DCS (15.12) | no: a logic-level tone signal | high (use), medium (source) |
| PB1 | AT1846S carrier / squelch output, polled (15.10) | no: logic level | high |
| AT1846S 0x1C | tone-compare flags at carrier detect | no | high |
| AT1846S 0x7E | **DTMF decoding is done in the AT1846S**: the carrier poll reads this register every fifth pass, keeps the 4-bit code when the "valid" bit (bit 4) is set, and collects up to five digits | no | high (reads), medium (meaning) |
| AT1846S 0x1B | RSSI read | no | high |
| EXTI | only EXTI0-2 on PC0-PC2 (HR_C6000 interrupts, 15.13); no other port or line is routed | no | high |
| Other timers | TIM4 1 ms tick, TIM5 DMR slot timer (update interrupt only), TIM6 tone/prompt tick, TIM7 microsecond delay; no other capture channel | no | high |
| I2S3 receive (codec ADC) | microphone PCM for the AMBE+2 encoder (15.13, 15.17) | not FM receive audio, below | medium-high |
| Recordings | AMBE+2 frames only (11.7) | no FM audio | high |

- **I2S3 in FM receive.** At FM squelch open the stock firmware clears HR_C6000 0xE0 bits 6, 5, 2, 1 (15.10, 15.12).
  That disables **every** codec input: LINEIN1, LINEIN2, MIC_N and MIC_P. So while FM receive audio plays, the codec
  ADC, and therefore I2S3 receive, carries nothing. At squelch close only LINEIN1 is enabled. What LINEIN1 and LINEIN2
  are wired to on this board is unknown. The stock code never treats either as receive audio (medium).
- The STM32F405 has no analog comparators.

**PB1 (question 3).** Restating 15.10 and 15.12 with this pass (high):
- An **input with pull-up**, never configured as an output, and no ADC use (its ADC1_IN9 function is not selected).
- The carrier poll reads it as a logic level: high on about four consecutive polls = carrier detect. That starts the
  TIM3 tone capture and the squelch-open path; low = carrier lost.
- It switches nothing itself. Its source is most likely the AT1846S squelch output enabled by 0x1F = 0x1001 (medium).
- The bench readings fit this: high (about 2.7 V) only above the AT1846S's own squelch threshold (0x49), and low
  with the squelch forced open, since the firmware's monitor or forced open does not change the AT1846S comparator.

**Audio to the speaker that bypasses the HR_C6000 codec (question 4).** None is driven by the MCU (high):
- **DAC:** channel 1 (PA4) is set up with a software trigger as the PA power-control ramp (15.10, 15.14).
  **Channel 2 is explicitly disabled at init**, and PA5 is the VHF receive-path GPIO (15.10). The DAC never writes
  an audio waveform.
- **No timer runs in PWM output mode** (TIM3 is input capture, 15.12), and no GPIO is toggled at audio rate.
- Beeps, key tones and voice prompts go as PCM over the control bus into the HR_C6000 page-3 buffer, then out of the
  codec's LINEOUT2 (15.13).
- The AT1846S tone generator is used only for the sidetone of a tone being transmitted (loopback, 15.12).
- FM receive audio itself takes the AT1846S audio output, the PE15 switch and the amplifier (15.10). This is the only
  non-codec route to the speaker, and it is analog, not MCU-driven (medium for the routing, as in 15.10).

**Consequences for sampling receive audio in the MCU (inference).**
- No stock-wired MCU input carries receive audio or the discriminator. An ADC route therefore needs a **hardware
  change**: a wire from the AT1846S audio / baseband line to a spare ADC-capable pin, through a coupling capacitor, a
  mid-rail bias divider and an anti-alias RC (medium-high).
- **Where to tap:** the line the HR_C6000 takes its receive baseband from in DMR mode, where the stock firmware sets
  AT1846S 0x58 = 0xBCFD, is the likeliest flat (unfiltered, not de-emphasized) discriminator signal on the board.
  The FM-mode audio after 0x58 = 0x8400 and the 0x44 volume is filtered and de-emphasized (low-medium; the board
  traces are unknown).
- **Pin choices:**
  - PA3 itself, if the VOX detector output is lifted from it;
  - **PC3** (ADC123_IN13), which the stock firmware never configures (15.1). Its board connection is unknown, and the
    bench read it at 4095.
- **The ADC itself is free for this use:** the stock firmware uses no ADC DMA and no timer trigger, so ADC2 or ADC3
  (or ADC1 with a timer trigger and DMA2) could run at 8 kHz or more. Use an ADC clock prescaler of at least /4, not
  the stock /2.
- **A no-modification check worth one bench session** (low prior): with the HR_C6000 in its DMR-style state and the
  squelch open, enable LINEIN1 or LINEIN2 (0xE0 bit 6 or 5) and look at the I2S3 receive samples. If either input is
  wired to the AT1846S audio, receive audio would arrive at 8 kHz with no hardware change. Nothing in the stock code
  suggests this wiring.

#### VOX path (follow-up)

Question behind this pass: does the stock firmware switch anything on for VOX besides sampling PA3? Bench under
RadioFoundry (FM receive, squelch closed, amplifier off, HR_C6000 0xE0 with LINEIN1 set): PA3 read 5-9 counts quiet
and about 20 counts with loud speech close to the radio, far below the stock thresholds (244 counts at the most
sensitive level). With speaker noise playing it read 545-744.

**What the stock firmware does for VOX: nothing beyond the PA3 reading** (high).
- The VOX on/off setting is a per-channel option, copied into the settings at every channel load. The menu item, the
  quick-toggle key and the channel load only store the bit, save it to flash, show a prompt or icon, and restart
  the hold-off counter below. None of them writes a GPIO, an HR_C6000 or AT1846S register, a timer or the DAC.
- The bit is read in one place that matters: the 100 ms VOX evaluation. That evaluation calls only the ADC read of
  channel 3. It drives no pin before or after the conversion.
- So the stock receive state is the whole VOX state. With the squelch closed that is (15.12, 15.17): HR_C6000
  0xE0 = 0xC9 (MCU control, LINEIN1, LINEOUT2 while the volume is above zero, I2S slave; MIC_P, MIC_N and LINEIN2
  off), 0xE1 = 0x0F, 0xE2 = 0x06, 0xE3 = 0x52, 0xE4 = 0x30 after an FM channel load, 0xE5 = 0x1A; AT1846S 0x30 with
  receive on and bit 7 (mute) set; amplifier off (PB9 low, PB8 high); PE15 high in FM. Nothing changes when VOX is
  turned on.
- **Hold-off:** the evaluation counter is cleared at squelch close (after the amplifier goes off), at the end of a
  tone or prompt, and when VOX is turned on. The next 10 evaluations (about 1 s) are skipped. Together with the
  amplifier-on skip of 15.18, the firmware keeps VOX blind while the speaker sounds and for about 1 s afterwards
  (high). This means the designers expected speaker output to show on PA3.
- **Gating** (medium for the flag meanings): VOX also waits while a PTT transmission runs, while one other
  radio-state flag is set and in one channel or mode state. During a VOX-started transmission it keeps evaluating,
  so that the release can fire.
- **VOX transmit = PTT transmit:** a VOX key posts the same "PTT pressed" event as the PTT key (and "released" at the
  end), after the same transmit-permission check. The transmit path is then the ordinary FM or DMR one of 15.14 /
  15.17 (high for the event, medium-high that nothing downstream tells them apart).
- **PA13:** the transmit paths and the factory PA3 screen write PA13's output bit (high on transmit, low at the end).
  The DM-1701 uses PA13 as its microphone power switch, so this is most likely inherited code. On this radio PA13 is
  never configured as a GPIO (no GPIO init and no direct port-register access for it was found), so it keeps its
  SWDIO function and reset pull-up under both the stock firmware and RadioFoundry. It is not the difference (high
  for the configuration, low for what the board wires to it).

**The AT1846S's own VOX is not used** (high). AT1846S 0x30 is only ever changed in bits 7 (mute), 6 (TX), 5 (RX)
and 11. 0x41 is written once at init (0x060F) and 0x42 never. The only AT1846S registers ever read are 0x1B (RSSI),
0x1C (tone flags at carrier detect), 0x40, 0x7A and 0x7E (DTMF). No status bit is polled for VOX.

**What PA3 is wired to: not settled by the firmware or MD1702-tools** (MD1702-tools has nothing on VOX, PA3 or the
microphone). Two readings fit the stock code:
- (a) **Microphone level detector** (the DM-1701 and MD-380 pattern, where PA3 is the mic level). The speaker reaches
  it acoustically. Against: loud speech gave about 20 counts where the stock firmware's most sensitive threshold is
  244 (low-medium).
- (b) **Level detector on the audio line into the speaker amplifier** (the AT1846S audio after the PE15 switch,
  and/or HR_C6000 LINEOUT2). In this reading receive audio shows on PA3 electrically, which is why the firmware
  blanks VOX while the amplifier is on and for 1 s after. The microphone would then reach PA3 only through the
  codec's LINEIN1-to-LINEOUT2 path, which needs a stock setting that is not visible here (low-medium; it fits the
  bench numbers better).

**Bench checks that separate the two:**
1. With monitor noise playing, mute the amplifier (PB8 high, PB9 low) and keep the AT1846S audio on. PA3 stays high:
   reading (b). PA3 falls to about 0: reading (a), acoustic.
2. Squelch closed, amplifier off: toggle HR_C6000 0xE0 bit 3 (LINEOUT2), then bit 6 (LINEIN1), then 0xE3 bit 0 (codec
   DAC-ADC pass-through), each while speaking. If PA3 follows LINEOUT2 or the pass-through, the mic reaches PA3 through
   the codec output.
3. Set the full stock codec state above (0xE1-0xE5 included) before concluding. RadioFoundry's 0xE4 = 0x27 and its
   0xE1 value differ from stock.
4. Quick check under the stock firmware: enable VOX at the most sensitive level and speak at normal distance.
   If it keys, the stock analog state reaches 244 counts with speech and RadioFoundry differs somewhere. If it barely
   keys, PA3 is a weak mic tap on this board.

**For VOX in RadioFoundry:** read PA3 as the stock firmware does (every 100 ms, two readings over the threshold to
key, hang time in 100 ms steps), skip it while the amplifier is on and for about 1 s after. Nothing else needs
switching on according to the stock code. The threshold scale may need to come from the bench rather than the stock
table if check 4 shows the stock radio also reads low (medium).

**Bench under RadioFoundry (2026-11-22), the source RadioFoundry uses instead.** PA3 followed the speaker: 5-9 counts
quiet, about 20 with loud speech, 35-43 with monitor noise and back to 5-9 at once with the amplifier muted
(`dm1702-bringup.md`). The HR_C6000's codec sends the microphone over I2S (SPI3 receive, PC12) in receive as well as on
transmit: with the PCM stream running and nothing routed to the speaker, the left channel read 50-130 rms quiet, 700-1700
rms talking normally and 1200-2500 rms talking loudly, about 20-25 dB over the floor. RadioFoundry's VOX level comes
from that PCM (`platform/stm32f4/hrc/i2s_pcm.c`, the meter), not from PA3.

### 15.19 GPS (V02.02.023)

Same method as 15.10-15.18: static reading of the stock firmware's own GPIO, USART, NVIC and settings accesses,
cross-checked against the module's public command set (CASIC "$PCAS" sentences of the ATGM336H). Question behind this
pass: how the stock firmware powers and reads the GPS module, which RadioFoundry leaves untouched (on the bench under
RadioFoundry, PA10 reads a static low, as from an unpowered module). **Short answer: PD9 high powers the module, NMEA
arrives on USART1 RX (PA10) at 9600 8N1 by interrupt, and the firmware sends a fixed set of "$PCAS" configuration
sentences on PA9 once at boot.** This closes 12 item 11 and corrects 15.6 on the K1 jack.

**Whether the radio has GPS at all** (high). A feature flag is built at boot from the configuration block in internal
flash sector 1 (1.3): bit 1 of the byte at offset 0x83 and bit 1 of the byte at offset 0x93 must both be set. On the
owner's unit both are set. With the flag clear the firmware never configures USART1, never drives PD9 and never runs
the GPS code. The block is read-only for RadioFoundry (1.3), so a port that wants the same gate reads these two bits;
a port for the owner's unit can also simply assume the GPS is fitted.

**The GPS setting** (high for the use, medium for the location). "GPS On/OFF" is one bit in the radio settings: bit 0
of offset 0x200 in the configuration block of the codeplug (block 0x04, 11.2). It is loaded at boot only when the
feature flag is set. The menu item flips it, saves it, and calls the on/off routine below.

**Power: PD9, active high** (high for the pin, the level and the sequence; role inferred, see below).

| When | PD9 | USART1 |
|---|---|---|
| Early boot (15.1 pin table) | output, low | not yet configured |
| Peripheral bring-up, feature flag set | low | configured and enabled, RXNE interrupt on |
| Late boot, after the settings load and the start-up screen, feature flag set | **driven high regardless of the setting** | enabled |
| About 200 ms later (an RTOS delay, plus screen drawing time) | high | the six configuration sentences below are sent |
| Right after them | **high if the GPS setting is on, low if off** | left enabled either way |
| Setting turned on at run time | **high** | RXNE interrupt on, USART enabled |
| Setting turned off at run time | **low** | RXNE interrupt off, USART disabled |

- No delay, retry or resend follows a run-time switch-on: the firmware just raises PD9 and starts listening (high).
- PD9 is the only line the GPS code drives. No reset, ON/OFF, wake or backup-supply pin of the module is touched, and
  no other GPIO changes with the setting (high).
- PD9 is a push-pull output (15.1). A high level that switches the module on fits either a regulator enable or a
  transistor high-side switch on the module's VCC; the binary can't tell which (low). PD9 should come off the list of
  unidentified outputs in 15.8: it is safe to drive, and driving it high only powers the GPS (medium-high).
- The battery-save mode (the firmware drops the PLL to a lower clock) disables USART1 while it lasts and enables it
  again on the way back, because the baud divider is only right at the full clock. PD9 is not touched, so the module
  stays powered in battery save (high).
- Bench reading under RadioFoundry (PA10 static low) fits this: RadioFoundry leaves PD9 low, so the module is off
  (medium).

**UART** (high).

| Item | Stock setting |
|---|---|
| Peripheral | USART1, PA9 = TX (MCU to module), PA10 = RX (module to MCU), both AF7 push-pull |
| Format | 9600 baud, 8 data bits, no parity, 1 stop bit, no flow control, receiver and transmitter on |
| Receive | RXNE interrupt (USART1 IRQ, NVIC preemption priority 1, subpriority 0); no DMA |
| Transmit | polled (wait for TXE, write one byte), from task context |
| PA10 pull | not set deliberately (the init leaves that field undefined); the module drives the line, so no pull or a pull-up both work |

- **USART1 serves only the GPS** (high). Every access to it is in the GPS code, the boot init (made only when the
  GPS feature flag is set), and the battery-save clock switch. There is no serial programming, debug console or K1
  accessory protocol on it; programming is over USB (9). So nothing switches the UART between the GPS and the K1 jack,
  and 15.6's "K1 jack and/or GPS" resolves to the GPS. Whether PA9/PA10 also reach a K1 pin on the board is not
  decided by the firmware.
- No other USART or UART is brought up anywhere in the image (high).

**What the firmware sends** (high for the bytes, medium for the meanings, which come from the public CASIC command set).
Once per boot, only when the feature flag is set, with the module just powered as above, in this order, each sentence
followed by CR LF, back to back (about 100 bytes, about 100 ms at 9600):

1. `$PCAS05,2*1A`: NMEA protocol version / dialect, value 2.
2. `$PCAS00*01`: save the current configuration to the module's flash.
3. `$PCAS03,2,0,0,0,1,2,0,0,0,0*03`: sentence output rates in the order GGA, GLL, GSA, GSV, RMC, VTG, ZDA, ANT, DHV,
   LPS. So GGA every second fix, RMC every fix, VTG every second fix, everything else off.
4. `$PCAS00*01`: save.
5. `$PCAS04,3*1A`: constellations GPS plus BeiDou.
6. `$PCAS00*01`: save.

No baud change (`$PCAS01`), update-rate change (`$PCAS02`) or restart (`$PCAS10`) is ever sent. The send routine
waits until no incoming sentence is half received before it transmits. Nothing is sent when the GPS is switched on at
run time: the configuration lives in the module's flash after the first boot (medium). For a re-implementation the
sequence is optional on a module the stock firmware has already configured; sending items 3 and 5 without the saves
avoids rewriting the module's flash on every boot.

**1PPS and other module pins** (high that the firmware doesn't use them). No EXTI line besides PC0-PC2 (the HR_C6000,
15.13, 15.18) and no timer input capture besides TIM3 CH3 (15.12) is set up, and no GPIO is polled for a pulse. So the
stock firmware uses no 1PPS, and whether the module's 1PPS reaches an MCU pin at all is not decided by the binary.

**Receive and parsing** (high for the structure, medium for the names of the stored fields).
- The interrupt reads each byte (and clears an overrun by reading the data register). A sentence starts at `$` and
  ends at LF or after 150 bytes; bytes outside a sentence are dropped. A finished sentence wakes a GPS task, which
  copies it into a 1 KB ring buffer; the 10 ms key task (15.15) parses what the ring holds on each pass.
- The checksum after `*` is verified for every sentence that is used. Only three sentence types are parsed, each
  accepted with the talker `GP`, `BD` or `GN`:
  - **RMC:** if field 2 (status) is `A` and the checksum matches, the whole sentence is kept verbatim as the last fix
    and a "fix valid" flag is set; otherwise the flag is cleared. A change of the flag redraws the GPS status icon.
    The GPS screen's "Latitude:" and "Longitude:" most likely come from this stored sentence (low; not traced).
  - **GGA:** field 7 (satellites in use, two digits) and field 9 (altitude, as text).
  - **VTG:** field 7 (ground speed in km/h, as text).
- **Position reports:** with a valid fix, the stored RMC sentence, its talker rewritten to `$GPRMC`, is sent as a DMR
  data message. The destination and an automatic interval come from the selected "GPS system" record in the codeplug
  (block 0x04, 0x500-0x5FF, 11.2; the interval field counts 30 s units, zero = no automatic report) (medium).

**For RadioFoundry** (inference from the above):
- Configure PD9 as a push-pull output and drive it high to power the GPS, low to switch it off. Leave it low when the
  GPS setting is off, as stock does.
- Bring up USART1 on PA9/PA10 (AF7) at 9600 8N1 and receive by interrupt or DMA. Allow some hundreds of milliseconds
  after PD9 goes high before expecting sentences (stock waits at least 200 ms before talking to the module; the
  module's own start-up time is in its datasheet).
- Expect GGA, RMC and VTG only if the stock configuration is still in the module (RMC every second at the module's
  default 1 Hz fix rate, GGA and VTG every two seconds). A module never configured by stock, or reset to factory
  defaults, sends its default set (more sentence types) at the same 9600 baud.
- The quick bench check: drive PD9 high and watch PA10 leave its static low and toggle within about a second.

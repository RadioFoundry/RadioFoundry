<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
# AnyTone BT01 hardware

The Bluetooth hand mic of the AT-D578UV: what its RadioFoundry firmware (`boards/bt01`) drives, and what was read from
one mic. **[live]**: read from a running mic over the debug link. **[fw]**: confirmed by RadioFoundry's firmware working
on it. A fact without a mark isn't established.

## 1. Processor

| | | |
|---|---|---|
| Core | Cortex-M4 r0p1 with FPU (CPUID 0x410FC241) | [live] |
| Chip | Artery AT32F403A: DEBUG IDCODE 0x70050345. It has the GD32F30x platform's register map (`MCU := at32f403a`) | [live] [fw] |
| Flash | 1024 KB (flash size register) | [live] |
| SRAM | 96 KB (user system data EOPB0 = 0xFF) | [live] [fw] |
| Clock | 12 MHz crystal, PLL to 120 MHz, USB's 48 MHz from it | [fw] |
| Unique ID | 96 bits at 0x1FFFF7E8 | [live] |
| Readout protection | On (FAP = 0xFF): a debug probe can't read the flash, and taking the protection off erases the chip | [live] |
| SWD | PA13 and PA14 have other jobs on the board (section 3), so SWD answers only until the firmware takes them, 1.5 s after a start | [fw] |

## 2. Flash

| Address | Size | Contents |
|---|---|---|
| 0x08000000 | 16 KB | The bootloader with the update mode. Nothing writes it |
| 0x08004000 | 16 KB | RadioFoundry's BL2 ([boot/README.md](../../boot/README.md)) |
| 0x08008000 | to 0x08080000 | The application |
| 0x08080000 | 256 KB | The staging area of an update |
| 0x080C0000 | 252 KB | Each radio's menus as they last came (`boards/bt01/mcache.c`) |
| 0x080FF000 | 4 KB | The mic's settings (`boards/bt01/settings.c`) |

The second bank starts at 0x08080000: the program goes on running while a sector there is erased [fw].

The update mode: hold PTT and PF3, press the power key, keep holding until the LED blinks red. It is a USB serial port
2E3C:5740 that speaks the AT-D578UV's update protocol, answers the model name `BT-MIC`, and writes from 0x08004000 up
only [live].

## 3. Board

| Function | Pins | |
|---|---|---|
| Panel | 2.2 inch, 240 × 320, ST7789V commands, 8-bit 8080 bus: PB0-7 data, PB8 read, PB12 select, PB13 reset, PB14 data/command, PB15 write. Its memory reads back | [fw] |
| Backlight | PA5, DAC channel 1 | [fw] |
| Bluetooth module | USART2, PA2 and PA3, 115200 baud; PA7 its supply. It answers `AT+VER?` with `12SE_AQQX_V10005` | [live] [fw] |
| Radio's cable | USART1, PA9 and PA10, 115200 baud | [fw] |
| USB | PA11 and PA12, full speed; the D+ pull-up is the USBD core's own | [fw] |
| Keys | Rows PB4-7 (the panel's data lines between accesses), columns PC0-3; CH+ from PC0 to ground; CH-, PF1, PF2 and PF3 on a resistor ladder at PA6 (ADC 6) | [fw] |
| PTT | PC5 or PA14, low while pressed | [fw] |
| Power key | PA0, high while pressed | [fw] |
| Power latch | PA15, high keeps the mic on | [fw] |
| LED | PC12: high red, low green, floating off | [fw] |
| Speaker amplifier | PA8, low is on | [fw] |
| Audio enable | PA13, high | [fw] |
| Noise reduction chip | In the microphone's path. Its bus and commands are still to be measured | |
| Battery | PA1 (ADC 1) behind a divider. A divider by two gives 4.18 V at a full charge; not checked with a meter | [live] |
| Not identified | PC4 (ADC 14), 2970 to 3210 counts | [live] |

The battery's readings, from one mic linked to a radio: about 2590 counts at a full charge or on USB power; it ran 38
hours and stopped at 2060 to 2070. The percentage is the share of that run still to go (`boards/bt01/batt.c`) [live].

Voice doesn't pass through the processor: over Bluetooth it goes between the microphone and the Bluetooth module.

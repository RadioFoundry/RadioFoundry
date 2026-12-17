<!-- SPDX-License-Identifier: MIT -->
# AnyTone BT01 hand mic: hardware facts

Collected 2026-12-09. **[live]** = read from a running mic over our debug link. **[fw]** = confirmed by our
own firmware working on it. **[stock]** = read in the stock V1.03 image. **[guess]** = inference.

## MCU

| | | |
|---|---|---|
| Core | Cortex-M4 r0p1 with FPU (CPUID 0x410FC241). The FPU is already enabled when the app starts (CPACR 0x00F00000), so the bootloader turns it on | [live] |
| Chip | **Artery AT32F403A** family. DEBUG IDCODE 0x70050345. Artery's USB block (ACC calibration at 0x40015800) and F1-style register map | [live] [fw] |
| Part number | Probably AT32F403ARGT7 (LQFP64): only ports A-C are used. The exact part needs IDCODE 0x...345 matched against Artery's table, or a look at the chip | [guess] |
| Flash | **1024 KB** (flash size register) | [live] |
| SRAM | 96 KB (the USD extended-option byte EOPB0 = 0xFF, the 96 KB setting, by Artery's manual). Stock's stack top is 0x2000CDD8; our firmware runs in the first 48 KB | [live] [guess on the EOPB0 meaning] |
| Clock | 12 MHz crystal, PLL ×10 = **120 MHz** (the same as stock); USB 48 MHz from it with ACC | [fw] |
| Unique ID | 96 bits at 0x1FFFF7E8 (per chip) | [live] |
| Readout protection | **ON**: FAP = 0xFF (0xA5 is off). A debug probe can't read flash; removing it erases the chip | [live] |
| SWD pins | PA13/PA14 are used as GPIO by stock (audio enable, second PTT) after start-up, as in our firmware (after 1.5 s). So SWD only works from reset | [stock] [fw] |

## Flash layout and space

| Region | Size | Contents |
|---|---|---|
| 0x08000000-0x08003FFF | 16 KB | AnyTone's bootloader (update mode). SP 0x20001F88, reset 0x08000271. Save yours with `dump_bootloader.py` (keep it local, never commit it) |
| 0x08004000- | 1008 KB | the app. Stock V1.03 = 623,720 B (62 %); ours (build 13) = 49,440 B (5 %) |

RAM use: stock up to ~51.5 KB (stack top 0x2000CDD8). Ours: 10.8 KB fixed + ~1.4 KB stack, of 48 KB set aside.
External: an **8 MB SPI flash**, bit-banged (PB9 select, PC9/PC10), with stock's icons/fonts (~7.3 MB) and settings at
0xFE0000 [stock]. We don't touch it.

## How it gets new firmware

- **Not ROM DFU**: AnyTone's own bootloader in the first 16 KB. Hold **PTT + PF3**, then power: it enumerates as a USB
  CDC port **2E3C:5740** (Artery's VCP IDs) and takes the same protocol as AnyTone's radios (`UPDATE`, identify = model
  `BT-MIC`, 32-byte frames at 0x08004000+, finish). RadioFoundry's `tools/rfoundry/rfoundry/anytone.py` writes it
  as-is: 48 KB in 2.2 s [live].
- It writes only from 0x08004000, so the bootloader can't be damaged this way, and stock V1.03 always goes back on.
- The AT32 ROM bootloader (BOOT0) wasn't tried; whether BOOT0 is reachable on the board is unknown.
- Gotcha we hit: the WSL arm-gnu-toolchain 13.3 install has no Cortex-M multilibs, so newlib came in ARM mode and
  every build crashed at its first memcpy. Our build links `-nostdlib` with its own small libc.

## Our debug link on the mic

Our firmware speaks RadioFoundry's debug link (docs/spec/debuglink.md framing) on its own USB CDC port **1209:0001**:
`rfoundry_debug.py --port COMx version / diag / log --follow / screenshot / key / ptt / peek / crash / support / bt "AT…"`
all work [live]. Memory reads are limited to flash, RAM, ID/option bytes and NVIC/SCB; nothing writes flash.

## Board

| Function | Pins | |
|---|---|---|
| Display | **2.2" 240×320 ST7789-class, portrait as mounted**, 8080 8-bit parallel: PB0-7 data, PB12 CS, PB13 reset, PB14 D/C, PB15 WR, PB8 RD (readback works: screenshots). MADCTL 0x00 = upright | [fw] |
| Backlight | DAC2 on PA5 | [fw] |
| BT module | USART2 PA2/PA3, 115200, PA7 enable. ELET "AGHF" firmware, Broadcom-based; reports `12SE_AQQX_V10005` | [live] |
| Cable (RJ45) link | USART1 PA9/PA10, 115200 | [stock] [fw] |
| USB | PA11/PA12, USB full speed device | [fw] |
| Keys | matrix PB4-7 (shared with display data) × PC0-5, PC13; PTT PC5 (low = pressed); side keys PF1-3 on an ADC (PA6); power key PA0 | [fw] |
| Power latch | PA15 (high = stay on) | [fw] |
| LED | PC12, two colors (high = red, low = green, input = off) | [fw] |
| Speaker amp | PA8 (low = on) | [stock] |
| Audio enable | PA13 | [stock] |
| Noise-reduction chip | In the microphone's path: no voice leaves the mic until it is woken and put in transmit mode. Bit-banged I2C, PC6 clock, PC7 data, address 0x78, both lines low when idle; PC8 (pulled down) high while the chip is awake, so a sleeping chip reads low until woken. Single-byte commands: 0x51 wake (twice, 50 ms apart), 0x50 sleep, 0x10+n level, transmit 0x25 on / 0x26 off, receive 0x23 on / 0x24 off, each mode command twice 1 ms apart. It acknowledges every write (`nr.c`) | [stock] [live] |
| Battery | PA1 (ADC 1), divided by two: 0.01 V = counts x 660 / 4096 + 25 (the 25 not checked with a meter); bars at 3.65, 3.75, 4.00 V, low at 3.40 V. ~2590 counts on USB power | [stock] [live] |
| Unknown analog input | PC4 (ADC 14), ~2970-3210 counts; the stock firmware never uses it | [live] |
| Charger | no firmware control found: a stand-alone charger IC | [guess] |

Voice never passes through the MCU: over Bluetooth the mic's audio goes through the BT module's own codec (HFP/SCO);
the MCU only sets gains and states with AT commands [stock].

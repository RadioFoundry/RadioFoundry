# Radtel RT-4D — hardware notes (clean-room draft)

Status: **draft / bring-up**. Pin facts below are cross-checked between the public
OpenRTX RT-4D port and the vendor image. No source code is copied from either.

## SoC and memory

| Item | Value |
|---|---|
| MCU | Artery AT32F423**CCT7**, ARM Cortex-M4F, 144 MHz |
| Internal flash | 256 KB at `0x08000000` |
| Factory loader | `0x08000000`–`0x080027FF` (10 KB, preserved) |
| Application | `0x08002800`, up to 246 KB (`0x3D800`), `SCB->VTOR = 0x08002800` |
| Internal SRAM | 48 KB at `0x20000000` |
| External SPI NOR | **PY25Q128HA**, 16 MiB, confirmed by reads at 4/8/12 MB |
| LCD | 1.44", 128 × 64 monochrome TFT module, ST7565/UC1701-class controller |
| RF | BK4819 transceiver; BK1080 broadcast FM receiver |
| DMR | **HF6853** baseband (with a BK7252), separate block on UART + audio |
| Battery | 2-cell Li-ion, `BATT1 +7.4V`, divider 300 k / 47 k on `LOWBATT-DET` (PB2) |

## Pin map

GPIO index used by RadioFoundry: `0–31` A, `32–63` B, `64–95` C, `96–127` D,
`128–159` E, `160–191` F.

| Function | GPIO | Index | Notes |
|---|---|---:|---|
| LCD SCK | PB3 | 35 | display bus |
| LCD MOSI | PB5 | 37 | display bus |
| LCD RST | PF6 | 166 | active low |
| LCD CS | PA15 | 15 | active low |
| LCD CD/DC | PB4 | 36 | command/data |
| LCD backlight | PA3 | 3 | PWM capable |
| Red LED | PA13 | 13 | confirmed: GPIOA CLR bit 13 |
| Green LED | PA14 | 14 | confirmed: GPIOA CLR bit 14 |
| PTT | PA12 | 12 | shared with USART6 RX |
| Keypad row 1 | PF1 | 161 | |
| Keypad row 2 | PA8 | 8 | |
| Keypad row 3 | PA9 | 9 | |
| Keypad row 4 | PB11 | 43 | |
| Keypad col 1 | PA0 | 0 | |
| Keypad col 2 | PA1 | 1 | |
| Keypad col 3 | PF0 | 160 | |
| Keypad col 4 | PB0 | 32 | |
| SPI NOR SCK | PB13 | 45 | |
| SPI NOR MISO | PB14 | 46 | |
| SPI NOR MOSI | PB15 | 47 | |
| SPI NOR CS | PB12 | 44 | active low |
| BK1080 SCL | PC13 | 77 | broadcast FM, I2C |
| BK1080 SDA | PC14 | 78 | |
| BK4819 CLK | PB9 | 41 | bit-banged SPI |
| BK4819 DAT | PB7 | 39 | bidirectional |
| BK4819 CS | PB8 | 40 | active low |
| FM power enable | PC15 | 79 | |
| AF mute | PA2 | 2 | |
| Tone audio | PA4 | 4 | |
| TX_DTFM | PA5 | 5 | |
| DIG_RXD | PA6 | 6 | baseband receive |
| DIG_TXD | PA7 | 7 | baseband transmit |
| DIG power enable | PB1 | 33 | |
| Low battery detect | PB2 | 34 | ADC, 300 k / 47 k divider (7.383 : 1) |
| DIG analog switch | PB10 | 42 | |
| DIG analog AF switch | PF8 | 168 | confirmed: GPIOF CLR bit 8 |
| UV APCOUT switch | PA10 | 10 | |
| DCS detect | PB6 | 38 | |
| USART6 TX | PA11 | 11 | programming / host link |
| USART6 RX | PA12 | 12 | shared with PTT |

## Keypad and direct keys (bench-verified 2026-12-16)

The 16-key matrix is driven by KEYOUT1-4 (columns) and read on KEYIN1-4 (rows):

| Column / driven | KEYIN1 / PF1 row 0 | KEYIN2 / PA8 row 1 | KEYIN3 / PA9 row 2 | KEYIN4 / PB11 row 3 |
|---|---|---|---|---|
| KEYOUT1 / PA0 | green MENU/OK (`KEY_MENU`) | `1` | `4` | `7` |
| KEYOUT2 / PA1 | Up (`KEY_UP`) | `2` | `5` | `8` |
| KEYOUT3 / PF0 | Down (`KEY_DOWN`) | `3` | `6` | `9` |
| KEYOUT4 / PB0 | orange/red EXIT (`KEY_EXIT`) | `*` | `0` | `#` |

Three keys sit outside the matrix and each ties a KEYIN line to ground. Their physical
positions were identified with an `RT4D_KEY_PROBE` Development build (raw K1 output `K xx`,
`xx` the key bit index in hex):

| Physical key | Key enum / bit | Probe report | KEYIN line / GPIO |
|---|---|---|---|
| Four-squares/menu-icon key above green MENU/OK | `KEY_F2` / bit 16 | `K 10` | KEYIN1 / PF1 |
| Upper side key below PTT | `KEY_F1` / bit 17 | `K 11` | KEYIN2 / PA8 |
| Lower side key below PTT | `KEY_MONI` / bit 18 | `K 12` | KEYIN3 / PA9 |

PTT is a direct active-low input on PA12, shared with USART6_RX. The key-probe build
temporarily maps the three direct lines in `boards/rt4d/input_rt4d.c` (`KEY_PROBE=y`);
normal builds leave them unmapped until assigned actions, so they do not conflict with
the green MENU/OK long-press actions. The side keys are useful candidates for mode
switch/configuration functions.

## Verified from the binary

### Flash layout (verified)

- The factory loader occupies the first **10 KB**, `0x08000000`–`0x080027FF`
  (five 2 KB sectors), and is preserved.
- The application vector table is at **`0x08002800`**: SP `0x2000BFF0`, reset
  `0x080029E5` (handler at `0x080029E4`).
- `main()` (`0x0801B990`) writes `SCB->VTOR = 0x08002800` (`0x0801B9A4`).
- The image is `251,904` bytes (`0x3D800`); `0x2800 + 0x3D800 = 0x40000`, so it
  fills the remaining 246 KB exactly. There is no vector table at `0x08004000`
  or `0x08005000`.
- The vendor flasher erases the application area and writes the image from
  offset 0, which is relative to `0x08002800`.

### Clock tree (verified)

- CRM base `0x40023800`; clock code at `0x08000B78` (HICK/step setup),
  `0x08000894` (PLL setup), `0x08000D2C` (`crm_pll_config`),
  `0x08000D64` (`crm_sysclk_switch`), `0x080007EC`
  (`system_core_clock_update`).
- PLL source **HICK, 48 MHz** (`crm_hick_divider_select(HICK48_NODIV)`),
  MS = 1, NS = 96, FR field 4 → `/16`, `RCS = 0`.
- `SYSCLK = 48 MHz × 96 / (1 × 16) / 2 = ` **144 MHz**.
- Bus dividers from the clock init: AHB `/1` = **144 MHz**, APB1 `/2` =
  **72 MHz**, APB2 `/1` = **144 MHz**.
- Flash interface (`FLASH->PSR` at `0x40023C00`) = `0x154`: **4 wait states**
  (129–150 MHz), prefetch on. `PWC->LDOOV = 3` (highest regulator setting).
- The PLL is switched on with the CRM automatic step enabled, then disabled.

### Display (verified)

- The panel is a UC1701/ST7565-class 128×64 controller on a bit-banged bus:
  PB3 clock (idles high), PB5 data (MSB first, sampled on the clock's rising
  edge), PB4 command/data (low = command), PA15 chip select (low active),
  PF6 reset (low active).
- Reset: PF6 low, 10 ms, PF6 high, 10 ms.
- Init sequence written as commands (`0x08018434`):
  `E2`, `2C` (5 ms), `2E` (5 ms), `2F` (5 ms), `25`, `81`, contrast,
  `A2`, `C8`, `A0`, `40`, `B0`, `A6`, `AF`.
  The contrast byte is a stored setting plus `0x0D`.
- Address setup (`0x080183D4`): page command `0xB7 - page` (the panel is
  scanned bottom-up), then column high `0x10 | (col >> 4)` and column low
  `col & 0x0F`.
- The frame buffer is 8 pages × 128 bytes = 1024 bytes; start-up clears all
  of it to zero.

### DMR baseband (verified)

- Serial link: **USART3** (`0x40004800`, APB1) at **115200 8N1**, PA6 receive
  at **MUX8** (`USART3_RX`; PA6 MUX7 is `USART3_CTS`), PA7 transmit at
  **MUX7** (`USART3_TX`) (AT32F423 reference manual, port A table).
  Both ends are configured at 115200 in the start-up path
  (`0x08016D36` and `0x08016D3E`).
- Power/reset: after the LCD init, PB1 is driven **low for 200 ms**, then high
  (`0x080066B0`); the transmit ring is pumped from then on.
- Frame format (`0x08003870`):

  | Offset | Field |
  |---|---|
  | 0 | `0x68` |
  | 1 | command |
  | 2, 3 | two command bytes |
  | 4, 5 | checksum, big-endian |
  | 6, 7 | payload length, big-endian |
  | 8 … 8+len-1 | payload |
  | 8+len | `0x10` |

  Total length is `len + 9`.
- Checksum (`0x08017248`): sum of big-endian 16-bit words over the whole frame
  with the two checksum bytes taken as `0xFF 0xFF`, carries folded into 16 bits,
  then one's complement.
- Commands seen: `0x06` (5-byte payload: mode + big-endian 32-bit value),
  `0x0A` (5 bytes: zero + 32-bit value), `0x07`, `0x25`, `0x57`, `0x81`, `0x82`,
  `0x84`; per-command timeouts of 100, 1000 and 3000 ms.
- Power register 0x37: receive `0x1F0F`, transmit `0x1D0F`. The PA is the BK4819's own amplifier (0x70 bit 15 enable,
  0x36 level); there is no external PA pin.
- Bandwidth: register 0x43 `0x3028` (25 kHz) / `0x4048` (12.5 kHz) with 0x4F companions; the stock's filter-coefficient
  tables are factory calibration slots (erased in the image), so RadioFoundry's own values apply.
- PB10 is a driven GPIO (low in the BK4819 set-up branch); its function is not established, so the driver leaves it
  an input until it is.
- Open: none for the link itself. The host link is USART6 on PA11/PA12 at
  MUX8, also 115200.

### Optional HF6853 baseband patch (P25/NXDN)

Stock DMR is handled entirely by the HF6853. A user-supplied patched HF6853
image adds a calibration-mode symbol tap/feeder for the RadioFoundry P25/NXDN
stacks over the same USART3 link. The vendor image
(`FM100B_V1.2.0.24_20251010.bin`, SHA-256 `e4b679d3…`) is a dependency the user
downloads from Radtel and is not redistributed. See
[rt4d-hf6853-patch.md](rt4d-hf6853-patch.md) and
`boards/rt4d/hf6853/README.md`.

### HF6853 PCM audio bridge for P25 voice (AT32 side)

The patched HF6853 carries the microphone to the AT32 as `5F 5F D1 08` frames
(80 bytes of 8 kHz G.711 mu-law per 10 ms) and plays speaker samples sent as
`B5` option 7 mu-law chunks (<=120 bytes per frame; extended ACK carries the
FIFO free byte count). The AT32 side lives in `boards/rt4d/`:

- `audio_bridge.c` — mu-law encode/decode, D1 08 payload decode, B5 opt 7 and
  B5 opt 5 builders.
- `audio_stream.c` — two 10 ms capture frames -> one 20 ms PCM block
  (160 samples in/out), speaker PCM encoded to mu-law and queued in a 40 ms
  ring, pumped in <=80-byte chunks (one per 10 ms frame).
- `audio_service.c` — D1 08 capture queue drain, FIFO free-byte tracking from
  ACKs, B5 opt 5 refresh when the FIFO is full with audio pending.
- `audio_hal.c` — `hal_audio_t` (`board.audio`) for the core: start/stop,
  speaker route, block callback. `status()` polls it after the baseband/air
  service.
- `radio_rt4d.c` binds the transport to `rt4d_baseband_audio_pop` and
  `rt4d_dmr_audio_send_ex`/`rt4d_dmr_audio_query_free`; `air_rt4d.c` sets the
  B5 opt 5 mode (4800/2400) and restores the digital audio route on `tx_off`.

The P25 IMBE decoder/encoder (`CONFIG_IMBE`) needs 3960 B of state. With
`BOARD_P25_VOICE_LEND=y` the board lends the 4 KB storage sector buffer while
a P25 channel runs (`hal_radio_t.p25_voice_acquire/release`); storage jobs and
writes defer on `storage_buffer_busy`, and P25 start fails cleanly if the
buffer is busy. Target build sizes (session-5 clean build): P25+NXDN+IMBE
release 216,900 B flash / 46,768 B RAM; with `CONFIG_DMR_PRIVACY=y
CONFIG_DMR_AES=y` 223,668 B flash / 47,184 B RAM (2,112 / 1,696 B RAM
free; fits the AT32F423's 238 KB app flash / 48,880 B RAM region).
Power-off drain through `voice_overlay` is not yet wired: a power cut while
P25 voice runs refuses the settings save instead of corrupting the buffer.

## Open items

1. ~~**LCD controller and init sequence**~~ — resolved: UC1701/ST7565-class,
   init sequence and addressing recorded above.
2. ~~**DMR baseband framing**~~ — resolved: USART3 at 115200, MUX7 on PA6/PA7,
   `0x68 … 0x10` frames and the checksum are recorded above.
3. **Key names** — confirm the bootloader key id (`menu` is a placeholder).
4. **SPI NOR geometry and protect ranges** — 16 MB total; codeplug/calibration
   offsets still to be mapped.

## Sources

- OpenRTX RT-4D port: public pin definitions and platform descriptor (GPL-3.0).
  Only hardware facts are used here, in prose.
- reference image: vector table, GPIO CLR/TOGR writes, CRM clock code.
- Artery AT32F423 header: peripheral base addresses and register offsets.

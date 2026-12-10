<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# STM32F4 start-up: clocks and the USB core

How the STM32F4 platform (`platform/stm32f4`) sets its clocks and picks its USB core. A board states its crystal and
its USB pins in `boards/<id>/board.mk`; this page says what each choice does. Sources: ST RM0090 (reference manual)
and the STM32F405/407 datasheet. Which radios use which choice: [feature-matrix.md](../feature-matrix.md) and each
radio's hardware page.

## 1. Order

`main()` (`platform/stm32f4/main.c`): the transmitter off, the ROM bootloader check, the watchdog, then
`board_early_init()`, which sets the clocks. The vendor bootloader may leave the HSE and the PLL running, so every
plan starts by switching SYSCLK to the HSI (16 MHz, buses undivided, flash wait states 5) and turning the PLL off.

## 2. Clocks

### 2.1 A known crystal

`HSE_VALUE := <Hz>` in `board.mk`. The board fills a `stm32_clock_t` (its PLL dividers, bus dividers, flash latency,
crystal or bypass) and calls `stm32_clock_init()`. `HSE_VALUE` is a build-time constant for the HAL and CMSIS. A board
may try the other HSE mode (crystal or bypass) when the first doesn't start.

### 2.2 A crystal of unknown frequency

`HSE_VALUE := measured` in `board.mk`, and the board calls `stm32_clock_init_measured(lse)`. The build defines
`STM32_HSE_MEASURED=1`, and `HSE_VALUE` becomes the variable `stm32_hse_hz` (`stm32f4xx_hal_conf.h`), so the HAL's
clock arithmetic follows the measurement. `SystemCoreClockUpdate` in platform and board code maps to
`stm32_core_clock_update()`, which reads the same variable (CMSIS's own copy is built without the HAL configuration
and can't see it).

| Step | What happens |
|---|---|
| 1 | SYSCLK on the HSI, PLL off (section 1) |
| 2 | The HSE as a crystal (HSEBYP 0), HSEON, wait for HSERDY up to `HSE_STARTUP_TIMEOUT` (100 ms) |
| 3 | If it started: measure it (2.3) and round to whole MHz (2.4). If the plan takes it: the PLL from the HSE (2.5), done |
| 4 | Otherwise the same with the HSE as an external clock (HSEON off, HSEBYP 1, HSEON), steps 2-3 |
| 5 | Otherwise: HSE off, the PLL from the HSI with the same plan (M = 16), `fallback` recorded |

A crystal mode that starts on an external clock also measures right, so the order costs nothing when the source is
an oscillator. The PLL from the HSI is within the HSI's accuracy (1 % at 25 °C, wider over temperature), outside USB's
full speed tolerance (0.25 %): USB may not enumerate on the fallback.

### 2.3 The measurement

TIM11 channel 1 captures HSE_RTC, the HSE divided by RCC_CFGR RTCPRE, through TIM11_OR TI1_RMP = 2 (RM0090, TIM10/11
option register): inside the chip, no pin is involved. TIM11 counts at its APB2 clock, the HSI's 16 MHz while SYSCLK
is the HSI with the buses undivided.

| Setting | Value | Why |
|---|---|---|
| RTCPRE | 31 (the largest) | slowest HSE_RTC; RTCPRE is put back afterwards (it only matters to an RTC clocked from the HSE) |
| IC1PSC | /8 | one capture per 248 HSE cycles: 152 timer counts apart at 26 MHz (the polled loop keeps up), 992 at 4 MHz (inside 16 bits) |
| Captures | 1024 after the first | the first may close a partial prescaler count; 10 ms at 26 MHz, 64 ms at 4 MHz |

The sum of the capture differences (each modulo 2^16) is `ticks`; `HSE = 16 MHz × 1024 × 31 × 8 / ticks`, rounded to
the Hz (`stm32_hse_from_capture`, `platform/stm32f4/clock_math.h`). A capture that doesn't come within its spin limit,
or an over-capture flag (a lost capture), fails the measurement (0 Hz).

Accuracy: the quantization is one count in at least 156 000 (under 7 ppm); the result carries the HSI's error, about
1 % at room temperature by the datasheet, up to several percent at the temperature extremes.

### 2.4 Rounding

`stm32_hse_round_mhz`: the nearest whole MHz, kept only when it is 4 to 26 MHz (the HSE crystal range) and the
measurement lies within 1.5 % of it. That takes a whole-MHz crystal with the HSI 1 % off, and refuses the common
crystals that aren't whole MHz (12.288, 14.7456, 24.576 MHz are 1.7 % or more away), whose PLL plan here wouldn't give
48 MHz. A refused value goes on to the next HSE mode, then to the fallback.

### 2.5 The PLL plan

`stm32_pll_plan`: for a source of N whole MHz, M = N, N = 336, P = 2, Q = 7. The VCO input is 1 MHz (RM0090's range
1-2 MHz), the VCO 336 MHz (100-432 MHz), SYSCLK 168 MHz and the 48 MHz clock exactly 48 MHz. The buses: AHB 168 MHz,
APB1 42 MHz (/4), APB2 84 MHz (/2), flash latency 5 wait states (2.7-3.6 V), voltage scale 1.

## 3. The USB core

`STM32_USB_CORE` in `board.mk` (`platform/stm32f4/platform.mk`, `usb.c`). Both run device only, full speed, VBUS
sensing off, on the 48 MHz clock from PLL Q.

| Value | Core | Pins | TinyUSB root hub port |
|---|---|---|---|
| `fs` (default) | OTG_FS, built-in PHY | PA11 (DM), PA12 (DP), AF10 | 0 |
| `hs_fs` | OTG_HS with its built-in full speed PHY | PB14 (DM), PB15 (DP), AF12 | 1 |

The build passes `USB_PORT_RHPORT` (`drivers/usb/usb_port.h`, 0 by default) to the device stack's init and to the
interrupt handler, and TinyUSB's DWC2 driver takes port 0 as OTG_FS and port 1 as OTG_HS. With `CFG_TUD_MAX_SPEED`
full speed, the driver selects the core's full speed PHY (GUSBCFG PHYSEL, GCCFG PWRDWN). For `hs_fs` the ULPI clock
stays off in run and in sleep mode (RCC AHB1ENR OTGHSULPIEN, AHB1LPENR OTGHSULPILPEN), as an external high speed PHY
isn't there. Either way the core is reset before use, as the bootloader may have left it running.

A board whose USB wiring isn't known can offer both as a build option (`board.mk` `BUILD_OPTIONS`, setting
`STM32_USB_CORE` with `=` from the option's value: the Makefile settles options after the platform's file).

## 4. Debug link view keys

A board with a measured HSE gives `board.view_line` the platform's `stm32_clock_view_line` (or calls it from its
own), so the `board` section ([debuglink.md](debuglink.md) 3.7, section 28) carries:

| Key | Meaning |
|---|---|
| `board.clock` | `pll_crystal`, `pll_bypass` (the PLL from the HSE in that mode), `pll_hsi` (fallback), `hsi` (the PLL didn't lock) |
| `board.hse_hz` | the HSE the PLL runs from, whole MHz in Hz; 0 when none |
| `board.hse_measured_hz` | the last measurement against the HSI, in Hz; 0 when no HSE started |
| `board.hse_mode` | the mode of that measurement: `crystal`, `bypass` or `none` |
| `board.hse_fallback` | 1: no usable HSE, the PLL runs from the HSI |
| `board.sysclk_hz` | `SystemCoreClock` |

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32F4 platform services for boards built on it
#ifndef PLATFORM_STM32F4_H
#define PLATFORM_STM32F4_H

#include <stdint.h>
#include <stdbool.h>
#include "stm32f4xx_hal.h"
#include "hal_system.h"
#include "clock_math.h"
#include "temp_math.h"

typedef struct {
	uint32_t hse_hz;
	bool hse_bypass;	// external clock fed in, no crystal
	uint8_t pll_m, pll_p, pll_q;
	uint16_t pll_n;
	uint32_t ahb_div, apb1_div, apb2_div;	// RCC_SYSCLK_DIVx / RCC_HCLK_DIVx values
	uint32_t flash_latency;			// FLASH_LATENCY_x
	bool lse;				// 32.768 kHz crystal fitted
} stm32_clock_t;

// The build's clock profile (platform.mk STM32_SYSCLK_MHZ, clock_math.h; docs/build-config.md). A board's start-up
// builds its stm32_clock_t with STM32_CLOCK_INIT, giving only its HSE: the PLL, bus dividers and flash wait states are
// the profile's. A board that hasn't been checked at a profile refuses it with #error
#ifndef STM32_SYSCLK_MHZ
#define STM32_SYSCLK_MHZ	72
#endif
#if STM32_SYSCLK_MHZ != 72 && STM32_SYSCLK_MHZ != 144
#error "STM32_SYSCLK_MHZ: the STM32F4 clock profiles are 72 and 144 (clock_math.h)"
#endif
#define STM32_SYSCLK_HZ		(STM32_SYSCLK_MHZ * 1000000u)
#define STM32_PASTE_(a, b)	a##b
#define STM32_PASTE(a, b)	STM32_PASTE_(a, b)
#define STM32_CLOCK_INIT(hse, bypass, use_lse) { \
	.hse_hz = (hse), \
	.hse_bypass = (bypass), \
	.pll_m = STM32_CLK(M), \
	.pll_n = STM32_CLK(N), \
	.pll_p = STM32_PASTE(RCC_PLLP_DIV, STM32_CLK(P)), \
	.pll_q = STM32_CLK(Q), \
	.ahb_div = STM32_PASTE(RCC_SYSCLK_DIV, STM32_CLK(AHB)), \
	.apb1_div = STM32_PASTE(RCC_HCLK_DIV, STM32_CLK(APB1)), \
	.apb2_div = STM32_PASTE(RCC_HCLK_DIV, STM32_CLK(APB2)), \
	.flash_latency = STM32_PASTE(FLASH_LATENCY_, STM32_CLK(WS)), \
	.lse = (use_lse), \
}

// Switch to HSI first (the bootloader may leave HSE/PLL running, and HSE can't be changed while it is in use), then
// bring up HSE and the PLL from the table. Returns false and stays on HSI if the HSE or PLL never locks.
// Going up is safe in HAL_RCC_ClockConfig's order: the HSI step leaves 5 wait states and /1 buses at 16 MHz; the PLL
// step sets both APBs to /16 before SYSCLK moves, raises the wait states first when they grow and lowers them only
// after the switch, then sets the profile's dividers
bool stm32_clock_init(const stm32_clock_t *c);

// The clocks as the RCC registers say they are now (clock_view.c reads them for the debug link; the timers' helpers
// below use the same fields)
typedef struct {
	uint32_t sysclk_hz, hclk_hz, pclk1_hz, pclk2_hz;
	uint32_t tim_apb1_hz, tim_apb2_hz;	// what the timers on each APB count at
	uint32_t pllq_hz;			// the 48 MHz domain (USB)
	uint8_t flash_ws;
	const char *source;			// "crystal", "bypass" (HSE through the PLL), "hse", "hsi_pll", "hsi"
} stm32_clocks_t;
void stm32_clocks_read(stm32_clocks_t *c);
// The timer clocks alone (TIM2-7, 12-14 on APB1; TIM1, 8-11 on APB2): PCLK, doubled when that APB is divided
uint32_t stm32_tim_apb1_hz(void);
uint32_t stm32_tim_apb2_hz(void);
// The debug link's clock keys (CONFIG_DEBUGLINK): line i as "key=value" for a board's view_line; false past the last
bool stm32_clock_view_line(uint8_t i, char *buf, uint8_t len);
#define STM32_CLOCK_VIEW_LINES	10

// The internal temperature sensor (temp_sensor.c, temp_math.h): the factory calibration read once from system memory
// (typical slope when it is missing), and an ADC1_IN16 reading in 0.1 C with it
const stm32_ts_cal_t *stm32_ts_cal(void);
int16_t stm32_ts_read_c10(uint16_t raw);
// The debug link keys (CONFIG_DEBUGLINK): the calibration's source and words, line i as for a board's view_line; and
// a board's whole view_line for a board with both: the clock keys, then those
bool stm32_ts_view_line(uint8_t i, char *buf, uint8_t len);
bool stm32_view_line(uint8_t i, char *buf, uint8_t len);

// System services for board.system (sysboot.c): chip info, memory reads, reboot incl. the ROM DFU entry
extern const hal_system_t stm32_system;
// First thing in main(): enters the ROM bootloader when a REBOOT ROM-DFU request armed it (does not return then)
void stm32_sysboot_check(void);
// The main stack, the interrupt handlers' once the scheduler runs (irq_stack.c): fill its free part (first thing in
// main()), check its lowest words (a stack overflow crash, task "irq"; every tick), and its bytes never written since
// the fill (hal_system_t.irq_stack_free)
void stm32_irq_stack_fill(void);
void stm32_irq_stack_check(void);
uint32_t stm32_irq_stack_free(void);
// Optional board hook, called before the ROM bootloader entry: the board's reset-time pin levels (power latch high,
// transmitter off). Weak default does nothing
void board_sysboot_prepare(void);

// Runtime flash-stub entry (CONFIG_STUB_ENTRY, stub_entry.c): the staging buffer the debug link loads the image into,
// and the quiesce, copy-to-SRAM-base and jump. The transmitter goes off first (board_rf_safe); the power latch, display
// and USB pins stay
uint8_t *stm32_stub_region(uint32_t *size);
bool stm32_enter_stub(uint32_t entry);
// With CONFIG_WATCHDOG and the IWDG running: true only for an image whose header (stub/stm32f4/f4stub_header.h) says
// the stub feeds the IWDG. Otherwise true
bool stm32_stub_image_ok(const uint8_t *img, uint32_t len);
// CONFIG_WATCHDOG (watchdog.c): the IWDG can't be stopped, so before the stub entry it gets its longest timeout (about
// 32 s) and a feed. The stub feeds it from then on; RadioFoundry refuses a stub that doesn't
void stm32_watchdog_stretch(void);

// Enable the clock of a GPIO port by its base address
void stm32_gpio_clock(GPIO_TypeDef *port);

// Simple pin set-up helpers
// For board_rf_safe: the port's clock on, the level, then push-pull output, with plain register writes (no HAL). Safe
// in a fault handler and before the clocks are set up
void stm32_pin_force(GPIO_TypeDef *port, uint16_t pins, bool level);
void stm32_pin_out(GPIO_TypeDef *port, uint16_t pins, bool level, bool open_drain);
void stm32_pin_in(GPIO_TypeDef *port, uint16_t pins, uint32_t pull);
void stm32_pin_af(GPIO_TypeDef *port, uint16_t pins, uint8_t af, bool open_drain, uint32_t pull);
void stm32_pin_analog(GPIO_TypeDef *port, uint16_t pins);

// SPI master on the registers (spi.c): mode from cpol / cpha, clock PCLK / 2^(br + 1), software chip select
void stm32_spi_master_init(SPI_TypeDef *spi, bool cpol, bool cpha, uint8_t br);
// Byte at a time, polled: tx NULL sends 0xFF, rx NULL discards. False on a stuck peripheral
bool stm32_spi_xfer(SPI_TypeDef *spi, const uint8_t *tx, uint8_t *rx, uint32_t len);

// The FSMC data lines D0-D3 on port D and D4-D7 on port E (the 8-bit LCD bus; a keypad may share them, fsmc_keypad)
#define STM32_FSMC_D0_D3	(GPIO_PIN_14 | GPIO_PIN_15 | GPIO_PIN_0 | GPIO_PIN_1)
#define STM32_FSMC_D4_D7	(GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10)

// USB identity (a board's board_usb_ids): the IDs the aftermarket firmware enumerates with, so existing hosts find the
// radio: qdmr and the open-firmware CPS look for this pair, MMDVMHost and the SDR bench tools only need the serial port.
// 0x1FC9 is NXP's vendor ID, not ours: a release should move to an ID of its own (for example a pid.codes PID under
// 0x1209) once the host tools know it
#define STM32_USB_VID		0x1FC9
#define STM32_USB_PID_SERIAL	0x0094
#define STM32_USB_PID_NETWORK	0x0096
// usb_ids_t.serial_number: the chip's 96-bit unique ID in hex (usb.c, CONFIG_USB)
void stm32_usb_serial_number(char *buf, uint8_t len);

static inline void stm32_pin_write(GPIO_TypeDef *port, uint16_t pins, bool level)
{
	port->BSRR = level ? pins : ((uint32_t)pins << 16);
}

static inline bool stm32_pin_read(GPIO_TypeDef *port, uint16_t pin)
{
	return (port->IDR & pin) != 0;
}

#endif

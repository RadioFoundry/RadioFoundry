// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32F4 platform services for boards built on it
#ifndef PLATFORM_STM32F4_H
#define PLATFORM_STM32F4_H

#include <stdint.h>
#include <stdbool.h>
#include "stm32f4xx_hal.h"
#include "hal_system.h"

typedef struct {
	uint32_t hse_hz;
	bool hse_bypass;	// external clock fed in, no crystal
	uint8_t pll_m, pll_p, pll_q;
	uint16_t pll_n;
	uint32_t ahb_div, apb1_div, apb2_div;	// RCC_SYSCLK_DIVx / RCC_HCLK_DIVx values
	uint32_t flash_latency;			// FLASH_LATENCY_x
	bool lse;				// 32.768 kHz crystal fitted
} stm32_clock_t;

// Switch to HSI first (the bootloader may leave HSE/PLL running, and HSE can't be changed while it is in use), then
// bring up HSE and the PLL from the table. Returns false and stays on HSI if the HSE or PLL never locks
bool stm32_clock_init(const stm32_clock_t *c);

// A board whose HSE frequency isn't known (board.mk HSE_VALUE := measured; docs/spec/stm32f4-startup.md 2)
#if STM32_HSE_MEASURED
typedef enum {
	STM32_CLOCK_HSI,		// no PLL: the HSI's 16 MHz (the PLL didn't lock)
	STM32_CLOCK_PLL_HSI,		// the PLL from the HSI: no usable HSE (fallback)
	STM32_CLOCK_PLL_CRYSTAL,	// the PLL from the HSE as a crystal
	STM32_CLOCK_PLL_BYPASS,		// the PLL from the HSE as an external clock (bypass)
} stm32_clock_source_t;

typedef struct {
	stm32_clock_source_t source;
	uint32_t measured_hz;	// the last HSE measurement against the HSI (Hz), 0 when no HSE started
	bool bypass;		// that measurement was in bypass mode
	bool fallback;		// no usable HSE: the PLL runs from the HSI
} stm32_clock_report_t;

// The HSE in Hz as the PLL uses it (whole MHz), 0 when there is none: HSE_VALUE on such a board
extern uint32_t stm32_hse_hz;
// Run from the HSI; start the HSE as a crystal, else as an external clock, each with a timeout; measure it against the
// HSI with TIM11 (no pin touched); round to whole MHz (4-26) and run SYSCLK 168 MHz (APB1 42, APB2 84) with 48 MHz on
// PLL Q. Without a usable HSE the same plan from the HSI (report.fallback). True when the PLL runs
bool stm32_clock_init_measured(bool lse);
const stm32_clock_report_t *stm32_clock_report(void);
// SystemCoreClock from the clock registers with the measured HSE. CMSIS's SystemCoreClockUpdate can't see it
// (system_stm32f4xx.c is built without the HAL configuration), so the name is mapped here for this platform's code
void stm32_core_clock_update(void);
#define SystemCoreClockUpdate	stm32_core_clock_update
// The board view's clock keys (board.view_line, docs/spec/stm32f4-startup.md 4): line i, false past the last
bool stm32_clock_view_line(uint8_t i, char *buf, uint8_t len);
#endif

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

// D0-D7 as the pins read now (as GPIO inputs: no bus cycle), bit n = Dn
static inline uint8_t stm32_fsmc_data_pins(void)
{
	uint32_t d = GPIOD->IDR, e = GPIOE->IDR;
	return (uint8_t)(((d >> 14) & 3u) | ((d & 3u) << 2) | (((e >> 7) & 0xFu) << 4));
}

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

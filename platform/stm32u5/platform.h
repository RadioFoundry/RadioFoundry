// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32U5 platform services for boards built on it
#ifndef PLATFORM_STM32U5_H
#define PLATFORM_STM32U5_H

#include <stdint.h>
#include <stdbool.h>
#include "stm32u5.h"
#include "hal_system.h"
#include "hal_fota.h"

extern uint32_t SystemCoreClock;

// MSIS first (the bootloader may have left PLL1 running), then the supplies the USB and analog parts need, HSE and
// PLL1 to sys_hz with the core voltage, its booster and the flash wait states set for it, and the instruction cache on.
// Every bus at the core clock. PLL1's Q output is 48 MHz for the USB when sys_hz allows it (clock.c). False when the PLL
// can't make sys_hz or a clock never became stable: the core then runs from whatever it reached (SystemCoreClock)
bool u5_clock_init(uint32_t hse_hz, uint32_t sys_hz);
// The peripheral clocks: every bus at the core clock (clock.c)
static inline uint32_t u5_pclk_hz(void)
{
	return SystemCoreClock;
}

// A clock enable bit in an RCC register. Tasks switch clocks in the same register: one that came between the read and
// the write would lose its bit
static inline void u5_clock_bit(volatile uint32_t *en, uint32_t bit, bool on)
{
	uint32_t primask = __get_PRIMASK();

	__disable_irq();
	if (on) {
		*en |= bit;
	} else {
		*en &= ~bit;
	}
	(void)*en;
	__set_PRIMASK(primask);
}

// System services for board.system (system.c): chip identity, memory reads, reboot, the flash stub's entry
extern const hal_system_t u5_system;
// The FOTA staging area in program flash (platform/cortexm/fota_iflash.c), with CONFIG_FOTA
extern const hal_fota_t iflash_fota;

// Runtime flash-stub entry (CONFIG_STUB_ENTRY, stub_entry.c; docs/spec/stub-stm32u5.md 3). The core stages the image in
// the frame buffer (hal_system_t.enter_stub_staged), and this copies it to the SRAM base and jumps
bool u5_enter_stub_staged(const uint8_t *img, uint32_t len, uint32_t entry);
// With the watchdog running: true only for an image whose header (stub/stm32u5/u5stub_header.h)
// says the stub feeds it; without, any STM32U5 stub image
bool u5_stub_image_ok(const uint8_t *img, uint32_t len);
// The watchdog (watchdog.c): before the stub entry the watchdog gets its longest timeout (about 33 s) and a feed
void u5_watchdog_stretch(void);

typedef enum { U5_PULL_NONE, U5_PULL_UP, U5_PULL_DOWN } u5_pull_t;

#define U5_PIN(n)		((uint16_t)(1u << (n)))

void u5_gpio_clock(GPIO_TypeDef *port);
// For board_rf_safe: the port's clock on, the level, then push-pull output, with plain register writes. Safe in a
// fault handler and before the clocks are set up
void u5_pin_force(GPIO_TypeDef *port, uint16_t pins, bool level);
// The pins run at low speed from now on, through every later set-up; every other pin gets high speed
void u5_pin_drive_normal(GPIO_TypeDef *port, uint16_t pins);
void u5_pin_out(GPIO_TypeDef *port, uint16_t pins, bool level, bool open_drain);
void u5_pin_in(GPIO_TypeDef *port, uint16_t pins, u5_pull_t pull);
// The alternate function af (0..15, the data sheet's pin table) on the pins
void u5_pin_af(GPIO_TypeDef *port, uint16_t pins, uint8_t af, bool open_drain);
void u5_pin_rx(GPIO_TypeDef *port, uint16_t pins, uint8_t af, u5_pull_t pull);
void u5_pin_analog(GPIO_TypeDef *port, uint16_t pins);
// EXTI line `line` (0..15) from this port's pin of the same number
void u5_exti_route(GPIO_TypeDef *port, uint8_t line);

static inline void u5_pin_write(GPIO_TypeDef *port, uint16_t pins, bool level)
{
	port->BSRR = level ? pins : ((uint32_t)pins << 16);
}

static inline bool u5_pin_read(GPIO_TypeDef *port, uint16_t pin)
{
	return (port->IDR & pin) != 0;
}

// ADC1 (adc.c): calibrate and power up once, then read a channel (0..19), 12 bits. Any task may read
void u5_adc_init(void);
uint16_t u5_adc_read(uint8_t ch);
// The stream (adc.c): ch converted at hz on ADC4, each reading stored by GPDMA into buf (len readings, circular)
void u5_adc_stream_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len);
void u5_adc_stream_stop(void);
uint16_t u5_adc_stream_left(void);	// readings until the DMA wraps
void u5_adc_stream_ack(void);

// DAC1 (dac.c): channel 0 on PA4, 1 on PA5. Init makes the pin analog and starts the channel at 0; write takes 12 bits
void u5_dac_init(uint8_t ch);
void u5_dac_write(uint8_t ch, uint16_t value);

// A USART a byte at a time (uart.c): 8N1, receive and its interrupt on, transmit too when tx. The board sets the pins
// and calls u5_uart_take from its handler: the byte, U5_UART_ERROR (overrun, framing, noise) or U5_UART_NONE.
// put waits for room
#define U5_UART_NONE		(-1)
#define U5_UART_ERROR		(-2)
void u5_uart_start(USART_TypeDef *u, uint32_t baud, bool tx);
void u5_uart_stop(USART_TypeDef *u);
int32_t u5_uart_take(USART_TypeDef *u);
void u5_uart_put(USART_TypeDef *u, uint8_t c);

// USB identity (a board's board_usb_ids): the pair every RadioFoundry radio enumerates with (platform/stm32f4 has the
// reasons), so the host tools find this one too
#define U5_USB_VID		0x1FC9
#define U5_USB_PID_SERIAL	0x0094
#define U5_USB_PID_NETWORK	0x0096
// usb_ids_t.serial_number: the chip's 96-bit unique ID in hex (usb.c, CONFIG_USB)
void u5_usb_serial_number(char *buf, uint8_t len);

// SPI master (spi.c): 8-bit frames, MSB first, mode from cpol / cpha, SCK the fastest the divider gives at or below
// max_hz (returned). The chip select is the caller's GPIO; the pins' alternate function too. xfer clocks len bytes, tx
// NULL sends 0xFF, rx NULL drops what comes back; false if a byte timed out
uint32_t u5_spi_master_init(SPI_TypeDef *spi, bool cpol, bool cpha, uint32_t max_hz);
// Idle SCK periods between frames (0-15, more is 15), for a slave that needs time between bytes; 0 after init
void u5_spi_gap(SPI_TypeDef *spi, uint32_t clocks);
bool u5_spi_xfer(SPI_TypeDef *spi, const uint8_t *tx, uint8_t *rx, uint32_t len);
// A block by GPDMA1 (spi.c): start (tx NULL sends 0xFF, rx NULL drops), then done until it is 1 (finished), 0 (still
// moving) or -1 (a DMA error: the channels are stopped). stop ends one early (a time-out). The buffers stay untouched
// by the caller until then
bool u5_spi_dma_start(SPI_TypeDef *spi, const uint8_t *tx, uint8_t *rx, uint32_t len);
int u5_spi_dma_done(SPI_TypeDef *spi);
void u5_spi_dma_stop(SPI_TypeDef *spi);
// u5_spi_xfer's result by DMA for a task: the caller sleeps until the block is in. Short blocks, and any call before
// the scheduler or from an interrupt, go on the CPU
bool u5_spi_xfer_dma(SPI_TypeDef *spi, const uint8_t *tx, uint8_t *rx, uint32_t len);

// PWM on timer tim (2..5) channel ch (1..4) at hz with steps duty steps (pwm.c); false if the timer, channel or
// rate can't be had. The pin's alternate function is the caller's. Duty 0..steps (steps: always high)
bool u5_pwm_init(uint8_t tim, uint8_t ch, uint32_t hz, uint16_t steps);
void u5_pwm_set(uint8_t tim, uint8_t ch, uint16_t duty);

#endif

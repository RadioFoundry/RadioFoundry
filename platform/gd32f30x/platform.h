// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD32F30x platform services for boards built on it
#ifndef PLATFORM_GD32F30X_H
#define PLATFORM_GD32F30X_H

#include <stdint.h>
#include <stdbool.h>
#include "gd32f30x.h"
#include "hal_system.h"
#include "hal_fota.h"

extern uint32_t SystemCoreClock;

typedef struct {
	uint32_t hxtal_hz;	// the crystal
	bool hxtal_bypass;	// an external clock fed in, no crystal
	bool hxtal_div2;	// PREDV0: HXTAL / 2 into the PLL
	uint8_t pll_mul;	// 2..63
} gd32_clock_t;

// IRC8M first (the bootloader may have left the PLL running), then HXTAL and the PLL from the table, with the high
// driver mode above 108 MHz. APB1 runs at half the core clock, APB2 at the core clock, the USB at 48 MHz where the core
// clock allows it. False when a clock never became stable: the core then runs from whatever it reached (SystemCoreClock
// says what)
bool gd32_clock_init(const gd32_clock_t *c);
uint32_t gd32_apb1_hz(void);
uint32_t gd32_apb2_hz(void);

// PWM on timer tim (2..5, STM32 numbering) channel ch (1..4) at hz with steps duty steps (pwm.c); false if the timer,
// channel or rate can't be had. The pin's output mode is the caller's. Duty 0..steps (steps: always high)
bool gd32_pwm_init(uint8_t tim, uint8_t ch, uint32_t hz, uint16_t steps);
void gd32_pwm_set(uint8_t tim, uint8_t ch, uint16_t duty);

// System services for board.system (system.c): chip identity, memory reads, reboot
extern const hal_system_t gd32_system;
// The FOTA staging area in program flash (platform/cortexm/fota_iflash.c), with CONFIG_FOTA
extern const hal_fota_t iflash_fota;

// Runtime flash-stub entry (CONFIG_STUB_ENTRY, stub_entry.c; docs/spec/stub-gd32f30x.md 3). No RAM is spared for the
// image: the core stages it in the frame buffer (hal_system_t.enter_stub_staged), and this copies it to the SRAM base
// and jumps. The transmitter goes off first (board_rf_safe); the power latch, display and USB pins stay
bool gd32_enter_stub_staged(const uint8_t *img, uint32_t len, uint32_t entry);
// With the watchdog running: true only for an image whose header (stub/gd32f30x/gd32stub_header.h)
// says the stub feeds it; without, any GD32F30x stub image
bool gd32_stub_image_ok(const uint8_t *img, uint32_t len);
// Watchdog (watchdog.c): the free watchdog can't be stopped, so before the stub entry it gets its longest
// timeout (about 26 s) and a feed. The stub feeds it from then on
void gd32_watchdog_stretch(void);

// Pin modes (the CTL nibble: MD in the low two bits, CTL in the high two)
#define GD32_PIN_ANALOG		0x0u
#define GD32_PIN_IN_FLOAT	0x4u
#define GD32_PIN_IN_PULL	0x8u
#define GD32_PIN_OUT_PP		0x3u	// 50 MHz
#define GD32_PIN_OUT_OD		0x7u
#define GD32_PIN_AF_PP		0xBu
#define GD32_PIN_AF_OD		0xFu

typedef enum { GD32_PULL_NONE, GD32_PULL_UP, GD32_PULL_DOWN } gd32_pull_t;

#define GD32_PIN(n)		((uint16_t)(1u << (n)))

void gd32_gpio_clock(gd32_gpio_t *port);
// For board_rf_safe: the port's clock on, the level, then push-pull output, with plain register writes. Safe in a
// fault handler and before the clocks are set up
void gd32_pin_force(gd32_gpio_t *port, uint16_t pins, bool level);
void gd32_pin_out(gd32_gpio_t *port, uint16_t pins, bool level, bool open_drain);
void gd32_pin_in(gd32_gpio_t *port, uint16_t pins, gd32_pull_t pull);
void gd32_pin_af(gd32_gpio_t *port, uint16_t pins, bool open_drain);
void gd32_pin_analog(gd32_gpio_t *port, uint16_t pins);
// The SWD and JTAG pins (AFIO_PCF0_SWJ_*): AFIO_PCF0_SWJ_SWDP frees PA15, PB3 and PB4, AFIO_PCF0_SWJ_OFF PA13 and PA14
// too (a debugger then has to connect under reset)
void gd32_swj(uint32_t mode);
// EXTI line `line` (0..15) from this port's pin of the same number
void gd32_exti_route(gd32_gpio_t *port, uint8_t line);

static inline void gd32_pin_write(gd32_gpio_t *port, uint16_t pins, bool level)
{
	port->BOP = level ? pins : ((uint32_t)pins << 16);
}

static inline bool gd32_pin_read(gd32_gpio_t *port, uint16_t pin)
{
	return (port->ISTAT & pin) != 0;
}

// ADC0 (adc.c): calibrate and power up once, then read a channel (0..17), 12 bits. Any task may read
void gd32_adc_init(void);
uint16_t gd32_adc_read(uint8_t ch);
// The stream (adc.c): ch converted at hz on ADC2, each reading stored by DMA into buf (len readings, circular)
void gd32_adc_stream_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len);
void gd32_adc_stream_stop(void);
uint16_t gd32_adc_stream_left(void);	// readings until the DMA wraps
void gd32_adc_stream_ack(void);

// The output stream (out_stream.c): each update request of TIMER5 (MCU_TIM6) moves the next item of buf (len items,
// circular, a byte each or two when wide) to reg by DMA. The half and full interrupts are the caller's
void gd32_out_stream_start(volatile uint32_t *reg, const void *buf, uint16_t len, bool wide);
void gd32_out_stream_stop(void);
uint16_t gd32_out_stream_left(void);	// items until the DMA wraps
void gd32_out_stream_ack(void);

// DAC (dac.c): channel 0 on PA4, 1 on PA5. Init makes the pin analog and starts the channel at 0; write takes 12 bits
void gd32_dac_init(uint8_t ch);
void gd32_dac_write(uint8_t ch, uint16_t value);

// A USART a byte at a time (uart.c): 8N1, receive and its interrupt on, transmit too when tx. The board sets the pins
// and calls gd32_uart_take from its handler: the byte, GD32_UART_ERROR (overrun, framing, noise) or GD32_UART_NONE.
// put waits for room
#define GD32_UART_NONE		(-1)
#define GD32_UART_ERROR		(-2)
void gd32_uart_start(gd32_usart_t *u, uint32_t baud, bool tx);
void gd32_uart_stop(gd32_usart_t *u);
int32_t gd32_uart_take(gd32_usart_t *u);
void gd32_uart_put(gd32_usart_t *u, uint8_t c);
// Or receive by DMA into ring (len bytes, circular), USART0 only, with the DMA's half and full transfer interrupts
// (GD32_UART_RX_DMA_IRQn; the handler calls gd32_uart_dma_ack) and the USART's error interrupt on. dma_pos is the
// index the DMA writes next. From the USART's handler, dma_error clears the error flags (framing, noise, overrun) and
// gives the index of the byte they came with, or GD32_UART_NONE; it must run within a byte's time of the error
#define GD32_UART_RX_DMA_IRQn	DMA0_Channel4_IRQn
#define GD32_UART_RX_DMA_HANDLER	DMA0_Channel4_IRQHandler
void gd32_uart_start_dma(gd32_usart_t *u, uint32_t baud, bool tx, uint8_t *ring, uint16_t len);
uint16_t gd32_uart_dma_pos(uint16_t len);
void gd32_uart_dma_ack(void);
int32_t gd32_uart_dma_error(gd32_usart_t *u, uint16_t len);

// SPI master, 8-bit frames, MSB first, software chip select (spi.c). init returns the clock it set, the fastest
// PCLK / 2^n at or below max_hz. gap: idle clocks after each frame (the controller has no frame gap, so the CPU waits
// them out). xfer moves a byte at a time on the CPU, false on a stuck controller. xfer_dma moves a block by DMA while
// the calling task sleeps, the same as xfer when the block is short, before the scheduler or with a gap set
uint32_t gd32_spi_master_init(gd32_spi_t *s, bool cpol, bool cpha, uint32_t max_hz);
void gd32_spi_gap(gd32_spi_t *s, uint32_t clocks);
bool gd32_spi_xfer(gd32_spi_t *s, const uint8_t *tx, uint8_t *rx, uint32_t len);
bool gd32_spi_xfer_dma(gd32_spi_t *s, const uint8_t *tx, uint8_t *rx, uint32_t len);

// USB identity (a board's board_usb_ids): the pair every RadioFoundry radio enumerates with (platform/stm32f4 has the
// reasons), so the host tools find this one too
#define GD32_USB_VID		0x1FC9
#define GD32_USB_PID_SERIAL	0x0094
#define GD32_USB_PID_NETWORK	0x0096
// usb_ids_t.serial_number: the chip's 96-bit unique ID in hex (usb.c, CONFIG_USB)
void gd32_usb_serial_number(char *buf, uint8_t len);
// The board's D+ pull-up, if it switches it: on (true) to be seen by the host. Weak default does nothing (a fixed
// resistor)
void board_usb_pullup(bool on);

#endif

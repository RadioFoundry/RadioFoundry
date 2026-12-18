// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The MCU services a board uses when it runs on more than one platform: the same names as platform/gd32f30x/mcu_io.h
// (that file says why), here on the STM32U5. Peripherals are numbered as ST's manual numbers them, from 1.
#ifndef MCU_IO_H
#define MCU_IO_H

#include <stdint.h>
#include <stdbool.h>
#include "platform.h"

// --- Pins: a port and a mask ---
typedef GPIO_TypeDef mcu_gpio_t;
typedef u5_pull_t mcu_pull_t;
#define MCU_PIN(n)		U5_PIN(n)
#define MCU_PULL_NONE		U5_PULL_NONE
#define MCU_PULL_UP		U5_PULL_UP
#define MCU_PULL_DOWN		U5_PULL_DOWN

static inline void mcu_pin_force(mcu_gpio_t *p, uint16_t pins, bool level) { u5_pin_force(p, pins, level); }
static inline void mcu_pin_out(mcu_gpio_t *p, uint16_t pins, bool level, bool od) { u5_pin_out(p, pins, level, od); }
static inline void mcu_pin_in(mcu_gpio_t *p, uint16_t pins, mcu_pull_t pull) { u5_pin_in(p, pins, pull); }
// Slower edges on these pins from now on; the default is high speed
static inline void mcu_pin_drive_normal(mcu_gpio_t *p, uint16_t pins) { u5_pin_drive_normal(p, pins); }
static inline void mcu_pin_analog(mcu_gpio_t *p, uint16_t pins) { u5_pin_analog(p, pins); }
static inline void mcu_pin_write(mcu_gpio_t *p, uint16_t pins, bool level) { u5_pin_write(p, pins, level); }
static inline bool mcu_pin_read(mcu_gpio_t *p, uint16_t pin) { return u5_pin_read(p, pin); }
// af: the alternate function number (the data sheet's pin table)
static inline void mcu_pin_af(mcu_gpio_t *p, uint16_t pins, uint8_t af, bool od) { u5_pin_af(p, pins, af, od); }
// A USART's receive pin, with its pull; mcu_pin_read still reads its level
static inline void mcu_pin_rx(mcu_gpio_t *p, uint16_t pins, uint8_t af, mcu_pull_t pull) { u5_pin_rx(p, pins, af, pull); }

// One store that sets `set` and clears `clr` (a bus's data lines at once)
static inline void mcu_port_put(mcu_gpio_t *p, uint16_t set, uint16_t clr)
{
	p->BSRR = set | ((uint32_t)clr << 16);
}

static inline uint16_t mcu_port_read(mcu_gpio_t *p)
{
	return (uint16_t)p->IDR;
}

// Pins 8..15 all outputs or all inputs (MODER's upper half: mode 1 or 0). Their output type and pulls stay as the
// board's set-up left them, so a direction change is one read and one store
static inline void mcu_port_high_byte_dir(mcu_gpio_t *p, bool out)
{
	p->MODER = (p->MODER & 0x0000FFFFu) | (out ? 0x55550000u : 0u);
}

// Pins 8..15 all inputs with pull-up: a released bus reads 0xFF, not what floats
static inline void mcu_port_high_byte_pullup(mcu_gpio_t *p)
{
	p->PUPDR = (p->PUPDR & 0x0000FFFFu) | 0x55550000u;
	p->MODER &= 0x0000FFFFu;
}

// The debug pins become GPIO when a pin's mode is set, with no separate switch as on the GD32: nothing to do
static inline void mcu_jtag_release(void) {}
static inline void mcu_swd_release(void) {}

// --- EXTI lines (a mask of lines). Each line has its own interrupt on this part, and rising and falling edges their
// own pending bits ---
static inline void mcu_exti_route(mcu_gpio_t *p, uint8_t line) { u5_exti_route(p, line); }
static inline void mcu_exti_both_edges(uint32_t lines)
{
	EXTI->RTSR1 |= lines;
	EXTI->FTSR1 |= lines;
}
static inline void mcu_exti_clear(uint32_t lines)
{
	EXTI->RPR1 = lines;
	EXTI->FPR1 = lines;
}
static inline void mcu_exti_enable(uint32_t lines) { EXTI->IMR1 |= lines; }
static inline void mcu_exti_disable(uint32_t lines) { EXTI->IMR1 &= ~lines; }
// Line n's interrupt (EXTI0_IRQn + n) and handler
#define MCU_EXTI_IRQn(n)	((IRQn_Type)(EXTI0_IRQn + (n)))
#define MCU_EXTI0_IRQn		EXTI0_IRQn
#define MCU_EXTI0_HANDLER	EXTI0_IRQHandler

// --- TIM2..TIM7 on APB1: the STM32 general-purpose timer registers. Their clock is the core's (clock.c) ---
#define MCU_TIM(n)		(TIM2_BASE + 0x400u * ((n) - 2u))
#define MCU_TIM_REG(t, off)	(*(volatile uint32_t *)(uintptr_t)((t) + (off)))
#define MCU_TIM_CR1(t)		MCU_TIM_REG(t, 0x00u)
#define MCU_TIM_DIER(t)		MCU_TIM_REG(t, 0x0Cu)
#define MCU_TIM_SR(t)		MCU_TIM_REG(t, 0x10u)
#define MCU_TIM_EGR(t)		MCU_TIM_REG(t, 0x14u)
#define MCU_TIM_CCMR2(t)	MCU_TIM_REG(t, 0x1Cu)
#define MCU_TIM_CCER(t)		MCU_TIM_REG(t, 0x20u)
#define MCU_TIM_CNT(t)		MCU_TIM_REG(t, 0x24u)
#define MCU_TIM_PSC(t)		MCU_TIM_REG(t, 0x28u)
#define MCU_TIM_ARR(t)		MCU_TIM_REG(t, 0x2Cu)
#define MCU_TIM_CCR1(t)		MCU_TIM_REG(t, 0x34u)
#define MCU_TIM_CCR4(t)		MCU_TIM_REG(t, 0x40u)
#define MCU_TIM_CR1_CEN		(1u << 0)
#define MCU_TIM_CR1_URS		(1u << 2)	// only an overflow interrupts, not a software update
#define MCU_TIM_CR1_OPM		(1u << 3)
#define MCU_TIM_CR1_ARPE	(1u << 7)
#define MCU_TIM_CCMR2_OC4_PWM1	(6u << 12)
#define MCU_TIM_CCMR2_OC4PE	(1u << 11)
#define MCU_TIM_CCER_CC4E	(1u << 12)
#define MCU_TIM_DIER_UIE	(1u << 0)
#define MCU_TIM_DIER_CC1IE	(1u << 1)
#define MCU_TIM_SR_UIF		(1u << 0)
#define MCU_TIM_SR_CC1IF	(1u << 1)
#define MCU_TIM_EGR_UG		(1u << 0)
#define MCU_TIM2_IRQn		TIM2_IRQn
#define MCU_TIM2_HANDLER	TIM2_IRQHandler
#define MCU_TIM5_IRQn		TIM5_IRQn
#define MCU_TIM5_HANDLER	TIM5_IRQHandler
#define MCU_TIM6_IRQn		TIM6_IRQn
#define MCU_TIM6_HANDLER	TIM6_IRQHandler
#define MCU_TIM7_IRQn		TIM7_IRQn
#define MCU_TIM7_HANDLER	TIM7_IRQHandler

static inline void mcu_tim_clock_on(uint32_t n)
{
	RCC->APB1ENR1 |= RCC_APB1ENR1_TIM2EN << (n - 2u);
	(void)RCC->APB1ENR1;
}

static inline bool mcu_tim_clocked(uint32_t n)
{
	return (RCC->APB1ENR1 & (RCC_APB1ENR1_TIM2EN << (n - 2u))) != 0;
}

// --- PWM on a timer channel (pwm.c) ---
static inline bool mcu_pwm_init(uint8_t tim, uint8_t ch, uint32_t hz, uint16_t steps) { return u5_pwm_init(tim, ch, hz, steps); }
static inline void mcu_pwm_set(uint8_t tim, uint8_t ch, uint16_t duty) { u5_pwm_set(tim, ch, duty); }

// --- SPI master, 8-bit frames (spi.c): SPI1..SPI3 ---
#define MCU_SPI_MASTER		1	// this file has the mcu_spi_* calls
typedef SPI_TypeDef mcu_spi_t;
#define MCU_SPI2		SPI2
static inline uint32_t mcu_spi_master_init(mcu_spi_t *s, bool cpol, bool cpha, uint32_t max_hz)
{
	return u5_spi_master_init(s, cpol, cpha, max_hz);
}
static inline void mcu_spi_gap(mcu_spi_t *s, uint32_t clocks) { u5_spi_gap(s, clocks); }
static inline bool mcu_spi_xfer(mcu_spi_t *s, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return u5_spi_xfer(s, tx, rx, len);
}
// A block by DMA (platform.h): start, then done until nonzero (1 finished, -1 failed); stop ends one early
static inline bool mcu_spi_dma_start(mcu_spi_t *s, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return u5_spi_dma_start(s, tx, rx, len);
}
static inline bool mcu_spi_xfer_dma(mcu_spi_t *s, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return u5_spi_xfer_dma(s, tx, rx, len);
}
static inline int mcu_spi_dma_done(mcu_spi_t *s) { return u5_spi_dma_done(s); }
static inline void mcu_spi_dma_stop(mcu_spi_t *s) { u5_spi_dma_stop(s); }

// --- DAC (channel 0 on PA4, 1 on PA5) and ADC ---
static inline void mcu_dac_init(uint8_t ch) { u5_dac_init(ch); }
static inline void mcu_dac_write(uint8_t ch, uint16_t v) { u5_dac_write(ch, v); }
// Channel 0's data register as one store, for interrupt handlers
static inline void mcu_dac0_put(uint16_t v) { DAC1->DHR12R1 = v; }
static inline bool mcu_dac_clocked(void) { return (RCC->AHB3ENR & RCC_AHB3ENR_DAC1EN) != 0; }
static inline void mcu_adc_init(void) { u5_adc_init(); }
static inline uint16_t mcu_adc_read(uint8_t ch) { return u5_adc_read(ch); }
// The stream: ch converted at hz, each reading stored by DMA into buf (len readings, circular), on its own ADC and
// trigger, so tasks go on with mcu_adc_read (adc.c). MCU_ADC_STREAM_HANDLER runs at each half of buf; it calls
// mcu_adc_stream_ack. mcu_adc_stream_pos is where the next reading goes
static inline void mcu_adc_stream_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len)
{
	u5_adc_stream_start(ch, hz, buf, len);
}
static inline void mcu_adc_stream_stop(void) { u5_adc_stream_stop(); }
static inline uint16_t mcu_adc_stream_pos(uint16_t len)
{
	uint16_t left = u5_adc_stream_left();
	return left == 0u || left > len ? 0u : (uint16_t)(len - left);	// 0 left: the reload is under way
}
static inline void mcu_adc_stream_ack(void) { u5_adc_stream_ack(); }
#define MCU_ADC_STREAM_IRQn	GPDMA1_Channel0_IRQn
#define MCU_ADC_STREAM_HANDLER	GPDMA1_Channel0_IRQHandler

// --- Clocks, system services, USB identity ---
// The core clock sys_hz from the crystal hxtal_hz through the PLL
static inline bool mcu_clock_init(uint32_t hxtal_hz, uint32_t sys_hz) { return u5_clock_init(hxtal_hz, sys_hz); }
#define mcu_system		u5_system
#define MCU_USB_VID		U5_USB_VID
#define MCU_USB_PID_SERIAL	U5_USB_PID_SERIAL
#define MCU_USB_PID_NETWORK	U5_USB_PID_NETWORK
#define mcu_usb_serial_number	u5_usb_serial_number

// --- The GPS receiver (gps_uart/gps_uart.h, when the board builds it) and the USART it listens on ---
#define mcu_gps_cfg_t		u5_gps_cfg_t
#define mcu_gps_init		u5_gps_init
#define mcu_gps_irq		u5_gps_irq
#define mcu_gps_present		u5_gps_present
#define mcu_gps_enable		u5_gps_enable
#define mcu_gps_counts		u5_gps_counts
#define mcu_gps_running		u5_gps_running
#define mcu_gps			u5_gps
#define MCU_USART2		USART2
#define MCU_USART2_IRQn		USART2_IRQn
#define MCU_USART2_HANDLER	USART2_IRQHandler

// --- A USART a byte at a time (uart.c), for a board's serial device ---
#define mcu_uart_t		USART_TypeDef
#define MCU_UART_NONE		U5_UART_NONE
#define MCU_UART_ERROR		U5_UART_ERROR
#define mcu_uart_start		u5_uart_start
#define mcu_uart_stop		u5_uart_stop
#define mcu_uart_take		u5_uart_take
#define mcu_uart_put		u5_uart_put
#define MCU_USART1		USART1
#define MCU_USART1_IRQn		USART1_IRQn
#define MCU_USART1_HANDLER	USART1_IRQHandler
#define MCU_UART4		UART4
#define MCU_UART4_IRQn		UART4_IRQn
#define MCU_UART4_HANDLER	UART4_IRQHandler

#endif

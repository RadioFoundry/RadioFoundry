// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the board (AT32F403A, F1-style register map).
// Pins (from the study of the mic's hardware, bt01-mic-firmware-feasibility.md 4 and 8):
//   PA0 power key (high = pressed)    PA15 power latch (high = stay on)
//   PA2/PA3 USART2 to the BT module   PA7 BT module enable
//   PA9/PA10 USART1, the cable link   PA5 DAC2 = backlight level
//   PA6 ADC1 ch6, side-key ladder     PA8 speaker amp (low = on)
//   PA13 audio enable (high)          PA14 / PC5 PTT (low = pressed)
//   PB0-7 LCD data (PB4-7 also the key rows), PB8 LCD RD, PB12 CS, PB13 RESET, PB14 D/C, PB15 WR
//   PC0-3 key columns (pull-up)       PC12 LED (low green, high red, floating off)
#ifndef HW_H
#define HW_H

#include <stdint.h>
#include <stdbool.h>

#define REG32(a)	(*(volatile uint32_t *)(a))

typedef struct {
	volatile uint32_t CRL, CRH, IDR, ODR, BSRR, BRR, LCKR;
} gpio_t;
#define GPIOA	((gpio_t *)0x40010800u)
#define GPIOB	((gpio_t *)0x40010C00u)
#define GPIOC	((gpio_t *)0x40011000u)

#define PM_OUT	0x3u	// push-pull, fast
#define PM_AF	0xBu	// alternate function push-pull
#define PM_IN	0x4u	// floating input
#define PM_PULL	0x8u	// input with pull-up (ODR 1) or pull-down (ODR 0)
#define PM_ANA	0x0u	// analog

void pin_mode(gpio_t *g, unsigned pin, unsigned mode);
static inline void pin_hi(gpio_t *g, unsigned p) { g->BSRR = 1u << p; }
static inline void pin_lo(gpio_t *g, unsigned p) { g->BRR = 1u << p; }
static inline bool pin_get(gpio_t *g, unsigned p) { return ((g->IDR >> p) & 1u) != 0u; }

extern volatile uint32_t ms_now;
// A time stamp that is never 0 and never ahead of ms_now ("ms_now | 1" was 1 ms ahead half the time: "now - then"
// came out as 49 days, and a tap of a key counted as held)
#define MS_STAMP()	((ms_now - 1u) | 1u)
extern uint32_t hclk_hz;
extern bool systick_ok;		// the SysTick interrupt runs (else ms_now is polled)

void hw_init(void);
void hw_late(void);		// PA13 / PA14 to GPIO (SWD off), once the screen is up
void delay_ms(uint32_t ms);
void delay_us(uint32_t us);
void wdg_kick(void);
uint16_t adc_read(unsigned ch);
void backlight(uint8_t level);
extern volatile bool test_tone;	// the bench tone plays: the speaker amp held on
void led_set(int mode);		// 0 off, 1 green, 2 red
void amp_set(bool on);
void tone_start(uint32_t hz, uint8_t level);	// a beep into the speaker amp, level 1-8; tone_stop ends it
void tone_stop(void);
void power_hold(bool on);
void sys_reset(void);

enum { PORT_CABLE = 0, PORT_BT = 1 };
void uart_put(int port, const void *b, unsigned n);
int uart_get(int port);		// a byte, or -1

#endif

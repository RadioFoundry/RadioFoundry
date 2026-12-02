// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS AFSK through the HR_C6000's MOD1 offset (hrc_afsk.h). TIM6 runs at eight times the baud rate; each interrupt
// writes one sample, base + amplitude x sine, to 0x04 over the configuration port (one short transaction, interrupts
// masked for it) and advances a phase accumulator by the tone of the symbol in hand. 0x04 is a signed byte; the base
// is what the board's transmit set-up left there, written back at the end.
#include "config.h"
#if CONFIG_APRS_AFSK
#include "hrc_afsk.h"
#include "stm32f4xx_hal.h"

#define AFSK_IRQ_PRIORITY	5	// the modem interrupts' level; no RTOS calls in the handler
#define SAMPLES_PER_SYMBOL	8u
#define R_MOD1_OFFSET		0x04u
#define SINE_BITS		8u	// table of 256
#define PREEMPH_Q8(mark, space)	((uint32_t)(mark) * 256u / (space))	// the mark's amplitude against the space's

static hrc_t *dev;
static const stm32_hrc_afsk_board_t *hooks;
// sin(2 pi i / 256) x 127, rounded: a table, not sinf at start-up, so the image links no libm (gotchas.md 13.12)
static const int8_t sine[1u << SINE_BITS] = {
	0, 3, 6, 9, 12, 16, 19, 22, 25, 28, 31, 34, 37, 40, 43, 46,
	49, 51, 54, 57, 60, 63, 65, 68, 71, 73, 76, 78, 81, 83, 85, 88,
	90, 92, 94, 96, 98, 100, 102, 104, 106, 107, 109, 111, 112, 113, 115, 116,
	117, 118, 120, 121, 122, 122, 123, 124, 125, 125, 126, 126, 126, 127, 127, 127,
	127, 127, 127, 127, 126, 126, 126, 125, 125, 124, 123, 122, 122, 121, 120, 118,
	117, 116, 115, 113, 112, 111, 109, 107, 106, 104, 102, 100, 98, 96, 94, 92,
	90, 88, 85, 83, 81, 78, 76, 73, 71, 68, 65, 63, 60, 57, 54, 51,
	49, 46, 43, 40, 37, 34, 31, 28, 25, 22, 19, 16, 12, 9, 6, 3,
	0, -3, -6, -9, -12, -16, -19, -22, -25, -28, -31, -34, -37, -40, -43, -46,
	-49, -51, -54, -57, -60, -63, -65, -68, -71, -73, -76, -78, -81, -83, -85, -88,
	-90, -92, -94, -96, -98, -100, -102, -104, -106, -107, -109, -111, -112, -113, -115, -116,
	-117, -118, -120, -121, -122, -122, -123, -124, -125, -125, -126, -126, -126, -127, -127, -127,
	-127, -127, -127, -127, -126, -126, -126, -125, -125, -124, -123, -122, -122, -121, -120, -118,
	-117, -116, -115, -113, -112, -111, -109, -107, -106, -104, -102, -100, -98, -96, -94, -92,
	-90, -88, -85, -83, -81, -78, -76, -73, -71, -68, -65, -63, -60, -57, -54, -51,
	-49, -46, -43, -40, -37, -34, -31, -28, -25, -22, -19, -16, -12, -9, -6, -3,
};

static const uint8_t *volatile tones;
static volatile uint16_t nbits;
static volatile uint16_t sym;		// the symbol in hand
static volatile uint8_t sub;		// its sample
static uint32_t step_mark, step_space;	// phase increments a sample
static int32_t amp_mark, amp_space;	// peak steps
static volatile uint32_t phase;
static int8_t base;
static bool started;		// a packet set 0x04 up: stop writes the base back
static volatile bool busy;
static volatile uint32_t samples, failed, max_cycles;
static uint8_t twist_pct;	// bench: the lower tone's amplitude in % of the higher one's, 0 = pre-emphasis

static bool symbol(uint16_t i)
{
	return ((tones[i >> 3] >> (i & 7u)) & 1u) != 0;
}

static void timer_stop(void)
{
	TIM6->CR1 = 0;
	TIM6->DIER = 0;
	HAL_NVIC_DisableIRQ(TIM6_DAC_IRQn);
	TIM6->SR = 0;
}

static void timer_start(uint32_t rate)
{
	__HAL_RCC_TIM6_CLK_ENABLE();
	uint32_t pclk = HAL_RCC_GetPCLK1Freq();
	uint32_t clk = ((RCC->CFGR & RCC_CFGR_PPRE1) == RCC_CFGR_PPRE1_DIV1) ? pclk : 2u * pclk;	// APB1 timer clock
	TIM6->CR1 = 0;
	TIM6->PSC = 1;					// the timer clock / 2
	TIM6->ARR = (clk / 2u + rate / 2u) / rate - 1u;
	TIM6->CNT = 0;
	TIM6->EGR = TIM_EGR_UG;				// load PSC
	TIM6->SR = 0;
	TIM6->DIER = TIM_DIER_UIE;
	HAL_NVIC_SetPriority(TIM6_DAC_IRQn, AFSK_IRQ_PRIORITY, 0);
	HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn);
	TIM6->CR1 = TIM_CR1_CEN;
}

static uint8_t sample_value(bool mark)
{
	int32_t a = mark ? amp_mark : amp_space;
	int32_t v = (int32_t)base + (a * sine[phase >> (32u - SINE_BITS)]) / 127;
	v = v > 127 ? 127 : v < -128 ? -128 : v;
	return (uint8_t)(int8_t)v;
}

void TIM6_DAC_IRQHandler(void)
{
	if ((TIM6->SR & TIM_SR_UIF) == 0) {
		return;
	}
	TIM6->SR = (uint16_t)~TIM_SR_UIF;
	uint16_t i = sym;
	if (i >= nbits) {
		timer_stop();		// the last symbol has had its full time
		busy = false;
		return;
	}
	bool mark = symbol(i);
	uint32_t t0 = DWT->CYCCNT;
	if (hrc_write(dev, HRC_PAGE_SYS, R_MOD1_OFFSET, sample_value(mark))) {
		samples++;
	} else {
		failed++;
	}
	uint32_t dt = DWT->CYCCNT - t0;
	if (dt > max_cycles) {
		max_cycles = dt;
	}
	phase += mark ? step_mark : step_space;
	if (++sub >= SAMPLES_PER_SYMBOL) {
		sub = 0;
		sym = (uint16_t)(i + 1u);
	}
}

void stm32_hrc_afsk_init(hrc_t *d, const stm32_hrc_afsk_board_t *b)
{
	dev = d;
	hooks = b;
}

bool stm32_hrc_afsk_tx_start(const uint8_t *t, uint16_t n, uint16_t baud, uint16_t mark, uint16_t space, uint8_t level)
{
	if (dev == NULL || hooks == NULL || busy || n == 0 || baud == 0 || mark == 0 || space == 0) {
		return false;
	}
	uint8_t b0 = 0;
	if (!hrc_read(dev, HRC_PAGE_SYS, R_MOD1_OFFSET, &b0) || !hooks->begin()) {
		return false;
	}
	base = (int8_t)b0;
	started = true;
	uint32_t rate = (uint32_t)baud * SAMPLES_PER_SYMBOL;
	step_mark = (uint32_t)(((uint64_t)mark << 32) / rate);
	step_space = (uint32_t)(((uint64_t)space << 32) / rate);
	// The tone a radio's microphone path sends is pre-emphasized (6 dB an octave): the higher tone louder
	uint32_t hi = mark > space ? mark : space, lo = mark > space ? space : mark;
	int32_t peak = (int32_t)hooks->nominal_steps * level / 50;
	uint32_t ratio_q8 = twist_pct != 0 ? (uint32_t)twist_pct * 256u / 100u : PREEMPH_Q8(lo, hi);
	int32_t low_peak = (int32_t)((uint32_t)peak * ratio_q8 / 256u);
	amp_mark = mark >= space ? peak : low_peak;
	amp_space = space >= mark ? peak : low_peak;
	tones = t;
	nbits = n;
	sym = 0;
	sub = 0;
	phase = 0;
	busy = true;
	timer_start(rate);
	return true;
}

bool stm32_hrc_afsk_tx_busy(void)
{
	return busy;
}

void stm32_hrc_afsk_tx_stop(void)
{
	timer_stop();
	busy = false;
	if (!started) {
		return;
	}
	started = false;
	(void)hrc_write(dev, HRC_PAGE_SYS, R_MOD1_OFFSET, (uint8_t)base);
	hooks->end();
}

uint8_t stm32_hrc_afsk_twist(uint8_t pct, bool set)
{
	if (set) {
		twist_pct = pct;
	}
	return twist_pct;
}

void stm32_hrc_afsk_stats(uint32_t *s, uint32_t *f, uint32_t *max_us)
{
	*s = samples;
	*f = failed;
	*max_us = max_cycles / (SystemCoreClock / 1000000u);
}

const hal_afsk_t stm32_hrc_afsk = {
	.tx_start = stm32_hrc_afsk_tx_start,
	.tx_busy = stm32_hrc_afsk_tx_busy,
	.tx_stop = stm32_hrc_afsk_tx_stop,
};

#endif

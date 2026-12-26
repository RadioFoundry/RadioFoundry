// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// MD-380 receive tap (hal_baseband_t): the FM receiver's discriminator, read by the MCU on two pins
// (docs/spec/hardware-md380.md 4.11). The audio filters split it: PC3 (2T/5T) carries about 300 Hz to 3 kHz, PA2
// (QT_DQT_IN) what is below. One filter over both puts them together again, flat from a few Hz to 3.6 kHz, for the soft
// modem: the HR_C5000 gives the MCU neither symbols nor samples of its own.
//
// TIM2 starts an ADC2 scan of the two pins 24000 times a second into a circular DMA buffer; each half-transfer
// interrupt runs the filter at every third scan and leaves 8 kHz samples in a ring. The filters' supply is FM_SW, which
// md380_disc_power holds on while the tap runs.
#include "config.h"

#if CONFIG_AIR
#include <string.h>
#include "FreeRTOS.h"
#include "md380.h"
#include "pins.h"
#include "platform.h"
#include "dsp/flatfill.h"
#include "dsp/fxp.h"
#include "hal_time.h"
#include "hrc/dmr_glue.h"
#include "disc_fir_md380.h"

#define SCAN_HZ		24000u
#define RATE_HZ		8000u
#define DECIM		(SCAN_HZ / RATE_HZ)
#define HALF_OUT	32u				// samples a half buffer: an interrupt every 4 ms
#define HALF_SCANS	(HALF_OUT * DECIM)
#define PINS		2u
#define RING		512u				// 64 ms; a power of two
#define HIST		(DISC_TAPS - 1u)		// scans the filter needs from before a half
#define LOOK		24u				// scans held back, so a flattened peak ends before the filter sees it
#define FILL_OVERLAP	(FLATFILL_MAX + 3u)
#define IRQ_PRIORITY	7				// no RTOS calls in the handler
#define MID		2048				// the pins idle near half the ADC's range
#define DMA_FLAGS	(DMA_LISR_TCIF2 | DMA_LISR_HTIF2 | DMA_LISR_TEIF2 | DMA_LISR_DMEIF2 | DMA_LISR_FEIF2)
#define TIM_HZ		72000000u			// APB1 timer clock (platform/stm32f4/clock.c)

// PC3 first, then PA2, as the filter's taps lie
static volatile uint16_t raw[2u * HALF_SCANS * PINS];
// Aligned for the filter's word loads
static int16_t line[(HIST + HALF_SCANS + LOOK) * PINS] __attribute__((aligned(4)));
static int16_t ring[RING];
// How far past the cut the pin would have gone, per run length: measured on known calls in every mode
static const uint8_t pc3_height[FLATFILL_MAX - FLATFILL_MIN + 1] = {
	36, 53, 68, 75, 85, 93, 87, 55, 47, 37, 25, 25, 25, 25, 25, 25, 25, 25,
};
// PC3 runs out of range on a long run of the outer symbols: at the ADC's own ends on one radio, up to 470 counts above
// its zero on another. The limit keeps the filter's sum inside 32 bits
static const flatfill_t pc3_flat = {
	.lo = 900 - MID, .hi = 4080 - MID, .step = 20, .limit = 4000, .height = pc3_height,
};
static volatile uint32_t head;		// samples made since the start, by the interrupt
static uint32_t tail;			// ... and read
static uint32_t t_start;		// the time of sample 0 at the antenna, moved past the halves lost up to lost_seen
static volatile uint32_t lost, lost_at;	// halves lost, and the first sample after the last of them, by the interrupt
static uint32_t lost_seen;
static bool running;

void DMA2_Stream2_IRQHandler(void)
{
	uint32_t isr = DMA2->LISR & DMA_FLAGS;
	DMA2->LIFCR = isr;	// what was read alone: a half that ends now interrupts again (the bits are LISR's)
	if (!(isr & (DMA_LISR_HTIF2 | DMA_LISR_TCIF2))) {
		return;
	}
	bool second = (isr & DMA_LISR_TCIF2) != 0;
	if (second && (isr & DMA_LISR_HTIF2)) {
		// A half late (nothing holds this interrupt off for two): only the one the DMA isn't in now is whole
		second = DMA2_Stream2->NDTR > HALF_SCANS * PINS;
		lost_at = head;
		lost++;
	}
	const volatile uint16_t *p = &raw[second ? HALF_SCANS * PINS : 0u];
	int16_t *in = &line[(HIST + LOOK) * PINS];
	for (uint32_t i = 0; i < HALF_SCANS * PINS; i++) {
		in[i] = (int16_t)(p[i] - MID);
	}
	(void)flatfill(line, PINS, HIST + LOOK - FILL_OVERLAP, HIST + LOOK + HALF_SCANS, &pc3_flat);
	uint32_t h = head;
	for (uint32_t o = 0; o < HALF_OUT; o++) {
		int32_t y = fxp_dot16(disc_fir, &line[(o * DECIM + DECIM - 1u) * PINS], DISC_TAPS * PINS) >> DISC_SHIFT;
#if RFOUNDRY_BAND_VHF
		y = -y;	// the receiver mixes from above the signal here, from below at UHF: positive is above the carrier
#endif
		ring[h % RING] = fxp_sat16(y);
		h++;
	}
	memmove(line, &line[HALF_SCANS * PINS], (HIST + LOOK) * PINS * sizeof(line[0]));
	__atomic_thread_fence(__ATOMIC_RELEASE);	// the samples before the count that shows them
	head = h;	// a reader more than the ring behind loses the oldest
}

// The timer, the ADC and its DMA from the start: at rx_start, and after an overrun stopped them
static void scan_start(void)
{
	TIM2->CR1 = 0;
	HAL_NVIC_DisableIRQ(DMA2_Stream2_IRQn);
	DMA2_Stream2->CR = 0;
	while (DMA2_Stream2->CR & DMA_SxCR_EN) {
	}
	DMA2->LIFCR = DMA_FLAGS;
	DMA2_Stream2->PAR = (uint32_t)&ADC2->DR;
	DMA_RAM_OK(raw);
	DMA2_Stream2->M0AR = (uint32_t)raw;
	DMA2_Stream2->NDTR = 2u * HALF_SCANS * PINS;
	DMA2_Stream2->FCR = 0;	// direct mode
	// Channel 1 (ADC2), peripheral to memory, 16-bit both sides, memory increment, circular, both interrupts
	DMA2_Stream2->CR = DMA_SxCR_CHSEL_0 | DMA_SxCR_MSIZE_0 | DMA_SxCR_PSIZE_0 | DMA_SxCR_MINC | DMA_SxCR_CIRC |
			   DMA_SxCR_HTIE | DMA_SxCR_TCIE;
	memset(line, 0, sizeof line);
	head = tail = 0;
	lost = lost_at = lost_seen = 0;
	HAL_NVIC_SetPriority(DMA2_Stream2_IRQn, IRQ_PRIORITY, 0);
	HAL_NVIC_EnableIRQ(DMA2_Stream2_IRQn);
	DMA2_Stream2->CR |= DMA_SxCR_EN;

	ADC2->CR2 = 0;
	ADC2->SR = 0;
	ADC2->CR1 = ADC_CR1_SCAN;				// 12-bit
	// 84 cycles each: a scan is 192 ADC cycles, 21 us of the 41.7 between two
	ADC2->SMPR1 = 4u << ADC_SMPR1_SMP13_Pos;
	ADC2->SMPR2 = 4u << ADC_SMPR2_SMP2_Pos;
	ADC2->SQR1 = (PINS - 1u) << ADC_SQR1_L_Pos;
	ADC2->SQR3 = (uint32_t)ADC_CH_DISC | (uint32_t)ADC_CH_QT << 5;
	// Started by TIM2's TRGO (EXTSEL 6), rising edge
	ADC2->CR2 = ADC_CR2_EXTEN_0 | (6u << ADC_CR2_EXTSEL_Pos) | ADC_CR2_DMA | ADC_CR2_DDS | ADC_CR2_ADON;
	hal_delay_us(5);	// ADC stabilization time

	TIM2->PSC = 0;
	TIM2->ARR = TIM_HZ / SCAN_HZ - 1u;
	TIM2->CNT = 0;
	TIM2->CR2 = TIM_CR2_MMS_1;	// TRGO on update
	TIM2->EGR = TIM_EGR_UG;
	TIM2->SR = 0;
	t_start = hrc_glue_air_now_us() - DISC_DELAY_US - LOOK * 1000000u / SCAN_HZ;
	TIM2->CR1 = TIM_CR1_CEN;
}

// The registers are shared with other tasks' clocks (the GPS receiver's UART): read and written in one piece. TIM2 and
// DMA2 stay on: ADC1's scan uses DMA2 too
static void clocks(bool on)
{
	uint32_t primask = __get_PRIMASK();
	__disable_irq();
	if (on) {
		RCC->APB2ENR |= RCC_APB2ENR_ADC2EN;
		RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
		RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
	} else {
		RCC->APB2ENR &= ~RCC_APB2ENR_ADC2EN;
	}
	(void)RCC->AHB1ENR;
	__set_PRIMASK(primask);
}

static bool rx_start(void)
{
	if (running) {
		return true;
	}
	if (!md380_disc_power(true)) {
		return false;
	}
	stm32_pin_analog(PIN_PORT(PIN_DISC_AF), PIN_MASK(PIN_DISC_AF));
	stm32_pin_analog(PIN_PORT(PIN_QT_IN), PIN_MASK(PIN_QT_IN));
	clocks(true);
	// The common prescaler (PCLK2 / 8) is the ADC1 scan's (power_md380.c), set at power-up
	scan_start();
	running = true;
	return true;
}

static void rx_stop(void)
{
	if (!running) {
		return;
	}
	TIM2->CR1 = 0;
	HAL_NVIC_DisableIRQ(DMA2_Stream2_IRQn);
	ADC2->CR2 = 0;
	DMA2_Stream2->CR = 0;
	while (DMA2_Stream2->CR & DMA_SxCR_EN) {
	}
	clocks(false);
	running = false;
	(void)md380_disc_power(false);
}

// Moves the reader past a hole, so the samples of one read are one stretch of time: past a lost half (what was unread
// before it goes too), and past what the ring no longer holds. True when it moved
static bool skip_hole(void)
{
	uint32_t l, at, h = head, from = tail;

	do {
		l = lost;
		at = lost_at;
	} while (l != lost);
	bool moved = l != lost_seen;
	if (moved) {
		if ((int32_t)(at - tail) > 0) {
			tail = at;
		}
		t_start += (l - lost_seen) * (HALF_OUT * (1000000u / RATE_HZ));
		lost_seen = l;
	}
	if ((int32_t)(h - tail) > (int32_t)(RING - HALF_OUT)) {
		tail = h - (RING - 2u * HALF_OUT);
	}
	return moved || tail != from;
}

static uint16_t rx_read(int16_t *buf, uint16_t max)
{
	if (!running) {
		return 0;	// what was left at the stop is old
	}
	// An overrun stops the ADC's requests, a transfer error the stream, both until a new start
	if ((ADC2->SR & ADC_SR_OVR) || !(DMA2_Stream2->CR & DMA_SxCR_EN)) {
		scan_start();
		return 0;
	}
	uint32_t h = head;	// before the check: a half lost after it is behind this read's end
	__atomic_thread_fence(__ATOMIC_ACQUIRE);	// pairs with the interrupt's
	if (skip_hole()) {
		return 0;	// a hole since the caller asked for the time: the next rx_time_us and read are after it
	}
	uint32_t n = h - tail;
	if (n > max) {
		n = max;
	}
	for (uint32_t i = 0; i < n; i++) {
		buf[i] = ring[(tail + i) % RING];
	}
	tail += n;
	return (uint16_t)n;
}

static uint32_t rx_time_us(void)
{
	(void)skip_hole();
	return t_start + tail * (1000000u / RATE_HZ);
}

// rx_lo_hz: the coupling capacitors' corners, about 5 Hz. The filter's level is nominal: the radio's own gain sets the
// counts per kHz, so the soft modem tracks them
const hal_baseband_t md380_baseband = {
	.rx_rate_hz = RATE_HZ, .rx_channels = 1, .rx_lo_hz = 5, .rx_hi_hz = 3600, .rx_counts_per_khz = 0,
	.rx_start = rx_start, .rx_read = rx_read, .rx_stop = rx_stop, .now_us = hrc_glue_air_now_us,
	.rx_time_us = rx_time_us,
};
#endif

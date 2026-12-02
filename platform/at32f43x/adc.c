// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// ADC1, one channel at a time by software trigger: a board's key ladders, knobs and supply sense. A conversion takes
// a few microseconds, so callers from any task share it inside a short critical section.
//
// The stream (receive audio): ADC2 on its own, so the reads above never cost the stream a sample. TMR7's overflow
// starts each conversion, so the sample times are the crystal's, with no interrupt latency in them, and DMA1 channel 2
// (request ADC2 on the flexible mapping) stores each reading in a circular buffer. Its half and full transfer
// interrupts are the reader's (mcu_io.h). The whole SRAM is reachable by DMA
#include "platform.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"

#define SPINS	100000u

static bool ready;

#define STREAM_DMA_CH	2u
#define STREAM_TMR	TMR_BASE(7)

static void wait_clear(uint32_t b, uint32_t bit)
{
	for (uint32_t n = 0; n < SPINS && (ADC_CTRL2(b) & bit); n++) {
	}
}

// ADC b (its clock on) set up for one conversion at 47.5 cycles a channel (code 4): long enough for the ladders' and
// dividers' source impedance, and a conversion (about 2 us) stays well inside one audio sampling period (the longest,
// 640.5, takes over 20 us). Then on and calibrated
static void setup(uint32_t b)
{
	ADC_CTRL1(b) = 0;	// 12 bits, no scan
	ADC_CTRL2(b) = 0;	// right aligned, single conversion
	ADC_SPT1(b) = 0x04924924u;
	ADC_SPT2(b) = 0x24924924u;
	ADC_OSQ1(b) = 0;	// one conversion in the ordinary sequence
	ADC_CTRL2(b) |= ADC_CTRL2_ADCEN;
	for (uint32_t n = 0; n < SPINS && !(ADC_STS(b) & ADC_STS_RDY); n++) {
	}
	hal_delay_ms(1);
	ADC_CTRL2(b) |= ADC_CTRL2_ADCALINIT;
	wait_clear(b, ADC_CTRL2_ADCALINIT);
	ADC_CTRL2(b) |= ADC_CTRL2_ADCAL;
	wait_clear(b, ADC_CTRL2_ADCAL);
}

void at32_adc_init(void)
{
	if (ready) {
		return;
	}
	CRM_APB2EN |= CRM_APB2EN_ADC1EN;
	(void)CRM_APB2EN;
	ADCCOM_CCTRL = (ADCCOM_CCTRL & ~ADCCOM_CCTRL_ADCDIV_MASK) | ADCCOM_CCTRL_ADCDIV_4;
	setup(ADC1_BASE);
	ready = true;
}

uint16_t at32_adc_read(uint8_t ch)
{
	if (!ready) {
		return 0;
	}
	bool rtos = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if (rtos) {
		taskENTER_CRITICAL();
	}
	ADC_OSQ3(ADC1_BASE) = ch & 0x1Fu;
	ADC_STS(ADC1_BASE) = 0;
	ADC_CTRL2(ADC1_BASE) |= ADC_CTRL2_OCSWTRG;
	uint32_t n = 0;
	while (!(ADC_STS(ADC1_BASE) & ADC_STS_OCCE) && ++n < SPINS) {
	}
	uint16_t v = (uint16_t)(ADC_ODT(ADC1_BASE) & 0xFFFu);
	if (rtos) {
		taskEXIT_CRITICAL();
	}
	return v;
}

void at32_adc_stream_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len)
{
	static bool ready2;

	at32_adc_stream_stop();
	at32_adc_init();		// the common clock divider
	CRM_APB2EN |= CRM_APB2EN_ADC2EN;
	CRM_APB1EN |= CRM_APB1EN_TMR2EN << 5;	// TMR7
	CRM_AHBEN1 |= CRM_AHBEN1_DMA1EN;
	(void)CRM_AHBEN1;
	if (!ready2) {
		setup(ADC2_BASE);
		ready2 = true;
	}
	ADC_OSQ3(ADC2_BASE) = ch & 0x1Fu;
	ADC_CTRL2(ADC2_BASE) = ADC_CTRL2_ADCEN | ADC_CTRL2_OCDMAEN | ADC_CTRL2_OCDRCEN | ADC_CTRL2_OCETE_RISE |
		ADC_CTRL2_OCTESEL_TMR7;

	DMA_CLR(DMA1_BASE) = DMA_CLR_ALL(STREAM_DMA_CH);
	DMA_MUXSEL(DMA1_BASE) = DMA_MUXSEL_TBL_SEL;
	DMA_MUXCCTRL(DMA1_BASE, STREAM_DMA_CH) = DMA_REQ_ADC2;
	DMA_CPADDR(DMA1_BASE, STREAM_DMA_CH) = (uint32_t)(uintptr_t)&ADC_ODT(ADC2_BASE);
	DMA_CMADDR(DMA1_BASE, STREAM_DMA_CH) = (uint32_t)(uintptr_t)buf;
	DMA_CDTCNT(DMA1_BASE, STREAM_DMA_CH) = len;
	DMA_CCTRL(DMA1_BASE, STREAM_DMA_CH) = DMA_CCTRL_PWIDTH_16 | DMA_CCTRL_MWIDTH_16 | DMA_CCTRL_MINCM |
		DMA_CCTRL_LM | DMA_CCTRL_HDTIEN | DMA_CCTRL_FDTIEN | DMA_CCTRL_CHPL_HIGH;
	DMA_CCTRL(DMA1_BASE, STREAM_DMA_CH) |= DMA_CCTRL_CHEN;

	MCU_TIM_CR1(STREAM_TMR) = MCU_TIM_CR1_URS;
	TMR_CTRL2(STREAM_TMR) = TMR_CTRL2_PTOS_OVF;
	MCU_TIM_PSC(STREAM_TMR) = 0;
	MCU_TIM_ARR(STREAM_TMR) = SystemCoreClock / hz - 1u;
	MCU_TIM_EGR(STREAM_TMR) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(STREAM_TMR) = 0;
	MCU_TIM_CR1(STREAM_TMR) |= MCU_TIM_CR1_CEN;
}

void at32_adc_stream_stop(void)
{
	if (!(CRM_APB2EN & CRM_APB2EN_ADC2EN)) {
		return;
	}
	MCU_TIM_CR1(STREAM_TMR) = 0;
	DMA_CCTRL(DMA1_BASE, STREAM_DMA_CH) = 0;
	DMA_CLR(DMA1_BASE) = DMA_CLR_ALL(STREAM_DMA_CH);
	ADC_CTRL2(ADC2_BASE) &= ~(ADC_CTRL2_OCDMAEN | ADC_CTRL2_OCDRCEN);
}

uint16_t at32_adc_stream_left(void)
{
	return (uint16_t)DMA_CDTCNT(DMA1_BASE, STREAM_DMA_CH);
}

void at32_adc_stream_ack(void)
{
	DMA_CLR(DMA1_BASE) = DMA_CLR_ALL(STREAM_DMA_CH);
}

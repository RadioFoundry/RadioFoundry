// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// ADC0, one channel at a time by software trigger: a board's key ladders, knobs and supply sense. A conversion takes
// a few microseconds, so callers from any task share it inside a short critical section.
//
// The stream (receive audio): ADC2 on its own, so the reads above never cost the stream a sample. TIMER7's update
// starts each conversion, so the sample times are the crystal's, with no interrupt latency in them, and DMA1 channel 4
// stores each reading in a circular buffer. Its half and full transfer interrupts are the reader's (mcu_io.h). The
// whole of the GD32F303's SRAM is reachable by DMA
#include "platform.h"
#include "hal_time.h"
#if !defined(BOOT_STAGE)
#include "FreeRTOS.h"
#include "task.h"
#endif

static bool ready;
#define STREAM_DMA_CH	4u

// Calibrate ADC b (on, its clock on) and leave it on
static void calibrate(uint32_t b)
{
	ADC_CTL1(b) |= ADC_CTL1_ADCON;
	hal_delay_ms(1);
	ADC_CTL1(b) |= ADC_CTL1_RSTCLB;
	while (ADC_CTL1(b) & ADC_CTL1_RSTCLB) {
	}
	ADC_CTL1(b) |= ADC_CTL1_CLB;
	while (ADC_CTL1(b) & ADC_CTL1_CLB) {
	}
}

void gd32_adc_init(void)
{
	if (ready) {
		return;
	}
	RCU_APB2EN |= RCU_APB2EN_ADC0EN;
	ADC_CTL1(ADC0_BASE) = ADC_CTL1_ETERC | ADC_CTL1_ETSRC_SW;
	// The longest sample time on every channel (239.5 cycles): the ladders and dividers have high source impedance
	ADC_SAMPT0(ADC0_BASE) = 0x00FFFFFFu;
	ADC_SAMPT1(ADC0_BASE) = 0x3FFFFFFFu;
	ADC_RSQ0(ADC0_BASE) = 0;	// one conversion in the regular sequence
	calibrate(ADC0_BASE);
	ready = true;
}

uint16_t gd32_adc_read(uint8_t ch)
{
	if (!ready) {
		return 0;
	}
#if defined(BOOT_STAGE)
	const bool rtos = false;	// a BL2 has one thread
#else
	bool rtos = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if (rtos) {
		taskENTER_CRITICAL();
	}
#endif
	ADC_RSQ2(ADC0_BASE) = ch & 0x1Fu;
	ADC_STAT(ADC0_BASE) = 0;
	ADC_CTL1(ADC0_BASE) |= ADC_CTL1_SWRCST;
	uint32_t n = 0;
	while (!(ADC_STAT(ADC0_BASE) & ADC_STAT_EOC) && ++n < 100000u) {
	}
	uint16_t v = (uint16_t)(ADC_RDATA(ADC0_BASE) & 0xFFFu);
#if !defined(BOOT_STAGE)
	if (rtos) {
		taskEXIT_CRITICAL();
	}
#else
	(void)rtos;
#endif
	return v;
}

#if !defined(BOOT_STAGE)

void gd32_adc_stream_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len)
{
	static bool cal;

	gd32_adc_stream_stop();
	RCU_APB2EN |= RCU_APB2EN_ADC2EN | RCU_APB2EN_TIMER7EN;
	RCU_AHBEN |= RCU_AHBEN_DMA1EN;
	(void)RCU_AHBEN;
	ch &= 0x1Fu;
	// The longest sample time (239.5 cycles, 12.6 us a conversion at 20 MHz, 10.5 us at 24 MHz; clock.c): within a
	// period at 64 kHz, and its aperture is a first low-pass against what the pin carries past the band
	if (ch < 10u) {
		ADC_SAMPT1(ADC2_BASE) = 7u << (3u * ch);
	} else {
		ADC_SAMPT0(ADC2_BASE) = 7u << (3u * (ch - 10u));
	}
	ADC_RSQ0(ADC2_BASE) = 0;	// one conversion
	ADC_RSQ2(ADC2_BASE) = ch;
	if (!cal) {
		calibrate(ADC2_BASE);
		cal = true;
	}
	ADC_CTL1(ADC2_BASE) = ADC_CTL1_ADCON | ADC_CTL1_DMA | ADC_CTL1_ETERC | ADC_CTL1_ETSRC_T7_TRGO;

	DMA_INTC(DMA1_BASE) = DMA_INTC_ALL(STREAM_DMA_CH);
	DMA_CHPADDR(DMA1_BASE, STREAM_DMA_CH) = (uint32_t)&ADC_RDATA(ADC2_BASE);
	DMA_CHMADDR(DMA1_BASE, STREAM_DMA_CH) = (uint32_t)buf;
	DMA_CHCNT(DMA1_BASE, STREAM_DMA_CH) = len;
	DMA_CHCTL(DMA1_BASE, STREAM_DMA_CH) = DMA_CHCTL_PWIDTH_16 | DMA_CHCTL_MWIDTH_16 | DMA_CHCTL_MNAGA |
		DMA_CHCTL_CMEN | DMA_CHCTL_HTFIE | DMA_CHCTL_FTFIE | DMA_CHCTL_PRIO_HIGH;
	DMA_CHCTL(DMA1_BASE, STREAM_DMA_CH) |= DMA_CHCTL_CHEN;

	TIMER_CTL0(TIMER7_BASE) = TIMER_CTL0_UPS;
	TIMER_CTL1(TIMER7_BASE) = TIMER_CTL1_MMC_UPDATE;
	TIMER_PSC(TIMER7_BASE) = 0;
	TIMER_CAR(TIMER7_BASE) = SystemCoreClock / hz - 1u;
	TIMER_SWEVG(TIMER7_BASE) = TIMER_SWEVG_UPG;
	TIMER_INTF(TIMER7_BASE) = 0;
	TIMER_CTL0(TIMER7_BASE) |= TIMER_CTL0_CEN;
}

void gd32_adc_stream_stop(void)
{
	if (!(RCU_APB2EN & RCU_APB2EN_ADC2EN)) {
		return;
	}
	TIMER_CTL0(TIMER7_BASE) = 0;
	DMA_CHCTL(DMA1_BASE, STREAM_DMA_CH) = 0;
	DMA_INTC(DMA1_BASE) = DMA_INTC_ALL(STREAM_DMA_CH);
	ADC_CTL1(ADC2_BASE) &= ~ADC_CTL1_DMA;
}

uint16_t gd32_adc_stream_left(void)
{
	return (uint16_t)DMA_CHCNT(DMA1_BASE, STREAM_DMA_CH);
}

void gd32_adc_stream_ack(void)
{
	DMA_INTC(DMA1_BASE) = DMA_INTC_ALL(STREAM_DMA_CH);
}
#endif

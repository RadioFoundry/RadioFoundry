// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// ADC1, one channel at a time by software trigger: a board's key ladders, knobs and supply sense, at 12 bits (the
// 14-bit converter run at 12, the scale the boards' thresholds use). A conversion takes a few microseconds, so callers
// from any task share it inside a short critical section.
//
// The stream (receive audio): ADC4 on its own, so the reads above never cost the stream a sample. TIM15's update
// (TRGO, ADC4 trigger 3) starts each conversion, so the sample times are the crystal's with no interrupt latency in
// them, and GPDMA1 channel 0 (request 1, adc4_dma) stores each reading in a circular buffer. GPDMA has no circular
// flag: the channel's linked list is one node that reloads the block size and the destination (UB1, UDA) and keeps
// its own link (ULL clear), so the block repeats until the channel is stopped (RM0456, GPDMA linked-list mode). Its
// half and full transfer events (TCEM block level) are the reader's interrupt (mcu_io.h).
//
// The clock: HSE (12 MHz) undivided for both converters, well under their maximum. Both run at once, so ADC4 holds
// a conversion while ADC1 samples (VREFPROT and VREFSECSMP, RM0456 "Concurrent operation with another ADC"), which
// needs the same clock source on both. A channel must be preselected (PCSEL) on ADC1 before it converts; each one is
// added as it is first used
#include "platform.h"
#include "hal_time.h"
#if !defined(BOOT_STAGE)
#include "FreeRTOS.h"
#include "task.h"
#endif

#define SPINS		100000u
#define ADCDACSEL_HSE	3u
#define RES_12		1u
// Bits software may only set in CR: a read-modify-write must write them as 0 to leave them be
#define CR_RS		(ADC_CR_ADCAL | ADC_CR_JADSTP | ADC_CR_ADSTP | ADC_CR_JADSTART | ADC_CR_ADSTART | ADC_CR_ADDIS | \
			 ADC_CR_ADEN)

static bool ready;

static void cr_set(uint32_t bits)
{
	ADC1->CR = (ADC1->CR & ~CR_RS) | bits;
}

static void wait(volatile uint32_t *reg, uint32_t bit, bool set)
{
	for (uint32_t n = 0; n < SPINS && ((*reg & bit) != 0) != set; n++) {
	}
}

static void preselect(uint8_t ch)
{
	ADC1->PCSEL |= 1u << (ch & 0x1Fu);
}

void u5_adc_init(void)
{
	if (ready) {
		return;
	}
	RCC->CCIPR3 = (RCC->CCIPR3 & ~RCC_CCIPR3_ADCDACSEL) | (ADCDACSEL_HSE << RCC_CCIPR3_ADCDACSEL_Pos);
	RCC->AHB2ENR1 |= RCC_AHB2ENR1_ADC12EN;
	(void)RCC->AHB2ENR1;
	ADC12_COMMON->CCR &= ~ADC_CCR_PRESC;	// undivided
	// A bootloader may leave the converter enabled, and a write of 0 doesn't disable it: stop and disable it first.
	// Calibrating an enabled converter never ends, and its injected group then never converts
	if ((ADC1->CR & ADC_CR_ADEN) != 0) {
		cr_set(ADC_CR_ADSTP | ADC_CR_JADSTP);
		wait(&ADC1->CR, ADC_CR_ADSTART | ADC_CR_JADSTART, false);
		cr_set(ADC_CR_ADDIS);
		wait(&ADC1->CR, ADC_CR_ADEN, false);
	}
	// Out of deep power-down, the regulator on, then the calibration with the linearity part
	ADC1->CR = 0;
	cr_set(ADC_CR_ADVREGEN);
	wait(&ADC1->ISR, ADC_ISR_LDORDY, true);
	hal_delay_us(20);
	cr_set(ADC_CR_ADVREGEN | ADC_CR_ADCALLIN | ADC_CR_ADCAL);
	// The calibration with the linearity part takes milliseconds, longer than a spin count covers at the core clock
	for (uint32_t t0 = hal_millis(); (ADC1->CR & ADC_CR_ADCAL) != 0 && hal_millis() - t0 < 50u;) {
	}
	// ADEN may be set only with every CR bit but ADVREGEN clear (ADCALLIN too)
	ADC1->CR = ADC_CR_ADVREGEN;
	ADC1->CFGR1 = RES_12 << ADC_CFGR1_RES_Pos;	// right aligned, single conversion, overwrite on overrun
	ADC1->CFGR2 = 0;
	// 36 cycles on every channel (code 4): long enough for the ladders' and dividers' source impedance
	ADC1->SMPR1 = 0x24924924u;
	ADC1->SMPR2 = 0x24924924u;
	ADC1->SQR1 = 0;			// one conversion in the regular sequence
	ADC1->ISR = ADC_ISR_ADRDY;
	cr_set(ADC_CR_ADEN);
	wait(&ADC1->ISR, ADC_ISR_ADRDY, true);
	ready = true;
}

static uint16_t convert(uint8_t ch)
{
	ADC1->SQR1 = (uint32_t)(ch & 0x1Fu) << ADC_SQR1_SQ1_Pos;
	ADC1->ISR = ADC_ISR_EOC;
	cr_set(ADC_CR_ADSTART);
	uint32_t n = 0;
	while (!(ADC1->ISR & ADC_ISR_EOC) && ++n < SPINS) {
	}
	return (uint16_t)(ADC1->DR & 0xFFFu);
}

uint16_t u5_adc_read(uint8_t ch)
{
	if (!ready) {
		return 0;
	}
#if defined(BOOT_STAGE)
	preselect(ch);	// a first stage has one thread
	return convert(ch);
#else
	bool rtos = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if (rtos) {
		taskENTER_CRITICAL();
	}
	preselect(ch);
	uint16_t v = convert(ch);
	if (rtos) {
		taskEXIT_CRITICAL();
	}
	return v;
#endif
}

// --- The stream ---
#define STREAM_DMA		GPDMA1_Channel0
#define STREAM_REQ		1u	// adc4_dma
#define STREAM_EXTSEL		3u	// tim15_trgo
#define STREAM_TIM		TIM15
#define SMP_39_5		5u	// 39.5 ADC clocks: 4.3 us a conversion at 12 MHz, under the 15.6 us of 64 kHz

// The node the channel reloads after each block: the block size and the destination (the order RM0456 gives the
// linked-list item's words: BR1 before DAR). In SRAM, which GPDMA reaches; LBAR takes its upper half
static volatile uint32_t stream_node[2] __attribute__((aligned(4)));
static bool ready4;

static void adc4_init(void)
{
	u5_adc_init();			// the kernel clock (ADCDACSEL) both converters share
	RCC->AHB3ENR |= RCC_AHB3ENR_ADC4EN;
	(void)RCC->AHB3ENR;
	ADC4_COMMON->CCR &= ~ADC_CCR_PRESC;	// undivided, as ADC1
	if ((ADC4->CR & ADC_CR_ADEN) != 0) {
		ADC4->CR = ADC_CR_ADVREGEN | ADC_CR_ADSTP;
		wait(&ADC4->CR, ADC_CR_ADSTART, false);
		ADC4->CR = ADC_CR_ADVREGEN | ADC_CR_ADDIS;
		wait(&ADC4->CR, ADC_CR_ADEN, false);
	}
	ADC4->PWRR = ADC4_PWRR_VREFPROT | ADC4_PWRR_VREFSECSMP;	// out of deep power-down; both set together
	ADC4->ISR = ADC_ISR_LDORDY;
	ADC4->CR = ADC_CR_ADVREGEN;
	wait(&ADC4->ISR, ADC_ISR_LDORDY, true);
	ADC4->CR = ADC_CR_ADVREGEN | ADC_CR_ADCAL;
	for (uint32_t t0 = hal_millis(); (ADC4->CR & ADC_CR_ADCAL) != 0 && hal_millis() - t0 < 50u;) {
	}
	ready4 = true;
}

void u5_adc_stream_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len)
{
	u5_adc_stream_stop();
	if (!ready4) {
		adc4_init();
	}
	u5_clock_bit(&RCC->APB2ENR, RCC_APB2ENR_TIM15EN, true);
	u5_clock_bit(&RCC->AHB1ENR, RCC_AHB1ENR_GPDMA1EN, true);

	// 12 bits right aligned (RES 0), one channel (CHSELR bit map), a conversion on each rising trigger, every reading
	// a DMA request (DMACFG: circular), the newest kept on an overrun
	ADC4->CFGR1 = ADC4_CFGR1_DMAEN | ADC4_CFGR1_DMACFG | (STREAM_EXTSEL << ADC4_CFGR1_EXTSEL_Pos) | ADC_CFGR1_EXTEN_0 |
		ADC_CFGR1_OVRMOD;
	ADC4->CFGR2 = 0;
	ADC4->SMPR1 = SMP_39_5;		// SMP1 for every channel (SMPSEL clear)
	ADC4->CHSELR = 1u << (ch & 0x1Fu);
	ADC4->ISR = ADC_ISR_OVR | ADC_ISR_EOC | ADC_ISR_EOS;
	if ((ADC4->CR & ADC_CR_ADEN) == 0) {	// a stop leaves it on, and ADRDY rises only when it is switched on
		ADC4->ISR = ADC_ISR_ADRDY;
		ADC4->CR = ADC_CR_ADVREGEN | ADC_CR_ADEN;
		wait(&ADC4->ISR, ADC_ISR_ADRDY, true);
	}

	DMA_Channel_TypeDef *c = STREAM_DMA;
	uint32_t node = (uint32_t)(uintptr_t)stream_node;
	stream_node[0] = (uint32_t)len * 2u;
	stream_node[1] = (uint32_t)(uintptr_t)buf;
	c->CFCR = DMA_CFCR_TCF | DMA_CFCR_HTF | DMA_CFCR_DTEF | DMA_CFCR_ULEF | DMA_CFCR_USEF | DMA_CFCR_SUSPF |
		DMA_CFCR_TOF;
	c->CLBAR = node & 0xFFFF0000u;
	c->CTR1 = DMA_CTR1_SDW_LOG2_0 | DMA_CTR1_DDW_LOG2_0 | DMA_CTR1_DINC;	// half words, the buffer advancing
	c->CTR2 = STREAM_REQ << DMA_CTR2_REQSEL_Pos;				// TCEM 0: events per block
	c->CBR1 = (uint32_t)len * 2u;
	c->CSAR = (uint32_t)(uintptr_t)&ADC4->DR;
	c->CDAR = (uint32_t)(uintptr_t)buf;
	c->CLLR = DMA_CLLR_UB1 | DMA_CLLR_UDA | (node & DMA_CLLR_LA);
	c->CCR = DMA_CCR_HTIE | DMA_CCR_TCIE | (2u << DMA_CCR_PRIO_Pos) | DMA_CCR_EN;

	ADC4->CR = ADC_CR_ADVREGEN | ADC_CR_ADEN | ADC_CR_ADSTART;	// armed: each trigger converts

	STREAM_TIM->CR1 = TIM_CR1_URS;
	STREAM_TIM->CR2 = TIM_CR2_MMS_1;	// TRGO on update
	STREAM_TIM->PSC = 0;
	STREAM_TIM->ARR = SystemCoreClock / hz - 1u;
	STREAM_TIM->EGR = TIM_EGR_UG;
	STREAM_TIM->SR = 0;
	STREAM_TIM->CR1 |= TIM_CR1_CEN;
}

void u5_adc_stream_stop(void)
{
	if ((RCC->APB2ENR & RCC_APB2ENR_TIM15EN) == 0) {
		return;
	}
	STREAM_TIM->CR1 = 0;
	DMA_Channel_TypeDef *c = STREAM_DMA;
	if (c->CCR & DMA_CCR_EN) {
		c->CCR |= DMA_CCR_SUSP;
		for (uint32_t i = 0; i < SPINS && (c->CSR & DMA_CSR_SUSPF) == 0; i++) {
		}
		c->CCR |= DMA_CCR_RESET;
	}
	c->CFCR = DMA_CFCR_TCF | DMA_CFCR_HTF | DMA_CFCR_DTEF | DMA_CFCR_ULEF | DMA_CFCR_USEF | DMA_CFCR_SUSPF |
		DMA_CFCR_TOF;
	if ((ADC4->CR & ADC_CR_ADSTART) != 0) {
		ADC4->CR = ADC_CR_ADVREGEN | ADC_CR_ADEN | ADC_CR_ADSTP;
		wait(&ADC4->CR, ADC_CR_ADSTART, false);
	}
}

uint16_t u5_adc_stream_left(void)
{
	return (uint16_t)((STREAM_DMA->CBR1 & DMA_CBR1_BNDT) / 2u);
}

void u5_adc_stream_ack(void)
{
	STREAM_DMA->CFCR = DMA_CFCR_TCF | DMA_CFCR_HTF;
}

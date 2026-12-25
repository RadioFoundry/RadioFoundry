// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for platform.h, for md380DiscTest only: the timer, ADC and DMA registers disc_md380.c uses, as memory
#ifndef DISC_STUB_PLATFORM_H
#define DISC_STUB_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

typedef struct { volatile uint32_t CR, NDTR, PAR, M0AR, FCR; } DMA_Stream_TypeDef;
typedef struct { volatile uint32_t LISR, LIFCR; } DMA_TypeDef;
typedef struct { volatile uint32_t SR, CR1, CR2, SMPR1, SMPR2, SQR1, SQR3, DR; } ADC_TypeDef;
typedef struct { volatile uint32_t CR1, CR2, PSC, ARR, CNT, EGR, SR; } TIM_TypeDef;
typedef struct { volatile uint32_t APB1ENR, APB2ENR, AHB1ENR; } RCC_TypeDef;

extern DMA_TypeDef fake_dma2;
extern DMA_Stream_TypeDef fake_stream2;
extern ADC_TypeDef fake_adc2;
extern TIM_TypeDef fake_tim2;
extern RCC_TypeDef fake_rcc;
#define DMA2		(&fake_dma2)
#define DMA2_Stream2	(&fake_stream2)
#define ADC2		(&fake_adc2)
#define TIM2		(&fake_tim2)
#define RCC		(&fake_rcc)

// The bits as the reference manual numbers them (RM0090: DMA, ADC, TIM2 to TIM5, RCC)
#define DMA_LISR_FEIF2		(1u << 16)
#define DMA_LISR_DMEIF2		(1u << 18)
#define DMA_LISR_TEIF2		(1u << 19)
#define DMA_LISR_HTIF2		(1u << 20)
#define DMA_LISR_TCIF2		(1u << 21)
#define DMA_SxCR_EN		(1u << 0)
#define DMA_SxCR_HTIE		(1u << 3)
#define DMA_SxCR_TCIE		(1u << 4)
#define DMA_SxCR_CIRC		(1u << 8)
#define DMA_SxCR_MINC		(1u << 10)
#define DMA_SxCR_PSIZE_0	(1u << 11)
#define DMA_SxCR_MSIZE_0	(1u << 13)
#define DMA_SxCR_CHSEL_0	(1u << 25)
#define ADC_SR_OVR		(1u << 5)
#define ADC_CR1_SCAN		(1u << 8)
#define ADC_CR2_ADON		(1u << 0)
#define ADC_CR2_DMA		(1u << 8)
#define ADC_CR2_DDS		(1u << 9)
#define ADC_CR2_EXTSEL_Pos	24
#define ADC_CR2_EXTEN_0		(1u << 28)
#define ADC_SMPR1_SMP13_Pos	9
#define ADC_SMPR2_SMP2_Pos	6
#define ADC_SQR1_L_Pos		20
#define TIM_CR1_CEN		(1u << 0)
#define TIM_CR2_MMS_1		(1u << 5)
#define TIM_EGR_UG		(1u << 0)
#define RCC_APB1ENR_TIM2EN	(1u << 0)
#define RCC_APB2ENR_ADC2EN	(1u << 9)
#define RCC_AHB1ENR_DMA2EN	(1u << 22)

enum { DMA2_Stream2_IRQn = 58 };
static inline void HAL_NVIC_EnableIRQ(int n) { (void)n; }
static inline void HAL_NVIC_DisableIRQ(int n) { (void)n; }
static inline void HAL_NVIC_SetPriority(int n, uint32_t p, uint32_t s) { (void)n; (void)p; (void)s; }

extern uint32_t fake_primask, fake_mask_count;	// interrupts off, and how often they were turned off
static inline uint32_t __get_PRIMASK(void) { return fake_primask; }
static inline void __set_PRIMASK(uint32_t m) { fake_primask = m; }
static inline void __disable_irq(void) { fake_primask = 1; fake_mask_count++; }

typedef int GPIO_TypeDef;
extern GPIO_TypeDef fake_port[3];
#define GPIOA			(&fake_port[0])
#define GPIOC			(&fake_port[2])
#define GPIO_PIN_2		(1u << 2)
#define GPIO_PIN_3		(1u << 3)
static inline void stm32_pin_analog(GPIO_TypeDef *p, uint32_t pins) { (void)p; (void)pins; }

#endif

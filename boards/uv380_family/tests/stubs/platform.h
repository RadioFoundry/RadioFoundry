// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for platform/stm32f4/platform.h, for displayTest only: the registers display_uvf.c uses, in memory
#ifndef UVF_TEST_PLATFORM_H
#define UVF_TEST_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>
#include "clock_math.h"

typedef struct { volatile uint32_t MODER, OTYPER, OSPEEDR, PUPDR, BSRR, AFR[2]; } GPIO_TypeDef;
typedef struct { volatile uint32_t CR1, DIER, EGR, CCMR1, PSC, ARR, CCR1; } TIM_TypeDef;
typedef struct { volatile uint32_t CR, NDTR, PAR, M0AR, FCR; } DMA_Stream_TypeDef;
typedef struct { volatile uint32_t LIFCR, HIFCR; } DMA_TypeDef;
typedef struct { volatile uint32_t BTCR[2]; } FSMC_Bank1_TypeDef;

extern GPIO_TypeDef test_gpio[5];
extern TIM_TypeDef test_tim1;
extern DMA_TypeDef test_dma2;
extern DMA_Stream_TypeDef test_stream1, test_stream5;
extern FSMC_Bank1_TypeDef test_fsmc;
#define GPIOA		(&test_gpio[0])
#define GPIOB		(&test_gpio[1])
#define GPIOC		(&test_gpio[2])
#define GPIOD		(&test_gpio[3])
#define GPIOE		(&test_gpio[4])
#define TIM1		(&test_tim1)
#define DMA2		(&test_dma2)
#define DMA2_Stream1	(&test_stream1)
#define DMA2_Stream5	(&test_stream5)
#define FSMC_Bank1	(&test_fsmc)

#define GPIO_PIN_4	(1u << 4)
#define GPIO_PIN_5	(1u << 5)
#define GPIO_PIN_6	(1u << 6)
#define GPIO_PIN_8	(1u << 8)
#define GPIO_PIN_12	(1u << 12)
#define GPIO_PIN_13	(1u << 13)
#define GPIO_NOPULL	0u
#define STM32_FSMC_D0_D3	0xC003u
#define STM32_FSMC_D4_D7	0x0780u

enum {
	FSMC_BCR1_MBKEN = 1, FSMC_BCR1_MWID_0 = 1, FSMC_BCR1_WREN = 1,
	FSMC_BTR1_ADDSET_Pos = 0, FSMC_BTR1_DATAST_Pos = 8, FSMC_BTR1_BUSTURN_Pos = 16,
	DMA_SxCR_EN = 1, DMA_SxCR_CHSEL_Pos = 25, DMA_SxCR_MSIZE_1 = 1 << 14, DMA_SxCR_PSIZE_1 = 1 << 12,
	DMA_SxCR_CIRC = 1 << 8, DMA_SxCR_DIR_0 = 1 << 6, DMA_SxCR_PL_1 = 2 << 16, DMA_SxCR_PL = 3 << 16,
	DMA_LIFCR_CTCIF1 = 1, DMA_LIFCR_CHTIF1 = 1, DMA_LIFCR_CTEIF1 = 1, DMA_LIFCR_CDMEIF1 = 1, DMA_LIFCR_CFEIF1 = 1,
	DMA_HIFCR_CTCIF5 = 1, DMA_HIFCR_CHTIF5 = 1, DMA_HIFCR_CTEIF5 = 1, DMA_HIFCR_CDMEIF5 = 1, DMA_HIFCR_CFEIF5 = 1,
	TIM_CCMR1_OC1PE = 8, TIM_DIER_UDE = 1, TIM_DIER_CC1DE = 2, TIM_EGR_UG = 1, TIM_CR1_ARPE = 0x80, TIM_CR1_CEN = 1,
};
#define __HAL_RCC_FSMC_CLK_ENABLE()	((void)0)
#define __HAL_RCC_DMA2_CLK_ENABLE()	((void)0)
#define __HAL_RCC_TIM1_CLK_ENABLE()	((void)0)
#define __DSB()				((void)0)
// The M17 profile: the timers' source clock is twice the 72 MHz they count at
#define STM32_SYSCLK_MHZ		144
#define SystemCoreClock			144000000u
static inline uint32_t stm32_tim_apb2_hz(void) { return 144000000u; }

uint32_t __get_PRIMASK(void);
void __set_PRIMASK(uint32_t primask);
void __disable_irq(void);
void stm32_pin_write(GPIO_TypeDef *port, uint32_t pin, bool level);
void stm32_pin_out(GPIO_TypeDef *port, uint32_t pin, bool level, bool open_drain);
void stm32_pin_af(GPIO_TypeDef *port, uint32_t pins, uint32_t af, bool open_drain, uint32_t pull);
void stm32_gpio_clock(GPIO_TypeDef *port);

#endif

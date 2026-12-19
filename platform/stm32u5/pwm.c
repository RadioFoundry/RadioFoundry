// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A PWM output on a general-purpose timer channel (TIM2-TIM5, channels 1-4): a backlight, a beeper. The timer counts
// from the core clock (clock.c), so the period and steps set the prescaler; the duty is written at any time and takes
// effect at the next period (preload on)
#include "platform.h"

static TIM_TypeDef *const timers[] = { TIM2, TIM3, TIM4, TIM5 };

static TIM_TypeDef *tim_of(uint8_t n)
{
	return n >= 2u && n <= 5u ? timers[n - 2u] : NULL;
}

bool u5_pwm_init(uint8_t tim, uint8_t ch, uint32_t hz, uint16_t steps)
{
	TIM_TypeDef *t = tim_of(tim);
	if (t == NULL || ch < 1u || ch > 4u || hz == 0 || steps == 0) {
		return false;
	}
	uint32_t psc = u5_pclk_hz() / (hz * steps);
	if (psc == 0 || psc > 0x10000u) {
		return false;
	}
	RCC->APB1ENR1 |= RCC_APB1ENR1_TIM2EN << (tim - 2u);
	(void)RCC->APB1ENR1;
	t->CR1 = 0;
	t->PSC = psc - 1u;
	t->ARR = steps - 1u;
	volatile uint32_t *ccmr = ch <= 2u ? &t->CCMR1 : &t->CCMR2;
	uint32_t shift = (ch - 1u) % 2u * 8u;
	*ccmr = (*ccmr & ~(0xFFu << shift) & ~(TIM_CCMR1_OC1M_3 << shift)) |
		((6u << TIM_CCMR1_OC1M_Pos) | TIM_CCMR1_OC1PE) << shift;
	u5_pwm_set(tim, ch, 0);
	t->CCER |= TIM_CCER_CC1E << ((ch - 1u) * 4u);
	t->EGR = TIM_EGR_UG;
	t->CR1 = TIM_CR1_ARPE | TIM_CR1_CEN;
	return true;
}

void u5_pwm_set(uint8_t tim, uint8_t ch, uint16_t duty)
{
	TIM_TypeDef *t = tim_of(tim);
	if (t == NULL) {
		return;
	}
	volatile uint32_t *ccr = &t->CCR1 + (ch - 1u);
	*ccr = duty;
}

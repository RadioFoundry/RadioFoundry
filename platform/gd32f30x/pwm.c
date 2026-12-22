// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A PWM output on a general-purpose timer channel: a beeper, a backlight. Numbered as on the STM32 parts (TIM2-TIM5 =
// the GD32 manual's TIMER1-TIMER4, channels 1-4 = its 0-3), as mcu_io.h's MCU_TIM. The timers count at the core clock
// (gd32f30x.h), so the period and steps set the prescaler; the duty is written at any time and takes effect at the
// next period (preload on)
#include "platform.h"

static uint32_t base_of(uint8_t tim)
{
	return tim >= 2u && tim <= 5u ? TIMER_BASE(tim - 1u) : 0u;
}

bool gd32_pwm_init(uint8_t tim, uint8_t ch, uint32_t hz, uint16_t steps)
{
	uint32_t t = base_of(tim);
	if (t == 0u || ch < 1u || ch > 4u || hz == 0 || steps == 0) {
		return false;
	}
	uint32_t psc = 2u * gd32_apb1_hz() / (hz * steps);
	if (psc == 0 || psc > 0x10000u) {
		return false;
	}
	uint32_t c = ch - 1u;
	RCU_APB1EN |= RCU_APB1EN_TIMER1EN << (tim - 2u);
	(void)RCU_APB1EN;
	TIMER_CTL0(t) = 0;
	TIMER_PSC(t) = psc - 1u;
	TIMER_CAR(t) = steps - 1u;
	volatile uint32_t *chctl = c <= 1u ? &TIMER_CHCTL0(t) : &TIMER_CHCTL1(t);
	uint32_t shift = c % 2u * 8u;
	*chctl = (*chctl & ~(0xFFu << shift)) | (TIMER_CHCTL_PWM0 | TIMER_CHCTL_PRELOAD) << shift;
	TIMER_CHCV(t, c) = 0;
	TIMER_CHCTL2(t) = (TIMER_CHCTL2(t) & ~(0xFu << (c * 4u))) | TIMER_CHCTL2_CH0EN << (c * 4u);
	TIMER_SWEVG(t) = TIMER_SWEVG_UPG;
	TIMER_CTL0(t) = TIMER_CTL0_ARSE | TIMER_CTL0_CEN;
	return true;
}

void gd32_pwm_set(uint8_t tim, uint8_t ch, uint16_t duty)
{
	uint32_t t = base_of(tim);
	if (t != 0u && ch >= 1u && ch <= 4u) {
		TIMER_CHCV(t, ch - 1u) = duty;
	}
}

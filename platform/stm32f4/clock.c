// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "platform.h"

bool stm32_clock_init(const stm32_clock_t *c)
{
	RCC_OscInitTypeDef osc = {0};
	RCC_ClkInitTypeDef clk = {0};

	__HAL_RCC_PWR_CLK_ENABLE();
	__HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

	// Run from HSI so HSE and the PLL can be reprogrammed
	osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
	osc.HSIState = RCC_HSI_ON;
	osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
	osc.PLL.PLLState = RCC_PLL_NONE;
	HAL_RCC_OscConfig(&osc);
	clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
	clk.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
	clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
	clk.APB1CLKDivider = RCC_HCLK_DIV1;
	clk.APB2CLKDivider = RCC_HCLK_DIV1;
	if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_5) != HAL_OK) {
		return false;
	}

	osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
	osc.HSEState = c->hse_bypass ? RCC_HSE_BYPASS : RCC_HSE_ON;
	osc.PLL.PLLState = RCC_PLL_ON;
	osc.PLL.PLLSource = RCC_PLLSOURCE_HSE;
	osc.PLL.PLLM = c->pll_m;
	osc.PLL.PLLN = c->pll_n;
	osc.PLL.PLLP = c->pll_p;
	osc.PLL.PLLQ = c->pll_q;
	// The PLL must be off before it can be reconfigured
	__HAL_RCC_PLL_DISABLE();
	if (HAL_RCC_OscConfig(&osc) != HAL_OK) {
		return false;
	}

	clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
	clk.AHBCLKDivider = c->ahb_div;
	clk.APB1CLKDivider = c->apb1_div;
	clk.APB2CLKDivider = c->apb2_div;
	if (HAL_RCC_ClockConfig(&clk, c->flash_latency) != HAL_OK) {
		return false;
	}

	if (c->lse) {
		HAL_PWR_EnableBkUpAccess();
		osc.OscillatorType = RCC_OSCILLATORTYPE_LSE;
		osc.LSEState = RCC_LSE_ON;
		osc.PLL.PLLState = RCC_PLL_NONE;
		HAL_RCC_OscConfig(&osc);	// a missing crystal only costs the RTC
	}

	SystemCoreClockUpdate();
	return true;
}

static uint32_t apb_div(uint32_t ppre_mask, uint32_t ppre_pos)
{
	return stm32_ppre_div((RCC->CFGR & ppre_mask) >> ppre_pos);
}

#if STM32_SYSCLK_MHZ != 72	// (constants at 72, platform.h)
static uint32_t hclk_hz(void)
{
	return SystemCoreClock;	// HCLK: SystemCoreClockUpdate divides SYSCLK by the AHB prescaler
}

uint32_t stm32_tim_apb1_hz(void)
{
	uint32_t div = apb_div(RCC_CFGR_PPRE1, RCC_CFGR_PPRE1_Pos);
	return stm32_timer_hz(hclk_hz() / div, div);
}

uint32_t stm32_tim_apb2_hz(void)
{
	uint32_t div = apb_div(RCC_CFGR_PPRE2, RCC_CFGR_PPRE2_Pos);
	return stm32_timer_hz(hclk_hz() / div, div);
}
#endif

void stm32_clocks_read(stm32_clocks_t *c)
{
	uint32_t cfgr = RCC->CFGR, pll = RCC->PLLCFGR, cr = RCC->CR;
	uint32_t sws = (cfgr & RCC_CFGR_SWS) >> RCC_CFGR_SWS_Pos;
	uint32_t hse = (pll & RCC_PLLCFGR_PLLSRC) != 0;
	uint32_t m = pll & RCC_PLLCFGR_PLLM;
	uint32_t n = (pll & RCC_PLLCFGR_PLLN) >> RCC_PLLCFGR_PLLN_Pos;
	uint32_t p = (pll & RCC_PLLCFGR_PLLP) >> RCC_PLLCFGR_PLLP_Pos;
	uint32_t q = (pll & RCC_PLLCFGR_PLLQ) >> RCC_PLLCFGR_PLLQ_Pos;
	uint32_t d1 = apb_div(RCC_CFGR_PPRE1, RCC_CFGR_PPRE1_Pos), d2 = apb_div(RCC_CFGR_PPRE2, RCC_CFGR_PPRE2_Pos);

	c->sysclk_hz = stm32_sysclk_hz(sws, hse, m, n, p, HSE_VALUE);
	c->hclk_hz = c->sysclk_hz / stm32_hpre_div((cfgr & RCC_CFGR_HPRE) >> RCC_CFGR_HPRE_Pos);
	c->pclk1_hz = c->hclk_hz / d1;
	c->pclk2_hz = c->hclk_hz / d2;
	c->tim_apb1_hz = stm32_timer_hz(c->pclk1_hz, d1);
	c->tim_apb2_hz = stm32_timer_hz(c->pclk2_hz, d2);
	c->pllq_hz = (cr & RCC_CR_PLLRDY) ? stm32_pllq_hz(hse, m, n, q, HSE_VALUE) : 0u;
	c->flash_ws = (uint8_t)(FLASH->ACR & FLASH_ACR_LATENCY);
	if (sws == 2u) {
		c->source = !hse ? "hsi_pll" : (cr & RCC_CR_HSEBYP) ? "bypass" : "crystal";
	} else {
		c->source = sws == 1u ? "hse" : "hsi";
	}
}

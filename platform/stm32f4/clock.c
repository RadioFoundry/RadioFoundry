// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "platform.h"
#include "clock_math.h"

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

#if STM32_HSE_MEASURED
// An HSE of unknown frequency (board.mk HSE_VALUE := measured; docs/spec/stm32f4-startup.md 2): started, measured
// against the HSI, rounded to whole MHz and the PLL set up from that. HSE_VALUE is this variable (stm32f4xx_hal_conf.h),
// so the HAL's clock arithmetic follows the measurement. 0 until a usable HSE is found
uint32_t stm32_hse_hz;

static stm32_clock_report_t report;

#define HSE_OFF_SPINS		100000u		// HSERDY clears within six HSE cycles once HSEON is off (RM0090 7.3.1)
// HSE_RTC = HSE / 31, the largest RTCPRE, captured every 8th rising edge (TIM11 IC1PSC): one capture per 248 HSE
// cycles, 152 HSI counts apart at 26 MHz, so the polled loop below keeps up; 992 counts at 4 MHz, inside 16 bits
#define MEAS_RTCPRE		31u
#define MEAS_ICPSC		8u
// 1024 captures: about 10 ms at 26 MHz (a count is 6 ppm of that) and 64 ms at 4 MHz
#define MEAS_CAPTURES		1024u
#define MEAS_SPINS		200000u		// per capture: many times the longest gap (992 counts) at 16 MHz

// Every HSE wait counts in milliseconds through HAL_GetTick (time.c), which follows SystemCoreClock: right once the
// HSI switch below has set it
static bool hse_start(bool bypass)
{
	RCC->CR &= ~RCC_CR_HSEON;
	for (uint32_t i = 0; i < HSE_OFF_SPINS && (RCC->CR & RCC_CR_HSERDY) != 0u; i++) {
	}
	if ((RCC->CR & RCC_CR_HSERDY) != 0u) {
		return false;
	}
	// HSEBYP is writable only with the HSE off (RM0090 7.3.1)
	if (bypass) {
		RCC->CR |= RCC_CR_HSEBYP;
	} else {
		RCC->CR &= ~RCC_CR_HSEBYP;
	}
	RCC->CR |= RCC_CR_HSEON;
	uint32_t t0 = HAL_GetTick();
	while ((RCC->CR & RCC_CR_HSERDY) == 0u) {
		if (HAL_GetTick() - t0 > HSE_STARTUP_TIMEOUT) {
			return false;
		}
	}
	return true;
}

static void hse_stop(void)
{
	RCC->CR &= ~RCC_CR_HSEON;
	for (uint32_t i = 0; i < HSE_OFF_SPINS && (RCC->CR & RCC_CR_HSERDY) != 0u; i++) {
	}
	RCC->CR &= ~RCC_CR_HSEBYP;
}

// The HSE against the HSI (RM0090 18.4.21, TIM11_OR TI1_RMP = 2): TIM11 counts the HSI (APB2 undivided while SYSCLK
// is the HSI) and captures HSE_RTC = HSE / RTCPRE on channel 1, inside the chip: no pin is touched. RTCPRE is put back
// afterwards (it only matters to an RTC clocked from the HSE). Returns the frequency in Hz, 0 when the captures don't
// come or one was missed
static uint32_t hse_measure(void)
{
	uint32_t cfgr = RCC->CFGR;
	RCC->CFGR = (cfgr & ~RCC_CFGR_RTCPRE) | (MEAS_RTCPRE << RCC_CFGR_RTCPRE_Pos);
	RCC->APB2ENR |= RCC_APB2ENR_TIM11EN;
	(void)RCC->APB2ENR;
	RCC->APB2RSTR |= RCC_APB2RSTR_TIM11RST;
	RCC->APB2RSTR &= ~RCC_APB2RSTR_TIM11RST;

	TIM11->OR = TIM_OR_TI1_RMP_1;				// TI1 = HSE_RTC
	TIM11->PSC = 0;
	TIM11->ARR = 0xFFFFu;
	TIM11->EGR = TIM_EGR_UG;				// load PSC
	TIM11->CCMR1 = TIM_CCMR1_CC1S_0 | TIM_CCMR1_IC1PSC;	// IC1 on TI1, every 8th edge, no filter
	TIM11->CCER = TIM_CCER_CC1E;				// rising edges
	TIM11->SR = 0;
	TIM11->CR1 = TIM_CR1_CEN;

	uint32_t total = 0, last = 0;
	bool ok = true;
	// Capture 0 may close a partial prescaler count: it only starts the span
	for (uint32_t k = 0; k <= MEAS_CAPTURES && ok; k++) {
		uint32_t spins = 0;
		while ((TIM11->SR & TIM_SR_CC1IF) == 0u) {
			if (++spins > MEAS_SPINS) {
				ok = false;
				break;
			}
		}
		if (!ok) {
			break;
		}
		uint32_t c = TIM11->CCR1;				// clears CC1IF
		if (k != 0u) {
			total += (c - last) & 0xFFFFu;
		}
		last = c;
		if ((TIM11->SR & TIM_SR_CC1OF) != 0u) {
			ok = false;					// a capture was lost: the span is short
		}
	}

	TIM11->CR1 = 0;
	TIM11->CCER = 0;
	TIM11->OR = 0;
	RCC->APB2RSTR |= RCC_APB2RSTR_TIM11RST;
	RCC->APB2RSTR &= ~RCC_APB2RSTR_TIM11RST;
	RCC->APB2ENR &= ~RCC_APB2ENR_TIM11EN;
	RCC->CFGR = (RCC->CFGR & ~RCC_CFGR_RTCPRE) | (cfgr & RCC_CFGR_RTCPRE);
	return ok ? stm32_hse_from_capture(HSI_VALUE, total, MEAS_CAPTURES * MEAS_RTCPRE * MEAS_ICPSC) : 0u;
}

// HSI 16 MHz, buses undivided, PLL off: the start of every plan (the bootloader may leave the HSE and the PLL running)
static bool run_from_hsi(void)
{
	RCC_OscInitTypeDef osc = {0};
	RCC_ClkInitTypeDef clk = {0};

	__HAL_RCC_PWR_CLK_ENABLE();
	__HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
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
	__HAL_RCC_PLL_DISABLE();
	for (uint32_t i = 0; i < HSE_OFF_SPINS && (RCC->CR & RCC_CR_PLLRDY) != 0u; i++) {
	}
	return (RCC->CR & RCC_CR_PLLRDY) == 0u;
}

// The PLL from the HSI (16 MHz, the same plan as a 16 MHz HSE): the fallback when no usable HSE was found
static bool pll_from_hsi(bool lse)
{
	stm32_pll_plan_t p;
	RCC_OscInitTypeDef osc = {0};
	RCC_ClkInitTypeDef clk = {0};

	(void)stm32_pll_plan(HSI_VALUE / 1000000u, &p);
	osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
	osc.HSIState = RCC_HSI_ON;
	osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
	osc.PLL.PLLState = RCC_PLL_ON;
	osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
	osc.PLL.PLLM = p.m;
	osc.PLL.PLLN = p.n;
	osc.PLL.PLLP = RCC_PLLP_DIV2;
	osc.PLL.PLLQ = p.q;
	if (HAL_RCC_OscConfig(&osc) != HAL_OK) {
		return false;
	}
	clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
	clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
	clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
	clk.APB1CLKDivider = RCC_HCLK_DIV4;
	clk.APB2CLKDivider = RCC_HCLK_DIV2;
	if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_5) != HAL_OK) {
		return false;
	}
	if (lse) {
		HAL_PWR_EnableBkUpAccess();
		RCC_OscInitTypeDef l = {0};
		l.OscillatorType = RCC_OSCILLATORTYPE_LSE;
		l.LSEState = RCC_LSE_ON;
		l.PLL.PLLState = RCC_PLL_NONE;
		HAL_RCC_OscConfig(&l);
	}
	return true;
}

bool stm32_clock_init_measured(bool lse)
{
	report = (stm32_clock_report_t){0};
	stm32_hse_hz = 0;
	if (!run_from_hsi()) {
		report.source = STM32_CLOCK_HSI;
		stm32_core_clock_update();
		return false;
	}
	// A crystal first, then an external clock (bypass): each that starts is measured, and the first whose frequency
	// the plan takes is used. A crystal mode that starts on an external clock still measures right
	for (uint8_t mode = 0; mode < 2u; mode++) {
		bool bypass = mode == 1u;
		if (!hse_start(bypass)) {
			continue;
		}
		uint32_t hz = hse_measure();
		uint32_t mhz = stm32_hse_round_mhz(hz);
		report.measured_hz = hz;
		report.bypass = bypass;
		stm32_pll_plan_t p;
		if (mhz == 0u || !stm32_pll_plan(mhz, &p)) {
			continue;
		}
		stm32_hse_hz = mhz * 1000000u;
		const stm32_clock_t c = {
			.hse_hz = stm32_hse_hz,
			.hse_bypass = bypass,
			.pll_m = p.m,
			.pll_n = p.n,
			.pll_p = RCC_PLLP_DIV2,
			.pll_q = p.q,
			.ahb_div = RCC_SYSCLK_DIV1,
			.apb1_div = RCC_HCLK_DIV4,	// 42 MHz, the APB1 limit
			.apb2_div = RCC_HCLK_DIV2,	// 84 MHz, the APB2 limit
			.flash_latency = FLASH_LATENCY_5,	// 168 MHz at 2.7-3.6 V (RM0090 3.5.1)
			.lse = lse,
		};
		if (stm32_clock_init(&c)) {
			report.source = bypass ? STM32_CLOCK_PLL_BYPASS : STM32_CLOCK_PLL_CRYSTAL;
			return true;
		}
		stm32_hse_hz = 0;
		(void)run_from_hsi();
	}
	// No HSE, or none the plan takes: the PLL from the HSI, about 1 % (USB may not enumerate on it)
	stm32_hse_hz = 0;
	hse_stop();
	report.fallback = true;
	report.source = pll_from_hsi(lse) ? STM32_CLOCK_PLL_HSI : STM32_CLOCK_HSI;
	stm32_core_clock_update();
	return report.source == STM32_CLOCK_PLL_HSI;
}

const stm32_clock_report_t *stm32_clock_report(void)
{
	return &report;
}

// SystemCoreClockUpdate's arithmetic with the measured HSE: CMSIS's system_stm32f4xx.c is built without the HAL's
// configuration, so its HSE_VALUE would be its own default (platform.h maps the name here)
void stm32_core_clock_update(void)
{
	static const uint8_t ahb_shift[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 6, 7, 8, 9 };
	SystemCoreClock = HAL_RCC_GetSysClockFreq() >> ahb_shift[(RCC->CFGR & RCC_CFGR_HPRE) >> RCC_CFGR_HPRE_Pos];
}
#endif	// STM32_HSE_MEASURED

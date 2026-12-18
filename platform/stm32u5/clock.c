// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32U5 system clock: HSE through PLL1 (RM0456, RCC and PWR chapters). The order: back to MSIS with PLL1 off, the
// supply monitors' valid bits for the USB and analog supplies, HSE, the core voltage range 1 with the booster (needed
// above 55 MHz), the flash wait states, PLL1, the switch to it, then the instruction cache. Every bus at the core clock.
// PLL1's Q output is the 48 MHz clock (ICLK) for the USB when the VCO allows it
#include "platform.h"

#if defined(BOOT_STAGE)
uint32_t SystemCoreClock;	// a first stage copies no initialized data, and reads this only after setting it
#else
uint32_t SystemCoreClock = 4000000u;	// MSIS after a reset
#endif

#define SPINS	400000u
#define MHZ	1000000u
#define SW_MSIS		0u
#define SW_PLL1		3u
#define PLL1SRC_HSE	3u
#define PLL1RGE_8_16	3u		// the reference (input / M) is 8 to 16 MHz
#define ICLKSEL_PLL1Q	2u		// RM0456 RCC_CCIPR1 ICLKSEL: 0 HSI48, 1 PLL2 Q, 2 PLL1 Q, 3 MSIK

static bool wait_set(volatile uint32_t *reg, uint32_t bit)
{
	for (uint32_t i = 0; i < SPINS; i++) {
		if (*reg & bit) {
			return true;
		}
	}
	return false;
}

static void pwr_clock(void)
{
	RCC->AHB3ENR |= RCC_AHB3ENR_PWREN;
	(void)RCC->AHB3ENR;
}

void u5_dead_battery_off(void)
{
	pwr_clock();
	PWR->UCPDR |= PWR_UCPDR_UCPD_DBDIS;
}

// Flash wait states in range 1 (RM0456, "Read access latency"): 32 MHz a step
static uint32_t latency(uint32_t hz)
{
	return hz <= 32u * MHZ ? 0u : hz <= 64u * MHZ ? 1u : hz <= 96u * MHZ ? 2u : hz <= 128u * MHZ ? 3u : 4u;
}

bool u5_clock_init(uint32_t hse_hz, uint32_t sys_hz)
{
	// The reference: the input / M at 8..16 MHz; the VCO = 2 x sys_hz (R = 2), 128..544 MHz
	uint32_t m = 1u;
	while (hse_hz / m > 16u * MHZ) {
		m++;
	}
	const uint32_t ref = hse_hz / m;
	const uint32_t vco = sys_hz * 2u;
	const uint32_t n = vco / ref;
	if (ref < 8u * MHZ || ref * m != hse_hz || n * ref != vco || n < 4u || n > 512u || m > 16u || sys_hz > 160u * MHZ) {
		return false;
	}
	// Q: 48 MHz from the VCO when it divides evenly (the USB's clock); otherwise Q stays off
	const uint32_t q = vco % (48u * MHZ) == 0 ? vco / (48u * MHZ) : 0u;

	// MSIS as the system clock while PLL1 changes (the bootloader may have left PLL1 running)
	RCC->CR |= RCC_CR_MSISON;
	if (!wait_set(&RCC->CR, RCC_CR_MSISRDY)) {
		return false;
	}
	RCC->CFGR1 = (RCC->CFGR1 & ~RCC_CFGR1_SW) | SW_MSIS;
	for (uint32_t i = 0; i < SPINS && (RCC->CFGR1 & RCC_CFGR1_SWS) != 0; i++) {
	}
	RCC->CR &= ~RCC_CR_PLL1ON;
	for (uint32_t i = 0; i < SPINS && (RCC->CR & RCC_CR_PLL1RDY); i++) {
	}
	SystemCoreClock = 4000000u;

	// The supplies: VDDUSB and VDDA valid (the USB and the ADC / DAC stay isolated until they are), the dead-battery
	// pull-downs off
	pwr_clock();
	PWR->UCPDR |= PWR_UCPDR_UCPD_DBDIS;
	PWR->SVMCR |= PWR_SVMCR_USV | PWR_SVMCR_ASV;

	RCC->CR |= RCC_CR_HSEON;
	if (!wait_set(&RCC->CR, RCC_CR_HSERDY)) {
		RCC->CR &= ~RCC_CR_HSEON;
		return false;
	}

	// PLL1's source first: the booster takes its clock from it (MBOOST /1, the reference is at most 16 MHz)
	RCC->PLL1CFGR = (PLL1SRC_HSE << RCC_PLL1CFGR_PLL1SRC_Pos) | (PLL1RGE_8_16 << RCC_PLL1CFGR_PLL1RGE_Pos) |
			((m - 1u) << RCC_PLL1CFGR_PLL1M_Pos);
	// Range 1 and the booster before the fast clock
	PWR->VOSR = (PWR->VOSR & ~PWR_VOSR_VOS) | PWR_VOSR_VOS_0 | PWR_VOSR_VOS_1 | PWR_VOSR_BOOSTEN;
	if (!wait_set(&PWR->VOSR, PWR_VOSR_VOSRDY) || !wait_set(&PWR->VOSR, PWR_VOSR_BOOSTRDY)) {
		return false;
	}
	FLASH->ACR = (FLASH->ACR & ~FLASH_ACR_LATENCY) | latency(sys_hz) | FLASH_ACR_PRFTEN;
	(void)FLASH->ACR;

	RCC->PLL1DIVR = ((n - 1u) << RCC_PLL1DIVR_PLL1N_Pos) | (1u << RCC_PLL1DIVR_PLL1P_Pos) |
			((q != 0 ? q - 1u : 1u) << RCC_PLL1DIVR_PLL1Q_Pos) | (1u << RCC_PLL1DIVR_PLL1R_Pos);
	RCC->PLL1CFGR |= RCC_PLL1CFGR_PLL1REN | (q != 0 ? RCC_PLL1CFGR_PLL1QEN : 0u);
	RCC->CR |= RCC_CR_PLL1ON;
	if (!wait_set(&RCC->CR, RCC_CR_PLL1RDY)) {
		return false;
	}

	// AHB, APB1, APB2 and APB3 undivided
	RCC->CFGR2 = 0;
	RCC->CFGR3 = 0;
	RCC->CFGR1 = (RCC->CFGR1 & ~RCC_CFGR1_SW) | SW_PLL1;
	bool ok = false;
	for (uint32_t i = 0; i < SPINS && !ok; i++) {
		ok = (RCC->CFGR1 & RCC_CFGR1_SWS) == (SW_PLL1 << RCC_CFGR1_SWS_Pos);
	}
	if (!ok) {
		return false;
	}
	SystemCoreClock = sys_hz;
	if (q != 0) {
		RCC->CCIPR1 = (RCC->CCIPR1 & ~RCC_CCIPR1_ICLKSEL) | (ICLKSEL_PLL1Q << RCC_CCIPR1_ICLKSEL_Pos);
	}

	// The instruction cache: flash reads at 3 wait states otherwise. Its invalidation runs after a reset by itself
	ICACHE->CR |= ICACHE_CR_EN;
	return true;
}

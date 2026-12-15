// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT32F423 system clock: the 8 MHz HICK through the PLL (AT32F423 reference manual / SDK system_at32f423.c). MS 1,
// NS 72, FR /2 and the PLL's /2 output make 144 MHz. AHB and APB2 stay at 144 MHz, APB1 runs at half, 72 MHz. The
// FLASH->PSR write (0x154) is four wait states, the 129-150 MHz step.
#include "platform.h"
#include "../cortexm/dwt_clock.h"

uint32_t SystemCoreClock = 8000000u;	// HICK after a reset
uint32_t dwt_ns_q8 = 3u;	// 8 MHz, as SystemCoreClock (dwt_clock_hz)

#define SPINS	200000u
#define MHZ	1000000u
#define SYS_HZ	(144u * MHZ)

static bool wait_set(volatile uint32_t *reg, uint32_t bit)
{
	for (uint32_t i = 0; i < SPINS; i++) {
		if (*reg & bit) {
			return true;
		}
	}
	return false;
}

bool at32_clock_init(const at32_clock_t *c)
{
	if (c->sys_hz != SYS_HZ) {
		return false;
	}

	// HICK as the system clock while the PLL is changed (the bootloader may have left the PLL running)
	CRM_CTRL |= CRM_CTRL_HICKEN;
	if (!wait_set(&CRM_CTRL, CRM_CTRL_HICKSTBL)) {
		return false;
	}
	CRM_CFG &= ~CRM_CFG_SCLKSEL_MASK;
	for (uint32_t i = 0; i < SPINS && (CRM_CFG & CRM_CFG_SCLKSTS_MASK) != 0; i++) {
	}
	CRM_CTRL &= ~CRM_CTRL_PLLEN;
	dwt_clock_hz(8000000u);

	// The regulator and the flash interface for the fast clock: the LDO at its highest setting and four wait states
	// with prefetch (the values the stock writes), before the PLL is switched in
	CRM_APB1EN |= CRM_APB1EN_PWCEN;
	(void)CRM_APB1EN;
	PWC_LDOOV = (PWC_LDOOV & ~PWC_LDOOV_MASK) | 3u;
	FLASH_PSR = 0x154u;

	// The PLL takes the HICK's 8 MHz output (the SDK system_at32f423.c tree): MS 1, NS 72,
	// FR /2, /2 = 8 x 72 / 2 / 2 = 144 MHz. Force the 8 MHz path explicitly; the 48 MHz
	// hickdiv/hick_to_sclk pulse sequence left the PLL reference at 8 MHz anyway.
	CRM_MISC1 &= ~((1u << 12) | (1u << 14));
	CRM_MISC2 &= ~(7u << 16);
	CRM_PLLCFG = CRM_PLLCFG_MS(1u) | CRM_PLLCFG_NS(72u) | CRM_PLLCFG_FR(1u);
	CRM_CTRL |= CRM_CTRL_PLLEN;
	if (!wait_set(&CRM_CTRL, CRM_CTRL_PLLSTBL)) {
		return false;
	}

	// AHB and APB2 at the core clock, APB1 at half of it
	uint32_t cfg = CRM_CFG;
	cfg &= ~(CRM_CFG_AHBDIV_MASK | CRM_CFG_APB1DIV_MASK | CRM_CFG_APB2DIV_MASK);
	cfg |= CRM_CFG_APB1DIV_2;
	CRM_CFG = cfg;

	// The automatic step raises the clock in stages, so the regulator isn't hit by the whole change at once
	CRM_MISC2 |= CRM_MISC2_AUTO_STEP_ON;
	CRM_CFG = (CRM_CFG & ~CRM_CFG_SCLKSEL_MASK) | CRM_CFG_SCLKSEL_PLL;
	bool ok = false;
	for (uint32_t i = 0; i < SPINS && !ok; i++) {
		ok = (CRM_CFG & CRM_CFG_SCLKSTS_MASK) == CRM_CFG_SCLKSTS_PLL;
	}
	CRM_MISC2 &= ~CRM_MISC2_AUTO_STEP_MASK;
	if (!ok) {
		return false;
	}
	dwt_clock_hz(c->sys_hz);
	return true;
}

uint32_t at32_apb1_hz(void)
{
	return SystemCoreClock / 2u;
}

uint32_t at32_apb2_hz(void)
{
	return SystemCoreClock;
}

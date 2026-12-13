// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT32F423 system clock: the 48 MHz HICK through the PLL (AT32F423 reference manual, CRM and PWC chapters). MS 1,
// NS 96, FR /16 and the PLL's /2 output make 144 MHz. AHB and APB2 stay at 144 MHz, APB1 runs at half, 72 MHz. The
// stock firmware runs this same tree, and its FLASH->PSR write (0x154) is four wait states, the 129-150 MHz step.
#include "platform.h"
#include "../cortexm/dwt_clock.h"

uint32_t SystemCoreClock = 8000000u;	// HICK after a reset
uint32_t dwt_ns_q8 = 3u;	// 8 MHz, as SystemCoreClock (dwt_clock_hz)

#define SPINS	200000u
#define MHZ	1000000u
#define SYS_HZ	(144u * MHZ)

// The HICK's 48 MHz output (AT32F423 reference manual, CRM chapter): hick_to_sclk_div at /16, a pulse on
// hick_to_sclk, and hickdiv set. The pulse latches the divider setting; without it the 8 MHz output stays selected and
// the PLL would run from the wrong reference.
static void hick_48mhz(void)
{
	uint32_t m1 = CRM_MISC1;
	uint32_t m2 = CRM_MISC2;
	uint32_t div = (m2 >> 16) & 7u;

	CRM_MISC2 = (m2 & ~(7u << 16)) | (4u << 16);	// /16 while the output changes
	for (volatile uint32_t i = 0; i < 40u; i++) {
	}
	CRM_MISC1 = m1 | (1u << 14);			// hick_to_sclk
	CRM_MISC1 = m1 | (1u << 14) | (1u << 12);	// hickdiv: 48 MHz
	CRM_MISC1 = m1;
	CRM_MISC2 = (CRM_MISC2 & ~(7u << 16)) | (div << 16);
}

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

	// 48 MHz HICK into the PLL, MS 1, NS 96, FR /16, /2: 48 x 96 / 16 / 2 = 144 MHz
	hick_48mhz();
	CRM_PLLCFG = CRM_PLLCFG_MS(1u) | CRM_PLLCFG_NS(96u) | CRM_PLLCFG_FR(4u);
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

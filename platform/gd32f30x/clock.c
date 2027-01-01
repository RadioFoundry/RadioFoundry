// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD32F30x system clock: HXTAL through the PLL, with the high-driver mode the core needs above 108 MHz (GD32F30x user
// manual, RCU and PMU chapters). The USB clock is IRC48M (gd32_clock_init).
//
// The AT32F403A (MCU_AT32F403A) has the same clock registers for what this sets (the PLL source, the multiplier up to
// x16, the bus and ADC prescalers) but no high-driver mode and no IRC48M: it takes the switch to a PLL above 108 MHz in
// automatic steps (CRM_MISC2), runs to 240 MHz with APB2 at most 120 MHz, wants PLLRANGE above 72 MHz, and codes its
// USB divider's 3 and up differently (reference manual 4.3.2). The USB clock is the PLL's
#include "platform.h"
#include "../cortexm/dwt_clock.h"

uint32_t SystemCoreClock = 8000000u;	// IRC8M after a reset
uint32_t dwt_ns_q8 = 3u;	// 8 MHz, as SystemCoreClock (dwt_clock_hz)

#define SPINS	200000u

static bool wait_set(volatile uint32_t *reg, uint32_t bit)
{
	for (uint32_t i = 0; i < SPINS; i++) {
		if (*reg & bit) {
			return true;
		}
	}
	return false;
}

static uint32_t usb_div(uint32_t sys_hz)
{
#if MCU_AT32F403A
	// USBDIV (bits 27, 23, 22): CK_PLL / 1, 1.5, 2, 2.5, 3, 3.5 or 4; the one that gives 48 MHz
	switch (sys_hz) {
	case 48000000u: return 1u << 22;
	case 72000000u: return 0u;
	case 96000000u: return 3u << 22;
	case 120000000u: return RCU_CFG0_USBDPSC_DIV2_5;
	case 144000000u: return (1u << 27) | (1u << 22);
	case 168000000u: return 1u << 27;
	case 192000000u: return (1u << 27) | (2u << 22);
	default: return 0u;	// no 48 MHz: USB won't run
	}
#else
	// USBDPSC: CK_PLL / 1, 1.5, 2, 2.5, 3, 3.5 or 4; the one that gives 48 MHz
	switch (sys_hz) {
	case 48000000u: return 1u << 22;
	case 72000000u: return 0u;
	case 96000000u: return 3u << 22;
	case 120000000u: return RCU_CFG0_USBDPSC_DIV2_5;
	case 144000000u: return 1u << 29;
	case 168000000u: return (1u << 29) | (1u << 22);
	default: return 0u;	// no 48 MHz: USB won't run
	}
#endif
}

bool gd32_clock_init(const gd32_clock_t *c)
{
	// IRC8M as the system clock while the PLL is changed (the bootloader may have left the PLL running)
	RCU_CTL |= RCU_CTL_IRC8MEN;
	if (!wait_set(&RCU_CTL, RCU_CTL_IRC8MSTB)) {
		return false;
	}
	RCU_CFG0 &= ~RCU_CFG0_SCS_MASK;
	for (uint32_t i = 0; i < SPINS && (RCU_CFG0 & RCU_CFG0_SCSS_MASK) != 0; i++) {
	}
	RCU_CTL &= ~RCU_CTL_PLLEN;
	dwt_clock_hz(8000000u);

	if (c->hxtal_bypass) {
		RCU_CTL |= RCU_CTL_HXTALBPS;
	}
	RCU_CTL |= RCU_CTL_HXTALEN;
	if (!wait_set(&RCU_CTL, RCU_CTL_HXTALSTB)) {
		RCU_CTL &= ~RCU_CTL_HXTALEN;
		return false;
	}

#if MCU_AT32F403A
	// The USB divider takes a new value only with the USB clock off (a bootloader may have left it on)
	RCU_APB1EN &= ~RCU_APB1EN_USBDEN;
#else
	// The core voltage and high-driver mode for 120 MHz, before the switch to the PLL
	RCU_APB1EN |= RCU_APB1EN_PMUEN;
	(void)RCU_APB1EN;
	PMU_CTL = (PMU_CTL & ~PMU_CTL_LDOVS_MASK) | PMU_CTL_LDOVS_HIGH;
#endif

	uint32_t sys_hz = (c->hxtal_hz / (c->hxtal_div2 ? 2u : 1u)) * c->pll_mul;
	uint32_t cfg = RCU_CFG0;
	cfg &= ~(RCU_CFG0_AHBPSC_MASK | RCU_CFG0_APB1PSC_MASK | RCU_CFG0_APB2PSC_MASK | RCU_CFG0_ADCPSC_MASK |
		RCU_CFG0_PLLSEL | RCU_CFG0_PREDV0 | RCU_CFG0_PLLMF_MASK | RCU_CFG0_USBDPSC_MASK);
	cfg |= RCU_CFG0_APB1PSC_DIV2;	// APB1 at most 60 MHz (120 MHz on the AT32F403A); AHB at the core clock
	cfg |= RCU_CFG0_ADCPSC_DIV6;	// the ADC at most 40 MHz (28 MHz on the AT32F403A)
	cfg |= RCU_CFG0_PLLSEL | (c->hxtal_div2 ? RCU_CFG0_PREDV0 : 0u) | rcu_pllmf(c->pll_mul) | usb_div(sys_hz);
#if MCU_AT32F403A
	cfg &= ~RCU_AT32_CFG_PLLRANGE;
	cfg |= sys_hz > 72000000u ? RCU_AT32_CFG_PLLRANGE : 0u;
	if (sys_hz > 120000000u) {
		// APB2 at most 120 MHz; the ADC then / 4, so a 252-cycle conversion still fits a 64 kHz tap's period
		cfg |= RCU_CFG0_APB2PSC_DIV2;
		cfg = (cfg & ~RCU_CFG0_ADCPSC_MASK) | RCU_CFG0_ADCPSC_DIV4;
	}
#endif
	RCU_CFG0 = cfg;
	RCU_CTL |= RCU_CTL_PLLEN;
	if (!wait_set(&RCU_CTL, RCU_CTL_PLLSTB)) {
		return false;
	}

#if MCU_AT32F403A
	// Above 108 MHz the switch steps the clock up on its own (AUTO_STEP_EN), then the steps are turned off
	RCU_AT32_MISC2 |= RCU_AT32_MISC2_AUTO_STEP;
	RCU_CFG0 = (RCU_CFG0 & ~RCU_CFG0_SCS_MASK) | RCU_CFG0_SCS_PLL;
	bool switched = wait_set(&RCU_CFG0, RCU_CFG0_SCSS_PLL);
	RCU_AT32_MISC2 &= ~RCU_AT32_MISC2_AUTO_STEP;
	if (!switched) {
		return false;
	}
	dwt_clock_hz(sys_hz);
	return true;
#else
	if (sys_hz > 108000000u) {
		PMU_CTL |= PMU_CTL_HDEN;
		if (!wait_set(&PMU_CS, PMU_CS_HDRF)) {
			return false;
		}
		PMU_CTL |= PMU_CTL_HDS;
		if (!wait_set(&PMU_CS, PMU_CS_HDSRF)) {
			return false;
		}
	}

	RCU_CFG0 = (RCU_CFG0 & ~RCU_CFG0_SCS_MASK) | RCU_CFG0_SCS_PLL;
	if (!wait_set(&RCU_CFG0, RCU_CFG0_SCSS_PLL)) {
		return false;
	}
	dwt_clock_hz(sys_hz);
	// The USB clock from IRC48M. USBDPSC can't be relied on here: a bootloader that leaves the USBD clock enabled keeps
	// its own prescaler, and CK_PLL through that one failed to enumerate on a radio (protocol errors). The CK_PLL path
	// stays set up for a cold start
	RCU_ADDCTL |= RCU_ADDCTL_IRC48MEN;
	if (wait_set(&RCU_ADDCTL, RCU_ADDCTL_IRC48MSTB)) {
		RCU_ADDCTL |= RCU_ADDCTL_CK48MSEL;
	}
	return true;
#endif
}

uint32_t gd32_apb1_hz(void)
{
	return SystemCoreClock / 2u;
}

uint32_t gd32_apb2_hz(void)
{
	// APB2PSC: 0xx undivided, 1xx divided by 2, 4, 8 or 16
	uint32_t psc = (RCU_CFG0 & RCU_CFG0_APB2PSC_MASK) >> 11;
	return psc < 4u ? SystemCoreClock : SystemCoreClock >> ((psc & 3u) + 1u);
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The MCU for the debug link and the core (hal_system.h): chip identity from the SIM, memory reads, reset, and with
// CONFIG_STUB_ENTRY the hand-over to the flash stub (stub_entry.c). The K22F has no ROM bootloader to reboot into, so
// HAL_REBOOT_ROM_DFU is refused
#include <string.h>
#include "config.h"
#include "platform.h"
#include "stub_handoff.h"
#include "board.h"
#if CONFIG_CRASH_LOG
#include "hal_crash.h"
#endif

// SIM_FCFG1 PFSIZE codes to KB (reference manual 12.2.16); 0 for a code this part family doesn't use
static uint16_t flash_kb(uint32_t pfsize)
{
	switch (pfsize) {
	case 0x7u: return 128u;
	case 0x9u: return 256u;
	case 0xBu: return 512u;
	default: return 0u;
	}
}

static bool chip(hal_chip_t *c)
{
	c->idcode = SIM_SDID;
	c->flash_kb = flash_kb(SIM_FCFG1_PFSIZE(SIM_FCFG1));
	c->uid[0] = SIM_UIDL;
	c->uid[1] = SIM_UIDML;
	c->uid[2] = SIM_UIDMH;
	c->optcr = (uint32_t)FTFA_FSEC | ((uint32_t)FTFA_FOPT << 8);	// flash security and option bytes
	return true;
}

static void read_mem(uint32_t addr, void *dst, size_t n)
{
	memcpy(dst, (const void *)(uintptr_t)addr, n);
}

void k22f_reset(void)
{
	__disable_irq();
	board_rf_safe();	// a reset leaves the pins floating until the next start drives them: transmitter off first
#if CONFIG_CRASH_LOG
	hal_crash_soft_mark();	// asked for: not the watchdog (crash-log.md 1.3)
#endif
	NVIC_SystemReset();
}

#if CONFIG_DEBUGLINK
// CHIP_REG's SoC register windows (docs/spec/debuglink.md 3.24): the port pin controls, SIM, I2S0, DAC0 and the GPIO
// ports. Nothing else: the flash controller, the clocks' MCG and the watchdog stay out of reach
static const struct {
	uint32_t lo, hi;
} windows[] = {
	{ 0x4002F000u, 0x4002F0FFu },	// I2S0
	{ 0x40047000u, 0x40048FFFu },	// SIM
	{ 0x40049000u, 0x4004DFFFu },	// PORTA..PORTE pin controls
	{ 0x4003F000u, 0x4003F0FFu },	// DAC0
	{ 0x400FF000u, 0x400FF13Fu },	// GPIOA..GPIOE
};

#define BUS_ERRORS	(SCB_CFSR_PRECISERR_Msk | SCB_CFSR_IMPRECISERR_Msk | SCB_CFSR_BFARVALID_Msk)

// One aligned word inside the windows. The access runs at priority -1 with data bus faults ignored, so a block whose
// clock is gated (I2S0 before the audio starts) is refused instead of crashing the radio; the write goes around the
// write buffer so its fault, if any, is precise and lands here
static bool reg(uint32_t addr, uint32_t *val, bool write)
{
	bool ok = (addr & 3u) == 0;
	for (unsigned i = 0; ok && i < sizeof(windows) / sizeof(windows[0]); i++) {
		if (addr >= windows[i].lo && addr <= windows[i].hi) {
			break;
		}
		ok = i + 1 < sizeof(windows) / sizeof(windows[0]);
	}
	if (!ok) {
		return false;
	}
	uint32_t fm = __get_FAULTMASK();
	__disable_fault_irq();
	uint32_t before = SCB->CFSR & BUS_ERRORS;
	SCB->CCR |= SCB_CCR_BFHFNMIGN_Msk;
	__DSB();
	__ISB();
	if (write) {
		SCnSCB->ACTLR |= SCnSCB_ACTLR_DISDEFWBUF_Msk;
		__DSB();
		__ISB();
		*(volatile uint32_t *)(uintptr_t)addr = *val;
		__DSB();
		SCnSCB->ACTLR &= ~SCnSCB_ACTLR_DISDEFWBUF_Msk;
	}
	uint32_t v = *(volatile const uint32_t *)(uintptr_t)addr;
	__DSB();
	SCB->CCR &= ~SCB_CCR_BFHFNMIGN_Msk;
	uint32_t err = SCB->CFSR & BUS_ERRORS & ~before;
	if (err != 0) {
		SCB->CFSR = err;	// write 1 to clear: only the flags this access set
	}
	__DSB();
	__ISB();
	__set_FAULTMASK(fm);
	if (err != 0) {
		return false;
	}
	*val = v;
	return true;
}
#endif

static bool reboot(uint8_t mode)
{
	if (mode != HAL_REBOOT_NORMAL) {
		return false;
	}
	k22f_reset();
}

const hal_system_t k22f_system = {
	.chip = chip,
	.read = read_mem,
	.reboot = reboot,
#if CONFIG_DEBUGLINK
	.reg = reg,
#endif
#if CONFIG_STUB_ENTRY
	.stub_region = k22f_stub_region,	// stub_entry.c
	.enter_stub = k22f_enter_stub,
	.stub_run_addr = K22F_STUB_RUN_ADDR,	// the staging buffer is copied to SRAM_L's base at entry
#endif
};

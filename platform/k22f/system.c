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
#include "../cortexm/sys_windows.h"
#if CONFIG_SUPPORT_INFO
#include "../cortexm/app_image.h"
#endif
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
	c->family = HAL_CHIP_K22F;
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

// What READ_MEM may read: program flash, both SRAM halves, the NVIC and the SCB (sys_windows.h)
static bool mem_window(unsigned i, hal_mem_window_t *w)
{
	if (i == 0) {
		*w = (hal_mem_window_t){ 0u, K22F_FLASH_SIZE - 1u, false };
		return true;
	}
	if (i == 1) {
		*w = (hal_mem_window_t){ K22F_SRAM_L, K22F_SRAM_END - 1u, false };
		return true;
	}
	return cortexm_scs_window(i - 2u, w);
}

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
	.mem_window = mem_window,
	.reboot = reboot,
	.reg = cortexm_reg,
#if CONFIG_SUPPORT_INFO
	.image = cortexm_image,
#endif
#if CONFIG_STUB_ENTRY
	.stub_region = k22f_stub_region,	// stub_entry.c
	.enter_stub = k22f_enter_stub,
	.stub_run_addr = K22F_STUB_RUN_ADDR,	// the staging buffer is copied to SRAM_L's base at entry
	.stub_image_ok = k22f_stub_image_ok,
#endif
};

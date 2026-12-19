// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD32F30x system services (hal_system.h): chip identity, memory reads, reboot (to the first stage's loader with
// CONFIG_FOTA). No ROM bootloader entry from software
#include <string.h>
#include "config.h"
#include "platform.h"
#include "board.h"
#include "hal_system.h"
#include "../cortexm/msp_stack.h"
#include "../cortexm/sys_windows.h"
#include "../cortexm/reboot_cm.h"
#if CONFIG_SUPPORT_INFO
#include "../cortexm/app_image.h"
#endif
#if CONFIG_CRASH_LOG
#include "hal_crash.h"
#endif

static bool chip(hal_chip_t *c)
{
	memset(c, 0, sizeof(*c));
	c->flash_kb = GD32_FLASH_SIZE_KB;
	c->uid[0] = *(volatile const uint32_t *)(GD32_UID_BASE + 0u);
	c->uid[1] = *(volatile const uint32_t *)(GD32_UID_BASE + 4u);
	c->uid[2] = *(volatile const uint32_t *)(GD32_UID_BASE + 8u);
	c->family = HAL_CHIP_GD32F30X;
	return true;
}

static void read(uint32_t addr, void *dst, size_t n)
{
	memcpy(dst, (const void *)(uintptr_t)addr, n);
}

static bool mem_window(unsigned i, hal_mem_window_t *w)
{
	if (i == 4u) {
		// The density word (flash and SRAM size) and the unique ID, for tools that size the chip
		*w = (hal_mem_window_t){ 0x1FFFF7E0u, 0x1FFFF7F3u, false };
		return true;
	}
	return cortexm_mem_window(i, w, GD32_FLASH_SIZE_KB);
}

static uint32_t irq_stack_free(void)
{
	return msp_stack_free();
}

const hal_system_t gd32_system = {
	.chip = chip,
	.read = read,
	.reboot = cortexm_reboot,
	.mem_window = mem_window,
	.irq_stack_free = irq_stack_free,
	.reg = cortexm_reg,
#if CONFIG_SUPPORT_INFO
	.image = cortexm_image,
#endif
#if CONFIG_STUB_ENTRY
	// stub_entry.c: no span of its own (stub_region, enter_stub NULL), staged in the frame buffer instead
	.stub_run_addr = 0x20000000u,			// the SRAM base, GD32STUB_RUN_ADDR
	.stub_image_ok = gd32_stub_image_ok,
	.enter_stub_staged = gd32_enter_stub_staged,
#endif
};

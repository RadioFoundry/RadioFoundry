// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD32F30x / AT32F403A part of the first stage (boot/stage_port.h; the flow is boot/stage.c): the free watchdog,
// the GD32 flash stub's start (docs/spec/stub-gd32f30x.md 3), the unique-ID serial number, and deep sleep until a
// computer is plugged in. The stub has no power word: the hold stays as the stage left it.
#include <stddef.h>
#include <stdint.h>
#include "stage_platform.h"
#include "stage_port.h"

void stage_feed(void)
{
	FWDGT_CTL = 0xAAAAu;
}

// Started as RadioFoundry starts the stub (platform/gd32f30x/stub_entry.c): interrupts masked since boot_reset, no DMA
// running, the USB port configured for the stub to adopt. The copy overwrites the stage's data at the SRAM base,
// nothing used from here on; its stack sits above the copy
void stage_stub_enter(const uint8_t *img, uint32_t len, uint32_t entry)
{
	uint32_t here;
	if (!stage_stub_ok(img, len) || entry < GD32STUB_RUN_ADDR || entry >= GD32STUB_RUN_ADDR + len ||
	    (uint32_t)(uintptr_t)&here < GD32STUB_RUN_ADDR + len + 256u) {
		return;
	}
	stage_feed();
	// r2 0: no soft mark, the stage keeps no restart cause
	stage_stub_jump(img, len, entry, GD32STUB_ENTRY_USB_ADOPT, stage_core_hz, 0u, 0u);
}

void stage_serial(char out[25])
{
	gd32_uid_hex(out);
}

void stage_power_init(uint32_t power)
{
	(void)power;
}

void stage_power_poll(void)
{
}

// Deep sleep until a computer is plugged in: the USB core lets go of D+, and the host's bus reset (or, with no fixed
// pull-up, its pull-down) takes D+ low; that edge wakes the core through EXTI line 12 and BL2 starts over
void stage_sleep_until_host(void)
{
	RCU_APB1EN &= ~RCU_APB1EN_USBDEN;
	RCU_APB2EN |= RCU_APB2EN_PAEN | RCU_APB2EN_AFEN;
	(void)RCU_APB2EN;
	GPIOA->BOP = 1u << 12;	// PA12 (D+): input with a pull-up
	GPIOA->CTL1 = (GPIOA->CTL1 & ~(0xFu << 16)) | (0x8u << 16);
	AFIO_EXTISS(3) &= ~0xFu;	// line 12 on port A
	EXTI_FTEN |= 1u << 12;
	EXTI_EVEN |= 1u << 12;
	EXTI_PD = 1u << 12;
	SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;	// PMU_CTL STBMOD 0 after a reset: deep sleep, not standby
	__SEV();
	__WFE();	// clears the event just set
	__WFE();
	NVIC_SystemReset();
}

// GD32F30x: the memory density word, SRAM KB in bits 31:16, flash KB in bits 15:0. AT32F403A: flash KB in the low half
// of the same word (F_SIZE, the high half 0), SRAM from user system data EOPB0 at 0x1FFFF810 (bit 0 clear: 224 KB, set:
// 96 KB), unknown when its inverse byte doesn't match
uint32_t stage_mem_have(void)
{
#if MCU_AT32F403A
	const uint32_t flash_kb = *(const volatile uint16_t *)0x1FFFF7E0u;
	const uint16_t eopb0 = *(const volatile uint16_t *)0x1FFFF810u;
	const uint32_t sram_kb = ((eopb0 ^ eopb0 >> 8) & 0xFFu) == 0xFFu ? ((eopb0 & 1u) != 0 ? 96u : 224u) : 0u;
	return sram_kb << 16 | flash_kb;
#else
	return *(const volatile uint32_t *)0x1FFFF7E0u;
#endif
}

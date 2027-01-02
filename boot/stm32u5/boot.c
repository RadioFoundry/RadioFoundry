// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5's part of the first stage (boot/stage_port.h; the flow is boot/stage.c): the independent watchdog, the
// flash ECC NMI, the U5 flash stub's start and power word, and Stop 2 until a computer is plugged in.
#include <stddef.h>
#include <stdint.h>
#include "stage_platform.h"
#include "stage_port.h"
#include "iflash.h"
#include "u5stub_hw.h"

#define IWDG_FEED	0xAAAAu

void boot_nmi(void);

// An uncorrectable ECC error on a flash read: the read reports it (iflash_read) instead of the stage stopping
void boot_nmi(void)
{
	if (FLASH->ECCR & FLASH_ECCR_ECCD) {
		FLASH->ECCR = FLASH_ECCR_ECCD;	// write 1 to clear
		iflash_ecc_hit = true;
		return;
	}
	for (;;) {
	}
}

void stage_feed(void)
{
	IWDG->KR = IWDG_FEED;
}

// Started as RadioFoundry starts the stub (platform/stm32u5/stub_entry.c, docs/spec/stub-stm32u5.md 3): interrupts
// masked since boot_reset, no DMA running, the USB port configured for the stub to adopt. The copy overwrites the
// stage's data at the SRAM base, nothing used from here on; its stack sits above the copy
void stage_stub_enter(const uint8_t *img, uint32_t len, uint32_t entry)
{
	uint32_t here;
	if (!stage_stub_ok(img, len) || (uint32_t)(uintptr_t)&here < U5STUB_RUN_ADDR + len + 256u) {
		return;
	}
	stage_feed();
	// r2 0: no soft mark, the stage keeps no restart cause
	stage_stub_jump(img, len, entry, U5STUB_ENTRY_USB_ADOPT | (stage_stub_power != 0 ? U5STUB_ENTRY_POWER : 0u),
			stage_core_hz, 0u, stage_stub_power);
}

void stage_serial(char out[25])
{
	u5stub_serial(out);
}

void stage_power_init(uint32_t power)
{
	u5stub_power_init(power != 0 ? U5STUB_ENTRY_POWER : 0u, power);
}

void stage_power_poll(void)
{
	u5stub_power_poll();
}

// Stop 2 until a computer is plugged in. The USB port lets go of D+, which a pull-up holds high until a host's
// pull-down takes it low (no VBUS pin to watch); that edge wakes the core and BL2 starts over. Nothing else of the
// radio is on in BL2
void stage_sleep_until_host(void)
{
	USB_OTG_FS_NS->GCCFG &= ~USB_OTG_GCCFG_PWRDWN;
	GPIOA->PUPDR = (GPIOA->PUPDR & ~(3u << 24)) | (1u << 24);	// PA12 (D+): pull-up, then an input
	GPIOA->MODER &= ~(3u << 24);
	EXTI->EXTICR[3] &= ~0xFFu;	// line 12 on port A
	EXTI->FTSR1 |= 1u << 12;
	EXTI->EMR1 |= 1u << 12;
	PWR->CR1 = (PWR->CR1 & ~PWR_CR1_LPMS) | PWR_CR1_LPMS_1;	// Stop 2
	SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
	__SEV();
	__WFE();	// clears the event just set
	__WFE();
	NVIC_SystemReset();
}

// Unknown: one part per board so far
uint32_t stage_mem_have(void)
{
	return 0u;
}

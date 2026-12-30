// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// "Switched off" kept across a supply cut: the last of the 20 data words in the battery powered domain (ERTC_BPRx,
// reference manual v2.06 17.4.20), which only a loss of the clock's own supply clears. The words sit behind the clock's
// enable, so a radio whose clock doesn't run keeps nothing
#include <stdbool.h>
#include <stdint.h>
#include "platform.h"
#include "mcu_io.h"

#define R32(a)		(*(volatile uint32_t *)(uintptr_t)(a))
#define BPDC		R32(0x40023870u)
#define BPDC_ERTCEN	(1u << 15)
#define PWC_CTRL	R32(PWC_BASE)
#define PWC_BPWEN	(1u << 8)
#define BPR_LAST	R32(0x4000289Cu)
#define OFF_WORD	0x5246F0FFu

bool mcu_off_kept(void)
{
	CRM_APB1EN |= CRM_APB1EN_PWCEN;
	return (BPDC & BPDC_ERTCEN) != 0 && BPR_LAST == OFF_WORD;
}

void mcu_off_keep(bool off)
{
	if (mcu_off_kept() == off) {
		return;
	}
	PWC_CTRL |= PWC_BPWEN;
	BPR_LAST = off ? OFF_WORD : 0u;
	(void)BPR_LAST;		// written before the domain is locked again
	PWC_CTRL &= ~PWC_BPWEN;
}

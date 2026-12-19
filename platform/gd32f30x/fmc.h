// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD32F30x / AT32F403A internal flash erase and program (fmc.c), shared by the flash stub, the first stage and the
// application's FOTA area (iflash_gd32.c). Callers apply their own safety rules; these only drive the controller.
// A build names its clock and the work done while an erase runs: FMC_MS (default hal_millis) and FMC_POLL (none)
#ifndef FMC_H
#define FMC_H

#include <stdbool.h>
#include <stdint.h>

#define GD32_FLASH_START	0x08000000u
#define GD32_BANK0_END		0x08080000u	// bank 0 (2 KB pages) ends here; bank 1 (4 KB pages) follows on larger parts
#define FMC_SECTOR		0x1000u		// the erase unit: two 2 KB pages in bank 0, one page in bank 1

void fmc_init(uint16_t flash_kb);
// Erase the 4 KB at addr (fmc.c)
bool fmc_erase(uint32_t addr);
bool fmc_program(uint32_t addr, const uint32_t *words, uint32_t n);

#endif

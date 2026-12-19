// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD32F30x / AT32F403A own flash, written in 8 KB pages (two FMC sectors) and 32-bit words through the FMC (fmc.c).
// Used by the FOTA staging area and the first stage (platform/cortexm/fota_iflash.c, docs/spec/fota.md). The page is
// the install's unit: the plan holds a hash of every page in one page, so 8 KB pages take images up to 2 MB. Addresses
// are absolute.
#ifndef IFLASH_H
#define IFLASH_H

#include <stdbool.h>
#include <stdint.h>
#include "fmc.h"

#define IFLASH_PAGE	(2u * FMC_SECTOR)
#define IFLASH_UNIT	4u

bool iflash_erase(uint32_t addr);
bool iflash_program(uint32_t addr, const void *src, uint32_t len);
bool iflash_read(uint32_t addr, void *dst, uint32_t len);

#endif

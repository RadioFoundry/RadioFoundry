// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5's own flash, written: 8 KB pages, 16-byte program units (each programmed once between erases, ECC
// over each). Used by the FOTA staging area and the first stage (hal_fota.h, docs/spec/fota.md); nothing else writes
// program flash. Addresses are absolute.
#ifndef IFLASH_U5_H
#define IFLASH_U5_H

#include <stdbool.h>
#include <stdint.h>

#define IFLASH_PAGE	8192u
#define IFLASH_UNIT	16u

bool iflash_erase(uint32_t addr);
bool iflash_program(uint32_t addr, const void *src, uint32_t len);
// One 16-byte word (board_t.model_program)
bool iflash_program_word(const volatile uint8_t *word, const uint8_t src[16]);
// False when the read met an uncorrectable ECC error (a cut program): only where the NMI handler sets iflash_ecc_hit
bool iflash_read(uint32_t addr, void *dst, uint32_t len);
extern volatile bool iflash_ecc_hit;

#endif

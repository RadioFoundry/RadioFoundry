// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01's own data in the second bank of its flash, through the platform's controller code (platform/gd32f30x/fmc.c):
//
//   0x08080000  256 KB  the staging area of an update (board.mk BOARD_FOTA_AREA)
//   0x080C0000  252 KB  the menu cache (mcache.c)
//   0x080FF000    4 KB  the mic's settings (settings.c)
//
// The program runs from the first bank, so it goes on while the second is erased. Erases run in a task below the mic's:
// a sector takes long enough that waiting for one would hold up the keys, the screen and the radio's link
#ifndef FLASH_BT01_H
#define FLASH_BT01_H

#include <stdbool.h>
#include <stdint.h>

#define FLASH_SECTOR	4096u
#define MCACHE_BASE	0x080C0000u
#define SETTINGS_BASE	0x080FF000u
#define SETTINGS_END	0x08100000u

void flash2_init(void);
const void *flash2_at(uint32_t a);	// the data at a, read in place
void flash2_erase_start(uint32_t a);	// a sector's erase left running: flash2_erase_busy says when it is done
bool flash2_erase_busy(void);
void flash2_settle(void);		// waits for an erase still running: before the bank is read or written
bool flash2_erase(uint32_t a);
bool flash2_program(uint32_t a, const uint32_t *w, unsigned n);	// n words, read back

#endif

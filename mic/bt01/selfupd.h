// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: updating itself over USB (selfupd.c)
#ifndef BT01_SELFUPD_H
#define BT01_SELFUPD_H

#include <stdint.h>
#include <stdbool.h>

enum { SU_OK, SU_BAD_SIZE, SU_FLASH, SU_ORDER, SU_CRC, SU_IMAGE };

unsigned su_begin(uint32_t size, uint32_t crc);			// erases the staging area
unsigned su_data(uint32_t off, const uint8_t *p, unsigned n);	// in order, a multiple of 4 bytes
unsigned su_check(void);					// CRC-32 and the vector table
uint32_t su_received(void);
bool su_ready(void);
void su_apply(void);						// copies and restarts: doesn't return

#endif

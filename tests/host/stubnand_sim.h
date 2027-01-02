// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A simulated SPI NAND behind the stubs' pin functions (stub/common/stubnand.h), for the host tests.
#ifndef STUBNAND_SIM_H
#define STUBNAND_SIM_H

#include <stdbool.h>
#include <stdint.h>
#include "stubnand.h"

typedef struct {
	unsigned page_reads;
	unsigned busy_polls;
} stubnand_sim_stats_t;

extern stubnand_sim_stats_t stubnand_sim_stats;

// A blank chip state: main area page_size (2048 or 4096), GigaDevice's cache read address or the two-byte column,
// the maker byte the ID gives (0xFF: nothing answers)
void stubnand_sim_reset(uint32_t page_size, bool gigadevice, uint8_t mfr);
// Reading this page ends with status, its ECC field in bits 6-4
void stubnand_sim_bad_page(uint32_t page, uint8_t status);
// The main area byte the chip holds at a linear address
uint8_t stubnand_sim_byte(uint32_t addr);

#endif

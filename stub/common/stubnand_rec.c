// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The NAND part of a stub board record (stubnand.h). Portable: the host tests run it.
#include "stubnand.h"

bool stubnand_rec_parse(const uint8_t *rec, uint8_t ports, stubnand_rec_t *r)
{
	for (unsigned i = 0; i < 4u; i++) {
		r->pin[i] = rec[STUBNAND_REC_CS + i];
		if ((r->pin[i] >> 4) >= ports) {
			return false;
		}
		for (unsigned j = 0; j < i; j++) {
			if (r->pin[j] == r->pin[i]) {
				return false;	// two roles on one pin
			}
		}
	}
	r->flags = rec[STUBNAND_REC_FLAGS];
	r->mb = (uint16_t)(rec[STUBNAND_REC_MB] << 8 | rec[STUBNAND_REC_MB + 1]);
	return (r->flags & ~STUBNAND_DUAL) == 0 && rec[STUBNAND_REC_ZERO] == 0 && r->mb != 0 && r->mb <= STUBNAND_MB_MAX;
}

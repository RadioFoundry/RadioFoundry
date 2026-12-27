// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

// CRC-CCITT, register from 0, remainder inverted (crc16.h)

#include "fec/crc16.h"

uint16_t fec_crc_ccitt_run(uint16_t r, const uint8_t *p, uint16_t len)
{
	while (len--) {
		r ^= (uint16_t)(*p++ << 8);
		for (uint8_t b = 0; b < 8; b++)
			r = (r & 0x8000u) ? (uint16_t)((r << 1) ^ 0x1021u) : (uint16_t)(r << 1);
	}
	return r;
}

uint16_t fec_crc_ccitt(const uint8_t *p, uint16_t len)
{
	return (uint16_t)~fec_crc_ccitt_run(0, p, len);
}

void fec_crc_append(uint8_t *p, uint16_t len, uint16_t mask)
{
	uint16_t crc = fec_crc_ccitt(p, len) ^ mask;

	p[len] = (uint8_t)(crc >> 8);
	p[len + 1] = (uint8_t)crc;
}

bool fec_crc_ok(const uint8_t *p, uint16_t len, uint16_t mask)
{
	uint16_t crc = fec_crc_ccitt(p, len) ^ mask;

	return p[len] == (uint8_t)(crc >> 8) && p[len + 1] == (uint8_t)crc;
}

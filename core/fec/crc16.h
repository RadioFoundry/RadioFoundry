// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

// CRC-CCITT as DMR's headers and CSBKs (before their data type mask, TS 102 361-1 B.3.7), P25's trunking blocks and
// YSF's channels append it: x^16 + x^12 + x^5 + 1, the register from 0, the bytes most significant bit first, the
// remainder inverted. Reentrant, no table.

#ifndef FEC_CRC16_H
#define FEC_CRC16_H

#include <stdbool.h>
#include <stdint.h>

uint16_t fec_crc_ccitt(const uint8_t *p, uint16_t len);
// The register after len more bytes, from r (0 to start): a CRC over blocks that come apart. ~register = the CRC
uint16_t fec_crc_ccitt_run(uint16_t r, const uint8_t *p, uint16_t len);

// p[len], p[len + 1] = the CRC of p[0..len - 1] ^ mask, most significant byte first
void fec_crc_append(uint8_t *p, uint16_t len, uint16_t mask);
// Its check
bool fec_crc_ok(const uint8_t *p, uint16_t len, uint16_t mask);

#endif

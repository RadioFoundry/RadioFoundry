// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

// CRC-CCITT as DMR's headers and CSBKs (before their data type mask, TS 102 361-1 B.3.7), P25's trunking blocks and
// YSF's channels append it: x^16 + x^12 + x^5 + 1, the register from 0, the bytes most significant bit first, the
// remainder inverted. Reentrant, no table.

#ifndef FEC_CRC16_H
#define FEC_CRC16_H

#include <stdint.h>

uint16_t fec_crc_ccitt(const uint8_t *p, uint16_t len);
// The same over data that comes in parts: the first part from FEC_CRC_CCITT_START, each next one from the last result
#define FEC_CRC_CCITT_START	0xFFFFu
uint16_t fec_crc_ccitt_more(uint16_t crc, const uint8_t *p, uint16_t len);

#endif

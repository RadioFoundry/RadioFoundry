// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

// CRC-CCITT as DMR's headers and CSBKs (before their data type mask, TS 102 361-1 B.3.7), P25's trunking blocks and
// YSF's channels append it: x^16 + x^12 + x^5 + 1, the register from 0, the bytes most significant bit first, the
// remainder inverted. Reentrant, no table.

#ifndef FEC_CRC16_H
#define FEC_CRC16_H

#include <stddef.h>
#include <stdint.h>

uint16_t fec_crc_ccitt(const uint8_t *p, uint16_t len);
// The register after len more bytes, from r (0 to start): a CRC over blocks that come apart. ~register = the CRC
uint16_t fec_crc_ccitt_run(uint16_t r, const uint8_t *p, uint16_t len);

// The ISO 3309 / X.25 FCS, as HDLC and AX.25 (APRS) and D-STAR's radio header append it: the same polynomial reflected
// (0x8408), the register from 0xFFFF, the bytes least significant bit first, the remainder inverted, sent low byte
// first. Its check value over the ASCII "123456789" is 0x906E.
uint16_t fec_crc_x25(const uint8_t *p, size_t len);

#endif

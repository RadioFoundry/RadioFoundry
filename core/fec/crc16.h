// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

// CRC-16 with the CCITT polynomial x^16 + x^12 + x^5 + 1, one copy for every protocol that appends one. Reentrant, no
// table: the frames are short and the callers few, so the 512 bytes a table costs buy nothing.
//
// fec_crc_x25: the ISO 3309 / X.25 FCS, as HDLC and AX.25 (APRS) and D-STAR's radio header append it: the register
// from 0xFFFF, the bytes least significant bit first (the polynomial reflected, 0x8408), the remainder inverted, sent
// low byte first. Its check value over the ASCII "123456789" is 0x906E.

#ifndef FEC_CRC16_H
#define FEC_CRC16_H

#include <stdint.h>

uint16_t fec_crc_x25(const uint8_t *p, uint16_t len);

#endif

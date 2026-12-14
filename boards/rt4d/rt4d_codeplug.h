// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D stock codeplug reader: the 48-byte channel records at SPI 0x004000 that the factory firmware writes and the
// HF6853 0x82 frame consumes (docs/spec/rt4d-codeplug.md). Read-only.
#ifndef RT4D_CODEPLUG_H
#define RT4D_CODEPLUG_H

#include <stdbool.h>
#include <stdint.h>

#define RT4D_STOCK_BASE		0x004000u
#define RT4D_STOCK_RECORD	48u
#define RT4D_STOCK_MAX		1024u
// Encryption keys: 48-byte records at SPI 0x00D000 (the V3.22 stock image reads the key table there, and the
// factory dump confirms it: u8 index, u8 type, 14-byte GBK alias, 32 bytes of key material; 0 = ARC,
// 1 = AES-128, 2 = AES-256). The stock app uploads a selected record with baseband command 0x81.
#define RT4D_STOCK_KEY_BASE	0x00D000u
#define RT4D_STOCK_KEY_RECORD	48u
#define RT4D_STOCK_KEY_MAX	256u

typedef struct {
	char name[17];
	uint32_t tx_hz;
	uint32_t rx_hz;
	uint8_t cc;		// 0..15
	uint8_t slot;		// 0 or 1
	uint8_t power;		// 0 low, 1 high
	uint8_t mode;		// record byte 3
	uint16_t tg;
	uint16_t encrypt_index;	// rec[0x14..0x15]: 1-based key record, 0 = clear (rec[0x1A..0x1D] is the mute code)
	bool flag17;	// the stock's (rec[2] >> 6) bit; meaning unverified
} rt4d_stock_channel_t;

typedef struct {
	uint8_t index;		// record byte 0, 1-based
	uint8_t type;		// 0 ARC, 1 AES-128, 2 AES-256
	char alias[15];
	uint8_t value[32];	// key material, value_len bytes
	uint8_t value_len;	// 5, 16 or 32
} rt4d_stock_key_t;

// Decode one 48-byte record. False for a blank or malformed record.
bool rt4d_stock_decode(const uint8_t rec[RT4D_STOCK_RECORD], rt4d_stock_channel_t *out);

// Read and decode channel `index` from the data flash.
bool rt4d_stock_read(uint16_t index, rt4d_stock_channel_t *out);

// Number of populated records in the table (a blank slot in the middle does not end the scan).
uint16_t rt4d_stock_count(void);

// Decode one 48-byte encryption-key record. False for blank or malformed records.
bool rt4d_stock_decode_key(const uint8_t rec[RT4D_STOCK_KEY_RECORD], rt4d_stock_key_t *out);

// Read and decode key `index` (0-based slot) from the data flash.
bool rt4d_stock_read_key(uint16_t index, rt4d_stock_key_t *out);

// Build and send the 0x82 channel frame from a stock record (needs the data flash and the baseband link).
bool rt4d_dmr_apply_stock(uint16_t index);

// Find the first stock channel whose air parameters match (rx/tx Hz, colour code, slot).
bool rt4d_stock_find_air(uint32_t rx_hz, uint32_t tx_hz, uint8_t cc, uint8_t slot,
			 rt4d_stock_channel_t *out);

// Upload the key a stock channel selects with command 0x81. False when the channel is clear or the
// record is missing; no frame is sent then.
bool rt4d_stock_apply_key(const rt4d_stock_channel_t *ch);

// The board's AES-256 policy: upload the channel's key when it is AES-256 (type 2), otherwise the
// first AES-256 record in the stock table. False when the codeplug has no AES-256 key; the caller
// must then keep SMS off the air and leave voice clear.
bool rt4d_stock_apply_key_aes256(const rt4d_stock_channel_t *ch);

#endif

// SPDX-License-Identifier: MIT
// Host test for the RT-4D stock codeplug decoder (docs/spec/rt4d-codeplug.md).
//   cc -DRT4D_HOST_TEST -I boards/rt4d tests/host/codeplugTest.c boards/rt4d/rt4d_codeplug.c \
//      boards/rt4d/dmr_rt4d.c boards/rt4d/baseband_rt4d.c -o /tmp/codeplugTest && /tmp/codeplugTest
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "rt4d_codeplug.h"

int main(void)
{
	// Channel 1 from the factory dump: 140.125 MHz, CC 1, slot 0, low power, TG 0.
	uint8_t rec[RT4D_STOCK_RECORD];
	memset(rec, 0xFF, sizeof(rec));
	rec[0] = 0x00;
	rec[1] = 0x10;
	rec[2] = 0x4E;
	rec[3] = 0x01;
	rec[5] = 0x54; rec[6] = 0xD0; rec[7] = 0xD5; rec[8] = 0x00;
	rec[9] = 0x54; rec[10] = 0xD0; rec[11] = 0xD5; rec[12] = 0x00;
	rec[20] = 0x00; rec[21] = 0x00;
	rec[0x14] = 0x00; rec[0x15] = 0x00;	// encrypt index: clear
	memcpy(rec + 32, "Channel 1", 9);

	rt4d_stock_channel_t ch;
	assert(rt4d_stock_decode(rec, &ch));
	assert(strcmp(ch.name, "Channel 1") == 0);
	assert(ch.tx_hz == 140125000u && ch.rx_hz == 140125000u);
	assert(ch.cc == 1u && ch.slot == 0u && ch.power == 0u);
	assert(ch.flag17 == true && ch.tg == 0u && ch.mode == 1u);	// 0x4E has bit 6 set

	// Slot 1 and high power come from bits 2 and 1 of the flag byte.
	rec[0] = 0x06;
	assert(rt4d_stock_decode(rec, &ch));
	assert(ch.slot == 1u && ch.power == 1u);

	// Bit 6 of byte 2 is carried through unchanged (meaning unverified).
	rec[2] = 0x4E & ~0x40;
	assert(rt4d_stock_decode(rec, &ch));
	assert(!ch.flag17);

	// The channel's encryption-key index is rec[0x14..0x15] (1-based, 0 = clear). rec[0x1A..0x1D]
	// is the mute code, so a mute code of 1 must not be read as key 1.
	rec[0x1A] = 0x01; rec[0x1B] = 0x00; rec[0x1C] = 0x00; rec[0x1D] = 0x00;
	assert(rt4d_stock_decode(rec, &ch));
	assert(ch.encrypt_index == 0u);
	rec[0x14] = 0x03;
	rec[0x15] = 0x00;
	assert(rt4d_stock_decode(rec, &ch));
	assert(ch.encrypt_index == 3u);
	rec[0x14] = 0x00;
	rec[0x15] = 0x00;
	rec[0x1A] = 0x00;

	// A blank record is rejected.
	memset(rec, 0xFF, sizeof(rec));
	assert(!rt4d_stock_decode(rec, &ch));
	memset(rec, 0x00, sizeof(rec));
	assert(!rt4d_stock_decode(rec, &ch));

	// A record whose frequency is zero is rejected even if the flags look valid.
	rec[0] = 0x00; rec[1] = 0x10; rec[3] = 0x01;
	assert(!rt4d_stock_decode(rec, &ch));

	// Encryption key record: 48 bytes, type 2 = AES-256, alias, 32 bytes of material.
	uint8_t key[RT4D_STOCK_KEY_RECORD];
	memset(key, 0xFF, sizeof(key));
	key[0] = 1;		// 1-based index
	key[1] = 2;		// AES-256
	memcpy(key + 2, "AES256", 6);
	for (uint8_t i = 0; i < 32u; i++) {
		key[16u + i] = i;
	}
	rt4d_stock_key_t k;
	assert(rt4d_stock_decode_key(key, &k));
	assert(k.index == 1u && k.type == 2u && k.value_len == 32u);
	assert(strcmp(k.alias, "AES256") == 0);
	for (uint8_t i = 0; i < 32u; i++) {
		assert(k.value[i] == i);
	}

	// AES-128 uses 16 bytes, ARC 5; a type outside 0..2 is rejected.
	key[1] = 1;
	assert(rt4d_stock_decode_key(key, &k) && k.value_len == 16u);
	key[1] = 0;
	assert(rt4d_stock_decode_key(key, &k) && k.value_len == 5u);
	key[1] = 3;
	assert(!rt4d_stock_decode_key(key, &k));

	// Blank, and an alias with no key material, are not usable keys.
	memset(key, 0xFF, sizeof(key));
	assert(!rt4d_stock_decode_key(key, &k));
	memset(key, 0xFF, sizeof(key));
	key[0] = 1; key[1] = 2;
	memcpy(key + 2, "Empty", 5);
	assert(!rt4d_stock_decode_key(key, &k));

	puts("codeplugTest: ok");
	return 0;
}

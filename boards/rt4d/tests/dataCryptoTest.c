// SPDX-License-Identifier: MIT
// Host test for the RT-4D data privacy layer: AES-256-CTR + CMAC round-trip, tamper and key rejection.
//   cc -DRT4D_HOST_TEST -I boards/rt4d -I core tests/host/dataCryptoTest.c \
//      boards/rt4d/dmr_data_crypto.c core/dmr/dmrAes.c -ffunction-sections -Wl,-dead_strip -o /tmp/dataCryptoTest
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "dmr_data_crypto.h"

int main(void)
{
	uint8_t key[32], nonce[8];
	for (uint8_t i = 0; i < 32u; i++) {
		key[i] = (uint8_t)(i + 1u);
	}
	for (uint8_t i = 0; i < 8u; i++) {
		nonce[i] = (uint8_t)(0xA0u + i);
	}
	const uint8_t plain[] = "DMR SMS test 0123456789";
	const size_t n = sizeof(plain) - 1u;
	uint8_t sealed[sizeof(plain) + RT4D_DATA_OVERHEAD + 16];
	uint8_t opened[sizeof(plain) + 16];

	size_t sn = rt4d_data_seal(sealed, sizeof(sealed), key, 3u, nonce, plain, n);
	assert(sn == n + RT4D_DATA_OVERHEAD);
	assert(sealed[0] == RT4D_DATA_VER && sealed[1] == 3u);
	assert(memcmp(sealed + 11, plain, n) != 0);	// ciphertext, not clear text

	size_t on = 0;
	assert(rt4d_data_open(opened, sizeof(opened), key, sealed, sn, &on));
	assert(on == n && memcmp(opened, plain, n) == 0);

	// A wrong key, a flipped ciphertext byte, a flipped tag and a short frame are all rejected.
	uint8_t wrong[32];
	memcpy(wrong, key, 32);
	wrong[0] ^= 1u;
	assert(!rt4d_data_open(opened, sizeof(opened), wrong, sealed, sn, &on));
	uint8_t bad[sizeof(sealed)];
	memcpy(bad, sealed, sn);
	bad[12] ^= 1u;
	assert(!rt4d_data_open(opened, sizeof(opened), key, bad, sn, &on));
	memcpy(bad, sealed, sn);
	bad[sn - 1u] ^= 1u;
	assert(!rt4d_data_open(opened, sizeof(opened), key, bad, sn, &on));
	assert(!rt4d_data_open(opened, sizeof(opened), key, sealed, RT4D_DATA_OVERHEAD - 1u, &on));

	// An empty payload still carries the tag and opens.
	sn = rt4d_data_seal(sealed, sizeof(sealed), key, 1u, nonce, NULL, 0);
	assert(sn == RT4D_DATA_OVERHEAD);
	assert(rt4d_data_open(opened, sizeof(opened), key, sealed, sn, &on));
	assert(on == 0u);

	// The same key, nonce and plaintext seal identically; a fresh nonce changes the ciphertext. The caller must use
	// a fresh nonce per message.
	uint8_t again[sizeof(sealed)];
	sn = rt4d_data_seal(sealed, sizeof(sealed), key, 3u, nonce, plain, n);
	size_t an = rt4d_data_seal(again, sizeof(again), key, 3u, nonce, plain, n);
	assert(an == n + RT4D_DATA_OVERHEAD && memcmp(again, sealed, an) == 0);
	uint8_t nonce2[8];
	memcpy(nonce2, nonce, 8);
	nonce2[0] ^= 1u;
	an = rt4d_data_seal(again, sizeof(again), key, 3u, nonce2, plain, n);
	assert(an == n + RT4D_DATA_OVERHEAD && memcmp(again, sealed, an) != 0);

	puts("dataCryptoTest: ok");
	return 0;
}

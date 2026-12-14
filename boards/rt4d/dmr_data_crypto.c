// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "dmr_data_crypto.h"

#include <string.h>

#include "dmr/dmrAes.h"

static void xor16(uint8_t a[16], const uint8_t b[16])
{
	for (uint8_t i = 0; i < 16u; i++) {
		a[i] ^= b[i];
	}
}

// CMAC subkey doubling in GF(2^128): shift left, xor Rb when the top bit was set.
static void dbl(uint8_t b[16])
{
	uint8_t carry = (uint8_t)(b[0] & 0x80u);
	for (uint8_t i = 0; i < 15u; i++) {
		b[i] = (uint8_t)((b[i] << 1) | (b[i + 1] >> 7));
	}
	b[15] = (uint8_t)(b[15] << 1);
	if (carry) {
		b[15] ^= 0x87u;
	}
}

static void cmac(const uint8_t mac_key[32], const uint8_t *msg, size_t len, uint8_t tag[16])
{
	aes256_ctx_t c;
	uint8_t l[16] = {0};
	uint8_t k1[16], k2[16];
	uint8_t x[16] = {0};
	uint8_t last[16];

	aes256Init(&c, mac_key);
	aes256Encrypt(&c, l, l);
	memcpy(k1, l, 16);
	dbl(k1);
	memcpy(k2, k1, 16);
	dbl(k2);

	size_t n = (len + 15u) / 16u;
	if (n == 0u) {
		n = 1u;
	}
	bool complete = len != 0u && (len % 16u) == 0u;
	for (size_t i = 0; i + 1u < n; i++) {
		xor16(x, msg + i * 16u);
		aes256Encrypt(&c, x, x);
	}

	memset(last, 0, sizeof(last));
	size_t tail = len - (n - 1u) * 16u;
	if (complete) {
		memcpy(last, msg + (n - 1u) * 16u, 16);
		xor16(last, k1);
	} else {
		if (tail) {
			memcpy(last, msg + (n - 1u) * 16u, tail);
		}
		last[tail] = 0x80u;
		xor16(last, k2);
	}
	xor16(x, last);
	aes256Encrypt(&c, x, tag);
}

// Two-block AES-256 KDF: the CTR and CMAC keys are both 32 bytes and differ from the codeplug key.
static void derive(const uint8_t key[32], uint8_t enc_key[32], uint8_t mac_key[32])
{
	aes256_ctx_t c;
	uint8_t b[16] = {1};

	aes256Init(&c, key);
	aes256Encrypt(&c, b, enc_key);
	b[0] = 2;
	aes256Encrypt(&c, b, enc_key + 16);
	b[0] = 3;
	aes256Encrypt(&c, b, mac_key);
	b[0] = 4;
	aes256Encrypt(&c, b, mac_key + 16);
}

static void ctr(const uint8_t enc_key[32], const uint8_t nonce[8], uint8_t *buf, size_t len)
{
	aes256_ctx_t c;
	uint8_t counter[16];
	uint8_t ks[16];

	aes256Init(&c, enc_key);
	memcpy(counter, nonce, 8);
	memset(counter + 8, 0, 8);
	for (size_t off = 0; off < len; off += 16u) {
		aes256Encrypt(&c, counter, ks);
		size_t n = len - off < 16u ? len - off : 16u;
		for (size_t i = 0; i < n; i++) {
			buf[off + i] ^= ks[i];
		}
		for (int i = 15; i >= 8; i--) {
			if (++counter[i] != 0u) {
				break;
			}
		}
	}
}

size_t rt4d_data_seal(uint8_t *out, size_t cap, const uint8_t key[32], uint8_t key_index,
		      const uint8_t nonce[8], const uint8_t *in, size_t len)
{
	if (out == NULL || key == NULL || nonce == NULL || (in == NULL && len != 0u) ||
	    cap < len + RT4D_DATA_OVERHEAD) {
		return 0u;
	}
	uint8_t enc_key[32], mac_key[32], tag[16];
	derive(key, enc_key, mac_key);

	out[0] = RT4D_DATA_VER;
	out[1] = key_index;
	out[2] = DMR_AES_ALG_AES256;
	memcpy(out + 3, nonce, 8);
	if (len) {
		memcpy(out + 11, in, len);
	}
	ctr(enc_key, nonce, out + 11, len);
	cmac(mac_key, out, 11u + len, tag);
	memcpy(out + 11u + len, tag, RT4D_DATA_TAG_BYTES);
	return len + RT4D_DATA_OVERHEAD;
}

bool rt4d_data_open(uint8_t *out, size_t cap, const uint8_t key[32], const uint8_t *in, size_t len,
		    size_t *out_len)
{
	if (out == NULL || key == NULL || in == NULL || len < RT4D_DATA_OVERHEAD ||
	    in[0] != RT4D_DATA_VER || in[2] != DMR_AES_ALG_AES256) {
		return false;
	}
	size_t clen = len - RT4D_DATA_OVERHEAD;
	if (cap < clen) {
		return false;
	}
	uint8_t enc_key[32], mac_key[32], tag[16];
	derive(key, enc_key, mac_key);
	cmac(mac_key, in, 11u + clen, tag);
	uint8_t diff = 0;
	for (uint8_t i = 0; i < RT4D_DATA_TAG_BYTES; i++) {
		diff |= (uint8_t)(tag[i] ^ in[11u + clen + i]);
	}
	if (diff != 0u) {
		return false;
	}
	if (clen) {
		memcpy(out, in + 11, clen);
	}
	ctr(enc_key, in + 3, out, clen);
	if (out_len != NULL) {
		*out_len = clen;
	}
	return true;
}

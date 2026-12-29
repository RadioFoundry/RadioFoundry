// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RSA-2048 signature check (rsa_verify.h). Montgomery multiplication (CIOS) on 32-bit words, least significant first;
// the modulus is read from its big-endian bytes in place, so the scratch is three numbers
#include "support/rsa_verify.h"

#define W	RSA2048_WORDS

// The DigestInfo of SHA-256 (RFC 8017 9.2 note 1)
static const uint8_t digest_info[19] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
					 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };

// Word i of a big-endian number
static uint32_t word(const uint8_t *be, uint32_t i)
{
	const uint8_t *p = be + RSA2048_BYTES - 4u * (i + 1u);
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// a - n when a >= n (or carry is set), in place
static void reduce(uint32_t *a, uint32_t carry, const uint8_t *n)
{
	if (carry == 0u) {
		for (uint32_t i = W; i-- > 0;) {
			const uint32_t m = word(n, i);
			if (a[i] != m) {
				if (a[i] < m) {
					return;
				}
				break;
			}
		}
	}
	uint32_t borrow = 0;
	for (uint32_t i = 0; i < W; i++) {
		const uint64_t d = (uint64_t)a[i] - word(n, i) - borrow;
		a[i] = (uint32_t)d;
		borrow = (uint32_t)(d >> 63);
	}
}

// t = a * b / 2^2048 mod n; t has W + 2 words and is neither a nor b
static void mont(uint32_t *t, const uint32_t *a, const uint32_t *b, const uint8_t *n, uint32_t n0)
{
	for (uint32_t i = 0; i < W + 2u; i++) {
		t[i] = 0;
	}
	for (uint32_t i = 0; i < W; i++) {
		uint64_t c = 0;
		for (uint32_t j = 0; j < W; j++) {
			c += (uint64_t)t[j] + (uint64_t)a[j] * b[i];
			t[j] = (uint32_t)c;
			c >>= 32;
		}
		c += t[W];
		t[W] = (uint32_t)c;
		t[W + 1u] = (uint32_t)(c >> 32);
		const uint32_t m = t[0] * n0;
		c = ((uint64_t)t[0] + (uint64_t)m * word(n, 0)) >> 32;
		for (uint32_t j = 1; j < W; j++) {
			c += (uint64_t)t[j] + (uint64_t)m * word(n, j);
			t[j - 1u] = (uint32_t)c;
			c >>= 32;
		}
		c += t[W];
		t[W - 1u] = (uint32_t)c;
		t[W] = t[W + 1u] + (uint32_t)(c >> 32);
	}
	reduce(t, t[W], n);
}

static void copy(uint32_t *d, const uint32_t *s)
{
	for (uint32_t i = 0; i < W; i++) {
		d[i] = s[i];
	}
}

// Byte i (from the most significant) of the PKCS#1 v1.5 block the signature must open to
static uint8_t expected(uint32_t i, const uint8_t *hash)
{
	const uint32_t pad = RSA2048_BYTES - 3u - sizeof digest_info - 32u;
	if (i == 0u) {
		return 0x00;
	}
	if (i == 1u) {
		return 0x01;
	}
	if (i < 2u + pad) {
		return 0xFF;
	}
	if (i == 2u + pad) {
		return 0x00;
	}
	i -= 3u + pad;
	return i < sizeof digest_info ? digest_info[i] : hash[i - sizeof digest_info];
}

bool rsa2048_verify(const uint8_t n[RSA2048_BYTES], const uint8_t sig[RSA2048_BYTES], const uint8_t hash[32],
		    uint32_t *work)
{
	uint32_t *s = work, *a = work + W, *t = work + 2u * W;
	// A 2048-bit odd modulus (an empty key slot is all zeros), and a signature below it
	if ((n[0] & 0x80u) == 0u || (n[RSA2048_BYTES - 1u] & 1u) == 0u) {
		return false;
	}
	for (uint32_t i = 0; i < W; i++) {
		s[i] = word(sig, i);
	}
	copy(a, s);
	reduce(a, 0, n);
	for (uint32_t i = 0; i < W; i++) {
		if (a[i] != s[i]) {
			return false;
		}
	}
	// -1/n mod 2^32 by Newton's iteration (x = n0 is right to 3 bits for an odd n0)
	const uint32_t n0 = word(n, 0);
	uint32_t inv = n0;
	for (uint32_t k = 0; k < 4u; k++) {
		inv *= 2u - n0 * inv;
	}
	inv = 0u - inv;
	// a = 2^4096 mod n by doubling, then s into the Montgomery form s * 2^2048 mod n
	for (uint32_t i = 0; i < W; i++) {
		a[i] = 0;
	}
	a[0] = 1;
	for (uint32_t k = 0; k < 2u * 8u * RSA2048_BYTES; k++) {
		uint32_t carry = 0;
		for (uint32_t i = 0; i < W; i++) {
			const uint32_t v = a[i];
			a[i] = v << 1 | carry;
			carry = v >> 31;
		}
		reduce(a, carry, n);
	}
	mont(t, s, a, n, inv);
	copy(a, t);
	// s^65537: sixteen squarings, then once more by s (which also leaves the Montgomery form)
	for (uint32_t k = 0; k < 16u; k++) {
		mont(t, a, a, n, inv);
		copy(a, t);
	}
	mont(t, a, s, n, inv);
	// The whole block compared, never parsed: no padding check to get wrong
	uint32_t diff = 0;
	for (uint32_t i = 0; i < RSA2048_BYTES; i++) {
		const uint32_t k = RSA2048_BYTES - 1u - i;
		diff |= (uint32_t)(((t[k / 4u] >> (8u * (k % 4u))) & 0xFFu) ^ expected(i, hash));
	}
	return diff == 0u;
}

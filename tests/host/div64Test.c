// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The firmware's 64-bit division routines (core/support/div64.c) against the host's own division: every pair of edge
// values, and random operands of every width
#include <stdint.h>
#include <stdio.h>
#define __udivmoddi4	t_udivmod
#define __udivdi3	t_udiv
#define __umoddi3	t_umod
#define __divdi3	t_div
#define __moddi3	t_mod
#include "../../core/support/div64.c"

static int failures;
static uint32_t checks;

static void check(uint64_t n, uint64_t d)
{
	uint64_t r = 0;
	int64_t sn = (int64_t)n, sd = (int64_t)d;

	if (d == 0)
		return;
	checks++;
	if (t_udivmod(n, d, &r) != n / d || r != n % d || t_udiv(n, d) != n / d || t_umod(n, d) != n % d) {
		if (failures++ < 10)
			printf("FAIL unsigned %llx / %llx\n", (unsigned long long)n, (unsigned long long)d);
	}
	if (sn == INT64_MIN && sd == -1)
		return;		// undefined in C
	if (t_div(sn, sd) != sn / sd || t_mod(sn, sd) != sn % sd) {
		if (failures++ < 10)
			printf("FAIL signed %lld / %lld\n", (long long)sn, (long long)sd);
	}
}

static uint64_t rng(void)
{
	static uint64_t s = 0x9E3779B97F4A7C15u;

	s ^= s << 13;
	s ^= s >> 7;
	s ^= s << 17;
	return s;
}

int main(void)
{
	static const uint64_t edge[] = { 0, 1, 2, 3, 7, 10, 125, 1000, 65535, 65536, 65537, 1000000, 5832000, 10000000,
					0x7FFFFFFF0000ull, 0xFFFEFFFFFFFFull, 0x80008000FFFFFFFFull, 0x8000FFFFull };
	uint64_t v[64 * 3 + 64 * 3 + sizeof(edge) / sizeof(edge[0])];
	uint32_t k = 0;

	// each power of two and its neighbors, and their negatives
	for (uint32_t b = 0; b < 64; b++) {
		for (int j = -1; j <= 1; j++) {
			v[k++] = (1ull << b) + (uint64_t)j;
			v[k++] = -((1ull << b) + (uint64_t)j);
		}
	}
	for (uint32_t i = 0; i < sizeof(edge) / sizeof(edge[0]); i++)
		v[k++] = edge[i];
	for (uint32_t i = 0; i < k; i++)
		for (uint32_t j = 0; j < k; j++)
			check(v[i], v[j]);
	for (uint32_t i = 0; i < 1000000u; i++) {
		uint64_t w = rng(), n = rng() >> (w & 63u), d = rng() >> ((w >> 8) & 63u);

		check(w & (1u << 16) ? -n : n, w & (1u << 17) ? -d : d);
	}
	printf("div64Test: %u divisions, %d failed\n", (unsigned)checks, failures);
	return failures ? 1 : 0;
}

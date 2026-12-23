// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The compiler's 64-bit division calls, small: these replace the library's, which are built for speed (912 bytes on
// Arm, up to four copies of 0.8 to 0.9 KB on C-SKY). A divisor that fits 32 bits takes three or four divides of the
// core's own, a larger one a loop of 32 steps. Hot code still uses 32-bit math (docs/spec/gotchas.md 13.12).
// Never in LTO (LTO_EXCLUDE): the compiler makes the calls after it has read the code. The host test renames them.
#include <stdint.h>

// One 16-bit digit of a quotient: (*r << 16 | next) / d, *r the remainder. d has its top bit set and *r < d
static uint32_t udiv_digit(uint32_t *r, uint32_t next, uint32_t d)
{
	uint32_t dh = d >> 16, dl = d & 0xFFFFu;
	uint32_t q = *r / dh, rest = *r % dh;	// from the divisor's top half: at most 2 too large

	while (q > 0xFFFFu || q * dl > (rest << 16 | next)) {
		q--;
		rest += dh;
		if (rest > 0xFFFFu)
			break;
	}
	*r = (*r << 16 | next) - q * d;	// modulo 2^32: the result is under d
	return q;
}

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t *rem);

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t *rem)
{
	uint64_t r;

	if (d >> 32) {
		r = n >> 32;	// under d, so the quotient's top half is 0
		n <<= 32;
		for (int i = 0; i < 32; i++) {
			uint32_t top = (uint32_t)(r >> 63);	// the bit a divisor over 2^63 shifts out

			r = (r << 1) | (n >> 63);
			n <<= 1;
			if (top || r >= d) {
				r -= d;
				n |= 1;
			}
		}
	} else {
		uint32_t w = (uint32_t)d, hi = (uint32_t)(n >> 32), qh = 0;

		if (hi >= w) {
			qh = hi / w;
			hi %= w;
		}
		if (hi == 0) {
			r = (uint32_t)n % w;
			n = (uint64_t)qh << 32 | (uint32_t)n / w;
		} else {
			int s = __builtin_clz(w);
			uint64_t v = ((uint64_t)hi << 32 | (uint32_t)n) << s;	// hi < w: nothing is shifted out
			uint32_t c = (uint32_t)(v >> 32), lo = (uint32_t)v;
			uint32_t q = udiv_digit(&c, lo >> 16, w << s) << 16;

			q |= udiv_digit(&c, lo & 0xFFFFu, w << s);
			r = c >> s;
			n = (uint64_t)qh << 32 | q;
		}
	}
	if (rem)
		*rem = r;
	return n;
}

// Arm's calls (__aeabi_uldivmod, __aeabi_ldivmod) are the library's few instructions over __udivmoddi4. The others
// call these, each a copy of the whole division in the library; the linker drops what a radio doesn't use
uint64_t __udivdi3(uint64_t n, uint64_t d);
uint64_t __umoddi3(uint64_t n, uint64_t d);
int64_t __divdi3(int64_t n, int64_t d);
int64_t __moddi3(int64_t n, int64_t d);

static uint64_t mag(int64_t v)
{
	return v < 0 ? -(uint64_t)v : (uint64_t)v;
}

uint64_t __udivdi3(uint64_t n, uint64_t d)
{
	return __udivmoddi4(n, d, 0);
}

uint64_t __umoddi3(uint64_t n, uint64_t d)
{
	uint64_t r;

	(void)__udivmoddi4(n, d, &r);
	return r;
}

int64_t __divdi3(int64_t n, int64_t d)
{
	uint64_t q = __udivmoddi4(mag(n), mag(d), 0);

	return (int64_t)((n < 0) != (d < 0) ? -q : q);
}

int64_t __moddi3(int64_t n, int64_t d)
{
	uint64_t r;

	(void)__udivmoddi4(mag(n), mag(d), &r);
	return (int64_t)(n < 0 ? -r : r);
}

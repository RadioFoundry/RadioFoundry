// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The compiler's 64-bit division calls, small: these replace the library's, which are built for speed (912 bytes on
// Arm, up to four copies of 0.8 to 0.9 KB on C-SKY). A divisor under 65,536 takes four divides of the core's own, any
// other a loop of 64 steps, several times slower than the library: 32-bit math in hot code (docs/spec/gotchas.md 13.12).
// Never in LTO (LTO_EXCLUDE): the compiler makes the calls after it has read the code. The host test renames them.
#include <stdint.h>

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t *rem);

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t *rem)
{
	uint64_t r = 0;

	if (d < 65536u) {
		uint32_t w = (uint32_t)d, c = 0;	// c < w, so c and the next 16 bits fit 32, and a digit fits 16

		for (int i = 0; i < 4; i++) {
			c = (c << 16) | (uint32_t)(n >> 48);
			n = (n << 16) | (c / w);
			c %= w;
		}
		r = c;
	} else {
		for (int i = 0; i < 64; i++) {
			uint32_t top = (uint32_t)(r >> 63);	// the bit a divisor over 2^63 shifts out

			r = (r << 1) | (n >> 63);
			n <<= 1;
			if (top || r >= d) {
				r -= d;
				n |= 1;
			}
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

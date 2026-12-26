// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Quadrature decoding (quadrature.h)
#include "quadrature.h"

#define ILL	2	// both lines changed

// [previous AB << 2 | new AB]: 0 no change, +1 / -1 one step, ILL both lines changed
static const int8_t step_table[16] = {
	//  to: 00    01    10    11
	/* 00 */ 0,    +1,   -1,   ILL,
	/* 01 */ -1,   0,    ILL,  +1,
	/* 10 */ +1,   ILL,  0,    -1,
	/* 11 */ ILL,  -1,   +1,   0,
};

void quad_init(quad_dec_t *q, uint8_t steps, uint8_t rest, uint8_t ab)
{
	q->ab = ab & 3u;
	q->steps = steps == 1 || steps == 4 ? steps : 2;
	q->rest = rest & 0x0Fu;
	q->line = 0;
	q->acc = 0;
	q->last_step = 0;
	q->detents = 0;
	q->transitions = q->illegal = q->reversals = 0;
}

void quad_init_line(quad_dec_t *q, uint8_t line, uint8_t ab)
{
	quad_init(q, 2, QUAD_REST_ALL, ab);	// each line changes once per detent: two steps
	q->line = line & 3u;
}

int8_t quad_sample(quad_dec_t *q, uint8_t ab)
{
	ab &= 3u;
	uint8_t changed = q->ab ^ ab;
	int8_t s = step_table[(q->ab << 2) | ab];
	q->ab = ab;
	if (s == 0)
		return 0;
	if (s == ILL) {
		// A sample was missed: which way is unknown, so nothing is guessed. The steps already summed stay (they were
		// real); at worst the detent the gap fell in is lost. Never a count, so never one backward
		q->illegal++;
		if (q->line == 0)
			return 0;
		// Both lines changed, so the counting line did: a click for certain, taken in the direction of the last step
		q->detents += q->last_step;
		return q->last_step;
	}
	q->transitions++;
	if (q->last_step != 0 && s != q->last_step)
		q->reversals++;
	q->last_step = s;
	if (q->line != 0) {
		// Bounce of the counting line gives a count and a count back, so the total stays right
		if (!(changed & q->line))
			return 0;
		q->detents += s;
		return s;
	}
	if (q->acc > -8 && q->acc < 8)
		q->acc = (int8_t)(q->acc + s);
	if (!(q->rest & (1u << ab)))
		return 0;
	// At a detent position: a whole detent's worth of steps one way counts once; anything less (bounce, a wobble
	// that came back) counts nothing. Either way the count starts over from here
	int8_t d = q->acc >= (int8_t)q->steps ? 1 : q->acc <= -(int8_t)q->steps ? -1 : 0;
	q->acc = 0;
	q->detents += d;
	return d;
}

int8_t quad_take(const quad_dec_t *q, int32_t *taken)
{
	int32_t n = q->detents - *taken;
	n = n > 127 ? 127 : n < -127 ? -127 : n;
	*taken += n;
	return (int8_t)n;
}

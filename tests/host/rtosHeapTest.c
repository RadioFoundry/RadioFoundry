// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RTOS heap's size (core/app/rtos_heap.h RTOS_HEAP_SIZE): with up to RTOS_HEAP_COUNT_MAX blocks, at most one of
// each, every order of taking and freeing them has to fit. A model of the kernel's heap_4 walks every state it can
// reach: the first free piece by address that is big enough, split when more than two headers are left over, joined
// with its neighbors when freed
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "app/rtos_heap.h"

#define HEADER		8u		// heap_4's block header on the radios
#define STATES		100000u
#define SLOTS		(1u << 18)	// the hash table of the states seen

typedef struct {
	uint32_t at[RTOS_HEAP_COUNT_MAX], len[RTOS_HEAP_COUNT_MAX];	// len 0: not held
} state_t;

static state_t seen[STATES];
static uint32_t nseen;
static uint32_t slot[SLOTS];	// a state's index + 1, 0 empty

static bool same(const state_t *a, const state_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		if (a->len[i] != b->len[i] || (a->len[i] != 0 && a->at[i] != b->at[i])) {
			return false;
		}
	}
	return true;
}

// Adds a state not seen yet; false when there is no room for it
static bool add(const state_t *s, uint32_t n)
{
	uint32_t h = 0;
	for (uint32_t i = 0; i < n; i++) {
		h = (h ^ (s->len[i] != 0 ? s->at[i] + 1u : 0u)) * 2654435761u;
		h = (h ^ (h >> 15) ^ s->len[i]) * 2246822519u;
	}
	for (h >>= 14; slot[h] != 0; h = (h + 1u) % SLOTS) {
		if (same(&seen[slot[h] - 1u], s, n)) {
			return true;
		}
	}
	if (nseen == STATES) {
		printf("too many states\n");
		return false;
	}
	seen[nseen++] = *s;
	slot[h] = nseen;
	return true;
}

static bool take(state_t *s, uint32_t n, uint32_t which, uint32_t want, uint32_t heap)
{
	uint32_t from = 0;
	for (;;) {
		uint32_t to = heap, next = heap;	// the free piece from here to the next held block
		for (uint32_t i = 0; i < n; i++) {
			if (s->len[i] != 0 && s->at[i] >= from && s->at[i] < to) {
				to = s->at[i];
				next = s->at[i] + s->len[i];
			}
		}
		if (to - from >= want) {
			s->at[which] = from;
			s->len[which] = to - from - want > 2u * HEADER ? want : to - from;
			return true;
		}
		if (to == heap) {
			return false;
		}
		from = next;
	}
}

// Every state reachable from an empty heap of that many bytes: true when no allocation failed
static bool fits(const uint32_t *want, uint32_t n, uint32_t heap)
{
	nseen = 0;
	memset(slot, 0, sizeof slot);
	(void)add(&(state_t){ 0 }, n);
	for (uint32_t k = 0; k < nseen; k++) {
		for (uint32_t i = 0; i < n; i++) {
			state_t s = seen[k];
			if (s.len[i] != 0) {
				s.len[i] = 0;
			} else if (!take(&s, n, i, want[i], heap)) {
				return false;
			}
			if (!add(&s, n)) {
				return false;
			}
		}
	}
	return true;
}

static int failures;

static void check(const uint32_t *size, uint32_t n)
{
	uint32_t want[RTOS_HEAP_COUNT_MAX], sum = 0, largest = 0;
	for (uint32_t i = 0; i < n; i++) {
		want[i] = RTOS_HEAP_BLOCK(size[i]);
		sum += want[i];
		largest = RTOS_HEAP_MAX(largest, want[i]);
	}
	// what heap_4 has left of the array: the start aligned to 8 (7 bytes at most) and the end marker taken off
	uint32_t usable = (RTOS_HEAP_SIZE(sum, largest, n) - 7u - HEADER) & ~7u;
	if (!fits(want, n, usable)) {
		printf("FAIL %u blocks (%u %u %u %u): %u bytes are too few\n", (unsigned)n, (unsigned)size[0],
		       (unsigned)(n > 1 ? size[1] : 0), (unsigned)(n > 2 ? size[2] : 0), (unsigned)(n > 3 ? size[3] : 0),
		       (unsigned)usable);
		failures++;
	}
}

int main(void)
{
	// the blocks the firmware has today, the FM receive ring (2048) among them, in every combination
	static const uint32_t now[RTOS_HEAP_COUNT_MAX] = { RTOS_HEAP_ZONE_SHARE, RTOS_HEAP_AIR_RAW, RTOS_HEAP_DMR_SOFT, 2048u };
	for (uint32_t set = 1; set < 1u << RTOS_HEAP_COUNT_MAX; set++) {
		uint32_t size[RTOS_HEAP_COUNT_MAX], n = 0;
		for (uint32_t i = 0; i < RTOS_HEAP_COUNT_MAX; i++) {
			if (set & (1u << i)) {
				size[n++] = now[i];
			}
		}
		check(size, n);
	}
	// and other sizes: the formula has to hold when one changes
	uint32_t r = 1;
	for (uint32_t t = 0; t < 300u; t++) {
		uint32_t size[RTOS_HEAP_COUNT_MAX];
		for (uint32_t i = 0; i < RTOS_HEAP_COUNT_MAX; i++) {
			r = r * 1103515245u + 12345u;
			size[i] = 1u + (r >> 16) % (t & 1u ? 4000u : 120u);
		}
		check(size, 2u + t % 3u);
	}
	// the model does find a heap that is too small: the sum alone, for three blocks freed out of order
	static const uint32_t three[3] = { RTOS_HEAP_BLOCK(1024u), RTOS_HEAP_BLOCK(1396u), RTOS_HEAP_BLOCK(1996u) };
	if (fits(three, 3, three[0] + three[1] + three[2])) {
		printf("FAIL the model missed a heap that is too small\n");
		failures++;
	}
	printf("rtosHeapTest: %s\n", failures != 0 ? "FAILED" : "passed");
	return failures != 0;
}

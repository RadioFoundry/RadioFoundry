// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BERT receiver (M17 spec 2.2.0 G.2, docs/spec/m17.md 8.1): sync, a running count across frames, the sliding
// 128-bit window and the resync at 25. The cases are the conformance suite's robust/bert-receive vectors, rebuilt from
// our own generator: the same stretch of sequence, the same error positions, the expected values copied.
#include <stdio.h>
#include <string.h>

#include "m17/m17_bert.h"

static int failures, checks;
#define CHECK(c, ...)                                                                                                  \
	do {                                                                                                         \
		checks++;                                                                                              \
		if (!(c)) {                                                                                            \
			failures++;                                                                                    \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                    \
			printf(__VA_ARGS__);                                                                           \
			printf("\n");                                                                                  \
		}                                                                                                      \
	} while (0)

#define SEQ_MAX 4000

static uint8_t seq[SEQ_MAX];	// one bit per byte

static void make_seq(void)
{
	m17_prbs9_t g;
	uint8_t packed[(SEQ_MAX + 7) / 8];

	m17_prbs9_init(&g);
	m17_prbs9_bits(&g, packed, SEQ_MAX);
	for (int i = 0; i < SEQ_MAX; i++)
		seq[i] = (uint8_t)((packed[i >> 3] >> (7 - (i & 7))) & 1);
}

// Feed bits start..start+frames*197 of the sequence, flipping the positions in flip (positions in the fed stream),
// as whole frames. A frame skipped: its 197 bits are left out of the stream, the sequence jumps.
static void run(m17_bert_count_t *c, int start, int frames, int skip_frame, const int *flip, int nflip)
{
	uint8_t pk[(M17_BERT_BITS + 7) / 8];
	int pos = 0;

	m17_bert_count_init(c);
	for (int f = 0; f < frames; f++) {
		int src = start + f * M17_BERT_BITS;

		if (f == skip_frame)
			continue;
		memset(pk, 0, sizeof pk);
		for (int i = 0; i < M17_BERT_BITS; i++) {
			uint8_t b = seq[src + i];

			for (int k = 0; k < nflip; k++)
				if (flip[k] == pos)
					b ^= 1;
			pos++;
			if (b)
				pk[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
		}
		m17_bert_count_frame(c, pk);
	}
}

static void expect(const char *id, const m17_bert_count_t *c, uint32_t errors)
{
	CHECK(c->synced && c->errors == errors, "%s: synced %u errors %u, want %u", id, c->synced, (unsigned)c->errors,
	      (unsigned)errors);
}

static void test_vectors(void)
{
	m17_bert_count_t c;
	static const int e10[] = { 240, 361, 536, 770, 936, 1173, 1349, 1477, 1668, 1891 };
	static const int e40[] = { 128, 166, 213, 256, 296, 345, 394, 439, 493, 539, 577, 638, 686, 718,
				   770, 819, 863, 895, 939, 1006, 1046, 1080, 1145, 1182, 1228, 1262, 1321, 1376,
				   1421, 1464, 1501, 1549, 1590, 1630, 1677, 1739, 1787, 1829, 1882, 1920 };
	int w[40];

	make_seq();
	run(&c, 0, 4, -1, NULL, 0);
	expect("clean-start", &c, 0);
	run(&c, 1000, 4, -1, NULL, 0);
	expect("clean-joined", &c, 0);
	run(&c, 0, 10, -1, e10, 10);
	expect("errors-10", &c, 10);
	run(&c, 0, 10, -1, e40, 40);
	expect("errors-40", &c, 40);
	// window-24: 24 errors four bits apart from bit 300, then three more 200 bits later; the window never holds 25
	for (int i = 0; i < 24; i++)
		w[i] = 300 + 4 * i;
	w[24] = 600;
	w[25] = 604;
	w[26] = 608;
	run(&c, 0, 6, -1, w, 27);
	expect("window-24", &c, 27);
	// window-25: 28 errors from bit 300; the 25th resyncs, the last three arrive unsynced and are not counted
	for (int i = 0; i < 28; i++)
		w[i] = 300 + 4 * i;
	run(&c, 0, 6, -1, w, 28);
	expect("window-25", &c, 25);
	// window-sliding: 30 errors from bit 340; blocks of 128 would split them and count all 30
	for (int i = 0; i < 30; i++)
		w[i] = 340 + 4 * i;
	run(&c, 0, 6, -1, w, 30);
	expect("window-sliding", &c, 25);
	// dropped-frame: ten frames of eleven, the sequence jumps 197 bits; about half the bits after it are errors until
	// the count reaches 25, the receiver syncs on the new place and nothing after that is wrong
	run(&c, 0, 11, 5, NULL, 0);
	expect("dropped-frame", &c, 25);
}

static void test_edges(void)
{
	m17_bert_count_t c;
	int flip[2];

	make_seq();
	// Unsynced until 18 predictions in a row came true: a clean start syncs within the first frame and counts the rest.
	run(&c, 0, 1, -1, NULL, 0);
	CHECK(c.synced && c.errors == 0 && c.bits > 0, "first frame bits %u", (unsigned)c.bits);
	CHECK(c.bits == M17_BERT_BITS - 27, "sync takes 27 bits, counted %u", (unsigned)c.bits);
	// An error inside the first nine bits does not cost half a frame (the old per-frame relock did)
	flip[0] = 3;
	run(&c, 0, 4, -1, flip, 1);
	CHECK(c.synced && c.errors == 0, "early error: errors %u", (unsigned)c.errors);
	// Two errors 197 bits apart across a frame boundary are two, not relocks
	flip[0] = 300;
	flip[1] = 300 + 197;
	run(&c, 0, 4, -1, flip, 2);
	expect("two errors across frames", &c, 2);
	// A lost frame placed by counting keeps the sequence
	run(&c, 0, 3, -1, NULL, 0);
	m17_bert_count_lost(&c);
	{
		uint8_t pk[(M17_BERT_BITS + 7) / 8];

		memset(pk, 0, sizeof pk);
		for (int i = 0; i < M17_BERT_BITS; i++)
			if (seq[4 * M17_BERT_BITS + i])
				pk[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
		m17_bert_count_frame(&c, pk);
	}
	CHECK(c.synced && c.errors == 0 && c.lost == 1 && c.frames == 4, "lost frame: errors %u lost %u frames %u",
	      (unsigned)c.errors, (unsigned)c.lost, (unsigned)c.frames);
}

int main(void)
{
	test_vectors();
	test_edges();
	printf("m17BertTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}

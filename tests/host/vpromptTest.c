// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Voice prompts (core/radio/vprompt.c, core/dsp/ima_adpcm.c, docs/spec/voice-prompts.md): the ADPCM codec, the pack's
// checks, a sentence read through the ring and decoded (the gaps between phrases, an absent phrase skipped, an odd
// clip), a sentence replaced while it plays, a stop, a dry ring, the sentence builders, and the beep engine playing the
// sentence as its source
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "dsp/ima_adpcm.h"
#include "radio/vprompt.h"
#include "radio/beep.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define AREA_ADDR	0x40000u
#define AREA_SIZE	0x10000u
static uint8_t flash[AREA_SIZE];
static int reads;

static bool rd(uint32_t addr, void *buf, uint32_t len)
{
	reads++;
	if (addr < AREA_ADDR || addr + len > AREA_ADDR + AREA_SIZE) {
		return false;
	}
	memcpy(buf, flash + (addr - AREA_ADDR), len);
	return true;
}

static uint32_t crc32(uint32_t crc, const void *buf, uint32_t len)
{
	const uint8_t *p = buf;
	crc = ~crc;
	while (len-- > 0) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}
	return ~crc;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

// A clip: a tone of hz with a fade, encoded; its PCM as decoded kept for the checks
#define CLIP_MAX	4000
typedef struct {
	uint32_t samples;
	int16_t pcm[CLIP_MAX];		// what a decoder gives back
	uint8_t data[4 + CLIP_MAX / 2];	// header and codes as the pack holds them
} clip_t;

static void make_clip(clip_t *c, uint32_t samples, double hz)
{
	ima_adpcm_t e = { 0, 0 }, d = { 0, 0 };
	c->samples = samples;
	put16(c->data, 0);
	c->data[2] = 0;
	c->data[3] = 0;
	memset(c->data + 4, 0, sizeof(c->data) - 4);
	for (uint32_t i = 0; i < samples; i++) {
		double env = i < 200 ? i / 200.0 : 1.0;
		int16_t s = (int16_t)(20000.0 * env * sin(2.0 * M_PI * hz * i / 8000.0));
		uint8_t code = ima_adpcm_encode(&e, s);
		c->data[4 + i / 2] |= (uint8_t)(i & 1u ? code << 4 : code);
		c->pcm[i] = ima_adpcm_decode(&d, code);
	}
}

static clip_t clips[4];

// A pack of count phrases; clip i at phrase ID ids_at[i] (others absent)
static uint32_t build_pack(uint16_t count, const uint8_t *ids_at, int nclips)
{
	memset(flash, 0xFF, sizeof(flash));
	uint8_t *h = flash;
	memset(h, 0, 32 + 8u * count);
	memcpy(h, "RFVP", 4);
	h[4] = 1;
	h[5] = 1;
	put16(h + 6, 8000);
	put16(h + 8, count);
	uint32_t at = 32 + 8u * count;
	uint32_t data_start = at;
	for (int i = 0; i < nclips; i++) {
		uint32_t bytes = 4 + (clips[i].samples + 1) / 2;
		put32(h + 32 + 8u * ids_at[i], at);
		put32(h + 36 + 8u * ids_at[i], clips[i].samples);
		memcpy(flash + at, clips[i].data, bytes);
		at += bytes;
	}
	put32(h + 12, at);
	put32(h + 16, crc32(0, h + 32, 8u * count));
	put32(h + 20, crc32(0, flash + data_start, at - data_start));
	memcpy(h + 24, "en", 2);
	return at;
}

static void test_codec(void)
{
	ima_adpcm_t e = { 0, 0 }, d = { 0, 0 };
	double err = 0, sig = 0;
	for (int i = 0; i < 8000; i++) {
		int16_t s = (int16_t)(16000.0 * sin(2.0 * M_PI * 440.0 * i / 8000.0));
		uint8_t code = ima_adpcm_encode(&e, s);
		int16_t r = ima_adpcm_decode(&d, code);
		CHECK(code < 16);
		if (i > 100) {
			err += (double)(r - s) * (r - s);
			sig += (double)s * s;
		}
	}
	CHECK(e.pred == d.pred && e.index == d.index);	// the encoder tracks the decoder exactly
	CHECK(10.0 * log10(sig / err) > 20.0);		// a clean tone comes back with over 20 dB SNR
	// The extremes clamp: a full-scale square never overflows
	ima_adpcm_t s2 = { 0, 0 };
	for (int i = 0; i < 400; i++) {
		(void)ima_adpcm_encode(&s2, (i / 40) & 1 ? 32767 : -32768);
		CHECK(s2.index <= IMA_ADPCM_INDEX_MAX);
	}
}

static void test_open(void)
{
	static const uint8_t at[2] = { VP_1, VP_3 };
	build_pack(VP_COUNT, at, 2);
	vprompt_init(rd, crc32, AREA_ADDR, AREA_SIZE);
	CHECK(vprompt_open() && vprompt_present() && vprompt_count() == VP_COUNT);
	vprompt_stats_t st;
	flash[0] = 'X';
	CHECK(!vprompt_open() && !vprompt_present());
	vprompt_get_stats(&st);
	CHECK(st.why == VPROMPT_NO_PACK);
	build_pack(VP_COUNT, at, 2);
	flash[40] ^= 1;			// the table changed under its CRC
	CHECK(!vprompt_open());
	vprompt_get_stats(&st);
	CHECK(st.why == VPROMPT_BAD_TABLE);
	build_pack(VP_COUNT, at, 2);
	flash[4] = 2;			// a later format
	CHECK(!vprompt_open());
	vprompt_get_stats(&st);
	CHECK(st.why == VPROMPT_BAD_HEADER);
	build_pack(VP_COUNT, at, 2);
	put32(flash + 12, AREA_SIZE + 1);	// longer than the area
	CHECK(!vprompt_open());
	vprompt_init(rd, crc32, AREA_ADDR, 0);
	CHECK(!vprompt_open());
	vprompt_get_stats(&st);
	CHECK(st.why == VPROMPT_NO_AREA);
}

// Run the sentence to its end as the two tasks would: a service, then a block, until the source says it's done
static int play(int16_t *out, int max, int blocks_between_service)
{
	int n = 0;
	for (int b = 0; b < 10000; b++) {
		if (b % blocks_between_service == 0) {
			vprompt_service();
		}
		int16_t blk[160] = { 0 };
		bool more = vprompt_pull(blk, 160, 32768);
		for (int i = 0; i < 160 && n < max; i++) {
			out[n++] = blk[i];
		}
		if (!more) {
			return n;
		}
	}
	return -1;
}

static int16_t heard[40000];

// Where the clip's samples sit in what was heard: the first non-silent sample from 'from'
static bool matches(const int16_t *got, const clip_t *c)
{
	return memcmp(got, c->pcm, c->samples * sizeof(int16_t)) == 0;
}

// What a dry ring may do: the sentence (clip 2, gap, clip 0, gap, clip 1) with only silence added, never a sample lost
// or moved
static bool heard_with_gaps(const int16_t *got, int n)
{
	static int16_t want[20000];
	int w = 0;
	const int order[3] = { 2, 0, 1 };
	for (int c = 0; c < 3; c++) {
		if (c > 0) {
			memset(want + w, 0, VPROMPT_GAP_SAMPLES * sizeof(int16_t));
			w += (int)VPROMPT_GAP_SAMPLES;
		}
		memcpy(want + w, clips[order[c]].pcm, clips[order[c]].samples * sizeof(int16_t));
		w += (int)clips[order[c]].samples;
	}
	int j = 0;
	for (int i = 0; i < n; i++) {
		if (j < w && got[i] == want[j]) {
			j++;
		} else if (got[i] != 0) {
			return false;
		}
	}
	return j == w;
}

static void test_sentence(void)
{
	make_clip(&clips[0], 1601, 500.0);	// odd: its last byte's high nibble unused
	make_clip(&clips[1], 2400, 700.0);
	make_clip(&clips[2], 800, 900.0);
	static const uint8_t at[3] = { VP_1, VP_3, VP_CHANNEL };
	build_pack(VP_COUNT, at, 3);
	vprompt_init(rd, crc32, AREA_ADDR, AREA_SIZE);
	CHECK(vprompt_open());

	// "channel one two three": two is absent and skipped, a gap between each spoken phrase
	uint8_t s[VPROMPT_SENTENCE_MAX];
	uint8_t n = vprompt_put(s, 0, sizeof(s), VP_CHANNEL);
	n = vprompt_put_digits(s, n, sizeof(s), 123);
	CHECK(n == 4 && s[1] == VP_1 && s[2] == VP_2 && s[3] == VP_3);
	vprompt_stats_t before, after;
	vprompt_get_stats(&before);
	vprompt_say(s, n);
	CHECK(vprompt_waiting());
	CHECK(vprompt_begin() && !vprompt_waiting());
	int got = play(heard, (int)(sizeof(heard) / sizeof(heard[0])), 1);
	vprompt_get_stats(&after);
	uint32_t want = clips[2].samples + VPROMPT_GAP_SAMPLES + clips[0].samples + VPROMPT_GAP_SAMPLES + clips[1].samples;
	CHECK(got >= (int)want && got <= (int)want + 160);
	CHECK(matches(heard, &clips[2]));
	CHECK(heard[clips[2].samples] == 0 && heard[clips[2].samples + VPROMPT_GAP_SAMPLES - 1] == 0);
	CHECK(matches(heard + clips[2].samples + VPROMPT_GAP_SAMPLES, &clips[0]));
	CHECK(matches(heard + clips[2].samples + 2 * VPROMPT_GAP_SAMPLES + clips[0].samples, &clips[1]));
	CHECK(after.skipped == before.skipped + 1 && after.sentences == before.sentences + 1);
	CHECK(!vprompt_active());

	// A service only every eighth block (1280 samples, more than the ring's 1024): the ring runs dry, silence fills
	// in, and nothing is lost or reordered
	vprompt_say(s, n);
	CHECK(vprompt_begin());
	int got2 = play(heard, (int)(sizeof(heard) / sizeof(heard[0])), 8);
	vprompt_get_stats(&after);
	CHECK(got2 > got);
	CHECK(after.underruns > 0);
	CHECK(heard_with_gaps(heard, got2));

	// Replaced while it plays: the new sentence from its own start, nothing of the old one after
	uint8_t s2[1] = { VP_3 };
	vprompt_say(s, n);
	CHECK(vprompt_begin());
	vprompt_service();
	int16_t blk[160] = { 0 };
	CHECK(vprompt_pull(blk, 160, 32768));
	vprompt_say(s2, 1);
	CHECK(vprompt_begin());
	int got3 = play(heard, (int)(sizeof(heard) / sizeof(heard[0])), 1);
	CHECK(got3 >= (int)clips[1].samples && got3 <= (int)clips[1].samples + 160);	// the last block may find only the end
	CHECK(matches(heard, &clips[1]));

	// A stop ends it at the next block
	vprompt_say(s, n);
	CHECK(vprompt_begin());
	CHECK(vprompt_pull(blk, 160, 32768));
	vprompt_stop();
	CHECK(!vprompt_pull(blk, 160, 32768));
	CHECK(!vprompt_active());

	// Nothing waiting, or a sentence of absent phrases only
	CHECK(!vprompt_begin());
	uint8_t s3[2] = { VP_9, VP_ZONE };
	vprompt_say(s3, 2);
	CHECK(vprompt_begin());
	CHECK(!vprompt_pull(blk, 160, 32768) || !vprompt_pull(blk, 160, 32768));

	// No pack: nothing starts
	flash[0] = 0xFF;
	CHECK(!vprompt_open());
	vprompt_say(s, n);
	CHECK(!vprompt_begin() && !vprompt_waiting());
}

static void test_builders(void)
{
	uint8_t s[VPROMPT_SENTENCE_MAX];
	uint8_t n = vprompt_put_mhz(s, 0, sizeof(s), 145012500u);
	static const uint8_t f1[] = { VP_1, VP_4, VP_5, VP_POINT, VP_0, VP_1, VP_2, VP_5 };
	CHECK(n == sizeof(f1) && memcmp(s, f1, n) == 0);
	n = vprompt_put_mhz(s, 0, sizeof(s), 446000000u);
	CHECK(n == 3 && s[0] == VP_4 && s[1] == VP_4 && s[2] == VP_6);
	n = vprompt_put_mhz(s, 0, sizeof(s), 433500000u);
	CHECK(n == 5 && s[3] == VP_POINT && s[4] == VP_5);
	n = vprompt_put_digits(s, 0, sizeof(s), 0);
	CHECK(n == 1 && s[0] == VP_0);
	n = vprompt_put_digits(s, 0, 2, 4567);	// never past max
	CHECK(n == 2 && s[0] == VP_4 && s[1] == VP_5);
	CHECK(vprompt_put(s, 2, 2, VP_ZONE) == 2);
}

static bool fake_start(audio_block_cb_t cb, void *ctx)
{
	(void)cb;
	(void)ctx;
	return true;
}

static void fake_stop(void)
{
}

// The beep engine plays the sentence on a voice stream (shared) through beep_mix, and ends the pattern with it
static void test_beep_source(void)
{
	static const uint8_t at[1] = { VP_ZONE };
	make_clip(&clips[0], 1000, 600.0);
	build_pack(VP_COUNT, at, 1);
	vprompt_init(rd, crc32, AREA_ADDR, AREA_SIZE);
	CHECK(vprompt_open());
	static const hal_audio_t aud = { .start = fake_start, .stop = fake_stop };
	beep_init(&aud);
	uint8_t s[1] = { VP_ZONE };
	vprompt_say(s, 1);
	CHECK(vprompt_begin());
	beep_play_source(vprompt_pull, 50, true);
	CHECK(beep_busy());
	int loud = 0, blocks = 0;
	for (int b = 0; b < 50 && (beep_busy() || b == 0); b++) {
		int16_t blk[AUDIO_BLOCK_SAMPLES] = { 0 };
		vprompt_service();
		(void)beep_mix(blk);
		blocks++;
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			loud = abs(blk[i]) > loud ? abs(blk[i]) : loud;
		}
	}
	CHECK(!beep_busy());
	CHECK(blocks >= 7 && blocks <= 9);		// 1000 samples: seven blocks and the one that finds the end
	CHECK(loud > 5000 && loud < 20000);		// level 50: about half of the clip's 20000 peak
}

// A pack tools/voice_pack.py built (`voice_pack.py vectors out/vp`): it opens, and its phrase 3 plays exactly the
// samples the tool's own decoder gives. A sentence whose first phrase is absent starts with no gap
static void test_tool_pack(void)
{
	FILE *f = fopen("out/vp/vp_test.rfvp", "rb");
	FILE *g = fopen("out/vp/vp_test_3.pcm", "rb");
	CHECK(f != NULL && g != NULL);
	if (f == NULL || g == NULL) {
		return;
	}
	memset(flash, 0xFF, sizeof(flash));
	size_t n = fread(flash, 1, sizeof(flash), f);
	static int16_t want[4000];
	size_t w = fread(want, sizeof(int16_t), 4000, g);
	fclose(f);
	fclose(g);
	CHECK(n > 32 && w > 0);
	vprompt_init(rd, crc32, AREA_ADDR, AREA_SIZE);
	CHECK(vprompt_open() && vprompt_count() == VP_COUNT);
	uint8_t s[2] = { VP_2, VP_3 };		// phrase 2 is absent from the vectors' pack
	vprompt_say(s, 2);
	CHECK(vprompt_begin());
	int got = play(heard, (int)(sizeof(heard) / sizeof(heard[0])), 1);
	CHECK(got >= (int)w && got <= (int)w + 160);
	CHECK(memcmp(heard, want, w * sizeof(int16_t)) == 0);
}

int main(void)
{
	test_codec();
	test_open();
	test_sentence();
	test_builders();
	test_beep_source();
	test_tool_pack();
	printf("vpromptTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}

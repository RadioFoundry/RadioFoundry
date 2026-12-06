// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Voice prompts (vprompt.h, docs/spec/voice-prompts.md)
#include "config.h"
#if CONFIG_VOICE_PROMPTS	// the whole file
#include <string.h>
#include "radio/vprompt.h"
#include "dsp/ima_adpcm.h"

#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

#define MAGIC		0x50564652u	// "RFVP" little endian
#define FORMAT		1u
#define CODEC_IMA4	1u
#define COUNT_MAX	1024u		// a sane table (the phrase list is far shorter)
#define SEGS		8u		// a power of two
#define READ_CHUNK	64u		// bytes per flash read
#define BUDGET		(VPROMPT_RING)	// bytes moved per service call at most

enum { SEG_NONE, SEG_CLIP, SEG_GAP };

typedef struct {
	uint8_t kind;
	uint8_t index;		// the clip's first step index
	int16_t pred;		// and predictor
	uint32_t samples;
} seg_t;

static vprompt_read_fn rd;
static vprompt_crc_fn crcf;
static uint32_t area_addr, area_size;
static bool present;
static uint16_t count;
static uint32_t length;
static vprompt_stats_t stats;

// The mailbox (vprompt_say): two buffers alternate, so the one the radio task copies is never the one being written
static uint8_t say_ids[2][VPROMPT_SENTENCE_MAX];
static uint8_t say_n[2];
static uint8_t say_slot;
static uint8_t say_seq, taken_seq;

// The producer's sentence (radio task)
static uint8_t ids[VPROMPT_SENTENCE_MAX];
static uint8_t n_ids, next_id;
static uint32_t clip_addr, clip_left;	// the clip's bytes still to move into the ring
static bool reading;			// a sentence is being read
static bool spoke;			// a phrase of it is queued: the next one gets a gap first

// Between the two tasks. Indices run free (uint16_t), masked into the arrays
static uint8_t ring[VPROMPT_RING];
static seg_t segs[SEGS];
static uint16_t head, tail;		// ring: producer, consumer
static uint16_t seg_head, seg_tail;
static uint8_t gen;			// a new sentence: the consumer drops what was queued before it
static uint16_t rst_head, rst_seg_head;	// where the new sentence's bytes and segments start
static uint8_t end_gen = 0xFF;		// the sentence whose every byte is queued

// The consumer's state (audio task)
static uint8_t c_gen = 0xFF;
static seg_t cur;
static ima_adpcm_t dec;
static uint8_t held;			// the byte whose high nibble comes next
static bool high;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

void vprompt_init(vprompt_read_fn read, vprompt_crc_fn crc, uint32_t addr, uint32_t size)
{
	rd = read;
	crcf = crc;
	area_addr = addr;
	area_size = size;
	present = false;
}

static bool fail(vprompt_why_t why)
{
	present = false;
	stats.bad++;
	stats.why = (uint8_t)why;
	return false;
}

bool vprompt_open(void)
{
	if (rd == NULL || area_size < VPROMPT_HEADER_LEN) {
		return fail(VPROMPT_NO_AREA);
	}
	uint8_t h[VPROMPT_HEADER_LEN];
	if (!rd(area_addr, h, sizeof(h))) {
		return fail(VPROMPT_READ_FAIL);
	}
	if (rd32(h) != MAGIC) {
		return fail(VPROMPT_NO_PACK);
	}
	uint16_t n = rd16(h + 8);
	uint32_t len = rd32(h + 12);
	uint32_t table_end = VPROMPT_HEADER_LEN + 8u * n;
	if (h[4] != FORMAT || h[5] != CODEC_IMA4 || rd16(h + 6) != VPROMPT_RATE || n == 0 || n > COUNT_MAX ||
	    len > area_size || table_end > len) {
		return fail(VPROMPT_BAD_HEADER);
	}
	uint32_t crc = 0;
	uint8_t buf[READ_CHUNK];
	for (uint32_t a = VPROMPT_HEADER_LEN; a < table_end; a += READ_CHUNK) {
		uint32_t k = table_end - a < READ_CHUNK ? table_end - a : READ_CHUNK;
		if (!rd(area_addr + a, buf, k)) {
			return fail(VPROMPT_READ_FAIL);
		}
		crc = crcf != NULL ? crcf(crc, buf, k) : 0;
	}
	if (crcf != NULL && crc != rd32(h + 16)) {
		return fail(VPROMPT_BAD_TABLE);
	}
	count = n;
	length = len;
	present = true;
	stats.opens++;
	stats.why = VPROMPT_OK;
	return true;
}

bool vprompt_present(void)
{
	return present;
}

uint16_t vprompt_count(void)
{
	return present ? count : 0;
}

void vprompt_say(const uint8_t *p, uint8_t n)
{
	uint8_t slot = (uint8_t)(LOAD(say_slot) ^ 1u);
	if (n > VPROMPT_SENTENCE_MAX) {
		n = VPROMPT_SENTENCE_MAX;
	}
	memcpy(say_ids[slot], p, n);
	say_n[slot] = n;
	STORE(say_slot, slot);
	STORE(say_seq, (uint8_t)(LOAD(say_seq) + 1u));
}

bool vprompt_waiting(void)
{
	return LOAD(say_seq) != taken_seq;
}

// A new sentence (or none): what the consumer still holds of the old one is dropped when it next looks
static void restart(void)
{
	rst_head = head;
	rst_seg_head = seg_head;
	STORE(gen, (uint8_t)(gen + 1u));
	clip_left = 0;
	next_id = 0;
	spoke = false;
}

bool vprompt_begin(void)
{
	if (!vprompt_waiting()) {
		return false;
	}
	taken_seq = LOAD(say_seq);
	uint8_t slot = LOAD(say_slot);
	n_ids = say_n[slot];
	memcpy(ids, say_ids[slot], n_ids);
	if (!present || n_ids == 0) {
		return false;
	}
	restart();
	reading = true;
	stats.sentences++;
	vprompt_service();	// the first bytes now: the stream starts right after
	return true;
}

void vprompt_stop(void)
{
	if (!reading && LOAD(end_gen) == gen) {
		return;
	}
	reading = false;
	n_ids = 0;
	restart();
	STORE(end_gen, gen);
}

bool vprompt_active(void)
{
	return reading;
}

static bool push_seg(uint8_t kind, int16_t pred, uint8_t index, uint32_t samples)
{
	if ((uint16_t)(seg_head - LOAD(seg_tail)) >= SEGS) {
		return false;
	}
	segs[seg_head & (SEGS - 1u)] = (seg_t){ .kind = kind, .index = index, .pred = pred, .samples = samples };
	STORE(seg_head, (uint16_t)(seg_head + 1u));
	return true;
}

// The next phrase present in the pack: its segment queued and its bytes due. False when the sentence is done (or the
// segment queue is full: try again next poll)
static bool next_clip(void)
{
	while (next_id < n_ids) {
		if ((uint16_t)(seg_head - LOAD(seg_tail)) >= SEGS - 1u) {
			return false;	// room for a gap and the clip
		}
		uint8_t id = ids[next_id];
		uint8_t e[8], c[4];
		uint32_t off = 0, samples = 0;
		if (id < count && rd(area_addr + VPROMPT_HEADER_LEN + 8u * id, e, sizeof(e))) {
			off = rd32(e);
			samples = rd32(e + 4);
		}
		uint32_t bytes = (samples + 1u) / 2u;
		if (samples == 0 || off < VPROMPT_HEADER_LEN + 8u * count || off + 4u + bytes > length ||
		    !rd(area_addr + off, c, sizeof(c)) || c[2] > IMA_ADPCM_INDEX_MAX) {
			stats.skipped++;
			next_id++;
			continue;
		}
		if (spoke) {
			(void)push_seg(SEG_GAP, 0, 0, VPROMPT_GAP_SAMPLES);
		}
		(void)push_seg(SEG_CLIP, (int16_t)rd16(c), c[2], samples);
		spoke = true;
		clip_addr = area_addr + off + 4u;
		clip_left = bytes;
		next_id++;
		return true;
	}
	return false;
}

void vprompt_service(void)
{
	if (!reading) {
		return;
	}
	uint32_t budget = BUDGET;
	uint8_t buf[READ_CHUNK];
	while (budget > 0) {
		if (clip_left == 0) {
			if (next_id >= n_ids) {
				reading = false;
				STORE(end_gen, gen);	// every byte queued: the consumer ends when it has played them
				return;
			}
			if (!next_clip()) {
				if (next_id >= n_ids && clip_left == 0) {
					continue;	// the rest were absent: done
				}
				return;			// the segment queue is full
			}
			continue;
		}
		uint32_t room = VPROMPT_RING - (uint16_t)(head - LOAD(tail));
		uint32_t k = clip_left < room ? clip_left : room;
		k = k < READ_CHUNK ? k : READ_CHUNK;
		k = k < budget ? k : budget;
		if (k == 0) {
			return;		// the ring is full
		}
		if (!rd(clip_addr, buf, k)) {
			vprompt_stop();
			return;
		}
		for (uint32_t i = 0; i < k; i++) {
			ring[(uint16_t)(head + i) & (VPROMPT_RING - 1u)] = buf[i];
		}
		STORE(head, (uint16_t)(head + k));
		clip_addr += k;
		clip_left -= k;
		budget -= k;
	}
}

bool vprompt_pull(int16_t *spk, unsigned n, int32_t amp_q15)
{
	uint8_t g = LOAD(gen);
	if (g != c_gen) {
		// A new sentence (or a stop): skip to where it starts. rst_* are written before gen
		STORE(tail, LOAD(rst_head));
		STORE(seg_tail, LOAD(rst_seg_head));
		cur.kind = SEG_NONE;
		high = false;
		STORE(c_gen, g);
	}
	bool dry = false;
	for (unsigned k = 0; k < n; k++) {
		if (cur.kind == SEG_NONE) {
			uint16_t st = seg_tail;
			if (st == LOAD(seg_head)) {
				if (LOAD(end_gen) == c_gen) {
					return false;	// played to the end
				}
				dry = true;
				continue;		// not read yet: silence
			}
			cur = segs[st & (SEGS - 1u)];
			STORE(seg_tail, (uint16_t)(st + 1u));
			dec.pred = cur.pred;
			dec.index = cur.index;
			high = false;
		}
		int32_t v = 0;
		if (cur.kind == SEG_CLIP) {
			uint8_t code;
			if (high) {
				code = held >> 4;
				high = false;
			} else {
				uint16_t t = tail;
				if (t == LOAD(head)) {
					dry = true;
					continue;	// the ring ran dry: silence until it fills
				}
				held = ring[t & (VPROMPT_RING - 1u)];
				STORE(tail, (uint16_t)(t + 1u));
				code = held & 0x0Fu;
				high = true;
			}
			v = ima_adpcm_decode(&dec, code);
		}
		if (--cur.samples == 0) {
			cur.kind = SEG_NONE;	// an odd clip leaves its last high nibble unused: its byte is taken
		}
		int32_t out = spk[k] + ((v * amp_q15) >> 15);
		spk[k] = (int16_t)(out > 32767 ? 32767 : out < -32768 ? -32768 : out);
	}
	if (dry) {
		stats.underruns++;
	}
	return true;
}

uint8_t vprompt_put(uint8_t *p, uint8_t at, uint8_t max, uint8_t id)
{
	if (at < max) {
		p[at++] = id;
	}
	return at;
}

uint8_t vprompt_put_digits(uint8_t *p, uint8_t at, uint8_t max, uint32_t value)
{
	char d[10];
	uint8_t n = 0;
	do {
		d[n++] = (char)(value % 10u);
		value /= 10u;
	} while (value != 0 && n < sizeof(d));
	while (n > 0) {
		at = vprompt_put(p, at, max, (uint8_t)(VP_0 + d[--n]));
	}
	return at;
}

uint8_t vprompt_put_mhz(uint8_t *p, uint8_t at, uint8_t max, uint32_t hz)
{
	at = vprompt_put_digits(p, at, max, hz / 1000000u);
	uint32_t frac = (hz % 1000000u) / 10u;	// five places
	if (frac == 0) {
		return at;
	}
	at = vprompt_put(p, at, max, VP_POINT);
	uint32_t div = 10000u;
	while (frac != 0) {
		at = vprompt_put(p, at, max, (uint8_t)(VP_0 + frac / div));
		frac %= div;
		div /= 10u;
	}
	return at;
}

void vprompt_get_stats(vprompt_stats_t *out)
{
	*out = stats;
}

#endif

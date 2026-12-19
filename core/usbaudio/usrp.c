// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// USRP voice-over-UDP framing and the radio side's link state (usrp.h, docs/spec/usb-audio.md 4.2)
#include "usrp.h"

#include <string.h>

#ifndef USRP_SAMPLES_BIG_ENDIAN
#define USRP_SAMPLES_BIG_ENDIAN	0
#endif

#define SEQ_RESTART		32	// a sequence number this far behind is a restarted peer, not a late frame

static const uint8_t magic[4] = { 'U', 'S', 'R', 'P' };

#if USRP_ULAW
// --- G.711 mu-law ---

#define ULAW_BIAS	132
#define ULAW_CLIP	32635

uint8_t usrp_ulaw_encode(int16_t pcm)
{
	int32_t mag = pcm;
	uint8_t sign = 0;
	if (mag < 0) {
		mag = -mag;
		sign = 0x80;
	}
	if (mag > ULAW_CLIP) {
		mag = ULAW_CLIP;
	}
	mag += ULAW_BIAS;
	// Segment: the highest set bit among 14..7
	uint8_t seg = 7;
	for (int32_t bit = 0x4000; seg > 0 && (mag & bit) == 0; bit >>= 1) {
		seg--;
	}
	uint8_t mant = (uint8_t)((mag >> (seg + 3)) & 0x0F);
	return (uint8_t)~(sign | (uint8_t)(seg << 4) | mant);
}

int16_t usrp_ulaw_decode(uint8_t code)
{
	code = (uint8_t)~code;
	uint8_t seg = (code >> 4) & 7u;
	int32_t mag = ((((int32_t)code & 0x0F) << 3) + ULAW_BIAS) << seg;
	mag -= ULAW_BIAS;
	return (int16_t)((code & 0x80) ? -mag : mag);
}
#endif

// --- IMA / DVI ADPCM ---

#if USRP_ADPCM
static const int16_t ima_step[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
	118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
	6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
	32767,
};
static const int8_t ima_index[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

// One code into the state: the decoder, and the encoder's copy of it, so both stay in step
static int16_t adpcm_update(usrp_adpcm_t *st, uint8_t code)
{
	int32_t step = ima_step[st->index];
	int32_t diff = step >> 3;
	if (code & 4) {
		diff += step;
	}
	if (code & 2) {
		diff += step >> 1;
	}
	if (code & 1) {
		diff += step >> 2;
	}
	int32_t p = st->predictor + ((code & 8) ? -diff : diff);
	st->predictor = (int16_t)(p > 32767 ? 32767 : p < -32768 ? -32768 : p);
	int32_t i = st->index + ima_index[code & 7];
	st->index = (uint8_t)(i < 0 ? 0 : i > 88 ? 88 : i);
	return st->predictor;
}

static uint8_t adpcm_code(usrp_adpcm_t *st, int16_t s)
{
	int32_t diff = s - st->predictor;
	uint8_t code = 0;
	if (diff < 0) {
		code = 8;
		diff = -diff;
	}
	int32_t step = ima_step[st->index];
	for (uint8_t bit = 4; bit != 0; bit >>= 1) {
		if (diff >= step) {
			code |= bit;
			diff -= step;
		}
		step >>= 1;
	}
	adpcm_update(st, code);
	return code;
}

void usrp_adpcm_encode(usrp_adpcm_t *st, const int16_t *pcm, size_t n, uint8_t *out)
{
	if (st->index > 88) {
		st->index = 88;	// a caller's state: keep the table read in bounds, as the decoder clamps it
	}
	for (size_t i = 0; i + 1 < n; i += 2) {
		uint8_t lo = adpcm_code(st, pcm != NULL ? pcm[i] : 0);
		out[i / 2] = (uint8_t)(lo | (adpcm_code(st, pcm != NULL ? pcm[i + 1] : 0) << 4));
	}
}

void usrp_adpcm_decode(usrp_adpcm_t *st, const uint8_t *in, size_t n, int16_t *pcm)
{
	if (st->index > 88) {
		st->index = 88;	// from the wire: keep the table read in bounds
	}
	for (size_t i = 0; i + 1 < n; i += 2) {
		pcm[i] = adpcm_update(st, in[i / 2] & 0x0F);
		pcm[i + 1] = adpcm_update(st, in[i / 2] >> 4);
	}
}
#endif

// --- framing ---

static void put32be(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint32_t get32be(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void put_sample(uint8_t *p, int16_t s)
{
	uint16_t u = (uint16_t)s;
#if USRP_SAMPLES_BIG_ENDIAN
	p[0] = (uint8_t)(u >> 8);
	p[1] = (uint8_t)u;
#else
	p[0] = (uint8_t)u;
	p[1] = (uint8_t)(u >> 8);
#endif
}

static int16_t get_sample(const uint8_t *p)
{
#if USRP_SAMPLES_BIG_ENDIAN
	return (int16_t)(uint16_t)(((uint16_t)p[0] << 8) | p[1]);
#else
	return (int16_t)(uint16_t)(((uint16_t)p[1] << 8) | p[0]);
#endif
}

size_t usrp_pack(uint8_t *out, size_t cap, const usrp_header_t *h, const int16_t *pcm)
{
	return usrp_pack_adpcm(out, cap, h, pcm, NULL);
}

size_t usrp_pack_adpcm(uint8_t *out, size_t cap, const usrp_header_t *h, const int16_t *pcm, usrp_adpcm_t *st)
{
	size_t len = USRP_HEADER_LEN;
	if (h->type == USRP_TYPE_VOICE) {
		len = USRP_VOICE_LEN;
#if USRP_ULAW
	} else if (h->type == USRP_TYPE_VOICE_ULAW) {
		len = USRP_ULAW_LEN;
#endif
#if USRP_ADPCM
	} else if (h->type == USRP_TYPE_VOICE_ADPCM) {
		len = USRP_ADPCM_LEN;
#endif
	}
	if (cap < len) {
		return 0;
	}
	memcpy(out, magic, 4);
	put32be(out + 4, h->seq);
	put32be(out + 8, h->memory);
	put32be(out + 12, h->keyup ? 1u : 0u);
	put32be(out + 16, h->talkgroup);
	put32be(out + 20, h->type);
	put32be(out + 24, h->mpxid);
	put32be(out + 28, 0);
	uint8_t *p = out + USRP_HEADER_LEN;
#if USRP_ADPCM
	if (h->type == USRP_TYPE_VOICE_ADPCM) {
		usrp_adpcm_t rest = { 0, 0 };
		if (st == NULL) {
			st = &rest;
		}
		bool silent = true;
		for (int i = 0; pcm != NULL && silent && i < USRP_FRAME_SAMPLES; i++) {
			silent = pcm[i] == 0;
		}
		if (silent) {
			*st = rest;	// a frame of silence is coded from rest, so it decodes to exact zeros
		}
		p[0] = (uint8_t)(uint16_t)st->predictor;
		p[1] = (uint8_t)((uint16_t)st->predictor >> 8);
		p[2] = st->index;
		p[3] = 0;
		usrp_adpcm_encode(st, pcm, USRP_FRAME_SAMPLES, p + USRP_ADPCM_STATE);
		return len;
	}
#else
	(void)st;
#endif
	for (int i = 0; len > USRP_HEADER_LEN && i < USRP_FRAME_SAMPLES; i++) {
		int16_t s = pcm != NULL ? pcm[i] : 0;
#if USRP_ULAW
		if (h->type == USRP_TYPE_VOICE) {
			put_sample(p + 2 * i, s);
		} else {
			p[i] = usrp_ulaw_encode(s);
		}
#else
		put_sample(p + 2 * i, s);
#endif
	}
	return len;
}

usrp_parse_t usrp_parse(const uint8_t *buf, size_t len, usrp_header_t *h, int16_t *pcm, size_t *samples)
{
	*samples = 0;
	if (len < USRP_HEADER_LEN) {
		return USRP_PARSE_SHORT;
	}
	if (memcmp(buf, magic, 4) != 0) {
		return USRP_PARSE_MAGIC;
	}
	h->seq = get32be(buf + 4);
	h->memory = get32be(buf + 8);
	h->keyup = get32be(buf + 12) != 0;
	h->talkgroup = get32be(buf + 16);
	h->type = get32be(buf + 20);
	h->mpxid = get32be(buf + 24);
	const uint8_t *p = buf + USRP_HEADER_LEN;
	if (h->type == USRP_TYPE_VOICE) {
		// Exactly one frame. Some senders put a keyup-0 header with no samples at the end of a transmission
		if (len == USRP_HEADER_LEN) {
			return USRP_PARSE_OK;
		}
		if (len != USRP_VOICE_LEN) {
			return USRP_PARSE_LENGTH;
		}
		for (int i = 0; pcm != NULL && i < USRP_FRAME_SAMPLES; i++) {
			pcm[i] = get_sample(p + 2 * i);
		}
		*samples = USRP_FRAME_SAMPLES;
#if USRP_ULAW
	} else if (h->type == USRP_TYPE_VOICE_ULAW) {
		if (len == USRP_HEADER_LEN) {
			return USRP_PARSE_OK;
		}
		if (len != USRP_ULAW_LEN) {
			return USRP_PARSE_LENGTH;
		}
		for (int i = 0; pcm != NULL && i < USRP_FRAME_SAMPLES; i++) {
			pcm[i] = usrp_ulaw_decode(p[i]);
		}
		*samples = USRP_FRAME_SAMPLES;
#else
	} else if (h->type == USRP_TYPE_VOICE_ULAW) {
		return USRP_PARSE_FORM;
#endif
#if USRP_ADPCM
	} else if (h->type == USRP_TYPE_VOICE_ADPCM) {
		if (len == USRP_HEADER_LEN) {
			return USRP_PARSE_OK;
		}
		if (len != USRP_ADPCM_LEN) {
			return USRP_PARSE_LENGTH;
		}
		if (pcm != NULL) {
			usrp_adpcm_t st = { (int16_t)(uint16_t)(p[0] | (p[1] << 8)), p[2] };
			usrp_adpcm_decode(&st, p + USRP_ADPCM_STATE, USRP_FRAME_SAMPLES, pcm);
		}
		*samples = USRP_FRAME_SAMPLES;
#endif
	}
	return USRP_PARSE_OK;
}

// --- link state ---

void usrp_link_init(usrp_link_t *l, const usrp_link_cfg_t *cfg)
{
	memset(l, 0, sizeof *l);
	l->cfg.keyup_timeout_ms = USRP_KEYUP_TIMEOUT_MS;
	l->cfg.tx_max_ms = USRP_TX_MAX_MS;
	if (cfg != NULL) {
		l->cfg = *cfg;
		if (l->cfg.keyup_timeout_ms == 0) {
			l->cfg.keyup_timeout_ms = USRP_KEYUP_TIMEOUT_MS;	// the watchdog can't be turned off
		}
	}
}

usrp_event_t usrp_link_rx(usrp_link_t *l, const uint8_t *buf, size_t len, uint32_t now_ms, int16_t *pcm, bool *voice)
{
	usrp_header_t h;
	size_t samples;
	if (voice != NULL) {
		*voice = false;
	}
	if (usrp_parse(buf, len, &h, pcm, &samples) != USRP_PARSE_OK) {
		l->stats.bad++;
		return USRP_EV_NONE;
	}
	// After the keyup watchdog's silence a frame starts a new stream: a client restarted at 0, or another peer, isn't
	// late, however close its numbers are to the last stream's
	if (l->have_seq && usrp_since(now_ms, l->last_rx_ms) < l->cfg.keyup_timeout_ms) {
		int32_t diff = (int32_t)(h.seq - l->next_seq);
		if (diff < 0 && diff > -SEQ_RESTART) {
			l->stats.out_of_order++;	// late or repeated: its audio is stale, its keyup no news
			return USRP_EV_NONE;
		}
		if (diff > 0 && diff < SEQ_RESTART) {
			l->stats.lost += (uint32_t)diff;
		}
	}
	l->have_seq = true;
	l->next_seq = h.seq + 1;
	l->stats.frames++;
	l->last_rx_ms = now_ms;
	if (samples > 0) {
		l->stats.voice++;
		if (voice != NULL) {
			*voice = true;
		}
	}

	if (h.keyup) {
		l->last_keyup_ms = now_ms;
		if (!l->keyed && !l->locked_out) {
			l->keyed = true;
			l->key_ms = now_ms;
			l->stats.keys++;
			return USRP_EV_KEY;
		}
		return USRP_EV_NONE;
	}
	l->locked_out = false;
	if (l->keyed) {
		l->keyed = false;
		return USRP_EV_UNKEY;
	}
	return USRP_EV_NONE;
}

// Milliseconds from then to now, 0 when then is later: a caller's now can be read before the frame it then takes in
// stamped its own time (the host link reads the clock once per poll), and the plain unsigned difference is a wrapped
// 4e9 then, a keyup timeout on a live link
uint32_t usrp_since(uint32_t now_ms, uint32_t then_ms)
{
	int32_t d = (int32_t)(now_ms - then_ms);
	return d > 0 ? (uint32_t)d : 0u;
}

usrp_event_t usrp_link_tick(usrp_link_t *l, uint32_t now_ms)
{
	uint32_t quiet = usrp_since(now_ms, l->last_keyup_ms);
	if (l->keyed) {
		if (quiet >= l->cfg.keyup_timeout_ms) {
			l->keyed = false;
			l->stats.timeouts++;
			return USRP_EV_TIMEOUT;
		}
		if (l->cfg.tx_max_ms != 0 && usrp_since(now_ms, l->key_ms) >= l->cfg.tx_max_ms) {
			l->keyed = false;
			l->locked_out = true;
			l->stats.tx_limits++;
			return USRP_EV_TX_LIMIT;
		}
	} else if (l->locked_out && quiet >= l->cfg.keyup_timeout_ms) {
		l->locked_out = false;	// the peer let go (it stopped sending keyup frames)
	}
	return USRP_EV_NONE;
}

size_t usrp_link_tx(usrp_link_t *l, uint8_t *out, size_t cap, const int16_t *pcm, bool cos, usrp_type_t type)
{
	usrp_header_t h = {
		.seq = l->tx_seq,
		.keyup = cos,
		.type = (uint32_t)type,
	};
#if USRP_ADPCM
	size_t n = usrp_pack_adpcm(out, cap, &h, pcm, &l->tx_adpcm);
	if (n != 0 && !cos) {
		memset(&l->tx_adpcm, 0, sizeof l->tx_adpcm);	// the next transmission starts from rest
	}
#else
	size_t n = usrp_pack(out, cap, &h, pcm);
#endif
	if (n != 0) {
		l->tx_seq++;
	}
	return n;
}

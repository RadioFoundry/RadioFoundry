// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D on-chip receive simulator: synthetic D1 06/D1 08 5F5F frame generator (sim_rt4d.h).
#include "sim_rt4d.h"

#if defined(RT4D_K1_UPDATE) || defined(RT4D_HOST_TEST)
#include <string.h>

#include "sim_vectors.h"

#define SIM_SYM_MS		30u
#define SIM_BURST_SYM_MS	7u
#define SIM_AUDIO_MS		10u
#define SIM_AUDIO_LEN		80u
#define SIM_TAP_BYTES		36u

static struct {
	uint8_t mode;
	uint8_t flags;
	bool timing;
	uint32_t next_sym_ms;
	uint32_t next_audio_ms;
	uint16_t sym_pos;
	uint16_t audio_pos;
	uint32_t lfsr;
	uint32_t sym_frames;
	uint32_t audio_frames;
	uint32_t faults;
	uint32_t holdoff_until;
} s;

static uint8_t lfsr_byte(void)
{
	s.lfsr ^= s.lfsr << 13;
	s.lfsr ^= s.lfsr >> 17;
	s.lfsr ^= s.lfsr << 5;
	return (uint8_t)(s.lfsr >> 24);
}

static uint8_t stream_byte(const uint8_t *vec, uint16_t len, uint16_t *pos)
{
	uint8_t b = vec[*pos];
	*pos = (uint16_t)(*pos + 1u);
	if (*pos >= len) {
		*pos = 0u;
	}
	return b;
}

static void sym_put(uint8_t *p, uint16_t i, uint8_t d)
{
	uint16_t sh = (uint16_t)(6u - 2u * (i & 3u));
	p[i >> 2] = (uint8_t)((p[i >> 2] & ~(3u << sh)) | ((d & 3u) << sh));
}

static uint16_t build_tap_frame(uint8_t *out, uint16_t cap, uint8_t d1, const uint8_t *payload, uint16_t plen)
{
	uint16_t total = (uint16_t)(4u + 2u + plen + 2u);
	if (cap < total || plen > 0xFFu) {
		return 0u;
	}
	out[0] = 0x5Fu;
	out[1] = 0x5Fu;
	out[2] = 0u;
	out[3] = (uint8_t)(plen + 2u);
	out[4] = 0xD1u;
	out[5] = d1;
	memcpy(out + 6u, payload, plen);
	out[6u + plen] = 0x55u;
	out[7u + plen] = 0xAAu;
	return total;
}

static uint16_t make_symbol_frame(uint8_t *out, uint16_t cap)
{
	uint8_t data[SIM_TAP_BYTES];

	memset(data, 0, sizeof(data));
	if (s.mode == RT4D_SIM_NOISE) {
		for (uint16_t i = 0; i < 32u; i++) {
			out[i] = lfsr_byte();
		}
		s.sym_frames++;
		return 32u;
	}
	if ((s.flags & RT4D_SIM_FLAG_STRESS) != 0u && (s.sym_frames % 16u) == 15u) {
		static const uint8_t bad[] = { 0x5Fu, 0x5Fu, 0x00u, 0x04u, 0xD1u, 0x06u, 0xAAu, 0x55u, 0x55u, 0xAAu };
		if (cap < sizeof(bad)) {
			return 0u;
		}
		memcpy(out, bad, sizeof(bad));
		s.sym_frames++;
		s.faults++;
		return (uint16_t)sizeof(bad);
	}
	bool aes = (s.flags & RT4D_SIM_FLAG_AES) != 0u;
	if (s.mode == RT4D_SIM_P25) {
		const uint8_t *vec = aes ? sim_p25_aes_dibits : sim_p25_dibits;
		uint16_t len = aes ? (uint16_t)sizeof(sim_p25_aes_dibits) : (uint16_t)sizeof(sim_p25_dibits);
		for (uint16_t i = 0; i < SIM_TAP_BYTES; i++) {
			data[i] = stream_byte(vec, len, &s.sym_pos);
		}
	} else if (s.mode == RT4D_SIM_NXDN96) {
		const uint8_t *vec = aes ? sim_nxdn96_aes_dibits : sim_nxdn96_dibits;
		uint16_t len = aes ? (uint16_t)sizeof(sim_nxdn96_aes_dibits) : (uint16_t)sizeof(sim_nxdn96_dibits);
		for (uint16_t i = 0; i < SIM_TAP_BYTES; i++) {
			data[i] = stream_byte(vec, len, &s.sym_pos);
		}
	} else if (s.mode == RT4D_SIM_NXDN48) {
		const uint8_t *vec = aes ? sim_nxdn48_aes_dibits : sim_nxdn48_dibits;
		uint16_t len = aes ? (uint16_t)sizeof(sim_nxdn48_aes_dibits) : (uint16_t)sizeof(sim_nxdn48_dibits);
		for (uint16_t i = 0; i < 18u; i++) {
			data[i] = stream_byte(vec, len, &s.sym_pos);
		}
	} else if (s.mode == RT4D_SIM_DMR) {
		for (uint16_t i = 0; i < SIM_TAP_BYTES; i++) {
			data[i] = lfsr_byte();
		}
		static const uint64_t sync = 0x755FD7DF75F7ULL;
		for (unsigned k = 0; k < 24u; k++) {
			sym_put(data, (uint16_t)(54u + k), (uint8_t)((sync >> (46u - 2u * k)) & 3u));
		}
	} else {
		return 0u;
	}
	s.sym_frames++;
	return build_tap_frame(out, cap, 0x06u, data, SIM_TAP_BYTES);
}

static uint16_t make_audio_frame(uint8_t *out, uint16_t cap)
{
	uint8_t ulaw[SIM_AUDIO_LEN];

	(void)s.audio_pos;
	memset(ulaw, 0xFF, sizeof(ulaw));	// mu-law zero (silence) capture frame
	s.audio_frames++;
	return build_tap_frame(out, cap, 0x08u, ulaw, SIM_AUDIO_LEN);
}

void rt4d_sim_start(uint8_t mode, uint8_t flags)
{
	memset(&s, 0, sizeof(s));
	s.mode = mode;
	s.flags = flags;
	s.lfsr = 0x13579BDFu;
}

void rt4d_sim_stop(void)
{
	s.mode = RT4D_SIM_OFF;
	s.flags = 0u;
	s.timing = false;
}

void rt4d_sim_holdoff(uint32_t until_ms)
{
	s.holdoff_until = until_ms;
}

bool rt4d_sim_hf_quiet(uint32_t now_ms)
{
	if (s.mode != RT4D_SIM_OFF) {
		return true;
	}
	return s.holdoff_until != 0u && (int32_t)(s.holdoff_until - now_ms) > 0;
}

bool rt4d_sim_active(void)
{
	return s.mode != RT4D_SIM_OFF;
}

uint8_t rt4d_sim_mode(void)
{
	return s.mode;
}

uint8_t rt4d_sim_flags(void)
{
	return s.flags;
}

uint16_t rt4d_sim_frame(uint32_t now_ms, uint8_t *out, uint16_t cap)
{
	if (s.mode == RT4D_SIM_OFF || out == NULL || cap == 0u) {
		return 0u;
	}
	if (!s.timing) {
		s.timing = true;
		s.next_sym_ms = now_ms;
		s.next_audio_ms = now_ms + SIM_AUDIO_MS;
	}
	uint32_t sym_ms = (s.flags & RT4D_SIM_FLAG_BURST) != 0u ? SIM_BURST_SYM_MS : SIM_SYM_MS;
	if ((int32_t)(now_ms - s.next_sym_ms) >= 0) {
		s.next_sym_ms += sym_ms;
		if ((int32_t)(now_ms - s.next_sym_ms) > 500) {
			s.next_sym_ms = now_ms + sym_ms;
		}
		return make_symbol_frame(out, cap);
	}
	if (s.mode != RT4D_SIM_NOISE && (s.flags & RT4D_SIM_FLAG_AUDIO) != 0u &&
	    (int32_t)(now_ms - s.next_audio_ms) >= 0) {
		s.next_audio_ms += SIM_AUDIO_MS;
		if ((int32_t)(now_ms - s.next_audio_ms) > 500) {
			s.next_audio_ms = now_ms + SIM_AUDIO_MS;
		}
		return make_audio_frame(out, cap);
	}
	return 0u;
}

void rt4d_sim_get_stats(uint32_t *sym_frames, uint32_t *audio_frames, uint32_t *faults)
{
	if (sym_frames != NULL) {
		*sym_frames = s.sym_frames;
	}
	if (audio_frames != NULL) {
		*audio_frames = s.audio_frames;
	}
	if (faults != NULL) {
		*faults = s.faults;
	}
}

#endif

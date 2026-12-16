// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 and NXDN AES-256 receive: encrypted synthetic calls through the air framer and call layer with a key callback
// (decrypted voice handed on) and without one (seen, held, no voice).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_syms.h"
#include "p25/p25.h"
#include "nxdn/nxdn.h"
#include "dmr/ambe/ambeFec.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const uint8_t KEY[32] = {
	0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,
	0x0f,0x1e,0x2d,0x3c,0x4b,0x5a,0x69,0x78,0x87,0x96,0xa5,0xb4,0xc3,0xd2,0xe1,0xf0 };

static uint8_t syms[8000];
static uint32_t sym_n;

static void put_sym(uint8_t s)
{
	if (sym_n < sizeof syms)
		syms[sym_n++] = s;
}

static void put_unit(const uint8_t *unit, uint16_t nsyms)
{
	for (uint16_t i = 0; i < nsyms; i++)
		put_sym(air_sym_get(unit, i));
}

// ── P25 ──
static struct {
	uint8_t nvoice, starts, ends;
	uint8_t algid, aes_ready;
	uint8_t voice[40][P25_IMBE_BYTES];
} prx;

static void prx_start(const p25_call_t *c, void *ctx) { (void)ctx; prx.starts++; prx.algid = c->algid; prx.aes_ready = c->aes_ready; }
static void prx_update(const p25_call_t *c, void *ctx) { (void)ctx; prx.algid = c->algid; prx.aes_ready = c->aes_ready; }
static void prx_end(void *ctx) { (void)ctx; prx.ends++; }
static void prx_voice(const uint8_t imbe[P25_IMBE_BYTES], uint8_t errs, void *ctx)
{
	(void)errs; (void)ctx;
	if (prx.nvoice < 40) memcpy(prx.voice[prx.nvoice++], imbe, P25_IMBE_BYTES);
}
static bool prx_key(uint8_t algid, uint16_t kid, uint8_t key[32], void *ctx)
{
	bool *give = ctx;
	if (!*give || algid != P25_ALGID_AES256 || kid != 1u) return false;
	memcpy(key, KEY, 32);
	return true;
}

static void test_p25(void)
{
	static const uint8_t mi[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 0x5a };
	static const uint8_t base_voice[P25_IMBE_BYTES] = { 0xA5, 0xC3, 0xF0, 0x0F, 0x5A, 0x3C, 0x96, 0x69, 0x0F, 0x1E, 0x2D };
	uint8_t unit[P25_UNIT_BYTES_MAX], hdr[P25_HDR_BYTES] = { 0 }, lc_raw[P25_LC_BYTES], es[P25_ES_BYTES];
	uint8_t expected[2 * P25_VOICE_FRAMES][P25_IMBE_BYTES];
	p25_lc_t lc = { .lcf = P25_LCF_GROUP, .tgid = 1, .src = 1001 };
	p25_aes_t aes;
	p25_call_rx_t c;

	p25_lc_build(&lc, lc_raw);
	memcpy(hdr, mi, 9);
	hdr[10] = P25_ALGID_AES256; hdr[12] = 1; hdr[14] = 1;
	memcpy(es, mi, 9);
	es[9] = P25_ALGID_AES256; es[11] = 1;
	p25_aes_start(&aes, KEY, mi);
	sym_n = 0;
	p25_unit_begin(unit, P25_HDU_SYMS, P25_NAC_DEFAULT, P25_DUID_HDU, P25_SS_UNKNOWN);
	p25_hdu_put(unit, hdr);
	put_unit(unit, P25_HDU_SYMS);
	for (int ldu = 0; ldu < 2; ldu++) {
		static const uint8_t lsd[2] = { 0, 0 };
		p25_unit_begin(unit, P25_LDU_SYMS, P25_NAC_DEFAULT, ldu ? P25_DUID_LDU2 : P25_DUID_LDU1, P25_SS_UNKNOWN);
		if (!ldu) p25_ldu_lc_put(unit, lc_raw); else p25_ldu_es_put(unit, es);
		p25_ldu_lsd_put(unit, lsd);
		for (uint8_t n = 0; n < P25_VOICE_FRAMES; n++) {
			uint8_t imbe[P25_IMBE_BYTES];
			memcpy(imbe, base_voice, sizeof imbe);
			imbe[0] ^= n;
			memcpy(expected[ldu * P25_VOICE_FRAMES + n], imbe, sizeof imbe);
			p25_aes_frame(&aes, n, imbe);
			p25_ldu_voice_put(unit, n, imbe);
		}
		put_unit(unit, P25_LDU_SYMS);
	}
	p25_unit_begin(unit, P25_TDU_SYMS, P25_NAC_DEFAULT, P25_DUID_TDU, P25_SS_UNKNOWN);
	put_unit(unit, P25_TDU_SYMS);

	// With the key: decrypted voice reaches the sink
	memset(&prx, 0, sizeof prx);
	bool give = true;
	p25_call_sink_t sink = { .start = prx_start, .update = prx_update, .voice = prx_voice, .end = prx_end,
				  .aes_key = prx_key };
	p25_call_rx_init(&c, P25_NAC_ANY, &sink, &give);
	uint8_t fbuf[P25_UNIT_BYTES_MAX];
	air_framer_t fr;
	air_framer_init(&fr, &p25_air_mode, &c.rx, fbuf, NULL, P25_UNIT_SYMS_MAX);
	for (uint32_t at = 0; at < sym_n; at += 100) {
		uint8_t hard[128] = { 0 }, n = (uint8_t)(sym_n - at < 100 ? sym_n - at : 100);
		air_chunk_t ch = { .t_us = at * 208u, .nsyms = n, .sync_at = -1, .hard = hard, .soft = NULL };
		for (uint8_t i = 0; i < n; i++) air_sym_put(hard, i, syms[at + i]);
		air_framer_rx(&fr, &ch);
	}
	CHECK(prx.starts == 1 && prx.ends == 1 && prx.algid == P25_ALGID_AES256 && prx.aes_ready, "P25 keyed: starts %u ends %u alg %02x ready %u", prx.starts, prx.ends, prx.algid, prx.aes_ready);
	CHECK(prx.nvoice == 2 * P25_VOICE_FRAMES, "P25 keyed voice %u", prx.nvoice);
	for (unsigned i = 0; i < prx.nvoice && i < 2 * P25_VOICE_FRAMES; i++)
		CHECK(!memcmp(prx.voice[i], expected[i], P25_IMBE_BYTES), "P25 voice %u differs", i);

	// Without the key: fields seen, no voice
	memset(&prx, 0, sizeof prx);
	give = false;
	p25_call_rx_init(&c, P25_NAC_ANY, &sink, &give);
	memset(&fr, 0, sizeof fr);
	air_framer_init(&fr, &p25_air_mode, &c.rx, fbuf, NULL, P25_UNIT_SYMS_MAX);
	for (uint32_t at = 0; at < sym_n; at += 100) {
		uint8_t hard[128] = { 0 }, n = (uint8_t)(sym_n - at < 100 ? sym_n - at : 100);
		air_chunk_t ch = { .t_us = at * 208u, .nsyms = n, .sync_at = -1, .hard = hard, .soft = NULL };
		for (uint8_t i = 0; i < n; i++) air_sym_put(hard, i, syms[at + i]);
		air_framer_rx(&fr, &ch);
	}
	CHECK(prx.starts == 1 && prx.algid == P25_ALGID_AES256 && !prx.aes_ready && prx.nvoice == 0, "P25 no key: voice %u ready %u", prx.nvoice, prx.aes_ready);
}

// ── NXDN ──
static struct {
	uint32_t nvoice, starts, ends;
	uint8_t voice[40][NXDN_EHR_BYTES];
	uint8_t cipher, key_id, enc_ready;
} nrx;

static void nrx_start(const nxdn_call_t *c, void *ctx) { (void)ctx; nrx.starts++; nrx.cipher = c->vcall.cipher; nrx.key_id = c->vcall.key_id; nrx.enc_ready = c->aes_ready; }
static void nrx_update(const nxdn_call_t *c, void *ctx) { (void)ctx; nrx.cipher = c->vcall.cipher; nrx.key_id = c->vcall.key_id; nrx.enc_ready = c->aes_ready; }
static void nrx_end(void *ctx) { (void)ctx; nrx.ends++; }
static void nrx_voice(const uint8_t ehr[NXDN_EHR_BYTES], void *ctx)
{
	(void)ctx;
	if (nrx.nvoice < 40) memcpy(nrx.voice[nrx.nvoice++], ehr, NXDN_EHR_BYTES);
}
static bool nrx_key(uint8_t cipher, uint8_t key_id, uint8_t key[32], void *ctx)
{
	bool *give = ctx;
	if (!*give || cipher != NXDN_CIPHER_AES || key_id != 1u) return false;
	memcpy(key, KEY, 32);
	return true;
}

static void test_nxdn(bool rate9600)
{
	static const uint8_t iv[8] = { 9, 8, 7, 6, 5, 4, 3, 2 };
	nxdn_vcall_t v = { NXDN_MSG_VCALL, 0, NXDN_CALL_GROUP, NXDN_VOICE_4800_EHR, 1001, 77, NXDN_CIPHER_AES, 1 };
	nxdn_aes_t aes;
	nxdn_call_tx_t t;
	uint8_t expected[40][NXDN_EHR_BYTES], fbuf[NXDN_FRAME_BYTES];
	const air_mode_t *mode = rate9600 ? &nxdn_air_mode_9600 : &nxdn_air_mode;
	uint32_t lfsr = 0x12345678u;

	if (rate9600) v.voice_opt = NXDN_VOICE_9600_EHR;
	nxdn_aes_start(&aes, KEY, iv);
	nxdn_call_tx_begin(&t, &v, 5, NXDN_DIR_INBOUND, rate9600);
	uint8_t ivmsg[NXDN_FACCH1_BYTES] = { NXDN_MSG_VCALL_IV };
	memcpy(ivmsg + 1, iv, 8);
	static const uint8_t silence[NXDN_EHR_BYTES] = { 0xAC };
	int sent = 0, ended = 0;
	sym_n = 0;
	while (!nxdn_call_tx_done(&t)) {
		uint16_t first, n = nxdn_call_tx_ready(&t, &first);
		if (n) {
			const uint8_t *frame = nxdn_call_tx_syms(&t);
			uint8_t mod[NXDN_FRAME_BYTES];
			if (t.state == 1 && first == 0) {
				memcpy(mod, frame, sizeof mod);
				nxdn_facch1_put(mod, 1, ivmsg);
				frame = mod;
			}
			for (uint16_t i = 0; i < n; i++) put_sym(air_sym_get(frame, (uint16_t)(first + i)));
			nxdn_call_tx_sent(&t, n);
			continue;
		}
		if (!ended && nxdn_call_tx_wants_voice(&t)) {
			if (sent >= 16) { nxdn_call_tx_end(&t, silence); ended = 1; continue; }
			uint8_t bits[AMBE_PARAM_BITS], ehr[NXDN_EHR_BYTES];
			lfsr = lfsr * 1103515245u + 12345u;
			uint32_t x = lfsr;
			for (unsigned i = 0; i < AMBE_PARAM_BITS; i++) { x = x * 1664525u + 1013904223u; bits[i] = (uint8_t)((x >> 24) & 1u); }
			ambeFecEncode(bits, ehr);
			memcpy(expected[sent], ehr, NXDN_EHR_BYTES);
			CHECK(nxdn_aes_vch(&aes, t.sf_frame, t.nvoice, ehr), "NXDN encrypt %d", sent);
			CHECK(nxdn_call_tx_voice(&t, ehr), "NXDN tx voice %d", sent);
			sent++;
			if (sent >= 16) { nxdn_call_tx_end(&t, silence); ended = 1; }
			continue;
		}
		CHECK(0, "NXDN tx stalled");
		break;
	}

	// With key
	memset(&nrx, 0, sizeof nrx);
	bool give = true;
	nxdn_call_sink_t sink = { .start = nrx_start, .update = nrx_update, .voice = nrx_voice, .end = nrx_end, .aes_key = nrx_key };
	nxdn_call_rx_t c;
	air_framer_t fr;
	nxdn_call_rx_init(&c, 5, &sink, &give);
	air_framer_init(&fr, mode, &c.rx, fbuf, NULL, NXDN_FRAME_SYMS);
	for (uint32_t at = 0; at < sym_n; at += 96) {
		uint8_t hard[(96 + 3) / 4] = { 0 }, n = (uint8_t)(sym_n - at < 96 ? sym_n - at : 96);
		air_chunk_t ch = { .t_us = (uint32_t)(((uint64_t)at * 1000000u) / mode->profile.sym_rate), .nsyms = n, .sync_at = -1, .hard = hard, .soft = NULL };
		for (uint8_t i = 0; i < n; i++) air_sym_put(hard, i, syms[at + i]);
		air_framer_rx(&fr, &ch);
	}
	CHECK(nrx.starts == 1 && nrx.ends == 1 && nrx.cipher == NXDN_CIPHER_AES && nrx.key_id == 1 && nrx.enc_ready,
	      "NXDN keyed (%d): starts %u ends %u cipher %u id %u ready %u", rate9600, nrx.starts, nrx.ends, nrx.cipher, nrx.key_id, nrx.enc_ready);
	CHECK(nrx.nvoice == 16, "NXDN keyed voice %u", nrx.nvoice);
	for (unsigned i = 0; i < nrx.nvoice && i < 16; i++)
		CHECK(!memcmp(nrx.voice[i], expected[i], NXDN_EHR_BYTES), "NXDN voice %u differs", i);

	// Without key: seen, no voice
	memset(&nrx, 0, sizeof nrx);
	give = false;
	nxdn_call_rx_init(&c, 5, &sink, &give);
	air_framer_init(&fr, mode, &c.rx, fbuf, NULL, NXDN_FRAME_SYMS);
	for (uint32_t at = 0; at < sym_n; at += 96) {
		uint8_t hard[(96 + 3) / 4] = { 0 }, n = (uint8_t)(sym_n - at < 96 ? sym_n - at : 96);
		air_chunk_t ch = { .t_us = (uint32_t)(((uint64_t)at * 1000000u) / mode->profile.sym_rate), .nsyms = n, .sync_at = -1, .hard = hard, .soft = NULL };
		for (uint8_t i = 0; i < n; i++) air_sym_put(hard, i, syms[at + i]);
		air_framer_rx(&fr, &ch);
	}
	CHECK(nrx.starts == 1 && nrx.nvoice == 0 && !nrx.enc_ready, "NXDN no key (%d): voice %u ready %u", rate9600, nrx.nvoice, nrx.enc_ready);
}

int main(void)
{
	test_p25();
	test_nxdn(false);
	test_nxdn(true);
	printf("aesP25NxdnRxTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}

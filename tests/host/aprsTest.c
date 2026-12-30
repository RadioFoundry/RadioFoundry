// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host tests for the APRS protocol layers (core/aprs, docs/spec/aprs.md 13): the AX.25 FCS and addresses, HDLC bit
 * stuffing and NRZI, AFSK modulation into demodulation with noise, tilt and clock error, APRS positions (uncompressed,
 * compressed, Mic-E, objects, items), messages, NMEA, KISS, SmartBeaconing and the trigger rules, the iGate rules and
 * the digipeater. Vectors come from the specs (worked examples) or are computed by hand from their rules.
 *
 *   make -C tests/host            (aprsTest --wav DIR writes test WAV files for an external decoder)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "packet/ax25.h"
#include "packet/hdlc.h"
#include "packet/afsk.h"
#include "packet/kiss.h"
#include "aprs/aprs_fmt.h"
#include "position/nmea.h"
#include "position/nmea_sky.h"
#include "aprs/aprs_beacon.h"
#include "aprs/aprs_igate.h"
#include "fuzz.h"

static int failures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static ax25_addr_t addr(const char *s)
{
	ax25_addr_t a;
	if (!ax25_addr_parse(s, strlen(s), &a)) {
		printf("bad test address %s\n", s);
		exit(2);
	}
	return a;
}

static size_t make_frame(const char *tnc2, uint8_t *out, size_t max)
{
	ax25_frame_t f;
	if (!ax25_from_tnc2(tnc2, strlen(tnc2), &f)) {
		printf("bad test frame %s\n", tnc2);
		exit(2);
	}
	f.dst.h = true;
	return ax25_encode(&f, out, max);
}

// --- AX.25 ---

static void test_fcs(void)
{
	// CRC-16/X-25 check value (ISO 3309 / X.25 FCS): "123456789" -> 0x906E
	CHECK(ax25_fcs((const uint8_t *)"123456789", 9) == 0x906E, "fcs %04X", ax25_fcs((const uint8_t *)"123456789", 9));
	uint8_t buf[11];
	memcpy(buf, "123456789", 9);
	uint16_t f = ax25_fcs(buf, 9);
	buf[9] = (uint8_t)f;
	buf[10] = (uint8_t)(f >> 8);
	// the FCS over data plus FCS gives the fixed residue 0xF0B8 before the final complement: ~0xF0B8 = 0x0F47
	CHECK(ax25_fcs(buf, 11) == 0x0F47, "residue %04X", ax25_fcs(buf, 11));
}

static void test_addresses(void)
{
	ax25_addr_t a;
	CHECK(ax25_addr_parse("q0test-15", 9, &a) && strcmp(a.call, "Q0TEST") == 0 && a.ssid == 15, "parse");
	CHECK(!ax25_addr_parse("Q0TEST-16", 9, &a), "ssid 16");
	CHECK(!ax25_addr_parse("TOOLONG1", 8, &a), "7 chars");
	CHECK(!ax25_addr_parse("-1", 2, &a), "empty call");
	CHECK(!ax25_addr_parse("Q0TEST-", 7, &a), "dash only");
	char s[12];
	ax25_addr_parse("Q0TEST-15", 9, &a);
	a.h = true;
	ax25_addr_format(&a, true, s);
	CHECK(strcmp(s, "Q0TEST-15*") == 0, "format %s", s);

	// Q0TEST>APRS: the address bytes of AX.25 2.2 3.12 (callsign shifted left, SSID byte 0b011SSSS0, C bit on
	// the destination for a command, the extension bit on the last address)
	uint8_t buf[64];
	size_t n = make_frame("Q0TEST>APRS:>test", buf, sizeof(buf));
	static const uint8_t want[] = { 0x82, 0xA0, 0xA4, 0xA6, 0x40, 0x40, 0xE0, 0xA2, 0x60, 0xA8, 0x8A, 0xA6, 0xA8,
					0x61, 0x03, 0xF0, '>', 't', 'e', 's', 't' };
	CHECK(n == sizeof(want) && memcmp(buf, want, n) == 0, "encode n=%zu", n);
	ax25_frame_t f;
	CHECK(ax25_decode(buf, n, &f) && f.ndigi == 0 && strcmp(f.src.call, "Q0TEST") == 0 && f.info_len == 5,
	      "decode");

	// TNC2 round trip with a used digipeater
	const char *line = "Q1ABC-9>APZTST,Q1XYZ-1*,WIDE2-1:!4903.50N/07201.75W-Test";
	n = make_frame(line, buf, sizeof(buf));
	CHECK(ax25_decode(buf, n, &f), "decode digi");
	CHECK(f.ndigi == 2 && f.digi[0].h && !f.digi[1].h, "h bits");
	char out[AX25_TNC2_MAX];
	ax25_to_tnc2(&f, out, sizeof(out));
	CHECK(strcmp(out, line) == 0, "tnc2 %s", out);
	// junk: no end bit, bad characters
	buf[13] &= (uint8_t)~1u;
	buf[20] &= (uint8_t)~1u;
	buf[27] &= (uint8_t)~1u;
	CHECK(!ax25_decode(buf, 21, &f), "no end bit");
	// APRS-IS line with a q construct and a long server name: the name is skipped
	CHECK(ax25_from_tnc2("Q1ABC>APRS,TCPIP*,qAC,T2TEXAS99:>hi", 35, &f) && f.ndigi == 2 &&
	      strcmp(f.digi[1].call, "QAC") == 0, "is line");
}

// The frame types a host's connected mode sends through a KISS TNC (AX.25 2.2 4.2, 4.3): the PID only in I and UI
// frames, so an S or U frame is two addresses and a control byte, 15 bytes with no digipeater (docs/spec/packet.md 5)
static size_t frame_of(const char *src, const char *dst, const char *digi, uint8_t control, uint8_t pid,
		       const char *info, uint8_t *out, size_t max)
{
	ax25_frame_t f;
	memset(&f, 0, sizeof(f));
	ax25_addr_parse(dst, strlen(dst), &f.dst);
	ax25_addr_parse(src, strlen(src), &f.src);
	f.dst.h = true;		// a command
	if (digi != NULL) {
		ax25_addr_parse(digi, strlen(digi), &f.digi[0]);
		f.ndigi = 1;
	}
	f.control = control;
	f.pid = pid;
	f.info = (const uint8_t *)info;
	f.info_len = (uint16_t)(info != NULL ? strlen(info) : 0);
	return ax25_encode(&f, out, max);
}

static void test_frame_types(void)
{
	CHECK(ax25_has_pid(0x03) && ax25_has_pid(0x13), "UI has a PID");
	CHECK(ax25_has_pid(0x00) && ax25_has_pid(0x22) && ax25_has_pid(0xFE), "I frames have a PID");
	CHECK(!ax25_has_pid(0x01) && !ax25_has_pid(0x41) && !ax25_has_pid(0x09), "S frames (RR, RNR, REJ) have none");
	CHECK(!ax25_has_pid(0x3F) && !ax25_has_pid(0x73) && !ax25_has_pid(0x53) && !ax25_has_pid(0x1F) &&
	      !ax25_has_pid(0x87) && !ax25_has_pid(0xAF) && !ax25_has_pid(0xE3), "SABM UA DISC DM FRMR XID TEST: none");

	uint8_t buf[64];
	ax25_frame_t f;
	// SABM with P: 15 bytes, the control byte last, no PID
	size_t n = frame_of("Q1TST-1", "Q1ABC", NULL, 0x3F, 0xF0, NULL, buf, sizeof(buf));
	CHECK(n == 15 && buf[14] == 0x3F, "SABM n=%zu", n);
	CHECK(ax25_decode(buf, n, &f) && f.control == 0x3F && f.pid == 0 && f.info_len == 0 && f.ndigi == 0 &&
	      strcmp(f.src.call, "Q1TST") == 0 && f.src.ssid == 1, "SABM decode");
	// RR N(R)=2: an S frame
	n = frame_of("Q1ABC", "Q1TST-1", NULL, 0x41, 0, NULL, buf, sizeof(buf));
	CHECK(n == 15 && ax25_decode(buf, n, &f) && f.control == 0x41 && f.info_len == 0, "RR n=%zu", n);
	// UA with F through a digipeater: 22 bytes
	n = frame_of("Q1ABC", "Q1TST-1", "Q1DIG", 0x73, 0, NULL, buf, sizeof(buf));
	CHECK(n == 22 && ax25_decode(buf, n, &f) && f.ndigi == 1 && f.control == 0x73 && f.info_len == 0, "UA digi");
	// TEST: a U frame with an information field and no PID
	n = frame_of("Q1TST-1", "Q1ABC", NULL, 0xE3, 0, "ping", buf, sizeof(buf));
	CHECK(n == 19 && ax25_decode(buf, n, &f) && f.control == 0xE3 && f.pid == 0 && f.info_len == 4 &&
	      memcmp(f.info, "ping", 4) == 0, "TEST n=%zu", n);
	// I frame N(S)=0 N(R)=1 with no layer 3: the PID, then the data
	n = frame_of("Q1TST-1", "Q1ABC", NULL, 0x20, AX25_PID_NONE, "hello", buf, sizeof(buf));
	CHECK(n == 21 && buf[14] == 0x20 && buf[15] == AX25_PID_NONE, "I n=%zu", n);
	CHECK(ax25_decode(buf, n, &f) && f.control == 0x20 && f.pid == AX25_PID_NONE && f.info_len == 5 &&
	      memcmp(f.info, "hello", 5) == 0, "I decode");
	// cut short: the addresses alone, or an I frame without its PID
	CHECK(!ax25_decode(buf, 14, &f), "no control byte");
	CHECK(!ax25_decode(buf, 15, &f), "I frame without its PID");
	// a UI frame is as before: control, PID, info
	n = make_frame("Q0TEST>APRS:>test", buf, sizeof(buf));
	CHECK(n == 21 && ax25_decode(buf, n, &f) && f.control == AX25_CONTROL_UI && f.pid == AX25_PID_NONE &&
	      f.info_len == 5, "UI unchanged");

	// The 15-byte SABM (17 with its FCS) through HDLC: the decoder takes the shortest frame there is
	uint8_t tones[128];
	n = frame_of("Q1TST-1", "Q1ABC", NULL, 0x3F, 0, NULL, buf, sizeof(buf));
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 4) && hdlc_enc_frame(&e, buf, n) && hdlc_enc_flags(&e, 2), "SABM tones");
	hdlc_dec_t d;
	hdlc_dec_init(&d);
	size_t got = 0;
	bool same = false;
	for (uint32_t i = 0; i < e.nbits; i++) {
		size_t k = hdlc_dec_bit(&d, hdlc_tone_bit(tones, i));
		if (k) {
			got = k;
			same = k == 15 && memcmp(d.buf, buf, 15) == 0;	// the frame is valid until the next call
		}
	}
	CHECK(got == 15 && same, "SABM through HDLC got %zu", got);
}

// Data carrier detect (docs/spec/packet.md 6): two flags back to back set it, a frame keeps it, seven 1s clear it, and
// random bits (an ungated receiver on an empty channel) almost never set it
static void dcd_bits(hdlc_dec_t *d, const uint8_t *tones, uint32_t from, uint32_t to)
{
	for (uint32_t i = from; i < to; i++) {
		hdlc_dec_bit(d, hdlc_tone_bit(tones, i));
	}
}

static void test_dcd(void)
{
	uint8_t frame[64], tones[256];
	size_t n = make_frame("Q0TEST>APRS:>dcd", frame, sizeof(frame));
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 3) && hdlc_enc_frame(&e, frame, n), "dcd tones");
	uint32_t frame_end = e.nbits;
	hdlc_dec_t d;
	hdlc_dec_init(&d);
	// The decoder has no NRZI reference before the first tone change, so the first flag goes to syncing it (a real
	// preamble has dozens): the second flag is the first it sees, the third the first back to back
	dcd_bits(&d, tones, 0, 17);
	CHECK(!d.dcd, "one flag seen: no dcd");
	dcd_bits(&d, tones, 17, 24);
	CHECK(d.dcd, "two flags back to back: dcd");
	dcd_bits(&d, tones, 24, frame_end);
	CHECK(d.dcd, "dcd through the frame");
	// seven 1s: no tone change for seven bits (NRZI)
	bool level = hdlc_tone_bit(tones, frame_end - 1u);
	for (int i = 0; i < 8; i++) {
		hdlc_dec_bit(&d, level);
	}
	CHECK(!d.dcd, "seven 1s clear dcd");
	// Random tone decisions: dcd set on a small share of them
	hdlc_dec_init(&d);
	uint32_t x = 0x9E3779B9u, on = 0, total = 100000;
	for (uint32_t i = 0; i < total; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		hdlc_dec_bit(&d, (x & 1u) != 0);
		on += d.dcd ? 1u : 0u;
	}
	CHECK(on < total / 50u, "noise dcd %u of %u", on, total);
}

// --- HDLC ---

static void test_hdlc(void)
{
	uint8_t frame[64], tones[256];
	// a frame full of 0xFF and 0x7E: the worst case for stuffing
	size_t n = make_frame("Q0TEST>APRS:~~~~", frame, sizeof(frame));
	for (int i = 0; i < 4; i++) {
		frame[n - 4 + i] = (uint8_t)(i & 1 ? 0xFF : 0x7E);
	}
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 4) && hdlc_enc_frame(&e, frame, n) && hdlc_enc_flags(&e, 2), "encode");
	// between the flags no run of one tone is longer than 6 symbols (five 1s and the stuffed 0)
	int run = 1, maxrun = 0;
	for (uint32_t i = 33; i < e.nbits - 16; i++) {
		if (hdlc_tone_bit(tones, i) == hdlc_tone_bit(tones, i - 1)) {
			run++;
		} else {
			run = 1;
		}
		if (run > maxrun) {
			maxrun = run;
		}
	}
	CHECK(maxrun <= 6, "run %d", maxrun);
	// decode the tones back
	hdlc_dec_t d;
	hdlc_dec_init(&d);
	size_t got = 0;
	bool same = false;
	for (uint32_t i = 0; i < e.nbits; i++) {
		size_t k = hdlc_dec_bit(&d, hdlc_tone_bit(tones, i));
		if (k) {
			got = k;
			same = k == n && memcmp(d.buf, frame, n) == 0;
		}
	}
	CHECK(got == n && same, "decode got %zu", got);
	// a flipped bit fails the FCS
	hdlc_dec_init(&d);
	tones[10] ^= 0x10;
	got = 0;
	for (uint32_t i = 0; i < e.nbits; i++) {
		got += hdlc_dec_bit(&d, hdlc_tone_bit(tones, i));
	}
	CHECK(got == 0 && d.fcs_errors + d.aborts >= 1, "bad bit got %zu", got);
	CHECK(hdlc_flags_for_ms(300, 1200, 2) == 45, "flags 300 ms %u", hdlc_flags_for_ms(300, 1200, 2));
	// the first bits: a flag 0x7E LSB first is 0 1 1 1 1 1 1 0; from mark, a 0 changes the tone (NRZI)
	hdlc_enc_init(&e, tones, sizeof(tones));
	hdlc_enc_flags(&e, 1);
	CHECK(tones[0] == 0x80, "flag tones %02X", tones[0]);	// 0 -> space, six 1s stay space, 0 -> mark
}

// --- AFSK ---

static uint32_t rng = 12345;
static float gauss(void)
{
	// Box-Muller on a small LCG
	rng = rng * 1103515245u + 12345u;
	float u1 = ((rng >> 8) + 1.0f) / 16777217.0f;
	rng = rng * 1103515245u + 12345u;
	float u2 = (rng >> 8) / 16777216.0f;
	return sqrtf(-2.0f * logf(u1)) * cosf(6.2831853f * u2);
}

static int frames_found;
static size_t want_len;
static const uint8_t *want_frame;
static void on_frame(const uint8_t *f, size_t n, void *ctx)
{
	(void)ctx;
	if (n == want_len && memcmp(f, want_frame, n) == 0) {
		frames_found++;
	}
}

// FM emphasis on the channel (afsk_run): none, a flat transmitter heard through a receiver's 750 us de-emphasis (2200 Hz
// 5.3 dB under 1200 Hz), or a pre-emphasizing transmitter heard flat (2200 Hz 5.3 dB over)
enum { EMPH_NONE, EMPH_DE, EMPH_PRE };

// Full scale square wave before the frames (afsk_run_emph): the high passed path's largest values (near twice full
// scale) through its mixer, then the frames decode as usual
static bool loud_lead;

// Audio below the tones on the channel (afsk_run_emph): a 350 Hz tone this many dB under the AFSK tones, 0 = none.
// A radio receiving a flat transmitter heard 320-400 Hz there 1-10 dB under the tones (BENCH)
static float lf_db;

// Modulate count copies of a frame at mod_rate, filter / add noise, demodulate at demod_rate (the rates differing is
// a clock error). Returns the frames decoded
static int afsk_run_emph(uint32_t mod_rate, uint32_t demod_rate, float snr_db, float tilt, int emph, int count)
{
	static uint8_t frame[AX25_FRAME_MAX], tones[1024];
	static int16_t pcm[400000];
	// The noise limits below were set with this frame's bits: change a byte and the counts move by a frame or two
	size_t n = make_frame("Q1ABC-9>APZRDF,WIDE1-1,WIDE2-1:=4903.50N/07201.75W>RadioFoundry APRS test 0123456789",
			      frame, sizeof(frame));
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	hdlc_enc_flags(&e, 30);
	hdlc_enc_frame(&e, frame, n);
	hdlc_enc_flags(&e, 3);
	afsk_demod_t d;
	if (!afsk_demod_init(&d, demod_rate, on_frame, NULL)) {
		return -1;
	}
	if (loud_lead) {
		static int16_t sq[4000];
		for (size_t i = 0; i < sizeof(sq) / sizeof(sq[0]); i++) {
			sq[i] = (i / 4u) & 1u ? -32768 : 32767;
		}
		afsk_demod(&d, sq, sizeof(sq) / sizeof(sq[0]));
	}
	frames_found = 0;
	want_frame = frame;
	want_len = n;
	float sigma = powf(10.0f, -snr_db / 20.0f) * 0.5f * 0.7071f;	// tone RMS 0.35 at amplitude 0.5
	float y = 0.0f, px = 0.0f, de = 0.0f;
	float tau = 750e-6f * (float)mod_rate;	// the emphasis time constant in samples
	for (int c = 0; c < count; c++) {
		afsk_mod_t m;
		afsk_mod_init(&m, mod_rate);
		size_t k = afsk_mod(&m, tones, e.nbits, 16384, pcm, sizeof(pcm) / sizeof(pcm[0]));
		// a gap of noise with a random length before each frame (random bit phase)
		size_t gap = 50 + (size_t)(rng % 300u);
		rng = rng * 1103515245u + 12345u;
		static int16_t out[400000];
		size_t o = 0;
		for (size_t i = 0; i < gap + k; i++) {
			float x = i < gap ? 0.0f : pcm[i - gap] / 32768.0f;
			// tilt: a one pole low pass mixed in (tilt 0 = flat); it attenuates 2200 Hz more than 1200 Hz like the
			// de-emphasis of a receiver after a transmitter without pre-emphasis
			y += 0.35f * (x - y);
			x = (1.0f - tilt) * x + tilt * y * 1.6f;
			// emphasis, scaled to keep the tones near their level (gain about 1 between 1200 and 2200 Hz)
			if (emph == EMPH_DE) {
				de = (x + tau * de) / (1.0f + tau);
				x = de * 7.5f;
			} else if (emph == EMPH_PRE) {
				float v = (x + tau * (x - px)) / 9.0f;
				px = x;
				x = v;
			}
			if (lf_db != 0.0f) {
				x += 0.5f * powf(10.0f, -lf_db / 20.0f) * sinf(2.0f * 3.14159265f * 350.0f * (float)i / (float)mod_rate);
			}
			x += sigma * gauss();
			float v = x * 32768.0f;
			out[o++] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
		afsk_demod(&d, out, o);
	}
	return frames_found;
}

static int afsk_run(uint32_t mod_rate, uint32_t demod_rate, float snr_db, float tilt, int count)
{
	return afsk_run_emph(mod_rate, demod_rate, snr_db, tilt, EMPH_NONE, count);
}

// The modulator against the direct formula: sample i is in bit i x 1200 / rate, whatever the size of the pieces
static void test_afsk_bits(void)
{
	static const uint32_t rates[] = { 8000, 9600, 22050, 44100, 48000 };
	static const uint8_t tones[25] = { 0xA7, 0x31, 0x00, 0xFF, 0x5C, 0x92, 0x1E, 0x43, 0xE8, 0x06 };
	static int16_t pcm[8100];

	for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
		uint32_t rate = rates[r], phase = 0, bad = 0;
		uint32_t mark = (uint32_t)(((uint64_t)AFSK_MARK_HZ << 32) / rate), space = (uint32_t)(((uint64_t)AFSK_SPACE_HZ << 32) / rate);
		size_t n = 0, k, chunk = 1;
		afsk_mod_t m, one;

		afsk_mod_init(&m, rate);
		while ((k = afsk_mod(&m, tones, 200, 16384, pcm + n, chunk)) != 0) {
			n += k;
			chunk = 1 + (chunk * 7) % 83;
		}
		CHECK(n == (200 * rate + AFSK_BAUD - 1) / AFSK_BAUD, "%u Hz: %u samples", (unsigned)rate, (unsigned)n);
		afsk_mod_init(&one, rate);
		for (size_t i = 0; i < n; i++) {
			int16_t v = 0;

			one.phase = phase;	// the table's value at the expected phase
			one.bit = one.frac = 0;
			afsk_mod(&one, tones, 1, 16384, &v, 1);
			bad += v != pcm[i];
			phase += hdlc_tone_bit(tones, (uint32_t)((uint64_t)i * AFSK_BAUD / rate)) ? mark : space;
		}
		CHECK(bad == 0, "%u Hz: %u samples differ", (unsigned)rate, (unsigned)bad);
	}
}

static void test_afsk(void)
{
	int n = afsk_run(8000, 8000, 40.0f, 0.0f, 20);
	CHECK(n == 20, "clean 8 kHz: %d of 20 (both paths find each frame: delivered once)", n);
	n = afsk_run(8000, 8000, 12.0f, 0.0f, 50);
	CHECK(n >= 47, "noisy 8 kHz (12 dB): %d of 50", n);
	n = afsk_run(8000, 8000, 20.0f, 0.8f, 50);
	CHECK(n >= 47, "tilted 8 kHz: %d of 50", n);
	n = afsk_run(8016, 8000, 20.0f, 0.0f, 50);
	CHECK(n >= 47, "clock 0.2 %% fast: %d of 50", n);
	n = afsk_run(7984, 8000, 20.0f, 0.0f, 50);
	CHECK(n >= 47, "clock 0.2 %% slow: %d of 50", n);
	n = afsk_run(8040, 8000, 20.0f, 0.0f, 50);
	CHECK(n >= 47, "clock 0.5 %% fast: %d of 50", n);
	n = afsk_run(48000, 48000, 12.0f, 0.5f, 30);
	CHECK(n >= 28, "48 kHz: %d of 30", n);
	n = afsk_run(9600, 9600, 15.0f, 0.3f, 30);
	CHECK(n >= 28, "9.6 kHz: %d of 30", n);
	// emphasis mismatch both ways, and audio under the tones: the high passed path decodes what the received one loses
	n = afsk_run_emph(8000, 8000, 20.0f, 0.0f, EMPH_DE, 50);
	CHECK(n >= 48, "de-emphasized: %d of 50", n);
	n = afsk_run_emph(8000, 8000, 20.0f, 0.0f, EMPH_PRE, 50);
	CHECK(n >= 48, "pre-emphasized: %d of 50", n);
	lf_db = 3.0f;
	n = afsk_run(8000, 8000, 20.0f, 0.0f, 50);
	CHECK(n >= 48, "350 Hz 3 dB under the tones: %d of 50", n);
	n = afsk_run_emph(8000, 8000, 20.0f, 0.0f, EMPH_DE, 50);
	CHECK(n >= 47, "350 Hz 3 dB under, de-emphasized: %d of 50", n);
	lf_db = 0.0f;
	loud_lead = true;
	n = afsk_run(48000, 48000, 20.0f, 0.0f, 20);
	CHECK(n >= 19, "after a full scale square wave: %d of 20", n);
	loud_lead = false;
	afsk_demod_t d;
	CHECK(!afsk_demod_init(&d, 6000, NULL, NULL), "rate too low");
	CHECK(!afsk_demod_init(&d, AFSK_RATE_MAX + AFSK_BAUD, NULL, NULL), "rate over AFSK_RATE_MAX");
}

// The mark tone's gain (a board evening out a transmitter that sends 2200 Hz louder): each tone's peak, the phase
// carried across the change of amplitude, and no gain set giving the plain output
static void test_afsk_mark_gain(void)
{
	uint8_t tones[4] = { 0x00, 0xFF, 0x00, 0x00 };	// bits 0-7 space, 8-15 mark, 16-23 space
	int16_t plain[200], even[200];
	afsk_mod_t m;

	afsk_mod_init(&m, 8000);
	size_t n = afsk_mod(&m, tones, 24, 1000, plain, 200);
	afsk_mod_init(&m, 8000);
	afsk_mod_mark_gain(&m, 0);
	CHECK(afsk_mod(&m, tones, 24, 1000, even, 200) == n && !memcmp(plain, even, n * sizeof even[0]),
	      "gain 0: the plain output");
	afsk_mod_init(&m, 8000);
	afsk_mod_mark_gain(&m, 6129);	// 1.5
	CHECK(afsk_mod(&m, tones, 24, 1000, even, 200) == n, "same length with a gain");
	int peak_space = 0, peak_mark = 0;
	bool phase_same = true;
	for (size_t i = 0; i < n; i++) {
		int bit = (int)(i * 1200u / 8000u);
		int v = even[i] < 0 ? -even[i] : even[i];
		if (bit >= 8 && bit < 16)
			peak_mark = v > peak_mark ? v : peak_mark;
		else
			peak_space = v > peak_space ? v : peak_space;
		// the oscillator is the same: only the amplitude differs, so every sample keeps its sign
		phase_same = phase_same && ((even[i] > 0) == (plain[i] > 0) || plain[i] == 0 || even[i] == 0);
	}
	CHECK(peak_space >= 990 && peak_space <= 1000, "space peak %d", peak_space);
	CHECK(peak_mark >= 1480 && peak_mark <= 1500, "mark peak %d (1.5 times)", peak_mark);
	CHECK(phase_same, "phase continuous across the change of amplitude");
	afsk_mod_init(&m, 8000);
	afsk_mod_mark_gain(&m, 0xFFFF);	// 16 times: held at full scale, not wrapped
	CHECK(afsk_mod(&m, tones, 24, 30000, even, 200) == n, "large gain");
	int top = 0;
	bool clipped = true;
	for (size_t i = 0; i < n; i++) {
		int v = even[i] < 0 ? -even[i] : even[i];
		top = v > top ? v : top;
		clipped = clipped && ((even[i] > 0) == (plain[i] > 0) || plain[i] == 0 || even[i] == 0);
	}
	CHECK(top >= 32700 && top <= 32767, "mark held at full scale: %d", top);
	CHECK(clipped, "no sample wrapped (its sign follows the plain output)");
}

// --- APRS formats ---

static void test_position_build(void)
{
	char out[128];
	aprs_report_t r;
	memset(&r, 0, sizeof(r));
	// APRS101 chapter 8 example: 49 03.50 N, 072 01.75 W, symbol /-
	r.pos.lat = 490583333;
	r.pos.lon = -720291667;
	r.pos.course = APRS_COURSE_NONE;
	r.pos.speed_kn = APRS_SPEED_NONE;
	r.pos.alt_m = APRS_ALT_NONE;
	r.pos.sym_table = '/';
	r.pos.sym_code = '-';
	aprs_build_position(&r, out, sizeof(out));
	CHECK(strcmp(out, "!4903.50N/07201.75W-") == 0, "uncompressed %s", out);
	r.messaging = true;
	r.pos.course = 88;
	r.pos.speed_kn = 36;
	r.pos.alt_m = 1000;	// 3281 ft
	r.comment = "Hello";
	aprs_build_position(&r, out, sizeof(out));
	CHECK(strcmp(out, "=4903.50N/07201.75W-088/036/A=003281Hello") == 0, "with extension %s", out);
	r.ambiguity = 2;
	r.pos.alt_m = APRS_ALT_NONE;
	r.comment = NULL;
	aprs_build_position(&r, out, sizeof(out));
	CHECK(strcmp(out, "=4903.  N/07201.  W-088/036") == 0, "ambiguity %s", out);
	// APRS101 chapter 9 worked example: 49 30 N, 072 45 W, course 88, speed 36.2 kn -> "/5L!!<*e7>7P"
	r.ambiguity = 0;
	r.compressed = true;
	r.pos.lat = 495000000;
	r.pos.lon = -727500000;
	r.pos.sym_code = '>';
	aprs_build_position(&r, out, sizeof(out));
	CHECK(strncmp(out, "=/5L!!<*e7>7P", 13) == 0 && strlen(out) == 14, "compressed %s", out);
	// south / east
	r.compressed = false;
	r.pos.lat = -338688000;		// 33 52.13 S (Sydney)
	r.pos.lon = 1512093000;		// 151 12.56 E
	r.pos.course = APRS_COURSE_NONE;
	aprs_build_position(&r, out, sizeof(out));
	CHECK(strcmp(out, "=3352.13S/15112.56E>") == 0, "south east %s", out);
	// status, message, ack
	aprs_build_status("On the air", out, sizeof(out));
	CHECK(strcmp(out, ">On the air") == 0, "status");
	aprs_build_message("Q1ABC-9", "Hi {there}|", "42", out, sizeof(out));
	CHECK(strcmp(out, ":Q1ABC-9  :Hi  there} {42") == 0, "message %s", out);
	aprs_build_ack("Q1ABC-9", "42", false, out, sizeof(out));
	CHECK(strcmp(out, ":Q1ABC-9  :ack42") == 0, "ack %s", out);
	CHECK(aprs_build_status("x", out, 2) == 0, "too small");
}

static void test_position_parse(void)
{
	aprs_parsed_t p;
	ax25_addr_t dst = addr("APRS");
	const char *s = "=4903.50N/07201.75W-088/036/A=003281Hello";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.type == APRS_T_POSITION && p.messaging, "type");
	CHECK(p.has_pos && llabs(p.pos.lat - 490583333) < 2000 && llabs(p.pos.lon + 720291667) < 2000, "lat lon %d %d",
	      p.pos.lat, p.pos.lon);
	CHECK(p.pos.course == 88 && p.pos.speed_kn == 36 && p.pos.alt_m == 1000, "ext %u %u %d", p.pos.course,
	      p.pos.speed_kn, p.pos.alt_m);
	CHECK(p.text_len == 14 && memcmp(p.text, "/A=003281Hello", 14) == 0, "comment");
	// with a timestamp
	s = "@092345z4903.50N/07201.75W>";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.has_pos && p.pos.sym_code == '>', "timestamp");
	// compressed (the chapter 9 example)
	s = "=/5L!!<*e7>7P[";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.has_pos, "compressed");
	CHECK(llabs(p.pos.lat - 495000000) < 300 && llabs(p.pos.lon + 727500000) < 300, "compressed pos %d %d",
	      p.pos.lat, p.pos.lon);
	CHECK(p.pos.course == 88 && p.pos.speed_kn == 36, "compressed cs %u %u", p.pos.course, p.pos.speed_kn);
	// compressed altitude (T with the GGA source): cs = "S]" -> 1.002^((50 * 91) + 60) ft = 10004 ft
	s = "!/5L!!<*e7>S]S";	// T = 'S' = 50: bits 4-3 = 10
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.pos.alt_m > 3040 && p.pos.alt_m < 3060,
	      "compressed altitude %d", p.pos.alt_m);
	// object and item
	s = ";LEADER   *092345z4903.50N/07201.75W>088/036";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.type == APRS_T_OBJECT &&
	      strcmp(p.name, "LEADER") == 0 && !p.killed && p.pos.course == 88, "object %s", p.name);
	s = ")AID #2!4903.50N/07201.75WA";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.type == APRS_T_ITEM &&
	      strcmp(p.name, "AID #2") == 0, "item %s", p.name);
	// weather: the extension is wind
	s = "!4903.50N/07201.75W_220/004g005t077";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.type == APRS_T_WEATHER &&
	      p.pos.course == APRS_COURSE_NONE, "weather");
	// junk
	s = "!49x3.50N/07201.75W-";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.type == APRS_T_UNKNOWN, "junk");
}

// Mic-E by hand from APRS101 chapter 10: 33 25.64 N, 112 07.74 W, 20 kn, course 251, M0 (off duty), symbol /j.
// Destination: digits 3 3 2 5 6 4; message bits 1 1 1 (standard: P-Y), north (P-Y), longitude offset (P-Y), west (P-Y)
// -> "SSRUVT". Information: '`', lon 112 - 100 = 12 + 28 = '(', minutes 7 + 88 = '_', hundredths 74 + 28 = 'f',
// speed tens 2 + 80 + 28 = 'n', units 0 x 10 + course hundreds 2 + 4 + 28 = '"', course 51 + 28 = 'O', 'j', '/'
static void test_mice(void)
{
	aprs_parsed_t p;
	ax25_addr_t dst = addr("SSRUVT");
	const char *s = "`(_fn\"Oj/";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.type == APRS_T_MICE && p.has_pos, "mic-e");
	int32_t lat = 330000000 + (int32_t)(2564LL * APRS_DEG / 6000), lon = -(1120000000 + (int32_t)(774LL * APRS_DEG / 6000));
	CHECK(llabs(p.pos.lat - lat) < 100 && llabs(p.pos.lon - lon) < 100, "mic-e pos %d %d", p.pos.lat, p.pos.lon);
	CHECK(p.pos.speed_kn == 20 && p.pos.course == 251, "mic-e speed %u course %u", p.pos.speed_kn, p.pos.course);
	CHECK(p.pos.sym_code == 'j' && p.pos.sym_table == '/' && p.mice_msg == 0, "mic-e sym / msg %u", p.mice_msg);
	// south, east, no offset (lon 12), emergency (000 = all 0-9), altitude "4T}" with a ']' radio type
	dst = addr("332564");
	s = "`(_fn\"Oj/]\"4T}hello";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, strlen(s), &p) && p.has_pos, "mic-e 2");
	CHECK(p.pos.lat < 0 && p.pos.lon > 0 && p.pos.lon / APRS_DEG == 12, "mic-e hemispheres %d %d", p.pos.lat,
	      p.pos.lon);
	CHECK(p.mice_msg == 7, "emergency %u", p.mice_msg);
	// '"' = 1, '4' = 19, 'T' = 51: (1 x 91 + 19) x 91 + 51 - 10000 = 61 m
	CHECK(p.pos.alt_m == (1 * 91 + 19) * 91 + 51 - 10000, "mic-e altitude %d", p.pos.alt_m);
	CHECK(p.text_len == 5 && memcmp(p.text, "hello", 5) == 0, "mic-e comment");
	// custom message (A-K in the first three)
	dst = addr("A32U6T");
	CHECK(aprs_parse(&dst, (const uint8_t *)"`(_fn\"Oj/", 9, &p) && p.mice_msg >= 8, "custom %u", p.mice_msg);
	dst = addr("APRS");
	CHECK(aprs_parse(&dst, (const uint8_t *)"`(_fn\"Oj/", 9, &p) && p.type == APRS_T_UNKNOWN, "bad mic-e dest");
}

static void test_messages(void)
{
	aprs_parsed_t p;
	const char *s = ":Q0TEST-7 :Hello there{123";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && p.type == APRS_T_MESSAGE, "message");
	CHECK(strcmp(p.addressee, "Q0TEST-7") == 0 && strcmp(p.msgno, "123") == 0 && p.text_len == 11 &&
	      memcmp(p.text, "Hello there", 11) == 0 && !p.ack, "fields");
	s = ":Q0TEST   :ack123";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && p.ack && strcmp(p.msgno, "123") == 0, "ack");
	s = ":Q0TEST   :rej7";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && p.rej && strcmp(p.msgno, "7") == 0, "rej");
	s = ":Q0TEST   :ack12}";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && p.ack && strcmp(p.msgno, "12") == 0, "ack of a reply-ack");
	s = ":Q0TEST   :ack12 \r";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && p.ack && strcmp(p.msgno, "12") == 0, "padded ack");
	// Texts that start with the same letters
	s = ":Q0TEST   :acknowledged{12";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && !p.ack && strcmp(p.msgno, "12") == 0 && p.text_len == 12,
	      "acknowledged %s", p.msgno);
	s = ":Q0TEST   :acked{15";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && !p.ack && strcmp(p.msgno, "15") == 0 && p.text_len == 5,
	      "acked %s", p.msgno);
	s = ":Q0TEST   :rejoin at 5pm";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && !p.rej && p.msgno[0] == '\0' && p.text_len == 13,
	      "rejoin %s", p.msgno);
	// 1.1 reply-ack: "{MM}AA"
	s = ":Q0TEST   :Hi{AB}CD";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && strcmp(p.msgno, "AB") == 0 && p.text_len == 2,
	      "reply-ack %s", p.msgno);
	s = ":BLN1     :Bulletin";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && strcmp(p.addressee, "BLN1") == 0 &&
	      p.msgno[0] == '\0', "bulletin");
	s = ">Status text";
	CHECK(aprs_parse(NULL, (const uint8_t *)s, strlen(s), &p) && p.type == APRS_T_STATUS && p.text_len == 11,
	      "status");
}

static void test_geo(void)
{
	// one degree of latitude: 111.2 km
	uint32_t d = aprs_distance_m(0, 0, APRS_DEG, 0);
	CHECK(d > 111100 && d < 111300, "1 deg %u", d);
	CHECK(aprs_bearing_deg(0, 0, APRS_DEG, 0) == 0, "north");
	CHECK(aprs_bearing_deg(0, 0, 0, APRS_DEG) == 90, "east");
	CHECK(aprs_bearing_deg(0, 0, -APRS_DEG, 0) == 180, "south");
	CHECK(aprs_bearing_deg(0, 0, 0, -APRS_DEG) == 270, "west");
	// across the date line: 179.5 E to 179.5 W is 1 degree of longitude on the equator
	d = aprs_distance_m(0, 1795000000, 0, -1795000000);
	CHECK(d > 111100 && d < 111300, "date line %u", d);
	char b[4];
	aprs_base91(15427503, 4, b);
	CHECK(memcmp(b, "5L!!", 4) == 0 && aprs_base91_value("5L!!", 4) == 15427503, "base91");
}

// The range Stations heard shows (aprs_distance_m, aprs_bearing_deg), at its limits (BVA)
#define HALF_EARTH_M	20015087u	// pi * 6371 km, the farthest two points can be
#define LAT_MAX		(90 * APRS_DEG)
#define LON_MAX		(180 * APRS_DEG)

static void test_geo_limits(void)
{
	static const struct {
		const char *name;
		int32_t lat1, lon1, lat2, lon2;
		uint32_t lo, hi;	// meters
		int deg;		// -1: any
	} cases[] = {
		{ "same point", 337000000, -841000000, 337000000, -841000000, 0, 0, -1 },
		{ "1e-7 deg apart: 1 cm", 0, 0, 1, 0, 0, 1, -1 },
		{ "999 m north (last m)", 0, 0, 89845, 0, 998, 1000, 0 },
		{ "1000 m north (first 0.1 km)", 0, 0, 89932, 0, 999, 1001, 0 },
		{ "1 deg north", 0, 0, APRS_DEG, 0, 111100, 111300, 0 },
		{ "pole to pole", LAT_MAX, 0, -LAT_MAX, 0, HALF_EARTH_M - 50, HALF_EARTH_M + 50, 180 },
		{ "north pole, any longitude: the same point", LAT_MAX, 0, LAT_MAX, 1234567890, 0, 5, -1 },
		{ "antipodes on the equator", 0, 0, 0, LON_MAX, HALF_EARTH_M - 50, HALF_EARTH_M + 50, -1 },
		{ "antipodes off the equator", 337000000, -841000000, -337000000, 959000000, HALF_EARTH_M - 50,
		  HALF_EARTH_M + 50, -1 },
		{ "180 E is 180 W", 0, LON_MAX, 0, -LON_MAX, 0, 5, -1 },
		{ "across the date line, westward", 0, 1795000000, 0, -1795000000, 111100, 111300, 90 },
		{ "across the date line, eastward", 0, -1795000000, 0, 1795000000, 111100, 111300, 270 },
		// bearing: the quadrant edges and the wrap at north
		{ "N", 0, 0, 1000000, 0, 0, HALF_EARTH_M, 0 },
		{ "E", 0, 0, 0, 1000000, 0, HALF_EARTH_M, 90 },
		{ "S", 0, 0, -1000000, 0, 0, HALF_EARTH_M, 180 },
		{ "W", 0, 0, 0, -1000000, 0, HALF_EARTH_M, 270 },
		{ "NE", 0, 0, 1000000, 1000000, 0, HALF_EARTH_M, 45 },
		{ "359.4: 359", 0, 0, 1000000, -10472, 0, HALF_EARTH_M, 359 },
		{ "359.6: rounds to 0, not 360", 0, 0, 1000000, -6981, 0, HALF_EARTH_M, 0 },
		{ "0.4: 0", 0, 0, 1000000, 6981, 0, HALF_EARTH_M, 0 },
		{ "0.6: 1", 0, 0, 1000000, 10472, 0, HALF_EARTH_M, 1 },
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		uint32_t d = aprs_distance_m(cases[i].lat1, cases[i].lon1, cases[i].lat2, cases[i].lon2);
		uint16_t b = aprs_bearing_deg(cases[i].lat1, cases[i].lon1, cases[i].lat2, cases[i].lon2);
		CHECK(d >= cases[i].lo && d <= cases[i].hi, "geo %s: %u m", cases[i].name, d);
		CHECK(b < 360 && (cases[i].deg < 0 || b == cases[i].deg), "geo %s: %u deg", cases[i].name, b);
	}
}

static int32_t fuzz_coord(fuzz_t *f, int32_t max)
{
	// one in four on a limit, or just inside it: the poles, the date line, the antipodes come up often
	switch (fuzz_below(f, 8)) {
	case 0: return max;
	case 1: return -max;
	case 2: return max - (int32_t)fuzz_below(f, 1000);
	case 3: return 0;
	default: return (int32_t)((int64_t)fuzz_below(f, 2u * (uint32_t)max + 1u) - max);
	}
}

// Properties over seeded random pairs (PBT, fuzz.h): the distance is symmetric, 0 from a point to itself and at most
// half the circumference; the bearing is in [0, 360); the same longitude 360 degrees on (where int32 holds it) changes
// nothing; the distance obeys the triangle inequality (metamorphic)
static void test_geo_props(void)
{
	fuzz_t f;
	fuzz_init(&f, 0x6E0);
	long n = fuzz_iters(20000), bad = 0;
	for (long i = 0; i < n && bad < 5; i++) {
		int32_t la1 = fuzz_coord(&f, LAT_MAX), lo1 = fuzz_coord(&f, LON_MAX);
		int32_t la2 = fuzz_coord(&f, LAT_MAX), lo2 = fuzz_coord(&f, LON_MAX);
		int32_t la3 = fuzz_coord(&f, LAT_MAX), lo3 = fuzz_coord(&f, LON_MAX);
		if (i % 4 == 0) {	// near the antipode of the first point
			la2 = -la1 + (int32_t)fuzz_below(&f, 2001) - 1000;
			lo2 = lo1 > 0 ? lo1 - LON_MAX : lo1 + LON_MAX;
		}
		uint32_t d12 = aprs_distance_m(la1, lo1, la2, lo2), d21 = aprs_distance_m(la2, lo2, la1, lo1);
		uint32_t d13 = aprs_distance_m(la1, lo1, la3, lo3), d23 = aprs_distance_m(la2, lo2, la3, lo3);
		uint16_t b = aprs_bearing_deg(la1, lo1, la2, lo2);
		// The triangle with 5 km to spare: near the antipode, 1 - a in float steps by 1.2e-7, which is 2.2 km of arc
		bool ok = d12 <= HALF_EARTH_M + 50u && (d12 > d21 ? d12 - d21 : d21 - d12) <= 2u &&
			  aprs_distance_m(la1, lo1, la1, lo1) == 0 && b < 360 && d13 <= d12 + d23 + 5000u;
		// 360 degrees on: float rounding of the angle (1e-7 rad is 0.6 m) is all that may change. The bearing only
		// where it means something: not at the point itself, near its antipode or from a pole (every way leads there)
		int64_t shifted = (int64_t)lo2 + (lo2 < 0 ? 360 : -360) * (int64_t)APRS_DEG;
		if (shifted >= INT32_MIN && shifted <= INT32_MAX && d12 > 1000u && d12 < HALF_EARTH_M - 10000u &&
		    la1 < LAT_MAX - 100000 && la1 > -LAT_MAX + 100000) {
			uint32_t ds = aprs_distance_m(la1, lo1, la2, (int32_t)shifted);
			int db = (int)aprs_bearing_deg(la1, lo1, la2, (int32_t)shifted) - (int)b;
			db = db < -180 ? db + 360 : db > 180 ? db - 360 : db;
			uint32_t tol = d12 < HALF_EARTH_M / 2u ? 20u : 5000u;	// the far half: float as near the antipode
			ok = ok && (ds > d12 ? ds - d12 : d12 - ds) <= tol && db >= -1 && db <= 1;
		}
		if (!ok) {
			bad++;
			CHECK(false, "geo props (%d,%d)-(%d,%d)-(%d,%d): %u/%u m, %u deg, %u+%u", la1, lo1, la2, lo2, la3,
			      lo3, d12, d21, b, d13, d23);
		}
	}
}

// The reference the integer and polynomial math is held to: the haversine and the initial bearing in long double
static void geo_ref(int32_t la1, int32_t lo1, int32_t la2, int32_t lo2, long double *m, long double *deg)
{
	const long double k = 3.14159265358979323846264338327950288L / 180.0L / 1e7L;
	long double p1 = la1 * k, p2 = la2 * k, dp = p2 - p1, dl = ((long double)lo2 - lo1) * k;
	long double a = sinl(dp / 2) * sinl(dp / 2) + cosl(p1) * cosl(p2) * sinl(dl / 2) * sinl(dl / 2);
	if (a > 1)
		a = 1;
	*m = 6371000.0L * 2 * atan2l(sqrtl(a), sqrtl(1 - a));
	long double b = atan2l(sinl(dl) * cosl(p2), cosl(p1) * sinl(p2) - sinl(p1) * cosl(p2) * cosl(dl)) * 180 /
		3.14159265358979323846264338327950288L;
	*deg = b < 0 ? b + 360 : b;
}

// Known pairs (the reference values are the haversine on a 6371 km sphere, worked out by hand with 1e-7 degree
// inputs): ranges from 50 m to nearly half the globe, the date line, the antipode region and a pole
static void test_geo_known(void)
{
	static const struct {
		const char *name;
		int32_t lat1, lon1, lat2, lon2;
		uint32_t m;	// meters
		int deg;	// whole degrees, rounded
	} cases[] = {
		{ "50 m east at 33.7 N", 337000000, -841000000, 337000000, -840994601, 50, 90 },
		{ "London to Paris", 515074000, -1278000, 488566000, 23522000, 343556, 148 },
		{ "Anchorage to Tokyo, over the date line", 612181000, -1499003000, 356762000, 1396503000, 5565987, 273 },
		{ "Sydney to Santiago", -338688000, 1512093000, -334489000, -706693000, 11346715, 145 },
		{ "Quito to Singapore", -1800000, -784700000, 13500000, 1038200000, 19729165, 297 },
		{ "over the pole", 899000000, 100000000, 899000000, -1700000000, 22239, 0 },
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		uint32_t d = aprs_distance_m(cases[i].lat1, cases[i].lon1, cases[i].lat2, cases[i].lon2);
		uint16_t b = aprs_bearing_deg(cases[i].lat1, cases[i].lon1, cases[i].lat2, cases[i].lon2);
		uint32_t tol = 2u + cases[i].m / 5000u;	// 2e-4 of the range (the measured worst: 1.4e-4 at 100 km)
		CHECK(d + tol >= cases[i].m && d <= cases[i].m + tol, "known %s: %u m, want %u", cases[i].name, d,
		      cases[i].m);
		CHECK(b == cases[i].deg, "known %s: %u deg, want %d", cases[i].name, b, cases[i].deg);
	}
}

// Against the reference over seeded random pairs at every range from a few meters to the globe: the distance within
// 2 m + 2e-4 of itself (the polynomials give 150 m at worst; the poles are left to test_geo_limits), the bearing
// within the rounding to a degree, wherever it means something
static void test_geo_accuracy(void)
{
	fuzz_t f;
	fuzz_init(&f, 0x6E1);
	long n = fuzz_iters(100000), bad = 0;
	for (long i = 0; i < n && bad < 5; i++) {
		int32_t la1 = fuzz_coord(&f, LAT_MAX), lo1 = fuzz_coord(&f, LON_MAX), la2, lo2;
		static const int32_t span[] = { 100, 10000, 1000000, 100000000, 1000000000 };	// 1e-7 degree
		int32_t sp = span[fuzz_below(&f, 5)];
		int64_t a = (int64_t)la1 + (int64_t)fuzz_below(&f, 2u * (uint32_t)sp + 1u) - sp;
		int64_t b = (int64_t)lo1 + (int64_t)fuzz_below(&f, 2u * (uint32_t)sp + 1u) - sp;
		la2 = (int32_t)(a > LAT_MAX ? LAT_MAX : a < -LAT_MAX ? -LAT_MAX : a);
		lo2 = (int32_t)(b > LON_MAX ? b - 2 * (int64_t)LON_MAX : b < -LON_MAX ? b + 2 * (int64_t)LON_MAX : b);
		if (i % 5 == 4) {
			la2 = fuzz_coord(&f, LAT_MAX);
			lo2 = fuzz_coord(&f, LON_MAX);
		}
		long double m, deg;
		geo_ref(la1, lo1, la2, lo2, &m, &deg);
		// not within a kilometer of a pole: the float's step in the latitude is a few meters of cosine there
		if (la1 > LAT_MAX - 10000 || la1 < -LAT_MAX + 10000 || la2 > LAT_MAX - 10000 ||
		    la2 < -LAT_MAX + 10000) {
			continue;
		}
		uint32_t d = aprs_distance_m(la1, lo1, la2, lo2);
		long double e = d > m ? d - m : m - d;
		bool ok = e <= 2.0L + m / 5000.0L;
		// Nor near the antipode: the course to a point on the far side of the globe is any of them. The bearing's y
		// and x both go to zero there and their signs are rounding noise (on the equator, 180 degrees of longitude
		// away: 270 degrees on one libm and compiler, 90 on another), so the reference is as free to pick a side
		// as the code is. The distance is checked all the same
		if (m > 20.0L && m < 20015087.0L - 1000.0L && la1 < LAT_MAX - 10000000 && la1 > -LAT_MAX + 10000000 && la2 < LAT_MAX - 10000000 &&
		    la2 > -LAT_MAX + 10000000) {
			long double eb = fabsl((long double)aprs_bearing_deg(la1, lo1, la2, lo2) - deg);
			ok = ok && (eb <= 0.6L || eb >= 359.4L);
		}
		if (!ok) {
			bad++;
			CHECK(false, "geo accuracy (%d,%d)-(%d,%d): %u m, ref %.1Lf, %u deg, ref %.2Lf", la1, lo1, la2, lo2, d,
			      m, aprs_bearing_deg(la1, lo1, la2, lo2), deg);
		}
	}
}

// What goes on the air: the compressed speed byte for every speed from 0 knots up to (not including) unknown is round(ln(knots + 1) /
// ln 1.08), at most 89, as the formula in the reference gives it (checked here in double; its nearest tie to a whole
// byte is 0.0007 away, so any float evaluation gives the same byte)
static void test_compressed_speed_byte(void)
{
	for (uint32_t kn = 0; kn < APRS_SPEED_NONE; kn++) {
		aprs_report_t r = { .compressed = true, .pos = { .lat = 337000000, .lon = -841000000, .course = 90,
			.speed_kn = (uint16_t)kn, .alt_m = APRS_ALT_NONE, .sym_table = '/', .sym_code = '>' } };
		char o[64];
		size_t len = aprs_build_position(&r, o, sizeof o);
		double s = floor(log((double)kn + 1.0) / log(1.08) + 0.5);
		char want = (char)(33 + (s > 89.0 ? 89 : (int)s));
		if (len != 14 || o[11] != '!' + 22 || o[12] != want) {	// '!', table, 8 chars, symbol, then c and s
			CHECK(false, "speed byte for %u kn: '%c' want '%c' (len %zu)", kn, len > 12 ? o[12] : '?', want, len);
			break;
		}
	}
}

// What is heard: every course / speed pair of a compressed position gives the knots 1.08^s - 1 rounded and the course
// 4 degrees a step, and every GGA altitude pair gives 1.002f^n feet in meters rounded (1.002f, the single-precision
// constant the formula was always evaluated with, is 1.0019999743) exactly
static void test_compressed_decode_all(void)
{
	ax25_addr_t dst = addr("APRS");
	for (int c = 33; c <= 123; c++) {
		for (int sp = 33; sp <= 123; sp++) {
			char s[16];
			aprs_parsed_t p;
			snprintf(s, sizeof s, "=/5L!!<*e7>%c%c%c", c, sp, '!' + 0x22);
			bool ok = aprs_parse(&dst, (const uint8_t *)s, 14, &p);
			uint32_t kn = (uint32_t)floor(pow(1.08, sp - 33) - 1.0 + 0.5);
			int crs = (c - 33) * 4;
			if (c - 33 <= 89 && (!ok || p.pos.speed_kn != kn || p.pos.course != (crs ? (uint16_t)crs : (uint16_t)APRS_COURSE_NONE))) {
				CHECK(false, "cs %d %d: %u kn %u deg, want %u kn %d", c, sp, p.pos.speed_kn, p.pos.course, kn, crs);
				return;
			}
			snprintf(s, sizeof s, "=/5L!!<*e7>%c%c%c", c, sp, '!' + 0x10);	// source GGA: cs is the altitude
			ok = aprs_parse(&dst, (const uint8_t *)s, 14, &p);
			long double m = powl(1.00199997425079345703125L, (c - 33) * 91 + (sp - 33)) * 0.3048L;
			if (!ok || p.pos.alt_m != (int32_t)floorl(m + 0.5L)) {
				CHECK(false, "alt %d %d: %d m, want %Lf", c, sp, p.pos.alt_m, m);
				return;
			}
		}
	}
}

// --- NMEA ---

static void test_nmea(void)
{
	nmea_fix_t f;
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n";
	CHECK(nmea_parse(rmc, strlen(rmc), &f) && f.kind == NMEA_RMC && f.fix, "rmc");
	CHECK(f.lat == 481173000 && f.lon == 115166666, "rmc pos %d %d", f.lat, f.lon);
	CHECK(f.speed_kn10 == 224 && f.course10 == 844 && f.date == 230394 && f.utc_hms == 123519, "rmc fields");
	const char *gga = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47";
	CHECK(nmea_parse(gga, strlen(gga), &f) && f.kind == NMEA_GGA && f.fix && f.sats == 8 && f.alt_dm == 5454,
	      "gga %d", f.alt_dm);
	const char *bad = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6B";
	CHECK(!nmea_parse(bad, strlen(bad), &f), "bad checksum");
	const char *nofix = "$GNRMC,000000,V,,,,,,,010120,,,N*4F";
	bool ok = nmea_parse(nofix, strlen(nofix), &f);
	CHECK(ok && !f.fix, "no fix (ok=%d)", ok);
	const char *gsv = "$GPGSV,1,1,00*79";
	CHECK(!nmea_parse(gsv, strlen(gsv), &f), "other sentence");
	// west / south, a long longitude
	const char *ws = "$GPRMC,010203,A,3352.1300,S,15112.5600,W,0.0,,010125,,*3B";
	ok = nmea_parse(ws, strlen(ws), &f);
	CHECK(ok && f.lat < 0 && f.lon < -1500000000, "south west ok=%d %d %d", ok, f.lat, f.lon);
}

// --- nmea_parse_unchecked: DMR APRS on UDP 10110 (#401), tested by classes (EP), edges (BVA) and properties (PBT) ---

// body ("GPRMC,...", no $ or *) -> "$body*hh"
static size_t nmea_with_sum(const char *body, char *out, size_t cap)
{
	uint8_t sum = 0;
	for (const char *c = body; *c; c++)
		sum ^= (uint8_t)*c;
	return (size_t)snprintf(out, cap, "$%s*%02X", body, sum);
}

typedef struct {
	const char *s;
	size_t n;	// with the NULs in s
	bool ok;	// parsed
	bool fix;
	int32_t lat, lon;
} nmea_case_t;
#define NC(str, ...) { str, sizeof(str) - 1, __VA_ARGS__ }

static void nmea_cases(const nmea_case_t *t, size_t count, const char *what)
{
	for (size_t i = 0; i < count; i++) {
		nmea_fix_t f;
		bool ok = nmea_parse_unchecked((const uint8_t *)t[i].s, t[i].n, &f);
		CHECK(ok == t[i].ok && (!ok || (f.fix == t[i].fix && (!f.fix || (f.lat == t[i].lat && f.lon == t[i].lon)))),
		      "%s %u: ok=%d fix=%d %d %d", what, (unsigned)i, ok, f.fix, f.lat, f.lon);
	}
}

static void test_nmea_unchecked(void)
{
	// EP: one case per class. The first is the sentence a stock radio sent on air (report 4)
	static const nmea_case_t ep[] = {
		NC("$GPRMC,062544.000,A,3000.0000,N,8700.0000\0,W,0.00,0.00,051126,,,A\0", true, true, 300000000, -870000000),
		NC("$GPRMC,062544.000,A,3000.0000,N,08700.0000,W,0.00,0.00,051126,,,A*70\r\n", true, true, 300000000,
		   -870000000),								// strict, with *hh
		NC("$GPRMC,062544.000,A,3000.0000,N,08700.0000,W,0.00,0.00,051126,,,A*71", false, false, 0, 0),	// *hh wrong
		NC("$GPRMC,062544.000,A,3000.0000,N,08700.0000,W,0.00,0.00,051126,,,A", true, true, 300000000, -870000000),
		NC("$GPRMC,062544.000,A,3000.0000,N,8700.0000,W,,,051126,,,A", true, true, 300000000, -870000000),	// 4 digits
		NC("$GPGGA,062544,3000.0000,S,08700.0000,E,1,08,0.9,5.0,M,,M,,", true, true, -300000000, 870000000),
		NC("$GPRMC,062544.000,V,,,,,,,051126,,,N", true, false, 0, 0),		// void status: parsed, no fix
		NC("$GPRMC,062544.000,A,3000.0000,,08700.0000,W,,,051126", false, false, 0, 0),	// missing hemisphere
		NC("$GPRMC,062544.000,A,3000.0000,X,08700.0000,W,,,051126", false, false, 0, 0),	// not a hemisphere
		NC("$GPGSV,1,1,00,,,,", false, false, 0, 0),					// another sentence
		NC("GPRMC,062544.000,A,3000.0000,N,08700.0000,W,,,051126", false, false, 0, 0),	// no $
		NC("$GPRMC,062544.000,A,3000.0000,N,08700.0000,W,,,051126*", false, false, 0, 0),	// * without digits
		NC("", false, false, 0, 0),
		NC("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", false, false, 0, 0),			// only NULs
		NC("\x7e\xff\x01garbage,,,,,,,\x80", false, false, 0, 0),
	};
	nmea_cases(ep, sizeof ep / sizeof ep[0], "EP");

	// BVA: latitude and longitude at 90 / 180 degrees, the minutes at 60
	static const nmea_case_t bva[] = {
		NC("$GPRMC,0,A,8959.9999,N,17959.9999,E,,,0", true, true, 899999983, 1799999983),
		NC("$GPRMC,0,A,9000.0000,N,18000.0000,E,,,0", true, true, 900000000, 1800000000),
		NC("$GPRMC,0,A,9000.0000,S,18000.0000,W,,,0", true, true, -900000000, -1800000000),
		NC("$GPRMC,0,A,9000.0001,N,08700.0000,W,,,0", false, false, 0, 0),
		NC("$GPRMC,0,A,3000.0000,N,18000.0001,E,,,0", false, false, 0, 0),
		NC("$GPRMC,0,A,9059.9999,N,18059.9999,E,,,0", false, false, 0, 0),
		NC("$GPRMC,0,A,3059.9999,N,08700.0000,W,,,0", true, true, 309999983, -870000000),
		NC("$GPRMC,0,A,3060.0000,N,08700.0000,W,,,0", false, false, 0, 0),		// minutes 60: refused
		NC("$GPRMC,0,A,3000.0000,N,08760.0000,W,,,0", false, false, 0, 0),
		NC("$GPRMC,0,A,43000,N,08700,W,0,0,010100", false, false, 0, 0),		// wraps when scaled
	};
	nmea_cases(bva, sizeof bva / sizeof bva[0], "BVA");

	// BVA: the GGA altitude at the int32 edge (decimeters): beyond it, unknown (INT32_MIN), never wrapped or negated
	static const struct {
		const char *alt;
		int32_t dm;
	} alt[] = {
		{ "214748364.7", 2147483647 }, { "-214748364.7", -2147483647 },
		{ "214748364.8", INT32_MIN }, { "-214748364.8", INT32_MIN }, { "429496729.5", INT32_MIN },
	};
	for (size_t i = 0; i < sizeof alt / sizeof alt[0]; i++) {
		char line[96];
		nmea_fix_t f;
		snprintf(line, sizeof line, "$GPGGA,0,3000.0000,N,08700.0000,W,1,08,0.9,%s,M,,M,,", alt[i].alt);
		CHECK(nmea_parse_unchecked((const uint8_t *)line, strlen(line), &f) && f.fix && f.alt_dm == alt[i].dm,
		      "altitude %s: %d", alt[i].alt, f.alt_dm);
	}

	// BVA: a number at the 32-bit edge (x 1e5 for the coordinates). The digit loop keeps a margin of 9, so the largest
	// taken is 4294967289
	uint32_t v;
	CHECK(nmea_number("42949.67289", 11, 5, &v) && v == 4294967289u, "the largest");
	CHECK(!nmea_number("42949.67290", 11, 5, &v), "one more");
	CHECK(nmea_number("42949", 5, 5, &v) && v == 4294900000u, "42949 x 1e5");
	CHECK(!nmea_number("42950", 5, 5, &v), "42950 x 1e5 wraps");

	// BVA: the length. NMEA_LINE_MAX (88: 82 by the standard and some slack) with its "*hh"; without one, the body
	// may be 3 shorter (it is added). The utc field's decimals pad the sentence to the length wanted
	for (int len = NMEA_LINE_MAX - 1; len <= NMEA_LINE_MAX + 1; len++) {
		char body[128], line[136];
		int pad = len - 3 - (int)strlen("$GPRMC,0.,A,3000.0000,N,08700.0000,W,,,0");
		snprintf(body, sizeof body, "GPRMC,0.%0*d,A,3000.0000,N,08700.0000,W,,,0", pad, 0);
		size_t n = nmea_with_sum(body, line, sizeof line);
		nmea_fix_t f;
		CHECK(n == (size_t)len, "built %u", (unsigned)n);
		CHECK(nmea_parse_unchecked((const uint8_t *)line, n, &f) == (len <= NMEA_LINE_MAX), "with *hh, %d", len);
		CHECK(nmea_parse(line, n, &f) == (len <= NMEA_LINE_MAX), "strict, %d", len);
		CHECK(nmea_parse_unchecked((const uint8_t *)line, n - 3, &f) == (len <= NMEA_LINE_MAX), "no *hh, %d", len);
	}

	// PBT 1 and 2: mutated sentences never crash or overread (fuzz_exact; SANITIZE=1), and whatever is accepted with
	// a fix lies within +-90 / +-180 degrees
	static const char *const seeds[] = {
		"$GPRMC,062544.000,A,3000.0000,N,8700.0000\0,W,0.00,0.00,051126,,,A\0",
		"$GPRMC,0,A,9000.0000,S,18000.0000,W,,,0",
		"$GPGGA,062544,3000.0000,S,08700.0000,E,1,08,0.9,5.0,M,,M,,*48",
		"$GPGGA,0,3000.0000,N,08700.0000,W,1,08,0.9,-214748364.7,M,,M,,",	// the altitude at its edge
	};
	static const size_t seed_len[] = { 66, 39, 61, 62 };
	fuzz_t fz;
	fuzz_init(&fz, 0x4E4D4541u);
	long iters = fuzz_iters(20000), accepted = 0;
	for (long i = 0; i < iters; i++) {
		uint8_t buf[NMEA_LINE_MAX + 32];
		int s = (int)fuzz_below(&fz, 4);
		memcpy(buf, seeds[s], seed_len[s]);
		int n = fuzz_mutate(&fz, buf, (int)seed_len[s], (int)sizeof buf);
		uint8_t *q = fuzz_exact(buf, n);
		nmea_fix_t f;
		if (nmea_parse_unchecked(q, (size_t)n, &f) && f.fix) {
			accepted++;
			CHECK(f.lat >= -900000000 && f.lat <= 900000000 && f.lon >= -1800000000 && f.lon <= 1800000000,
			      "fuzz %ld out of range %d %d", i, f.lat, f.lon);
		}
		if (nmea_parse((const char *)q, (size_t)n, &f) && f.fix) {
			CHECK(f.lat >= -900000000 && f.lat <= 900000000 && f.lon >= -1800000000 && f.lon <= 1800000000,
			      "fuzz %ld strict out of range %d %d", i, f.lat, f.lon);
		}
		free(q);
	}
	printf("# nmea_parse_unchecked fuzz: %ld sentences, %ld accepted with a fix\n", iters, accepted);

	// PBT 3, metamorphic: for a valid strict sentence at a random position, dropping the checksum, inserting NULs
	// and dropping the longitude's leading zero each give exactly the strict parse's position
	fuzz_init(&fz, 0x4D455441u);
	long rounds = fuzz_iters(5000);
	for (long i = 0; i < rounds; i++) {
		unsigned la = fuzz_below(&fz, 90), lo = fuzz_below(&fz, 180);
		unsigned lam = fuzz_below(&fz, 600000), lom = fuzz_below(&fz, 600000);
		char ns = fuzz_below(&fz, 2) ? 'N' : 'S', ew = fuzz_below(&fz, 2) ? 'E' : 'W';
		char body[96], line[104];
		snprintf(body, sizeof body, "GPRMC,062544.000,A,%02u%02u.%04u,%c,%03u%02u.%04u,%c,0.00,0.00,051126,,,A", la,
			 lam / 10000, lam % 10000, ns, lo, lom / 10000, lom % 10000, ew);
		size_t n = nmea_with_sum(body, line, sizeof line);
		nmea_fix_t ref, f;
		bool ok = nmea_parse(line, n, &ref) && ref.fix;
		CHECK(ok, "meta %ld strict: %s", i, line);
		if (!ok)
			continue;
		CHECK(nmea_parse_unchecked((const uint8_t *)line, n, &f) && f.lat == ref.lat && f.lon == ref.lon,
		      "meta %ld as is", i);
		CHECK(nmea_parse_unchecked((const uint8_t *)line, n - 3, &f) && f.lat == ref.lat && f.lon == ref.lon,
		      "meta %ld no checksum", i);
		uint8_t nul[160];
		size_t m = 0;
		for (size_t k = 0; k < n; k++) {
			while (fuzz_below(&fz, 8) == 0 && m < sizeof nul - n)
				nul[m++] = 0;
			nul[m++] = (uint8_t)line[k];
		}
		CHECK(nmea_parse_unchecked(nul, m, &f) && f.lat == ref.lat && f.lon == ref.lon, "meta %ld NULs", i);
		if (lo < 100) {
			char *comma = line;
			for (int c = 0; c < 5; c++)
				comma = strchr(comma, ',') + 1;	// the longitude
			memmove(comma, comma + 1, strlen(comma));	// "08700.0000" -> "8700.0000"; the checksum is stale now
			CHECK(nmea_parse_unchecked((const uint8_t *)line, strlen(line) - 3, &f) && f.lat == ref.lat &&
			      f.lon == ref.lon, "meta %ld 4-digit lon", i);
		}
	}
	printf("# nmea_parse_unchecked metamorphic: %ld positions\n", rounds);
}

// GSV / GSA (nmea_sky.c): a GPS + BeiDou receiver's round, satellites dropped when a round no longer lists them, a
// mixed GN talker with and without the NMEA 4.1 system ID, the used set rebuilt each round
static void sky_feed(nmea_sky_t *k, const char *body)
{
	char s[96];
	uint8_t sum = 0;
	for (const char *c = body; *c; c++)
		sum ^= (uint8_t)*c;
	snprintf(s, sizeof s, "$%s*%02X", body, sum);
	nmea_sky_sentence(k, s, strlen(s));
}

static const sky_sat_t *sky_find(const nmea_sky_t *k, uint8_t sys, uint8_t num)
{
	for (uint8_t i = 0; i < k->n; i++)
		if (k->sat[i].sys == sys && k->sat[i].num == num)
			return &k->sat[i];
	return NULL;
}

static void test_nmea_sky(void)
{
	nmea_sky_t k;
	nmea_sky_init(&k);
	CHECK(sizeof(sky_sat_t) == 4, "sky_sat_t is %u bytes", (unsigned)sizeof(sky_sat_t));
	sky_feed(&k, "GNGGA,123519,4807.038,N,01131.000,E,1,05,1.2,545.4,M,46.9,M,,");
	sky_feed(&k, "GPGSA,A,3,02,05,12,,,,,,,,,,2.1,1.2,1.7");
	sky_feed(&k, "BDGSA,A,3,06,09,,,,,,,,,,,2.1,1.2,1.7");
	sky_feed(&k, "GPGSV,2,1,05,02,62,048,44,05,35,120,40,12,18,210,31,18,08,331,18");
	sky_feed(&k, "GPGSV,2,2,05,29,,,");
	sky_feed(&k, "BDGSV,1,1,03,06,52,080,36,09,27,190,33,16,13,020,");
	sky_feed(&k, "GNRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W");
	CHECK(k.n == 8 && k.mode == 3, "round: %u sats mode %u", k.n, k.mode);
	const sky_sat_t *s = sky_find(&k, SKY_GPS, 2);
	CHECK(s && s->elev == 62 && s->az2 == 24 && s->snr == 44 && nmea_sky_used(&k, s), "G2");
	s = sky_find(&k, SKY_GPS, 18);
	CHECK(s && s->az2 == 165 && !nmea_sky_used(&k, s), "G18 az 331 unused");
	s = sky_find(&k, SKY_GPS, 29);
	CHECK(s && s->elev == SKY_ELEV_NONE && s->az2 == SKY_AZ_NONE && s->snr == 0, "G29 no position");
	s = sky_find(&k, SKY_BEIDOU, 9);
	CHECK(s && nmea_sky_used(&k, s), "C9 used");
	s = sky_find(&k, SKY_BEIDOU, 16);
	CHECK(s && s->snr == 0 && !nmea_sky_used(&k, s), "C16 not tracked");

	// next round: G18 set, BeiDou unchanged; the used set is the new GSA's only
	sky_feed(&k, "GPGSA,A,2,02,12,,,,,,,,,,,3.0,2.0,2.2");
	sky_feed(&k, "BDGSA,A,1,,,,,,,,,,,,,3.0,2.0,2.2");
	sky_feed(&k, "GPGSV,1,1,04,02,63,049,45,05,35,121,41,12,19,211,30,29,02,100,12");
	CHECK(k.n == 7 && sky_find(&k, SKY_GPS, 18) == NULL && sky_find(&k, SKY_BEIDOU, 16) != NULL, "G18 dropped %u", k.n);
	CHECK(k.mode == 2 && !nmea_sky_used(&k, sky_find(&k, SKY_GPS, 5)) && !nmea_sky_used(&k, sky_find(&k, SKY_BEIDOU, 6)),
	      "used rebuilt");
	sky_feed(&k, "BDGSV,1,1,00");
	CHECK(k.n == 4 && sky_find(&k, SKY_BEIDOU, 6) == NULL, "BeiDou gone %u", k.n);

	// GN talker: extended numbers (GLONASS 65-96, BeiDou 201+), then a 4.1 system ID; SBAS and junk are skipped
	nmea_sky_init(&k);
	sky_feed(&k, "GNGSV,1,1,04,70,40,100,30,205,20,200,25,40,30,150,35,00,10,10,10");
	CHECK(k.n == 2 && sky_find(&k, SKY_GLONASS, 6) && sky_find(&k, SKY_BEIDOU, 5), "GN extended %u", k.n);
	sky_feed(&k, "GNGSA,A,3,70,,,,,,,,,,,,1.5,0.9,1.2");
	sky_feed(&k, "GNGSA,A,3,05,,,,,,,,,,,,1.5,0.9,1.2,4");
	CHECK(nmea_sky_used(&k, sky_find(&k, SKY_GLONASS, 6)) && nmea_sky_used(&k, sky_find(&k, SKY_BEIDOU, 5)),
	      "GN used, with and without system ID");
	sky_feed(&k, "GNGSV,1,1,02,201,30,090,28,202,20,100,22");	// BeiDou from 201, not QZSS
	CHECK(sky_find(&k, SKY_BEIDOU, 1) && sky_find(&k, SKY_BEIDOU, 2) && sky_find(&k, SKY_QZSS, 9) == NULL, "C1 C2");
	nmea_sky_init(&k);
	sky_feed(&k, "BDGSV,1,1,02,06,52,080,36,64,27,190,33");	// 64 is past the 64-bit used mask
	CHECK(k.n == 1 && sky_find(&k, SKY_BEIDOU, 6), "number 64 skipped %u", k.n);
	sky_feed(&k, "GPGSV,1,1,01,02,62,048,44*00");	// a bad checksum (the body has its own) changes nothing
	CHECK(k.n == 1, "bad sentence ignored");

	// a full table keeps what it has
	nmea_sky_init(&k);
	for (int m = 1; m <= 8; m++) {
		char b[128];	// room for any int in each field: GCC 15's -Wformat-truncation can't bound m
		snprintf(b, sizeof b, "BDGSV,8,%d,32,%02d,10,010,20,%02d,10,010,20,%02d,10,010,20,%02d,10,010,20", m,
			 m * 4 - 3, m * 4 - 2, m * 4 - 1, m * 4);
		sky_feed(&k, b);
	}
	CHECK(k.n == NMEA_SKY_MAX, "full table %u", k.n);

	// NMEA 4.1, a round per signal: the L5 round (signal 8) doesn't replace the L1 one (signal 1)
	nmea_sky_init(&k);
	sky_feed(&k, "GPGSV,1,1,03,02,62,048,44,05,35,120,40,12,18,210,31,1");
	sky_feed(&k, "GPGSV,1,1,01,05,35,120,22,8");
	s = sky_find(&k, SKY_GPS, 5);
	CHECK(k.n == 3 && s && s->snr == 40, "L5 round ignored: %u sats", k.n);
	sky_feed(&k, "GPGSV,1,1,02,02,62,048,43,12,18,210,30,1");
	CHECK(k.n == 2 && sky_find(&k, SKY_GPS, 5) == NULL, "next L1 round %u", k.n);
}

// --- KISS ---

static void test_kiss(void)
{
	uint8_t data[] = { 0x01, KISS_FEND, 0x02, KISS_FESC, 0x03 };
	uint8_t out[32];
	size_t n = kiss_encode(0x00, data, sizeof(data), out, sizeof(out));
	static const uint8_t want[] = { 0xC0, 0x00, 0x01, 0xDB, 0xDC, 0x02, 0xDB, 0xDD, 0x03, 0xC0 };
	CHECK(n == sizeof(want) && memcmp(out, want, n) == 0, "encode %zu", n);
	kiss_dec_t k;
	kiss_dec_init(&k);
	size_t got = 0;
	kiss_dec_byte(&k, 0x55);	// junk before the first FEND
	for (size_t i = 0; i < n; i++) {
		size_t r = kiss_dec_byte(&k, out[i]);
		if (r) {
			got = r;
		}
	}
	CHECK(got == 6 && k.buf[0] == 0 && memcmp(k.buf + 1, data, 5) == 0, "decode %zu", got);
	// back to back frames sharing a FEND, and an empty frame
	static const uint8_t two[] = { 0xC0, 0x01, 0x1E, 0xC0, 0xC0, 0x02, 0x40, 0xC0 };
	int frames = 0;
	for (size_t i = 0; i < sizeof(two); i++) {
		if (kiss_dec_byte(&k, two[i])) {
			frames++;
		}
	}
	CHECK(frames == 2, "two frames %d", frames);
	CHECK(kiss_encode(0, data, sizeof(data), out, 8) == 0, "too small");
}

// --- SmartBeaconing and triggers ---

static aprs_beacon_cfg_t cfg_default(void)
{
	aprs_beacon_cfg_t c;
	memset(&c, 0, sizeof(c));
	c.auto_on = true;
	c.interval_s = 600;
	c.smart = true;
	c.fast_kmh = 90;
	c.slow_kmh = 5;
	c.fast_s = 180;
	c.slow_s = 1800;
	c.turn_deg = 28;
	c.turn_slope = 400;
	c.turn_s = 30;
	c.min_s = 30;
	c.ptt_gap_s = 300;
	return c;
}

static void test_beacon(void)
{
	aprs_beacon_cfg_t c = cfg_default();
	CHECK(aprs_smart_rate_s(&c, 0) == 1800 && aprs_smart_rate_s(&c, 5) == 1800, "slow");
	CHECK(aprs_smart_rate_s(&c, 90) == 180 && aprs_smart_rate_s(&c, 130) == 180, "fast");
	CHECK(aprs_smart_rate_s(&c, 45) == 360, "45 km/h %u", aprs_smart_rate_s(&c, 45));
	CHECK(aprs_smart_turn_deg(&c, 20) == 48, "turn at 20 %u", aprs_smart_turn_deg(&c, 20));

	aprs_beacon_t b;
	aprs_beacon_pos_t pos = { true, 400000000, -740000000, 45, 90 };
	uint32_t t = 1000;
	aprs_beacon_init(&b, &c, t);
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 300000) == APRS_WHY_NONE, "not yet at 300 s");
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 360000) == APRS_WHY_SMART, "smart at 360 s");
	t += 360000;
	aprs_beacon_sent(&b, APRS_WHY_SMART, &pos, t);
	// a 60 degree turn at 45 km/h (threshold 28 + 400 / 45 = 36), after the turn time
	pos.course = 150;
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 20000) == APRS_WHY_NONE, "turn too soon (min 30 s)");
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 31000) == APRS_WHY_TURN, "turn");
	// a small turn: nothing
	aprs_beacon_sent(&b, APRS_WHY_TURN, &pos, t + 31000);
	t += 31000;
	pos.course = 170;
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 60000) == APRS_WHY_NONE, "20 deg is no turn");
	// across north: 350 -> 30 is 40 degrees
	b.last_course = 350;
	pos.course = 30;
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 60000) == APRS_WHY_TURN, "turn across north");
	// stopped: no turn beacons, slow rate
	pos.speed_kmh = 2;
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 60000) == APRS_WHY_NONE, "stopped");
	// fixed interval when SmartBeaconing is off, and the hard minimum
	c.smart = false;
	c.interval_s = 5;	// below the minimum
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 20000) == APRS_WHY_NONE, "min interval");
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 30000) == APRS_WHY_INTERVAL, "interval after min");
	c.min_s = 0;
	c.interval_s = 1;
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 9000) == APRS_WHY_NONE, "floor 10 s");
	// auto off: nothing but manual
	c = cfg_default();
	c.auto_on = false;
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 4000000) == APRS_WHY_NONE, "auto off");
	aprs_beacon_manual(&b, t);
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 1) == APRS_WHY_MANUAL, "manual");
	aprs_beacon_sent(&b, APRS_WHY_MANUAL, &pos, t + 1);
	aprs_beacon_manual(&b, t + 2000);
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 2000) == APRS_WHY_NONE, "manual floor");
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 6000) == APRS_WHY_MANUAL, "manual after floor");
	aprs_beacon_sent(&b, APRS_WHY_MANUAL, &pos, t + 6000);
	t += 6000;
	// after PTT: dropped when the last beacon is recent, sent after the settle time otherwise
	c = cfg_default();
	c.smart = false;
	c.interval_s = 0;
	c.after_ptt = true;
	c.ptt_gap_s = 120;
	aprs_beacon_ptt_end(&b, &c, t + 60000);
	CHECK(!b.ptt_end, "ptt too soon dropped");
	aprs_beacon_ptt_end(&b, &c, t + 130000);
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 130500) == APRS_WHY_NONE, "ptt settle");
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 131600) == APRS_WHY_PTT, "ptt");
	aprs_beacon_sent(&b, APRS_WHY_PTT, &pos, t + 131600);
	t += 131600;
	// distance
	c.after_ptt = false;
	c.distance_m = 500;
	pos.lat += 40000;	// about 445 m north
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 60000) == APRS_WHY_NONE, "445 m");
	pos.lat += 10000;	// 556 m
	CHECK(aprs_beacon_due(&b, &c, &pos, t + 60000) == APRS_WHY_DISTANCE, "556 m");
	// boot: the first valid position at once, even before the minimum
	c = cfg_default();
	c.boot = true;
	aprs_beacon_init(&b, &c, 0);
	pos.valid = false;
	CHECK(aprs_beacon_due(&b, &c, &pos, 1000) == APRS_WHY_NONE, "boot without position");
	pos.valid = true;
	CHECK(aprs_beacon_due(&b, &c, &pos, 2000) == APRS_WHY_BOOT, "boot");
	aprs_beacon_sent(&b, APRS_WHY_BOOT, &pos, 2000);
	CHECK(aprs_beacon_due(&b, &c, &pos, 3000) == APRS_WHY_NONE, "boot once");
	CHECK(aprs_beacon_next_s(&b, &c, &pos, 3000) != 0xFFFF, "next planned");
}

// --- iGate and digipeater ---

static bool fake_direct(const char *call, uint8_t ssid, uint32_t secs, void *ctx)
{
	(void)secs;
	(void)ctx;
	return strcmp(call, "Q1ABC") == 0 && ssid == 9;
}

static bool fake_rf(const char *call, uint8_t ssid, uint32_t secs, void *ctx)
{
	(void)secs;
	(void)ctx;
	return (strcmp(call, "Q1ABC") == 0 && ssid == 9) || strcmp(call, "Q2RF") == 0;
}

static ax25_frame_t parse_line(const char *line)
{
	ax25_frame_t f;
	if (!ax25_from_tnc2(line, strlen(line), &f)) {
		printf("bad line %s\n", line);
		exit(2);
	}
	return f;
}

static void test_igate(void)
{
	aprs_dedup_t d;
	memset(&d, 0, sizeof(d));
	ax25_addr_t me = addr("Q0TEST-10");
	char out[AX25_TNC2_MAX + 20];
	ax25_frame_t f = parse_line("Q1ABC-9>APZTST,Q1XYZ-1*,WIDE2-1:!4903.50N/07201.75W-Test\r");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 1000, out, sizeof(out)) == APRS_GATE_OK, "gate");
	CHECK(strcmp(out, "Q1ABC-9>APZTST,Q1XYZ-1*,WIDE2-1,qAR,Q0TEST-10:!4903.50N/07201.75W-Test") == 0, "line %s", out);
	// the same packet over another digipeater within 30 s: once only; after 30 s again
	f = parse_line("Q1ABC-9>APZTST,Q1ZZZ*,WIDE2*:!4903.50N/07201.75W-Test");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 5000, out, sizeof(out)) == APRS_GATE_DUP, "dup");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 32000, out, sizeof(out)) == APRS_GATE_OK, "after 30 s");
	f = parse_line("Q1ABC-9>APZTST,RFONLY:>local");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 40000, out, sizeof(out)) == APRS_GATE_NO_PATH, "rfonly");
	f = parse_line("Q1ABC-9>APZTST,NOGATE:>local");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 40000, out, sizeof(out)) == APRS_GATE_NO_PATH, "nogate");
	f = parse_line("Q1ABC-9>APZTST:?APRS?");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 40000, out, sizeof(out)) == APRS_GATE_QUERY, "query");
	// third party: from the Internet (TCPIP inside) stays; from RF elsewhere is gated as the inner packet
	f = parse_line("Q1GATE>APRS,WIDE1-1:}Q9XYZ>APRS,TCPIP,Q1GATE*::Q1ABC-9  :hi{1");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 40000, out, sizeof(out)) == APRS_GATE_FROM_IS, "third party from IS");
	f = parse_line("Q1GATE>APRS,WIDE1-1:}Q9XYZ>APRS,Q9DIGI*:>far away");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 40000, out, sizeof(out)) == APRS_GATE_OK &&
	      strcmp(out, "Q9XYZ>APRS,Q9DIGI*,qAR,Q0TEST-10:>far away") == 0, "third party inner %s", out);
	// the information field ends at a CR in the middle
	f = parse_line("Q1ABC-9>APZTST:>one\rtwo");
	CHECK(aprs_igate_rf_to_is(&d, &f, &me, 41000, out, sizeof(out)) == APRS_GATE_OK &&
	      strcmp(out, "Q1ABC-9>APZTST,qAR,Q0TEST-10:>one") == 0, "cr %s", out);

	// IS -> RF
	aprs_igate_env_t env = { fake_direct, fake_rf, NULL };
	char info[AX25_INFO_MAX + 1];
	size_t len;
	const char *msg = "Q9XYZ>APRS,TCPIP*,qAC,T2TEXAS::Q1ABC-9  :Hello{12";
	CHECK(aprs_igate_is_to_rf(&d, msg, strlen(msg), &me, &env, 50000, info, sizeof(info), &len), "is to rf");
	CHECK(strcmp(info, "}Q9XYZ>APRS,TCPIP,Q0TEST-10*::Q1ABC-9  :Hello{12") == 0 && len == strlen(info), "%s", info);
	CHECK(!aprs_igate_is_to_rf(&d, msg, strlen(msg), &me, &env, 52000, info, sizeof(info), &len), "is dup");
	const char *far = "Q9XYZ>APRS,TCPIP*,qAC,T2TEXAS::Q5FAR    :Hello{13";
	CHECK(!aprs_igate_is_to_rf(&d, far, strlen(far), &me, &env, 53000, info, sizeof(info), &len), "not local");
	const char *pos = "Q9XYZ>APRS,TCPIP*,qAC,T2TEXAS:!4903.50N/07201.75W-";
	CHECK(!aprs_igate_is_to_rf(&d, pos, strlen(pos), &me, &env, 53000, info, sizeof(info), &len), "not a message");
	const char *rfs = "Q2RF>APRS,TCPIP*,qAC,T2TEXAS::Q1ABC-9  :Hi{14";
	CHECK(!aprs_igate_is_to_rf(&d, rfs, strlen(rfs), &me, &env, 53000, info, sizeof(info), &len), "sender on RF");
	const char *cmt = "# aprsc 2.1.14";
	CHECK(!aprs_igate_is_to_rf(&d, cmt, strlen(cmt), &me, &env, 53000, info, sizeof(info), &len), "comment");
}

// The dedup table across the clock's wraps (32-bit ms, 16-bit ticks of 256 ms) and at its window's edge
static void test_dedup(void)
{
	static const uint32_t starts[] = { 0u, 0xFFFFF000u, 65535u * 256u - 3000u, 1000000u };
	for (size_t k = 0; k < sizeof(starts) / sizeof(starts[0]); k++) {
		aprs_dedup_t d;
		memset(&d, 0, sizeof(d));
		uint32_t t = starts[k];
		CHECK(!aprs_dedup_seen(&d, 0x12345678u, t, APRS_DEDUP_MS), "first %zu", k);
		CHECK(aprs_dedup_seen(&d, 0x12345678u, t + 5000u, APRS_DEDUP_MS), "again %zu", k);
		CHECK(!aprs_dedup_seen(&d, 0x87654321u, t + 6000u, APRS_DEDUP_MS), "another %zu", k);
		CHECK(aprs_dedup_seen(&d, 0x12345678u, t + 27000u, APRS_DEDUP_MS), "inside the window %zu", k);
		CHECK(!aprs_dedup_seen(&d, 0x12345678u, t + 33000u, APRS_DEDUP_MS), "after the window %zu", k);
		// Never under 30 s, wherever the tick boundaries fall
		for (uint32_t off = 0; off < 256u; off += 23u) {
			memset(&d, 0, sizeof(d));
			CHECK(!aprs_dedup_seen(&d, 0x5555AAAAu, t + off, APRS_DEDUP_MS), "first %zu/%u", k, (unsigned)off);
			CHECK(aprs_dedup_seen(&d, 0x5555AAAAu, t + off + APRS_DEDUP_MS - 1u, APRS_DEDUP_MS), "29.999 s %zu/%u", k,
			      (unsigned)off);
		}
		// 16-bit ticks wrap after 65,536 of them: expired first, an old slot doesn't read as new
		memset(&d, 0, sizeof(d));
		CHECK(!aprs_dedup_seen(&d, 0x0F0F0F0Fu, t, APRS_DEDUP_MS), "wrap first %zu", k);
		aprs_dedup_expire(&d, t + 60000u, APRS_DEDUP_MS);
		CHECK(!aprs_dedup_seen(&d, 0x0F0F0F0Fu, t + 65536u * 256u + 2000u, APRS_DEDUP_MS), "wrap %zu", k);
	}
}

static void test_digi(void)
{
	aprs_dedup_t d;
	memset(&d, 0, sizeof(d));
	ax25_addr_t me = addr("Q0TEST-10");
	ax25_frame_t in, out;
	char s[AX25_TNC2_MAX];
	in = parse_line("Q1ABC-9>APZTST,WIDE1-1,WIDE2-1:>hi");
	CHECK(aprs_digi(&d, &in, &out, &me, APRS_DIGI_FILL_IN, 1000), "fill-in");
	ax25_to_tnc2(&out, s, sizeof(s));
	CHECK(strcmp(s, "Q1ABC-9>APZTST,Q0TEST-10,WIDE1*,WIDE2-1:>hi") == 0, "fill-in path %s", s);
	CHECK(!aprs_digi(&d, &in, &out, &me, APRS_DIGI_FILL_IN, 2000), "dup");
	// WIDE2-2 after a first hop: only in WIDE mode
	in = parse_line("Q1ABC-9>APZTST,Q1XYZ*,WIDE2-2:>two");
	CHECK(!aprs_digi(&d, &in, &out, &me, APRS_DIGI_FILL_IN, 3000), "fill-in leaves WIDE2");
	memset(&d, 0, sizeof(d));
	CHECK(aprs_digi(&d, &in, &out, &me, APRS_DIGI_WIDE, 3000), "wide");
	ax25_to_tnc2(&out, s, sizeof(s));
	CHECK(strcmp(s, "Q1ABC-9>APZTST,Q1XYZ,Q0TEST-10*,WIDE2-1:>two") == 0, "wide path %s", s);
	// directed at us
	in = parse_line("Q1ABC-9>APZTST,Q0TEST-10:>direct");
	CHECK(aprs_digi(&d, &in, &out, &me, APRS_DIGI_FILL_IN, 4000) && out.digi[0].h, "direct");
	// used up, our own, WIDE3-3
	in = parse_line("Q1ABC-9>APZTST,WIDE1*,WIDE2*:>done");
	CHECK(!aprs_digi(&d, &in, &out, &me, APRS_DIGI_WIDE, 5000), "used up");
	in = parse_line("Q0TEST-10>APZTST,WIDE1-1:>mine");
	CHECK(!aprs_digi(&d, &in, &out, &me, APRS_DIGI_WIDE, 5000), "own");
	in = parse_line("Q1ABC-9>APZTST,WIDE3-3:>far");
	CHECK(!aprs_digi(&d, &in, &out, &me, APRS_DIGI_WIDE, 5000), "WIDE3-3");
	CHECK(!aprs_digi(&d, &in, &out, &me, APRS_DIGI_OFF, 5000), "off");
}

// --- WAV files for an external decoder (black box check, tests/host/aprs_wav_check.sh) ---

static void wav_u32(FILE *f, uint32_t v) { fputc(v & 255, f); fputc((v >> 8) & 255, f); fputc((v >> 16) & 255, f); fputc(v >> 24, f); }
static void wav_u16(FILE *f, uint16_t v) { fputc(v & 255, f); fputc(v >> 8, f); }

static int write_wav(const char *dir)
{
	static const char *const lines[] = {
		"Q0TST-7>APZTST,WIDE1-1,WIDE2-1:=4903.50N/07201.75W-RadioFoundry test 1",
		"Q0TST-7>APZTST,WIDE1-1:=/5L!!<*e7>7PCRadioFoundry test 2",
		"Q0TST-7>APZTST::Q1ABC-9  :Hello from the host test{42",
	};
	static int16_t pcm[100000];
	static uint8_t frame[AX25_FRAME_MAX], tones[1024];
	char path[512];
	snprintf(path, sizeof(path), "%s/aprs_test_44k1.wav", dir);
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		perror(path);
		return 1;
	}
	size_t total = 0;
	fwrite("RIFF\0\0\0\0WAVEfmt ", 1, 16, f);
	wav_u32(f, 16);
	wav_u16(f, 1);
	wav_u16(f, 1);
	wav_u32(f, 44100);
	wav_u32(f, 88200);
	wav_u16(f, 2);
	wav_u16(f, 16);
	fwrite("data\0\0\0\0", 1, 8, f);
	for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
		size_t n = make_frame(lines[i], frame, sizeof(frame));
		hdlc_enc_t e;
		hdlc_enc_init(&e, tones, sizeof(tones));
		hdlc_enc_flags(&e, 40);
		hdlc_enc_frame(&e, frame, n);
		hdlc_enc_flags(&e, 3);
		afsk_mod_t m;
		afsk_mod_init(&m, 44100);
		size_t k = afsk_mod(&m, tones, e.nbits, 16000, pcm, sizeof(pcm) / sizeof(pcm[0]));
		for (size_t j = 0; j < k; j++) {
			wav_u16(f, (uint16_t)pcm[j]);
		}
		for (int j = 0; j < 22050; j++) {
			wav_u16(f, 0);		// half a second of silence
		}
		total += k + 22050;
	}
	fseek(f, 4, SEEK_SET);
	wav_u32(f, (uint32_t)(36 + total * 2));
	fseek(f, 40, SEEK_SET);
	wav_u32(f, (uint32_t)(total * 2));
	fclose(f);
	printf("%s: %zu frames\n", path, sizeof(lines) / sizeof(lines[0]));
	return 0;
}

// Compressed positions whose course / speed / altitude bytes are outside base-91 (APRS101 chapter 9: '!' to '{'):
// no course, speed or altitude from them
static void test_compressed_cs(void)
{
	aprs_parsed_t p;
	ax25_addr_t dst = addr("APRS");
	const char *s = "=/5L!!<*e7>\xFF\xFF\x40";
	CHECK(aprs_parse(&dst, (const uint8_t *)s, 14, &p) && p.has_pos && p.pos.speed_kn == APRS_SPEED_NONE &&
	      p.pos.course == APRS_COURSE_NONE, "cs 0xFF: %u %u", p.pos.speed_kn, p.pos.course);
	s = "=/5L!!<*e7>\xFFSS";	// GGA altitude from c = 0xFF
	CHECK(aprs_parse(&dst, (const uint8_t *)s, 14, &p) && p.has_pos && p.pos.alt_m == APRS_ALT_NONE, "alt 0xFF: %d",
	      p.pos.alt_m);
	s = "=/5L!!<*e7>7\x90[";	// s past '{'
	CHECK(aprs_parse(&dst, (const uint8_t *)s, 14, &p) && p.has_pos && p.pos.speed_kn == APRS_SPEED_NONE, "s 0x90: %u",
	      p.pos.speed_kn);
}


// What's heard over the air at the edges of the formats, parsed from exact-size heap copies (ASan sees a read past
// the end): compressed positions whose course / speed / altitude bytes are outside base-91 (APRS101 chapter 9: '!'
// to '{'), every truncation of each format, Mic-E with and without the altitude and type characters, messages at
// the field limits
static bool parse_exact(const ax25_addr_t *dst, const char *s, size_t n, aprs_parsed_t *p)
{
	uint8_t *q = fuzz_exact((const uint8_t *)s, (int)n);
	bool ok = aprs_parse(dst, q, n, p);
	// text inside the info field, whatever the type
	if (ok && p->text_len > 0 && ((const uint8_t *)p->text < q || (const uint8_t *)p->text + p->text_len > q + n)) {
		ok = false;
	}
	free(q);
	return ok;
}

static void test_parse_edges(void)
{
	aprs_parsed_t p;
	ax25_addr_t dst = addr("APRS"), mice = addr("SSRUVT");
	char s[64];

	// the largest base-91 values are taken (test_compressed_cs has the bytes past '{')
	strcpy(s, "=/5L!!<*e7>{{[");
	CHECK(parse_exact(&dst, s, 14, &p) && p.has_pos && p.pos.course == APRS_COURSE_NONE, "c '{'");

	// every truncation of each format: parsed or refused, never read past
	static const char *const formats[] = {
		"=4903.50N/07201.75W-088/036/A=003281Hello", "@092345z4903.50N/07201.75W>", "=/5L!!<*e7>7P[comment",
		";LEADER   *092345z4903.50N/07201.75W>088/036", ")AID #2!4903.50N/07201.75WA", ":Q0TEST-7 :hello{12}AB",
		":Q0TEST   :ack123", "`(_fn\"Oj/`\"4T}text", ">status", "}Q0TEST>APRS:>third",
	};
	int bad = 0;
	for (unsigned f = 0; f < sizeof(formats) / sizeof(formats[0]); f++) {
		size_t n = strlen(formats[f]);
		for (size_t k = 0; k <= n; k++) {
			bool ok = parse_exact(formats[f][0] == '`' ? &mice : &dst, formats[f], k, &p);
			bad += (k > 0) && !ok;
		}
	}
	CHECK(bad == 0, "truncations: %d not parsed", bad);

	// Mic-E: the altitude after the type character, the old place (bytes 9-12), none; a 5-character destination
	strcpy(s, "`(_fn\"Oj/`\"4T}");
	CHECK(parse_exact(&mice, s, 14, &p) && p.pos.alt_m != APRS_ALT_NONE && p.text_len == 0, "mic-e alt %d", p.pos.alt_m);
	strcpy(s, "`(_fn\"Oj/\"4T}x");
	CHECK(parse_exact(&mice, s, 14, &p) && p.pos.alt_m != APRS_ALT_NONE && p.text_len == 1, "mic-e alt 2");
	ax25_addr_t five = addr("SSRUV");
	CHECK(parse_exact(&five, s, 14, &p) && p.type == APRS_T_UNKNOWN, "5-char dest");
	CHECK(parse_exact(NULL, s, 14, &p) && p.type == APRS_T_UNKNOWN, "no dest");
	// latitude 91 degrees in the destination: refused
	ax25_addr_t lat91 = addr("YQRUVT");
	CHECK(parse_exact(&lat91, s, 14, &p) && p.type == APRS_T_UNKNOWN, "mic-e lat 91");

	// Messages: addressee all spaces, message number at its limit and past it, an ack with no number
	strcpy(s, ":         :x");
	CHECK(parse_exact(NULL, s, strlen(s), &p) && p.type == APRS_T_MESSAGE && p.addressee[0] == '\0', "blank addressee");
	strcpy(s, ":Q0TEST   :hi{123456789");
	CHECK(parse_exact(NULL, s, strlen(s), &p) && strlen(p.msgno) == APRS_MSGNO_MAX && p.text_len == 2, "msgno max");
	strcpy(s, ":Q0TEST   :ack");
	CHECK(parse_exact(NULL, s, strlen(s), &p) && !p.ack && p.text_len == 3, "ack without number");
	strcpy(s, ":Q0TEST   :ack ");
	CHECK(parse_exact(NULL, s, strlen(s), &p) && !p.ack, "ack space");
	// objects: one short of the position, killed; items with names of 3 and 9 characters, 10 is too long
	strcpy(s, ";LEADER   _092345z4903.50N/07201.75W>");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.type == APRS_T_OBJECT && p.killed, "killed object");
	CHECK(parse_exact(&dst, s, 17, &p) && p.type == APRS_T_UNKNOWN, "short object");
	strcpy(s, ")ABC_4903.50N/07201.75WA");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.type == APRS_T_ITEM && p.killed && strcmp(p.name, "ABC") == 0, "item 3");
	strcpy(s, ")ABCDEFGHI!4903.50N/07201.75WA");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.type == APRS_T_ITEM && strcmp(p.name, "ABCDEFGHI") == 0, "item 9");
	strcpy(s, ")ABCDEFGHIJ!4903.50N/07201.75WA");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.type == APRS_T_UNKNOWN, "item 10");
	// an uncompressed position at the extremes, ambiguity, a bad table character
	strcpy(s, "!9000.00S/18000.00E-");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.pos.lat == -900000000 && p.pos.lon == 1800000000, "extremes");
	strcpy(s, "!9001.00N/18000.00E-");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.type == APRS_T_POSITION, "lat 90 01 taken as written");
	strcpy(s, "!49  .  N/072  .  W-");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.has_pos, "ambiguity");
	strcpy(s, "!4903.50N 07201.75W-");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.type == APRS_T_UNKNOWN, "table ' '");
	// "/A=" at the very end of a comment, and with a sign and five digits
	strcpy(s, "!4903.50N/07201.75W-/A=00");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.pos.alt_m == APRS_ALT_NONE, "cut altitude");
	strcpy(s, "!4903.50N/07201.75W-/A=-00100");
	CHECK(parse_exact(&dst, s, strlen(s), &p) && p.pos.alt_m == -30, "negative altitude %d", p.pos.alt_m);
}

// Mutated frames off the air: AX.25 decode, then the APRS parse of the info field and the TNC2 text, in exact-size
// buffers; whatever is decoded stays inside its buffers (RFOUNDRY_FUZZ_ITERS)
static void test_parse_fuzz(void)
{
	static const char *const lines[] = {
		"Q1ABC-9>APZTST,Q1XYZ-1*,WIDE2-1:!4903.50N/07201.75W-088/036/A=003281Test",
		"Q0TEST>APRS:=/5L!!<*e7>7P[compressed",
		"Q0TEST>SSRUVT,WIDE1-1:`(_fn\"Oj/`\"4T}mic-e",
		"Q0TEST>APRS::Q0TEST-7 :hello{12}AB",
		"Q0TEST>APRS:;LEADER   *092345z4903.50N/07201.75W>088/036",
		"Q0TEST>APRS:)AID #2!4903.50N/07201.75WA",
		"Q0TEST>APRS:}W1AW>APRS,TCPIP,Q0TEST*:>third party",
		"Q0TEST>APRS:@092345z4903.50N/07201.75W_220/004g005t077",
	};
	uint8_t seeds[8][AX25_FRAME_MAX];
	size_t seedLen[8];
	for (int i = 0; i < 8; i++) {
		seedLen[i] = make_frame(lines[i], seeds[i], sizeof(seeds[i]));
	}
	fuzz_t f;
	fuzz_init(&f, 0x41505253u);
	long iters = fuzz_iters(50000), decoded = 0, parsed = 0, bad = 0;
	uint8_t buf[AX25_FRAME_MAX + 64];
	for (long i = 0; i < iters; i++) {
		int s = (int)fuzz_below(&f, 8);
		memcpy(buf, seeds[s], seedLen[s]);
		int n = fuzz_mutate(&f, buf, (int)seedLen[s], (int)sizeof(buf));
		uint8_t *q = fuzz_exact(buf, n);
		ax25_frame_t fr;
		if (ax25_decode(q, (size_t)n, &fr)) {
			decoded++;
			if (fr.info_len > AX25_INFO_MAX || fr.ndigi > AX25_MAX_DIGIS) {
				bad++;
			}
			char tnc2[AX25_TNC2_MAX + 1];
			size_t t = ax25_to_tnc2(&fr, tnc2, sizeof(tnc2));
			if (t >= sizeof(tnc2)) {
				bad++;
			}
			aprs_parsed_t p;
			uint8_t *info = fuzz_exact(fr.info, (int)fr.info_len);
			if (aprs_parse(&fr.dst, info, fr.info_len, &p)) {
				parsed++;
				if (p.text_len > 0 && ((const uint8_t *)p.text < info || (const uint8_t *)p.text + p.text_len > info + fr.info_len)) {
					bad++;
				}
				if (p.name[APRS_NAME_MAX] != '\0' || p.addressee[APRS_ADDRESSEE_LEN] != '\0' || p.msgno[APRS_MSGNO_MAX] != '\0') {
					bad++;
				}
			}
			free(info);
		}
		free(q);
	}
	CHECK(bad == 0 && decoded > iters / 10, "fuzz: %ld bad, %ld decoded", bad, decoded);
	printf("# aprs fuzz: %ld frames, %ld decoded, %ld parsed\n", iters, decoded, parsed);
}

int main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--sweep") == 0) {
		// frames decoded of 100 against the SNR (noise over the full band), flat and tilted, 8 kHz
		for (int snr = 4; snr <= 20; snr += 2) {
			printf("%2d dB: flat %3d tilt %3d de-emphasized %3d pre-emphasized %3d\n", snr,
			       afsk_run(8000, 8000, (float)snr, 0.0f, 100), afsk_run(8000, 8000, (float)snr, 0.8f, 100),
			       afsk_run_emph(8000, 8000, (float)snr, 0.0f, EMPH_DE, 100),
			       afsk_run_emph(8000, 8000, (float)snr, 0.0f, EMPH_PRE, 100));
		}
		for (int db = 12; db >= 0; db -= 3) {
			lf_db = (float)(db == 0 ? 0.01 : db);
			printf("350 Hz %2d dB under, 20 dB SNR: flat %3d de-emphasized %3d pre-emphasized %3d\n", db,
			       afsk_run(8000, 8000, 20.0f, 0.0f, 100), afsk_run_emph(8000, 8000, 20.0f, 0.0f, EMPH_DE, 100),
			       afsk_run_emph(8000, 8000, 20.0f, 0.0f, EMPH_PRE, 100));
		}
		lf_db = 0.0f;
		return 0;
	}
	if (argc == 3 && strcmp(argv[1], "--wav") == 0) {
		return write_wav(argv[2]);
	}
	test_fcs();
	test_addresses();
	test_hdlc();
	test_frame_types();
	test_dcd();
	test_afsk_bits();
	test_afsk();
	test_afsk_mark_gain();
	test_position_build();
	test_position_parse();
	test_mice();
	test_messages();
	test_compressed_cs();
	test_parse_edges();
	test_parse_fuzz();
	test_geo();
	test_geo_limits();
	test_geo_props();
	test_geo_known();
	test_geo_accuracy();
	test_compressed_speed_byte();
	test_compressed_decode_all();
	test_nmea();
	test_nmea_unchecked();
	test_nmea_sky();
	test_kiss();
	test_beacon();
	test_igate();
	test_dedup();
	test_digi();

	printf("# aprsTest %s\n", failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}

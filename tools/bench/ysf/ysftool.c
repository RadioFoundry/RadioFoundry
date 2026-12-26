// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// YSF bench tool on the firmware's own code: the frame codec and call layer of core/ysf and the framer of core/air,
// built for the host. tools/bench/ysftool.py is its front end; this program writes JSON lines on stdout. Voice is
// opaque: the frames the call layer hands on, never speech.
//
//   ysftool decode IN.dibits [--unpacked] [--voice]
//						symbols through the framer and the call layer; --voice: each voice frame
//						handed on as a line, DN's 9 bytes or VW's 11 (hex), VW with its bit errors
//   ysftool gen OUT.dibits CALL DGID FRAMES [dn|vw|vd1 [LAT LON]] [--voice-file F.ambe]
//						a voice transmission: CALL with radio ID K7Q2Z, FRAMES voice frames (made-up
//						patterns: DN's and V/D mode 1's valid AMBE+2 frames, VW's full-rate ones), then
//						its end. DN and VW as the transmit path builds them, DN with LAT LON (degrees)
//						carrying that position; V/D mode 1, which the firmware never sends, from the
//						frame codec's channels as the standard places them (docs/spec/ysf.md 3.6).
//						--voice-file: the voice frames from F instead of the patterns, DN's and V/D
//						mode 1's 9-byte AMBE+2 frames as the DMR side's voice path takes them (.ambe),
//						VW's 11-byte full-rate frames (.imbe; tests/data/voice); past its end, its last
//						frame again
//
// Dibit files: four symbols to a byte, the first in bits 7-6; 01 = +3, 00 = +1, 10 = -1, 11 = -3 (hal/hal_air.h).
// --unpacked: one symbol a byte, in its low two bits.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_framer.h"
#include "air/air_syms.h"
#include "dmr/ambe/ambeFec.h"
#include "ysf/ysf.h"

static void die(const char *msg, const char *arg)
{
	fprintf(stderr, "ysftool: %s%s%s\n", msg, arg ? " " : "", arg ? arg : "");
	exit(2);
}

static uint8_t *read_syms(const char *path, int unpacked, size_t *nsyms)
{
	FILE *f = fopen(path, "rb");
	uint8_t *raw = NULL, *s;
	size_t cap = 0, n = 0, r;

	if (!f)
		die("can't open", path);
	do {
		if (n == cap) {
			cap = cap ? 2 * cap : 1 << 16;
			raw = realloc(raw, cap);
			if (!raw)
				die("out of memory", NULL);
		}
		r = fread(raw + n, 1, cap - n, f);
		n += r;
	} while (r);
	fclose(f);
	if (unpacked) {
		for (size_t i = 0; i < n; i++)
			raw[i] &= 3;
		*nsyms = n;
		return raw;
	}
	s = malloc(4 * n + 1);
	if (!s)
		die("out of memory", NULL);
	for (size_t i = 0; i < 4 * n; i++)
		s[i] = (uint8_t)((raw[i / 4] >> (6 - 2 * (i & 3))) & 3);
	free(raw);
	*nsyms = 4 * n;
	return s;
}

#define VW_PITCH_CODES	208	// full-rate pitch codes 0..207 (TIA-102.BABA): a decoder conceals a frame with any other

static ysf_call_rx_t g_call;
static air_framer_t g_fr;
static uint32_t g_voice_out, g_vw_out, g_vw_bad_pitch;
static int g_voice_lines;

static void hex_line(const char *ev, const uint8_t *v, unsigned n, int errs)
{
	printf("{\"ev\":\"%s\",\"v\":\"", ev);
	for (unsigned i = 0; i < n; i++)
		printf("%02x", v[i]);
	if (errs >= 0)
		printf("\",\"errs\":%d}\n", errs);
	else
		printf("\"}\n");
}

static void call_json(const char *ev, const ysf_call_t *c)
{
	printf("{\"ev\":\"%s\",\"src\":\"%s\",\"dst\":\"%s\",\"src_id\":\"%s\",\"dgid\":%u,\"dt\":%u,\"mr\":%u,"
	       "\"late\":%s,\"pos\":%s,\"lat\":%.7f,\"lon\":%.7f}\n", ev, c->src, c->dst, c->src_id, c->dgid, c->dt, c->mr,
	       c->late ? "true" : "false", c->has_pos ? "true" : "false", c->lat / 1e7, c->lon / 1e7);
}

static void on_start(const ysf_call_t *c, void *ctx) { (void)ctx; call_json("call_start", c); }
static void on_update(const ysf_call_t *c, void *ctx) { (void)ctx; call_json("call_update", c); }
static void on_voice(const uint8_t v[YSF_VOICE_BYTES], void *ctx)
{
	(void)ctx;
	g_voice_out++;
	if (g_voice_lines)
		hex_line("dn", v, YSF_VOICE_BYTES, -1);
}
static void on_vw(const uint8_t v[YSF_VW_BYTES], uint8_t errs, void *ctx)
{
	// the pitch code: the first byte's top six bits, then bits 85 and 86 (core/mbe/imbe_dec.c); 216..219 is silence
	int b0 = (v[0] & 0xFC) | ((v[10] >> 1) & 3);

	(void)ctx;
	g_vw_out++;
	if (g_voice_lines)
		hex_line("vw", v, YSF_VW_BYTES, errs);
	if (b0 >= VW_PITCH_CODES && (b0 < 216 || b0 > 219))
		g_vw_bad_pitch++;
}
static void on_end(void *ctx) { (void)ctx; printf("{\"ev\":\"call_end\"}\n"); }

static const ysf_call_sink_t sink = { on_start, on_update, on_voice, on_vw, on_end, NULL, NULL };

static int cmd_decode(const char *in, int unpacked)
{
	static uint8_t frame[YSF_FRAME_BYTES];
	static int8_t soft[YSF_FRAME_SYMS];
	uint8_t hard[AIR_CHUNK_SYMS_MAX / 4], z = 0;
	size_t n;
	uint8_t *s = read_syms(in, unpacked, &n);
	air_chunk_t c;

	ysf_call_rx_init(&g_call, &sink, NULL);
	air_framer_init(&g_fr, &ysf_air_mode, &g_call.rx, frame, soft, YSF_FRAME_SYMS);
	for (size_t at = 0; at < n; at += AIR_CHUNK_SYMS_MAX) {
		uint16_t k = (uint16_t)(n - at < AIR_CHUNK_SYMS_MAX ? n - at : AIR_CHUNK_SYMS_MAX);

		memset(&c, 0, sizeof c);
		for (uint16_t i = 0; i < k; i++)
			air_sym_put(hard, i, s[at + i]);
		c.t_us = (uint32_t)(((uint64_t)at * 1000000u) / ysf_air_mode.profile.sym_rate);
		c.nsyms = k;
		c.sync_at = -1;
		c.flags = at ? 0 : AIR_CHUNK_GAP;
		c.hard = hard;
		air_framer_rx(&g_fr, &c);
	}
	// The end of the input is the end of the signal
	memset(&c, 0, sizeof c);
	c.nsyms = 1;
	c.sync_at = -1;
	c.flags = AIR_CHUNK_GAP | AIR_CHUNK_NO_SIGNAL;
	c.hard = &z;
	air_framer_rx(&g_fr, &c);
	const ysf_call_stats_t *st = &g_call.stats;

	printf("{\"ev\":\"stats\",\"syms\":%zu,\"framer\":{\"syncs\":%u,\"frames\":%u},\"call\":{\"calls\":%u,"
	       "\"frames\":%u,\"fich_fail\":%u,\"csd_fail\":%u,\"dch_fail\":%u,\"voice\":%u,\"fec_bits\":%u,"
	       "\"vch_fixed\":%u,\"vw\":%u,\"vw_bits\":%u,\"data_frames\":%u},\"voice_out\":%u,\"vw_out\":%u,"
	       "\"vw_bad_pitch\":%u}\n", n, g_fr.stats.syncs, g_fr.stats.frames,
	       st->calls, st->frames, st->fich_fail, st->csd_fail, st->dch_fail, st->voice, st->fec_bits, st->vch_fixed,
	       st->vw, st->vw_bits, st->data_frames, g_voice_out, g_vw_out, g_vw_bad_pitch);
	free(s);
	return 0;
}

// The symbols out, four to a byte; flush with n = 0 at the end
static void put_syms(FILE *f, const uint8_t *syms, uint16_t first, uint16_t n, size_t *total, uint8_t *byte)
{
	for (uint16_t i = 0; i < n; i++, (*total)++) {
		*byte = (uint8_t)(*byte << 2 | air_sym_get(syms, (uint16_t)(first + i)));
		if ((*total & 3) == 3)
			fputc(*byte, f);
	}
	if (n == 0)
		while (*total & 3) {
			*byte = (uint8_t)(*byte << 2);
			if ((++*total & 3) == 0)
				fputc(*byte, f);
		}
}

// Voice frame made of a made-up pattern: a valid AMBE+2 frame (its parameters through the codec's own code) for DN and
// V/D mode 1, so the receiver's FEC sees a clean frame; 88 bits as they come for VW, but for the pitch code
static void made_up(int made, int vw, uint8_t *v)
{
	if (vw) {
		for (unsigned i = 0; i < YSF_VW_BYTES; i++)
			v[i] = (uint8_t)(made * 37 + i * 11);
		// The pitch code's top 6 bits are the first byte's (its 2 low bits come later): below 208 there, a
		// frame the receiver plays, so a concealed frame on the radio is the radio's, not the pattern's
		v[0] = (uint8_t)(v[0] % VW_PITCH_CODES);
		return;
	}
	uint8_t bits[AMBE_PARAM_BITS];

	for (unsigned i = 0; i < AMBE_PARAM_BITS; i++)
		bits[i] = (uint8_t)(((made * 37 + i * 11) >> (i % 5)) & 1);
	ambeFecEncode(bits, v);
}

// V/D mode 1 (DT 0): preamble, header, communications frames FN 0..2 (CSD1, CSD2, CSD3 in the DCH), terminator
static size_t gen_vd1(FILE *f, const ysf_tx_id_t *id, int frames, FILE *vf)
{
	static uint8_t frame[YSF_FRAME_BYTES];
	uint8_t a[YSF_CSD_BYTES], b[YSF_CSD_BYTES], c3[YSF_CSD_BYTES], v[YSF_VOICE_BYTES], byte = 0;
	const uint8_t *dch[3] = { a, b, c3 };
	ysf_fich_t fi = { .cs = 2, .cm = 1, .ft = 2, .dt = YSF_DT_VD1, .mr = id->mr, .dgid = id->dgid };
	size_t total = 0;
	int made = 0;

	ysf_head_csd(id, a, b);
	ysf_csd3(id, c3);
	memset(frame, 0x77, sizeof frame);			// the preamble, as the transmit path's
	put_syms(f, frame, 0, YSF_FRAME_SYMS, &total, &byte);
	for (int k = 0; made < frames || k == 0; k++) {
		ysf_frame_begin(frame);
		fi.fi = YSF_FI_COMMS;
		fi.fn = (uint8_t)(k % 3);
		if (k == 0) {
			ysf_fich_t h = fi;

			h.fi = YSF_FI_HEADER;
			h.fn = 0;
			ysf_fich_put(frame, &h);
			ysf_csd_put(frame, a, b);
			put_syms(f, frame, 0, YSF_FRAME_SYMS, &total, &byte);
			ysf_frame_begin(frame);
		}
		ysf_fich_put(frame, &fi);
		ysf_vd1_dch_put(frame, dch[fi.fn]);
		for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++) {
			uint8_t r[YSF_VOICE_BYTES];

			// As DN's: a partial frame at the file's end is left out, v keeps the last whole one
			if (vf && fread(r, 1, sizeof r, vf) == sizeof r)
				memcpy(v, r, sizeof r);
			else if (vf && made == 0)
				die("no whole voice frame in the voice file", NULL);
			else if (!vf)
				made_up(made, 0, v);
			made++;
			ysf_vd1_put(frame, n, v);
		}
		put_syms(f, frame, 0, YSF_FRAME_SYMS, &total, &byte);
	}
	ysf_frame_begin(frame);
	fi.fi = YSF_FI_TERM;
	fi.fn = 0;
	ysf_fich_put(frame, &fi);
	ysf_csd_put(frame, a, b);
	put_syms(f, frame, 0, YSF_FRAME_SYMS, &total, &byte);
	put_syms(f, frame, 0, 0, &total, &byte);
	printf("{\"ev\":\"gen\",\"syms\":%zu,\"voice\":%d}\n", total, made);
	return total;
}

static int cmd_gen(const char *out, const char *call, int dgid, int frames, const char *kind, const char *lat,
		   const char *lon, const char *voice_file)
{
	static ysf_call_tx_t tx;
	int vw = !strcmp(kind, "vw"), vd1 = !strcmp(kind, "vd1");
	ysf_tx_id_t id = { .radio_id = "K7Q2Z", .dgid = (uint8_t)dgid, .mr = YSF_MR_DIRECT, .vw = vw != 0 };
	uint8_t v[YSF_VW_BYTES > YSF_VOICE_BYTES ? YSF_VW_BYTES : YSF_VOICE_BYTES], silence[sizeof v] = { 0 }, byte = 0;
	uint16_t first;
	size_t total = 0;
	int made = 0;
	FILE *f;

	if (!vw && !vd1 && strcmp(kind, "dn") != 0)
		die("kind: dn, vw or vd1, not", kind);
	if (lat && (vw || vd1))
		die("a position goes in DN only", NULL);
	FILE *vf = NULL;
	if (voice_file) {
		vf = fopen(voice_file, "rb");
		if (!vf)
			die("can't open", voice_file);
	}
	f = fopen(out, "wb");
	if (!f)
		die("can't write", out);
	snprintf(id.callsign, sizeof id.callsign, "%s", call);
	if (lat) {
		id.has_pos = true;
		id.lat = (int32_t)(atof(lat) * 1e7 + (atof(lat) < 0 ? -0.5 : 0.5));
		id.lon = (int32_t)(atof(lon) * 1e7 + (atof(lon) < 0 ? -0.5 : 0.5));
	}
	if (vd1) {
		gen_vd1(f, &id, frames, vf);
		if (vf)
			fclose(vf);
		fclose(f);
		return 0;
	}
	if (vw)
		silence[0] = 0xD8;		// the end's filler: pitch code 216 marks full-rate silence (imbe.h)
	else
		made_up(0, 0, silence);		// (the end's filler: any valid frame)
	ysf_call_tx_begin(&tx, &id);
	while (!ysf_call_tx_done(&tx) && total < 4000000u) {
		uint16_t n = ysf_call_tx_ready(&tx, &first);

		if (!n) {
			if (made < frames) {
				uint8_t r[sizeof v];
				size_t want = vw ? YSF_VW_BYTES : YSF_VOICE_BYTES;

				// A partial frame at the file's end is left out: v keeps the last whole one
				if (vf && fread(r, 1, want, vf) == want)
					memcpy(v, r, want);
				else if (vf && made == 0)
					die("no whole voice frame in", voice_file);
				else if (!vf)
					made_up(made, vw, v);
				if (!ysf_call_tx_voice(&tx, v))
					die("voice frame refused", NULL);
				made++;
			} else {
				ysf_call_tx_end(&tx, silence);
			}
			continue;
		}
		put_syms(f, ysf_call_tx_syms(&tx), first, n, &total, &byte);
		ysf_call_tx_sent(&tx, n);
	}
	put_syms(f, NULL, 0, 0, &total, &byte);
	fclose(f);
	if (vf)
		fclose(vf);
	printf("{\"ev\":\"gen\",\"syms\":%zu,\"voice\":%d}\n", total, made);
	return 0;
}

int main(int argc, char **argv)
{
	const char *voice_file = NULL;

	// --voice-file F last, after the positional arguments
	if (argc >= 4 && !strcmp(argv[argc - 2], "--voice-file")) {
		voice_file = argv[argc - 1];
		argc -= 2;
	}
	// gen takes a position as LAT and LON together, or none
	if (argc >= 6 && argc != 8 && argc <= 9 && !strcmp(argv[1], "gen"))
		return cmd_gen(argv[2], argv[3], atoi(argv[4]), atoi(argv[5]), argc >= 7 ? argv[6] : "dn",
			       argc == 9 ? argv[7] : NULL, argc == 9 ? argv[8] : NULL, voice_file);
	if (voice_file || argc < 3 || argc > 5 || strcmp(argv[1], "decode") != 0) {
		fprintf(stderr, "usage: ysftool decode IN [--unpacked] [--voice] | gen OUT CALL DGID FRAMES [dn|vw|vd1 [LAT LON]] "
			"[--voice-file F]"
			"  (tools/bench/ysftool.py)\n");
		return 2;
	}
	int unpacked = 0;

	for (int i = 3; i < argc; i++) {
		if (!strcmp(argv[i], "--unpacked"))
			unpacked = 1;
		else if (!strcmp(argv[i], "--voice"))
			g_voice_lines = 1;
		else
			die("decode: unknown option", argv[i]);
	}
	return cmd_decode(argv[2], unpacked);
}

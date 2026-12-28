// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Received voice frames through the MCU on a baseband with its own vocoder (docs/spec/modem-sct.md 7.5), end to end:
// the SCT driver, the DMR call stack and voice privacy as the radio builds them, on a simulated chip. The chip does only
// what the spec records: CHAN_D blocks of four frames each 80 ms, routed by VOCODER_IO_SET. A frame's place in the
// superframe is checked, not only its order: the 16-bit key and AES change with it, so one frame too many turns the rest
// of a call into noise. What is sent isn't checked: when the chip puts the first frame on air isn't known
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "dmr/call/dmr_call.h"
#include "dmr/dmrAes.h"
#include "dmr/dmrPrivacy.h"
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_pkt.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#if CONFIG_DEBUGLINK
void dlog(const char *fmt, ...)
{
	(void)fmt;
}
#endif

#define FRAME		DMR_AMBE_FRAME_BYTES
#define SF_FRAMES	18		// a superframe's
#define MAX_FRAMES	3200
#define POLL_MS		4		// the board's modem task in DMR
#define TICK_MS		20		// the radio task's
#define CC		1

// VOCODER_IO_SET's bits (modem-sct.md 7)
#define IO_DEC_OUT	0x04
#define IO_DEC_IN	0x08
#define IO_ENC_OUT	0x10
#define IO_MOD_IN	0x40

static const hal_dmr_modem_t *m = &sct_dmr_modem;
static uint32_t now;

// --- The chip ---

static struct {
	uint8_t io;
	uint8_t mode;			// WORK_MODE
	int route_writes, blocks_in, refused;
	struct { uint8_t type, id, status; uint32_t at; } ans[32];
	int nans;
	uint32_t enc_ms;		// the encoder's next block (transmit)
	int enc_n;			// frames encoded
	int dec_n;
	uint8_t dec[MAX_FRAMES][FRAME];	// to the decoder
} chip;

static void answer(uint8_t type, uint8_t id, uint8_t status, uint32_t after)
{
	if (chip.nans < 32) {
		chip.ans[chip.nans].type = type;
		chip.ans[chip.nans].id = id;
		chip.ans[chip.nans].status = status;
		chip.ans[chip.nans++].at = now + after;
	}
}

static bool chip_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	uint8_t type = buf[5];
	const uint8_t *f = &buf[SCT_HDR_BYTES];

	(void)ctx;
	(void)len;
	if (type & SCT_TYPE_CODEC)
		return true;
	if (f[0] == SCT_F_CHAN_D && f[1] == 0xFF) {
		CHECK(f[2] == 0x00);		// blocks of four frames
		return true;
	}
	if (f[0] == SCT_F_CHAN_D) {
		CHECK(f[1] == 4 * FRAME);
		chip.blocks_in++;
		if (chip.mode == 1 && (chip.io & IO_DEC_IN)) {
			for (int i = 0; i < 4 && chip.dec_n < MAX_FRAMES; i++)
				memcpy(chip.dec[chip.dec_n++], &f[2 + i * FRAME], FRAME);
		} else if (chip.mode != 2 || !(chip.io & IO_MOD_IN)) {
			chip.refused++;
		}
		answer(SCT_TYPE_CONTROL, SCT_F_CHAN_D, SCT_ACK_OK, 1);
		return true;
	}
	if (f[0] == SCT_F_VOCODER_IO_SET) {
		chip.io = f[1];
		chip.route_writes++;
		answer(SCT_TYPE_CONTROL, f[0], SCT_ACK_OK, 1);
		return true;
	}
	if (f[0] == SCT_F_WORK_MODE) {
		if (f[1] != chip.mode && f[1] == 2)
			chip.enc_ms = now + 100;
		chip.mode = f[1];
		answer(SCT_TYPE_CONTROL, f[0], SCT_ACK_OK, 1);
		return true;
	}
	if (f[0] == SCT_F_DATA_FRAME) {
		answer(SCT_TYPE_DMR, SCT_F_DATA_FRAME, SCT_ACK_OK, 20);
		if ((f[1] & SCT_PROP_TYPE) == DMR_BURST_TERMINATOR_LC && !(f[1] & SCT_PROP_VOICE))
			answer(SCT_TYPE_READ, SCT_F_ACK, SCT_ACK_FAR_DONE, 90);
		return true;
	}
	if (f[0] == SCT_F_DMR_CALL_SLOT)
		answer(SCT_TYPE_DMR, f[0], SCT_ACK_OK, 1);
	return true;
}

static void report(uint8_t type, const uint8_t *body, uint8_t n)
{
	uint8_t p[SCT_PKT_MAX] = { SCT_SYNC0, SCT_SYNC1, SCT_SYNC2, 0, n, type };

	memcpy(&p[SCT_HDR_BYTES], body, n);
	sct_dmr_packet(p, (uint16_t)(SCT_HDR_BYTES + n), now);
}

static void report_block(uint8_t type, const uint8_t *frames)
{
	uint8_t b[2 + 4 * FRAME] = { SCT_F_CHAN_D, 4 * FRAME };

	memcpy(&b[2], frames, 4 * FRAME);
	report(type, b, sizeof(b));
}

// --- Voice frames that can be told apart: valid air frames of made-up vocoder bits ---

static void voice_frame(int k, uint8_t f[FRAME])
{
	uint8_t bits[DMR_PRIVACY_AMBE_FRAME_BITS];
	uint32_t r = 0x9E3779B9u * (uint32_t)(k + 1);

	for (int i = 0; i < DMR_PRIVACY_AMBE_FRAME_BITS; i++) {
		r = r * 1664525u + 1013904223u;
		bits[i] = (uint8_t)(r >> 31);
	}
	dmrPrivacyAmbeEncode(bits, f);
}

// The frame as it stands at place sf (0-17) of a superframe under the key (its own inverse)
static void scramble(const dmrPrivacyKey_t *pk, int sf, uint8_t f[FRAME])
{
	uint8_t burst[3 * FRAME];

	if (pk->type == DMR_PRIVACY_OFF)
		return;
	for (int i = 0; i < 3; i++)
		memcpy(&burst[i * FRAME], f, FRAME);
	dmrPrivacyApplyBurst(pk->type, pk->key, burst, (uint8_t)(sf / 3), false);
	memcpy(f, &burst[(sf % 3) * FRAME], FRAME);
}

// AES-256 (dmr-voice.md 5.1), the third kind of key here, beside the core's two of basic privacy
#define AES		((dmrPrivacyType_t)0x7F)
#define AES_KEY_ID	7
#define AES_MI		0x12345678u
static const uint8_t AES_KEY[DMR_AES_KEY_BYTES] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
static bool aes;
static dmrPrivacyKey_t key;

// The call's frame k as it is on air under the radio's key
static void encrypt(int k, uint8_t f[FRAME])
{
	uint8_t burst[3 * FRAME], iv[16], ks[DMR_AES_BURST_KS_BYTES];
	aes256_ctx_t ctx;

	if (!aes) {
		scramble(&key, k % SF_FRAMES, f);
		return;
	}
	for (int i = 0; i < 3; i++)
		memcpy(&burst[i * FRAME], f, FRAME);
	aes256Init(&ctx, AES_KEY);
	dmrAesIv(AES_MI, (uint32_t)(k / SF_FRAMES), iv);
	dmrAesBurstKeystream(&ctx, iv, (uint8_t)(k % SF_FRAMES / 3), ks);
	dmrAesApplyBurst(ks, burst, false);
	memcpy(f, &burst[(k % 3) * FRAME], FRAME);
}

// Which made-up frame f is, from k on, -1 none
static int which(const uint8_t f[FRAME], int from)
{
	uint8_t v[FRAME];

	for (int k = from; k < from + 120; k++) {
		voice_frame(k, v);
		if (memcmp(v, f, FRAME) == 0)
			return k;
	}
	return -1;
}

static bool is_silence(const uint8_t f[FRAME])
{
	return memcmp(f, dmr_ambe_silence, FRAME) == 0;
}

// --- The radio: the board's port, and the core's voice source and sink on the modem ---

static int depth;
static void lock(void *ctx) { (void)ctx; depth++; }
static void unlock(void *ctx) { (void)ctx; depth--; }
static bool chip_up = true;
static bool ready(void *ctx) { (void)ctx; return chip_up; }

// A chip that takes the carrier from the board
static const sct_dmr_port_t port = {
	.send = chip_send, .call_option = { 0x01, 0x40, 0x42, 0x4F, 0x08 }, .report_field = 0xFF, .rx_ready = 2,
	.rx_settle_ms = 14, .ready = ready, .lock = lock, .unlock = unlock,
};

static bool codec;		// the radio core's modem_codec
static int sink_lost;
static bool src_next(uint8_t f[FRAME], void *ctx)
{
	(void)ctx;
	if (codec)
		return m->rec_frame(f);
	memset(f, 0, FRAME);
	return true;
}
static void sink_frame(const uint8_t f[FRAME], void *ctx)
{
	(void)ctx;
	if (codec)
		m->play_frame(f);
}
static void on_lost(void *ctx) { (void)ctx; sink_lost++; }
static const dmr_voice_source_t source = { .next = src_next };
static const dmr_voice_sink_t sink = { .frame = sink_frame, .lost = on_lost };

static bool carrier;
static uint32_t next_tick;

static void step(void)
{
	now += POLL_MS;
	// What the chip has to say
	for (int i = 0; i < chip.nans;) {
		if ((int32_t)(now - chip.ans[i].at) < 0) {
			i++;
			continue;
		}
		uint8_t b[2] = { chip.ans[i].id, chip.ans[i].status }, type = chip.ans[i].type;

		memmove(&chip.ans[i], &chip.ans[i + 1], (size_t)(--chip.nans - i) * sizeof(chip.ans[0]));
		report(type, b, 2);
	}
	while (chip.mode == 2 && (chip.io & IO_ENC_OUT) && (int32_t)(now - chip.enc_ms) >= 0) {
		uint8_t f[4 * FRAME];

		for (int i = 0; i < 4; i++)
			voice_frame(chip.enc_n++, &f[i * FRAME]);
		report_block(SCT_TYPE_READ, f);
		chip.enc_ms += 80;
	}
	sct_dmr_poll(now);
	sct_dmr_carrier(carrier ? 2 : 0);
	if ((int32_t)(now - next_tick) >= 0) {
		next_tick = now + TICK_MS;
		dmr_call_poll(now);
	}
}

static void run(uint32_t ms)
{
	for (uint32_t end = now + ms; (int32_t)(now - end) < 0;)
		step();
}

static dmr_call_config_t cfg;
static dmrAesState_t aes_keys;

// A DMR channel, its voice through the MCU with a key on, as radio_sm sets it (modem_codec_set)
static void channel(dmrPrivacyType_t type, uint16_t k)
{
	aes = type == AES;
	key.type = aes ? DMR_PRIVACY_MOTOROLA_BP : type;	// the LC of an AES call reads the same
	key.key = k;
	dmr_call_config_default(&cfg);
	cfg.own_id = 3101234;
	cfg.cc = CC;
	cfg.ts = 1;
	cfg.talk_target.id = 91;
	cfg.access = DMR_ACCESS_IMPOLITE;
	cfg.tx_ahead = 2;		// radio_sm.c MODEM_VOICE_TX_AHEAD
	codec = type != DMR_PRIVACY_OFF;
	if (codec) {
		cfg.privacy = dmrPrivacyCallHook;
		cfg.privacy_ctx = &key;
		cfg.tx_svc = dmrPrivacyServiceOptions(key.type, 0);
		cfg.tx_fid = dmrPrivacyFID(key.type, 0);
	}
	if (aes) {
		dmrAesStateInit(&aes_keys);
		CHECK(dmrAesSetKey(&aes_keys, 0, DMR_AES_ALG_AES256, AES_KEY_ID, AES_KEY));
		cfg.privacy = NULL;
		cfg.crypt = dmrAesCallHook;
		cfg.crypt_ctx = &aes_keys;
	}
	if (m->voice_frames != NULL)
		m->voice_frames(codec ? HAL_VF_CODEC : HAL_VF_OFF);
	dmr_call_configure(&cfg);
}

static void radio_on(dmrPrivacyType_t type, uint16_t k)
{
	memset(&chip, 0, sizeof(chip));
	carrier = false;
	sink_lost = 0;
	now += 5000;
	next_tick = now;
	sct_dmr_init(&port);
	dmr_call_init(m);
	dmr_call_set_voice(&sink, &source);
	channel(type, k);
	CHECK(dmr_call_start());
	run(300);
	sct_dmr_reset_stats();
}

static void radio_off(void)
{
	dmr_call_stop();
	run(20);
	CHECK(chip.io == 0 && depth == 0);
}

// --- A call on the air ---

typedef struct {
	uint32_t src;
	int bursts;
	uint32_t delay;		// the first header to the chip's first block (measured: 60 ms after burst A), without
				// the PI header's burst
	bool terminator;
	int lose_block;		// this block never comes (-1 none), nor the lose_n - 1 after it
	int lose_n;
	int late_block;		// ... comes late_ms late, and the later ones on time
	uint32_t late_ms;
	int cut_burst;		// the signal goes here with no terminator (0: it doesn't)
	uint32_t hang;		// ... but the carrier stays this long after it (a repeater's hang time)
	int event_burst;	// event() runs here (0: never), event_ms later
	uint32_t event_ms;
	void (*event)(void);
	int fast_ppm;		// the chip's clock against the radio's
} call_t;
static const call_t CALL = { .src = 3107777, .bursts = 36, .delay = 240, .terminator = true, .lose_block = -1,
			     .lose_n = 1, .late_block = -1 };

static void lc_frame(uint8_t kind, uint32_t src)
{
	uint8_t cc[2] = { SCT_F_DMR_CC, CC };
	uint8_t f[12] = { SCT_F_DATA_FRAME, kind, 9, 0, dmrPrivacyFID(key.type, 0), dmrPrivacyServiceOptions(key.type, 0),
			  0, 0, 91, (uint8_t)(src >> 16), (uint8_t)(src >> 8), (uint8_t)src };

	report(SCT_TYPE_READ | SCT_TYPE_FAR, cc, 2);
	report(SCT_TYPE_READ | SCT_TYPE_FAR, f, 12);
}

// The PI header of an AES call, after its LC headers. The chip checks its CRC and strips it
static void pi_frame(void)
{
	uint8_t f[13] = { SCT_F_DATA_FRAME, DMR_BURST_PI_HEADER, 10, DMR_AES_ALG_AES256, 0x10, AES_KEY_ID,
			  (uint8_t)(AES_MI >> 24), (uint8_t)(AES_MI >> 16), (uint8_t)(AES_MI >> 8), (uint8_t)AES_MI };

	report(SCT_TYPE_READ | SCT_TYPE_FAR, f, sizeof(f));
}

static uint32_t block_due(const call_t *c, uint32_t t0, int block)
{
	return t0 + (aes ? 60u : 0u) + c->delay + 80u * (uint32_t)block - (uint32_t)(80ll * block * c->fast_ppm / 1000000) +
	       (block == c->late_block ? c->late_ms : 0u);
}

static void hear(const call_t *c)
{
	uint32_t t0 = now;
	int hdr = 0, block = 0, frames = 3 * c->bursts;
	int hdrs = aes ? 4 : 3;
	uint32_t voice0 = t0 + 60u * (uint32_t)hdrs;	// burst A, a burst after the last header
	uint32_t end = voice0 + 60u * (uint32_t)c->bursts;
	bool event_due = c->event_burst != 0;

	if (c->cut_burst != 0) {
		frames = 3 * c->cut_burst;
		end = voice0 + 60u * (uint32_t)c->cut_burst;
	}
	carrier = true;
	while ((int32_t)(now - end) < 0) {
		if (hdr < hdrs && (int32_t)(now - t0) >= 60 * hdr) {
			if (hdr < 3)
				lc_frame(DMR_BURST_VOICE_LC_HEADER, c->src);
			else
				pi_frame();
			hdr++;
		}
		uint32_t due = block_due(c, t0, block);

		while (4 * (block + 1) <= frames && (int32_t)(now - due) >= 0) {
			uint8_t f[4 * FRAME];

			for (int i = 0; i < 4; i++) {
				voice_frame(4 * block + i, &f[i * FRAME]);
				encrypt(4 * block + i, &f[i * FRAME]);
			}
			bool lost = c->lose_block >= 0 && block >= c->lose_block && block < c->lose_block + c->lose_n;

			if (!lost && (chip.io & IO_DEC_OUT) && chip.mode == 1)
				report_block(SCT_TYPE_READ | SCT_TYPE_FAR, f);
			block++;
			due = block_due(c, t0, block);
		}
		if (event_due && (int32_t)(now - voice0) >= 60 * c->event_burst + (int32_t)c->event_ms) {
			event_due = false;
			c->event();
		}
		step();
	}
	if (c->cut_burst != 0) {
		run(c->hang);
		carrier = false;
		return;
	}
	if (c->terminator)
		lc_frame(DMR_BURST_TERMINATOR_LC, c->src);
	carrier = false;
}

// What reached the decoder from its frame at on: in order, how many are the call's own (clear again), and silences
// (early: the wrong ones before its first)
typedef struct { int voice, silence, wrong, first, early; } heard_t;
static heard_t decoder(int at)
{
	heard_t h = { 0, 0, 0, -1, 0 };
	int k = 0;

	for (int i = at; i < chip.dec_n; i++) {
		int w = which(chip.dec[i], k);

		if (w >= 0) {
			if (h.first < 0)
				h.first = w;
			h.voice++;
			k = w + 1;
		} else if (is_silence(chip.dec[i])) {
			h.silence++;
		} else {
			h.wrong++;
			h.early += h.first < 0;
		}
	}
	return h;
}

static const struct { dmrPrivacyType_t type; uint16_t key; } KEYS[] = {
	{ DMR_PRIVACY_MOTOROLA_BP, 5 }, { DMR_PRIVACY_ANYTONE_BP, 0x1234 }, { AES, 0 },
};

// A whole call heard, chips of three delays: every frame descrambled, in order, to the decoder
static void test_receive(void)
{
	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (uint32_t delay = 200; delay <= 280; delay += 40) {
			call_t c = CALL;
			sct_dmr_stats_t st;

			c.delay = delay;
			radio_on(KEYS[k].type, KEYS[k].key);
			CHECK(chip.io == (IO_DEC_OUT | IO_DEC_IN));
			hear(&c);
			run(500);
			sct_dmr_get_stats(&st);
			heard_t h = decoder(0);

			if (h.wrong != 0 || h.voice < 96)
				printf("# receive key %u, delay %u: voice %d, silence %d, wrong %d\n", k, (unsigned)delay,
				       h.voice, h.silence, h.wrong);
			CHECK(h.first == 0 && h.voice >= 96 && h.wrong == 0 && chip.refused == 0);
			CHECK(st.vf_lost == 0);
			CHECK(dmr_call_view()->state == DMR_CALL_STATE_IDLE);
			radio_off();
		}
	}
}

// How many of the call's frames from its frame at on reached the decoder clear
static int heard_from(int at)
{
	int n = 0;

	for (int i = 0; i < chip.dec_n; i++)
		n += which(chip.dec[i], at) >= 0;
	return n;
}

// A block of the chip's that never comes, and one that comes late: the frames around it are lost at most, never the
// rest of the call. 36 bursts, frame 60 is well after each
static void test_receive_faults(void)
{
	static const struct { int lose, n, late; uint32_t late_ms; int wrong; } F[] = {
		{ 5, 1, -1, 0, 5 }, { 0, 1, -1, 0, 12 }, { 0, 3, -1, 0, 24 }, { -1, 1, 5, 40, 0 }, { -1, 1, 5, 100, 12 },
	};

	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (unsigned i = 0; i < sizeof(F) / sizeof(F[0]); i++) {
			call_t c = CALL;

			c.lose_block = F[i].lose;
			c.lose_n = F[i].n;
			c.late_block = F[i].late;
			c.late_ms = F[i].late_ms;
			radio_on(KEYS[k].type, KEYS[k].key);
			hear(&c);
			run(500);
			heard_t h = decoder(0);
			int rest = heard_from(60);

			// The first block lost can't be told from a chip that starts later: only the 8-bit key hides it
			bool first = F[i].lose == 0 && KEYS[k].type != DMR_PRIVACY_MOTOROLA_BP;

			if (!first && (h.wrong > F[i].wrong || rest < 36))
				printf("# fault %u key %u: voice %d, wrong %d, from frame 60 on %d\n", i, k, h.voice,
				       h.wrong, rest);
			CHECK(first || (h.wrong <= F[i].wrong && rest >= 36));
			CHECK(dmr_call_view()->state == DMR_CALL_STATE_IDLE);
			radio_off();
		}
	}
}

// A chip whose first block, and so every one, comes long after the headers: the call goes on in the stack, which ends one
// it hears no burst of for a while, and every frame heard is right but the last ones of the silence before them
static void test_receive_late_start(void)
{
	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (uint32_t delay = 300; delay <= 1500; delay += 12) {
			call_t c = CALL;

			c.bursts = 60;
			c.delay = delay;
			radio_on(KEYS[k].type, KEYS[k].key);
			hear(&c);
			run(500);
			heard_t h = decoder(0);
			// 189 frames of 20 ms from the first header to the terminator, 192 with a PI header. Those of the time before the first block are
			// lost twice: silence has their places, and the call ends before as many of its last ones come
			int least = 189 - 2 * (int)delay / 20 - 12 - (KEYS[k].type == AES ? 3 : 0);

			if (h.voice < least || h.wrong > h.early + 2)
				printf("# first block %u ms after the header, key %u: voice %d of %d, wrong %d\n", (unsigned)delay,
				       k, h.voice, least, h.wrong - h.early);
			CHECK(h.voice >= least && h.wrong <= h.early + 2);
			CHECK(dmr_call_view()->state == DMR_CALL_STATE_IDLE);
			radio_off();
		}
	}
}

// The modem task held up for a while, at any time: the chip keeps its blocks, and nothing is lost or moved
static uint32_t stall_ms;
static void stall(void) { now += stall_ms; }
static void test_receive_stall(void)
{
	static const uint32_t MS[] = { 60, 90, 150, 200 };

	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (unsigned i = 0; i < sizeof(MS) / sizeof(MS[0]); i++) {
			int bad = 0, wrong = 0, silence = 0, least = MAX_FRAMES;

			for (uint32_t at = 0; at < 720; at += 12) {
				call_t c = CALL;

				c.delay = 200 + 40 * (at / 240);	// a chip that is early, on time and late
				stall_ms = MS[i];
				c.event_burst = 8;
				c.event_ms = at % 240;
				c.event = stall;
				radio_on(KEYS[k].type, KEYS[k].key);
				hear(&c);
				run(500);
				heard_t h = decoder(0);

				bad += h.first != 0 || h.voice < 96 || h.wrong != 0 || h.silence != 0;
				wrong = h.wrong > wrong ? h.wrong : wrong;
				silence = h.silence > silence ? h.silence : silence;
				least = h.voice < least ? h.voice : least;
				radio_off();
			}
			if (bad != 0)
				printf("# stall %u ms key %u: %d of 60 bad; at worst voice %d, wrong %d, silence %d\n",
				       (unsigned)MS[i], k, bad, least, wrong, silence);
			CHECK(bad == 0);
		}
	}
}

// ... and for longer, up to as long as the stack waits for a burst: some of the voice is lost, but the call goes on
static void test_receive_long_stall(void)
{
	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (uint32_t ms = 240; ms <= 360; ms += 20) {
			int bad = 0, least = MAX_FRAMES;

			for (uint32_t at = 0; at < 720; at += 24) {
				call_t c = CALL;

				c.delay = 200 + 40 * (at / 240);
				stall_ms = ms;
				c.event_burst = 8;
				c.event_ms = at % 240;
				c.event = stall;
				radio_on(KEYS[k].type, KEYS[k].key);
				hear(&c);
				run(500);
				int rest = heard_from(60);

				bad += rest < 32;
				least = rest < least ? rest : least;
				radio_off();
			}
			if (bad != 0)
				printf("# stall %u ms key %u: %d of 30 bad, at worst %d frames from frame 60 on\n", (unsigned)ms, k,
				       bad, least);
			CHECK(bad == 0);
		}
	}
}

// Many blocks in a row that never come, the carrier still up: the call is right from the next one on, and no later
// than before the gap: its last frames are heard too
static void test_receive_gap(void)
{
	static const int BLOCKS[] = { 0, 2, 4, 8, 13, 20 };
	int whole[3] = { 0 };		// the last frame heard of a call with no gap, for a chip early, on time and late

	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (unsigned n = 0; n < 3 * sizeof(BLOCKS) / sizeof(BLOCKS[0]); n++) {
			unsigned i = n / 3;
			call_t c = CALL;
			int back = 4 * (6 + BLOCKS[i]), last = -1, right = 0;
			sct_dmr_stats_t st;

			c.bursts = 60;
			c.delay = 200 + 40 * (n % 3);
			c.lose_block = 6;
			c.lose_n = BLOCKS[i];
			radio_on(KEYS[k].type, KEYS[k].key);
			hear(&c);
			run(500);
			sct_dmr_get_stats(&st);
			for (int j = 0; j < chip.dec_n; j++) {
				for (int f = back; f < 180; f++) {
					uint8_t v[FRAME];

					voice_frame(f, v);
					if (memcmp(v, chip.dec[j], FRAME) == 0) {
						right++;
						last = f;
					}
				}
			}
			if (BLOCKS[i] == 0)
				whole[n % 3] = last;
			if (last != whole[n % 3] || right != last + 1 - back)
				printf("# gap of %d blocks key %u: %d frames after it right, the last %d of %d, dropped %u\n",
				       BLOCKS[i], k, right, last, whole[n % 3], (unsigned)st.vf_lost);
			CHECK(last == whole[n % 3] && last >= 168 && right == last + 1 - back);
			CHECK(dmr_call_view()->state == DMR_CALL_STATE_IDLE);
			radio_off();
		}
	}
}

// ... and for longer than a few seconds, the stack still in the call
static void test_receive_long_gap(void)
{
	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (int n = 60; n <= 180; n += 40) {
			call_t c = CALL;

			c.lose_block = 6;
			c.lose_n = n;
			c.bursts = 36 + 4 * n / 3;
			radio_on(KEYS[k].type, KEYS[k].key);
			hear(&c);
			run(500);
			int rest = heard_from(3 * c.bursts - 60);

			if (rest < 48)
				printf("# gap of %d blocks key %u: %d of the last 60 frames\n", n, k, rest);
			CHECK(rest >= 48);
			radio_off();
		}
	}
}

// One block lost early in a long call from a chip whose clock is fast (far more than a real one's, for a short test):
// the blocks after it stay the call's own
static void test_receive_drift(void)
{
	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (int ppm = -1000; ppm <= 2000; ppm += 1000) {
			call_t c = CALL;
			sct_dmr_stats_t st;

			c.bursts = 1000;
			c.lose_block = 5;
			c.fast_ppm = ppm;
			radio_on(KEYS[k].type, KEYS[k].key);
			hear(&c);
			run(500);
			sct_dmr_get_stats(&st);
			int rest = heard_from(3 * c.bursts - 100);

			if (rest < 90 || st.vf_lost > 12)
				printf("# clock %d ppm key %u: %d of the last 100 frames, dropped %u\n", ppm, k, rest,
				       (unsigned)st.vf_lost);
			CHECK(rest >= 90 && st.vf_lost <= 12);
			radio_off();
		}
	}
}

// CHAN_D reports that are no block of four frames, in a call: nothing moves
static uint8_t odd_len;
static void odd_report(void)
{
	uint8_t b[2 + 5 * FRAME] = { SCT_F_CHAN_D, odd_len };

	report(SCT_TYPE_READ | SCT_TYPE_FAR, b, (uint8_t)(2 + odd_len));
}
static void test_receive_odd_report(void)
{
	static const uint8_t LEN[] = { 0, 1, FRAME, 3 * FRAME, 5 * FRAME };

	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		for (unsigned i = 0; i < sizeof(LEN) / sizeof(LEN[0]); i++) {
			call_t c = CALL;

			odd_len = LEN[i];
			c.event_burst = 10;
			c.event_ms = 5;
			c.event = odd_report;
			radio_on(KEYS[k].type, KEYS[k].key);
			hear(&c);
			run(500);
			heard_t h = decoder(0);

			if (h.first != 0 || h.voice != 108 || h.wrong != 0)
				printf("# report of %u bytes key %u: voice %d, wrong %d\n", odd_len, k, h.voice, h.wrong);
			CHECK(h.first == 0 && h.voice == 108 && h.wrong == 0);
			radio_off();
		}
	}
}

// Blocks long after a call, with no call on: none counts as lost, and the next call is right
static void check_next_call(void);
static void test_receive_stray(void)
{
	uint8_t f[4 * FRAME];

	memset(f, 0x5A, sizeof(f));
	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		sct_dmr_stats_t a, b;

		radio_on(KEYS[k].type, KEYS[k].key);
		hear(&CALL);
		run(20000);
		sct_dmr_get_stats(&a);
		for (int i = 0; i < 3; i++) {
			report_block(SCT_TYPE_READ | SCT_TYPE_FAR, f);
			run(80);
		}
		sct_dmr_get_stats(&b);
		CHECK(b.vf_lost == a.vf_lost);
		check_next_call();
		radio_off();
	}
}

// The decoder's frames of one more whole call are right from its first. A burst of the call before, still on its way
// through the stack, may come ahead of it
static void check_next_call(void)
{
	int at = chip.dec_n;

	hear(&CALL);
	run(500);
	heard_t h = decoder(at);

	CHECK(h.first == 0 && h.voice >= 96 && h.wrong == h.early && h.early <= 3);
}

static void key_off(void) { channel(DMR_PRIVACY_OFF, 0); }
static void chip_restart(void) { chip.io = 0; chip.mode = 0; sct_dmr_restarted(true, now); }
static void talk(void) { dmr_call_ptt(true); }

// A call that ends with no terminator, one cut by a channel change, a chip restart or a key press, and a call after it
static void test_cut_calls(void)
{
	for (unsigned k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
		call_t c = CALL;

		c.cut_burst = 17;
		radio_on(KEYS[k].type, KEYS[k].key);
		hear(&c);
		run(3000);
		CHECK(dmr_call_view()->state == DMR_CALL_STATE_IDLE && decoder(0).voice >= 44);
		check_next_call();
		radio_off();

		// ... with the carrier still up, so the chip says nothing of the end, until the next call's header
		for (uint32_t hang = 60; hang <= 960; hang += 100) {
			c.hang = hang;
			radio_on(KEYS[k].type, KEYS[k].key);
			hear(&c);
			check_next_call();
			radio_off();
		}

		// The channel with a key left for one without: no route, no frame to the chip, and a clear call is the chip's
		c = CALL;
		c.event_burst = 10;
		c.event = key_off;
		radio_on(KEYS[k].type, KEYS[k].key);
		hear(&c);
		run(1500);
		CHECK(chip.io == 0);
		int in = chip.blocks_in;

		hear(&CALL);
		run(500);
		CHECK(chip.io == 0 && chip.blocks_in == in);
		channel(KEYS[k].type, KEYS[k].key);
		run(100);
		CHECK(chip.io == (IO_DEC_OUT | IO_DEC_IN));
		check_next_call();
		radio_off();

		// The chip starts over: it has no route, and gets it again
		c.event = chip_restart;
		radio_on(KEYS[k].type, KEYS[k].key);
		c.event_burst = 10;
		int routes = chip.route_writes;

		hear(&c);
		run(1500);
		CHECK(chip.route_writes > routes && chip.io == (IO_DEC_OUT | IO_DEC_IN));
		check_next_call();
		radio_off();

		// Talking over a call, then receive again
		c.event = talk;
		radio_on(KEYS[k].type, KEYS[k].key);
		hear(&c);
		dmr_call_ptt(false);
		run(2000);
		CHECK(chip.io == (IO_DEC_OUT | IO_DEC_IN) && !m->is_transmitting());
		check_next_call();
		radio_off();
	}
}

int main(void)
{
	test_receive();
	test_receive_faults();
	test_receive_late_start();
	test_receive_stall();
	test_receive_long_stall();
	test_receive_gap();
	test_receive_long_gap();
	test_receive_drift();
	test_receive_odd_report();
	test_receive_stray();
	test_cut_calls();
	printf("sctVoiceTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}

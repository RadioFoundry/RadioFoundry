// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The D-STAR radio module against a fake AIR provider and the board's RF permission boundary.
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "codeplug/codeplug_records.h"
#include "codeplug/codeplug_tag.h"
#include "dstar/dstar_air.h"
#include "dstar/dstar_voice.h"
#include "radio/radio.h"
#include "radio/radio_dstar.h"
#include "settings/settings.h"

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
#define CHUNK 144u
#define DEPTH 3u
#define CHUNK_MS 30u

enum inject {
	NORMAL, NO_FIT, DEV_APPROX, RATE_DOUBLED, OPEN_FAIL, QUEUE_FAIL, KEY_FAIL, BEGIN_FAIL,
	AUDIO_RETRY, AUDIO_FAIL, NO_CODEC,
};
static unsigned failures;
static settings_t settings;
static const char *callsign;
static const channel_t channel = {
	.kind = CODEPLUG_KIND_DSTAR, .rx_hz = 438600000u, .tx_hz = 431000000u, .bw = RADIO_BW_25K,
	.rx_tone = { .type = TONE_CTCSS, .value = 885 },
};

static struct {
	enum inject fail;
	radio_mode_t mode;
	uint32_t rx_hz, now_ms;
	radio_bw_t bw;
	subtone_t rx_tone;
	bool flat, keyed, open, started;
	air_event_cb_t event;
	void *event_ctx;
	air_tx_chunk_t queued[DEPTH];
	unsigned queued_count, queue_calls, queue_fail_at, last_chunks, opens, closes, key_calls, unkeys, begins, aborts;
	audio_block_cb_t audio_cb;
	void *audio_ctx;
	unsigned audio_starts, voiced_frames;
	dstar_rx_t decoded;
	dstar_header_t header;
} hw;

settings_t *settings_begin(void) { return &settings; }
void settings_end(uint32_t now_ms) { (void)now_ms; }
bool beep_mix(int16_t *spk) { (void)spk; return false; }
uint16_t radio_mic_pcm_q8(void) { return 256; }
void codeplug_radio_name(char out[CODEPLUG_NAME_LEN + 1]) { strcpy(out, callsign); }
int codeplug_tag_params(uint16_t number, const channel_t *ch, uint8_t *buf, uint16_t cap)
{
	(void)number; (void)ch; (void)buf; (void)cap;
	return -1;
}

int codeplug_mode_settings(uint8_t kind, uint8_t *buf, uint16_t cap)
{
	(void)kind; (void)buf; (void)cap;
	return -1;
}

bool codeplug_tag_read(uint16_t number, codeplug_tag_t *tag)
{
	(void)number; (void)tag;
	return false;
}

bool codeplug_tag_write(uint16_t number, const char *name, const codeplug_tag_t *tag,
                       const uint8_t *params, uint16_t len)
{
	(void)number; (void)name; (void)tag; (void)params; (void)len;
	return false;
}

static void set_mode(radio_mode_t mode)
{
	CHECK(!hw.keyed && !hw.flat && !hw.open);
	hw.mode = mode;
}

static bool tune(uint32_t hz, radio_bw_t bw, const subtone_t *tone)
{
	CHECK(!hw.keyed && !hw.flat && !hw.open);
	hw.rx_hz = hz;
	hw.bw = bw;
	hw.rx_tone = *tone;
	return true;
}

static bool key(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tone)
{
	(void)power;
	CHECK(bw == RADIO_BW_12K5 && tone->type == TONE_NONE);	// the channel's own are FM's
	hw.key_calls++;
	CHECK(hz == channel.tx_hz);
	CHECK(!hw.keyed && !hw.flat && hw.mode == RADIO_MODE_DMR);
	CHECK(hw.open && hw.queued_count != 0 && !hw.started);
	if (hw.fail == KEY_FAIL) {
		return false;
	}
	hw.keyed = true;
	return true;
}

static void unkey(void)
{
	CHECK(hw.keyed && !hw.started);
	hw.unkeys++;
	hw.keyed = false;
}

static const hal_radio_t radio = { .set_mode = set_mode, .rx = tune, .tx = key, .tx_off = unkey };

static bool flat_start(void)
{
	CHECK(hw.mode == RADIO_MODE_FM && !hw.open && !hw.keyed && !hw.flat);
	hw.flat = true;
	return true;
}

static void flat_stop(void)
{
	CHECK(hw.flat && hw.mode == RADIO_MODE_FM && !hw.keyed);
	hw.flat = false;
}

static uint16_t flat_read(int16_t *buf, uint16_t max) { (void)buf; (void)max; return 0; }

static audio_tap_flat_cal_t flat;
static const audio_tap_flat_cal_t *flat_cal(void) { return &flat; }

static const hal_audio_tap_t tap = {
	.caps = AUDIO_TAP_FM_RX_RAW,
	.fm_rx_flat_rate_hz = 8000, .fm_rx_flat_start = flat_start,
	.fm_rx_flat_stop = flat_stop, .fm_rx_flat_read = flat_read, .flat_cal = flat_cal,
};

static uint32_t fit(const air_profile_t *profile)
{
	CHECK(profile->sym_rate == 4800 && profile->levels == 2 && profile->timing == AIR_TIMING_CONTINUOUS);
	switch (hw.fail) {
	case NO_FIT: return AIR_FIT_RX;
	case DEV_APPROX: return AIR_FIT_TX | AIR_FIT_DEV_APPROX;
	case RATE_DOUBLED: return AIR_FIT_TX | AIR_FIT_RATE_DOUBLED;
	default: return AIR_FIT_TX | AIR_FIT_SHAPE_APPROX | AIR_FIT_UNTESTED;
	}
}

static bool open_air(const air_profile_t *profile, air_event_cb_t cb, void *ctx)
{
	hw.opens++;
	CHECK(!hw.open && !hw.flat && !hw.keyed && hw.mode == RADIO_MODE_DMR);
	CHECK(hw.rx_hz == channel.rx_hz && hw.rx_tone.type == TONE_NONE);
	CHECK(hw.bw == RADIO_BW_12K5);
	CHECK(profile->levels == 2 && cb != NULL);
	if (hw.fail == OPEN_FAIL) {
		return false;
	}
	hw.open = true;
	hw.event = cb;
	hw.event_ctx = ctx;
	return true;
}

static void close_air(void)
{
	CHECK(hw.open && !hw.keyed && !hw.started && !hw.flat);
	hw.closes++;
	hw.open = false;
	hw.queued_count = 0;
	hw.event = NULL;
}

static bool queue_air(const air_tx_chunk_t *chunk)
{
	hw.queue_calls++;
	CHECK(hw.open && hw.queued_count < DEPTH && !hw.flat);
	CHECK(chunk->nsyms != 0 && chunk->nsyms <= CHUNK);
	CHECK((chunk->flags & AIR_TX_SLOT_EMPTY) == 0 && chunk->at_slot == 0);
	CHECK((chunk->flags & AIR_TX_LAST) != 0 || chunk->nsyms == CHUNK);
	if (hw.queue_calls == hw.queue_fail_at || hw.queued_count == DEPTH) {
		return false;
	}
	hw.queued[hw.queued_count++] = *chunk;
	return true;
}

static uint8_t space_air(void) { return (uint8_t)(DEPTH - hw.queued_count); }

static bool begin_air(void)
{
	hw.begins++;
	CHECK(hw.open && hw.keyed && hw.queued_count != 0 && !hw.started);
	if (hw.fail == BEGIN_FAIL) {
		return false;
	}
	hw.started = true;
	return true;
}

static void event(uint8_t kind)
{
	CHECK(hw.event != NULL);
	if (hw.event != NULL) {
		const air_event_t ev = { .kind = kind, .t_us = hw.now_ms * 1000u };
		hw.event(&ev, hw.event_ctx);
	}
}

static void abort_air(void)
{
	CHECK(hw.open);
	hw.aborts++;
	hw.queued_count = 0;
	hw.started = false;
	event(AIR_EV_TX_DONE);
}

static uint32_t air_clock(void) { return hw.now_ms * 1000u; }

static const hal_air_t air = {
	.fit = fit, .open = open_air, .close = close_air, .tx_begin = begin_air, .tx_queue = queue_air,
	.tx_space = space_air, .tx_abort = abort_air, .now_us = air_clock,
	.tx_chunk_syms = CHUNK, .tx_queue_depth = DEPTH, .tx_lead_ms = CHUNK_MS,
};

static union {
	uint64_t align;
	radio_dstar_voice_mem_t mem;
} codec_ram;

static void *lend(size_t *bytes)
{
	if (hw.fail == NO_CODEC) {
		return NULL;
	}
	*bytes = sizeof codec_ram.mem;
	return &codec_ram.mem;
}

static bool audio_start(audio_block_cb_t cb, void *ctx)
{
	hw.audio_starts++;
	CHECK(!hw.open && !hw.keyed);
	if (hw.audio_starts > 1) {
		CHECK(hw.mode == RADIO_MODE_DMR && hw.bw == RADIO_BW_12K5);
	}
	if (hw.fail == AUDIO_FAIL || (hw.fail == AUDIO_RETRY && hw.audio_starts == 1)) {
		return false;
	}
	hw.audio_cb = cb;
	hw.audio_ctx = ctx;
	return true;
}

static void audio_stop(void) { hw.audio_cb = NULL; }

static const hal_vocoder_t vocoder = { .lend = lend };
static const hal_audio_t audio = { .start = audio_start, .stop = audio_stop };

const board_t board = {
	.name = "test", .radio = &radio, .air = &air, .audio_tap = &tap, .audio = &audio, .vocoder = &vocoder,
};

static void received_header(void *ctx, const dstar_header_t *header, bool from_slow)
{
	(void)ctx;
	if (!from_slow) {
		hw.header = *header;
	}
}

static void received_voice(void *ctx, const uint8_t voice[DSTAR_VOICE_BYTES], uint8_t frame)
{
	(void)ctx; (void)frame;
	if (memcmp(voice, dstar_voice_silence, DSTAR_VOICE_BYTES) != 0) {
		hw.voiced_frames++;
	}
}

static void start(enum inject fail, const char *my)
{
	memset(&hw, 0, sizeof hw);
	memset(&settings, 0, sizeof settings);
	callsign = my;
	hw.fail = fail;
	hw.queue_fail_at = fail == QUEUE_FAIL ? 2 : 0;
	hw.now_ms = 1000;
	const dstar_rx_cb_t decoder = { .header = received_header, .voice = received_voice };
	dstar_rx_init(&hw.decoded, &decoder);
	board.radio->set_mode(RADIO_MODE_FM);
	CHECK(board.radio->rx(channel.rx_hz, (radio_bw_t)channel.bw, &channel.rx_tone));
	radio_dstar_init(&audio);
	CHECK(radio_dstar_start(0, &channel, hw.now_ms));
	CHECK(hw.flat);
}

static void check_rx(void)
{
	CHECK(hw.mode == RADIO_MODE_FM && hw.flat && !hw.open && !hw.keyed);
	CHECK(hw.rx_hz == channel.rx_hz && hw.bw == (radio_bw_t)channel.bw);
	CHECK(hw.rx_tone.type == channel.rx_tone.type && hw.rx_tone.value == channel.rx_tone.value);
	CHECK(hw.queued_count == 0);
}

// Test the module at the same board boundary as radio_sm's D-STAR PTT handler.
static uint8_t press(void)
{
	uint8_t deny = radio_dstar_tx_check();
	if (deny != TXDENY_NONE) {
		return deny;
	}
	if (!radio_dstar_tx_prepare(&channel)) {
		return TXDENY_REFUSED;
	}
	static const subtone_t none = { TONE_NONE, 0 };
	if (!board.radio->tx(channel.tx_hz, RADIO_BW_12K5, 0, &none)) {
		radio_dstar_rx_again(hw.now_ms);
		return TXDENY_REFUSED;
	}
	if (!radio_dstar_tx_start(hw.now_ms)) {
		board.radio->tx_off();
		radio_dstar_rx_again(hw.now_ms);
		return TXDENY_REFUSED;
	}
	return TXDENY_NONE;
}

static void finish(void)
{
	board.radio->tx_off();
	radio_dstar_rx_again(hw.now_ms);
	check_rx();
	radio_dstar_stop();
}

static void consume_chunk(void)
{
	CHECK(hw.started && hw.open && hw.keyed);
	hw.now_ms += CHUNK_MS;
	if (hw.queued_count == 0) {
		event(AIR_EV_TX_UNDERRUN);
		return;
	}
	const air_tx_chunk_t chunk = hw.queued[0];
	hw.queued_count--;
	memmove(hw.queued, hw.queued + 1, hw.queued_count * sizeof chunk);
	for (uint16_t i = 0; i < chunk.nsyms; i++) {
		uint8_t dibit = (chunk.syms[i / 4u] >> (6u - 2u * (i % 4u))) & 3u;
		CHECK(dibit == 1 || dibit == 3);
		dstar_rx_bit(&hw.decoded, dibit == 1 ? 96 : -96, 96);
	}
	if ((chunk.flags & AIR_TX_LAST) != 0) {
		CHECK(hw.queued_count == 0);
		hw.last_chunks++;
		hw.started = false;
		event(AIR_EV_TX_DONE);
	} else {
		event(AIR_EV_TX_SPACE);
	}
}

static void mic_block(void)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES], spk[AUDIO_BLOCK_SAMPLES];
	// A triangular wave, 125 Hz at the audio interface's 8 kHz.
	for (unsigned i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		int phase = (int)(i % 64u);
		mic[i] = (int16_t)(400 * (phase < 32 ? phase - 16 : 48 - phase));
	}
	CHECK(hw.audio_cb != NULL);
	if (hw.audio_cb != NULL) {
		hw.audio_cb(mic, spk, hw.audio_ctx);
	}
}

static void test_over(enum inject fail)
{
	start(fail, "Q1ABC");
	if (fail == AUDIO_RETRY) {
		radio_dstar_view_t view;
		radio_dstar_view(&view);
		CHECK(view.voice_off == RDSTAR_VOICE_NO_STREAM && !radio_dstar_streaming());
	}
	CHECK(press() == TXDENY_NONE);
	radio_dstar_view_t view;
	radio_dstar_view(&view);
	CHECK(view.voice_off == RDSTAR_VOICE_OK && radio_dstar_streaming());
	CHECK(hw.audio_starts == (fail == AUDIO_RETRY ? 2u : 1u));
	event(AIR_EV_TX_STARTED);
	for (unsigned chunk = 0; chunk < 10 && hw.started; chunk++) {
		mic_block();
		if (chunk % 2u != 0) {
			mic_block();
		}
		consume_chunk();
		radio_dstar_poll(hw.now_ms);
		CHECK(!radio_dstar_tx_done(hw.now_ms));
	}
	CHECK(hw.decoded.headers == 1 && memcmp(hw.header.my, "Q1ABC   ", DSTAR_CALL_LEN) == 0);
	CHECK(hw.decoded.polarity == (flat.tx_invert ? -1 : 1) && hw.decoded.frames != 0 && hw.voiced_frames != 0);
	radio_dstar_tx_release();
	for (unsigned chunk = 0; chunk < 40 && hw.started; chunk++) {
		consume_chunk();
		radio_dstar_poll(hw.now_ms);
	}
	CHECK(radio_dstar_tx_done(hw.now_ms));
	CHECK(hw.last_chunks == 1 && hw.decoded.ends == 1 && hw.decoded.losts == 0);
	CHECK(hw.aborts == 0);
	finish();
	CHECK(hw.closes == 1 && hw.unkeys == 1);
}

static void test_refusals(void)
{
	const struct {
		enum inject fail;
		const char *my;
		unsigned opens, queue_calls, keys, begins, unkeys, closes;
	} cases[] = {
		{ .fail = NORMAL, .my = "" },
		{ .fail = NO_FIT, .my = "Q1ABC" },
		{ .fail = DEV_APPROX, .my = "Q1ABC" },
		{ .fail = RATE_DOUBLED, .my = "Q1ABC" },
		{ OPEN_FAIL, "Q1ABC", .opens = 1 },
		{ QUEUE_FAIL, "Q1ABC", .opens = 1, .queue_calls = 2, .closes = 1 },
		{ KEY_FAIL, "Q1ABC", .opens = 1, .keys = 1, .closes = 1 },
		{ BEGIN_FAIL, "Q1ABC", .opens = 1, .keys = 1, .begins = 1, .unkeys = 1, .closes = 1 },
	};
	for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		start(cases[i].fail, cases[i].my);
		const uint8_t deny = press();
		CHECK(i == 0 ? deny == TXDENY_NO_CALL : deny != TXDENY_NONE);
		check_rx();
		CHECK(hw.opens == cases[i].opens && hw.closes == cases[i].closes);
		CHECK(hw.key_calls == cases[i].keys && hw.begins == cases[i].begins && hw.unkeys == cases[i].unkeys);
		if (cases[i].keys == 0) {
			CHECK(hw.queue_calls == cases[i].queue_calls);
		}
		radio_dstar_stop();
	}
}

static void test_audio_refusal(enum inject fail)
{
	start(fail, "Q1ABC");
	CHECK(press() != TXDENY_NONE);
	check_rx();
	radio_dstar_view_t view;
	radio_dstar_view(&view);
	CHECK(view.voice_off == (fail == AUDIO_FAIL ? RDSTAR_VOICE_NO_STREAM : RDSTAR_VOICE_NO_RAM));
	CHECK(hw.audio_starts == (fail == AUDIO_FAIL ? 2u : 1u));
	CHECK(hw.opens == 0 && hw.queue_calls == 0 && hw.key_calls == 0 && hw.begins == 0);
	radio_dstar_stop();
}

static void test_provider_underrun(void)
{
	start(NORMAL, "Q1ABC");
	CHECK(press() == TXDENY_NONE);
	event(AIR_EV_TX_STARTED);
	// The provider exhausts the primed chunks while the radio task is held back.
	for (unsigned chunk = 0; chunk <= DEPTH && hw.started; chunk++) {
		consume_chunk();
	}
	radio_dstar_poll(hw.now_ms);
	CHECK(radio_dstar_tx_done(hw.now_ms));
	CHECK(hw.aborts == 1 && hw.last_chunks == 0);
	finish();
}

static void test_refill_failure(void)
{
	start(NORMAL, "Q1ABC");
	CHECK(press() == TXDENY_NONE);
	event(AIR_EV_TX_STARTED);
	hw.queue_fail_at = hw.queue_calls + 1;
	consume_chunk();
	radio_dstar_poll(hw.now_ms);
	CHECK(radio_dstar_tx_done(hw.now_ms));
	CHECK(hw.aborts == 1 && hw.last_chunks == 0);
	finish();
}

static void test_provider_stall(bool released)
{
	start(NORMAL, "Q1ABC");
	CHECK(press() == TXDENY_NONE);
	CHECK(!radio_dstar_tx_done(hw.now_ms));
	if (released) {
		radio_dstar_tx_release();
	}
	// A provider that stops sending both TX_SPACE and TX_DONE must not keep the PA armed.
	for (unsigned step = 0; step < 20 && !radio_dstar_tx_done(hw.now_ms); step++) {
		hw.now_ms += CHUNK_MS;
		radio_dstar_poll(hw.now_ms);
	}
	CHECK(radio_dstar_tx_done(hw.now_ms));
	CHECK(hw.aborts == 1 && hw.last_chunks == 0);
	finish();
}

int main(void)
{
	test_over(NORMAL);
	flat.tx_invert = true;	// a board whose path inverts: a 1 as the lower frequency
	test_over(NORMAL);
	flat.tx_invert = false;
	test_over(AUDIO_RETRY);
	test_refusals();
	test_audio_refusal(AUDIO_FAIL);
	test_audio_refusal(NO_CODEC);
	test_provider_underrun();
	test_refill_failure();
	test_provider_stall(false);
	test_provider_stall(true);
	if (failures != 0) {
		return 1;
	}
	puts("radioDstarRawTest: passed");
	return 0;
}

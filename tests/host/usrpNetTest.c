// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The PCM stream shared with a host audio session (core/usbaudio/audio_mux.c) and USRP on the radio's network address
// (core/usbaudio/usrp_net.c), against a fake board stream, IP gateway and radio core (docs/spec/usb-audio.md)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "hal_time.h"
#include "dmr/ipGateway.h"
#include "radio/radio.h"
#include "usbaudio/audio_mux.h"
#include "usbaudio/usrp.h"
#include "usbaudio/usrp_net.h"
#include "net/webctl.h"
#if CONFIG_USRP_SERIAL
#include "usbaudio/usrp_serial.h"
#include "usbaudio/slip.h"
#include "hostlink/hostlink.h"
#include "debuglink/dl_fmt.h"
#endif

static int failures;
static int checks;

#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint32_t now;
uint32_t hal_millis(void) { return now; }

// ---- the board's stream ----

static struct {
	int starts, stops;
	bool streaming;
	bool fail;		// start() returns false (no codec clock)
	audio_block_cb_t cb;
} hw;
static bool a_start(audio_block_cb_t cb, void *ctx) { (void)ctx; hw.starts++; if (hw.fail) { return false; } hw.cb = cb; hw.streaming = true; return true; }
static void a_stop(void) { hw.stops++; hw.streaming = false; hw.cb = NULL; }
static void a_pcm(bool on) { (void)on; }
static const hal_audio_t fake_audio = { .start = a_start, .stop = a_stop, .speaker_pcm = a_pcm, .speaker_lead_ms = 60 };

static int16_t mic[AUDIO_BLOCK_SAMPLES], spk[AUDIO_BLOCK_SAMPLES];

static void block(void)
{
	if (hw.streaming && hw.cb != NULL) {
		hw.cb(mic, spk, NULL);
	}
}

// A radio user's callback: copies what it got as the microphone, writes 7s to the speaker
static int16_t prim_mic[AUDIO_BLOCK_SAMPLES];
static int prim_blocks;
static void prim(const int16_t *m, int16_t *s, void *ctx)
{
	(void)ctx;
	memcpy(prim_mic, m, sizeof prim_mic);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		s[i] = 7;
	}
	prim_blocks++;
}

static bool tap_inject(audio_tap_pull_t pull, audio_tap_mode_t mode) { (void)pull; (void)mode; return true; }
static hal_audio_tap_t tap = { .caps = AUDIO_TAP_FM_RX | AUDIO_TAP_FM_TX | AUDIO_TAP_DMR, .fm_tx_inject = tap_inject };

const board_t board = { .name = "fake", .audio = &fake_audio, .audio_tap = &tap };

// ---- the IP gateway ----

static ipGatewayUdpHandler bound;
static uint16_t bound_port;
static uint8_t local[IPGW_LOCAL_MAX];
#define MAX_SENT 64
static struct {
	uint32_t ip;
	uint16_t sport, dport;
	int len;
	uint8_t data[USRP_MAX_LEN];
} sent[MAX_SENT];
static int nsent;
static bool send_busy;
static uint32_t send_cost_ms;	// a blocking send: the clock runs and the audio interrupt delivers a block per 20 ms
static int sends;

bool ipGatewayUdpBind(uint16_t port, ipGatewayUdpHandler handler) { bound_port = port; bound = handler; return true; }
uint8_t *ipGatewayLocalPayload(void) { return local; }
uint32_t ipGatewayHostIP(void) { return 0x0A000002u; }
bool ipGatewayUdpSend(uint32_t ip, uint16_t sport, uint16_t dport, const uint8_t *p, int len)
{
	if (send_busy) {
		return false;
	}
	if (nsent < MAX_SENT && len <= USRP_MAX_LEN) {
		sent[nsent].ip = ip;
		sent[nsent].sport = sport;
		sent[nsent].dport = dport;
		sent[nsent].len = len;
		memcpy(sent[nsent].data, p, (size_t)len);
	}
	nsent++;
	sends++;
	for (uint32_t t = 0; t < send_cost_ms; t += 5) {
		now += 5;
		if ((t % 20) == 15) {
			block();
		}
	}
	return true;
}

// ---- the radio core ----

static radio_view_t view;
static int ptt_downs, ptt_ups, host_downs;
static bool keyed;
void radio_get_view(radio_view_t *v) { *v = view; }
static bool radio_ends_tx;	// the fake radio refuses or ends the transmission (TOT, receive only)
void radio_req_ptt(bool down) { if (down) { ptt_downs++; } else { ptt_ups++; } keyed = down; view.state = (down && !radio_ends_tx) ? RS_TX : RS_IDLE; }
void radio_req_ptt_host(bool down) { if (down) { host_downs++; } keyed = down; view.state = (down && !radio_ends_tx) ? RS_TX : RS_IDLE; }
static bool host_audio;		// ambeVoiceHostAudio
static uint16_t quiet_port;	// ipGatewayQuiet
void ambeVoiceHostAudio(bool on) { host_audio = on; }
void ipGatewayQuiet(uint16_t port) { quiet_port = port; }
#define QUIET_PORT	(USRP_ADPCM ? USRP_PORT : 0)	// over USB the gateway stays open while the host transmits

// ---- helpers ----

static const hal_audio_t *radio_audio;

static void reset(void)
{
	audio_mux_reset();
	memset(&hw, 0, sizeof hw);
	memset(&view, 0, sizeof view);
	view.ch.mode = RADIO_MODE_FM;
	view.state = RS_IDLE;
	nsent = 0;
	send_busy = false;
	send_cost_ms = 0;
	sends = 0;
	ptt_downs = ptt_ups = host_downs = 0;
	keyed = false;
	radio_ends_tx = false;
	prim_blocks = 0;
	radio_audio = audio_mux_wrap(&fake_audio);
}

// One 20 ms block of time: the radio task's service, the stream's block, the host task's poll (every 5 ms)
static void tick(void)
{
	for (int i = 0; i < 4; i++) {
		now += 5;
		audio_mux_service(now);
		usrp_net_poll(now, true);
	}
	block();
}

static void peer_frame(uint32_t ip, bool keyup, uint32_t seq, int16_t level)
{
	static uint8_t buf[USRP_MAX_LEN];
	static int16_t pcm[USRP_FRAME_SAMPLES];
	for (int i = 0; i < USRP_FRAME_SAMPLES; i++) {
		pcm[i] = level;
	}
	usrp_header_t h = { .seq = seq, .keyup = keyup, .type = USRP_TYPE_VOICE };
	size_t n = usrp_pack(buf, sizeof buf, &h, pcm);
	bound(false, ip, 32001, 0x0A000001u, USRP_PORT, buf, (int)n);
}

// ---- tests ----

static void test_mux_passthrough(void)
{
	reset();
	// The radio's own user alone: start / stop reach the board as before, its callback runs
	CHECK(radio_audio != NULL && radio_audio != &fake_audio);
	CHECK(radio_audio->speaker_lead_ms == 60);	// the board's amplifier lead-in reaches the beep player
	CHECK(radio_audio->start(prim, NULL) && hw.starts == 1 && hw.streaming);
	block();
	CHECK(prim_blocks == 1 && spk[0] == 7);
	radio_audio->stop();
	CHECK(hw.stops == 1 && !hw.streaming);
	audio_mux_service(now);
	CHECK(hw.starts == 1);		// nothing for the host side

	// A host session keeps the stream running across the user's stop, and hands the receiver's audio over
	audio_mux_host_rx(AUDIO_MUX_RX_INPUT);
	audio_mux_service(now);
	CHECK(hw.starts == 2 && hw.streaming);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = (int16_t)(100 + i);
	}
	block();
	CHECK(audio_mux_host_avail() == AUDIO_BLOCK_SAMPLES);
	int16_t got[AUDIO_BLOCK_SAMPLES];
	CHECK(audio_mux_host_read(got, AUDIO_BLOCK_SAMPLES) == AUDIO_BLOCK_SAMPLES && got[0] == 100 && got[159] == 259);
	CHECK(spk[0] == 0);		// nobody plays: silence out
	// A user starting now takes the callback without restarting the stream; its stop leaves it running
	CHECK(radio_audio->start(prim, NULL) && hw.starts == 2);
	block();
	CHECK(prim_blocks == 2 && spk[0] == 7);
	audio_mux_host_read(got, AUDIO_BLOCK_SAMPLES);
	radio_audio->stop();
	CHECK(hw.streaming && hw.stops == 1);
	// DMR: the host hears the decoded voice (the speaker side)
	audio_mux_host_rx(AUDIO_MUX_RX_OUTPUT);
	radio_audio->start(prim, NULL);
	block();
	audio_mux_host_read(got, AUDIO_BLOCK_SAMPLES);
	CHECK(got[0] == 7);
	// A mode with no receive audio on the stream: silence, a block for a block
	audio_mux_host_rx(AUDIO_MUX_RX_SILENT);
	block();
	memset(got, 0x55, sizeof got);
	CHECK(audio_mux_host_read(got, AUDIO_BLOCK_SAMPLES) == AUDIO_BLOCK_SAMPLES);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		CHECK(got[i] == 0);
	}
	radio_audio->stop();
	// Session over: the radio task stops the stream
	audio_mux_host_rx(AUDIO_MUX_RX_OFF);
	audio_mux_service(now);
	CHECK(!hw.streaming && hw.stops == 2);

	// A stream that won't start is retried once a second, not every poll
	hw.fail = true;
	audio_mux_host_rx(AUDIO_MUX_RX_INPUT);
	int s0 = hw.starts;
	audio_mux_service(now);
	audio_mux_service(now + 10);
	CHECK(hw.starts == s0 + 1);
	audio_mux_service(now + AUDIO_MUX_RETRY_MS);
	CHECK(hw.starts == s0 + 2);
	hw.fail = false;
	audio_mux_host_rx(AUDIO_MUX_RX_OFF);

	// The receive ring overflows by dropping the newest, never moving the reader
	reset();
	audio_mux_host_rx(AUDIO_MUX_RX_INPUT);
	audio_mux_service(now);
	for (int i = 0; i < 10; i++) {
		block();
	}
	audio_mux_stats_t st;
	audio_mux_stats(&st);
	CHECK(audio_mux_host_avail() == AUDIO_MUX_RX_CAP && st.rx_overflow == 10u * AUDIO_BLOCK_SAMPLES - AUDIO_MUX_RX_CAP);
}

static void test_mux_dmr_tx(void)
{
	reset();
	int16_t host[AUDIO_BLOCK_SAMPLES];
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		host[i] = 1234;
		mic[i] = -5;
	}
	radio_audio->start(prim, NULL);
	audio_mux_host_tx(true, true);
	// Not primed (60 ms): the encoder gets silence, never the microphone
	audio_mux_host_push(host, AUDIO_BLOCK_SAMPLES);
	block();
	CHECK(prim_mic[0] == 0);
	for (int i = 0; i < 3; i++) {
		audio_mux_host_push(host, AUDIO_BLOCK_SAMPLES);
	}
	block();
	CHECK(prim_mic[0] == 1234 && prim_mic[159] == 1234);
	// Host done: the microphone again
	audio_mux_host_tx(false, false);
	block();
	CHECK(prim_mic[0] == -5);
	audio_mux_stats_t st;
	audio_mux_stats(&st);
	CHECK(st.tx_blocks == 2 && st.tx_pushes == 4);
	radio_audio->stop();

	// FM: the board pulls in its own pieces; the push never overruns the jitter buffer
	audio_mux_host_tx(true, false);
	for (int i = 0; i < 20; i++) {
		audio_mux_host_push(host, AUDIO_BLOCK_SAMPLES);
	}
	CHECK(audio_mux_host_tx_fill() == PCM_SLIP_CAP);
	int16_t out[40];
	audio_mux_fm_pull(out, 40);
	CHECK(out[0] == 1234);
	CHECK(audio_mux_host_tx_fill() == PCM_SLIP_CAP - 41);	// far above the target: one sample slipped
}

// The web control's receive audio (webctl.c): handed every frame the reader takes, with the squelch state
static int wc_frames, wc_open;
static int16_t wc_first;
void webctl_audio(const int16_t *pcm, uint32_t n, bool open)
{
	CHECK(n == USRP_FRAME_SAMPLES);
	wc_frames++;
	wc_open += open;
	wc_first = pcm[0];
}

static void test_usrp_rx(void)
{
	reset();
	usrp_net_start();
	CHECK(bound_port == USRP_PORT && bound != NULL);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = 321;
	}
	// The link up: the stream runs for the host, but nothing is sent while the squelch is closed
	for (int i = 0; i < 5; i++) {
		tick();
	}
	CHECK(hw.streaming && nsent == 0);
	CHECK(wc_frames >= 4 && wc_open == 0);
	wc_frames = 0;
	// Squelch open: one frame per block to the host's address (no peer yet), from 34001 to 32001, keyup set
	view.state = RS_RX;
	for (int i = 0; i < 5; i++) {
		tick();
	}
	CHECK(nsent >= 4 && nsent <= 5);
	CHECK(wc_open == nsent && wc_frames == nsent && wc_first == 321);	// the same frames go to the web page
	CHECK(sent[0].ip == 0x0A000002u && sent[0].sport == USRP_PORT && sent[0].dport == USRP_PEER_PORT);
	usrp_header_t h;
	int16_t pcm[USRP_FRAME_SAMPLES];
	size_t ns;
	CHECK(usrp_parse(sent[1].data, (size_t)sent[1].len, &h, pcm, &ns) == USRP_PARSE_OK);
#if USRP_ADPCM
	// ADPCM by default; the coder starts from rest, so the frame's end, not its start, holds the level
	CHECK(h.keyup && h.type == USRP_TYPE_VOICE_ADPCM && sent[1].len == USRP_ADPCM_LEN && ns == USRP_FRAME_SAMPLES);
	CHECK(abs(pcm[USRP_FRAME_SAMPLES - 1] - 321) <= 16);
#else
	CHECK(h.keyup && h.type == USRP_TYPE_VOICE && ns == USRP_FRAME_SAMPLES && pcm[0] == 321);
#endif
	usrp_parse(sent[0].data, (size_t)sent[0].len, &h, pcm, &ns);
	uint32_t seq0 = h.seq;
	usrp_parse(sent[1].data, (size_t)sent[1].len, &h, pcm, &ns);
	CHECK(h.seq == seq0 + 1);
	// Squelch closed: one keyup 0 frame of silence, then nothing
	int n0 = nsent;
	view.state = RS_IDLE;
	for (int i = 0; i < 5; i++) {
		tick();
	}
	CHECK(nsent == n0 + 1);
	usrp_parse(sent[n0].data, (size_t)sent[n0].len, &h, pcm, &ns);
	CHECK(!h.keyup && pcm[0] == 0);
	// A peer that sends us anything valid gets the audio from then on
	peer_frame(0x0A000063u, false, 1, 0);
	view.state = RS_RX;
	tick();
	tick();
	CHECK(nsent > n0 + 1 && sent[nsent - 1].ip == 0x0A000063u);
	// ... until it has been silent for a minute
	now += USRP_PEER_IDLE_MS;
	tick();
	tick();
	CHECK(sent[nsent - 1].ip == 0x0A000002u);
	// A board whose stream doesn't carry FM receive audio: the squelch as keyup, but silence, never the microphone
	tap.caps = AUDIO_TAP_DMR;
	tick();
	tick();
	usrp_parse(sent[nsent - 1].data, (size_t)sent[nsent - 1].len, &h, pcm, &ns);
#if USRP_ADPCM
	CHECK(h.keyup && abs(pcm[USRP_FRAME_SAMPLES - 1]) <= 8);	// the coder settles from the voice before it
#else
	CHECK(h.keyup && pcm[0] == 0);
#endif
	tap.caps = AUDIO_TAP_FM_RX | AUDIO_TAP_FM_TX | AUDIO_TAP_DMR;
	// Hotspot mode: no audio to the host
	view.hotspot = true;
	n0 = nsent;
	tick();
	tick();
	CHECK(nsent <= n0 + 1);		// at most the closing keyup 0 frame
	// The link down: the stream is let go
	view.hotspot = false;
	usrp_net_poll(now, false);
	audio_mux_service(now);
	CHECK(!hw.streaming);
}

static bool view_has(const char *line)
{
	static char buf[1500];
	dl_text_t t;
	dl_text_init(&t, buf, sizeof buf);
	usrp_net_view(&t);
	buf[t.len] = '\0';
	return strstr(buf, line) != NULL;
}

// A link that sends slower than real time: one poll must return, not chase the audio, and the rest waits for the next
static void test_usrp_rx_slow_link(void)
{
	reset();
	usrp_net_start();
	for (int i = 0; i < 3; i++) {
		tick();
	}
	view.state = RS_RX;
	send_cost_ms = 31;
	// A backlog of ten blocks, then one poll
	for (int i = 0; i < 10; i++) {
		block();
	}
	now += 5;
	usrp_net_poll(now, true);
	CHECK(sends >= 1 && sends <= 2);
	CHECK(audio_mux_host_avail() >= USRP_FRAME_SAMPLES);	// the backlog kept for the next poll, not dropped
	CHECK(view_has("usrp.send_busy=0\n"));
	// The next polls come back at once and the state is refreshed: the squelch closing is seen
	send_cost_ms = 0;
	view.state = RS_IDLE;
	for (int i = 0; i < 4; i++) {
		tick();
	}
	CHECK(sends <= 4);
}

// The radio ends or refuses the transmission itself (TOT, receive only): after USRP_TX_LOST_MS the session unkeys, so
// the host-transmit holds lift, and the peer's stream stays locked out until its keyup 0
static void test_usrp_tx_lost(void)
{
	reset();
	usrp_net_start();
	radio_ends_tx = true;
	uint32_t seq = 500;
	for (int i = 0; i < 5; i++) {
		peer_frame(0x0A000063u, true, seq++, 2000);
		tick();
	}
	CHECK(host_downs == 1 && quiet_port == QUIET_PORT && audio_mux_host_transmits());
	for (int i = 0; i < 4700 / 20; i++) {	// still within 5 s of the key
		peer_frame(0x0A000063u, true, seq++, 2000);
		tick();
	}
	CHECK(audio_mux_host_transmits());
	for (int i = 0; i < 25; i++) {
		peer_frame(0x0A000063u, true, seq++, 2000);
		tick();
	}
	CHECK(!audio_mux_host_transmits() && quiet_port == 0 && !host_audio && ptt_ups == 1 && host_downs == 1);
	// keyup 0, then a new keyup keys again
	radio_ends_tx = false;
	peer_frame(0x0A000063u, false, seq++, 0);
	tick();
	for (int i = 0; i < 5; i++) {
		peer_frame(0x0A000063u, true, seq++, 2000);
		tick();
	}
	CHECK(host_downs == 2 && audio_mux_host_transmits());
	peer_frame(0x0A000063u, false, seq++, 0);
	tick();
}

// Only DMR and FM take the host's audio: in the other modes a key would send the microphone, so it is refused
static void test_usrp_tx_digital(void)
{
	static const radio_mode_t modes[] = { RADIO_MODE_P25, RADIO_MODE_NXDN, RADIO_MODE_YSF };
	for (unsigned m = 0; m < sizeof modes / sizeof modes[0]; m++) {
		reset();
		usrp_net_start();
		view.ch.mode = modes[m];
		now += 1000;	// past the view's refresh
		tick();
		uint32_t seq = 100;
		for (int i = 0; i < 5; i++) {
			peer_frame(0x0A000063u, true, seq++, 2000);
			tick();
		}
		CHECK(host_downs == 0 && !keyed && !audio_mux_host_transmits());
	}
}

static void test_usrp_tx(void)
{
	reset();
	usrp_net_start();
	tick();
	// Keyup frames key the radio with the host's audio, which reaches the FM path once primed
	uint32_t seq = 100;
	for (int i = 0; i < 5; i++) {
		peer_frame(0x0A000063u, true, seq++, 2000);
		tick();
	}
	CHECK(host_downs == 1 && keyed);
	// The host's audio and the quiet link with the key (usrp-adpcm.md 8)
	CHECK(quiet_port == QUIET_PORT && audio_mux_host_transmits());
	CHECK(audio_mux_host_tx_fill() >= AUDIO_MUX_TX_TARGET);
	int16_t out[40];
	audio_mux_fm_pull(out, 40);
	CHECK(out[0] == 2000 && out[39] == 2000);
	// While we transmit, the squelch isn't reported (our own receiver is off anyway)
	view.state = RS_RX;
	int n0 = nsent;
	tick();
	CHECK(nsent == n0);
	view.state = RS_IDLE;
	// Keyup 0: unkey
	peer_frame(0x0A000063u, false, seq++, 0);
	CHECK(!keyed && ptt_ups == 1);
	CHECK(quiet_port == 0 && !host_audio && !audio_mux_host_transmits());
	// The peer goes silent while keyed: the watchdog unkeys within USRP_KEYUP_TIMEOUT_MS
	peer_frame(0x0A000063u, true, seq++, 1000);
	CHECK(keyed && host_downs == 2);
	for (uint32_t t = 0; t < USRP_KEYUP_TIMEOUT_MS + 40u; t += 20) {
		tick();
	}
	CHECK(!keyed && ptt_ups == 2);
	// The link going down unkeys too
	peer_frame(0x0A000063u, true, seq++, 1000);
	CHECK(keyed);
	usrp_net_poll(now, false);
	CHECK(!keyed && ptt_ups == 3);

	// The peer still sends keyup: no new key-up from those (a transmission only starts on a keyup edge)
	peer_frame(0x0A000063u, true, seq++, 1000);
	CHECK(!keyed);
	peer_frame(0x0A000063u, false, seq++, 0);

	// Refused: hotspot mode, and FM on a board that can't take MCU audio; DMR always works
	tick();
	view.hotspot = true;
	tick();
	peer_frame(0x0A000063u, true, seq++, 1000);
	CHECK(!keyed);
	view.hotspot = false;
	peer_frame(0x0A000063u, false, seq++, 0);
	tick();
	tap.caps = AUDIO_TAP_DMR;
	peer_frame(0x0A000063u, true, seq++, 1000);
	CHECK(!keyed);
	peer_frame(0x0A000063u, false, seq++, 0);
	view.ch.mode = RADIO_MODE_DMR;
	tick();
	peer_frame(0x0A000063u, true, seq++, 1000);
	CHECK(keyed);
	peer_frame(0x0A000063u, false, seq++, 0);
	tap.caps = AUDIO_TAP_FM_RX | AUDIO_TAP_FM_TX | AUDIO_TAP_DMR;

	// Garbage counts as bad and doesn't change the peer
	static const uint8_t junk[8] = "NOTUSRP";
	bound(false, 0x0A0000AAu, 1, 0, USRP_PORT, junk, sizeof junk);
	char buf[1500];
	dl_text_t t;
	dl_text_init(&t, buf, sizeof buf);
	usrp_net_view(&t);
	buf[t.len] = '\0';
	CHECK(strstr(buf, "usrp.peer=10.0.0.99\n") != NULL && strstr(buf, "usrp.bad=1\n") != NULL);
	CHECK(strstr(buf, "usrp.refused=2\n") != NULL);
	CHECK(strstr(buf, "usrp.fm_rx_audio=1\n") != NULL);
	tap.caps = AUDIO_TAP_DMR;
	CHECK(view_has("usrp.fm_rx_audio=0\n"));	// FM frames are silence: the HIL tests don't look for audio in them
	tap.caps = AUDIO_TAP_FM_RX | AUDIO_TAP_FM_TX | AUDIO_TAP_DMR;
	if (failures) {
		printf("%s", buf);
	}
}

// A board whose radio has no PCM stream (board.audio NULL) and a host-only one (board.host_audio): FM receive audio as
// its input, silence in DMR, and no DMR transmit (its voice never reaches the stream)
static void test_host_only(void)
{
	reset();
	audio_mux_reset();		// no radio user wrapped the board's stream
	CHECK(audio_mux_wrap(NULL) == NULL && !audio_mux_host_only_on());
	audio_mux_host_only(&fake_audio);
	CHECK(audio_mux_host_only_on());
	audio_mux_host_only(NULL);	// later calls change nothing
	CHECK(audio_mux_host_only_on());
	usrp_net_start();
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = 555;
	}
	view.state = RS_RX;
	nsent = 0;
	for (int i = 0; i < 4; i++) {
		tick();
	}
	CHECK(hw.streaming && nsent >= 3);
	usrp_header_t h;
	int16_t pcm[USRP_FRAME_SAMPLES];
	size_t ns;
	usrp_parse(sent[nsent - 1].data, (size_t)sent[nsent - 1].len, &h, pcm, &ns);
	CHECK(h.keyup && pcm[0] == 555);		// FM: the stream's input
	view.ch.mode = RADIO_MODE_DMR;
	tick();
	tick();
	usrp_parse(sent[nsent - 1].data, (size_t)sent[nsent - 1].len, &h, pcm, &ns);
	CHECK(h.keyup && pcm[0] == 0);			// DMR: silence, never the FM tap
	uint32_t seq = 500;
	peer_frame(0x0A000063u, true, seq++, 1000);
	CHECK(!keyed);					// no DMR transmit
	peer_frame(0x0A000063u, false, seq++, 0);
	view.ch.mode = RADIO_MODE_FM;
	view.state = RS_IDLE;
	tick();
	peer_frame(0x0A000063u, true, seq++, 1000);
	CHECK(keyed);					// FM transmit through fm_tx_inject
	peer_frame(0x0A000063u, false, seq++, 0);
	view.state = RS_IDLE;
	usrp_net_poll(now, false);
	audio_mux_service(now);
	CHECK(!hw.streaming);
	audio_mux_reset();
	CHECK(!audio_mux_host_only_on());
}

#if CONFIG_APRS_RX
// Up to n of the APRS ring's samples into out, as the radio task takes them (peek, then consume)
static uint32_t aprs_take(int16_t *out, uint32_t n)
{
	uint32_t got = 0;
	const int16_t *pcm;
	uint32_t k;
	while (got < n && (k = audio_mux_aprs_peek(&pcm)) != 0) {
		if (k > n - got) {
			k = n - got;
		}
		memcpy(out + got, pcm, k * sizeof *pcm);
		audio_mux_aprs_consume(k);
		got += k;
	}
	return got;
}

// APRS's own receive ring: the stream's input while it asks, independent of a host session, the stream kept running
// for it alone; a late reader loses whole blocks
static void test_mux_aprs(void)
{
	reset();
	audio_mux_aprs_rx(true);
	audio_mux_service(now);
	CHECK(hw.starts == 1 && hw.streaming);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = (int16_t)(300 + i);
	}
	block();
	int16_t got[AUDIO_MUX_APRS_CAP];
	CHECK(aprs_take(got, 50) == 50 && got[0] == 300 && got[49] == 349);
	CHECK(aprs_take(got, AUDIO_MUX_APRS_CAP) == AUDIO_BLOCK_SAMPLES - 50 && got[0] == 350);
	CHECK(audio_mux_host_avail() == 0);	// the host's ring isn't filled for APRS
	// A host session too: both get the block
	audio_mux_host_rx(AUDIO_MUX_RX_INPUT);
	block();
	CHECK(audio_mux_host_avail() == AUDIO_BLOCK_SAMPLES && aprs_take(got, 1) == 1);
	audio_mux_host_rx(AUDIO_MUX_RX_OFF);
	audio_mux_service(now);
	CHECK(hw.streaming);			// APRS still wants it
	// A radio user's stop leaves it running too
	CHECK(radio_audio->start(prim, NULL));
	radio_audio->stop();
	CHECK(hw.streaming);
	// Full: whole blocks dropped (1024 samples hold 6 blocks)
	aprs_take(got, AUDIO_MUX_APRS_CAP);
	for (int i = 0; i < 10; i++) {
		block();
	}
	CHECK(aprs_take(got, AUDIO_MUX_APRS_CAP) == 6u * AUDIO_BLOCK_SAMPLES);
	// Read in place across the ring's wrap: every sample once, in order (1024 is no multiple of a block)
	int16_t next = 0;
	bool ordered = true;
	for (int b = 0; b < 40; b++) {
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			mic[i] = (int16_t)(b * AUDIO_BLOCK_SAMPLES + i);
		}
		block();
		uint32_t k = aprs_take(got, AUDIO_MUX_APRS_CAP);
		for (uint32_t i = 0; i < k; i++) {
			ordered = ordered && got[i] == next++;
		}
	}
	CHECK(ordered && next == 40 * AUDIO_BLOCK_SAMPLES);
	// Off: the stream stops, and on again nothing stale is read
	block();
	audio_mux_aprs_rx(false);
	audio_mux_service(now);
	CHECK(!hw.streaming);
	audio_mux_aprs_rx(true);
	CHECK(aprs_take(got, AUDIO_MUX_APRS_CAP) == 0);
	audio_mux_aprs_rx(false);
}
#endif

// A board whose FM receive input holds a resource (hal_audio_tap_t.fm_rx_input): on only while the radio receives FM
// and a session takes the input, off when either ends; a refusal is retried after AUDIO_MUX_RETRY_MS, not every poll
static int fm_in_ons, fm_in_offs;
static bool fm_in_refuse;
static bool fm_in(bool on)
{
	if (!on) {
		fm_in_offs++;
		return true;
	}
	fm_in_ons++;
	return !fm_in_refuse;
}

static void test_mux_fm_rx_input(void)
{
	reset();
	tap.fm_rx_input = fm_in;
	fm_in_ons = fm_in_offs = 0;
	audio_mux_stats_t st;
	audio_mux_fm_rx(true, now);
	CHECK(fm_in_ons == 0);			// no session: nothing to feed
	audio_mux_host_rx(AUDIO_MUX_RX_INPUT);
	audio_mux_service(now);
	audio_mux_fm_rx(true, now);
	audio_mux_stats(&st);
	CHECK(fm_in_ons == 1 && st.fm_in);
	audio_mux_fm_rx(true, now + 20);
	CHECK(fm_in_ons == 1);			// once, not every poll
	audio_mux_fm_rx(false, now + 40);	// the radio left FM receive (transmits, tuned to DMR)
	audio_mux_stats(&st);
	CHECK(fm_in_offs == 1 && !st.fm_in);

	fm_in_refuse = true;
	audio_mux_fm_rx(true, now + 60);
	audio_mux_fm_rx(true, now + 70);
	audio_mux_stats(&st);
	CHECK(fm_in_ons == 2 && !st.fm_in && st.fm_in_fails == 1);
	fm_in_refuse = false;
	audio_mux_fm_rx(true, now + 60 + AUDIO_MUX_RETRY_MS);
	audio_mux_stats(&st);
	CHECK(fm_in_ons == 3 && st.fm_in);

	// The session takes the output now (DMR): the input goes off though the radio still receives FM
	audio_mux_host_rx(AUDIO_MUX_RX_OUTPUT);
	audio_mux_fm_rx(true, now + 2000);
	audio_mux_stats(&st);
	CHECK(fm_in_offs == 2 && !st.fm_in);
	audio_mux_host_rx(AUDIO_MUX_RX_OFF);
	audio_mux_service(now + 2000);
	tap.fm_rx_input = NULL;
}

#if CONFIG_USRP_SERIAL
// ---- the serial port (usrp_serial.c): the host link's TNC slot, a fake KISS TNC in it before, and the port's writes

static const hostlink_tnc_t *tnc_slot;	// what usrp_serial_start registered
static const hostlink_tnc_t *tnc_before;	// what it found there (the fake KISS TNC, or none)
static uint8_t ser_out[4096];		// bytes written to the host
static size_t ser_len;
static size_t ser_room = SIZE_MAX;	// what the port takes before it is full (a short write)

static bool net_mode;			// hostlink_network_mode(): the port is PPP's or the network's, UDP serial runs
bool hostlink_network_mode(void) { return net_mode; }
void hostlink_set_tnc(const hostlink_tnc_t *t) { tnc_slot = t; }
const hostlink_tnc_t *hostlink_tnc(void) { return tnc_before; }
size_t hostlink_write(const uint8_t *buf, size_t len)
{
	size_t n = len < ser_room ? len : ser_room;
	ser_room -= n;
	if (ser_len + n <= sizeof ser_out) {
		memcpy(&ser_out[ser_len], buf, n);
		ser_len += n;
	}
	return n;
}

// The fake KISS TNC: counts the bytes passed on to it, has a packet for the host when kiss_pending
static bool kiss_enabled = true;
static bool kiss_nmea_only;		// APRS without KISS over AFSK: the TNC claims '$' only
static bool kiss_mid;			// the TNC says it is inside a frame (a KISS frame cut off: until its next FEND)
static size_t kiss_bytes;
static bool kiss_pending;
static bool k_claims(uint8_t b) { return kiss_enabled && ((b == 0xC0 && !kiss_nmea_only) || b == '$'); }
static void k_feed(const uint8_t *buf, size_t len, uint32_t now_ms) { (void)buf; (void)now_ms; kiss_bytes += len; }
static bool k_in_frame(void) { return kiss_mid; }
static size_t k_output(uint8_t *buf, size_t max)
{
	if (!kiss_pending || max < 3) {
		return 0;
	}
	kiss_pending = false;
	buf[0] = 0xC0;
	buf[1] = 0x00;
	buf[2] = 0xC0;
	return 3;
}
static const hostlink_tnc_t fake_kiss = { k_claims, k_feed, k_in_frame, k_output };

// Decodes what the radio wrote: the datagrams' count; the last one in last[] (*last_len)
static uint8_t last[USRP_MAX_LEN];
static size_t last_len;
static int ser_frames(void)
{
	uint8_t b[USRP_MAX_LEN];
	slip_dec_t d;
	int n = 0;
	last_len = 0;
	slip_dec_init(&d, b, sizeof b);
	for (size_t i = 0; i < ser_len; i++) {
		size_t k = slip_dec_byte(&d, ser_out[i]);
		if (k != 0) {
			memcpy(last, b, k);
			last_len = k;
			n++;
		}
	}
	return n;
}

// The SLIP frame of a datagram, as a host sends it
static uint8_t host_buf[2 * USRP_MAX_LEN + 2];
static size_t host_len;
static size_t host_put(const uint8_t *buf, size_t len)
{
	memcpy(&host_buf[host_len], buf, len);
	host_len += len;
	return len;
}
static size_t host_frame(const uint8_t *d, size_t n)
{
	host_len = 0;
	slip_send(d, n, host_put);
	return host_len;
}

// A host datagram with ADPCM voice at a level, SLIP framed, fed to the TNC slot whole
static void ser_peer(bool keyup, uint32_t seq, int16_t level)
{
	static uint8_t buf[USRP_MAX_LEN];
	static int16_t pcm[USRP_FRAME_SAMPLES];
	for (int i = 0; i < USRP_FRAME_SAMPLES; i++) {
		pcm[i] = level;
	}
	usrp_header_t h = { .seq = seq, .keyup = keyup, .type = USRP_TYPE_VOICE_ADPCM };
	size_t n = usrp_pack(buf, sizeof buf, &h, pcm);
	size_t f = host_frame(buf, n);
	tnc_slot->feed(host_buf, f, now);
}

static void ser_tick(bool up)
{
	for (int i = 0; i < 4; i++) {
		now += 5;
		audio_mux_service(now);
		usrp_serial_poll(now, up);
	}
	block();
}

static void ser_start(const hostlink_tnc_t *before)
{
	usrp_serial_reset();
	tnc_before = before;
	tnc_slot = NULL;
	usrp_serial_start();
	ser_len = 0;
	ser_room = SIZE_MAX;
	kiss_bytes = 0;
	kiss_pending = false;
	kiss_enabled = true;
	kiss_nmea_only = false;
	kiss_mid = false;
	net_mode = false;
}

static bool serving(void)
{
	usrp_serial_stats_t ss;
	usrp_serial_stats(&ss);
	return ss.host;
}

static void test_usrp_serial(void)
{
	reset();
	usrp_net_start();
	ser_start(&fake_kiss);
	usrp_serial_stats_t ss;
	// One owner of 0xC0: the TNC slot holds usrp_serial, which claims what KISS claims, and 0xC0 with KISS off too
	CHECK(tnc_slot == usrp_serial_tnc());
	CHECK(tnc_slot->claims(0xC0) && tnc_slot->claims('$') && !tnc_slot->claims('A') && !tnc_slot->claims(0xA5));
	kiss_enabled = false;
	CHECK(tnc_slot->claims(0xC0) && !tnc_slot->claims('$'));
	kiss_enabled = true;

	// A KISS client: its frames reach KISS whole and nothing here; its packets go out; nothing keys
	static const uint8_t kiss_data[] = { 0xC0, 0x00, 0x82, 0xA0, 0x40, 0x40, 0xDB, 0xDC, 0x03, 0xF0, 0xC0 };
	tnc_slot->feed(kiss_data, sizeof kiss_data, now);
	CHECK(kiss_bytes == sizeof kiss_data && !keyed && !serving());
	kiss_pending = true;
	uint8_t ob[8];
	CHECK(tnc_slot->output(ob, sizeof ob) == 3 && ob[0] == 0xC0);
	// A KISS frame longer than any datagram, a KISS frame with a bad escape: KISS's, not counted as bad here
	uint8_t long_kiss[300];
	memset(long_kiss, 0x41, sizeof long_kiss);
	long_kiss[0] = 0xC0;
	long_kiss[1] = 0x00;
	long_kiss[sizeof long_kiss - 1] = 0xC0;
	tnc_slot->feed(long_kiss, sizeof long_kiss, now);
	static const uint8_t kiss_esc[] = { 0xC0, 0x00, 0xDB, 0x01, 0xC0 };
	tnc_slot->feed(kiss_esc, sizeof kiss_esc, now);
	usrp_serial_stats(&ss);
	CHECK(ss.other == 3 && ss.bad == 0 && ss.frames == 0 && !keyed);

	// Noise: a frame that starts "USRP" but isn't a datagram (a short header) neither keys nor starts serving a host
	static const uint8_t noise[] = { 0xC0, 'U', 'S', 'R', 'P', 0x00, 0x00, 0x00, 0x01, 0xC0 };
	tnc_slot->feed(noise, sizeof noise, now);
	usrp_serial_stats(&ss);
	CHECK(ss.frames == 1 && !ss.host && ss.starts == 0 && !keyed);

	// A USRP host's first valid datagram (keyup 0): the port serves it; KISS still gets the bytes, its output waits
	size_t kb = kiss_bytes;
	ser_peer(false, 1, 0);
	usrp_serial_stats(&ss);
	CHECK(ss.host && ss.starts == 1 && !keyed && kiss_bytes == kb + host_len);
	kiss_pending = true;
	CHECK(tnc_slot->output(ob, sizeof ob) == 0);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = 321;
	}
	// Squelch open: ADPCM datagrams in SLIP frames on the port, none over UDP
	view.state = RS_RX;
	for (int i = 0; i < 5; i++) {
		ser_peer(false, 10u + (uint32_t)i, 0);	// a host's PINGs or keyup 0 voice keep it served
		ser_tick(true);
	}
	int f = ser_frames();
	CHECK(f >= 4 && f <= 5 && nsent == 0);
	usrp_header_t h;
	int16_t pcm[USRP_FRAME_SAMPLES];
	size_t ns;
	CHECK(usrp_parse(last, last_len, &h, pcm, &ns) == USRP_PARSE_OK);
	CHECK(h.keyup && h.type == USRP_TYPE_VOICE_ADPCM && last_len == USRP_ADPCM_LEN && ns == USRP_FRAME_SAMPLES);
	CHECK(abs(pcm[USRP_FRAME_SAMPLES - 1] - 321) <= 16);

	// The host keys: the radio transmits, and the port goes quiet but for the one keyup 0 frame
	uint32_t seq = 100;
	for (int i = 0; i < 5; i++) {
		ser_peer(true, seq++, 2000);
		ser_tick(true);
	}
	CHECK(host_downs == 1 && keyed);
	CHECK(audio_mux_host_tx_fill() >= AUDIO_MUX_TX_TARGET);
	ser_len = 0;
	for (int i = 0; i < 3; i++) {
		ser_peer(true, seq++, 2000);
		ser_tick(true);
	}
	CHECK(ser_frames() <= 1);
	if (last_len != 0) {
		usrp_parse(last, last_len, &h, pcm, &ns);
		CHECK(!h.keyup);
	}
	// Keyup 0 unkeys
	ser_peer(false, seq++, 0);
	CHECK(!keyed && ptt_ups == 1);

	// A frame in two pieces: in_frame holds the bytes between them (a debug link frame waits), and it keys
	usrp_header_t hk = { .seq = seq++, .keyup = true, .type = USRP_TYPE_VOICE_ADPCM };
	uint8_t d[USRP_ADPCM_LEN];
	size_t dn = usrp_pack(d, sizeof d, &hk, NULL);
	size_t fl = host_frame(d, dn);
	tnc_slot->feed(host_buf, 40, now);
	CHECK(tnc_slot->in_frame() && !keyed);
	now += 5;
	tnc_slot->feed(host_buf + 40, fl - 40, now);
	CHECK(!tnc_slot->in_frame() && keyed);
	ser_peer(false, seq++, 0);
	CHECK(!keyed);

	// A frame cut off half way is dropped after USRP_SERIAL_GAP_MS, and the next one counts
	usrp_header_t hp = { .seq = seq++, .type = USRP_TYPE_PING };
	dn = usrp_pack(d, sizeof d, &hp, NULL);
	fl = host_frame(d, dn);
	tnc_slot->feed(host_buf, 10, now);
	CHECK(tnc_slot->in_frame());
	now += USRP_SERIAL_GAP_MS;
	CHECK(tnc_slot->in_frame());	// cut, its rest still the slot's (until an END or USRP_SERIAL_CUT_MS)
	usrp_serial_stats(&ss);
	uint32_t fr = ss.frames;
	tnc_slot->feed(host_buf, fl, now);
	usrp_serial_stats(&ss);
	CHECK(ss.cut == 1 && ss.frames == fr + 1);
	// A 16-bit PCM datagram (longer than the port takes) and a bad escape in a USRP frame: dropped, counted
	usrp_header_t hv = { .seq = seq++, .type = USRP_TYPE_VOICE };
	uint8_t big[USRP_VOICE_LEN];
	size_t bn = usrp_pack(big, sizeof big, &hv, NULL);
	fl = host_frame(big, bn);
	tnc_slot->feed(host_buf, fl, now);
	static const uint8_t bad_esc[] = { SLIP_END, 'U', 'S', 'R', 'P', SLIP_ESC, 0x01, SLIP_END };
	tnc_slot->feed(bad_esc, sizeof bad_esc, now);
	usrp_serial_stats(&ss);
	CHECK(ss.bad == 2);

	// The host goes quiet: serving ends USRP_SERIAL_IDLE_MS after its last valid datagram; KISS's output resumes
	view.state = RS_IDLE;
	uint32_t t0 = now;
	while (serving() && now - t0 < 3000u) {
		ser_tick(true);
	}
	CHECK(!serving() && now - t0 >= USRP_SERIAL_IDLE_MS - 100u && now - t0 <= USRP_SERIAL_IDLE_MS + 20u);
	CHECK(tnc_slot->output(ob, sizeof ob) == 3);
	usrp_serial_stats(&ss);
	CHECK(ss.idle_ends == 1 && ss.starts == 1);
	// Not served, no receive audio goes out
	view.state = RS_RX;
	ser_len = 0;
	ser_tick(true);
	ser_tick(true);
	CHECK(ser_frames() == 0);
	view.state = RS_IDLE;

	// The port leaving the serial protocols (PPP) ends it and unkeys; a keyup datagram starts serving and keys at once
	ser_peer(true, seq++, 1000);
	CHECK(keyed && serving());
	ser_tick(false);
	CHECK(!keyed && !serving());

	// A port that takes part of a frame: counted, the frame not counted as sent
	ser_peer(false, seq++, 0);
	view.state = RS_RX;
	ser_room = 50;
	for (int i = 0; i < 3; i++) {
		ser_peer(false, seq++, 0);
		ser_tick(true);
	}
	ser_room = SIZE_MAX;
	usrp_serial_stats(&ss);
	CHECK(ss.short_writes >= 1);

	char buf[2000];
	dl_text_t t;
	dl_text_init(&t, buf, sizeof buf);
	usrp_net_view(&t);
	usrp_serial_view(&t);
	buf[t.len] = '\0';
	CHECK(strstr(buf, "usrp.serial=1\n") != NULL && strstr(buf, "usrp.serial_starts=3\n") != NULL);
	CHECK(strstr(buf, "usrp.serial_cut=1\n") != NULL && strstr(buf, "usrp.serial_idle_ends=1\n") != NULL);
	CHECK(strstr(buf, "usrp.serial_other=3\n") != NULL && strstr(buf, "usrp.serial_bad=2\n") != NULL);
	if (failures) {
		printf("%s", buf);
	}
	ser_tick(false);
	view.state = RS_IDLE;

	// No KISS built (no TNC before): 0xC0 is claimed all the same, USRP works, and there's no output to pass on
	ser_start(NULL);
	CHECK(tnc_slot->claims(0xC0) && !tnc_slot->claims('$') && !tnc_slot->in_frame());
	ser_peer(true, seq++, 1000);
	CHECK(keyed && serving() && tnc_slot->output(ob, sizeof ob) == 0);
	ser_peer(false, seq++, 0);
	CHECK(!keyed);
	ser_tick(false);
	CHECK(!serving());
}

// When the host link leaves TNC mode (usrp_serial_poll's result), what reaches KISS and USRP from where, and the frame
// rule hostlink_tnc_takes gets (usrp_serial_in_frame)
static void test_usrp_serial_port(void)
{
	reset();
	usrp_net_start();
	uint32_t seq = 500;
	uint8_t ob[8];

	// KISS off: a stray 0xC0 frame took the port; once the line is quiet for a gap it goes back to idle (CPS, PPP)
	ser_start(&fake_kiss);
	kiss_enabled = false;
	static const uint8_t stray[] = { 0xC0, 0x41, 0x42, 0xC0 };
	tnc_slot->feed(stray, sizeof stray, now);
	CHECK(!usrp_serial_poll(now, true) && !usrp_serial_in_frame());
	now += USRP_SERIAL_GAP_MS;
	CHECK(usrp_serial_poll(now, true) && !usrp_serial_in_frame() && kiss_bytes == 0);
	// A frame that stops half way: the port stays the TNC's, and its rest, which may still come, is dropped (the frame
	// rule keeps it from the hotspot probe and CPS) until an END puts the line back in step
	ser_start(&fake_kiss);
	kiss_enabled = false;
	static const uint8_t head[] = { 0xC0, 'U', 'S', 'R', 'P', 0x00 };
	tnc_slot->feed(head, sizeof head, now);
	now += USRP_SERIAL_GAP_MS;
	CHECK(!usrp_serial_poll(now, true) && usrp_serial_in_frame());
	usrp_serial_stats_t cs;
	usrp_serial_stats(&cs);
	CHECK(cs.cut == 1);
	now += USRP_SERIAL_GAP_MS;
	CHECK(!usrp_serial_poll(now, true) && usrp_serial_in_frame());
	static const uint8_t tail[] = { 0xE0, 'W', 0x7E, 0x01, 0xC0 };
	tnc_slot->feed(tail, sizeof tail, now);
	CHECK(!usrp_serial_in_frame() && kiss_bytes == 0);
	usrp_serial_stats(&cs);
	CHECK(cs.frames == 0 && cs.cut == 1 && !serving());
	now += USRP_SERIAL_GAP_MS;
	CHECK(usrp_serial_poll(now, true));
	// ... also when the rest comes after a gap but before any poll has cut the frame: still held, then dropped
	tnc_slot->feed(head, sizeof head, now);
	now += USRP_SERIAL_GAP_MS + 5u;
	CHECK(usrp_serial_in_frame());
	tnc_slot->feed(tail, sizeof tail, now);
	usrp_serial_stats(&cs);
	CHECK(!usrp_serial_in_frame() && kiss_bytes == 0 && cs.frames == 0 && cs.cut == 2 && !serving());
	now += USRP_SERIAL_GAP_MS;
	CHECK(usrp_serial_poll(now, true));
	// ... and if its rest never comes, the port goes back to idle USRP_SERIAL_CUT_MS after the frame stopped
	tnc_slot->feed(head, sizeof head, now);
	now += USRP_SERIAL_GAP_MS;
	CHECK(!usrp_serial_poll(now, true));
	now += USRP_SERIAL_CUT_MS - 2u * USRP_SERIAL_GAP_MS;
	CHECK(!usrp_serial_poll(now, true) && usrp_serial_in_frame());
	now += USRP_SERIAL_GAP_MS;
	CHECK(usrp_serial_poll(now, true) && !usrp_serial_in_frame());
	// ... also when bytes without an END keep coming: the drop is bounded
	tnc_slot->feed(head, sizeof head, now);
	now += USRP_SERIAL_GAP_MS;
	for (uint32_t t = 0; t < USRP_SERIAL_CUT_MS; t += 20u) {
		tnc_slot->feed(&head[1], 1, now);
		now += 20u;
	}
	CHECK(!usrp_serial_in_frame());
	now += USRP_SERIAL_GAP_MS;
	CHECK(usrp_serial_poll(now, true));
	usrp_serial_stats(&cs);
	CHECK(cs.frames == 0);
	// ... and after a USRP host, as soon as serving ends and the line is quiet
	ser_peer(false, seq++, 0);
	CHECK(serving() && !usrp_serial_poll(now, true));
	now += USRP_SERIAL_GAP_MS;
	CHECK(serving() && !usrp_serial_poll(now, true));
	now += USRP_SERIAL_IDLE_MS;
	CHECK(usrp_serial_poll(now, true) && !serving());

	// KISS on: a KISS client's TNC mode lasts as before (no release), but a USRP host's ending releases it
	ser_start(&fake_kiss);
	static const uint8_t kiss_data[] = { 0xC0, 0x00, 0x41, 0xC0 };
	tnc_slot->feed(kiss_data, sizeof kiss_data, now);
	now += USRP_SERIAL_IDLE_MS;
	CHECK(!usrp_serial_poll(now, true));
	ser_peer(false, seq++, 0);
	now += USRP_SERIAL_IDLE_MS;
	CHECK(usrp_serial_poll(now, true) && !serving());
	// ... unless KISS is inside a frame then: its frame keeps the port
	ser_peer(false, seq++, 0);
	kiss_mid = true;
	now += USRP_SERIAL_IDLE_MS;
	CHECK(!usrp_serial_poll(now, true) && !serving());

	// A cut KISS frame: the slot's in_frame follows KISS (a side frame waits, as before), the frame rule doesn't, so
	// a 0xE0 after a gap still reaches the hotspot
	CHECK(tnc_slot->in_frame() && !usrp_serial_in_frame());
	kiss_mid = false;
	CHECK(!tnc_slot->in_frame());
	// ... and once KISS's frame is done, the ended host's release still comes (not the TNC's 30 s timeout)
	CHECK(usrp_serial_poll(now, true));
	CHECK(!usrp_serial_poll(now, true));	// once
	// A host ending while a cut frame's rest is dropped: released when the drop ends
	ser_peer(false, seq++, 0);
	now += USRP_SERIAL_IDLE_MS - 100u;
	tnc_slot->feed(head, sizeof head, now);
	now += USRP_SERIAL_GAP_MS;
	CHECK(serving() && !usrp_serial_poll(now, true));
	now += 100u;
	CHECK(!usrp_serial_poll(now, true) && !serving() && usrp_serial_in_frame());
	now += USRP_SERIAL_CUT_MS;
	CHECK(usrp_serial_poll(now, true));
	// A pending release is dropped when a new host starts: it is served, not released
	ser_peer(false, seq++, 0);
	kiss_mid = true;
	now += USRP_SERIAL_IDLE_MS;
	CHECK(!usrp_serial_poll(now, true) && !serving());
	kiss_mid = false;
	ser_peer(false, seq++, 0);
	CHECK(serving() && !usrp_serial_poll(now, true));
	now += USRP_SERIAL_IDLE_MS;
	CHECK(usrp_serial_poll(now, true) && !serving());

	// UDP serial (network mode, PPP up): the bytes reach KISS and never a USRP host
	ser_start(&fake_kiss);
	net_mode = true;
	ser_peer(true, seq++, 1000);
	usrp_serial_stats_t ss;
	usrp_serial_stats(&ss);
	CHECK(!keyed && !serving() && ss.frames == 0 && kiss_bytes == host_len);
	net_mode = false;

	// APRS without KISS over AFSK: the TNC claims '$' only; its NMEA lines still reach it, and USRP works beside it
	ser_start(&fake_kiss);
	kiss_nmea_only = true;
	CHECK(tnc_slot->claims('$') && tnc_slot->claims(0xC0));
	static const char nmea[] = "$GPRMC,1*00\r\n";
	tnc_slot->feed((const uint8_t *)nmea, sizeof nmea - 1u, now);
	CHECK(kiss_bytes == sizeof nmea - 1u);
	ser_peer(true, seq++, 1000);
	CHECK(keyed && serving() && tnc_slot->output(ob, sizeof ob) == 0);
	ser_peer(false, seq++, 0);
	ser_tick(false);
	CHECK(!keyed && !serving());
}
#endif

int main(void)
{
	test_mux_passthrough();
	test_mux_fm_rx_input();
	test_mux_dmr_tx();
	test_usrp_rx();
	test_usrp_rx_slow_link();
	test_usrp_tx();
	test_usrp_tx_lost();
	test_usrp_tx_digital();
	test_host_only();
#if CONFIG_USRP_SERIAL
	test_usrp_serial();
	test_usrp_serial_port();
#endif
#if CONFIG_APRS_RX
	test_mux_aprs();
#endif
	printf("# usrpNetTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures != 0;
}

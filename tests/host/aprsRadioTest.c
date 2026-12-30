// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS through the radio core (docs/spec/aprs.md 6, 7, 9): the engine (core/aprs/aprs.c) and radio_sm.c's APRS block
// in an FM-only build, against a fake board with an AFSK transmitter whose tones are decoded back to AX.25 frames.
// Defaults (nothing sent), the amateur and callsign rules, beacon triggers and the hard minimum, CSMA on a busy
// channel, PTT cutting a transmission short, return to the channel, KISS frames from the host, NMEA from the host,
// messages with retries and acks, the station list, the digipeater and the iGate rules.
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "radio/radio_sm.h"
#include "settings/settings.h"
#include "aprs/aprs.h"
#include "aprs/aprs_host.h"
#include "aprs/aprs_beacon.h"
#include "aprs/aprs_fmt.h"
#include "packet/ax25.h"
#include "packet/hdlc.h"
#include "packet/kiss.h"
#include "packet/afsk.h"
#include "packet/packet.h"
#include "packet/packet_tnc.h"
#include "radio/tx_limit.h"
#include "codeplug/codeplug_kv.h"	// the settings area fakes
#include "fuzz.h"
#include "ui/ui_svc_aprs.h"
#include "ui/ui_svc.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define CH_HZ		146520000u
#define CH2_HZ		146050000u
#define APRS_HZ		144390000u

// ---- fake board ----
static struct {
	uint32_t rx_hz;
	int tx_calls;
	uint32_t tx_hz;
	uint8_t tx_power;
	int tx_off_calls;
	bool keyed;
	uint16_t tone_hz;	// the TX tone in force (0 = the microphone)
	uint8_t noise_on_aprs;	// noise reading on 144.390 (low = a carrier)
	uint8_t noise_on_ch;	// ... on any other frequency (0: 120, no carrier)
	int rx_calls;		// receiver tunes
	int rx_calls_at_key;	// ... when the transmitter last keyed
	subtone_t tx_tone;	// the subtone the transmitter last keyed with
	// AFSK
	uint8_t tones[800];	// the largest tone buffer (aprs_int.h TONES_BYTES) and room
	uint16_t nbits;
	int starts, stops;
	uint32_t afsk_end_ms;
	bool afsk_busy;
	uint8_t level;
	// Faults
	bool tx_fail;		// the transmitter won't key
	bool afsk_fail;		// the AFSK transmitter won't start
	bool afsk_stuck;	// ... or never finishes
} hw;

static uint32_t now;
uint32_t hal_millis(void) { return now; }	// ui_svc_aprs.c

static ui_event_t last_ev;
static int n_ev;
bool ui_notify(const ui_event_t *ev) { last_ev = *ev; n_ev++; return true; }
static char frames[8][AX25_TNC2_MAX];	// what went out, decoded from the tones
static int nframes;

static void r_init(void) {}
static void r_set_mode(radio_mode_t m) { (void)m; }
// Tunes off the APRS frequency with APRS receive still holding the FM audio: on the HR_C7000 a P25, NXDN or YSF
// engine can't start then (dmr_glue.c air_take), so this must stay 0
static int retune_while_aprs;
static bool r_rx(uint32_t hz, radio_bw_t bw, const subtone_t *t)
{
	(void)bw;
	(void)t;
#if CONFIG_APRS_RX
	if (hz != APRS_HZ && packet_rx_listening()) {
		retune_while_aprs++;
	}
#endif
	hw.rx_hz = hz;
	hw.rx_calls++;
	return true;
}
static bool r_tx(uint32_t hz, radio_bw_t bw, uint8_t p, const subtone_t *t)
{
	(void)bw;
	if (hw.tx_fail) {
		return false;
	}
	hw.tx_calls++;
	hw.tx_hz = hz;
	hw.tx_power = p;
	hw.keyed = true;
	hw.rx_calls_at_key = hw.rx_calls;
	hw.tx_tone = *t;
	return true;
}
static void r_tx_off(void)
{
	hw.tx_off_calls++;
	hw.keyed = false;
}
static void r_status(radio_status_t *st)
{
	st->noise = hw.rx_hz == APRS_HZ ? hw.noise_on_aprs : hw.noise_on_ch != 0 ? hw.noise_on_ch : 120;
	st->rssi_dbm = st->noise < 64 ? -80 : -120;	// a signal reads above the floor (a voice peak's noise doesn't drop it)
	st->carrier = false;
	st->tone_ok = true;
}
static bool spk_on;	// the board's FM speaker path (radio_sm.c outputs)
static bool spk_muted;	// speaker_mute, when test_mute gives the fake board one
static int spk_blips;	// the speaker audible on the APRS frequency while muted (on and unmuted at once)
static bool blip_watch;	// count spk_blips
static void blip_check(void)
{
	if (blip_watch && spk_on && !spk_muted && hw.rx_hz == APRS_HZ) {
		spk_blips++;
	}
}
static void r_audio(bool on) { spk_on = on; blip_check(); }
static void r_speaker_mute(bool mute) { spk_muted = mute; blip_check(); }
static bool r_tone(uint16_t hz)
{
	hw.tone_hz = hz;
	return true;
}
static hal_radio_t fake_radio = {	// not const: test_mute gives it speaker_mute
	.init = r_init, .set_mode = r_set_mode, .rx = r_rx, .tx = r_tx, .tx_off = r_tx_off, .status = r_status,
	.audio = r_audio, .tx_tone = r_tone,
};

static void p_led(uint8_t which, bool on) { (void)which; (void)on; }
static uint16_t p_battery_mv(void) { return 7600; }
static uint8_t p_battery_pct(void) { return 80; }
static uint8_t p_mic(void) { return 0; }
static const hal_power_t fake_power = {
	.led = p_led, .battery_mv = p_battery_mv, .battery_pct = p_battery_pct, .mic_level = p_mic,
};

// The tones back to frames, as a receiver would
static void decode_tones(void)
{
	hdlc_dec_t d;
	hdlc_dec_init(&d);
	for (uint32_t i = 0; i < hw.nbits; i++) {
		size_t n = hdlc_dec_bit(&d, hdlc_tone_bit(hw.tones, i));
		ax25_frame_t f;
		if (n != 0 && nframes < 8 && ax25_decode(d.buf, n, &f)) {
			ax25_to_tnc2(&f, frames[nframes++], AX25_TNC2_MAX);
		}
	}
}

static bool a_tx_start(const uint8_t *t, uint16_t n, uint16_t baud, uint16_t mark, uint16_t space, uint8_t level)
{
	if (hw.afsk_fail || !hw.keyed || baud != 1200 || mark != 1200 || space != 2200 || (n + 7u) / 8u > sizeof(hw.tones)) {
		return false;
	}
	memcpy(hw.tones, t, (n + 7u) / 8u);
	hw.nbits = n;
	hw.level = level;
	hw.starts++;
	hw.afsk_busy = true;
	hw.afsk_end_ms = now + (uint32_t)n * 1000u / 1200u;
	decode_tones();
	return true;
}
static bool a_tx_busy(void)
{
	if (hw.afsk_busy && !hw.afsk_stuck && (int32_t)(now - hw.afsk_end_ms) >= 0) {
		hw.afsk_busy = false;
	}
	return hw.afsk_busy;
}
static void a_tx_stop(void)
{
	hw.stops++;
	hw.afsk_busy = false;
}
static hal_afsk_t fake_afsk = { .tx_start = a_tx_start, .tx_busy = a_tx_busy, .tx_stop = a_tx_stop };	// a test swaps it

// The PCM stream (no receive path of the AFSK's own): FM receive audio on its input when the tap says so
static struct {
	audio_block_cb_t cb;
	void *ctx;
	int starts, stops;
} pcm;
static bool s_start(audio_block_cb_t cb, void *ctx)
{
	pcm.cb = cb;
	pcm.ctx = ctx;
	pcm.starts++;
	return true;
}
static void s_stop(void)
{
	pcm.cb = NULL;
	pcm.stops++;
}
static void s_speaker(bool on) { (void)on; }
static const hal_audio_t fake_audio = { .start = s_start, .stop = s_stop, .speaker_pcm = s_speaker };
static hal_audio_tap_t fake_tap;	// caps 0: the stream's input is the microphone

// A broadcast receiver on an empty frequency: an APRS job's carrier sense must read the channel receiver on 144.390
static bool bc_on;
static bool b_power(bool on) { bc_on = on; return true; }
static bool b_tune(uint32_t khz) { (void)khz; return bc_on; }
static bool b_seek(bool up) { (void)up; return false; }
static void b_volume(uint8_t level) { (void)level; }
static bool b_status(bcast_status_t *st)
{
	memset(st, 0, sizeof(*st));
	st->rssi = 5;
	return bc_on;
}
static void b_audio(bool on) { (void)on; }
static const hal_bcast_t fake_bcast = {
	.lo_khz = 65000, .hi_khz = 108000, .grid_khz = 50, .power = b_power, .tune = b_tune, .seek = b_seek,
	.volume = b_volume, .status = b_status, .audio = b_audio,
};

#if CONFIG_DUAL_WATCH
static struct {
	bool up, active;
	uint32_t hz;
	int tunes, stops;
} other_rx;

static bool x_tune(const rx2_tune_t *t)
{
	if (!other_rx.up) {
		return false;
	}
	other_rx.hz = t->rx_hz;
	other_rx.tunes++;
	return true;
}
static void x_stop(void) { other_rx.stops++; }
static void x_status(rx2_status_t *st)
{
	memset(st, 0, sizeof(*st));
	st->up = st->tuned = other_rx.up;
	st->active = other_rx.active;
}
static void x_audio(bool on) { (void)on; }
static const hal_rx2_t fake_rx2 = { .tune = x_tune, .stop = x_stop, .status = x_status, .audio = x_audio };
#endif

static const band_t bands[] = {
	{ 136000000, 174000000, true }, { 400000000, 480000000, true }, { 65000000, 108000000, false },
};
static const char *const power_names[] = { "L", "H" };

// A module that is always there and always on (hal_gps_t with no hooks)
static const hal_gps_t fake_gps = { 0 };

const board_t board = {
	.name = "fake",
	.caps = CAP_GPS | CAP_BCAST_FM,
	.gps = &fake_gps,
	.bands = bands,
	.band_count = 3,
	.power_count = 2,
	.power_names = power_names,
	.power_default = 0,
	.radio = &fake_radio,
	.power = &fake_power,
	.battery_low_mv = 6400,
	.battery_critical_mv = 6000,
	.afsk = &fake_afsk,
	.audio = &fake_audio,
	.audio_tap = &fake_tap,
	.bcast = &fake_bcast,
#if CONFIG_DUAL_WATCH
	.rx2 = &fake_rx2,
#endif
};

// ---- fake codeplug ----
static channel_t chan, chan2;
static zone_t zone;
static char cp_name[CODEPLUG_NAME_LEN + 1];
codeplug_source_t codeplug_source(void) { return CODEPLUG_OPENFW; }
static uint32_t cp_serial = 1;
static char cp_path[2][10];		// the APRS record's path entries
static uint8_t cp_ssid;			// ... and its SSID
static uint32_t cp_hz;			// ... and its frequency (0 = none)
uint32_t codeplug_serial(void) { return cp_serial; }
void codeplug_kv_begin(codeplug_kv_cursor_t *c, uint16_t lo, uint16_t hi) { (void)c; (void)lo; (void)hi; }	// no settings area
int codeplug_kv_next(codeplug_kv_cursor_t *c, uint16_t *key, void *buf, uint16_t max)
	{ (void)c; (void)key; (void)buf; (void)max; return -1; }
uint8_t codeplug_kv_serial(void) { return 0; }
int codeplug_kv_get(uint16_t key, void *buf, uint16_t max) { (void)key; (void)buf; (void)max; return -1; }
bool codeplug_kv_write(const codeplug_kv_op_t *ops, uint8_t n) { (void)ops; (void)n; return false; }
void storage_lock(void) {}
void storage_unlock(void) {}
void storage_quick_lock(void) {}
void storage_quick_unlock(void) {}
uint16_t codeplug_channel_count(void) { return 2; }
bool codeplug_channel(uint16_t n, channel_t *out)
{
	if (n == 1) {
		*out = chan;
		return true;
	}
	if (n == 2) {
		*out = chan2;
		return true;
	}
	return false;
}
uint16_t codeplug_zone_count(void) { return 1; }
bool codeplug_zones_stored(void) { return true; }
bool codeplug_zone(uint16_t i, zone_t *out)
{
	if (i != 0) {
		return false;
	}
	*out = zone;
	return true;
}
void codeplug_radio_name(char out[CODEPLUG_NAME_LEN + 1]) { memcpy(out, cp_name, sizeof(cp_name)); }
bool codeplug_aprs(uint8_t n, codeplug_aprs_t *out)
{
	memset(out, 0, sizeof(*out));
	if (n != 1) {
		return false;
	}
	strcpy(out->comment, "RadioFoundry test");
	strcpy(out->path[0], cp_path[0]);
	strcpy(out->path[1], cp_path[1]);
	out->ssid = cp_ssid;
	out->tx_hz = cp_hz;
	return true;
}
bool codeplug_set_aprs_path(uint8_t n, const char *path1, const char *path2)
{
	if (n != 1) {
		return false;
	}
	strcpy(cp_path[0], path1);
	strcpy(cp_path[1], path2);
	cp_serial++;
	return true;
}
static unsigned cp_ssid_writes;
bool codeplug_set_aprs_ssid(uint8_t n, uint8_t ssid)
{
	if (n != 1 || ssid > 15) {
		return false;
	}
	cp_ssid = ssid;
	cp_ssid_writes++;
	cp_serial++;
	return true;
}
static unsigned cp_hz_writes;
static void (*cp_hz_hook)(void);	// once, after a frequency write: what another task does meanwhile
bool codeplug_set_aprs_freq(uint8_t n, uint32_t hz)
{
	if (n != 1) {
		return false;
	}
	cp_hz = hz;
	cp_hz_writes++;
	cp_serial++;
	void (*hook)(void) = cp_hz_hook;
	cp_hz_hook = NULL;
	if (hook != NULL) {
		hook();
	}
	return true;
}
void codeplug_boot_text(char line1[CODEPLUG_NAME_LEN + 1], char line2[CODEPLUG_NAME_LEN + 1])
{
	line1[0] = line2[0] = '\0';
}

// The host link isn't here: aprs_host.c registers with it
#include "hostlink/hostlink.h"
void hostlink_set_tnc(const hostlink_tnc_t *tnc) { (void)tnc; }

// ---- helpers ----
static radio_sm_t sm;

static void run(uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += RADIO_POLL_MS) {
		now += RADIO_POLL_MS;
		radio_sm_poll(&sm, now);
	}
}

// Run until the AFSK transmitter has started n times in all (CSMA waits a random number of slots)
static bool wait_start(int n, uint32_t max_ms)
{
	for (uint32_t t = 0; t < max_ms && hw.starts < n; t += RADIO_POLL_MS) {
		run(RADIO_POLL_MS);
	}
	return hw.starts >= n;
}

// ... and until it is back on the channel
static void wait_idle(void)
{
	for (int i = 0; i < 400 && (sm.pk_phase != 0 || hw.keyed); i++) {
		run(RADIO_POLL_MS);
	}
}

static void req(uint8_t type, int32_t arg)
{
	radio_req_t r = { type, arg, 0 };
	radio_sm_request(&sm, &r, now);
}

static void reset(void)
{
	memset(&hw, 0, sizeof(hw));
#if CONFIG_DUAL_WATCH
	memset(&other_rx, 0, sizeof(other_rx));
#endif
	hw.noise_on_aprs = 120;
	nframes = 0;
	memset(frames, 0, sizeof(frames));
	now = 1000;
	memset(&chan, 0, sizeof(chan));
	strcpy(chan.name, "Home");
	chan.rx_hz = chan.tx_hz = CH_HZ;
	chan.mode = RADIO_MODE_FM;
	chan.bw = RADIO_BW_25K;
	chan.power = CODEPLUG_POWER_DEFAULT;
	chan2 = chan;
	strcpy(chan2.name, "Other");
	chan2.rx_hz = chan2.tx_hz = CH2_HZ;
	memset(&zone, 0, sizeof(zone));
	strcpy(zone.name, "Z");
	zone.count = 1;
	zone.channels[0] = 1;
	strcpy(cp_name, "");
	strcpy(cp_path[0], "WIDE1-1");
	strcpy(cp_path[1], "WIDE2-1");
	cp_ssid = APRS_SSID_DEFAULT;
	cp_ssid_writes = 0;
	cp_hz = 0;
	cp_hz_writes = 0;
	cp_hz_hook = NULL;
	settings_init();
	radio_sm_init(&sm, now);
	aprs_set_test_call("");
}

// The fixed position (the position service's setting)
static void fixed_position(int32_t lat, int32_t lon)
{
	position_cfg_t pc;
	position_get_cfg(&pc);
	pc.fix_lat = lat;
	pc.fix_lon = lon;
	position_set_cfg(&pc, now);
}

// The settings read again, as the radio core does when they were replaced (RREQ_RELOAD)
static void reload_settings(void)
{
	settings_t st;
	settings_read(&st);
	position_load(&st);
	aprs_reload();
}

// Callsign, a fixed position, automatic beacons every interval_s
static void configure(uint16_t interval_s, bool smart)
{
	aprs_cfg_t c;
	fixed_position(490583333, -720291667);	// 49 03.50 N, 072 01.75 W
	aprs_get_cfg(&c);
	c.tx_on = true;
	c.interval_s = interval_s;
	c.smart = smart;
	c.compressed = false;
	aprs_set_cfg(&c, now);
}

static bool host_out_has(const char *needle)
{
	static uint8_t buf[2048];
	size_t n = packet_host_output(buf, sizeof(buf) - 1);
	buf[n] = 0;
	for (size_t i = 0; i + strlen(needle) <= n; i++) {
		if (memcmp(buf + i, needle, strlen(needle)) == 0) {
			return true;
		}
	}
	return false;
}

static void rx_line(const char *tnc2)
{
	ax25_frame_t f;
	uint8_t buf[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(tnc2, strlen(tnc2), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, buf, sizeof(buf));
	packet_rx_frame(buf, n, now);
}

// A KISS data frame from the host as the host port gives it (aprs_host_kiss_frame: APRS mode's to the APRS engine,
// packet mode's to the TNC). True when it was taken
static bool host_frame(const uint8_t *frame, size_t n, uint32_t t)
{
	uint8_t b[1 + AX25_FRAME_MAX];
	packet_view_t a, z;
	if (n > AX25_FRAME_MAX) {
		return false;
	}
	b[0] = KISS_CMD_DATA;
	memcpy(b + 1, frame, n);
	packet_get_view(&a);
	aprs_host_kiss_frame(b, n + 1u, t);
	packet_get_view(&z);
	return z.host_in == a.host_in + 1u && z.host_dropped == a.host_dropped;
}

// ---- tests ----

static void test_defaults(void)
{
	reset();
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.block == APRS_NO_CALL);		// no callsign in the settings or the codeplug
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(!c.tx_on && c.region == APRS_REGION_NA && aprs_cfg_freq(&c) == APRS_HZ && c.ssid == 7);
	// Callsign and a position, but transmit off: nothing in an hour
	strcpy(cp_name, "Q1TST");
	fixed_position(490583333, -720291667);
	aprs_set_cfg(&c, now);
	run(3600u * 1000u);
	CHECK(hw.tx_calls == 0 && hw.starts == 0);
	aprs_get_view(&v);
	CHECK(v.block == APRS_OK && strcmp(v.call, "Q1TST-7") == 0 && v.pos_valid && v.pos_src == POSITION_SRC_FIXED);
	CHECK(hw.rx_hz == CH_HZ);
	// N0CALL (refused by name) and a name without a digit are no callsign
	CHECK(!aprs_callsign_ok("N0CALL") && !aprs_callsign_ok("QTEST") && !aprs_callsign_ok("1ABC") &&
	      aprs_callsign_ok("Q1ABC") && aprs_callsign_ok("Q2Q0AB") && aprs_callsign_ok("QK2ABC"));
}

static void test_beacon_on_air(void)
{
	reset();
	aprs_set_test_call("q1tst");
	configure(60, false);
	run(59u * 1000u);
	CHECK(hw.starts == 0 && hw.rx_hz == CH_HZ);
	CHECK(wait_start(1, 5000));
	CHECK(hw.tx_calls == 1 && hw.tx_hz == APRS_HZ && hw.starts == 1);
	CHECK(sm.view.state == RS_TX);
	CHECK(sm.view.tx_auto && !radio_view_wakes(&sm.view));	// a timed beacon leaves the screen as it is
	CHECK(nframes == 1);
	CHECK(strcmp(frames[0], "Q1TST-7>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W[RadioFoundry test") == 0);
	if (nframes > 0) {
		printf("# on air: %s\n", frames[0]);
	}
	// preamble 300 ms = 45 flags: the first frame bit starts after 360 symbols
	CHECK(hw.nbits > 45u * 8u && hw.level == APRS_LEVEL_DEFAULT);
	wait_idle();
	CHECK(hw.stops == 1 && hw.tx_off_calls == 1 && !hw.keyed && hw.rx_hz == CH_HZ && sm.view.state == RS_IDLE);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.rf_sent == 1 && v.last_why == APRS_WHY_INTERVAL);
	// the next one a minute after that one
	run(55u * 1000u);
	CHECK(hw.starts == 1);
	CHECK(wait_start(2, 8000));
}

// The test TX limit refuses a beacon whose frequency isn't on its list at key-up (PACKET_TX_NO_KEY): nothing keyed, the
// radio back on the channel. With the APRS frequency on it, the beacon goes
static void test_tx_limit(void)
{
#if CONFIG_DEBUGLINK
	static const uint32_t ch[] = { CH_HZ }, both[] = { CH_HZ, APRS_HZ };
	tx_limit_info_t l0, l;
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	tx_limit_get(&l0, NULL, 0);
	CHECK(tx_limit_set(false, ch, 1));
	CHECK(aprs_send_now());
	run(8000);
	tx_limit_get(&l, NULL, 0);
	CHECK(hw.tx_calls == 0 && !hw.keyed && hw.starts == 0 && hw.rx_hz == CH_HZ);
	CHECK(l.refused == l0.refused + 1 && l.last_hz == APRS_HZ);
	CHECK(tx_limit_set(false, both, 2));
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 8000) && hw.tx_hz == APRS_HZ);
	wait_idle();
	CHECK(tx_limit_set(false, NULL, 0));
#endif
}

// A board whose AFSK isn't ready (tx_ready false: a part fitted without the tone path) is never keyed for a beacon, so
// no bare carrier; ready again, the beacon goes
static bool afsk_not_ready(void) { return false; }
static void test_afsk_not_ready(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	fake_afsk.tx_ready = afsk_not_ready;
	configure(60, false);
	run(70u * 1000u);
	CHECK(hw.tx_calls == 0 && hw.starts == 0 && !hw.keyed && hw.rx_hz == CH_HZ && sm.view.state == RS_IDLE);
	fake_afsk.tx_ready = NULL;
	CHECK(wait_start(1, 70000) && hw.tx_hz == APRS_HZ);
	wait_idle();
}

static void test_min_interval(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(1, false);	// asks for every second: the hard minimum is 30 s
	run(10u * 60u * 1000u);
	CHECK(hw.starts >= 18 && hw.starts <= 21);
}

static void test_busy_channel(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	hw.noise_on_aprs = 30;	// a carrier on 144.390
	run(61u * 1000u);
	CHECK(hw.rx_hz == APRS_HZ && hw.tx_calls == 0);	// listening
	run(10u * 1000u);
	CHECK(hw.tx_calls == 0 && hw.rx_hz == CH_HZ);	// gave up, back on the channel
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.rf_busy == 1);
	hw.noise_on_aprs = 120;
	run(20u * 1000u);	// tried again after the retry wait
	CHECK(hw.starts == 1);
}

// The wait after a busy or failed try is only for the try that follows it. Its time stamp is not compared again
// later: half the clock's range on (24.8 days) it would read as still to come, and nothing would be sent
static void test_retry_wait_uptime(void)
{
	// Never a failed try: the stamp is still 0 when the clock passes 2^31 ms
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	CHECK(wait_start(1, 70000));
	wait_idle();
	now = 0x80000000u + 1000u;
	CHECK(wait_start(2, 70000));
	wait_idle();
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.rf_sent == 2);
	// A busy try, then the next one sent: 2^31 ms after that wait the gate is open
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	hw.noise_on_aprs = 30;
	run(71u * 1000u);
	aprs_get_view(&v);
	CHECK(v.rf_busy == 1 && hw.starts == 0);
	hw.noise_on_aprs = 120;
	uint32_t t0 = now;
	CHECK(wait_start(1, 30000));
	wait_idle();
	now = t0 + 0x80000000u + 20000u;
	CHECK(wait_start(2, 70000));
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.rf_sent == 2);
}

// On a broadcast channel the beacon's carrier sense reads the channel receiver on 144.390, not the broadcast one
static void test_bcast_channel(void)
{
	reset();
	chan.rx_hz = chan.tx_hz = 100100000u;
	radio_sm_init(&sm, now);
	aprs_set_test_call("Q1TST");
	configure(60, false);
	hw.noise_on_aprs = 30;	// a carrier on 144.390; the broadcast frequency is empty
	aprs_view_t v;
	aprs_get_view(&v);
	uint32_t busy = v.rf_busy;
	run(61u * 1000u);
	CHECK(sm.view.bcast && hw.rx_hz == APRS_HZ && hw.tx_calls == 0);	// listening, and holding off
	run(10u * 1000u);
	aprs_get_view(&v);
	CHECK(hw.tx_calls == 0 && v.rf_busy == busy + 1);
	CHECK(sm.view.bcast && sm.view.state == RS_RX);	// back on the broadcast channel, listening again
}

static void test_ptt_cuts(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	run(60u * 1000u + 100u);	// on the APRS frequency, listening or keyed
	CHECK(hw.rx_hz == APRS_HZ || hw.keyed);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_hz == CH_HZ);	// talking on the channel
	run(3000);
	CHECK(hw.starts == 0 || hw.stops >= 1);
	req(RREQ_PTT, 0);
	run(100);
	CHECK(sm.view.state == RS_IDLE && hw.rx_hz == CH_HZ);
	run(20u * 1000u);	// the beacon goes again later
	CHECK(hw.starts >= 1);
}

#if CONFIG_DUAL_WATCH
static void test_dual_watch_beacon(void)
{
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	radio_sm_init(&sm, now);
	aprs_set_test_call("N0TST");
	configure(0, false);
	radio_req_t watch = { RREQ_SCAN, RSCAN_DUAL, 1 };
	radio_sm_request(&sm, &watch, now);
	CHECK(sm.scan.kind == SCAN_DUAL);
	for (int i = 0; i < 100 && sm.dual_at != 1; i++) {
		run(RADIO_POLL_MS);
	}
	CHECK(sm.dual_at == 1 && hw.rx_hz == CH2_HZ);
	uint32_t steps = sm.scan.steps;
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	CHECK(sm.scan.kind == SCAN_DUAL && hw.tx_hz == APRS_HZ && hw.starts == 1);
	wait_idle();
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.phase == SCAN_PH_LISTEN &&
	      sm.dual_at == 1 && hw.rx_hz == CH2_HZ && !hw.keyed);
	run(RADIO_SCAN_DWELL_MS + RADIO_POLL_MS);
	CHECK(sm.dual_at == 0 && hw.rx_hz == CH_HZ);
	run(5000);
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.steps > steps);
	// PTT still uses the selected channel after a beacon interrupted the watch.
	req(RREQ_PTT, 1);
	CHECK(sm.scan.kind == SCAN_DUAL && hw.tx_hz == CH_HZ);
	req(RREQ_PTT, 0);
	// A regular zone scan still holds a queued packet until the scan stops.
	req(RREQ_SCAN, RSCAN_STOP);
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.scan.kind == SCAN_ZONE && aprs_send_now());
	run(5000);
	CHECK(sm.scan.kind == SCAN_ZONE && hw.starts == 1);
	req(RREQ_SCAN, RSCAN_STOP);
	CHECK(wait_start(2, 5000) && hw.tx_hz == APRS_HZ);
	wait_idle();
}

static void test_dual_receiver_beacon(void)
{
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	radio_sm_init(&sm, now);
	aprs_set_test_call("N0TST");
	configure(0, false);
	other_rx.up = true;
	radio_req_t watch = { RREQ_SCAN, RSCAN_DUAL, 1 };
	radio_sm_request(&sm, &watch, now);
	CHECK(sm.rx2_on && other_rx.hz == CH2_HZ && hw.rx_hz == CH_HZ);
	other_rx.active = true;
	CHECK(aprs_send_now());
	run(5000);
	CHECK(hw.starts == 0 && sm.rx2_on && other_rx.stops == 0);
	int tunes = other_rx.tunes;
	other_rx.active = false;
	CHECK(wait_start(1, 5000));
	CHECK(!sm.rx2_on && other_rx.stops == 1 && hw.tx_hz == APRS_HZ);
	wait_idle();
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.phase == SCAN_PH_LISTEN && sm.rx2_on && other_rx.tunes == tunes + 1 &&
	      other_rx.hz == CH2_HZ && hw.rx_hz == CH_HZ);
}

static void test_dual_watch_beacon_abort(void)
{
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	radio_sm_init(&sm, now);
	aprs_set_test_call("N0TST");
	configure(0, false);
	radio_req_t watch = { RREQ_SCAN, RSCAN_DUAL, 1 };
	radio_sm_request(&sm, &watch, now);
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	uint8_t at = sm.dual_at;
	req(RREQ_POWER, 1);	// abort without ending the watch or keying PTT
	CHECK(sm.pk_phase == 0 && sm.scan.kind == SCAN_DUAL && sm.scan.phase == SCAN_PH_LISTEN && !hw.keyed);
	CHECK(hw.rx_hz == (at == 0 ? CH_HZ : CH2_HZ));
	run(RADIO_SCAN_DWELL_MS + RADIO_POLL_MS);
	CHECK(sm.dual_at != at);
}
#endif
// PTT over a beacon on a channel with its tone burst on: the beacon gives way and the fresh key-up opens with the burst
// (the beacon's RS_TX is the radio's own transmission, not the user's)
static void test_ptt_cuts_burst(void)
{
#if CONFIG_FM_TX_TONES
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	chan.tone_burst = true;
	req(RREQ_ZONE_POS, 0);
	run(50);
	CHECK(sm.view.ch.tone_burst);
	run(59u * 1000u);
	CHECK(wait_start(1, 5000));
	CHECK(sm.view.state == RS_TX && sm.view.tx_auto && hw.tx_hz == APRS_HZ && hw.tone_hz == 0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && !sm.view.tx_auto && hw.tx_hz == CH_HZ);
	CHECK(sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
	run(RADIO_BURST_MIN_MS + 20);
	radio_sm_tick(&sm, now);	// the burst's timer runs on the tick, which run() doesn't drive
	CHECK(sm.view.state == RS_TX && !sm.view.tone_burst && hw.tone_hz == 0);	// the microphone follows
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE && hw.rx_hz == CH_HZ);
#endif
}

static void test_not_amateur(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.region = APRS_REGION_CUSTOM;
	c.freq_hz = 150000000u;		// in the radio's band, not amateur
	aprs_set_cfg(&c, now);
	run(10u * 60u * 1000u);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.block == APRS_NOT_AMATEUR && hw.tx_calls == 0);
	// The band edges, 33 cm included
	CHECK(aprs_amateur_hz(144000000u) && aprs_amateur_hz(450000000u) && !aprs_amateur_hz(450000001u));
	CHECK(aprs_amateur_hz(902000000u) && aprs_amateur_hz(927500000u) && aprs_amateur_hz(928000000u));
	CHECK(!aprs_amateur_hz(901999999u) && !aprs_amateur_hz(928000001u));
	c.freq_hz = 144800000u;
	aprs_set_cfg(&c, now);
	run(30u * 1000u);
	CHECK(wait_start(1, 40000) && hw.tx_calls == 1 && hw.tx_hz == 144800000u);
}

static void test_manual_and_ptt_trigger(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);	// no interval
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.tx_on = false;
	aprs_set_cfg(&c, now);
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	wait_idle();
	// after PTT, with automatic beacons on
	c.tx_on = true;
	c.after_ptt = true;
	aprs_set_cfg(&c, now);
	run(200u * 1000u);
	CHECK(hw.starts == 1);
	req(RREQ_PTT, 1);
	run(2000);
	req(RREQ_PTT, 0);
	CHECK(wait_start(2, 6000));
	wait_idle();
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.last_why == APRS_WHY_PTT);
	// again right away: the gap isn't reached
	req(RREQ_PTT, 1);
	run(2000);
	req(RREQ_PTT, 0);
	run(5000);
	CHECK(hw.starts == 2);
#if !(CONFIG_APRS && CONFIG_DMR)
	// A build without the DMR backend (this one) has one way out: "Send via: DMR" left in the settings by another
	// build is not asked, and the beacon goes out on RF
	c.tx_on = false;
	c.via = APRS_VIA_DMR;
	aprs_set_cfg(&c, now);
	run(200u * 1000u);
	CHECK(aprs_send_now());
	CHECK(wait_start(3, 5000));
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.dmr_sent == 0 && v.dmr_failed == 0);
	c.via = APRS_VIA_RF;
	aprs_set_cfg(&c, now);
#endif
}

// APRS keys at the radio's current power level, a temporary change included (it used the settings' default, so a
// radio stepped down to its lowest level still sent APRS at the default power)
static void test_tx_power(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(sm.view.power == 0);
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	CHECK(hw.tx_power == 0);
	CHECK(sm.view.aprs_tx && sm.view.state == RS_TX);
	wait_idle();
	CHECK(!sm.view.aprs_tx);
	req(RREQ_POWER, 1);		// temporary: H
	CHECK(sm.view.power == 1 && sm.view.temporary);
	run(6000);			// past the 5 s "send now" repeat guard
	CHECK(aprs_send_now());
	CHECK(wait_start(2, 5000));
	CHECK(hw.tx_power == 1);
	CHECK(sm.view.aprs_tx);
	wait_idle();
	CHECK(!sm.view.aprs_tx && sm.view.power == 1 && hw.rx_hz == CH_HZ);
}

// APRS's own power setting (aprs_power, 0 = the radio's level) overrides the radio's current level
static void test_tx_power_own(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.power = 2;			// level 2 of 2: H
	aprs_set_cfg(&c, now);
	CHECK(sm.view.power == 0);
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	CHECK(hw.tx_power == 1);
	CHECK(sm.view.aprs_tx);
	wait_idle();
	CHECK(!sm.view.aprs_tx && sm.view.power == 0);	// the radio's own level is untouched
	CHECK(aprs_tx_power(0) == 1);
	c.power = 1;
	aprs_set_cfg(&c, now);
	CHECK(aprs_tx_power(1) == 0);
	c.power = 0;
	aprs_set_cfg(&c, now);
	CHECK(aprs_tx_power(1) == 1);
}

static void test_host_kiss_nmea(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	c.to_is = true;
	c.tx_on = true;
	c.interval_s = 600;
	c.smart = true;
	c.compressed = true;
	aprs_set_cfg(&c, now);
	CHECK(aprs_host_claims(0xC0) && aprs_host_claims('$') && !aprs_host_claims('R'));
	// NMEA from the host: the position, moving at 22.4 kn
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n";
	aprs_host_feed((const uint8_t *)rmc, strlen(rmc), now);
	run(100);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.pos_valid && v.pos_src == POSITION_SRC_HOST && v.lat == 481173000 && v.speed_kmh == 41 && v.course == 84);
	// a KISS data frame from the host, from our call (another SSID)
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX], kiss[2 * AX25_FRAME_MAX];
	const char *line = "Q1TST-9>APRS,WIDE2-1:>from the host";
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	size_t k = kiss_encode(KISS_CMD_DATA, frame, n, kiss, sizeof(kiss));
	nframes = 0;
	aprs_host_feed(kiss, k, now);
	CHECK(wait_start(hw.starts + 1, 5000));
	wait_idle();
	bool seen = false;
	for (int i = 0; i < nframes; i++) {
		seen = seen || strcmp(frames[i], line) == 0;
	}
	CHECK(seen);
	run(3000);
	// someone else's call: refused
	line = "Q1ABC>APRS:>not ours";
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	n = ax25_encode(&f, frame, sizeof(frame));
	CHECK(!host_frame(frame, n, now));
	// the rate limit: a burst of 3, then one per 10 s
	line = "Q1TST>APRS:>burst";
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	n = ax25_encode(&f, frame, sizeof(frame));
	int ok = 0;
	for (int i = 0; i < 6; i++) {
		ok += host_frame(frame, n, now) ? 1 : 0;
		run(2000);
	}
	CHECK(ok >= 2 && ok <= 4);
	// our beacon also went to APRS-IS as a 'G' line
	host_out_has("");
	CHECK(aprs_send_now());
	run(1000);
	CHECK(host_out_has("GQ1TST-7>" APRS_TOCALL ",TCPIP*:!/"));	// compressed, no messaging (no receive path)
}

// Without the TNC (aprsRadioTestNoTnc): with it the pool holds QUEUE_LEN of the longest frames
#if !CONFIG_PACKET_TNC
// The transmit queue is one pool: a frame of near the longest kind and the longest of ours fit, two long ones don't
static void test_queue_pool(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	aprs_set_cfg(&c, now);
	char big[400], info[AX25_INFO_MAX + 1];
	memset(info, 'x', AX25_INFO_MAX);
	info[AX25_INFO_MAX] = 0;
	snprintf(big, sizeof(big), "Q1TST>APRS,D1,D2,D3,D4,D5,D6,D7,D8:>%s", info + 2);	// a byte short: hdlc_dec's limit
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(big, strlen(big), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	CHECK(n == AX25_FRAME_MAX - 1u);
	CHECK(aprs_host_frame(frame, n, now));
	CHECK(!aprs_host_frame(frame, n, now));
	// Behind it, the longest of ours: a message (67 characters and an ID) with a 3-hop path
	const char *small = "Q1TST>APRS,WIDE1-1,WIDE2-2,WIDE3-3::Q1ABC-15 :"
			    "0123456789012345678901234567890123456789012345678901234567890123456{12345";
	CHECK(ax25_from_tnc2(small, strlen(small), &f));
	f.dst.h = true;
	size_t m = ax25_encode(&f, frame, sizeof(frame));
	CHECK(m == 121u);
	CHECK(aprs_host_frame(frame, m, now));
	nframes = 0;
	for (int i = 0; i < 3 && nframes < 2; i++) {
		CHECK(wait_start(hw.starts + 1, 15000));
		wait_idle();
	}
	CHECK(nframes == 2 && strcmp(frames[0], big) == 0 && strcmp(frames[1], small) == 0);
}
#endif

// The last try's ack wait ends while the frequency is blocked: the message is over, not pending forever
// APRS mode (the default KISS mode) still takes only UI frames, now that AX.25 decode takes every frame type
// (docs/spec/aprs.md 3, 9.2): an I frame from our call is refused, a received S frame is counted bad and not passed on
static void test_kiss_aprs_mode_ui_only(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	aprs_set_cfg(&c, now);
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	memset(&f, 0, sizeof(f));
	ax25_addr_parse("Q1ABC", 5, &f.dst);
	ax25_addr_parse("Q1TST-1", 7, &f.src);
	f.dst.h = true;
	f.control = 0x20;		// I frame
	f.pid = AX25_PID_NONE;
	f.info = (const uint8_t *)"hello";
	f.info_len = 5;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	aprs_view_t v0, v;
	aprs_get_view(&v0);
	CHECK(n == 21 && !host_frame(frame, n, now));
	aprs_get_view(&v);
	CHECK(v.host_dropped == v0.host_dropped + 1);
#if CONFIG_APRS_RX
	f.control = 0x41;		// RR: an S frame, 15 bytes
	f.info_len = 0;
	n = ax25_encode(&f, frame, sizeof(frame));
	CHECK(n == 15);
	aprs_get_view(&v0);
	packet_rx_frame(frame, n, now);
	aprs_get_view(&v);
	CHECK(v.rx_bad == v0.rx_bad + 1 && v.rx_frames == v0.rx_frames && v.host_out == v0.host_out);
#endif
}

#if CONFIG_PACKET_TNC
// ---- The KISS TNC (docs/spec/packet.md 5) ----

// An AX.25 frame from Q1TST-1 to Q1ABC: control, PID (when the control byte has one), info
static size_t pk_frame(const char *src, uint8_t control, const char *info, size_t info_len, uint8_t *out, size_t max)
{
	ax25_frame_t f;
	memset(&f, 0, sizeof(f));
	ax25_addr_parse("Q1ABC", 5, &f.dst);
	ax25_addr_parse(src, strlen(src), &f.src);
	f.dst.h = true;
	f.control = control;
	f.pid = AX25_PID_NONE;
	f.info = (const uint8_t *)info;
	f.info_len = (uint16_t)info_len;
	return ax25_encode(&f, out, max);
}

// KISS on, mode Packet, our call Q1TST, on the FM simplex channel CH_HZ
static void packet_setup(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	c.packet = true;
	aprs_set_cfg(&c, now);
	run(200);
}

// Send a host frame and wait for it to go out and the radio to come back
static bool pk_send(const uint8_t *frame, size_t n)
{
	int starts = hw.starts;
	nframes = 0;
	if (!host_frame(frame, n, now)) {
		return false;
	}
	bool went = wait_start(starts + 1, 5000);
	wait_idle();
	return went;
}

static bool frame_seen(const char *tnc2)
{
	for (int i = 0; i < nframes; i++) {
		if (strcmp(frames[i], tnc2) == 0) {
			return true;
		}
	}
	return false;
}

static void test_packet_basics(void)
{
	packet_setup();
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.packet && v.block == APRS_PACKET && v.pk_block == APRS_OK);
	CHECK(v.pk_hz == CH_HZ);	// where packets go: the selected channel, not the APRS frequency
	uint8_t frame[AX25_FRAME_MAX];
	// An I frame: keyed on the selected channel, not the APRS frequency, and decoded off the air as sent
	size_t n = pk_frame("Q1TST-1", 0x20, "hello", 5, frame, sizeof(frame));
	CHECK(pk_send(frame, n));
	CHECK(hw.tx_hz == CH_HZ && frame_seen("Q1TST-1>Q1ABC:hello"));
	CHECK(hw.rx_hz == CH_HZ && !hw.keyed);
	// A SABM: 15 bytes, no PID
	n = pk_frame("Q1TST-1", 0x3F, NULL, 0, frame, sizeof(frame));
	CHECK(n == 15 && pk_send(frame, n) && hw.tx_hz == CH_HZ && frame_seen("Q1TST-1>Q1ABC:"));
	// Someone else's call: refused, as in APRS mode
	n = pk_frame("Q1XYZ", 0x20, "x", 1, frame, sizeof(frame));
	aprs_get_view(&v);
	uint32_t dropped = v.host_dropped;
	CHECK(!host_frame(frame, n, now));
	aprs_get_view(&v);
	CHECK(v.host_dropped == dropped + 1);
}

// No burst limit: connected mode sends frames back to back (APRS mode: 3, then one per 10 s)
static void test_packet_no_burst_limit(void)
{
	packet_setup();
	uint8_t frame[AX25_FRAME_MAX];
	size_t n = pk_frame("Q1TST-1", 0x20, "data", 4, frame, sizeof(frame));
	int ok = 0;
	for (int i = 0; i < 6; i++) {
		ok += pk_send(frame, n) ? 1 : 0;
	}
	CHECK(ok == 6);
}

// The host's TXDELAY (KISS command 1, 10 ms units) sets the preamble; APRS mode would ignore it
static void test_packet_txdelay(void)
{
	packet_setup();
	uint8_t frame[AX25_FRAME_MAX], kiss[16];
	size_t n = pk_frame("Q1TST-1", 0x20, "hi", 2, frame, sizeof(frame));
	CHECK(pk_send(frame, n));
	uint16_t bits30 = hw.nbits;		// the default: the APRS TX delay, 300 ms
	uint8_t val = 60;			// 600 ms
	size_t k = kiss_encode(KISS_CMD_TXDELAY, &val, 1, kiss, sizeof(kiss));
	aprs_host_feed(kiss, k, now);
	CHECK(pk_send(frame, n));
	CHECK(hw.nbits == bits30 + 8u * hdlc_flags_for_ms(300, 1200, 0));
}

// APRS's own packets wait while packet mode is on, and come back with APRS mode
static void test_packet_holds_aprs(void)
{
	packet_setup();
	fixed_position(490583333, -720291667);
	int starts = hw.starts;
	aprs_send_now();
	run(20000);
	CHECK(hw.starts == starts);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.packet = false;
	aprs_set_cfg(&c, now);
	run(200);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(!v.packet && v.block == APRS_OK);
	CHECK(aprs_send_now() && wait_start(starts + 1, 20000) && hw.tx_hz == APRS_HZ);
}

#if CONFIG_APRS_RX
// Every received frame goes to the host in packet mode, connected mode's too
static void test_packet_rx_to_host(void)
{
	packet_setup();
	host_out_has("");		// empty the ring
	uint8_t frame[AX25_FRAME_MAX];
	size_t n = pk_frame("Q1ABC", 0x22, "world", 5, frame, sizeof(frame));
	aprs_view_t v0, v;
	aprs_get_view(&v0);
	packet_rx_frame(frame, n, now);
	CHECK(host_out_has("world"));
	n = pk_frame("Q1ABC", 0x41, NULL, 0, frame, sizeof(frame));	// RR
	packet_rx_frame(frame, n, now);
	aprs_get_view(&v);
	CHECK(v.rx_frames == v0.rx_frames + 2 && v.rx_bad == v0.rx_bad && v.host_out == v0.host_out + 2);
}
#endif

// The selected channel's checks: not amateur, not FM
static void test_packet_channel_blocks(void)
{
	reset();
	chan.rx_hz = chan.tx_hz = 150000000u;	// in the radio's band, not amateur
	radio_sm_init(&sm, now);
	aprs_set_test_call("Q1TST");
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	c.packet = true;
	aprs_set_cfg(&c, now);
	run(200);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.pk_block == APRS_NOT_AMATEUR);
	uint8_t frame[AX25_FRAME_MAX];
	size_t n = pk_frame("Q1TST-1", 0x20, "x", 1, frame, sizeof(frame));
	CHECK(!host_frame(frame, n, now));
	run(5000);
	CHECK(hw.tx_calls == 0);
	chan.rx_hz = chan.tx_hz = CH_HZ;
	chan.mode = RADIO_MODE_DMR;
	radio_sm_init(&sm, now);
	aprs_set_test_call("Q1TST");	// RAM only: a restart of the radio core clears it
	run(200);
	aprs_get_view(&v);
	CHECK(v.pk_block == APRS_NOT_FM && !host_frame(frame, n, now));
}

// A KISS parameter from the host through the host port's own parser (aprs_host.c)
static void pk_param(uint8_t cmd, uint8_t value)
{
	uint8_t kiss[8];
	size_t k = kiss_encode(cmd, &value, 1, kiss, sizeof(kiss));
	aprs_host_feed(kiss, k, now);
}

// The radio core's side (packet.md 4): no retune before keying, the channel's subtone, the host's slot time
static void test_packet_no_retune_slot(void)
{
	reset();
	chan.tx_tone = (subtone_t){ TONE_CTCSS, 1000 };	// 100.0 Hz on transmit
	radio_sm_init(&sm, now);
	aprs_set_test_call("Q1TST");
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	c.packet = true;
	aprs_set_cfg(&c, now);
	run(200);
	pk_param(KISS_CMD_PERSIST, 255);	// every clear slot
	pk_param(KISS_CMD_SLOTTIME, 1);
	uint8_t frame[AX25_FRAME_MAX];
	size_t n = pk_frame("Q1TST-1", 0x20, "slot", 4, frame, sizeof(frame));
	int rx0 = hw.rx_calls;
	uint32_t t0 = now;
	CHECK(pk_send(frame, n));
	uint32_t fast = now - t0;
	CHECK(hw.rx_calls_at_key == rx0);	// keyed without a retune
	CHECK(hw.tx_hz == CH_HZ && hw.tx_tone.type == TONE_CTCSS && hw.tx_tone.value == 1000);
	CHECK(hw.rx_hz == CH_HZ && !hw.keyed);	// back on the channel's receive
	pk_param(KISS_CMD_SLOTTIME, 25);	// 250 ms
	t0 = now;
	int starts = hw.starts;
	CHECK(host_frame(frame, n, now) && wait_start(starts + 1, 5000));
	uint32_t slow_start = now - t0;
	wait_idle();
	(void)fast;
	CHECK(slow_start >= 250u);
	// fast covers the whole send; the start alone with SLOTTIME 1 is within a few polls
	pk_param(KISS_CMD_SLOTTIME, 1);
	t0 = now;
	starts = hw.starts;
	CHECK(host_frame(frame, n, now) && wait_start(starts + 1, 5000));
	CHECK(now - t0 <= 100u && slow_start >= now - t0 + 150u);
	wait_idle();
}

// A carrier on the channel holds the job, while the channel's receive (and the demodulator) keep running; the job goes
// once it clears. Busy for PACKET_CSMA_GIVE_UP_MS: dropped. PTT while waiting: dropped
static void test_packet_busy_channel(void)
{
	fake_tap.caps = AUDIO_TAP_FM_RX;	// a board whose FM receive audio is on the PCM stream
	memset(&pcm, 0, sizeof(pcm));
	packet_setup();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(packet_rx_listening());		// on the packet channel
	pk_param(KISS_CMD_PERSIST, 255);
	uint8_t frame[AX25_FRAME_MAX];
	size_t n = pk_frame("Q1TST-1", 0x20, "busy", 4, frame, sizeof(frame));
	hw.noise_on_ch = 20;			// a strong carrier
	run(500);
	int starts = hw.starts;
	CHECK(host_frame(frame, n, now));
	run(2000);
	CHECK(hw.starts == starts && sm.view.state == RS_RX);	// waiting (no job starts while the squelch is open)
	CHECK(packet_rx_listening() && hw.rx_hz == CH_HZ);	// the demodulator keeps listening while it waits
	hw.noise_on_ch = 0;			// the carrier drops
	CHECK(wait_start(starts + 1, 3000) && hw.tx_hz == CH_HZ);
	wait_idle();
	// Busy past the stale time: dropped, nothing sent later
	aprs_view_t v0, v;
	aprs_get_view(&v0);
	hw.noise_on_ch = 20;
	run(500);
	starts = hw.starts;
	int rx0 = hw.rx_calls;
	CHECK(host_frame(frame, n, now));
	run(10000u + 1000u);		// PACKET_STALE_MS (aprs_int.h) and a second
	aprs_get_view(&v);
	CHECK(v.rf_busy >= v0.rf_busy + 1 && sm.pk_phase == 0 && hw.rx_calls == rx0);	// no retune meanwhile
	hw.noise_on_ch = 0;
	run(3000);
	CHECK(hw.starts == starts);
	// PTT while a job waits for its slot (a clear channel, p = 1/256 so it waits): the job is dropped
	pk_param(KISS_CMD_PERSIST, 0);
	pk_param(KISS_CMD_SLOTTIME, 25);
	CHECK(host_frame(frame, n, now));
	run(500);
	CHECK(sm.pk_phase == 1 && !hw.keyed);
	req(RREQ_PTT, 1);
	run(200);
	CHECK(sm.pk_phase == 0);
	req(RREQ_PTT, 0);
	hw.noise_on_ch = 0;
	run(3000);
	CHECK(hw.starts == starts);
	fake_tap.caps = 0;
}

// A host's window: four frames at once are all taken (queue of 4), and two frames of 256 bytes of information, the
// worst case for bit stuffing (all 0xFF), go out in one transmission (packet.md 3)
static void test_packet_window(void)
{
	packet_setup();
	static char info[AX25_INFO_MAX];
	memset(info, 0xFF, sizeof(info));
	uint8_t frame[AX25_FRAME_MAX];
	size_t n = pk_frame("Q1TST-1", 0x20, info, sizeof(info), frame, sizeof(frame));
	int starts = hw.starts;
	nframes = 0;
	int taken = 0;
	for (int i = 0; i < 4; i++) {
		taken += host_frame(frame, n, now) ? 1 : 0;
	}
	CHECK(taken == 4);
	CHECK(wait_start(starts + 1, 3000));
	CHECK(nframes == 2);			// two in the first transmission
	wait_idle();
	CHECK(wait_start(starts + 2, 5000) && nframes == 4);	// the other two in the next
	wait_idle();
}

// The duty cycle: at most PACKET_DUTY_MS keyed in any minute; frames past it wait, and are dropped once stale
static void test_packet_duty_cycle(void)
{
	packet_setup();
	static char info[AX25_INFO_MAX];
	memset(info, 'U', sizeof(info));	// 0x55: no stuffing, a steady length
	uint8_t frame[AX25_FRAME_MAX];
	size_t n = pk_frame("Q1TST-1", 0x20, info, sizeof(info), frame, sizeof(frame));
	uint32_t keyed = 0, start = now;
	for (int i = 0; i < 20 && now - start < 50000; i++) {
		int starts = hw.starts;
		host_frame(frame, n, now);
		if (wait_start(starts + 1, 3000)) {
			keyed += (uint32_t)hw.nbits * 1000u / 1200u;
			wait_idle();
		}
	}
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.duty_holds >= 1);
	CHECK(keyed <= 30000u);
	CHECK(keyed >= 25000u);			// it did send up to the cap
	CHECK(v.rf_busy >= 1);			// held frames went stale and were dropped
}
#endif

static void test_message_ends_blocked(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(aprs_send_message("Q1ABC-9", "Hello"));
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(wait_start(2, 35u * 1000u));
	wait_idle();
	CHECK(wait_start(3, 65u * 1000u));
	wait_idle();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.region = APRS_REGION_CUSTOM;
	c.freq_hz = 150000000u;		// not amateur: nothing can be sent now
	aprs_set_cfg(&c, now);
	run(125u * 1000u);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.block == APRS_NOT_AMATEUR && !v.msg_pending && hw.starts == 3);
}

static void test_messages(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(!aprs_send_message("Q1ABC-9", ""));
	CHECK(!aprs_send_message("not a call", "Hello"));
	CHECK(!aprs_send_message("Q1ABC-9", "Line\nTwo"));
	CHECK(!aprs_send_message(NULL, "Hello"));
	aprs_cfg_t cfg;
	aprs_get_cfg(&cfg);
	aprs_cfg_t bad = cfg;
	bad.region = APRS_REGION_CUSTOM;
	bad.freq_hz = 150000000u;
	aprs_set_cfg(&bad, now);
	CHECK(!aprs_send_message("Q1ABC-9", "Hello"));
	aprs_set_cfg(&cfg, now);
	CHECK(aprs_send_message("Q1ABC-9", "Hello"));
	CHECK(aprs_send_message("Q1ABC-9", "Again"));	// newest message replaces the pending retry
	CHECK(wait_start(1, 5000));
	CHECK(nframes == 1);
	char msgno[8] = "";
	const char *brace = nframes > 0 ? strchr(frames[0], '{') : NULL;
	CHECK(brace != NULL && strstr(frames[0], "::Q1ABC-9  :Again{") != NULL);
	if (brace != NULL) {
		strncpy(msgno, brace + 1, sizeof(msgno) - 1);
	}
	wait_idle();
	run(28u * 1000u);
	CHECK(wait_start(2, 6000));	// no ack: tried again at 30 s
	wait_idle();
#if CONFIG_APRS_RX
	// the ack comes: no third try
	char ack[64];
	snprintf(ack, sizeof(ack), "Q1ABC-9>APRS::Q1TST-7  :ack%s", msgno);
	rx_line(ack);
	run(200u * 1000u);
	CHECK(hw.starts == 2);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.msg_acked || !v.msg_pending);
	// a message to us: kept and acked
	nframes = 0;
	rx_line("Q1ABC-9>APRS,WIDE1-1::Q1TST-7  :Hi there{42");
	CHECK(wait_start(3, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 1);
	aprs_msg_t m;
	CHECK(aprs_msg(0, &m) && strcmp(m.from, "Q1ABC-9") == 0 && strcmp(m.text, "Hi there") == 0);
	CHECK(nframes == 1 && strstr(frames[0], "::Q1ABC-9  :ack42") != NULL);
	// its retry: acked again, not kept twice
	rx_line("Q1ABC-9>APRS,WIDE1-1::Q1TST-7  :Hi there{42");
	CHECK(wait_start(4, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 1 && nframes == 2);
#else
	(void)rx_line;
#endif
}

// Messages from APRS-IS reach RF through an iGate as third-party packets ("}SRC>DST,TCPIP,IGATE*:info"): the message
// inside is from SRC, kept and acked to SRC; the station list holds the iGate, the station actually heard
static void test_third_party_messages(void)
{
#if CONFIG_APRS_RX
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	nframes = 0;
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1ABC-9>APQRX,TCPIP,Q1GTE*::Q1TST-7  :From the net{77");
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 1);
	aprs_msg_t m;
	CHECK(aprs_msg(0, &m) && strcmp(m.from, "Q1ABC-9") == 0 && strcmp(m.text, "From the net") == 0 &&
	      strcmp(m.msgno, "77") == 0);
	CHECK(nframes == 1 && strstr(frames[0], "::Q1ABC-9  :ack77") != NULL);
	// its retry: acked again, not kept twice
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1ABC-9>APQRX,TCPIP,Q1GTE*::Q1TST-7  :From the net{77");
	CHECK(wait_start(2, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 1 && nframes == 2);
	// the station list: the iGate, not the Internet station (which must not count as heard on RF)
	aprs_station_t s;
	bool gate = false, inner = false;
	for (uint8_t i = 0; aprs_station(i, &s); i++) {
		gate |= strcmp(s.call, "Q1GTE") == 0;
		inner |= strcmp(s.call, "Q1ABC-9") == 0;
	}
	CHECK(gate && !inner);
	// to another station, malformed, our own message gated back, nested: ignored, nothing sent
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1ABC-9>APQRX,TCPIP,Q1GTE*::Q1XYZ    :Not ours{78");
	rx_line("Q1GTE>APDW17,WIDE2*:}garbage");
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1ABC>:");
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1TST-7>APZTST,TCPIP,Q1GTE*::Q1TST-7  :Echo{79");
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1GTF>APDW17,TCPIP,Q1GTE*:}Q1ABC-9>APQRX,TCPIP,Q1GTF*::Q1TST-7  :Nested{80");
	run(10u * 1000u);
	CHECK(aprs_msg_count() == 1 && nframes == 2 && hw.starts == 2);
	// the ack of our message to an Internet station comes back wrapped too: no more retries
	CHECK(aprs_send_message("Q1ABC-9", "To the net"));
	CHECK(wait_start(3, 5000));
	char msgno[8] = "";
	const char *brace = strchr(frames[nframes - 1], '{');
	CHECK(brace != NULL);
	if (brace != NULL) {
		strncpy(msgno, brace + 1, sizeof(msgno) - 1);
	}
	wait_idle();
	char ack[96];
	snprintf(ack, sizeof(ack), "Q1GTE>APDW17,WIDE2*:}Q1ABC-9>APRS,TCPIP,Q1GTE*::Q1TST-7  :ack%s", msgno);
	rx_line(ack);
	run(200u * 1000u);
	CHECK(hw.starts == 3);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.msg_acked);
#endif
}

static void test_message_options(void)
{
	reset();
	aprs_set_test_call("N0TST");
	configure(0, false);
	fixed_position(0, 0);
	CHECK(!aprs_send_message_opts("K1ABC-9", "Here", APRS_MSG_POSITION));
	fixed_position(490583333, -720291667);
	char long_text[APRS_MSG_TEXT_MAX + 1];
	memset(long_text, 'x', sizeof(long_text) - 1u);
	long_text[sizeof(long_text) - 1u] = '\0';
	CHECK(!aprs_send_message_opts("K1ABC-9", long_text, APRS_MSG_POSITION));
	CHECK(aprs_send_message_opts("K1ABC-9", "Here", APRS_MSG_POSITION));
	CHECK(wait_start(1, 5000));
	CHECK(strstr(frames[0], "::K1ABC-9  :Here @49.0583N 072.0292W") != NULL);
	CHECK(strchr(frames[0], '{') == NULL);
	wait_idle();
	run(200u * 1000u);
	CHECK(hw.starts == 1);
	CHECK(aprs_send_message_opts("K1ABC-9", "Ack me", APRS_MSG_ACK));
	CHECK(wait_start(2, 5000));
	CHECK(strstr(frames[1], "::K1ABC-9  :Ack me{") != NULL);
}

static void test_message_replaces_pending(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(aprs_send_message("Q1ABC-9", "First"));
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(aprs_send_message("K1ABC-9", "Second"));
	CHECK(wait_start(2, 5000));
	CHECK(strstr(frames[1], "::K1ABC-9  :Second{") != NULL);
	wait_idle();
	run(28u * 1000u);
	CHECK(wait_start(3, 6000));
	CHECK(strstr(frames[2], "::K1ABC-9  :Second{") != NULL);
}

// The last try's ack wait runs out while APRS is blocked (the call taken away): the message still ends
static void test_message_ends_while_blocked(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(aprs_send_message("Q1ABC-9", "Hello"));
	CHECK(wait_start(1, 5000));
	wait_idle();
	run(30u * 1000u);
	CHECK(wait_start(2, 6000));
	wait_idle();
	aprs_set_test_call("");		// blocked: no try goes out now
	run(70u * 1000u);
	CHECK(hw.starts == 2);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.msg_pending && v.block != APRS_OK);
	aprs_set_test_call("Q1TST");	// the third try goes out once the call is back
	CHECK(wait_start(3, 6000));
	wait_idle();
	aprs_set_test_call("");
	run(130u * 1000u);		// past the last try's 120 s ack wait, still blocked
	aprs_get_view(&v);
	CHECK(!v.msg_pending && !v.msg_acked && v.msg_tries == APRS_MSG_TRIES);
	CHECK(hw.starts == 3);
}

#if CONFIG_APRS_RX
static void test_message_rejection(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(aprs_send_message("Q1ABC-9", "Hello"));
	CHECK(wait_start(1, 5000));
	const char *brace = strchr(frames[0], '{');
	CHECK(brace != NULL);
	char rej[64];
	snprintf(rej, sizeof(rej), "Q1ABC-9>APRS::Q1TST-7  :rej%s", brace != NULL ? brace + 1 : "");
	wait_idle();
	rx_line(rej);
	run(200u * 1000u);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(!v.msg_pending && !v.msg_acked);
	CHECK(hw.starts == 1);
	CHECK(aprs_send_message("Q1ABC-9", "Another"));
}
#endif

#if CONFIG_APRS_RX
static void test_stations_digi_igate(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.digi = 1;		// fill-in
	c.kiss = true;
	c.igate = true;
	c.igate_tx = true;
	aprs_set_cfg(&c, now);
	host_out_has("");
	rx_line("Q1ABC-9>APZTST,WIDE1-1,WIDE2-1:=4903.50N/07201.75W>Mobile");
	CHECK(aprs_station_count() == 1);
	aprs_station_t s;
	CHECK(aprs_station(0, &s) && strcmp(s.call, "Q1ABC-9") == 0 && s.has_pos && s.direct && s.sym_code == '>');
	// gated to APRS-IS with our q construct; the raw frame to the KISS host too
	CHECK(host_out_has("GQ1ABC-9>APZTST,WIDE1-1,WIDE2-1,qAR,Q1TST-7:=4903.50N/07201.75W>Mobile"));
	// digipeated (fill-in): our call in the path, used (TNC2 stars the last used entry)
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(nframes == 1 && strcmp(frames[0], "Q1ABC-9>APZTST,Q1TST-7,WIDE1*,WIDE2-1:=4903.50N/07201.75W>Mobile") == 0);
	// a message from APRS-IS for the station we just heard: to RF as a third-party packet
	nframes = 0;
	const char *is = "Q9WXY>APRS,TCPIP*,qAC,TIER2::Q1ABC-9  :From the net{7";
	aprs_host_is_line(is, strlen(is), now);
	CHECK(wait_start(2, 5000));
	wait_idle();
	CHECK(nframes == 1 && strcmp(frames[0], "Q1TST-7>" APRS_TOCALL ":}Q9WXY>APRS,TCPIP,Q1TST-7*::Q1ABC-9  :From the net{7") == 0);
	// RFONLY stays local
	rx_line("Q2DEF>APRS,RFONLY:>local only");
	CHECK(!host_out_has("Q2DEF"));
}
#endif

#if CONFIG_APRS_RX
#if !CONFIG_PACKET_TNC
// A frame the transmit queue has no room for is counted (aprs.txq_dropped): here a digipeat behind a host frame of
// near the longest kind. Dedup has marked it seen, so its repeat in the window is dropped without a try (aprs.md 6)
static void test_queue_refused_counted(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.digi = 1;		// fill-in
	c.kiss = true;
	aprs_set_cfg(&c, now);
	char big[400], info[AX25_INFO_MAX + 1];
	memset(info, 'x', AX25_INFO_MAX);
	info[AX25_INFO_MAX] = 0;
	snprintf(big, sizeof(big), "Q1TST>APRS,D1,D2,D3,D4,D5,D6,D7,D8:>%s", info + 2);
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(big, strlen(big), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	CHECK(aprs_host_frame(frame, n, now));
	aprs_view_t v0, v1;
	aprs_get_view(&v0);
	char heard[300];
	snprintf(heard, sizeof(heard), "Q1ABC-9>APZTST,WIDE1-1:=4903.50N/07201.75W>%.130s", info);	// 187 B digipeated
	rx_line(heard);
	aprs_get_view(&v1);
	CHECK(v1.txq_dropped == v0.txq_dropped + 1u && v1.digi_sent == v0.digi_sent);
	rx_line(heard);
	aprs_get_view(&v1);
	CHECK(v1.txq_dropped == v0.txq_dropped + 1u && v1.digi_sent == v0.digi_sent);
	CHECK(wait_start(1, 15000));
	wait_idle();
	CHECK(nframes == 1 && strcmp(frames[0], big) == 0);
	aprs_get_view(&v1);
	CHECK(v1.txq_dropped == v0.txq_dropped + 1u);
}
#endif

// The output ring holds plain frames: the serial port gets them KISS-escaped a byte at a time, net.c whole; a frame
// the serial port had begun is lost to the other, never passed on in part
static void test_host_output_framing(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	aprs_set_cfg(&c, now);
	host_out_has("");
	const char *line = "Q1ABC-9>APZTST:>a\xC0" "b\xDB" "c";
	ax25_frame_t f;
	uint8_t want[1 + AX25_FRAME_MAX], got[KISS_FRAME_MAX];
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	f.dst.h = true;
	want[0] = KISS_CMD_DATA;
	size_t wn = 1u + ax25_encode(&f, want + 1, sizeof(want) - 1u);
	// Serial, one byte per read: the same frame back from a decoder, FEND and FESC escaped
	rx_line(line);
	static kiss_dec_t k;
	kiss_dec_init(&k);
	size_t n = 0, wire = 0;
	uint8_t b;
	while (n == 0 && packet_host_output(&b, 1) == 1) {
		wire++;
		n = kiss_dec_byte(&k, b);
	}
	CHECK(n == wn && memcmp(k.buf, want, wn) == 0 && wire == wn + 4u);	// two FENDs, two escapes
	CHECK(packet_host_output(&b, 1) == 0);
	// Whole frames
	rx_line(line);
	rx_line(line);
	CHECK(packet_host_frame_take(got, sizeof(got)) == wn && memcmp(got, want, wn) == 0);
	CHECK(packet_host_frame_take(got, sizeof(got)) == wn && packet_host_frame_take(got, sizeof(got)) == 0);
	// The serial port begins one, then net.c takes: the serial host gets that frame whole, net.c the next. Up to the
	// closing FEND, and on an escape's second byte, net.c waits
	rx_line(line);
	rx_line(line);
	kiss_dec_init(&k);
	n = 0;
	bool waited = true;
	while (n == 0 && packet_host_output(&b, 1) == 1) {
		n = kiss_dec_byte(&k, b);
		waited = waited && (n != 0 || packet_host_frame_take(got, sizeof(got)) == 0);
	}
	CHECK(waited && n == wn && memcmp(k.buf, want, wn) == 0);
	CHECK(packet_host_frame_take(got, sizeof(got)) == wn && memcmp(got, want, wn) == 0);
	CHECK(packet_host_frame_take(got, sizeof(got)) == 0 && packet_host_output(&b, 1) == 0);
	// A frame longer than the caller's buffer is dropped and counted
	aprs_view_t v0, v1;
	aprs_get_view(&v0);
	rx_line(line);
	CHECK(packet_host_frame_take(got, wn - 1u) == 0);
	aprs_get_view(&v1);
	CHECK(v1.host_dropped == v0.host_dropped + 1u);
}

static unsigned station_locks, station_unlocks;
static bool station_locked;

static void station_lock(void)
{
	CHECK(!station_locked);
	station_locked = true;
	station_locks++;
}

static void station_unlock(void)
{
	CHECK(station_locked);
	station_locked = false;
	if (++station_unlocks == 2) {
		// Trap for a lookup that locks more than once (the old count-then-rows scan): a packet moves A to the
		// front between reads, so that scan misses A and the find CHECK below fails. One locked copy never gets here.
		aprs_set_lock(NULL, NULL);
		rx_line("Q1ABC-9>APRS:>Moved");
	}
}

static void test_station_lookup(void)
{
	reset();
	rx_line("Q1ABC-9>APRS:>First");
	rx_line("Q1ABC-8>APRS:>Second");
	station_locks = station_unlocks = 0;
	station_locked = false;
	aprs_set_lock(station_lock, station_unlock);
	aprs_station_t s;
	CHECK(ui_svc_aprs_station_find("Q1ABC-9", &s) && strcmp(s.call, "Q1ABC-9") == 0);
	CHECK(station_locks == 1 && station_unlocks == 1 && !station_locked);
	aprs_set_lock(NULL, NULL);
	CHECK(aprs_station_count() == 2);
	CHECK(!ui_svc_aprs_station_find("Q1ABC", &s));
	CHECK(!ui_svc_aprs_station_find("Q1ABC-7", &s));
	CHECK(!ui_svc_aprs_station_find("q1abc-9", &s));
	// The 24-byte retained field holds 23 comment bytes and the terminator.
	rx_line("Q1ABC-9>APRS:=4903.50N/07201.75W>12345678901234567890123EXCESS");
	CHECK(ui_svc_aprs_station_find("Q1ABC-9", &s));
	CHECK(sizeof s.text == 24 && strlen(s.text) == 23);
	CHECK(strcmp(s.text, "12345678901234567890123") == 0);
}

// The range Stations heard shows (ui_svc_aprs_range): from our position as position_now gives it, to the
// station's. EP: our position none / fixed / GPS (GPS wins in Auto) x the station's none / valid. BVA: the same
// spot is 0 m; 10 minutes of latitude due north is 18.5 km at bearing 0
static void test_station_range(void)
{
	aprs_station_t far, here, nopos;
	uint32_t m = 1;
	uint16_t deg = 1;

	reset();
	aprs_set_test_call("Q1TST");
	rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");	// 10' north of the fixed position
	rx_line("Q1ABC-8>APZTST:=4903.50N/07201.75W>Here");	// on it
	rx_line("Q1ABC-7>APZTST:>Status only");
	CHECK(aprs_station_count() == 3);
	CHECK(ui_svc_aprs_station_find("Q1ABC-9", &far) && far.has_pos);
	rx_line("Q1ABC-8>APZTST:>New packet");
	CHECK(aprs_station(0, &here) && strcmp(here.call, "Q1ABC-8") == 0);
	CHECK(ui_svc_aprs_station_find("Q1ABC-9", &far) && strcmp(far.call, "Q1ABC-9") == 0);
	CHECK(!ui_svc_aprs_station_find("Q1NONE", &nopos));
	rx_line("Q1ABC-7>APZTST:>Status only");
	CHECK(aprs_station(2, &far) && far.has_pos && aprs_station(1, &here) && here.has_pos);
	CHECK(aprs_station(0, &nopos) && !nopos.has_pos);
	// our position: none
	CHECK(!ui_svc_aprs_range(&far, &m, &deg) && !ui_svc_aprs_range(&nopos, &m, &deg));
	// fixed
	configure(0, false);
	CHECK(ui_svc_aprs_range(&far, &m, &deg) && m > 18450 && m < 18600 && deg == 0);
	CHECK(ui_svc_aprs_range(&here, &m, &deg) && m < 5);	// the APRS position's 0.01' rounding, about 1 m
	CHECK(!ui_svc_aprs_range(&nopos, &m, &deg));
	// GPS (48 07.038 N 011 31.000 E) wins over the fixed position: the station is across the Atlantic, to the west
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A";
	position_nmea(rmc, strlen(rmc), true, now);
	run(100);
	CHECK(ui_svc_aprs_range(&here, &m, &deg) && m > 5814000 && m < 5816000 && deg == 305);	// haversine: 5815.2 km, 304.6
	CHECK(!ui_svc_aprs_range(&nopos, &m, &deg));
	// EP on the packet that carries a position: an object or an item is somewhere else than its sender. A station
	// with a position keeps it (and its range); one heard sending only objects and items has none
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");
	rx_line("Q1ABC-9>APZTST:;LEADER   *092345z4803.50N/07001.75W>Object far away");
	rx_line("Q1ABC-9>APZTST:)AID#2!4703.50N/07101.75W>Item far away");
	rx_line("Q1ABC-9>APZTST:;LEADER   _092345z4803.50N/07001.75W>Object deleted");
	rx_line("Q1OBJ>APZTST:;MARKER   *092345z4803.50N/07001.75W>Object only");
	rx_line("Q1OBJ>APZTST:)AID#3!4703.50N/07101.75W>Item only");
	CHECK(aprs_station_count() == 2 && aprs_station(1, &far) && strcmp(far.call, "Q1ABC-9") == 0);
	CHECK(far.count == 4 && far.has_pos && far.lat == 492250000);
	CHECK(ui_svc_aprs_range(&far, &m, &deg) && m > 18450 && m < 18600 && deg == 0);
	CHECK(aprs_station(0, &nopos) && strcmp(nopos.call, "Q1OBJ") == 0 && nopos.count == 2 && !nopos.has_pos);
	CHECK(!ui_svc_aprs_range(&nopos, &m, &deg));
	// The position's time: packets without one later move heard_ms on, not pos_ms (the row shows pos_ms's age)
	uint32_t t0 = now;
	now += 600000;
	rx_line("Q1ABC-9>APZTST:>Status, no position");
	CHECK(aprs_station(0, &far) && strcmp(far.call, "Q1ABC-9") == 0 && far.heard_ms == now && far.pos_ms == t0);
	CHECK(far.has_pos && ui_svc_aprs_range(&far, &m, &deg) && m > 18450 && m < 18600);
	rx_line("Q1ABC-9>APZTST:=4923.50N/07201.75W>Further north");
	CHECK(aprs_station(0, &far) && far.pos_ms == now && ui_svc_aprs_range(&far, &m, &deg) && m > 37000 && m < 37200);

	// BVA on the position's age (STATION_POS_MS, 24 h): packets without a position keep the entry fresh, the
	// position goes at 24 h (so its age never wraps at 2^32 ms), across the clock's own wrap too
	static const uint32_t starts[] = { 1000, 0xFFFFFFFFu - 3600000u };	// the 2nd wraps 1 h into the day
	for (size_t k = 0; k < sizeof starts / sizeof starts[0]; k++) {
		reset();
		aprs_set_test_call("Q1TST");
		configure(0, false);
		now = starts[k];
		rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");
		t0 = now;
		for (int h = 1; h < 24; h++) {	// a status every hour
			now = t0 + (uint32_t)h * 3600000u;
			rx_line("Q1ABC-9>APZTST:>Status");
			run(RADIO_POLL_MS);
		}
		now = t0 + 24u * 3600000u - RADIO_POLL_MS - 1u;	// 1 ms inside the day after this poll
		run(RADIO_POLL_MS);
		CHECK(aprs_station(0, &far) && far.has_pos && ui_svc_aprs_range(&far, &m, &deg) && m > 18450 && m < 18600);
		run(RADIO_POLL_MS);				// a day old: gone
		CHECK(aprs_station(0, &far) && !far.has_pos && !ui_svc_aprs_range(&far, &m, &deg));
		now = t0 + 0x80000000u;				// still sending, the old position doesn't come back
		rx_line("Q1ABC-9>APZTST:>Status");
		run(RADIO_POLL_MS);
		CHECK(aprs_station_count() == 1 && aprs_station(0, &far) && !far.has_pos && far.heard_ms == now - RADIO_POLL_MS);
		rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");	// a new one counts again
		CHECK(aprs_station(0, &far) && far.has_pos && far.pos_ms == now);
	}
}
#endif

// The position DMR GPS Info takes (position_now): the fixed position, the setting, ambiguity; and DMR callers'
// positions in the station list
static void test_dmr_position(void)
{
	aprs_cfg_t c;
	int32_t lat, lon;
	uint32_t err;
	bool send = true;

	reset();
	CHECK(!position_now(&lat, &lon, &err, &send, now) && !send);	// no position, setting off by default
	configure(0, false);
	CHECK(position_now(&lat, &lon, &err, &send, now) && lat == 490583333 && lon == -720291667 && err == 200 &&
	      !send);
	position_cfg_t pc;
	position_get_cfg(&pc);
	pc.dmr_gps = true;
	pc.ambiguity = 2;	// whole minutes: the middle of the minute, about 1.9 km
	position_set_cfg(&pc, now);
	CHECK(position_now(&lat, &lon, &err, &send, now) && send && err == 1852);
	CHECK(lat == 490583334 && lon == -720250000);	// 49 03.5 N (already mid-minute), 072 01.5 W
	// APRS over DMR blurs the exact position the same way (position_blur)
	int32_t blat = 490583333, blon = -720291667;
	uint32_t berr = 0;
	position_blur(&blat, &blon, POSITION_SRC_FIXED, &berr);
	CHECK(blat == lat && blon == lon && berr == 1852);
	// An APRS save leaves the position settings as they are, and both come back from the store
	aprs_get_cfg(&c);
	c.via = APRS_VIA_BOTH;
	aprs_set_cfg(&c, now);
	reload_settings();
	run(200);
	position_get_cfg(&pc);
	aprs_get_cfg(&c);
	CHECK(pc.dmr_gps && pc.ambiguity == 2 && pc.fix_lat == 490583333 && c.via == APRS_VIA_BOTH);
#if CONFIG_APRS_RX
	uint8_t n0 = aprs_station_count();
	aprs_dmr_heard(9997040, "qd9xyz Bob", 337490000, -843880000, now);
	aprs_dmr_heard(9997040, "qd9xyz Bob", 337490000, -843880000, now + 1000);	// the same: not counted again
	aprs_dmr_heard(9990001, "", 337000000, -843000000, now);
	aprs_dmr_heard(9990002, "Not a call", 337000000, -843000000, now);
	aprs_station_t st;
	CHECK(aprs_station_count() == n0 + 3);
	CHECK(aprs_station(0, &st) && strcmp(st.call, "9990002") == 0 && st.has_pos);
	CHECK(aprs_station(1, &st) && strcmp(st.call, "9990001") == 0);
	CHECK(aprs_station(2, &st) && strcmp(st.call, "QD9XYZ") == 0 && st.count == 1 && st.lat == 337490000 &&
	      st.pos_ms == now);	// the position's time, as for RF stations
	// A YSF caller's: what is before the sign, the same station as DMR's; no callsign, no station
	aprs_ysf_heard("QD9XYZ/P", 337500000, -843880000, now);
	aprs_ysf_heard("QD9XYZ-7", 337500000, -843880000, now);
	aprs_ysf_heard("LONGNAME1", 337500000, -843880000, now);
	aprs_ysf_heard("ROOM", 337500000, -843880000, now);
	// A 4 letter suffix: 7 characters, which AX.25 can't carry and a list can
	aprs_ysf_heard("QD9WXYZ/M", 337600000, -843880000, now);
	CHECK(!aprs_callsign_ok("QD9WXYZ") && aprs_callsign_ok("QD9XYZ"));
	CHECK(aprs_station_count() == n0 + 4 && aprs_station(0, &st) && strcmp(st.call, "QD9WXYZ") == 0 && st.lat == 337600000);
	CHECK(aprs_station(1, &st) && strcmp(st.call, "QD9XYZ") == 0 && st.count == 2 &&
	      st.lat == 337500000 && strcmp(st.text, "YSF") == 0);
#endif
}

// Settings > Location > GPS (position_gps_enable): a board fix is the position while the setting is on, and with it off
// the fix is gone at once (not 60 s later) and new sentences from the driver are ignored
static void test_gps_setting(void)
{
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A";
	aprs_view_t v;

	reset();
	configure(0, false);
	position_nmea(rmc, strlen(rmc), true, now);
	run(100);
	aprs_get_view(&v);
	CHECK(v.pos_valid && v.pos_src == POSITION_SRC_GPS && v.lat == 481173000);
	position_gps_enable(false);
	run(100);
	aprs_get_view(&v);
	CHECK(v.pos_src == POSITION_SRC_FIXED);		// the fixed position, not the GPS fix
	position_nmea(rmc, strlen(rmc), true, now);	// a sentence that was already in the driver's queue
	run(100);
	aprs_get_view(&v);
	CHECK(v.pos_src == POSITION_SRC_FIXED);
	position_gps_enable(true);
	position_nmea(rmc, strlen(rmc), true, now);
	run(100);
	aprs_get_view(&v);
	CHECK(v.pos_src == POSITION_SRC_GPS);
}

// The Position screen's view of the board GPS (position_gps): nothing before a sentence, then satellites without a fix,
// then the fix; gone with the setting off and after a minute of silence
static void test_gps_status(void)
{
	const char *nofix = "$GPGGA,123519,,,,,0,05,,,M,,M,,*6E";
	const char *fix = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47";
	position_gps_t g;

	reset();
	configure(0, false);
	CHECK(!position_gps(&g, now));			// never heard
	position_nmea(nofix, strlen(nofix), true, now);
	CHECK(position_gps(&g, now) && !g.fix && g.sats == 5);
	position_nmea(fix, strlen(fix), false, now);	// the host's GPS isn't the board's
	CHECK(position_gps(&g, now) && !g.fix);
	position_nmea(fix, strlen(fix), true, now);
	CHECK(position_gps(&g, now) && g.fix && g.sats == 8 && g.lat == 481173000 && g.lon == 115166666 && g.alt_m == 545);
	CHECK(!position_gps(&g, now + 61000));		// silent for a minute
	position_gps_enable(false);
	CHECK(!position_gps(&g, now));
	position_gps_enable(true);
	CHECK(!position_gps(&g, now));			// until the module speaks again
	position_nmea(nofix, strlen(nofix), true, now);
	CHECK(position_gps(&g, now) && !g.fix);		// the old fix was dropped with the setting
}

// A fix long out of date is forgotten. Its time stamp is not compared for good: half the clock's range later
// (24.8 days) its age would read as negative, and the old position would count as new
static void test_stale_fix_uptime(void)
{
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A";
	static const uint32_t later[] = { 0x40000000u, 0x80000000u, 0xC0000000u };
	position_fix_t fx;
	position_gps_t g;

	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	uint32_t t0 = now;
	position_nmea(rmc, strlen(rmc), false, now);	// a host on the port for a while, then gone
	CHECK(position_fix(&fx, now) == POSITION_SRC_HOST && fx.lat == 481173000);
	CHECK(position_fix(&fx, now + 61000) == POSITION_SRC_FIXED);	// a look ahead leaves the fix as it is
	CHECK(position_fix(&fx, now) == POSITION_SRC_HOST);
	run(61000);
	CHECK(position_fix(&fx, now) == POSITION_SRC_FIXED);
	for (size_t k = 0; k < sizeof later / sizeof later[0]; k++) {
		now = t0 + later[k];
		run(RADIO_POLL_MS);
		CHECK(position_fix(&fx, now) == POSITION_SRC_FIXED);
	}
	// The board's GPS, silent since: not heard, at a minute and after
	t0 = now;
	position_nmea(rmc, strlen(rmc), true, now);
	CHECK(position_gps(&g, now) && g.fix);
	for (size_t k = 0; k < sizeof later / sizeof later[0]; k++) {
		CHECK(!position_gps(&g, t0 + 61000));
		CHECK(!position_gps(&g, t0 + later[k]));
	}
	position_nmea(rmc, strlen(rmc), true, t0 + 0xC0000000u);	// until it speaks again
	CHECK(position_gps(&g, t0 + 0xC0000000u) && g.fix);
}

// A stamp nothing reads goes out of date for good too (position_tick, from the radio's poll): a host position taken
// once is not back as new when the board GPS, in use for 30 days since, loses its fix. The same for the GPS last heard,
// which only the Position screen asks about
static void test_unread_fix_uptime(void)
{
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A";
	position_fix_t fx;
	position_gps_t g;

	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	position_nmea(rmc, strlen(rmc), false, now);
	for (int day = 0; day < 30; day++) {
		position_nmea(rmc, strlen(rmc), true, now);
		run(RADIO_POLL_MS);
		CHECK(position_fix(&fx, now) == POSITION_SRC_GPS);
		now += 86400000u;
	}
	run(RADIO_POLL_MS);
	CHECK(position_fix(&fx, now) == POSITION_SRC_FIXED);
	for (int day = 0; day < 30; day++) {
		now += 86400000u;
		run(RADIO_POLL_MS);
	}
	CHECK(!position_gps(&g, now));
	CHECK(position_fix(&fx, now) == POSITION_SRC_FIXED);
}

// DMR destination: EP the default and stored values (a stored 5057 is kept as stored), BVA at the ends of the
// 24-bit range (0 and above 16777215 load as the default), PBT random IDs survive store and reload
static uint32_t dst_after_reload(uint32_t id)
{
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.dmr_dst = id;
	aprs_set_cfg(&c, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&c);
	return c.dmr_dst;
}

static void test_dmr_dst(void)
{
	reset();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(c.dmr_dst == 310999u && APRS_DMR_DST_DEFAULT == 310999u);	// EP: never saved
	CHECK(dst_after_reload(5057) == 5057 && dst_after_reload(204999) == 204999);	// EP: stored values are kept
	// The default is stored as 0, so a later default reaches every radio that kept it
	CHECK(dst_after_reload(APRS_DMR_DST_DEFAULT) == APRS_DMR_DST_DEFAULT && SETTINGS_FIELD(aprs_dmr_dst) == 0u);
	CHECK(dst_after_reload(204999) == 204999 && SETTINGS_FIELD(aprs_dmr_dst) == 204999u);
	CHECK(dst_after_reload(0) == APRS_DMR_DST_DEFAULT);			// BVA
	CHECK(dst_after_reload(1) == 1 && dst_after_reload(16777215u) == 16777215u);
	CHECK(dst_after_reload(16777216u) == APRS_DMR_DST_DEFAULT);
	fuzz_t f;
	fuzz_init(&f, 0xD57);			// PBT
	for (long i = 0; i < fuzz_iters(200); i++) {
		uint32_t id = 1u + fuzz_below(&f, 16777215u);
		CHECK(dst_after_reload(id) == id);
	}
}

// The configuration kept in the settings (settings_t aprs_*): back exactly after a reload, and a stored record with
// values out of range (another firmware's, a damaged one) loads field by field with the defaults for the bad ones
static void test_cfg_store(void)
{
	reset();
	aprs_cfg_t c, b;
	aprs_get_cfg(&c);
	c.tx_on = c.smart = c.compressed = c.after_ptt = c.boot = c.kiss = c.narrow = c.rx_on = true;
	c.igate = c.igate_tx = c.messaging = c.dmr_udt = c.to_is = true;
	c.region = APRS_REGION_CUSTOM;
	c.freq_hz = 145825000;
	c.ssid = 9;
	c.sym_table = '\\';
	c.sym_code = 'k';
	c.path = APRS_PATH_WIDE2_2;
	position_cfg_t pc = { .pref = POSITION_FIXED, .fix_lat = -337000000, .fix_lon = 1512000000, .fix_alt_m = -12,
			      .ambiguity = 3, .dmr_gps = true }, pb;
	position_set_cfg(&pc, now);
	c.interval_s = 900;
	c.distance_m = 2500;
	c.level = 63;
	c.txdelay = 45;
	c.via = APRS_VIA_BOTH;
	c.dmr_dst = 204999;
	c.digi = 2;
	aprs_set_cfg(&c, now);
	reload_settings();
	run(200);			// (taken on the radio task's next tick)
	aprs_get_cfg(&b);
	position_get_cfg(&pb);
	CHECK(b.tx_on && b.smart && b.compressed && b.after_ptt && b.boot && b.kiss && b.narrow && b.rx_on);
	CHECK(b.igate && b.igate_tx && b.messaging && b.dmr_udt && b.to_is && pb.dmr_gps);
	CHECK(b.region == APRS_REGION_CUSTOM && b.freq_hz == 145825000 && b.ssid == 9 && b.sym_table == '\\' &&
	      b.sym_code == 'k' && b.path == APRS_PATH_WIDE2_2 && pb.ambiguity == 3 && pb.pref == POSITION_FIXED);
	CHECK(pb.fix_lat == -337000000 && pb.fix_lon == 1512000000 && pb.fix_alt_m == -12 && b.interval_s == 900 &&
	      b.distance_m == 2500 && b.level == 63 && b.txdelay == 45 && b.via == APRS_VIA_BOTH && b.dmr_dst == 204999 &&
	      b.digi == 2);
	// Out of range on the way in: kept in range
	c.ssid = 40;
	c.level = 200;
	pc.ambiguity = 9;
	aprs_set_cfg(&c, now);
	position_set_cfg(&pc, now);
	aprs_get_cfg(&b);
	position_get_cfg(&pb);
	CHECK(b.ssid == 7 && b.level <= 100 && pb.ambiguity == 4);
	// A damaged record
	settings_t *st = settings_begin();
	st->aprs_region = 99;
	st->aprs_ssid = 77;
	st->aprs_dmr_dst = 0x1000000u;
	st->aprs_symbol[0] = '/';
	st->aprs_symbol[1] = 0x7F;
	st->aprs_path = 50;
	st->aprs_pos_src = 50;
	st->aprs_level = 101;
	st->aprs_txdelay = 0;
	st->aprs_misc = 3u | (3u << 2) | (7u << 4);	// via, digipeater mode and ambiguity all out of range
	settings_end(now);
	reload_settings();
	run(200);			// (taken on the radio task's next tick)
	aprs_get_cfg(&b);
	position_get_cfg(&pb);
	aprs_cfg_t d;
	aprs_cfg_default(&d);
	CHECK(b.region == APRS_REGION_NA && b.ssid == d.ssid && b.dmr_dst == d.dmr_dst && b.sym_code == d.sym_code &&
	      b.sym_table == d.sym_table);
	CHECK(b.path == APRS_PATH_WIDE1_WIDE2 && pb.pref == POSITION_AUTO && b.level == d.level &&
	      b.txdelay == d.txdelay && b.via == APRS_VIA_RF && b.digi == 0 && pb.ambiguity == 0);
	CHECK(b.tx_on && b.freq_hz == 145825000);	// the good fields stay
	// Not stored at all: the defaults
	st = settings_begin();
	st->aprs_stored = 0;
	settings_end(now);
	aprs_reload();
	run(200);			// (taken on the radio task's next tick)
	aprs_get_cfg(&b);
	CHECK(!b.tx_on && b.region == d.region && b.interval_s == d.interval_s);
}

// The path lives in the settings and in the codeplug's APRS record; the one changed last wins (aprs.md 11)
static void test_codeplug_path(void)
{
	aprs_cfg_t c;
	reset();
	strcpy(cp_path[0], "WIDE2-1");		// a CPS wrote WIDE2-1
	cp_path[1][0] = '\0';
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE2);
	settings_t st;
	settings_read(&st);
	CHECK(st.aprs_stored == 1 && st.aprs_path == APRS_PATH_WIDE2 && settings_aprs_cp_path(&st) == APRS_PATH_WIDE2 + 1u);
	// The menu changes it: the codeplug's unchanged path doesn't take it back
	c.path = APRS_PATH_WIDE2_2;
	aprs_set_cfg(&c, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE2_2);
	// ... and the storage job writes it into the codeplug
	CHECK(aprs_to_codeplug());
	CHECK(strcmp(cp_path[0], "WIDE2-2") == 0 && cp_path[1][0] == '\0');
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.path == APRS_PATH_WIDE2_2 && settings_aprs_cp_path(&st) == APRS_PATH_WIDE2_2 + 1u);
	// Two entries go into both slots
	c.path = APRS_PATH_WIDE1_WIDE2;
	aprs_set_cfg(&c, now);
	CHECK(aprs_to_codeplug() && strcmp(cp_path[0], "WIDE1-1") == 0 && strcmp(cp_path[1], "WIDE2-1") == 0);
	// None: both empty
	c.path = APRS_PATH_NONE;
	aprs_set_cfg(&c, now);
	CHECK(aprs_to_codeplug() && cp_path[0][0] == '\0' && cp_path[1][0] == '\0');
	// The CPS writes a new path: taken
	strcpy(cp_path[0], "WIDE1-1");
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE1);
	// A path we don't offer is left alone
	strcpy(cp_path[0], "RELAY");
	strcpy(cp_path[1], "WIDE2-1");
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE1);
	strcpy(cp_path[0], "");			// a second entry without a first
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE1);
}

// The SSID too: a CPS write of a new SSID is taken (it used to stay at the settings' 7), a change on the radio stays
// and goes into the codeplug, and a later CPS change wins again
static void test_codeplug_ssid(void)
{
	aprs_cfg_t c;
	aprs_view_t v;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.ssid == APRS_SSID_DEFAULT);
	settings_read(&st);
	CHECK(settings_aprs_cp_ssid(&st) == APRS_SSID_DEFAULT + 1u && settings_aprs_cp_path(&st) == APRS_PATH_WIDE1_WIDE2 + 1u);
	cp_ssid = 9;				// the CPS writes 9
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	settings_read(&st);
	CHECK(c.ssid == 9 && st.aprs_ssid == 9 && settings_aprs_cp_ssid(&st) == 10u);
	CHECK(strcmp(v.call, "Q1TST-9") == 0);
	CHECK(settings_aprs_cp_path(&st) == APRS_PATH_WIDE1_WIDE2 + 1u);	// the path marker kept
	// The menu changes it: the codeplug's unchanged 9 doesn't take it back
	c.ssid = 5;
	aprs_set_cfg(&c, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	CHECK(c.ssid == 5 && strcmp(v.call, "Q1TST-5") == 0);
	// ... and the storage job writes it into the codeplug, leaving the path (unchanged) unwritten. The record had no
	// frequency: the one in use goes in with it
	uint32_t ser = cp_serial;
	CHECK(aprs_to_codeplug() && cp_ssid == 5 && cp_ssid_writes == 1u && cp_hz == 144390000u && cp_serial == ser + 2u);
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.ssid == 5 && settings_aprs_cp_ssid(&st) == 6u);
	CHECK(aprs_to_codeplug() && cp_ssid_writes == 1u);	// nothing differs: no write
	// SSID 0 (no suffix) both ways
	cp_ssid = 0;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	CHECK(c.ssid == 0 && strcmp(v.call, "Q1TST") == 0);
	// A path change on its own leaves the SSID alone
	strcpy(cp_path[0], "WIDE2-1");
	cp_path[1][0] = '\0';
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE2 && c.ssid == 0);
}

// The page picks Australia, as the UI task does while the storage job runs
static void pick_australia(void)
{
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.region = APRS_REGION_AU;
	aprs_set_cfg(&c, now);
}

// The APRS frequency lives in the codeplug record too (aprs.md 11): a CPS's new one is taken (a region's becomes that
// region, any other Custom), the radio's own change isn't taken back and is written into the record
static void test_codeplug_freq(void)
{
	aprs_cfg_t c;
	aprs_view_t v;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_NA && st.aprs_cp_freq == SETTINGS_APRS_FREQ_EMPTY);	// none in the record: seen
	cp_hz = 145570000u;			// a CPS writes 145.570 (Brazil)
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 145570000u && aprs_cfg_freq(&c) == 145570000u);
	CHECK(st.aprs_region == APRS_REGION_CUSTOM && st.aprs_freq_hz == 145570000u);
	CHECK(st.aprs_cp_freq == settings_aprs_freq_mark(145570000u) && v.block == APRS_OK);
	CHECK(c.ssid == APRS_SSID_DEFAULT && c.path == APRS_PATH_WIDE1_WIDE2);	// the rest unchanged
	// The menu picks Europe: the record's unchanged 145.570 doesn't take it back
	c.region = APRS_REGION_EU;
	aprs_set_cfg(&c, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_EU);
	// ... and the storage job writes Europe's frequency into the record, once
	CHECK(aprs_to_codeplug() && cp_hz == 144800000u && cp_hz_writes == 1u);
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_EU && st.aprs_cp_freq == settings_aprs_freq_mark(144800000u));
	CHECK(aprs_to_codeplug() && cp_hz_writes == 1u);	// nothing differs: no write
	// A region's frequency becomes that region; the custom frequency stays for the next Custom
	cp_hz = 144390000u;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_NA && c.freq_hz == 145570000u);
	// One outside the ham bands is taken, and the page says why nothing goes out
	cp_hz = 151000000u;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 151000000u && v.block == APRS_NOT_AMATEUR);
	// A record without a frequency leaves ours
	cp_hz = 0;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 151000000u);
	// A page change while the job writes the one before (the record holds it, its marker not yet) isn't taken back
	c.region = APRS_REGION_EU;
	aprs_set_cfg(&c, now);
	cp_hz_hook = pick_australia;
	CHECK(aprs_to_codeplug() && cp_hz == 145175000u);
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_AU && st.aprs_cp_freq == settings_aprs_freq_mark(145175000u));
}

// The first take after an upgrade (no frequency marker yet) leaves a region picked on the radio alone: the record's
// frequency may be a revert channel no one meant for APRS. A radio on the default keeps it too
// (test_codeplug_freq_first_take_default)
static void test_codeplug_freq_first_take(void)
{
	aprs_cfg_t c;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	aprs_get_cfg(&c);
	c.region = APRS_REGION_EU;		// picked on the radio
	aprs_set_cfg(&c, now);
	run(200);
	settings_t *s = settings_begin();	// settings from before the marker
	s->aprs_cp_freq = 0;
	s->cp_flags = 0;
	settings_end(now);
	settings_read(&st);
	CHECK(st.aprs_stored == 1 && st.aprs_region == APRS_REGION_EU && st.aprs_cp_freq == 0);
	cp_hz = 145570000u;			// a record from before the marker holds a frequency
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_EU && st.aprs_region == APRS_REGION_EU);
	CHECK(st.aprs_cp_freq == settings_aprs_freq_mark(145570000u));	// marked as taken: not looked at again
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_EU);
	cp_hz = 146520000u;			// a later CPS write is taken
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 146520000u);
}

// The first take on a radio left on the default region with APRS settings of its own keeps N America: such a radio
// took a stray record frequency and stopped hearing 144.390. A later CPS write is taken
static void test_codeplug_freq_first_take_default(void)
{
	aprs_cfg_t c;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	aprs_get_cfg(&c);
	c.ssid = 9;				// something else set on the radio: the settings are stored, the region not touched
	aprs_set_cfg(&c, now);
	run(200);
	settings_t *s = settings_begin();	// settings from before the marker
	s->aprs_cp_freq = 0;
	s->cp_flags = 0;
	settings_end(now);
	settings_read(&st);
	CHECK(st.aprs_stored == 1 && st.aprs_region == APRS_REGION_NA && st.aprs_cp_freq == 0);
	cp_hz = 145570000u;			// ... and a record that holds another frequency
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_NA && aprs_cfg_freq(&c) == 144390000u && st.aprs_region == APRS_REGION_NA);
	CHECK(st.aprs_cp_freq == settings_aprs_freq_mark(145570000u));
	cp_hz = 146520000u;			// a later CPS write is taken
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 146520000u);
}

// The first look on a radio from before the marker: a record's revert channel is marked and left, N America stays; a
// later CPS write is taken (one outside the ham bands too: the page says why nothing is sent)
static void test_codeplug_freq_first_take_not_ham(void)
{
	aprs_cfg_t c;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	settings_t *s = settings_begin();	// settings from before the marker
	s->aprs_cp_freq = 0;
	s->cp_flags = 0;
	settings_end(now);
	cp_hz = 462562500u;			// ... and a record with a revert channel
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_NA && aprs_cfg_freq(&c) == 144390000u);
	CHECK(st.aprs_cp_freq == settings_aprs_freq_mark(462562500u));
	cp_hz = 151000000u;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 151000000u);
}

// The first start-up with a marker from a build that read the frequency as BCD only (aprs.md 11): the radio keeps its
// frequency whatever that build read, and a later change of the record is taken
static void test_codeplug_freq_other_marker(void)
{
	static const struct {
		uint32_t ours, seen, record;	// seen: what that build read, 0 none
	} t[] = {
		{ 144390000u, 145570000u, 145570000u },	// marked at the first look, ours kept
		{ 145570000u, 145570000u, 145570000u },	// taken, or written by the radio
		{ 144390000u, 0, 144800000u },
		{ 144390000u, 0, 0 },
		{ 29023310u, 29023310u, 430006250u },	// binary that is valid BCD too
		{ 144390000u, 29023310u, 430006250u },	// ... and the radio's frequency picked since
	};
	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		aprs_cfg_t c;
		settings_t st;
		reset();
		strcpy(cp_name, "Q1TST");
		run(200);
		aprs_get_cfg(&c);
		c.region = t[i].ours == 144390000u ? APRS_REGION_NA : APRS_REGION_CUSTOM;
		c.freq_hz = t[i].ours;
		aprs_set_cfg(&c, now);
		run(200);
		settings_t *s = settings_begin();
		s->aprs_cp_freq = t[i].seen != 0 ? settings_aprs_freq_mark(t[i].seen) : SETTINGS_APRS_FREQ_EMPTY;
		s->cp_flags = SETTINGS_CP_ACCEPTED | SETTINGS_CP_RX_EXT;
		settings_end(now);
		cp_hz = t[i].record;
		for (int start = 0; start < 2; start++) {
			aprs_init(now);
			run(200);
			aprs_get_cfg(&c);
			settings_read(&st);
			CHECK(aprs_cfg_freq(&c) == t[i].ours);
			CHECK(st.aprs_cp_freq == (cp_hz != 0 ? settings_aprs_freq_mark(cp_hz) : SETTINGS_APRS_FREQ_EMPTY));
			CHECK(st.cp_flags == (SETTINGS_CP_ACCEPTED | SETTINGS_CP_RX_EXT | SETTINGS_CP_APRS_FREQ));
		}
		CHECK(cp_hz_writes == 0);	// the record itself is left
		cp_hz = 432500000u;
		cp_serial++;
		run(200);
		aprs_get_cfg(&c);
		CHECK(c.region == APRS_REGION_CUSTOM && aprs_cfg_freq(&c) == 432500000u);
	}
}

// The first take after an upgrade (no SSID marker yet) leaves a codeplug SSID of 0 alone: the radio keeps sending
// its own SSID, not the bare callsign. A later CPS write of another SSID is taken as usual
static void test_codeplug_ssid_first_zero(void)
{
	aprs_cfg_t c;
	aprs_view_t v;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	settings_t *s = settings_begin();	// a record from before the SSID marker
	settings_set_aprs_cp_ssid(s, 0);
	settings_end(now);
	cp_ssid = 0;				// ... and a codeplug that says 0
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	settings_read(&st);
	CHECK(c.ssid == APRS_SSID_DEFAULT && strcmp(v.call, "Q1TST-7") == 0);
	CHECK(settings_aprs_cp_ssid(&st) == 1u);	// 0 marked as taken: not looked at again
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.ssid == APRS_SSID_DEFAULT);
	cp_ssid = 9;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.ssid == 9);
}

// The transmission's failures: the transmitter won't key, the AFSK won't start, the AFSK never finishes. Each time
// the radio goes back to its channel unkeyed, and the frame is tried again later, then given up
static void test_rf_failures(void)
{
	aprs_view_t v;
	reset();
	strcpy(cp_name, "Q1TST");
	configure(0, false);
	for (int fault = 0; fault < 3; fault++) {
		hw.tx_fail = fault == 0;
		hw.afsk_fail = fault == 1;
		hw.afsk_stuck = fault == 2;
		aprs_get_view(&v);
		uint32_t failed = v.rf_failed;
		CHECK(aprs_send_now());
		run(30000);
		aprs_get_view(&v);
		CHECK(v.rf_failed > failed && v.rf_sent == 0);
		static const uint8_t why[3] = { PACKET_TX_NO_KEY, PACKET_TX_NO_AFSK, PACKET_TX_TIMEOUT };
		CHECK(v.rf_fail == why[fault]);
		CHECK(!hw.keyed && hw.rx_hz == CH_HZ && sm.view.state == RS_IDLE && sm.pk_phase == 0 &&
		      !sm.view.aprs_tx);
		run(60000);		// the retries, then given up
		aprs_get_view(&v);
		CHECK(!packet_tx_pending(now) && !v.rf_active && !hw.keyed && hw.rx_hz == CH_HZ);
	}
	hw.tx_fail = hw.afsk_fail = hw.afsk_stuck = false;
	// Working again: a status goes out; with the longest preamble a long one still fits (the preamble shortened)
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.txdelay = 255;
	aprs_set_cfg(&c, now);
	int starts = hw.starts;
	nframes = 0;
	CHECK(aprs_send_status("A status text long enough to make the frame and a 2.5 s preamble overflow the tones"));
	CHECK(wait_start(starts + 1, 20000));
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.rf_sent >= 1 && nframes >= 1 && strstr(frames[0], ">A status text") != NULL);
	// No callsign: a status isn't sent
	strcpy(cp_name, "");
	aprs_set_cfg(&c, now);
	CHECK(!aprs_send_status("x"));
}

#if CONFIG_APRS_RX
// One 20 ms block of receive audio through the stream, then a radio poll
static void feed(const int16_t *s)
{
	int16_t spk[AUDIO_BLOCK_SAMPLES];
	if (pcm.cb != NULL) {
		pcm.cb(s, spk, pcm.ctx);
	}
	run(RADIO_POLL_MS);
}

// From a channel on the APRS frequency to another, and dual watch hopping off it: the receive path lets go of the FM
// audio before the board is tuned (a P25, NXDN or YSF engine needs it to start), not later in the same poll
static void test_rx_release_on_retune(void)
{
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	reset();
	retune_while_aprs = 0;
	zone.count = 2;
	zone.channels[1] = 2;
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	run(200);
	CHECK(packet_rx_listening() && hw.rx_hz == APRS_HZ);
	req(RREQ_CH_STEP, 1);
	CHECK(hw.rx_hz == CH2_HZ && !packet_rx_listening() && retune_while_aprs == 0);
	run(200);
	CHECK(!packet_rx_listening());
	req(RREQ_CH_STEP, -1);	// back: it listens again
	run(200);
	CHECK(hw.rx_hz == APRS_HZ && packet_rx_listening());
#if CONFIG_DUAL_WATCH
	// dual watch, one side on the APRS frequency: every hop off it is a retune
	radio_req_t watch = { RREQ_SCAN, RSCAN_DUAL, 1 };
	radio_sm_request(&sm, &watch, now);
	int starts = pcm.starts;
	run(3000);
	CHECK(sm.scan.kind == SCAN_DUAL && pcm.starts > starts + 3 && retune_while_aprs == 0);
	req(RREQ_SCAN, RSCAN_STOP);
#endif
	fake_tap.caps = 0;
}

// Mute APRS audio: a signal on the APRS frequency keeps the speaker silent (the decoder still listens), Monitor plays
// it, another channel isn't touched, and the setting is kept. A board with speaker_mute keeps the receive audio path
// open and silences the speaker; one without has the path closed
static void mute_case(bool hook)
{
	fake_radio.speaker_mute = hook ? r_speaker_mute : NULL;
	spk_muted = false;
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	hw.noise_on_aprs = 30;	// a carrier on 144.390
	run(200);
	CHECK(spk_on && !spk_muted && packet_rx_listening());	// off by default: plays as before
	CHECK(sm.view.state == RS_RX && radio_view_wakes(&sm.view));	// and lights the screen
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.mute = true;
	aprs_set_cfg(&c, now);
	run(100);
	CHECK(packet_rx_listening());
	CHECK(hook ? spk_on && spk_muted : !spk_on);
	CHECK(sm.view.state == RS_RX && !radio_view_wakes(&sm.view));	// nothing to hear: the screen stays as it is
	req(RREQ_MONITOR, 1);
	CHECK(spk_on && !spk_muted);
	CHECK(sm.view.state == RS_RX && radio_view_wakes(&sm.view));
	req(RREQ_MONITOR, 0);
	run(100);
	CHECK(hook ? spk_on && spk_muted : !spk_on);
	// the end of a packet: the squelch closes and the speaker never plays for a moment on the way (with the hook,
	// speaker_mute(false) before audio(false) did), nor when the next carrier opens it
	spk_blips = 0;
	blip_watch = true;
	hw.noise_on_aprs = 120;
	run(300);
	CHECK(!spk_on && (!hook || spk_muted));
	hw.noise_on_aprs = 30;
	run(300);
	CHECK(hook ? spk_on && spk_muted : !spk_on);
	blip_watch = false;
	CHECK(spk_blips == 0);
	aprs_init(now);	// as at power-up: the setting comes back
	aprs_get_cfg(&c);
	CHECK(c.mute);
	hw.noise_on_aprs = 120;
	req(RREQ_CH_STEP, 1);	// another channel, the squelch held open: plays
	req(RREQ_MONITOR, 1);
	CHECK(hw.rx_hz == CH2_HZ && spk_on && !spk_muted);
	req(RREQ_MONITOR, 0);
	sm.view.state = RS_RX;	// a call there lights the screen
	CHECK(radio_view_wakes(&sm.view));
	sm.view.state = RS_IDLE;
	c.mute = false;
	aprs_set_cfg(&c, now);
	fake_tap.caps = 0;
	fake_radio.speaker_mute = NULL;
}

static void test_mute(void)
{
	mute_case(false);
	mute_case(true);
}

// The squelch on the APRS frequency while APRS listens: held 300 ms after the carrier (RADIO_SQL_CLOSE_POLLS_APRS), so
// the decoder hears a packet's end; a board whose decoder audio doesn't follow the squelch (hal_afsk_t.rx_ungated)
// closes it as on any channel (docs/spec/aprs.md 5.3)
static void hold_case(bool ungated)
{
	fake_afsk.rx_ungated = ungated;
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	hw.noise_on_aprs = 30;	// a carrier on 144.390
	run(200);
	CHECK(spk_on && packet_rx_listening());
	hw.noise_on_aprs = 120;
	run(150);
	CHECK(spk_on == !ungated);	// 150 ms after the carrier
	run(300);
	CHECK(!spk_on && packet_rx_listening());
	CHECK(ungated ? sm.view.sql_close < RADIO_SQL_CLOSE_POLLS_APRS : sm.view.sql_close == RADIO_SQL_CLOSE_POLLS_APRS);
	req(RREQ_CH_STEP, 1);	// off the APRS frequency: the path stops before the tap goes
	run(200);
	CHECK(!packet_rx_listening());
	fake_tap.caps = 0;
	fake_afsk.rx_ungated = false;
}

static void test_aprs_squelch_hold(void)
{
	hold_case(false);
	hold_case(true);
}

#if CONFIG_PACKET_TNC
// In packet mode the TNC listens on the user's channel, a voice channel too: the squelch closes 50 ms after a voice
// transmission, as without packet mode (a 300 ms hold played noise after every one and covered the reply's start). A
// packet under way (the demodulator's data carrier detect) still holds it, so the decoder hears the packet's end
static void test_packet_channel_squelch(void)
{
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	packet_setup();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(packet_rx_listening() && hw.rx_hz == CH_HZ);
	// Voice: no packet, the squelch closes as on any channel
	hw.noise_on_ch = 20;
	run(300);
	CHECK(spk_on && !packet_rx_dcd());
	hw.noise_on_ch = 0;
	run(100);
	CHECK(!spk_on && sm.view.state == RS_IDLE);
	// A packet's preamble flags: the demodulator is inside a transmission, so the squelch holds past the carrier
	static uint8_t tones[256];
	static int16_t audio[8000];
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 100));
	afsk_mod_t m;
	afsk_mod_init(&m, 8000);
	size_t k = afsk_mod(&m, tones, e.nbits, 8000, audio, sizeof(audio) / sizeof(audio[0]));
	CHECK(k >= 4 * AUDIO_BLOCK_SAMPLES);
	hw.noise_on_ch = 20;
	run(100);
	for (size_t i = 0; i + AUDIO_BLOCK_SAMPLES <= k; i += AUDIO_BLOCK_SAMPLES) {
		feed(audio + i);	// whole blocks only: a block of silence would end the data carrier
	}
	run(20);
	CHECK(spk_on && packet_rx_dcd());
	hw.noise_on_ch = 0;
	run(150);
	CHECK(spk_on);		// 150 ms after the carrier: held
	run(300);
	CHECK(!spk_on && sm.view.state == RS_IDLE);
	fake_tap.caps = 0;
}
#endif

// FM receive audio on the PCM stream (AUDIO_TAP_FM_RX) into the demodulator: only on the APRS frequency, battery saving
// held off while it listens (docs/spec/aprs.md 5.3)
static void test_rx_stream(void)
{
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	reset();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(packet_can_receive() && c.rx_on && c.messaging);	// a receive path: on by default
	// Not on the APRS frequency: the stream stays off
	run(500);
	CHECK(!packet_rx_listening() && pcm.starts == 0);
	// A channel on 144.390
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	run(200);
	CHECK(packet_rx_listening() && pcm.starts == 1 && pcm.cb != NULL);
	// A packet: silence, the tones (flags first, as a transmitter's TX delay), silence
	static uint8_t tones[256];
	static int16_t audio[24000];
	const char *line = "Q1ABC-9>APRS,WIDE2-1:!4903.50N/07201.75W-Heard on air";
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 30) && hdlc_enc_frame(&e, frame, n) && hdlc_enc_flags(&e, 3));
	afsk_mod_t m;
	afsk_mod_init(&m, 8000);
	memset(audio, 0, sizeof(audio));
	size_t k = afsk_mod(&m, tones, e.nbits, 8000, audio + 800, sizeof(audio) / sizeof(audio[0]) - 1600);
	CHECK(k > 0);
	CHECK(aprs_station_count() == 0);
	packet_rx_stats_t r0;
	packet_rx_stats(&r0);
	CHECK(r0.peak == 0 && r0.frames == 0);	// silence so far
	for (size_t i = 0; i + AUDIO_BLOCK_SAMPLES <= k + 1600; i += AUDIO_BLOCK_SAMPLES) {
		feed(audio + i);
	}
	run(100);
	aprs_station_t st;
	CHECK(aprs_station_count() == 1 && aprs_station(0, &st) && strcmp(st.call, "Q1ABC-9") == 0);
	packet_rx_stats_t rs;
	packet_rx_stats(&rs);
	CHECK(rs.peak > 7000 && rs.peak <= 8000 && rs.frames == 1 && rs.bits > 900);
	// A signal: the squelch holds through 100 ms of noise readings over the line (a packet's tones do that), closes
	// after 300 ms of them
	hw.noise_on_aprs = 30;
	run(100);
	CHECK(sm.view.state == RS_RX);
	hw.noise_on_aprs = 120;
	run(100);
	hw.noise_on_aprs = 30;
	run(50);
	CHECK(sm.view.state == RS_RX);
	hw.noise_on_aprs = 120;
	run(325);
	CHECK(sm.view.state == RS_IDLE);
	// Receive off: the stream stops
	aprs_get_cfg(&c);
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(!packet_rx_listening() && pcm.stops == 1 && pcm.cb == NULL);
	// ... and the squelch closes after 50 ms again
	hw.noise_on_aprs = 30;
	run(100);
	CHECK(sm.view.state == RS_RX);
	hw.noise_on_aprs = 120;
	run(75);
	CHECK(sm.view.state == RS_IDLE);
	fake_tap.caps = 0;
}
// A board with its own receive path and no transmit one (tx_start NULL): its audio reaches the
// demodulator at its own rate, nothing is sent on RF and the transmitter is never keyed for APRS
static struct {
	const int16_t *s;
	size_t n, pos;
	int starts, stops, refuse;
} brx;
static bool b_rx_start(void)
{
	brx.starts++;
	if (brx.refuse > 0) {
		brx.refuse--;
		return false;
	}
	return true;
}
static void b_rx_stop(void) { brx.stops++; }
static uint16_t b_rx_read(int16_t *buf, uint16_t max)
{
	uint16_t k = 0;
	while (k < max && k < 200u && brx.pos < brx.n) {	// 25 ms at 8 kHz per poll
		buf[k++] = brx.s[brx.pos++];
	}
	return k;
}

static void test_rx_board_only(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .rx_rate_hz = 8000, .rx_start = b_rx_start, .rx_read = b_rx_read, .rx_stop = b_rx_stop };
	memset(&brx, 0, sizeof(brx));
	reset();
	CHECK(packet_can_receive());
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	strcpy(cp_name, "Q1TST");
	configure(60, false);
	run(200);
	CHECK(packet_rx_listening() && brx.starts == 1);
	packet_rx_stats_t rs;
	packet_rx_stats(&rs);
	CHECK(rs.start_fails == 0);
	static uint8_t tones[256];
	static int16_t audio[24000];
	const char *line = "Q1ABC-9>APRS,WIDE2-1:!4903.50N/07201.75W-Own path";
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 30) && hdlc_enc_frame(&e, frame, n) && hdlc_enc_flags(&e, 3));
	afsk_mod_t m;
	afsk_mod_init(&m, 8000);
	memset(audio, 0, sizeof(audio));
	size_t k = afsk_mod(&m, tones, e.nbits, 8000, audio + 800, sizeof(audio) / sizeof(audio[0]) - 1600);
	CHECK(k > 0);
	brx.s = audio;
	brx.n = k + 1600;
	run(3000);
	aprs_station_t st;
	CHECK(aprs_station_count() == 1 && aprs_station(0, &st) && strcmp(st.call, "Q1ABC-9") == 0);
	// A beacon can't go out on RF: blocked, never keyed
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.block == APRS_NO_AFSK);
	aprs_send_now();
	run(60000);
	CHECK(hw.tx_calls == 0 && !hw.keyed && hw.starts == 0);
	// Receive off: the path stops
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(!packet_rx_listening() && brx.stops == 1);
	// A start the board refuses is tried again a second later, not on every tick
	brx.starts = 0;
	brx.refuse = 2;
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(500);
	packet_rx_stats(&rs);
	CHECK(!packet_rx_listening() && brx.starts == 1 && rs.start_fails == 1);
	run(1000);
	packet_rx_stats(&rs);
	CHECK(!packet_rx_listening() && brx.starts == 2 && rs.start_fails == 2);
	run(1100);
	CHECK(packet_rx_listening() && brx.starts == 3);
	// Receive off and on again after a refusal: the new start is at once, not after the refused one's wait
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	brx.refuse = 1;
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(!packet_rx_listening() && brx.starts == 4);
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(packet_rx_listening() && brx.starts == 5);
	// A receive rate over the build's AFSK_RATE_MAX: the demodulator refuses, counted and tried again a second later
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	fake_afsk.rx_rate_hz = AFSK_RATE_MAX + AFSK_BAUD;
	brx.starts = 0;
	packet_rx_stats(&rs);
	uint32_t fails = rs.start_fails;
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(2500);
	packet_rx_stats(&rs);
	CHECK(!packet_rx_listening() && brx.starts == 0 && rs.start_fails >= fails + 2u && rs.start_fails <= fails + 4u);
	fake_afsk = saved;
}

#if CONFIG_PACKET_TNC
// The KISS mode is stored apart from every other setting: turning it on or off leaves the position flags in
// aprs_flags2 (YSF once took the bit it had) and the rest of cp_flags, and saving those leaves it
static void test_packet_setting_store(void)
{
	settings_t st;
	aprs_cfg_t c;
	position_cfg_t p;
	reset();
	settings_init();
	radio_sm_init(&sm, now);
	settings_t *s = settings_begin();
	s->cp_flags |= SETTINGS_CP_RX_EXT;
	settings_end(now);
	for (int i = 0; i < 4; i++) {
		bool packet = (i & 1) != 0, ysf = (i & 2) != 0;
		aprs_get_cfg(&c);
		c.packet = packet;
		aprs_set_cfg(&c, now);
		position_get_cfg(&p);
		p.ysf_gps = ysf;
		position_set_cfg(&p, now);
		aprs_set_cfg(&c, now);		// and a save of APRS's after it
		settings_read(&st);
		CHECK(((st.cp_flags & SETTINGS_CP_PACKET) != 0) == packet);
		CHECK(((st.aprs_flags2 & SETTINGS_APRS2_YSF_GPS) != 0) == ysf);
		CHECK((st.cp_flags & SETTINGS_CP_RX_EXT) != 0);
		aprs_init(now);			// a restart
		aprs_get_cfg(&c);
		position_get_cfg(&p);
		CHECK(c.packet == packet && p.ysf_gps == ysf);
	}
	aprs_get_cfg(&c);
	c.packet = false;
	aprs_set_cfg(&c, now);
}
#endif

// A board whose receiver decodes the packets itself (rx_frame, no audio): its frames reach the station list only
// while the core listens, and nothing is taken from it after the stop
static struct {
	uint8_t frame[AX25_FRAME_MAX];
	uint16_t n;
	int reads;
} bfr;
static uint16_t b_rx_frame(const uint8_t **frame)
{
	uint16_t n = bfr.n;
	bfr.reads++;
	bfr.n = 0;
	*frame = bfr.frame;
	return n;
}

static void put_frame(const char *line)
{
	ax25_frame_t f;
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	bfr.n = (uint16_t)ax25_encode(&f, bfr.frame, sizeof(bfr.frame));
	CHECK(bfr.n != 0);
}

static void test_rx_board_frames(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .rx_start = b_rx_start, .rx_frame = b_rx_frame, .rx_stop = b_rx_stop };
	reset();	// may stop a path the last test left running
	memset(&brx, 0, sizeof(brx));
	memset(&bfr, 0, sizeof(bfr));
	CHECK(packet_can_receive());
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	strcpy(cp_name, "Q1TST");
	configure(60, false);
	run(200);
	CHECK(packet_rx_listening() && brx.starts == 1);
	put_frame("Q1ABC-9>APRS,WIDE2-1:!4903.50N/07201.75W-Board TNC");
	run(100);
	aprs_station_t st;
	CHECK(aprs_station_count() == 1 && aprs_station(0, &st) && strcmp(st.call, "Q1ABC-9") == 0);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.rx_frames == 1);
	// Receive off: the board is no longer read, and a frame it holds stays there
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(!packet_rx_listening() && brx.stops == 1);
	int reads = bfr.reads;
	put_frame("Q1XYZ>APRS:>status");
	run(500);
	CHECK(bfr.reads == reads && bfr.n != 0 && aprs_station_count() == 1);
	fake_afsk = saved;
}
#endif

// ui_svc_aprs_msg_poll: fires UI_EV_APRS_MESSAGE on a new inbound message; does not re-fire for the same message;
// aprs_view_t carries last_msg_ms and last_msg_from after receipt
#if CONFIG_APRS_RX
static void test_msg_poll(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	n_ev = 0;

	// no message yet: poll is silent
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 0);

	// receive a message addressed to us
	rx_line("Q1ABC-9>APRS,WIDE1-1::Q1TST-7  :Hello poll{51");
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 1);

	// first poll after receipt: fires one event with the right callsign and text
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 1);
	CHECK(last_ev.kind == UI_EV_APRS_MESSAGE);
	CHECK(strcmp(last_ev.name, "Q1ABC-9") == 0);
	CHECK(strcmp(last_ev.text, "Hello poll") == 0);

	// second poll with the same msg_serial: no new event
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 1);

	// the view carries the sender and the timestamp
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.msg_serial == 1);
	CHECK(v.last_msg_ms != 0);
	CHECK(strcmp(v.last_msg_from, "Q1ABC-9") == 0);

	// a second message from a different sender: poll fires again with the new message
	rx_line("Q1XYZ-3>APRS,WIDE1-1::Q1TST-7  :Second message{52");
	CHECK(wait_start(2, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 2);
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 2);
	CHECK(last_ev.kind == UI_EV_APRS_MESSAGE);
	// peek(0) is the newest message in the inbox
	aprs_msg_t m;
	CHECK(aprs_msg_peek(0, &m));
	CHECK(strcmp(last_ev.name, m.from) == 0);

	// duplicate of the second message: msg_serial stays the same, poll stays silent
	rx_line("Q1XYZ-3>APRS,WIDE1-1::Q1TST-7  :Second message{52");
	run(500);
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 2);

	aprs_get_view(&v);
	CHECK(v.msg_serial == 2);
}
#endif

// The serial port and KISS over TCP share one decoder: the source mid-frame keeps it, the other's bytes are dropped,
// and a source taking it over never passes on part of a frame. TXDELAY frames: decoded, then ignored
static void test_kiss_shared_decoder(void)
{
	static const uint8_t head[] = { KISS_FEND, KISS_CMD_TXDELAY, 5 };
	static const uint8_t tail[] = { 6, KISS_FEND };
	static const uint8_t whole[] = { KISS_FEND, KISS_CMD_TXDELAY, 7, KISS_FEND };
	static const uint8_t cut[] = { 8, 9, KISS_FEND, KISS_CMD_TXDELAY, 7, KISS_FEND };
	uint32_t t = 500000u;
	uint32_t c0 = aprs_host_kiss_contended();
	aprs_host_kiss_end(APRS_KISS_SERIAL);
	aprs_host_kiss_end(APRS_KISS_TCP);
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, head, sizeof(head), t) == 0);
	CHECK(!aprs_host_in_frame());	// TCP's frame doesn't hold the serial port
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, whole, sizeof(whole), t + 10u) == 0);
	CHECK(aprs_host_kiss_contended() == c0 + sizeof(whole));
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, tail, sizeof(tail), t + 20u) == 1);
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, whole, sizeof(whole), t + 30u) == 1);
	// The serial port mid-frame, then silent: TCP waits, then takes over after APRS_KISS_STALE_MS
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, head, sizeof(head), t + 40u) == 0 && aprs_host_in_frame());
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, whole, sizeof(whole), t + 50u) == 0);
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, whole, sizeof(whole), t + 40u + APRS_KISS_STALE_MS) == 1);
	// The serial port's rest after losing it: its tail is no frame; the next whole one is
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, cut, sizeof(cut), t + 60u + APRS_KISS_STALE_MS) == 1);
	// A TCP client gone mid-frame: its half frame doesn't block the serial port
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, head, sizeof(head), t + 3000u) == 0);
	aprs_host_kiss_end(APRS_KISS_TCP);
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, whole, sizeof(whole), t + 3010u) == 1);
	// The serial port mid-frame while TCP holds the decoder: still in its frame for the host link, and a '$' inside
	// starts no NMEA line (which would hold the port past the closing FEND)
	static const uint8_t ser_head[] = { KISS_FEND, KISS_CMD_DATA, '$', 'G' };
	static const uint8_t ser_tail[] = { 'P', KISS_FEND };
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, head, sizeof(head), t + 4000u) == 0);
	aprs_host_feed(ser_head, sizeof(ser_head), t + 4010u);
	CHECK(aprs_host_in_frame());
	aprs_host_feed(ser_tail, sizeof(ser_tail), t + 4020u);
	CHECK(!aprs_host_in_frame());
	aprs_host_kiss_end(APRS_KISS_TCP);
}

int main(void)
{
	test_defaults();
	test_beacon_on_air();
	test_tx_limit();
	test_afsk_not_ready();
	test_min_interval();
	test_busy_channel();
	test_retry_wait_uptime();
	test_bcast_channel();
	test_ptt_cuts();
#if CONFIG_DUAL_WATCH
	test_dual_watch_beacon();
	test_dual_receiver_beacon();
	test_dual_watch_beacon_abort();
#endif
	test_ptt_cuts_burst();
	test_not_amateur();
	test_manual_and_ptt_trigger();
	test_tx_power();
	test_tx_power_own();
	test_host_kiss_nmea();
	test_kiss_aprs_mode_ui_only();
	test_kiss_shared_decoder();
#if !CONFIG_PACKET_TNC
	test_queue_pool();
#endif
#if CONFIG_PACKET_TNC
	test_packet_basics();
	test_packet_no_burst_limit();
	test_packet_txdelay();
	test_packet_holds_aprs();
#if CONFIG_APRS_RX
	test_packet_rx_to_host();
#endif
	test_packet_channel_blocks();
	test_packet_duty_cycle();
	test_packet_no_retune_slot();
	test_packet_window();
#if CONFIG_APRS_RX
	test_packet_busy_channel();
#endif
#endif
	test_messages();
	test_message_ends_blocked();
	test_third_party_messages();
	test_message_options();
	test_message_replaces_pending();
	test_message_ends_while_blocked();
#if CONFIG_APRS_RX
	test_message_rejection();
	test_msg_poll();
#endif
	test_dmr_position();
	test_gps_setting();
	test_gps_status();
	test_stale_fix_uptime();
	test_unread_fix_uptime();
	test_cfg_store();
	test_dmr_dst();
	test_codeplug_path();
	test_codeplug_ssid();
	test_codeplug_ssid_first_zero();
	test_codeplug_freq();
	test_codeplug_freq_first_take();
	test_codeplug_freq_first_take_default();
	test_codeplug_freq_first_take_not_ham();
	test_codeplug_freq_other_marker();
	test_rf_failures();
#if CONFIG_APRS_RX
	test_stations_digi_igate();
#if !CONFIG_PACKET_TNC
	test_queue_refused_counted();
#endif
	test_host_output_framing();
	test_rx_stream();
	test_rx_release_on_retune();
	test_mute();
	test_aprs_squelch_hold();
#if CONFIG_PACKET_TNC
	test_packet_channel_squelch();
#endif
	test_rx_board_only();
	test_rx_board_frames();
#if CONFIG_PACKET_TNC
	test_packet_setting_store();
#endif
	test_station_lookup();
	test_station_range();
#endif
	printf("# aprsRadioTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}

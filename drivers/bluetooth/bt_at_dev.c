// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's Bluetooth module (see bt_at_dev.h). Everything module-side runs in the key scan's task: the session,
// the requests and the sends. Other tasks only queue requests and read copies taken under the port's lock
#include "config.h"
#if CONFIG_BT
#include <string.h>
#include "bt_at_dev.h"
#include "bt_at_session.h"
#include "bt_at_ctl.h"
#if CONFIG_BT_HOSTLINK
#include "bt_at_stream.h"
#endif
#include "bt_at_mic.h"
#include "hal_time.h"

// The hand mic and the phone app ask "+BT MIC" in their tunnel and take this answer as a radio being there
#define MIC_ANSWER		"+RADIO OK"

static const bt_at_port_t *port;
static bt_at_t bt;
static bt_at_session_t ses;
static bt_at_ctl_t ctl;
static uint32_t ctl_ms;			// the last request line sent
static uint8_t ctl_mark;		// the parser's reply count then
static uint8_t was_state = 0xFFu;	// the session's state at the last poll
static int8_t supply = 1;		// what port->supply last set: on from power-on
static int8_t supply_want = -1;		// a supply change the session asked for, not applied yet (-1: none)
static volatile hal_bt_config_t cfg = { .on = true, .mic_gain = HAL_BT_GAIN_DEFAULT, .spk_gain = HAL_BT_GAIN_DEFAULT };
static volatile bool cfg_new = true;	// cfg changed since the poll took it
#if CONFIG_BT_AUDIO
static uint32_t audio_ms;		// the last time the radio's audio was live
static uint8_t routed = BT_AT_ROUTE_NONE;
static volatile bool audio_out;	// a linked device plays the received audio
#endif
#if CONFIG_BT_HOSTLINK
static bt_at_stream_t stream;
// The raw log for bring-up: the last lines to and from the module (the parser's view of them), and one AT line the
// debug link asked to send
#define RAW_LINES	8u
#define RAW_LEN		48u
static char raw_log[RAW_LINES][RAW_LEN];
static volatile uint32_t raw_seq;
static char raw_at[BT_AT_CTL_LINE];
static volatile bool raw_at_due;

static void raw_put(const char *pre, const char *s, size_t n)
{
	char *d = raw_log[raw_seq % RAW_LINES];
	size_t k = strlen(pre);
	memcpy(d, pre, k);
	while (n > 0u && (s[n - 1u] == '\r' || s[n - 1u] == '\n')) {
		n--;
	}
	if (n > RAW_LEN - 1u - k) {
		n = RAW_LEN - 1u - k;
	}
	for (size_t i = 0; i < n; i++) {
		d[k + i] = s[i] >= ' ' && s[i] < 0x7F ? s[i] : '.';
	}
	d[k + n] = '\0';
	raw_seq++;
}

static void raw_hex(const char *pre, const uint8_t *p, size_t n)
{
	static const char hex[] = "0123456789ABCDEF";
	char h[RAW_LEN];
	size_t k = 0;
	for (size_t i = 0; i < n && k + 2u < RAW_LEN; i++) {
		h[k++] = hex[p[i] >> 4];
		h[k++] = hex[p[i] & 15u];
	}
	raw_put(pre, h, k);
}
#endif

#if BT_AT_MIC
static void lock(void);
static void unlock(void);

// The microphone's next payload, if one is due. noinline: the payload sits on the stack only while it goes out, never
// in the key scan's deepest frame (RAM is short on some radios)
static void __attribute__((noinline)) mic_send(uint32_t now)
{
	uint8_t buf[BT_AT_SEND_HEADER + BT_AT_MIC_OUT + 2u];	// the header, the payload, CR LF: one part to send
	uint8_t *out = buf + BT_AT_SEND_HEADER;
	lock();
	uint16_t n = bt_at_mic_next(bt.send_wait, bt.module_ver, now, out);
	if (n != 0u) {
		bt_at_send_header(&bt, (char *)buf, n);
#if CONFIG_BT_HOSTLINK
		raw_hex("< ", out, n);	// what goes to the microphone, beside what comes from it
#endif
	}
	unlock();
	if (n != 0u) {
		// CR LF after the payload, as the stock radio sends: the module passes the payload on only then (bench: a BT01
		// answered without it never got the answer)
		out[n] = '\r';
		out[n + 1u] = '\n';
		const bt_at_part_t m = { buf, (uint16_t)(BT_AT_SEND_HEADER + n + 2u) };
		(void)port->send(&m, 1);
	}
}
#endif

static void lock(void)
{
	if (port->lock != NULL) {
		port->lock();
	}
}

static void unlock(void)
{
	if (port->unlock != NULL) {
		port->unlock();
	}
}

static bool quiet(void)
{
	return port->quiet == NULL || port->quiet();
}

#if CONFIG_BT_HOSTLINK
// The host link: the user's Computer link, and a data link whose device was allowed it
static bool host_ok(void)
{
	return cfg.host_link && (bt_at_data_uses(&bt) & HAL_BT_USE_HOST) != 0u;
}

static void data_byte(uint8_t c)
{
	if (host_ok()) {
		bt_at_stream_put(&stream, c);
	}
}
#endif

void bt_at_dev_init(const bt_at_port_t *p)
{
	port = p;
	bt_at_init(&bt);
	bt_at_ctl_init(&ctl);
#if BT_AT_MIC
	bt.mic_bin = bt_at_mic_payload;
	bt_at_mic_init();
#endif
#if CONFIG_BT_HOSTLINK
	bt_at_stream_init(&stream);
	stream.cut_a55a = p->no_a55a;
	bt.data_byte = data_byte;
#endif
	bt_at_session_init(&ses, cfg.on, hal_millis());
	if (p->steps != 0u) {
		bt_at_session_steps(&ses, p->steps);
	}
}

void bt_at_dev_byte(uint8_t c)
{
#if CONFIG_BT_HOSTLINK
	uint32_t lines = bt.lines;
	bool tunnel = bt.in == BT_AT_IN_MIC;
	bt_at_byte(&bt, c);
	if (bt.lines != lines) {
		raw_put("", bt.line, strlen(bt.line));	// a whole line: the parser keeps its text until the next byte
	} else if (tunnel && bt.in != BT_AT_IN_MIC) {
		// a whole tunnel payload, in hex: a speaker mic's binary frames
		raw_hex("= ", (const uint8_t *)bt.line, bt.payload < BT_AT_LINE_KEEP ? bt.payload : BT_AT_LINE_KEEP);
	}
#else
	bt_at_byte(&bt, c);
#endif
}

// A line out to the module (the raw log keeps text lines, not tunnel frames)
static bool send(const char *line, uint16_t n)
{
	const bt_at_part_t part = { line, n };
	bool ok = port->send(&part, 1);
#if CONFIG_BT_HOSTLINK
	if (ok) {
		lock();
		raw_put("> ", line, n);
		unlock();
	}
#endif
	return ok;
}

void bt_at_dev_error(void)
{
	bt_at_error(&bt);
}

// The user's settings, once each change (the levels go to the module when it is on)
static void take_config(void)
{
	if (!cfg_new) {
		return;
	}
	cfg_new = false;
	bt.fob_toggle = cfg.ptt_toggle;
	if (port->mic_gains != NULL && cfg.mic_gain < HAL_BT_GAIN_LEVELS) {
		ctl.mic = port->mic_gains[cfg.mic_gain];
		bt_at_ctl_ask(&ctl, BT_AT_DO_MICGAIN);
	}
	if (port->spk_gains != NULL && cfg.spk_gain < HAL_BT_GAIN_LEVELS) {
		ctl.spk = port->spk_gains[cfg.spk_gain];
		bt_at_ctl_ask(&ctl, BT_AT_DO_SPKGAIN);
	}
}

#if CONFIG_BT_AUDIO
// The hands-free path from what the radio's audio does and which linked device has a microphone or a speaker
static void audio_tick(uint32_t now, bool on)
{
	bool mic = false, spk = false;
	for (uint8_t i = 0; on && i < bt.links; i++) {
		if ((bt.linked[i].uses & HAL_BT_USE_AUDIO) == 0u) {
			continue;	// not paired by the user, or audio turned off for it
		}
		const bt_at_kind_t *k = &bt_at_kinds[bt.linked[i].kind < HAL_BT_KIND_COUNT ? bt.linked[i].kind : 0];
		mic = mic || k->audio_in;
		spk = spk || k->audio_out;
	}
	audio_out = spk;
	uint8_t radio = port->radio_audio != NULL ? port->radio_audio() : BT_AT_RADIO_IDLE;
	if (radio != BT_AT_RADIO_IDLE) {
		audio_ms = now;
	}
	ctl.audio = bt_at_audio_want(radio, mic, spk, now - audio_ms);
	uint8_t path = (ctl.audio & BT_AT_AUDIO_MIC) != 0u ? BT_AT_ROUTE_TX :
		       (ctl.audio & BT_AT_AUDIO_SPK) != 0u ? BT_AT_ROUTE_RX : BT_AT_ROUTE_NONE;
	if (path != routed) {
		if (port->route != NULL) {
			port->route(path, cfg.local_speaker);
		}
#if BT_AT_MIC
		lock();
		bt_at_mic_audio(path);	// a speaker microphone's own speaker follows
		unlock();
#endif
	}
	routed = path;
}
#endif

// A request line, one at a time: after the module's answer to the one before, or BT_AT_REPLY_MS. While audio is live
// (not quiet) only the audio switches go: the radio's own transmission or received audio is what opens the path
static void request(uint32_t now, bool q)
{
	char line[BT_AT_CTL_LINE];
	if (bt.replies == ctl_mark && now - ctl_ms < BT_AT_REPLY_MS) {
		return;
	}
	lock();
	uint8_t n = bt_at_ctl_line(&ctl, &bt, line, !q);
	unlock();
	if (n == 0u) {
		return;
	}
	if (!send(line, n)) {
		return;		// lost: the user asks again (a scan, a connect), the audio path is sent again below
	}
	ctl_mark = bt.replies;
	ctl_ms = now;
}

uint8_t bt_at_dev_poll(uint32_t now)
{
	if (port == NULL) {
		return 0;
	}
	if (port->service != NULL) {
		port->service();
	}
	if (supply_want >= 0 && port->supply != NULL && port->supply(supply_want != 0)) {
		supply = supply_want;	// late: the session's wait counts from now
		supply_want = -1;
		ses.t = now;
	}
	// Nothing changes while audio plays or a transmission runs, nor for a hold-off after, nor before a supply change
	// is through
	bool q = quiet();
	bool tick = bt_at_session_may(&ses, q, now) && supply_want < 0;
	bt_at_do_t d = { NULL, -1 };
	char head[BT_AT_SEND_HEADER];
	lock();
	bt_at_stall(&bt, now);
	if (tick) {
		bt_at_session_enable(&ses, &bt, cfg.on, now);
		d = bt_at_session_tick(&ses, &bt, now);
	}
	bool on = bt_at_session_on(&ses);
	if (!on) {
		bt_at_release(&bt);	// nothing held over from before it went off
		bt.links = 0;
		bt.data_link = false;
		bt.detents = 0;
	}
	if (on && was_state != BT_AT_S_ON) {
		bt_at_ctl_reset(&ctl);	// set up (again): the levels and the audio path go out once more
		bt_at_ctl_ask(&ctl, BT_AT_DO_CONN_Q);	// the links the module kept or made while the list was held empty
		cfg_new = true;
	}
	was_state = ses.state;
	bool hello = on && bt.mic_hello;
	bt.mic_hello = false;
	if (hello) {
		bt_at_send_header(&bt, head, (uint16_t)(sizeof(MIC_ANSWER) - 1u));
	}
	uint8_t keys = (bt_at_ptt(&bt) ? BT_AT_KEY_PTT : 0u) | (bt_at_monitor(&bt) ? BT_AT_KEY_MONITOR : 0u);
#if BT_AT_MIC
	if (bt_at_mic_tick(on, now) && (bt_at_data_uses(&bt) & HAL_BT_USE_PTT) != 0u) {
		keys |= BT_AT_KEY_PTT;
	}
#endif
	unlock();
	if (d.cmd != NULL) {
		// Audio may have gone live since the check above: then not now. What is left is a transmission keyed within
		// the send itself, about 1.5 ms
		if (!quiet() || !send(d.cmd, (uint16_t)strlen(d.cmd))) {
			bt_at_session_unsent(&ses);
		}
	}
	if (hello) {
		const bt_at_part_t m[2] = { { head, BT_AT_SEND_HEADER }, { MIC_ANSWER, sizeof(MIC_ANSWER) - 1u } };
		(void)port->send(m, 2);
	}
#if BT_AT_MIC
	if (on) {
		mic_send(now);
	}
#endif
	if (d.supply >= 0 && d.supply != supply && port->supply != NULL) {
		if (port->supply(d.supply != 0)) {
			supply = d.supply;
		} else {
			supply_want = d.supply;	// keying or audio began since the check: at the next poll that may
		}
	}
#if CONFIG_BT_HOSTLINK
	if (raw_at_due && quiet() && send(raw_at, (uint16_t)strlen(raw_at))) {
		raw_at_due = false;	// in any state: bring-up asks a module that never got set up too
	}
#endif
	if (!on) {
		return 0;
	}
	take_config();
#if CONFIG_BT_AUDIO
	audio_tick(now, on);
#endif
	request(now, q);
#if CONFIG_BT_HOSTLINK
	lock();
	uint8_t k = bt_at_stream_next(&stream, &bt, now, head);
	unlock();
	if (k != 0u) {
		// The chunk is the sender's until its answer (out_busy): sent from where the writer put it
		const bt_at_part_t parts[3] = { { head, k }, { stream.out, stream.out_n }, { "\r\n", 2u } };
		bool ok = port->send(parts, 3);
		lock();
		bt_at_stream_sent(&stream, &bt, ok, now);
		unlock();
	}
#endif
	return keys;
}

#if BT_AT_MIC
static void hal_mic_view(const hal_bt_mic_view_t *v)
{
	lock();
	bt_at_mic_view(v);
	unlock();
}

static uint8_t hal_mic_setting(uint8_t *value)
{
	lock();
	uint8_t what = bt_at_mic_setting(value);
	unlock();
	return what;
}

static void hal_mic_zone(uint8_t index, const char *name, uint8_t size)
{
	lock();
	bt_at_mic_zone(index, name, size);
	unlock();
}

static void hal_mic_fix(const hal_bt_mic_fix_t *f)
{
	lock();
	bt_at_mic_fix(f);
	unlock();
}

static void hal_mic_off(void)
{
	lock();
	bt_at_mic_off();
	unlock();
}

#if CONFIG_BT01_RF
static void hal_mic_rf_frame(const uint8_t *f, uint16_t n)
{
	lock();
	bt_at_mic_rf_frame(f, n);
	unlock();
}

static uint16_t hal_mic_rf_take(uint32_t *arg)
{
	lock();
	uint16_t w = bt_at_mic_rf_take(arg);
	unlock();
	return w;
}

static bool hal_mic_rf_free(void)
{
	return bt_at_mic_rf_free();
}
#endif

uint8_t bt_at_dev_mic_key(void)
{
	return (bt_at_data_uses(&bt) & HAL_BT_USE_PTT) != 0u ? bt_at_mic_key() : 0u;
}
#endif

int8_t bt_at_dev_detents(void)
{
	lock();
	int8_t d = bt_at_detents(&bt);
	bool keys = (bt_at_data_uses(&bt) & HAL_BT_USE_PTT) != 0u;
	unlock();
	return bt_at_session_on(&ses) && keys ? d : 0;
}

// Single byte reads, no lock
bool bt_at_dev_linked(void)
{
	return bt_at_session_on(&ses) && bt_at_linked(&bt);
}

bool bt_at_dev_audio_out(void)
{
#if CONFIG_BT_AUDIO
	return audio_out;
#else
	return false;
#endif
}

static const char *const state_names[] = { "probe", "cut", "boot", "none", "setup", "on", "off", "wake", "hello" };

void bt_at_dev_diag(bt_at_dev_diag_t *d)
{
	memset(d, 0, sizeof(*d));
	d->state = port == NULL ? "wait" : ses.state < sizeof(state_names) / sizeof(state_names[0]) ?
		   state_names[ses.state] : "?";
	d->module = bt.module_ver;
	d->board = bt.board_ver;
	d->aprs = bt.aprs_frames;
	d->aprs_bad = bt.aprs_bad;
	d->restarts = ses.restarted;
#if CONFIG_BT_HOSTLINK
	d->in = stream.n_in;
	d->out = stream.n_out;
	d->chunks = stream.chunks;
	d->refused = stream.refused;
	d->drops = stream.drops;
#endif
}

// --- board.bt ---

static void hal_status(hal_bt_status_t *st)
{
	memset(st, 0, sizeof(*st));
	if (port == NULL) {
		return;
	}
	lock();
	switch ((bt_at_state_t)ses.state) {
	case BT_AT_S_ABSENT: st->state = HAL_BT_ABSENT; break;
	case BT_AT_S_ON: st->state = HAL_BT_ON; break;
	case BT_AT_S_OFF: st->state = HAL_BT_OFF; break;
	default: st->state = bt.present || !ses.restarted ? HAL_BT_STARTING : HAL_BT_ABSENT; break;
	}
	st->present = bt.present;
	st->scanning = bt.scanning;
	st->ptt = bt_at_ptt(&bt);
	st->audio = bt.audio;
	st->links = (uint8_t)(bt.links + (bt.data_link ? 1u : 0u));
	st->link_gen = bt.link_gen;
	st->key = bt.key;
	st->keys = bt.key_events;
	st->lines = bt.lines;
	st->errors = bt.errors;
	st->name_default = strncmp(bt.name, BT_AT_NAME_DEFAULT, sizeof(BT_AT_NAME_DEFAULT) - 1u) == 0;
#if CONFIG_BT_HOSTLINK
	st->raw_seq = raw_seq;
#endif
	memcpy(st->module, bt.module_ver, sizeof(st->module) < sizeof(bt.module_ver) ? sizeof(st->module) :
	       sizeof(bt.module_ver));
	st->module[sizeof(st->module) - 1u] = '\0';
	memcpy(st->name, bt.name, sizeof(st->name));
	memcpy(st->pin, bt.pin, sizeof(st->pin));
	memcpy(st->ptt_batt, bt.ptt_batt, sizeof(st->ptt_batt));
	unlock();
}

static uint8_t hal_peers(uint8_t list, uint8_t first, hal_bt_peer_t *out, uint8_t max)
{
	if (port == NULL) {
		return 0;
	}
	lock();
	const bt_at_peer_t *src = list == HAL_BT_LINKED ? bt.linked : bt.scan;
	uint8_t all = list == HAL_BT_LINKED ? bt.links : bt.scan_n, n = 0;
	for (uint8_t i = first; i < all && n < max; i++) {
		out[n++] = src[i];
	}
	if (list == HAL_BT_LINKED && bt.data_link && n < max && first <= all &&
	    (bt.data_kind != HAL_BT_KIND_OTHER || !bt_at_addr_zero(bt.data_addr))) {
		// The serial data link: its address when +CONN named it, its kind from its first payloads (unknown before:
		// never a guess the paired list would keep)
		memset(&out[n], 0, sizeof(out[n]));
		memcpy(out[n].addr, bt.data_addr, 6);
		out[n].uses = bt.data_uses;
		out[n++].kind = bt.data_kind;
	}
	unlock();
	return n;
}

static void hal_config(const hal_bt_config_t *c)
{
	cfg = *c;
	cfg_new = true;
}

static bool hal_scan(bool ptt_button)
{
	if (!bt_at_session_on(&ses)) {
		return false;
	}
	if (ptt_button) {
		bt_at_ctl_ask(&ctl, BT_AT_DO_LESCAN);
	} else {
		bt_at_ctl_ask(&ctl, BT_AT_DO_DISC);	// the module scans with no classic link up
		bt_at_ctl_ask(&ctl, BT_AT_DO_SCAN);
	}
	return true;
}

static bool hal_connect(const hal_bt_peer_t *p)
{
	if (!bt_at_session_on(&ses)) {
		return false;
	}
	if (p->kind == HAL_BT_KIND_PTT) {
		bt_at_ctl_ask(&ctl, BT_AT_DO_LESCAN);	// the module links the button it finds
		return true;
	}
	memcpy(ctl.addr, p->addr, 6);
	bt_at_ctl_ask(&ctl, BT_AT_DO_CONN);
	return true;
}

static bool hal_disconnect(const hal_bt_peer_t *p)
{
	if (!bt_at_session_on(&ses)) {
		return false;
	}
	if (p == NULL || p->kind == HAL_BT_KIND_PTT) {
		bt_at_ctl_ask(&ctl, BT_AT_DO_LEDISC);
	}
	if (p == NULL || p->kind != HAL_BT_KIND_PTT) {
		bt_at_ctl_ask(&ctl, BT_AT_DO_DISC);
	}
	return true;
}

static bool hal_set_name(const char *name)
{
	size_t n = strlen(name);
	if (!bt_at_session_on(&ses) || n == 0u || n > HAL_BT_NAME_MAX || strchr(name, '"') != NULL) {
		return false;
	}
	lock();
	memcpy(bt.name, name, n + 1u);	// sent from here, then read back
	unlock();
	bt_at_ctl_ask(&ctl, BT_AT_DO_LENAME);
	bt_at_ctl_ask(&ctl, BT_AT_DO_DNAME);
	bt_at_ctl_ask(&ctl, BT_AT_DO_NAME_Q);
	return true;
}

static bool hal_set_pin(const char *pin)
{
	size_t n = strlen(pin);
	if (!bt_at_session_on(&ses) || (n != 4u && n != 6u)) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (pin[i] < '0' || pin[i] > '9') {
			return false;
		}
	}
	lock();
	memcpy(bt.pin, pin, n + 1u);
	unlock();
	bt_at_ctl_ask(&ctl, BT_AT_DO_PIN);
	bt_at_ctl_ask(&ctl, BT_AT_DO_PIN_Q);
	return true;
}

static bool hal_allow(const uint8_t addr[6], uint8_t uses)
{
	if (port == NULL) {
		return false;
	}
	lock();
	bool ok = bt_at_allow(&bt, addr, uses);
	unlock();
	return ok;
}

#if CONFIG_BT_HOSTLINK
// The serial data link for the host link task (its second port). The key scan moves the bytes
static bool st_start(void)
{
	return true;
}

static bool st_connected(void)
{
	return host_ok() && bt_at_dev_linked();
}

static size_t st_read(uint8_t *buf, size_t max)
{
	return bt_at_stream_read(&stream, buf, max);
}

static bool st_wait_rx(uint32_t timeout_ms)
{
	(void)timeout_ms;	// polled between the host port's waits
	return bt_at_stream_has_rx(&stream);
}

// Into the chunk, waiting while one is out (the module's answer, BT_AT_SEND_WAIT_MS at most a chunk). Without a link,
// or once a send is refused, the rest is dropped
#define WRITE_WAIT_MS		2000u
static size_t st_write(const uint8_t *buf, size_t len)
{
	size_t done = 0;
	uint32_t t0 = hal_millis();
	lock();
	uint8_t refused = stream.refused_gen;
	unlock();
	while (done < len && host_ok() && bt_at_dev_linked() && hal_millis() - t0 < WRITE_WAIT_MS) {
		lock();
		size_t n = stream.refused_gen == refused ? bt_at_stream_write(&stream, buf + done, len - done) : len - done;
		unlock();
		done += n;
		if (n == 0u) {
			hal_delay_ms(1);
		}
	}
	return len;
}

static bool hal_at(const char *line)
{
	size_t n = strlen(line);
	if (port == NULL || raw_at_due || n < 2u || n > BT_AT_CTL_LINE - 3u) {
		return false;
	}
	memcpy(raw_at, line, n);
	raw_at[n] = '\r';
	raw_at[n + 1u] = '\n';
	raw_at[n + 2u] = '\0';
	raw_at_due = true;
	return true;
}

static bool hal_raw(uint32_t seq, char *out, size_t cap)
{
	lock();
	bool ok = cap > 0u && seq < raw_seq && raw_seq - seq <= RAW_LINES;
	if (ok) {
		size_t n = strlen(raw_log[seq % RAW_LINES]);
		n = n < cap - 1u ? n : cap - 1u;
		memcpy(out, raw_log[seq % RAW_LINES], n);
		out[n] = '\0';
	}
	unlock();
	return ok;
}

static const hal_stream_t bt_stream = {
	.start = st_start,
	.connected = st_connected,
	.read = st_read,
	.wait_rx = st_wait_rx,
	.write = st_write,
	.reattach = NULL,
};
#endif

const hal_bt_t bt_at_dev_hal = {
	.status = hal_status,
	.peers = hal_peers,
	.config = hal_config,
	.scan = hal_scan,
	.connect = hal_connect,
	.disconnect = hal_disconnect,
	.set_name = hal_set_name,
	.set_pin = hal_set_pin,
	.allow = hal_allow,
#if BT_AT_MIC
	.mic_view = hal_mic_view,
	.mic_setting = hal_mic_setting,
	.mic_zone = hal_mic_zone,
	.mic_fix = hal_mic_fix,
	.mic_off = hal_mic_off,
#if CONFIG_BT01_RF
	.mic_rf_frame = hal_mic_rf_frame,
	.mic_rf_take = hal_mic_rf_take,
	.mic_rf_free = hal_mic_rf_free,
#endif
#endif
#if CONFIG_BT_HOSTLINK
	.stream = &bt_stream,
	.at = hal_at,
	.raw = hal_raw,
#endif
};
#endif

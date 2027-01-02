// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's Bluetooth module (see bt_dev.h): the device layer over the port's command set. Everything module-side
// runs in the key scan's task: the session, the requests and the sends. Other tasks only queue requests and read
// copies taken under the port's lock
#include "config.h"
#if CONFIG_BT
#include <string.h>
#include "bt_dev.h"
#if CONFIG_BT_HOSTLINK
#include "bt_stream.h"
#endif
#include "bt_spkmic.h"
#include "hal_time.h"

// The hand mic and the phone app ask "+BT MIC" on the data link and take this answer as a radio being there
#define MIC_ANSWER		"+RADIO OK"
#define CS			(port->cmdset)

// The board's (bt_dev.h): a constant the link resolves, so calls through it and its command set go direct
static const bt_port_t *const port = &bt_port;
static bool started;		// bt_dev_init ran
static bt_t bt;
static bt_session_t ses;
// One line out at a time waiting for the module's OK or ERR: a command, or a data send the command set has answered.
// The answer names no line, so a second line out would take the first's (an ERR would end the data link). Key scan
// task only
static bool gate_on;
static bool gate_data;			// the line out is a data send (bt.send_wait)
static uint8_t gate_mark;		// the parser's reply count before it went out
static uint32_t gate_ms;		// when it went out
static uint8_t data_mark;		// the reply count at the last data_ready (a static: the key scan's stack is short)
#if CONFIG_BT_HOSTLINK
#define BT_DATA_GONE_MS		10000u	// a data link known only by its address: gone after this without a payload
static volatile uint32_t data_seen_ms;	// data_link last seen up (the key scan's poll)
#endif
static uint8_t was_state = 0xFFu;	// the session's state at the last poll
static int8_t supply = 1;		// what port->supply last set (the command set's init says: -1 unknown)
static int8_t supply_want = -1;		// a supply change the session asked for, not applied yet (-1: none)
static volatile hal_bt_config_t cfg = { .on = true, .mic_gain = HAL_BT_GAIN_DEFAULT, .spk_gain = HAL_BT_GAIN_DEFAULT };
static volatile bool cfg_new = true;	// cfg changed since the poll took it
#if CONFIG_BT_AUDIO
static uint32_t audio_ms;		// the last time the radio's audio was live
static uint8_t routed = BT_ROUTE_NONE;
static volatile bool audio_out;	// a linked device plays the received audio
#endif
#if CONFIG_BT_HOSTLINK
static bt_stream_t stream;
// The raw log for bring-up: the last lines to and from the module (the parser's view of them), and one line the
// debug link asked to send
#define RAW_LINES	8u
#define RAW_LEN		48u
static char raw_log[RAW_LINES][RAW_LEN];
static volatile uint32_t raw_seq;
static char raw_at[BT_CTL_LINE];
static volatile bool raw_at_due;

static void bt_raw_put(const char *pre, const char *s, size_t n)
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

// Straight into the log line, no copy on the stack: it runs in the key scan's deepest frame (mic_send)
static void bt_raw_hex(const char *pre, const uint8_t *p, size_t n)
{
	static const char hex[] = "0123456789ABCDEF";
	char *d = raw_log[raw_seq % RAW_LINES];
	size_t k = strlen(pre);
	memcpy(d, pre, k);
	for (size_t i = 0; i < n && k + 2u < RAW_LEN; i++) {
		d[k++] = hex[p[i] >> 4];
		d[k++] = hex[p[i] & 15u];
	}
	d[k] = '\0';
	raw_seq++;
}
#endif

static void lock(void)
{
	bt_dev_task_lock();
	if (port->lock != NULL) {
		port->lock();
	}
}

static void unlock(void)
{
	if (port->unlock != NULL) {
		port->unlock();
	}
	bt_dev_task_unlock();
}

static bool quiet(void)
{
	return port->quiet == NULL || port->quiet();
}

// Under lock: the gate opens on an answer, or once the line's wait is over (a lost answer: a data send no longer
// waits for it either)
static __attribute__((noinline)) void gate_check(uint32_t now)
{
	if (!gate_on) {
		return;
	}
	if (bt.replies != gate_mark) {
		gate_on = false;
	} else if (now - gate_ms >= (gate_data ? BT_SEND_WAIT_MS : BT_REPLY_MS)) {
		gate_on = false;
		if (gate_data) {
			bt.send_wait = false;
		}
	}
}

// A line went out (now): mark the reply count read before it was sent, so an answer that came during the send counts.
// noinline, and the time read here: the key scan's deepest frame keeps nothing across its send
static __attribute__((noinline)) void gate_take(uint8_t mark, bool data)
{
	gate_on = true;
	gate_data = data;
	gate_mark = mark;
	gate_ms = hal_millis();
}

// Under lock: whether a payload can go to the peer now (BT_DATA_*)
static uint8_t data_ready(void)
{
	gate_check(hal_millis());
	if (gate_on) {
		return BT_DATA_LATER;
	}
	data_mark = bt.replies;
	return CS->data_ready != NULL ? CS->data_ready(&bt) : BT_DATA_OK;
}

// Under lock: a payload's header into head (BT_DATA_HEAD), its length; none without the op (the payload goes raw)
static uint8_t data_head(uint8_t to, uint16_t n, char *head)
{
	return CS->data_head != NULL ? CS->data_head(&bt, to, n, head) : 0u;
}

// A payload to the peer: the command set's header (h bytes, none for 0), the bytes and its trailer as one send. noinline:
// the parts take no room in the speaker mic's frame, which holds the payload
static __attribute__((noinline)) bool send_data(const char *head, uint8_t h, const void *p, uint16_t n, const char *tail)
{
	bt_part_t parts[BT_PARTS_MAX];
	uint8_t k = 0;
	if (h != 0u) {
		parts[k++] = (bt_part_t){ head, h };
	}
	parts[k++] = (bt_part_t){ p, n };
	if (tail != NULL) {
		parts[k++] = (bt_part_t){ tail, (uint16_t)strlen(tail) };
	}
	return port->send(parts, k);
}

// A data send after data_ready and data_head: gated while the command set waits for its answer
static inline __attribute__((always_inline)) bool data_send(const char *head, uint8_t h, const void *p, uint16_t n,
							  const char *tail)
{
	bool ok = send_data(head, h, p, n, tail);
	if (ok && bt.send_wait) {
		gate_take(data_mark, true);
	}
	return ok;
}

#if BT_SPKMIC
// The microphone's next payload, if one is due. noinline: the payload sits on the stack only while it goes out, never
// in the key scan's deepest frame (RAM is short on some radios)
static void __attribute__((noinline)) mic_send(uint32_t now)
{
	uint8_t out[BT_SPKMIC_OUT];
	char head[BT_DATA_HEAD];
	uint8_t h = 0;
	lock();
	uint16_t n = data_ready() == BT_DATA_OK ? bt_spkmic_next(bt.send_wait, bt.module_ver, now, out) : 0u;
	if (n != 0u) {
		h = data_head(BT_TO_MIC, n, head);
#if CONFIG_BT_HOSTLINK
		bt_raw_hex("< ", out, n);	// what goes to the microphone, beside what comes from it
#endif
	}
	unlock();
	if (n != 0u) {
		(void)data_send(head, h, out, n, CS->mic_end);
	}
}
#endif

#if CONFIG_BT_HOSTLINK
// The host link: the user's Computer link, and a data link whose device was allowed it
static bool host_ok(void)
{
	return cfg.host_link && (bt_host_uses(&bt) & HAL_BT_USE_HOST) != 0u;
}

// A payload byte for the host link: its own payload's rights, by the tunnel it came in
static void bt_dev_data_byte(uint8_t c)
{
	if (cfg.host_link && (bt_data_uses(&bt) & HAL_BT_USE_HOST) != 0u) {
		bt_stream_put(&stream, c);
	}
}
#endif

void bt_dev_init(void)
{
	started = true;
	bt_init(&bt);
#if BT_SPKMIC
	bt.mic_bin = bt_spkmic_payload;
	bt_spkmic_init();
#endif
#if CONFIG_BT_HOSTLINK
	bt_stream_init(&stream);
	stream.cut_a55a = port->no_a55a;
	bt.data_byte = bt_dev_data_byte;
#endif
	supply = CS->init(&ses, &bt, port->detect == NULL || port->detect(), cfg.on, port->steps, hal_millis());
}

// Bytes were lost (bt_lost): the speaker mic's own PTT goes at once, before any byte after the loss is read
static void bt_dev_mic_lost(void)
{
	if (bt.mic_lost) {
		bt.mic_lost = false;
#if BT_SPKMIC
		bt_spkmic_lost();
#endif
	}
}

void bt_dev_byte(uint8_t c)
{
	uint32_t t = hal_millis();
	bt_skip_quiet(&bt, t);
	if (bt.frame_gap && CS->stall != NULL) {
		CS->stall(&bt, t);	// the frame ended in the quiet before this byte
	}
	bt_dev_mic_lost();
#if CONFIG_BT_HOSTLINK
	uint32_t lines = bt.lines;
	bt.mic_end = false;
	CS->byte(&bt, c);
	if (bt.lines != lines) {
		bt_raw_put("", bt.line, strlen(bt.line));	// a whole line: the parser keeps its text until the next byte
	} else if (bt.mic_end) {
		// a whole speaker mic payload, in hex: its binary frames
		bt_raw_hex("= ", (const uint8_t *)bt.line, bt.payload < BT_LINE_KEEP ? bt.payload : BT_LINE_KEEP);
	}
#else
	CS->byte(&bt, c);
#endif
	bt_dev_mic_lost();
	bt_skip_mark(&bt, t);
}

// A command line out to the module, framed by the command set (the raw log keeps the line, not its framing)
static bool send(const char *line, uint16_t n)
{
	bt_part_t parts[BT_PARTS_MAX] = { { line, n } };
	uint8_t k = 1;
	if (CS->frame != NULL) {
		lock();
		k = CS->frame(&bt, line, n, parts);
		unlock();
	}
	bool ok = port->send(parts, k);
#if CONFIG_BT_HOSTLINK
	if (ok) {
		lock();
		bt_raw_put("> ", line, n);
		unlock();
	}
#endif
	return ok;
}

void bt_dev_error(void)
{
	if (CS->error != NULL) {
		CS->error(&bt);
	} else {
		bt_error(&bt);
	}
	bt_dev_mic_lost();
	bt_skip_mark(&bt, hal_millis());
}

// A request to the command set, under the lock
static bool ask(uint8_t what, const hal_bt_peer_t *p, uint8_t v)
{
	lock();
	bool ok = CS->ask(&bt, what, p, v);
	unlock();
	return ok;
}

static bool lacks(uint8_t cap)
{
	return (CS->lacks & cap) != 0u;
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
		(void)ask(BT_ASK_MIC_LEVEL, NULL, port->mic_gains[cfg.mic_gain]);
	}
	if (port->spk_gains != NULL && cfg.spk_gain < HAL_BT_GAIN_LEVELS) {
		(void)ask(BT_ASK_SPK_LEVEL, NULL, port->spk_gains[cfg.spk_gain]);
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
		const bt_kind_t *k = &bt_kinds[bt.linked[i].kind < HAL_BT_KIND_COUNT ? bt.linked[i].kind : 0];
		mic = mic || k->audio_in;
		spk = spk || k->audio_out;
	}
	audio_out = spk;
	uint8_t radio = port->radio_audio != NULL ? port->radio_audio() : BT_RADIO_IDLE;
	if (radio != BT_RADIO_IDLE) {
		audio_ms = now;
	}
	uint8_t want = bt_audio_want(radio, mic, spk, now - audio_ms);
	(void)CS->ask(&bt, BT_ASK_AUDIO, NULL, want);	// one byte the request builder reads
	uint8_t path = (want & BT_AUDIO_MIC) != 0u ? BT_ROUTE_TX : (want & BT_AUDIO_SPK) != 0u ? BT_ROUTE_RX : BT_ROUTE_NONE;
	if (CS->audio_by_module) {
		// The module opens its audio link itself: the path follows that link, not the radio's audio
		path = !bt.audio || !(mic || spk) ? BT_ROUTE_NONE : radio == BT_RADIO_TX ? BT_ROUTE_TX : BT_ROUTE_RX;
	}
	if (path != routed && port->route != NULL) {
		port->route(path, cfg.local_speaker);
	}
	routed = path;
}
#endif

// A request line, one at a time: after the module's answer to the one before, or BT_REPLY_MS. While audio is live
// (not quiet) only the audio switches go: the radio's own transmission or received audio is what opens the path
static void request(uint32_t now, bool q)
{
	char line[BT_CTL_LINE];
	lock();
	gate_check(hal_millis());	// not now: a line earlier in this poll went out after it
	uint8_t mark = bt.replies;
	uint8_t n = gate_on ? 0u : CS->request(&bt, line, !q);
	unlock();
	if (n == 0u) {
		return;
	}
	if (!send(line, n)) {
		return;		// lost: the user asks again (a scan, a connect), the audio path is sent again below
	}
	gate_take(mark, false);
}

// A command line of the session's or the debug link's, through the gate; false: not now
static bool command(const char *line, uint32_t now)
{
	lock();
	gate_check(hal_millis());	// not now: a line earlier in this poll went out after it
	bool open = !gate_on;
	uint8_t mark = bt.replies;
	unlock();
	if (!open || !send(line, (uint16_t)strlen(line))) {
		return false;
	}
	gate_take(mark, false);
	return true;
}

#if CONFIG_BT_HOSTLINK
// The host stream's chunk, if one is due and the link takes it
static void stream_send(uint32_t now)
{
	char head[BT_DATA_HEAD];
	uint8_t h = 0;
	lock();
	bool due = bt_stream_next(&stream, &bt, now);
	if (due) {
		uint8_t r = data_ready();
		if (r != BT_DATA_OK) {
			due = false;
			if (r == BT_DATA_NONE) {
				bt_stream_refuse(&stream);
			} else {
				stream.out_busy = false;	// the writer may go on filling it meanwhile
			}
		} else {
			h = data_head(BT_TO_REPLY, stream.out_n, head);
		}
	}
	unlock();
	if (due) {
		// The chunk is the sender's until its answer (out_busy): sent from where the writer put it
		bool ok = data_send(head, h, stream.out, stream.out_n, CS->reply_end);
		lock();
		bt_stream_sent(&stream, &bt, ok, now);
		unlock();
	}
}
#endif

uint8_t bt_dev_poll(uint32_t now)
{
	if (!started) {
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
	bool tick = bt_session_may(&ses, q, now) && supply_want < 0;
	bt_do_t d = { NULL, -1 };
	char head[BT_DATA_HEAD];
	uint8_t h = 0;
	lock();
	if (CS->stall != NULL) {
		CS->stall(&bt, now);
	} else {
		bt_stall(&bt, now);
	}
	bt_dev_mic_lost();
	if (tick) {
		d = CS->tick(&ses, &bt, cfg.on, cfg.has_paired, now);
	}
	bool on = bt_session_on(&ses);
	if (!on && ses.state != BT_S_SETUP) {
		// Off: nothing held over. Not in its set-up, where a module may already relink a stored device by itself
		bt_release(&bt);
		bt.links = 0;
		bt_off_list_clear(&bt);
		bt_mic_left(&bt, true);
		bt.data_link = false;
		bt_host_gone(&bt);
		bt.send_wait = false;
		gate_on = false;
		bt.detents = 0;
	}
	if (on && was_state != BT_S_ON) {
		(void)CS->ask(&bt, BT_ASK_SET_UP, NULL, 0);
		cfg_new = true;
	}
	was_state = ses.state;
#if CONFIG_BT_HOSTLINK
	if (bt.data_link) {
		data_seen_ms = now;
	}
#endif
	bool hello = false;
	if (bt.mic_hello) {
		uint8_t r = on ? data_ready() : BT_DATA_NONE;
		hello = r == BT_DATA_OK;
		bt.mic_hello = r == BT_DATA_LATER;	// answered once the link takes it
	}
	// The mic's PTT line, keying at the last poll, holds while a new link waits for its rights, as its binary PTT does
	// (bt_spkmic_tick). Refused, or pressed while the link waits, it is let go: rights given later key nothing
	// without a new press. Its monitor key too
	bool may = (bt_classic_uses(&bt) & HAL_BT_USE_PTT) != 0u;
	bool text = bt.mic_ptt && (may || (bt.mic_held && bt_link_pending(&bt)));
	if (!text) {
		bt.mic_ptt = false;
	}
	if (!may) {
		bt.monitor = false;
	}
	bt.mic_held = text;
	uint8_t keys = ((CS->ptt != NULL ? CS->ptt(&bt) : bt_ptt(&bt)) || text ? BT_KEY_PTT : 0u) |
		       (bt_monitor(&bt) ? BT_KEY_MONITOR : 0u);
#if BT_SPKMIC
	bool mic = on && bt_linked(&bt) && (bt_classic_uses(&bt) & HAL_BT_USE_PTT) != 0u;
	if (mic && bt.mic_open) {
		static const uint8_t open = BT_SPKMIC_ID_OPEN;
		bt_spkmic_payload(&open, 1u, 1u);	// its opening, now that it may
	}
	bt.mic_open = bt.mic_open && !mic && bt_linked(&bt);
	bt.mic_held = bt_spkmic_tick(on && (mic || bt_mic_linked(&bt)), mic, bt_link_pending(&bt), now) || text;
	if (bt.mic_held) {
		keys |= BT_KEY_PTT;
	}
#endif
	unlock();
	if (d.cmd != NULL) {
		// Audio may have gone live since the check above: then not now. What is left is a transmission keyed within
		// the send itself, about 1.5 ms
		if (!quiet() || !command(d.cmd, now)) {
			bt_session_unsent(&ses);
		}
	}
	if (hello) {
		// Its header only now (the command set's send_wait): the session's command may have taken the gate
		// meanwhile, and then the hello is answered at a later poll
		bool later = gate_on;
		lock();
		bt.mic_hello = bt.mic_hello || later;
		if (!later) {
			h = data_head(BT_TO_MIC, (uint16_t)(sizeof(MIC_ANSWER) - 1u), head);
		}
		unlock();
		if (!later) {
			(void)data_send(head, h, MIC_ANSWER, sizeof(MIC_ANSWER) - 1u, CS->mic_end);
		}
	}
#if BT_SPKMIC
	if (mic) {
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
	if (raw_at_due && quiet() && command(raw_at, now)) {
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
	stream_send(now);
#endif
	return keys;
}

#if BT_SPKMIC
static void hal_mic_view(const hal_bt_mic_view_t *v)
{
	lock();
	bt_spkmic_view(v);
	unlock();
}

static uint8_t hal_mic_setting(uint8_t *value)
{
	lock();
	uint8_t what = (bt_classic_uses(&bt) & HAL_BT_USE_PTT) != 0u ? bt_spkmic_setting(value) : HAL_BT_MIC_SET_NONE;
	unlock();
	return what;
}

static void hal_mic_zone(uint8_t index, const char *name, uint8_t size)
{
	lock();
	bt_spkmic_zone(index, name, size);
	unlock();
}

uint8_t bt_dev_mic_key(void)
{
	return (bt_classic_uses(&bt) & HAL_BT_USE_PTT) != 0u ? bt_spkmic_key() : 0u;
}
#endif

int8_t bt_dev_detents(void)
{
	lock();
	int8_t d = bt_detents(&bt);
	bool keys = (bt_classic_uses(&bt) & HAL_BT_USE_PTT) != 0u;
	unlock();
	return bt_session_on(&ses) && keys ? d : 0;
}

// Single byte reads, no lock
bool bt_dev_linked(void)
{
	return bt_session_on(&ses) && bt_linked(&bt);
}

bool bt_dev_audio_out(void)
{
#if CONFIG_BT_AUDIO
	return audio_out;
#else
	return false;
#endif
}

static const char *const state_names[] = { "probe", "cut", "boot", "none", "setup", "on", "off", "wake", "hello" };

void bt_dev_diag(bt_diag_t *d)
{
	memset(d, 0, sizeof(*d));
	d->state = !started ? "wait" : ses.state < sizeof(state_names) / sizeof(state_names[0]) ?
		   state_names[ses.state] : "?";
	d->module = bt.module_ver;
	d->board = "";
	d->restarts = ses.restarted;
	if (started && CS->diag != NULL) {
		CS->diag(d);
	}
#if CONFIG_BT_HOSTLINK
	d->in = stream.n_in;
	d->out = stream.n_out;
	d->chunks = stream.chunks;
	d->refused = stream.refused;
	d->drops = stream.drops;
#endif
}

// --- board.bt ---

static uint8_t hal_lacks(void)
{
	return started ? CS->lacks : 0u;
}

static void hal_status(hal_bt_status_t *st)
{
	memset(st, 0, sizeof(*st));
	if (!started) {
		return;
	}
	lock();
	switch ((bt_session_state_t)ses.state) {
	case BT_S_ABSENT: st->state = HAL_BT_ABSENT; break;
	case BT_S_ON: st->state = HAL_BT_ON; break;
	case BT_S_OFF: st->state = HAL_BT_OFF; break;
	default: st->state = bt.present || !ses.restarted ? HAL_BT_STARTING : HAL_BT_ABSENT; break;
	}
	st->present = bt.present;
	st->scanning = bt.scanning;
	st->ptt = CS->ptt != NULL ? CS->ptt(&bt) : bt_ptt(&bt);
	st->audio = bt.audio;
	st->links = (uint8_t)(bt.links + (bt.data_link ? 1u : 0u));
	st->link_gen = bt.link_gen;
	st->key = bt.key;
	st->keys = bt.key_events;
	st->lines = bt.lines;
	st->errors = bt.errors;
	st->name_default = false;
	for (uint8_t i = 0; i < 2u; i++) {
		const char *d = CS->name_default[i];
		st->name_default |= d != NULL && strncmp(bt.name, d, strlen(d)) == 0;
	}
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
	if (!started) {
		return 0;
	}
	lock();
	const bt_peer_t *src = list == HAL_BT_LINKED ? bt.linked : bt.scan;
	uint8_t all = list == HAL_BT_LINKED ? bt.links : bt.scan_n, n = 0;
	for (uint8_t i = first; i < all && n < max; i++) {
		out[n] = src[i];
		out[n++].flags = 0;	// the driver's own marks (BT_LINK_*)
	}
	if (list == HAL_BT_LINKED && bt.data_link && n < max && first <= all &&
	    (bt.data_kind != HAL_BT_KIND_OTHER || !bt_addr_zero(bt.data_addr))) {
		// The serial data link: its address when the module named it, its kind from its first payloads (unknown
		// before: never a guess the paired list would keep)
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
	if (!bt_session_on(&ses) || (ptt_button && lacks(HAL_BT_CAP_LE))) {
		return false;
	}
	return ask(ptt_button ? BT_ASK_PTT_SEARCH : BT_ASK_SEARCH, NULL, 0);
}

static bool hal_connect(const hal_bt_peer_t *p)
{
	return bt_session_on(&ses) && ask(BT_ASK_CONNECT, p, 0);
}

static bool hal_disconnect(const hal_bt_peer_t *p)
{
	return bt_session_on(&ses) && ask(BT_ASK_DISCONNECT, p, 0);
}

static bool hal_set_name(const char *name)
{
	size_t n = strlen(name);
	if (lacks(HAL_BT_CAP_NAME) || !bt_session_on(&ses) || n == 0u || n > HAL_BT_NAME_MAX ||
	    strchr(name, '"') != NULL) {
		return false;
	}
	lock();
	memcpy(bt.name, name, n + 1u);	// sent from here, then read back
	bool ok = CS->ask(&bt, BT_ASK_NAME, NULL, 0);
	unlock();
	return ok;
}

static bool hal_set_pin(const char *pin)
{
	size_t n = strlen(pin);
	if (lacks(HAL_BT_CAP_PIN) || !bt_session_on(&ses) || (n != 4u && n != 6u)) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (pin[i] < '0' || pin[i] > '9') {
			return false;
		}
	}
	lock();
	memcpy(bt.pin, pin, n + 1u);
	bool ok = CS->ask(&bt, BT_ASK_PIN, NULL, 0);
	unlock();
	return ok;
}

static bool hal_allow(const uint8_t addr[6], uint8_t uses)
{
	if (!started) {
		return false;
	}
	lock();
	bool ok = bt_allow(&bt, addr, uses);
	unlock();
	return ok;
}

#if CONFIG_BT_HOSTLINK
// The serial data link for the host link task (its second port). The key scan moves the bytes
static bool st_start(void)
{
	return true;
}

// A link to the host: its SPP link stays up through a refused send (data_link), which only drops the chunk, for
// BT_DATA_GONE_MS without a payload: a disconnect line the module never sent doesn't hold the host link

static bool st_connected(void)
{
	return host_ok() && bt_session_on(&ses) &&
	       (bt_linked(&bt) || (!bt_addr_zero(bt.data_addr) && hal_millis() - data_seen_ms < BT_DATA_GONE_MS));
}

static size_t st_read(uint8_t *buf, size_t max)
{
	return bt_stream_read(&stream, buf, max);
}

static bool st_wait_rx(uint32_t timeout_ms)
{
	(void)timeout_ms;	// polled between the host port's waits
	return bt_stream_has_rx(&stream);
}

// Into the chunk, waiting while one is out (the module's answer, BT_STREAM_WAIT_MS at most a chunk). Without a link,
// or once a send is refused, the rest is dropped
#define WRITE_WAIT_MS		2000u
static size_t st_write(const uint8_t *buf, size_t len)
{
	size_t done = 0;
	uint32_t t0 = hal_millis();
	lock();
	uint8_t refused = stream.refused_gen;
	unlock();
	while (done < len && host_ok() && bt_dev_linked() && hal_millis() - t0 < WRITE_WAIT_MS) {
		lock();
		size_t n = stream.refused_gen == refused ? bt_stream_write(&stream, buf + done, len - done) : len - done;
		unlock();
		done += n;
		if (n == 0u) {
			hal_delay_ms(1);
		}
	}
	return len;
}

// A line as typed, ended as the command set's lines end (its framing goes on at the send)
static bool hal_at(const char *line)
{
	size_t n = strlen(line);
	if (!started || raw_at_due || n < 2u || n > BT_CTL_LINE - 3u) {
		return false;
	}
	memcpy(raw_at, line, n);
	strcpy(raw_at + n, CS->line_end);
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

const hal_bt_t bt_dev_hal = {
	.status = hal_status,
	.peers = hal_peers,
	.config = hal_config,
	.scan = hal_scan,
	.connect = hal_connect,
	.disconnect = hal_disconnect,
	.set_name = hal_set_name,
	.set_pin = hal_set_pin,
	.allow = hal_allow,
	.lacks = hal_lacks,
#if BT_SPKMIC
	.mic_view = hal_mic_view,
	.mic_setting = hal_mic_setting,
	.mic_zone = hal_mic_zone,
#endif
#if CONFIG_BT_HOSTLINK
	.stream = &bt_stream,
	.at = hal_at,
	.raw = hal_raw,
#endif
};
#endif

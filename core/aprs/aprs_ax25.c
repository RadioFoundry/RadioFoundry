// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS on FM (aprs.h, aprs_int.h): APRS's side of AX.25, a source of the packet layer (core/packet). Who we are (the
// callsign), our packets (position, status, messages with acks), the host's frames in APRS mode and APRS-IS lines on
// the host port, and what is heard (station list, messages to us, digipeater, iGate). The layer queues and sends the
// frames and runs the receive path. Built with CONFIG_APRS_AFSK; the engine (aprs.c) calls in through the aprs_ax25_*
// functions.
#include "config.h"
#if CONFIG_APRS_AFSK
#include <string.h>
#include "aprs/aprs_int.h"
#include "packet/kiss.h"
#include "board.h"
#include "settings/settings.h"

// How APRS's frames go (the packet layer's source settings): CSMA on the APRS frequency after the receiver settles
#define APRS_SETTLE_MS		50	// the receiver settles on the APRS frequency before the first carrier check
#define APRS_SLOT_MS		100	// CSMA slot time
#define APRS_PERSIST		63	// p = (63 + 1) / 256 per clear slot
#define RF_TRIES	3		// a frame given up after this many failed transmissions
#define RF_RETRY_MS	15000u		// after a failed transmission
// A heard station's position older than this is dropped: other packets keep the entry, and its age would wrap at
// 2^32 ms (49.7 days)
#define STATION_POS_MS	(24u * 3600000u)
#define HOST_BURST	3		// KISS frames from the host: a burst of 3, then one per HOST_REFILL_MS
#define HOST_REFILL_MS	10000u
#define MSG_RETRY_MS	30000u		// message retries at 30, 60, 120 s
#define MSG_DUP_MS	30000u
#define IDENT_CHECK_MS	5000u

static uint8_t rf_block(void);

// KISS packet mode (packet.md 5): the KISS setting on with its mode Packet, in a build with the TNC: the host port and
// the air are the TNC's
static inline bool packet_on(void)
{
	return CONFIG_PACKET_TNC && aprs_s.cfg.kiss && aprs_s.cfg.packet;
}

// --- Configuration ---

static const uint32_t region_hz[APRS_REGION_COUNT] = {
	144390000u, 144800000u, 145175000u, 144575000u, 144660000u, 144640000u, 0u,
};
static const char *const region_names[APRS_REGION_COUNT] = { "N America", "Europe", "Australia", "New Zealand",
							      "Japan", "China", "Custom" };
static const char *const path_texts[APRS_PATH_COUNT] = { "", "WIDE1-1", "WIDE1-1,WIDE2-1", "WIDE2-1", "WIDE2-2" };

uint32_t aprs_region_hz(uint8_t region)
{
	return region < APRS_REGION_COUNT ? region_hz[region] : 0u;
}

const char *aprs_region_name(uint8_t region)
{
	return region < APRS_REGION_COUNT ? region_names[region] : "?";
}

const char *aprs_path_text(uint8_t path)
{
	return path < APRS_PATH_COUNT ? path_texts[path] : "";
}

uint32_t aprs_cfg_freq(const aprs_cfg_t *c)
{
	return c->region == APRS_REGION_CUSTOM ? c->freq_hz : aprs_region_hz(c->region);
}

bool aprs_amateur_hz(uint32_t hz)
{
	return packet_amateur_hz(hz);
}

static bool call_ok(const char *call, size_t max)
{
	size_t n = strlen(call);
	bool digit = false, letter = false;
	if (n < 3 || n > max || strcmp(call, "N0CALL") == 0 || strcmp(call, "NOCALL") == 0) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		char c = call[i];
		if (c >= '0' && c <= '9') {
			digit = digit || i > 0;
		} else if (c >= 'A' && c <= 'Z') {
			letter = true;
		} else {
			return false;
		}
	}
	return digit && letter;
}

bool aprs_callsign_ok(const char *call)
{
	return call_ok(call, AX25_CALL_LEN);
}

// The codeplug record's two path entries as an aprs_path_t, APRS_PATH_COUNT for a path we don't offer
static uint8_t path_from_codeplug(const codeplug_aprs_t *cp)
{
	char t[sizeof(cp->path[0]) * 2u + 1u];
	strcpy(t, cp->path[0]);
	if (cp->path[1][0] != '\0') {
		if (t[0] == '\0') {
			return APRS_PATH_COUNT;
		}
		strcat(t, ",");
		strcat(t, cp->path[1]);
	}
	for (uint8_t i = 0; i < APRS_PATH_COUNT; i++) {
		if (strcmp(t, path_texts[i]) == 0) {
			return i;
		}
	}
	return APRS_PATH_COUNT;
}

// A path or SSID in the codeplug we haven't taken yet (a CPS wrote it) replaces ours: they live in both places and the
// last one changed wins (aprs.md 11). Outside the lock. noinline: inlined, its frame sits under the codeplug read in
// aprs_ax25_identity, the start-up task's deepest path
static void __attribute__((noinline)) take_codeplug(const settings_t *st, const codeplug_aprs_t *cp)
{
	uint8_t path = path_from_codeplug(cp);
	bool new_path = path < APRS_PATH_COUNT && settings_aprs_cp_path(st) != path + 1u;
	bool new_ssid = cp->ssid <= 15 && settings_aprs_cp_ssid(st) != cp->ssid + 1u;
	// None taken yet (a record from before the marker) and the codeplug says 0: most likely a byte no CPS user ever set,
	// and taking it would drop our SSID from every packet. Mark it taken and keep ours; a later CPS write of another
	// SSID is taken as usual, and 0 can still be set on the radio
	bool keep_ssid = new_ssid && cp->ssid == 0 && settings_aprs_cp_ssid(st) == 0;
	// A frequency becomes the region that has it, else Custom; one outside the ham bands is taken too, and the page
	// says why nothing is sent
	uint8_t mark = cp->tx_hz != 0 ? settings_aprs_freq_mark(cp->tx_hz) : SETTINGS_APRS_FREQ_EMPTY;
	// The first look (aprs.md 11): the record's frequency may be a revert channel no one meant for APRS, so the radio
	// keeps its own, the default region too, and marks the record's, or that it has none. A later change is taken
	bool keep_freq = (st->cp_flags & SETTINGS_CP_APRS_FREQ) == 0;
	bool new_freq = keep_freq || (cp->tx_hz != 0 && st->aprs_cp_freq != mark);
	uint8_t region = APRS_REGION_CUSTOM;
	for (uint8_t r = 0; r < APRS_REGION_CUSTOM; r++) {
		if (region_hz[r] == cp->tx_hz) {
			region = r;
		}
	}
	if (!new_path && !new_ssid && !new_freq) {
		return;
	}
	settings_t *s = settings_begin();
	if (s->aprs_stored != 1) {
		aprs_cfg_store_defaults(s);	// so they can be stored
	}
	if (new_path) {
		s->aprs_path = path;
		settings_set_aprs_cp_path(s, (uint8_t)(path + 1u));
	}
	if (new_ssid) {
		if (!keep_ssid) {
			s->aprs_ssid = cp->ssid;
		}
		settings_set_aprs_cp_ssid(s, (uint8_t)(cp->ssid + 1u));
	}
	if (new_freq) {
		if (!keep_freq) {
			s->aprs_region = region;
			if (region == APRS_REGION_CUSTOM) {
				s->aprs_freq_hz = cp->tx_hz;
			}
		}
		settings_set_aprs_cp_freq(s, mark);
	}
	settings_end(aprs_s.now);
	LOCK();
	if (new_freq && !keep_freq) {
		aprs_s.cfg.region = region;
		if (region == APRS_REGION_CUSTOM) {
			aprs_s.cfg.freq_hz = cp->tx_hz;
		}
		aprs_s.block = rf_block();
	}
	if (new_path) {
		aprs_s.cfg.path = path;
	}
	if (new_ssid && !keep_ssid) {
		aprs_s.cfg.ssid = cp->ssid;
		if (aprs_s.me_ok) {
			aprs_s.me.ssid = cp->ssid;
		}
	}
	aprs_changed();
	UNLOCK();
}

// One write of the path, the SSID and the frequency into record 1 (only what differs), taken as seen when it lands
static bool write_codeplug(uint8_t path, uint8_t ssid, uint32_t hz)
{
	codeplug_aprs_t cp;
	if (!codeplug_aprs(1, &cp)) {
		return false;
	}
	if (path_from_codeplug(&cp) != path) {
		char p1[16], p2[16];
		const char *t = path_texts[path];
		const char *comma = strchr(t, ',');
		size_t n = comma != NULL ? (size_t)(comma - t) : strlen(t);
		memcpy(p1, t, n);
		p1[n] = '\0';
		strcpy(p2, comma != NULL ? comma + 1 : "");
		if (!codeplug_set_aprs_path(1, p1, p2)) {
			return false;
		}
	}
	if (cp.ssid != ssid && !codeplug_set_aprs_ssid(1, ssid)) {
		return false;
	}
	if (hz >= 1000000000u) {
		hz = 0;		// past the most the record takes (999.99999 MHz): the record keeps its own
	}
	if (hz != 0 && cp.tx_hz != hz && !codeplug_set_aprs_freq(1, hz)) {
		return false;
	}
	settings_t *s = settings_begin();
	settings_set_aprs_cp_path(s, (uint8_t)(path + 1u));
	settings_set_aprs_cp_ssid(s, (uint8_t)(ssid + 1u));
	if (hz != 0) {
		settings_set_aprs_cp_freq(s, settings_aprs_freq_mark(hz));
	}
	settings_end(aprs_s.now);
	return true;
}

bool aprs_to_codeplug(void)
{
	// Between a record write and its marker's, take_codeplug would see a CPS change and take back what was just
	// written over a newer change on the page: it waits for the job (aprs_ax25_identity)
	LOCK();
	aprs_s.cp_writing = true;
	UNLOCK();
	// A change that came while the job waited or ran couldn't post a job of its own: write again until the
	// codeplug holds the path, SSID and frequency in use (a few times at most)
	bool ok = true;
	for (uint8_t tries = 0; tries < 3u; tries++) {
		LOCK();
		uint8_t path = aprs_s.cfg.path < APRS_PATH_COUNT ? aprs_s.cfg.path : APRS_PATH_WIDE1_WIDE2;
		uint8_t ssid = aprs_s.cfg.ssid <= 15 ? aprs_s.cfg.ssid : APRS_SSID_DEFAULT;
		uint32_t hz = aprs_cfg_freq(&aprs_s.cfg);
		UNLOCK();
		if (!write_codeplug(path, ssid, hz)) {
			ok = false;
			break;
		}
		LOCK();
		bool same = aprs_s.cfg.path == path && aprs_s.cfg.ssid == ssid && aprs_cfg_freq(&aprs_s.cfg) == hz;
		UNLOCK();
		if (same) {
			break;
		}
	}
	LOCK();
	aprs_s.cp_writing = false;
	UNLOCK();
	return ok;
}

// Who we are: the debug link's test call, the settings' radio name, the codeplug's callsign; its first word, upper
// case, without an SSID (ours comes from the configuration). Reads storage: outside the lock
void aprs_ax25_identity_from(const settings_t *st)
{
	char name[CODEPLUG_NAME_LEN + 1];
	codeplug_aprs_t cp;
	bool have_cp = codeplug_aprs(1, &cp);
	LOCK();
	memcpy(name, aprs_s.test_call, sizeof(aprs_s.test_call));
	UNLOCK();
	if (name[0] == '\0') {
		memcpy(name, st->radio_name, SETTINGS_NAME_LEN);
		name[SETTINGS_NAME_LEN] = '\0';
	}
	if (name[0] == '\0') {
		codeplug_radio_name(name);
	}
	char call[AX25_CALL_LEN + 1];
	size_t n = 0;
	const char *p = name;
	while (*p == ' ') {
		p++;
	}
	while (p[n] != '\0' && p[n] != ' ' && p[n] != '-' && n < sizeof(call) - 1u) {
		char ch = p[n];
		call[n++] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 'a' + 'A') : ch;
	}
	call[n] = '\0';
	bool long_name = p[n] != '\0' && p[n] != ' ' && p[n] != '-';
	LOCK();
	aprs_s.me_ok = !long_name && aprs_callsign_ok(call);
	memset(&aprs_s.me, 0, sizeof(aprs_s.me));
	if (aprs_s.me_ok) {
		memcpy(aprs_s.me.call, call, n + 1u);
		aprs_s.me.ssid = aprs_s.cfg.ssid;
	}
	aprs_s.comment[0] = '\0';
	if (have_cp) {
		memcpy(aprs_s.comment, cp.comment, sizeof(aprs_s.comment));
	}
	aprs_s.block = rf_block();
	aprs_changed();
	bool writing = aprs_s.cp_writing;
	UNLOCK();
	aprs_s.ident_ms = aprs_s.now;
	if (writing) {
		aprs_ax25_push();
		return;		// the serial stays unseen: the next service tick looks again, after the job
	}
	aprs_s.cp_serial = codeplug_serial();
	if (have_cp) {
		take_codeplug(st, &cp);
	}
	aprs_ax25_push();	// the callsign and what blocks RF, to the packet layer and the TNC at once
}

void aprs_ax25_identity(void)
{
	settings_t st;
	settings_read(&st);
	aprs_ax25_identity_from(&st);
}

// --- Small helpers (lock held) ---

static uint8_t rf_block(void)
{
	uint32_t hz = aprs_cfg_freq(&aprs_s.cfg);
	if (packet_on()) {
		return APRS_PACKET;	// beacons, status, messages, acks, iGate and the digipeater wait (aprs.md 9.2)
	}
	if (!aprs_s.me_ok) {
		return APRS_NO_CALL;
	}
	if (hz == 0) {
		return APRS_NO_FREQ;
	}
	if (!aprs_amateur_hz(hz) || !packet_band_tx(hz)) {
		return APRS_NOT_AMATEUR;
	}
	if (board.afsk == NULL || board.afsk->tx_start == NULL) {
		return APRS_NO_AFSK;
	}
	return APRS_OK;
}

// A frame the packet layer's queue had no room for is lost, except our message: aprs_ax25_service offers it again on
// the next tick, so counting each try would count one message many times. Dedup has already marked a digipeated or
// IS -> RF frame seen, so a repeat in its window is dropped too (aprs.md 6). The queue is the layer's: a frame of any
// source may have filled it
static bool q_refused(bool msg)
{
	if (!msg) {
		aprs_s.v.txq_dropped++;
	}
	return false;
}

// An AX.25 UI frame from us into the packet layer's queue (lock held); path: a comma list or "" / NULL. msg: our
// message, which is tried again (q_refused)
static bool queue_frame(bool msg, const char *path, const char *info, size_t n)
{
	if (!aprs_s.me_ok) {
		return false;
	}
	ax25_frame_t f;
	memset(&f, 0, sizeof(f));
	ax25_addr_parse(APRS_TOCALL, sizeof(APRS_TOCALL) - 1u, &f.dst);
	f.dst.h = true;		// command (AX.25 2.2 6.1.2: C bit set in the destination, clear in the source)
	f.src = aprs_s.me;
	f.src.h = false;
	while (path != NULL && *path != '\0' && f.ndigi < AX25_MAX_DIGIS) {
		const char *e = strchr(path, ',');
		size_t l = e != NULL ? (size_t)(e - path) : strlen(path);
		if (ax25_addr_parse(path, l, &f.digi[f.ndigi])) {
			f.digi[f.ndigi].h = false;
			f.ndigi++;
		}
		path = e != NULL ? e + 1 : NULL;
	}
	f.control = AX25_CONTROL_UI;
	f.pid = AX25_PID_NONE;
	f.info = (const uint8_t *)info;
	f.info_len = (uint16_t)n;
	if (!packet_send_ax25(PACKET_SRC_APRS, &f, aprs_s.now)) {
		return q_refused(msg);	// no room for it
	}
	aprs_changed();
	return true;
}

// A frame as it is (digipeated, from the host) into the queue (lock held)
static bool queue_raw(const uint8_t *frame, size_t n)
{
	if (n == 0 || n > AX25_FRAME_MAX) {
		return false;
	}
	if (!packet_send(PACKET_SRC_APRS, frame, n, aprs_s.now)) {
		return q_refused(false);
	}
	aprs_changed();
	return true;
}

// --- Host output (lock held) ---

// An APRS-IS line to the host helper: SetHardware, 'G', the line
static void host_is_line(const char *line, size_t n)
{
	uint8_t buf[1 + AX25_TNC2_MAX];
	if (n + 1u > sizeof(buf)) {
		return;
	}
	buf[0] = KISS_TAG_IS_LINE;
	memcpy(buf + 1, line, n);
	packet_host_emit(KISS_CMD_SETHW, buf, n + 1u);
}

// Our own packet straight to APRS-IS: "CALL>APRDF?,TCPIP*:info"
static void own_to_is(const char *info, size_t n)
{
	if (!aprs_s.cfg.to_is || !aprs_s.cfg.kiss || !aprs_s.me_ok) {
		return;
	}
	char line[AX25_CALL_LEN + 4 + 20 + AX25_INFO_MAX];
	size_t k = ax25_addr_format(&aprs_s.me, false, line);
	static const char mid[] = ">" APRS_TOCALL ",TCPIP*:";
	if (k + sizeof(mid) - 1u + n > sizeof(line)) {
		return;
	}
	memcpy(line + k, mid, sizeof(mid) - 1u);
	k += sizeof(mid) - 1u;
	memcpy(line + k, info, n);
	host_is_line(line, k + n);
}

// --- Beacons (lock held) ---

static size_t build_beacon(const position_fix_t *f)
{
	aprs_report_t r;
	memset(&r, 0, sizeof(r));
	r.pos.lat = f->lat;
	r.pos.lon = f->lon;
	r.pos.course = f->course == 0xFFFFu ? APRS_COURSE_NONE : (f->course == 0 ? 360u : f->course);
	r.pos.speed_kn = aprs_kmh_to_kn(f->speed_kmh);
	r.pos.alt_m = f->alt_m;
	r.pos.sym_table = aprs_s.cfg.sym_table;
	r.pos.sym_code = aprs_s.cfg.sym_code;
	r.compressed = aprs_s.cfg.compressed;
	r.messaging = aprs_s.cfg.messaging;
	r.ambiguity = aprs_s.cfg.compressed ? 0 : position_ambiguity();
	r.comment = aprs_s.comment;
	return aprs_build_position(&r, aprs_s.info, sizeof(aprs_s.info));
}

static void note_info(size_t n)
{
	size_t k = n < sizeof(aprs_s.v.last_info) - 1u ? n : sizeof(aprs_s.v.last_info) - 1u;
	memcpy(aprs_s.v.last_info, aprs_s.info, k);
	aprs_s.v.last_info[k] = '\0';
}

bool aprs_ax25_beacon(const position_fix_t *f, bool rf)
{
	bool any = false;
	size_t n = build_beacon(f);
	if (n == 0) {
		return false;
	}
	note_info(n);
	if (rf && aprs_s.block == APRS_OK && queue_frame(false, aprs_path_text(aprs_s.cfg.path), aprs_s.info, n)) {
		any = true;
	}
	if (aprs_s.cfg.to_is && aprs_s.cfg.kiss && aprs_s.me_ok) {
		own_to_is(aprs_s.info, n);
		any = true;
	}
	return any;
}

bool aprs_ax25_can_send(void)
{
	return aprs_s.block == APRS_OK || (aprs_s.cfg.to_is && aprs_s.cfg.kiss);
}

#if CONFIG_PACKET_TNC
// The TNC's reason as the APRS page names it
static uint8_t tnc_block(uint8_t b)
{
	static const uint8_t map[] = {
		[PACKET_OK] = APRS_OK, [PACKET_NO_CALL] = APRS_NO_CALL, [PACKET_NO_FREQ] = APRS_NO_FREQ,
		[PACKET_NOT_AMATEUR] = APRS_NOT_AMATEUR, [PACKET_NO_AFSK] = APRS_NO_AFSK, [PACKET_NOT_FM] = APRS_NOT_FM,
		[PACKET_SCANNING] = APRS_SCANNING,
	};
	return b < sizeof(map) ? map[b] : APRS_BUSY;
}
#endif

void aprs_ax25_view(aprs_view_t *v)
{
	// The air and the host port are the packet layer's: its counters, APRS's and the TNC's together
	packet_view_t pv;
	packet_get_view(&pv);
	v->rf_sent = pv.rf_sent;
	v->rf_failed = pv.rf_failed;
	v->rf_busy = pv.rf_busy;
	v->rf_fail = pv.rf_fail;
	v->rf_active = pv.rf_active;
	v->duty_holds = pv.duty_holds;
	v->rx_frames = pv.rx_frames;
	v->rx_bad = pv.rx_bad;
	v->host_in = pv.host_in;
	v->host_out = pv.host_out;
	v->host_dropped = pv.host_dropped;
	v->serial += pv.serial;
#if CONFIG_PACKET_TNC
	packet_tnc_view_t tv;
	packet_tnc_view(&tv);
	v->packet = tv.on;
	v->pk_block = tnc_block(tv.block);
	v->pk_hz = tv.hz;
#endif
	v->block = aprs_s.block;
	v->call[0] = '\0';
	if (aprs_s.me_ok) {
		ax25_addr_format(&aprs_s.me, false, v->call);
	}
	v->stations = 0;
	v->messages = 0;
	v->unread = 0;
#if CONFIG_APRS_RX
	v->stations = aprs_s.nst;
	v->messages = aprs_s.nmsg;
	for (uint8_t i = 0; i < aprs_s.nmsg; i++) {
		v->unread = (uint8_t)(v->unread + (aprs_s.msgs[i].read ? 0u : 1u));
	}
#endif
}

#if CONFIG_APRS_RX
static void rx_sink(const uint8_t *frame, size_t n, uint32_t now_ms);
#endif

void aprs_ax25_push(void)
{
	packet_src_cfg_t c;
	memset(&c, 0, sizeof(c));
	LOCK();
	bool pk = packet_on();
	c.block = aprs_s.block;
	c.hz = aprs_cfg_freq(&aprs_s.cfg);
	c.narrow = aprs_s.cfg.narrow;
	c.level = aprs_s.cfg.level;
	c.power = aprs_s.cfg.power;
	c.txdelay = aprs_s.cfg.txdelay;
	c.settle_ms = APRS_SETTLE_MS;
	c.persist = APRS_PERSIST;
	c.slot_ms = APRS_SLOT_MS;
	c.tries = RF_TRIES;
	c.retry_ms = RF_RETRY_MS;
	bool kiss = aprs_s.cfg.kiss;
#if CONFIG_APRS_RX
	// On the APRS frequency with the receive setting; in packet mode the TNC picks the channel, and UI frames heard
	// there still reach the station list and messages
	uint32_t listen = aprs_s.cfg.rx_on && !pk ? c.hz : 0u;
#endif
#if CONFIG_PACKET_TNC
	packet_tnc_cfg_t t;
	memset(&t, 0, sizeof(t));
	t.on = pk;
	t.rx = aprs_s.cfg.rx_on;
	t.me_ok = aprs_s.me_ok;
	t.me = aprs_s.me;
	t.txdelay = aprs_s.cfg.txdelay;
	t.level = aprs_s.cfg.level;
#endif
	UNLOCK();
	(void)pk;
	packet_src_set(PACKET_SRC_APRS, &c);
#if CONFIG_APRS_RX
	packet_rx_listen(PACKET_SRC_APRS, listen, rx_sink);
#endif
	packet_host_set(kiss);
#if CONFIG_PACKET_TNC
	packet_tnc_config(&t);
#endif
}

void aprs_ax25_init(uint32_t now_ms)
{
	aprs_s.host_tokens = HOST_BURST;
	aprs_s.host_refill_ms = now_ms;
	aprs_s.msg_seq = (uint16_t)(now_ms % 900u);
}

void aprs_ax25_poll(uint32_t now_ms)
{
	LOCK();
	bool writing = aprs_s.cp_writing;
	UNLOCK();
	if (writing) {
		return;		// the serial it moves is looked at once the job is done
	}
	if (codeplug_serial() != aprs_s.cp_serial || now_ms - aprs_s.ident_ms >= IDENT_CHECK_MS * 12u) {
		aprs_ax25_identity();
	}
}

void aprs_ax25_tick(uint32_t now_ms)
{
	while (aprs_s.host_tokens < HOST_BURST && now_ms - aprs_s.host_refill_ms >= HOST_REFILL_MS) {
		aprs_s.host_tokens++;
		aprs_s.host_refill_ms += HOST_REFILL_MS;
	}
	if (aprs_s.host_tokens >= HOST_BURST) {
		aprs_s.host_refill_ms = now_ms;
	}
#if CONFIG_APRS_RX
	aprs_dedup_expire(&aprs_s.dedup_gate, now_ms, APRS_DEDUP_MS);
	aprs_dedup_expire(&aprs_s.dedup_digi, now_ms, APRS_DEDUP_MS);
	aprs_dedup_expire(&aprs_s.dedup_is, now_ms, APRS_DEDUP_MS);
	bool expired = false;
	for (uint8_t i = 0; i < aprs_s.nst; i++) {
		if (aprs_s.st[i].has_pos && now_ms - aprs_s.st[i].pos_ms >= STATION_POS_MS) {
			aprs_s.st[i].has_pos = false;
			expired = true;
		}
	}
	if (expired) {
		aprs_changed();
	}
#endif
	uint8_t block = rf_block();
	if (block != aprs_s.block) {
		aprs_s.block = block;
		aprs_changed();
	}
}

void aprs_ax25_service(void)
{
	// This half's view fields first: the returns below leave them set
	aprs_s.v.freq_hz = aprs_cfg_freq(&aprs_s.cfg);
	aprs_s.v.block = aprs_s.block;
	aprs_s.v.msg_pending = aprs_s.out.active;
	aprs_s.v.msg_tries = aprs_s.out.tries;
	aprs_s.v.msg_acked = aprs_s.out.acked;
	if (!aprs_s.out.active || (int32_t)(aprs_s.now - aprs_s.out.next_ms) < 0) {
		return;
	}
	if (aprs_s.out.acked || aprs_s.out.tries >= APRS_MSG_TRIES) {	// even when blocked: nothing is left to send
		aprs_s.out.active = false;
		aprs_changed();
		return;
	}
	// Blocked (no call, no frequency ...): the next try waits; the message's end above doesn't, or a message whose
	// last ack wait ran out while blocked stays pending for good
	if (aprs_s.block != APRS_OK) {
		return;
	}
	size_t n = aprs_build_message(aprs_s.out.to, aprs_s.out.text, aprs_s.out.msgno, aprs_s.info, sizeof(aprs_s.info));
	if (n != 0 && queue_frame(true, aprs_path_text(aprs_s.cfg.path), aprs_s.info, n)) {
		own_to_is(aprs_s.info, n);
		aprs_s.out.tries++;
		aprs_s.out.next_ms = aprs_s.now + (MSG_RETRY_MS << (aprs_s.out.tries - 1u));
		if (!aprs_s.out.want_ack)
			aprs_s.out.active = false;
		aprs_changed();
	}
}

// --- Receive ---

#if CONFIG_APRS_RX
static void addr_text(const ax25_addr_t *x, char *out)
{
	ax25_addr_format(x, false, out);
}

_Static_assert(sizeof(aprs_station_t) <= 60u, "aprs_station_t has padding again");

static aprs_station_t *station_find(const char *call)
{
	for (uint8_t i = 0; i < aprs_s.nst; i++) {
		if (strcmp(aprs_s.st[i].call, call) == 0) {
			return &aprs_s.st[i];
		}
	}
	return NULL;
}

#if CONFIG_APRS_IGATE
// The iGate rules' view of the station list
static bool heard(const char *call, uint8_t ssid, uint32_t secs, bool direct_only)
{
	char key[AX25_CALL_LEN + 4];
	ax25_addr_t x;
	memset(&x, 0, sizeof(x));
	memcpy(x.call, call, strnlen(call, AX25_CALL_LEN));
	x.ssid = ssid;
	addr_text(&x, key);
	const aprs_station_t *s = station_find(key);
	return s != NULL && (!direct_only || s->direct) && (aprs_s.now - s->heard_ms) / 1000u < secs;
}

static bool heard_direct(const char *call, uint8_t ssid, uint32_t secs, void *ctx)
{
	(void)ctx;
	return heard(call, ssid, secs, true);
}

static bool heard_rf(const char *call, uint8_t ssid, uint32_t secs, void *ctx)
{
	(void)ctx;
	return heard(call, ssid, secs, false);
}
#endif

// The station's entry, moved to the top (a new one at the top, the oldest dropped when full)
static aprs_station_t *station_touch(const char *call)
{
	aprs_station_t *s = station_find(call);
	if (s == NULL) {
		if (aprs_s.nst < APRS_STATIONS) {
			aprs_s.nst++;
		}
		memmove(&aprs_s.st[1], &aprs_s.st[0], (size_t)(aprs_s.nst - 1u) * sizeof(aprs_station_t));
		s = &aprs_s.st[0];
		memset(s, 0, sizeof(*s));
		memcpy(s->call, call, strnlen(call, sizeof(s->call) - 1u));
	} else if (s != &aprs_s.st[0]) {
		aprs_station_t t = *s;	// most recent first
		memmove(&aprs_s.st[1], &aprs_s.st[0], (size_t)(s - &aprs_s.st[0]) * sizeof(aprs_station_t));
		aprs_s.st[0] = t;
		s = &aprs_s.st[0];
	}
	return s;
}

static void station_update(const ax25_frame_t *f, const aprs_parsed_t *p)
{
	char call[AX25_CALL_LEN + 4];
	addr_text(&f->src, call);
	aprs_station_t *s = station_touch(call);
	bool direct = true;
	for (uint8_t i = 0; i < f->ndigi; i++) {
		if (f->digi[i].h) {
			direct = false;
		}
	}
	s->heard_ms = aprs_s.now;
	s->direct = direct;
	s->type = p->type;
	s->count++;
	if (p->has_pos && p->type != APRS_T_OBJECT && p->type != APRS_T_ITEM) {	// an object's position isn't its sender's
		s->has_pos = true;
		s->lat = p->pos.lat;
		s->lon = p->pos.lon;
		s->pos_ms = aprs_s.now;
		s->sym_table = p->pos.sym_table;
		s->sym_code = p->pos.sym_code;
		s->course = p->pos.course;
		s->speed_kn = p->pos.speed_kn;
	}
	if (p->text != NULL && p->type != APRS_T_MESSAGE) {
		size_t k = p->text_len < sizeof(s->text) - 1u ? p->text_len : sizeof(s->text) - 1u;
		memcpy(s->text, p->text, k);
		s->text[k] = '\0';
	}
}

// A station by a position in a voice call; text says how
static void voice_heard(const char *call, const char *text, int32_t lat, int32_t lon, uint32_t now_ms)
{
	LOCK();
	aprs_s.now = now_ms;
	aprs_station_t *s = station_find(call);
	bool same = s != NULL && s->has_pos && s->lat == lat && s->lon == lon && now_ms - s->heard_ms < 30000u;
	if (!same) {
		s = station_touch(call);
		s->heard_ms = now_ms;
		s->direct = true;
		s->type = APRS_T_POSITION;
		s->count++;
		s->has_pos = true;
		s->lat = lat;
		s->lon = lon;
		s->pos_ms = now_ms;
		s->sym_table = '/';
		s->sym_code = '[';
		s->course = s->speed_kn = 0xFFFFu;
		memcpy(s->text, text, 4);
		aprs_s.v.stations = aprs_s.nst;
		aprs_changed();
	}
	UNLOCK();
}

void aprs_dmr_heard(uint32_t id, const char *alias, int32_t lat, int32_t lon, uint32_t now_ms)
{
	// The alias's first word when it is a callsign, else the DMR ID (AX.25 calls are 6 characters plus the SSID)
	char call[AX25_CALL_LEN + 4];
	size_t n = 0;
	while (alias != NULL && alias[n] != '\0' && alias[n] != ' ' && n < AX25_CALL_LEN) {
		call[n] = alias[n] >= 'a' && alias[n] <= 'z' ? (char)(alias[n] - 32) : alias[n];
		n++;
	}
	call[n] = '\0';
	if (n == 0 || (alias[n] != '\0' && alias[n] != ' ') || !aprs_callsign_ok(call)) {
		uint32_t v = id % 100000000u;
		char d[9];
		uint8_t k = 0;
		do {
			d[k++] = (char)('0' + v % 10u);
			v /= 10u;
		} while (v != 0 && k < 8);
		for (n = 0; n < k; n++) {
			call[n] = d[k - 1u - n];
		}
		call[n] = '\0';
	}
	voice_heard(call, "DMR", lat, lon, now_ms);
}

#define YSF_CALL_MAX	7u	// a callsign with a 4 letter suffix ("Q00TEST"): one more than AX.25 carries, and only shown

void aprs_ysf_heard(const char *src, int32_t lat, int32_t lon, uint32_t now_ms)
{
	char call[AX25_CALL_LEN + 4];
	size_t n = strcspn(src, "-/ ");

	if (n > YSF_CALL_MAX)
		return;
	memcpy(call, src, n);
	call[n] = '\0';
	if (call_ok(call, YSF_CALL_MAX))
		voice_heard(call, "YSF", lat, lon, now_ms);
}

static void message_in(const ax25_frame_t *f, const aprs_parsed_t *p)
{
	char from[AX25_CALL_LEN + 4], me[AX25_CALL_LEN + 4];
	addr_text(&f->src, from);
	addr_text(&aprs_s.me, me);
	if (strcmp(p->addressee, me) != 0) {
		return;
	}
	if (p->ack || p->rej) {
		if (aprs_s.out.active && strcmp(aprs_s.out.to, from) == 0 && strcmp(aprs_s.out.msgno, p->msgno) == 0) {
			aprs_s.out.acked = p->ack;
			if (p->rej)
				aprs_s.out.active = false;
			else
				aprs_s.out.next_ms = aprs_s.now;
			aprs_changed();
		}
		return;
	}
	bool dup = false;
	for (uint8_t i = 0; i < aprs_s.nmsg; i++) {
		if (strcmp(aprs_s.msgs[i].from, from) == 0 && p->msgno[0] != '\0' && strcmp(aprs_s.msgs[i].msgno, p->msgno) == 0 &&
		    aprs_s.now - aprs_s.msgs[i].ms < MSG_DUP_MS * 20u) {
			dup = true;	// a retry: acked again, not stored again
		}
	}
	if (!dup) {
		if (aprs_s.nmsg < APRS_MESSAGES) {
			aprs_s.nmsg++;
		}
		memmove(&aprs_s.msgs[1], &aprs_s.msgs[0], (size_t)(aprs_s.nmsg - 1u) * sizeof(aprs_msg_t));
		aprs_msg_t *m = &aprs_s.msgs[0];
		memset(m, 0, sizeof(*m));
		memcpy(m->from, from, sizeof(from));
		size_t k = p->text_len < sizeof(m->text) - 1u ? p->text_len : sizeof(m->text) - 1u;
		memcpy(m->text, p->text, k);
		memcpy(m->msgno, p->msgno, sizeof(m->msgno));
		m->ms = aprs_s.now;
		aprs_s.v.msg_serial++;
		aprs_s.v.last_msg_ms = aprs_s.now;
		memcpy(aprs_s.v.last_msg_from, from, sizeof(aprs_s.v.last_msg_from));
		aprs_changed();
	}
	if (p->msgno[0] != '\0' && aprs_s.block == APRS_OK) {
		size_t n = aprs_build_ack(from, p->msgno, false, aprs_s.info, sizeof(aprs_s.info));
		if (n != 0) {
			queue_frame(false, aprs_path_text(aprs_s.cfg.path), aprs_s.info, n);
		}
	}
}

// A third-party packet ("}SRC>DST,PATH:info", APRS101 chapter 17): how an iGate puts APRS-IS traffic on RF, so
// messages from Internet stations and the acks of ours to them arrive this way. The message inside is from SRC: kept,
// matched and acked as SRC's. Only messages are taken; the station list keeps the iGate, the station actually heard,
// since an Internet station must not count as heard on RF for the iGate rules. One level, no nesting
static void third_party_in(const ax25_frame_t *f)
{
	ax25_frame_t in;
	aprs_parsed_t q;
	if (f->info_len < 2 || !ax25_from_tnc2((const char *)f->info + 1, f->info_len - 1u, &in) || in.info_len == 0 ||
	    ax25_addr_equal(&in.src, &aprs_s.me)) {
		return;
	}
	aprs_parse(&in.dst, in.info, in.info_len, &q);
	if (q.type == APRS_T_MESSAGE) {
		message_in(&in, &q);
	}
}

// A frame the packet layer received (radio task, outside the lock): APRS takes UI frames with no layer 3
static void rx_sink(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	ax25_frame_t f;
	aprs_parsed_t p;
	if (!ax25_decode(frame, n, &f) || f.control != AX25_CONTROL_UI || f.pid != AX25_PID_NONE) {
		return;		// connected mode's frames are the host's alone
	}
	LOCK();
	aprs_s.now = now_ms;
	if (aprs_s.me_ok && ax25_addr_equal(&f.src, &aprs_s.me)) {
		UNLOCK();
		return;		// our own packet, digipeated back
	}
	aprs_parse(&f.dst, f.info, f.info_len, &p);
	station_update(&f, &p);
	if (p.type == APRS_T_MESSAGE && aprs_s.me_ok) {
		message_in(&f, &p);
	}
	if (p.type == APRS_T_THIRD_PARTY && aprs_s.me_ok) {
		third_party_in(&f);
	}
	if (aprs_s.cfg.igate && aprs_s.cfg.kiss && aprs_s.me_ok && CONFIG_APRS_IGATE && !packet_on() &&
	    aprs_igate_rf_to_is(&aprs_s.dedup_gate, &f, &aprs_s.me, now_ms, aprs_s.gate, sizeof(aprs_s.gate)) == APRS_GATE_OK) {
		host_is_line(aprs_s.gate, strlen(aprs_s.gate));
		aprs_s.v.igated++;
	}
	if (aprs_s.cfg.digi != APRS_DIGI_OFF && aprs_s.me_ok && aprs_s.block == APRS_OK) {
		ax25_frame_t out;
		uint8_t buf[AX25_FRAME_MAX];
		if (aprs_digi(&aprs_s.dedup_digi, &f, &out, &aprs_s.me, aprs_s.cfg.digi, now_ms)) {
			size_t k = ax25_encode(&out, buf, sizeof(buf));
			if (k != 0 && queue_raw(buf, k)) {
				aprs_s.v.digi_sent++;
			}
		}
	}
	aprs_changed();
	UNLOCK();
}

#endif

uint32_t aprs_mute_hz(void)
{
	return aprs_s.cfg.mute ? aprs_cfg_freq(&aprs_s.cfg) : 0u;
}

uint8_t aprs_tx_power(uint8_t current)
{
	uint8_t p = aprs_s.cfg.power;	// one byte: no lock
	if (p == 0 || board.power_count == 0) {
		return current;
	}
	return p <= board.power_count ? (uint8_t)(p - 1u) : (uint8_t)(board.power_count - 1u);
}

bool aprs_send_status(const char *text)
{
	LOCK();
	size_t n = aprs_build_status(text, aprs_s.info, sizeof(aprs_s.info));
	bool ok = n != 0 && aprs_s.block == APRS_OK && queue_frame(false, aprs_path_text(aprs_s.cfg.path), aprs_s.info, n);
	if (n != 0) {
		own_to_is(aprs_s.info, n);
	}
	UNLOCK();
	return ok;
}

static char *message_coord(char *p, int32_t value, bool lon)
{
	uint32_t n = (uint32_t)(value < 0 ? -(int64_t)value : value);
	uint32_t d = (n + 500u) / 1000u;
	uint32_t degrees = d / 10000u;
	uint32_t fraction = d % 10000u;
	if (lon)
		*p++ = (char)('0' + degrees / 100u % 10u);
	*p++ = (char)('0' + degrees / 10u % 10u);
	*p++ = (char)('0' + degrees % 10u);
	*p++ = '.';
	for (uint32_t div = 1000u; div != 0; div /= 10u)
		*p++ = (char)('0' + fraction / div % 10u);
	*p++ = lon ? (value < 0 ? 'W' : 'E') : (value < 0 ? 'S' : 'N');
	return p;
}

bool aprs_send_message_opts(const char *to, const char *text, uint8_t flags)
{
	if (to == NULL || text == NULL)
		return false;
	ax25_addr_t x;
	size_t tl = strlen(to), xl = strlen(text);
	if (!ax25_addr_parse(to, tl, &x) || xl == 0 || xl > APRS_MSG_TEXT_MAX ||
	    (flags & ~(APRS_MSG_ACK | APRS_MSG_POSITION)) != 0) {
		return false;
	}
	for (size_t i = 0; i < xl; i++) {
		if ((uint8_t)text[i] < 0x20u || (uint8_t)text[i] > 0x7eu)
			return false;
	}
	char composed[APRS_MSG_TEXT_MAX + 1];
	if (flags & APRS_MSG_POSITION) {
		int32_t lat, lon;
		uint32_t err_m;
		bool dmr_gps;
		if (!position_now(&lat, &lon, &err_m, &dmr_gps, aprs_s.now))
			return false;
		char coord[24];
		char *end = coord;
		*end++ = ' ';
		*end++ = '@';
		end = message_coord(end, lat, false);
		*end++ = ' ';
		end = message_coord(end, lon, true);
		size_t cn = (size_t)(end - coord);
		if (xl + cn > APRS_MSG_TEXT_MAX)
			return false;
		memcpy(composed, text, xl);
		memcpy(composed + xl, coord, cn);
		composed[xl + cn] = '\0';
		text = composed;
		xl += cn;
	}
	LOCK();
	if (rf_block() != APRS_OK) {
		UNLOCK();
		return false;
	}
	memset(&aprs_s.out, 0, sizeof(aprs_s.out));
	aprs_s.out.active = true;
	aprs_s.out.want_ack = (flags & APRS_MSG_ACK) != 0;
	ax25_addr_format(&x, false, aprs_s.out.to);
	memcpy(aprs_s.out.text, text, xl + 1u);
	if (aprs_s.out.want_ack) {
		aprs_s.msg_seq = (uint16_t)(aprs_s.msg_seq % 999u + 1u);
		uint16_t s = aprs_s.msg_seq;
		char d[4];
		uint8_t k = 0;
		do {
			d[k++] = (char)('0' + s % 10u);
			s = (uint16_t)(s / 10u);
		} while (s != 0);
		for (uint8_t i = 0; i < k; i++) {
			aprs_s.out.msgno[i] = d[k - 1u - i];
		}
		aprs_s.out.msgno[k] = '\0';
	}
	aprs_s.out.next_ms = aprs_s.now;
	aprs_changed();
	UNLOCK();
	return true;
}

bool aprs_send_message(const char *to, const char *text)
{
	return aprs_send_message_opts(to, text, APRS_MSG_ACK);
}

void aprs_set_test_call(const char *call)
{
	LOCK();
	size_t n = strnlen(call, sizeof(aprs_s.test_call) - 1u);
	memcpy(aprs_s.test_call, call, n);
	aprs_s.test_call[n] = '\0';
	UNLOCK();
	aprs_ax25_identity();
}

#if CONFIG_APRS_RX
uint8_t aprs_station_count(void)
{
	LOCK();
	uint8_t n = aprs_s.nst;
	UNLOCK();
	return n;
}

bool aprs_station(uint8_t i, aprs_station_t *out)
{
	LOCK();
	bool ok = i < aprs_s.nst;
	if (ok) {
		*out = aprs_s.st[i];
	}
	UNLOCK();
	return ok;
}

bool aprs_station_find(const char *call, aprs_station_t *out)
{
	LOCK();
	const aprs_station_t *s = station_find(call);
	bool ok = s != NULL;
	if (ok) {
		*out = *s;
	}
	UNLOCK();
	return ok;
}

uint8_t aprs_msg_count(void)
{
	LOCK();
	uint8_t n = aprs_s.nmsg;
	UNLOCK();
	return n;
}

static bool message_get(uint8_t i, aprs_msg_t *out, bool read)
{
	LOCK();
	bool ok = i < aprs_s.nmsg;
	if (ok) {
		*out = aprs_s.msgs[i];
		if (read && !aprs_s.msgs[i].read) {
			aprs_s.msgs[i].read = true;
			aprs_changed();
		}
	}
	UNLOCK();
	return ok;
}

bool aprs_msg(uint8_t i, aprs_msg_t *out) { return message_get(i, out, true); }
bool aprs_msg_peek(uint8_t i, aprs_msg_t *out) { return message_get(i, out, false); }

bool aprs_msg_delete(uint8_t i)
{
	LOCK();
	bool ok = i < aprs_s.nmsg;
	if (ok) {
		memmove(&aprs_s.msgs[i], &aprs_s.msgs[i + 1u], (aprs_s.nmsg - i - 1u) * sizeof aprs_s.msgs[0]);
		aprs_s.nmsg--;
		aprs_changed();
	}
	UNLOCK();
	return ok;
}
#endif

// --- Host link and GPS ---

bool aprs_host_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	ax25_frame_t f;
	bool decoded = ax25_decode(frame, n, &f);
	bool ok = decoded && f.control == AX25_CONTROL_UI;
	LOCK();
	aprs_s.now = now_ms;
	// Station identification: the source must be our callsign (any SSID); the APRS rules (amateur frequency,
	// callsign) apply as to our own packets; a burst of HOST_BURST, then one per HOST_REFILL_MS
	ok = ok && aprs_s.cfg.kiss && aprs_s.me_ok && strcmp(f.src.call, aprs_s.me.call) == 0 && aprs_s.host_tokens > 0 &&
	     aprs_s.block == APRS_OK && queue_raw(frame, n);
	if (ok) {
		aprs_s.host_tokens--;
	}
	UNLOCK();
	packet_host_in(ok);
	return ok;
}

void aprs_host_is_line(const char *line, size_t n, uint32_t now_ms)
{
#if CONFIG_APRS_IGATE
	LOCK();
	aprs_s.now = now_ms;
	if (aprs_s.cfg.igate_tx && aprs_s.cfg.kiss && aprs_s.me_ok && aprs_s.block == APRS_OK) {
		aprs_igate_env_t env = { heard_direct, heard_rf, NULL };
		size_t len;
		if (aprs_igate_is_to_rf(&aprs_s.dedup_is, line, n, &aprs_s.me, &env, now_ms, aprs_s.info, sizeof(aprs_s.info), &len) &&
		    queue_frame(false, NULL, aprs_s.info, len)) {
			aprs_s.v.is_to_rf++;
			aprs_changed();
		}
	}
	UNLOCK();
#else
	(void)line;
	(void)n;
	(void)now_ms;
#endif
}
#endif

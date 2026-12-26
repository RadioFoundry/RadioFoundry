// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS on FM (aprs.h, aprs_int.h): everything AX.25. Who we are (the callsign), the frame queue and the AFSK jobs the
// radio core sends, our packets (position, status, messages with acks), the KISS TNC and APRS-IS lines on the host
// port, and receive (the demodulator, station list, messages to us, digipeater, iGate). Built with CONFIG_APRS_AFSK;
// the engine (aprs.c) calls in through the aprs_ax25_* functions.
#include "config.h"
#if CONFIG_APRS_AFSK
#include <string.h>
#include "aprs/aprs_int.h"
#include "aprs/hdlc.h"
#include "aprs/kiss.h"
#include "board.h"
#if CONFIG_APRS_RX
#include "usbaudio/audio_mux.h"
#endif
#include "settings/settings.h"

#define TAIL_FLAGS	3
#define MIN_FLAGS	8
#define RX_SPAN		160u		// mux samples demodulated before they are released (20 ms at 8 kHz)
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

enum { K_BEACON, K_STATUS, K_MSG, K_ACK, K_HOST, K_GATE, K_DIGI };

static uint8_t rf_block(void);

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
	return (hz >= 144000000u && hz <= 148000000u) || (hz >= 222000000u && hz <= 225000000u) ||
	       (hz >= 420000000u && hz <= 450000000u) || (hz >= 902000000u && hz <= 928000000u);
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
	uint8_t mark = settings_aprs_freq_mark(cp->tx_hz);
	bool new_freq = mark != 0 && st->aprs_cp_freq != mark;
	// None seen yet (a record from before the marker): the record's frequency may be one no one meant for APRS (a
	// CPS's revert channel; the radio ignored the field before). The radio keeps its own, the default region too (a
	// radio left on N America took a stray frequency and went deaf on 144.390), and marks the record's taken. A
	// record seen without a frequency is marked too, so a frequency a CPS writes there later is taken as a change
	bool keep_freq = new_freq && st->aprs_cp_freq == 0;
	bool empty_seen = cp->tx_hz == 0 && st->aprs_cp_freq == 0;
	uint8_t region = APRS_REGION_CUSTOM;
	for (uint8_t r = 0; r < APRS_REGION_CUSTOM; r++) {
		if (region_hz[r] == cp->tx_hz) {
			region = r;
		}
	}
	if (!new_path && !new_ssid && !new_freq && !empty_seen) {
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
		s->aprs_cp_freq = mark;
	}
	if (empty_seen) {
		s->aprs_cp_freq = SETTINGS_APRS_FREQ_EMPTY;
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

// One write of the path, the SSID, the frequency and the comment into record 1 (only what differs; a comment makes the
// record when there is none), taken as seen when it lands
static bool write_codeplug(uint8_t path, uint8_t ssid, uint32_t hz, const char *comment, char sym_table, char sym_code)
{
	codeplug_aprs_t cp;
	if (!codeplug_aprs(1, &cp)) {
		if (comment[0] == '\0') {
			return true;	// nothing a new record would hold that the radio doesn't keep itself
		}
		cp.sym_table = sym_table;	// the new record starts from what is in use
		cp.sym_code = sym_code;
	}
	if (path_from_codeplug(&cp) != path) {
		const char *t = path_texts[path];
		const char *comma = strchr(t, ',');
		size_t n = comma != NULL ? (size_t)(comma - t) : strlen(t);
		memcpy(cp.path[0], t, n);
		cp.path[0][n] = '\0';
		strcpy(cp.path[1], comma != NULL ? comma + 1 : "");
	}
	cp.ssid = ssid;
	if (hz >= 1000000000u) {
		hz = 0;		// past the record's 8 BCD digits of 10 Hz: the record keeps its own
	}
	cp.tx_hz = hz;
	strcpy(cp.comment, comment);
	if (!codeplug_set_aprs(1, &cp)) {
		return false;
	}
	settings_t *s = settings_begin();
	settings_set_aprs_cp_path(s, (uint8_t)(path + 1u));
	settings_set_aprs_cp_ssid(s, (uint8_t)(ssid + 1u));
	if (hz != 0) {
		s->aprs_cp_freq = settings_aprs_freq_mark(hz);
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
	// codeplug holds the path, SSID, frequency and comment in use (a few times at most)
	bool ok = true;
	for (uint8_t tries = 0; tries < 3u; tries++) {
		char comment[CODEPLUG_APRS_COMMENT + 1];
		LOCK();
		uint8_t path = aprs_s.cfg.path < APRS_PATH_COUNT ? aprs_s.cfg.path : APRS_PATH_WIDE1_WIDE2;
		uint8_t ssid = aprs_s.cfg.ssid <= 15 ? aprs_s.cfg.ssid : APRS_SSID_DEFAULT;
		uint32_t hz = aprs_cfg_freq(&aprs_s.cfg);
		char sym_table = aprs_s.cfg.sym_table, sym_code = aprs_s.cfg.sym_code;
		memcpy(comment, aprs_s.comment, sizeof(comment));
		UNLOCK();
		if (!write_codeplug(path, ssid, hz, comment, sym_table, sym_code)) {
			ok = false;
			break;
		}
		LOCK();
		bool same = aprs_s.cfg.path == path && aprs_s.cfg.ssid == ssid && aprs_cfg_freq(&aprs_s.cfg) == hz &&
			    strcmp(aprs_s.comment, comment) == 0;
		UNLOCK();
		if (same) {
			break;
		}
	}
	LOCK();
	aprs_s.cp_writing = false;
	if (!ok) {
		aprs_s.cp_serial = ~codeplug_serial();	// the next look at the codeplug takes the record's back
	}
	UNLOCK();
	return ok;
}

void aprs_comment(char *out)
{
	LOCK();
	memcpy(out, aprs_s.comment, sizeof(aprs_s.comment));
	UNLOCK();
}

void aprs_set_comment(const char *text, bool held)
{
	LOCK();
	size_t n = strlen(text);
	n = n < CODEPLUG_APRS_COMMENT ? n : CODEPLUG_APRS_COMMENT;
	memcpy(aprs_s.comment, text, n);
	aprs_s.comment[n] = '\0';
	aprs_s.cp_writing = held;
	aprs_changed();
	UNLOCK();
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
	bool writing = aprs_s.cp_writing;
	if (!writing) {
		// Until aprs_to_codeplug has written a new one, the record's is the old one
		aprs_s.comment[0] = '\0';
		if (have_cp) {
			memcpy(aprs_s.comment, cp.comment, sizeof(aprs_s.comment));
		}
	}
	aprs_s.block = rf_block();
	aprs_changed();
	UNLOCK();
	aprs_s.ident_ms = aprs_s.now;
	if (writing) {
		return;		// the serial stays unseen: the next service tick looks again, after the job
	}
	aprs_s.cp_serial = codeplug_serial();
	if (have_cp) {
		take_codeplug(st, &cp);
	}
}

void aprs_ax25_identity(void)
{
	settings_t st;
	settings_read(&st);
	aprs_ax25_identity_from(&st);
}

// --- Small helpers (lock held) ---

static bool band_tx(uint32_t hz)
{
	for (uint8_t i = 0; i < board_band_count(); i++) {
		if (board_bands()[i].tx && hz >= board_bands()[i].lo_hz && hz <= board_bands()[i].hi_hz) {
			return true;
		}
	}
	return false;
}

static uint8_t rf_block(void)
{
	uint32_t hz = aprs_cfg_freq(&aprs_s.cfg);
	if (!aprs_s.me_ok) {
		return APRS_NO_CALL;
	}
	if (hz == 0) {
		return APRS_NO_FREQ;
	}
	if (!aprs_amateur_hz(hz) || !band_tx(hz)) {
		return APRS_NOT_AMATEUR;
	}
	if (board.afsk == NULL || board.afsk->tx_start == NULL) {
		return APRS_NO_AFSK;
	}
	return APRS_OK;
}


// --- The queue: frames packed in one pool, so a short frame takes only its own size (lock held) ---

static uint16_t q_len(size_t at)
{
	return (uint16_t)(aprs_s.q[at] | (aprs_s.q[at + 1u] << 8));
}

// Offset of frame i (i == qn: the end)
static size_t q_at(uint8_t i)
{
	size_t at = 0;
	while (i-- > 0u) {
		at += QUEUE_HDR + q_len(at);
	}
	return at;
}

static void q_commit(size_t len, uint8_t kind)
{
	uint8_t *h = &aprs_s.q[aprs_s.q_used];
	h[0] = (uint8_t)(len & 0xFFu);
	h[1] = (uint8_t)(len >> 8);
	h[2] = kind;
	h[3] = 0;		// tries
	aprs_s.q_used = (uint16_t)(aprs_s.q_used + QUEUE_HDR + len);
	aprs_s.qn++;
	aprs_changed();
}

// Room for the next frame's data, after its header: 0 when the queue is full
static size_t q_room(void)
{
	size_t left = QUEUE_POOL - aprs_s.q_used;
	return (aprs_s.qn >= QUEUE_LEN || left <= QUEUE_HDR) ? 0u : left - QUEUE_HDR;
}

// A frame the queue had no room for is lost, except our message: aprs_ax25_service offers it again on the next
// tick, so counting each try would count one message many times. Dedup has already marked a digipeated or IS -> RF
// frame seen, so a repeat in its window is dropped too (aprs.md 6)
static bool q_refused(uint8_t kind)
{
	if (kind != K_MSG) {
		aprs_s.v.txq_dropped++;
	}
	return false;
}

// Queue an AX.25 UI frame from us (lock held); path: a comma list or "" / NULL
static bool queue_frame(uint8_t kind, const char *path, const char *info, size_t n)
{
	if (!aprs_s.me_ok) {
		return false;
	}
	if (q_room() == 0u) {
		return q_refused(kind);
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
	size_t len = ax25_encode(&f, &aprs_s.q[aprs_s.q_used + QUEUE_HDR], q_room());
	if (len == 0) {
		return q_refused(kind);	// no room for it
	}
	q_commit(len, kind);
	return true;
}

// Raw frame (digipeated, from the host) into the queue (lock held)
static bool queue_raw(uint8_t kind, const uint8_t *frame, size_t n)
{
	if (n == 0 || n > AX25_FRAME_MAX) {
		return false;
	}
	if (n > q_room()) {
		return q_refused(kind);
	}
	memcpy(&aprs_s.q[aprs_s.q_used + QUEUE_HDR], frame, n);
	q_commit(n, kind);
	return true;
}

static void queue_drop(uint8_t count)
{
	if (count > aprs_s.qn) {
		count = aprs_s.qn;
	}
	size_t at = q_at(count);
	memmove(&aprs_s.q[0], &aprs_s.q[at], aprs_s.q_used - at);
	aprs_s.q_used = (uint16_t)(aprs_s.q_used - at);
	aprs_s.qn = (uint8_t)(aprs_s.qn - count);
}

// --- Host output (lock held) ---

static bool ring_put(uint8_t b)
{
	if (aprs_s.r_len >= OUT_RING) {
		return false;
	}
	aprs_s.ring[(aprs_s.r_head + aprs_s.r_len) % OUT_RING] = b;
	aprs_s.r_len++;
	return true;
}

static uint8_t ring_get(void)
{
	uint8_t b = aprs_s.ring[aprs_s.r_head];
	aprs_s.r_head = (uint16_t)((aprs_s.r_head + 1u) % OUT_RING);
	aprs_s.r_len--;
	return b;
}

static void ring_skip(size_t n)
{
	aprs_s.r_head = (uint16_t)((aprs_s.r_head + n) % OUT_RING);
	aprs_s.r_len = (uint16_t)(aprs_s.r_len - n);
}

// One frame into the ring, whole or not at all: its length (type and data), the type, the data. KISS escaping is
// done on the way out, so a frame takes its own size here, not up to twice that
static void host_emit(uint8_t type, const uint8_t *data, size_t n)
{
	if (!aprs_s.cfg.kiss) {
		return;
	}
	if (3u + n > (size_t)(OUT_RING - aprs_s.r_len)) {
		aprs_s.v.host_dropped++;
		return;
	}
	ring_put((uint8_t)((n + 1u) & 0xFFu));
	ring_put((uint8_t)((n + 1u) >> 8));
	ring_put(type);
	for (size_t i = 0; i < n; i++) {
		ring_put(data[i]);
	}
	aprs_s.v.host_out++;
}

// An APRS-IS line to the host helper: SetHardware, 'G', the line
static void host_is_line(const char *line, size_t n)
{
	uint8_t buf[1 + AX25_TNC2_MAX];
	if (n + 1u > sizeof(buf)) {
		return;
	}
	buf[0] = KISS_TAG_IS_LINE;
	memcpy(buf + 1, line, n);
	host_emit(KISS_CMD_SETHW, buf, n + 1u);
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
	if (r.pos.sym_table == '/' && r.pos.sym_code == '_') {
		r.pos.course = APRS_COURSE_NONE;	// a weather station's: receivers would read course / speed as the wind
	}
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
	if (rf && aprs_s.block == APRS_OK && queue_frame(K_BEACON, aprs_path_text(aprs_s.cfg.path), aprs_s.info, n)) {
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

void aprs_ax25_view(aprs_view_t *v)
{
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
	// The wait after a busy or failed try ends here, once: an old rf_next_ms compared 24.8 days later would read as
	// in the future
	if (aprs_s.rf_wait && (int32_t)(now_ms - aprs_s.rf_next_ms) >= 0) {
		aprs_s.rf_wait = false;
	}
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
	if (n != 0 && queue_frame(K_MSG, aprs_path_text(aprs_s.cfg.path), aprs_s.info, n)) {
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
			queue_frame(K_ACK, aprs_path_text(aprs_s.cfg.path), aprs_s.info, n);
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

void aprs_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	ax25_frame_t f;
	aprs_parsed_t p;
	bool ok = ax25_decode(frame, n, &f) && f.control == AX25_CONTROL_UI && f.pid == AX25_PID_NONE;
	LOCK();
	aprs_s.now = now_ms;
	if (!ok) {
		aprs_s.v.rx_bad++;
		UNLOCK();
		return;
	}
	aprs_s.v.rx_frames++;
	host_emit(KISS_CMD_DATA, frame, n);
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
	if (aprs_s.cfg.igate && aprs_s.cfg.kiss && aprs_s.me_ok && CONFIG_APRS_IGATE &&
	    aprs_igate_rf_to_is(&aprs_s.dedup_gate, &f, &aprs_s.me, now_ms, aprs_s.gate, sizeof(aprs_s.gate)) == APRS_GATE_OK) {
		host_is_line(aprs_s.gate, strlen(aprs_s.gate));
		aprs_s.v.igated++;
	}
	if (aprs_s.cfg.digi != APRS_DIGI_OFF && aprs_s.me_ok && aprs_s.block == APRS_OK) {
		ax25_frame_t out;
		uint8_t buf[AX25_FRAME_MAX];
		if (aprs_digi(&aprs_s.dedup_digi, &f, &out, &aprs_s.me, aprs_s.cfg.digi, now_ms)) {
			size_t k = ax25_encode(&out, buf, sizeof(buf));
			if (k != 0 && queue_raw(K_DIGI, buf, k)) {
				aprs_s.v.digi_sent++;
			}
		}
	}
	aprs_changed();
	UNLOCK();
}

static void demod_frame(const uint8_t *frame, size_t n, void *ctx)
{
	(void)ctx;
	aprs_rx_frame(frame, n, aprs_s.now);
}

void aprs_rx_audio(const int16_t *s, size_t n, uint32_t now_ms)
{
	aprs_s.now = now_ms;
	for (size_t i = 0; i < n; i++) {
		uint16_t m = (uint16_t)(s[i] < 0 ? -(int32_t)s[i] : s[i]);
		if (m > aprs_s.rx_peak) {
			aprs_s.rx_peak = m;
		}
	}
	afsk_demod(&aprs_s.demod, s, n);
}

// The receive audio: the board's own AFSK receive path, else FM receive audio on the shared PCM stream (boards whose
// audio tap has AUDIO_TAP_FM_RX: 8 kHz, audio_mux.h)
static bool rx_by_board(void)
{
	const hal_afsk_t *h = board.afsk;
	return h != NULL && h->rx_start != NULL && (h->rx_read != NULL || h->rx_frame != NULL);
}

static bool rx_by_stream(void)
{
#if RFOUNDRY_APRS_TAP
	return board.audio != NULL && board.audio_tap != NULL && (board.audio_tap->caps & AUDIO_TAP_FM_RX) != 0;
#else
	return false;	// the stream isn't built for APRS on this board
#endif
}

// A start the board refused (no memory, its audio path busy) is tried again this much later, not on every tick: each
// try routes the receiver and back
#define RX_RETRY_MS	1000u

// Stop the receive path now (radio task). The radio core calls it before it tunes away from the APRS frequency: the
// path holds the board's FM receive audio (on the HR_C7000 the copy interrupt, which air_take refuses to share), and
// the service below would only let go of it later in the same poll, after a P25, NXDN or YSF engine's start had failed
void aprs_rx_release(void)
{
	if (!aprs_s.rx_running) {
		return;
	}
	if (rx_by_board()) {
		if (board.afsk->rx_stop != NULL) {
			board.afsk->rx_stop();
		}
	} else {
#if RFOUNDRY_APRS_TAP
		audio_mux_aprs_rx(false);
#endif
	}
	aprs_s.rx_running = false;
}

uint32_t aprs_rx_freq(void)
{
	return aprs_s.cfg.rx_on && aprs_can_receive() ? aprs_cfg_freq(&aprs_s.cfg) : 0u;
}

uint32_t aprs_mute_hz(void)
{
	return aprs_s.cfg.mute ? aprs_cfg_freq(&aprs_s.cfg) : 0u;
}

// The receive path: on while receiving FM with the setting on (radio task, outside the lock)
void aprs_ax25_rx_service(const aprs_radio_t *r, uint32_t now_ms)
{
	const hal_afsk_t *h = board.afsk;
	bool own = rx_by_board();
	bool want = aprs_s.cfg.rx_on && r->fm_rx && r->rx_hz != 0 && r->rx_hz == aprs_cfg_freq(&aprs_s.cfg) &&
		    (own || rx_by_stream());
	// The wait only after a refusal: an old rx_retry_ms compared 24.8 days later would read as in the future
	if (want && !aprs_s.rx_running && (!aprs_s.rx_retry_wait || (int32_t)(now_ms - aprs_s.rx_retry_ms) >= 0)) {
		aprs_s.rx_peak = 0;
		// A rate over AFSK_RATE_MAX fails the init: counted and retried later, as a refused start. A board that only
		// decodes frames has no audio rate: the demodulator is set up all the same, and idle
		bool ok = afsk_demod_init(&aprs_s.demod, own && h->rx_rate_hz != 0 ? h->rx_rate_hz : 8000u, demod_frame,
					  NULL);
		if (ok && own) {
			ok = h->rx_start();
		} else if (ok) {
#if RFOUNDRY_APRS_TAP
			audio_mux_aprs_rx(true);
#endif
		}
		aprs_s.rx_running = ok;
		aprs_s.rx_retry_wait = !ok;
		if (!ok) {
			aprs_s.rx_start_fails++;
			aprs_s.rx_retry_ms = now_ms + RX_RETRY_MS;
		}
	} else if (!want && aprs_s.rx_running) {
		aprs_rx_release();
	}
	if (!want) {
		aprs_s.rx_retry_wait = false;	// a refusal's wait is for the try it followed, not a later one
	}
	if (aprs_s.rx_running && own) {
		int16_t buf[64];	// 8 ms at 8 kHz; the mux's audio is read in place
		const uint8_t *frame;
		uint16_t k;
		while (h->rx_read != NULL && (k = h->rx_read(buf, (uint16_t)(sizeof(buf) / sizeof(buf[0])))) != 0) {
			aprs_rx_audio(buf, k, now_ms);
		}
		while (h->rx_frame != NULL && (k = h->rx_frame(&frame)) != 0) {
			aprs_rx_frame(frame, k, now_ms);
		}
	}
#if RFOUNDRY_APRS_TAP
	else if (aprs_s.rx_running) {
		const int16_t *pcm;
		uint32_t k;
		while ((k = audio_mux_aprs_peek(&pcm)) != 0) {
			k = k < RX_SPAN ? k : RX_SPAN;	// the writer gets the space back a span at a time, as before
			aprs_rx_audio(pcm, k, now_ms);
			audio_mux_aprs_consume(k);
		}
	}
#endif
}
#endif

bool aprs_can_receive(void)
{
#if CONFIG_APRS_RX
	return rx_by_board() || rx_by_stream();
#else
	return false;
#endif
}

#if CONFIG_APRS_RX
void aprs_rx_stats(aprs_rx_stats_t *out)
{
	out->peak = aprs_s.rx_peak;
	out->bits = aprs_s.demod.bits;
	out->frames = aprs_s.demod.frames;
	out->fcs_errors = afsk_demod_fcs_errors(&aprs_s.demod);
	out->aborts = afsk_demod_aborts(&aprs_s.demod);
	out->start_fails = aprs_s.rx_start_fails;
}
#endif

bool aprs_rx_listening(void)
{
#if CONFIG_APRS_RX
	return aprs_s.rx_running;
#else
	return false;
#endif
}

bool aprs_rf_pending(void)
{
	LOCK();
	bool p = aprs_s.qn > 0 && aprs_s.taken == 0 && aprs_s.block == APRS_OK && !aprs_s.rf_wait;
	UNLOCK();
	return p;
}

bool aprs_rf_take(aprs_rf_job_t *job, uint32_t now_ms)
{
	LOCK();
	aprs_s.now = now_ms;
	if (aprs_s.qn == 0 || aprs_s.block != APRS_OK || aprs_s.taken != 0) {
		UNLOCK();
		return false;
	}
	uint16_t flags = hdlc_flags_for_ms((uint16_t)(aprs_s.cfg.txdelay * 10u), AFSK_BAUD, MIN_FLAGS);
	hdlc_enc_t e;
	uint8_t n = 0;
	for (;;) {
		hdlc_enc_init(&e, aprs_s.tones, sizeof(aprs_s.tones));
		bool ok = hdlc_enc_flags(&e, flags);
		n = 0;
		// Frames back to back, one flag between them, as many as fit with the tail. A flag leaves the NRZI level as
		// it found it and resets the stuffing count, so taking the tail's extra flags back off is exact
		size_t at = 0;
		while (ok && n < aprs_s.qn) {
			hdlc_enc_t keep = e;
			uint16_t len = q_len(at);
			if (!hdlc_enc_frame(&e, &aprs_s.q[at + QUEUE_HDR], len) || !hdlc_enc_flags(&e, TAIL_FLAGS)) {
				e = keep;
				break;
			}
			e.nbits -= 8u * (TAIL_FLAGS - 1u);
			at += QUEUE_HDR + len;
			n++;
		}
		if (n > 0 || flags <= MIN_FLAGS) {
			break;
		}
		flags = MIN_FLAGS;	// a long preamble and a long frame: shorten the preamble
	}
	if (n == 0) {
		queue_drop(1);		// can't fit at all
		aprs_s.v.rf_failed++;
		aprs_changed();
		UNLOCK();
		return false;
	}
	hdlc_enc_flags(&e, TAIL_FLAGS - 1u);	// room checked above
	aprs_s.taken = n;
	job->hz = aprs_cfg_freq(&aprs_s.cfg);
	job->narrow = aprs_s.cfg.narrow;
	job->level = aprs_s.cfg.level;
	job->tones = aprs_s.tones;
	job->nbits = (uint16_t)e.nbits;
	aprs_s.v.rf_active = true;
	aprs_changed();
	UNLOCK();
	return true;
}

void aprs_rf_done(aprs_rf_result_t r, uint32_t now_ms)
{
	LOCK();
	aprs_s.now = now_ms;
	if (r == APRS_RF_SENT) {
		queue_drop(aprs_s.taken);
		aprs_s.v.rf_sent++;
	} else {
		if (r == APRS_RF_BUSY) {
			aprs_s.v.rf_busy++;
		} else {
			aprs_s.v.rf_failed++;
			aprs_s.v.rf_fail = (uint8_t)r;
		}
		// The frames sent keep their places unless out of tries; the rest move up behind them
		uint8_t keep = 0, i = 0;
		size_t rd = 0, wr = 0;
		for (; i < aprs_s.qn; i++) {
			size_t sz = QUEUE_HDR + q_len(rd);
			bool stay = i >= aprs_s.taken || ++aprs_s.q[rd + 3u] < RF_TRIES;
			if (stay) {
				memmove(&aprs_s.q[wr], &aprs_s.q[rd], sz);
				wr += sz;
				keep++;
			}
			rd += sz;
		}
		aprs_s.q_used = (uint16_t)wr;
		aprs_s.qn = keep;
		aprs_s.rf_next_ms = now_ms + RF_RETRY_MS;
		aprs_s.rf_wait = true;
	}
	aprs_s.taken = 0;
	aprs_s.v.rf_active = false;
	aprs_changed();
	UNLOCK();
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
	bool ok = n != 0 && aprs_s.block == APRS_OK && queue_frame(K_STATUS, aprs_path_text(aprs_s.cfg.path), aprs_s.info, n);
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
	bool ok = ax25_decode(frame, n, &f) && f.control == AX25_CONTROL_UI;
	LOCK();
	aprs_s.v.host_in++;
	// Station identification: the source must be our callsign (any SSID); the APRS rules (amateur frequency,
	// callsign) apply as to our own packets; a burst of HOST_BURST, then one per HOST_REFILL_MS
	ok = ok && aprs_s.cfg.kiss && aprs_s.me_ok && strcmp(f.src.call, aprs_s.me.call) == 0 && aprs_s.host_tokens > 0 &&
	     aprs_s.block == APRS_OK && queue_raw(K_HOST, frame, n);
	if (ok) {
		aprs_s.host_tokens--;
	} else {
		aprs_s.v.host_dropped++;
	}
	(void)now_ms;
	UNLOCK();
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
		    queue_frame(K_GATE, NULL, aprs_s.info, len)) {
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

size_t aprs_host_output(uint8_t *out, size_t max)
{
	LOCK();
	size_t n = 0;
	while (n < max) {
		if (aprs_s.o_esc != 0) {
			out[n++] = aprs_s.o_esc;
			aprs_s.o_esc = 0;
		} else if (aprs_s.o_left > 0) {
			uint8_t b = ring_get();
			aprs_s.o_left--;
			if (b == KISS_FEND || b == KISS_FESC) {
				out[n++] = KISS_FESC;
				aprs_s.o_esc = b == KISS_FEND ? KISS_TFEND : KISS_TFESC;
			} else {
				out[n++] = b;
			}
		} else if (aprs_s.o_mid) {
			out[n++] = KISS_FEND;
			aprs_s.o_mid = false;
		} else if (aprs_s.r_len >= 2u) {
			aprs_s.o_left = ring_get();
			aprs_s.o_left = (uint16_t)(aprs_s.o_left | (ring_get() << 8));
			aprs_s.o_mid = true;
			out[n++] = KISS_FEND;
		} else {
			break;
		}
	}
	UNLOCK();
	return n;
}

size_t aprs_host_frame_take(uint8_t *out, size_t max)
{
	LOCK();
	size_t n = 0;
	// A frame aprs_host_output has begun is the serial host's to finish: cut there, the host would take the next
	// FEND as the end of a short frame
	bool begun = aprs_s.o_left > 0 || aprs_s.o_esc != 0 || aprs_s.o_mid;
	while (!begun && n == 0 && aprs_s.r_len >= 2u) {
		size_t len = ring_get();
		len |= (size_t)ring_get() << 8;
		if (len > max) {
			ring_skip(len);
			aprs_s.v.host_dropped++;
			continue;
		}
		for (size_t i = 0; i < len; i++) {
			out[i] = ring_get();
		}
		n = len;
	}
	UNLOCK();
	return n;
}
#endif

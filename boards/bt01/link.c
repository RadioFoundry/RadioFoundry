// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the radio link, written from RadioFoundry's own description of it
// (docs/spec/bluetooth.md; drivers/accessory/bt01.h is the radio's side).
//   mic 01 "<model> COM MODE" (hello)      radio 03 01 00 00 04
//   mic 04 nn ii 00 00 00 (item nn)       radio 04 nn data... sum
//   mic 64 "COM CHECK END"                radio 03 64 00 00 67
//   mic 61 (keep-alive)                   radio 03 61 00 00 64
//   mic 56 01|00 + 21 bytes (PTT)         radio 03 56 00 00 59
//   radio 58 / 5E / 5F / ...              mic 03 op 00 00 sum
// Framing: to the module AT+ADATA=00,NNN CR LF, the payload, CR LF; on the cable +ADATA:00,NNN CR LF, payload, CR LF.
// From the radio: +ADATA:nn,len (or +DATA:nn,len) CR LF, then len bytes. The radio's frames end in a sum byte
#include <string.h>
#include "debuglink/dl_fmt.h"
#include "hw.h"
#include "link.h"
#include "console.h"
#include "dlink.h"
#include "nr.h"
#include "settings.h"
#include "mcache.h"
#include "ui.h"
#include "menu.h"
#include "lcd.h"

link_t L;
bool link_bt_conn;

#define RETRY_MS	1000u
#define TRIES		4u
#define BUSY_MS		80u	// our radio answered busy (its UI task had not taken the last request)
#define FRAME_MAX	200u

// ---- receive: one parser per port ----
typedef struct {
	char line[72];
	uint8_t ln;
	uint16_t need, n;	// payload bytes still to come
	bool skip_lf;		// the LF after a tunnel header's CR
	uint8_t buf[FRAME_MAX];
} rx_t;
static rx_t rx[2];

static void on_frame(int port, const uint8_t *f, uint16_t n);
static void zone_poll(void);
static void zn_poll(uint32_t now);
// Zone names from our own radio firmware (bt01_rf.h 73), for the Zone list; asked for while the list is open
#define ZN_MAX	128u
static char zn_name[ZN_MAX][BT01_RF_ZONE_NAME + 1u];
static uint8_t zn_have[ZN_MAX / 8u];
static bool zn_fetch;
static uint16_t zn_next;	// the next zone to ask for
static uint32_t zn_wait_ms;	// a request out: its answer due by (0 none)
static uint8_t zn_tries;
static void on_line(int port, const char *s);

static int num_after(const char *s, char c)
{
	const char *p = strchr(s, c);
	if (p == NULL) {
		return -1;
	}
	int v = 0, d = 0;
	for (p++; *p >= '0' && *p <= '9'; p++, d++) {
		v = v * 10 + (*p - '0');
	}
	return d != 0 ? v : -1;
}

static void rx_byte(int port, uint8_t c)
{
	rx_t *r = &rx[port];
	if (port == PORT_BT) {
		dl_bt_rx(c);	// the debug link's BT SEND records the module's answer
	}
	if (r->skip_lf) {
		r->skip_lf = false;
		if (c == '\n') {
			return;
		}
	}
	if (r->need != 0u) {
		r->buf[r->n++] = c;
		if (r->n == r->need) {
			r->need = 0;
			on_frame(port, r->buf, r->n);
		}
		return;
	}
	if (c == '\r' || c == '\n') {
		if (r->ln == 0u) {
			return;
		}
		r->line[r->ln] = '\0';
		r->ln = 0;
		if (strncmp(r->line, "+ADATA:", 7) == 0 || strncmp(r->line, "+DATA:", 6) == 0) {
			int len = num_after(r->line, ',');
			if (len > 0 && len <= (int)FRAME_MAX) {
				r->need = (uint16_t)len;
				r->n = 0;
				r->skip_lf = c == '\r';
			}
			return;
		}
		on_line(port, r->line);
		return;
	}
	if (r->ln < sizeof r->line - 1u) {
		r->line[r->ln++] = (char)c;
	}
}

// ---- send ----
static void put3(char *o, unsigned v)
{
	o[0] = (char)('0' + v / 100u % 10u);
	o[1] = (char)('0' + v / 10u % 10u);
	o[2] = (char)('0' + v % 10u);
}

static void send_on(int port, const void *p, uint16_t n)
{
	char h[18];
	unsigned k;
	if (port == PORT_BT) {
		memcpy(h, "AT+ADATA=00,", 12);
		k = 12;
	} else {
		memcpy(h, "+ADATA:00,", 10);
		k = 10;
	}
	put3(h + k, n);
	h[k + 3] = '\r';
	h[k + 4] = '\n';
	uart_put(port, h, k + 5u);
	uart_put(port, p, n);
	uart_put(port, "\r\n", 2);
	L.tx_frames++;
	con_hex(TR_LINK, port == PORT_BT ? "link > bt" : "link > cable", p, n);
}

static void send(const void *p, uint16_t n)
{
	if (L.port >= 0) {
		send_on(L.port, p, n);
	}
}

volatile bool link_radio_off;

void link_power_off(void)
{
	if (L.state == L_RUN && L.rf) {
		static const uint8_t off[3] = {0x63, 0x01, 0x64};
		send(off, sizeof off);
	}
}

static void at(const char *cmd)
{
	uart_put(PORT_BT, "AT+", 3);
	uart_put(PORT_BT, cmd, (unsigned)strlen(cmd));
	uart_put(PORT_BT, "\r\n", 2);
	con_trace(TR_AT, "bt > AT+%s", cmd);
}

void link_at_raw(const char *line)
{
	uart_put(PORT_BT, line, (unsigned)strlen(line));
	uart_put(PORT_BT, "\r\n", 2);
	con_trace(TR_AT, "bt > %s", line);
}

static void ack(uint8_t op)
{
	uint8_t a[5] = {0x03, op, 0, 0, 0};
	a[4] = (uint8_t)(a[0] + a[1]);
	send(a, 5);
}

// ---- requests and commands that wait for an answer: one at a time, from a small queue ----
typedef struct {
	uint8_t f[24];
	uint8_t n;
	uint8_t op;		// answered by: 04 item (op 0x04) or 03 op
	uint8_t item;
} job_t;
#define JOBS 8u
static job_t jobs[JOBS];
static uint8_t jh, jt;
static job_t cur;
static bool busy;
static uint8_t tries;
static uint32_t job_ms;

static void queue(const uint8_t *f, uint8_t n, uint8_t op, uint8_t item)
{
	uint8_t nh = (uint8_t)((jh + 1u) % JOBS);
	if (nh == jt) {
		return;		// full: dropped
	}
	memcpy(jobs[jh].f, f, n);
	jobs[jh].n = n;
	jobs[jh].op = op;
	jobs[jh].item = item;
	jh = nh;
}

static void request(uint8_t item, uint8_t flag)
{
	uint8_t f[6] = {0x04, item, flag, 0, 0, 0};
	queue(f, 6, 0x04, item);
}

static void jobs_clear(void)
{
	jh = jt = 0;
	busy = false;
}

static void jobs_run(uint32_t now)
{
	if (busy) {
		if ((int32_t)(now - job_ms) < 0) {
			return;
		}
		if (++tries >= TRIES) {
			busy = false;	// no answer: given up
		} else {
			send(cur.f, cur.n);
			job_ms = now + RETRY_MS;
			return;
		}
	}
	if (jt == jh) {
		return;
	}
	cur = jobs[jt];
	jt = (uint8_t)((jt + 1u) % JOBS);
	busy = true;
	tries = 0;
	send(cur.f, cur.n);
	job_ms = now + RETRY_MS;
}

static void answered(uint8_t op, uint8_t item)
{
	if (busy && cur.op == op && cur.item == item) {
		busy = false;
	}
}

static bool idle(void)
{
	return !busy && jt == jh;
}

// ---- the start-up check ----
static const uint8_t sync_items[][2] = {
	{0x02, 0}, {0x05, 0}, {0x06, 0}, {0x09, 0}, {0x11, 0}, {0x29, 0},
	{0x2A, 0}, {0x2C, 1}, {0x2D, 1}, {0x51, 0}, {0x5A, 0},
};
#define SYNC_N	(sizeof sync_items / sizeof sync_items[0])
static uint8_t sync_i;
static bool end_sent;
static uint8_t mic_level = 16, nr_tx_radio, nr_rx_radio;

// ---- PTT ----
static uint8_t ptt_step;	// 1..3 +PTT=P lines, 4 the 56 frame; 0 none
static bool ptt_want;
static uint32_t ptt_ms;
static uint8_t ptt_tries;
static bool ptt_acked;
static uint32_t ptt_down_ms;
#define PTT_FRAME_MS	50u	// our own radio firmware keys on the first +PTT=P: one, then the 56 frame

static void ptt_frame(bool down)
{
	uint8_t f[23] = {0x56, down ? 0x01 : 0x00};
	send(f, sizeof f);
}

static void ptt_poll(uint32_t now)
{
	// PTT: +PTT=P three times 100 ms apart, then 56 01, resent each second until the radio acks; the release the same
	// way with one +PTT=R
	if (L.state == L_RUN && ptt_step != 0u && (int32_t)(now - ptt_ms) >= 0) {
		if (ptt_want && ptt_step <= 3u) {
			send("+PTT=P", 6);
			ptt_step = link_rf() ? 4u : (uint8_t)(ptt_step + 1u);
			ptt_ms = now + (link_rf() ? PTT_FRAME_MS : 100u);
		} else if (!ptt_acked && ptt_tries < TRIES) {
			if (!ptt_want && ptt_tries == 0u) {
				send("+PTT=R", 6);
			}
			ptt_frame(ptt_want);
			ptt_tries++;
			ptt_ms = now + RETRY_MS;
		} else {
			ptt_step = 0;
		}
	}
}

// ---- module and link timing ----
static uint8_t mod_step;
static bool mod_run;		// the module's start-up steps running (at power-on, or Bluetooth turned on again)
static uint32_t mod_ms;
static uint32_t hello_ms, alive_ms, last_rx_ms, clock_ms;
static uint8_t misses;
// The cable has the radio: the module is off meanwhile (Settings > Mic > Bluetooth unchanged). Its radio bursts ran into
// the cable's microphone line as a whine under the voice (a tester). The cable is asked again every 2 s while
// on Bluetooth, so plugging it in moves the link there
static bool bt_parked;
// Pulling the cable: noticed in about 2 s, not 6. The radio answers a keep-alive on the cable within a few ms, and with
// Bluetooth there is more to wait for (its own round trip, a garbled frame), so only the cable's are close together
#define CABLE_QUIET_MS	500u
#define CABLE_MISSES	4u
static uint32_t cable_ask_ms;

void link_init(void)
{
	memset(&L, 0, sizeof L);
	L.port = -1;
	L.state = L_MODULE;
	L.sync_total = (uint8_t)(SYNC_N + 1u);
	L.ch[0].number = L.ch[1].number = 0xFFFFu;
	mod_step = 0;
	mod_run = true;
	mod_ms = ms_now + 100u;
	hello_ms = ms_now + 500u;
}

static void hello(int port)
{
	static const uint8_t h[16] = {0x01, 'D', '5', '7', '8', 'U', 'V', ' ', 'C', 'O', 'M', ' ', 'M', 'O', 'D', 'E'};
	send_on(port, h, sizeof h);
}

static void restart_hello(void)
{
	if (L.state == L_RUN || L.audio) {
		con_log("link: lost the radio%s", L.audio ? " (speaker was on: cut off)" : "");
	}
	L.state = L_HELLO;
	L.moving = false;
	L.port = -1;
	L.rf = false;
	// PTT still held: the main loop sends it again once a radio answers
	ptt_want = false;
	ptt_step = 0;
	L.ptt = false;
	L.audio = false;	// a reception's end may be lost with the link: a new one starts quiet
	L.rf_ms = 0;
	memset(zn_have, 0, sizeof zn_have);	// another radio, or its zones changed: asked for again
	zn_fetch = false;
	jobs_clear();
	misses = 0;
	if (bt_parked) {
		bt_parked = false;	// the cable lost the radio: the module on again, set up as at start (AUTOCONN)
		if (!S.bt_off) {
			mod_step = 0;
			mod_run = true;
			mod_ms = ms_now + 100u;
			con_log("cable: lost the radio, Bluetooth on again");
		}
	}
	L.gen++;
}

// The start-up ends: hellos on the cable (and the module, when it answered) go on; a cable link is never touched
static void module_done(void)
{
	mod_run = false;
	if (L.state == L_MODULE) {
		L.state = L_HELLO;
	}
	L.gen++;
}

static void module_step(uint32_t now)
{
	if ((int32_t)(now - mod_ms) < 0) {
		return;
	}
	if (S.bt_off) {
		bt_power(false);	// Bluetooth off (Settings > Mic): the module stays unpowered
		module_done();
		return;
	}
	if (mod_step == 0u) {
		bt_power(true);	// the module on
		mod_step = 1;
		mod_ms = now + 600u;
	} else if (mod_step <= 8u) {
		if (L.module) {
			mod_step = 20;
			mod_ms = now + 100u;
			return;
		}
		at("VER?");
		mod_step++;
		mod_ms = now + 900u;
	} else if (mod_step < 20u) {
		module_done();		// no module answer: the cable may still have a radio
	} else {
		static const char *const init[] = {"AGHF=1", "MICGAIN=255", "AUTOCONN=1", "HFDISCOVER=1"};
		unsigned i = mod_step - 20u;
		if (i < sizeof init / sizeof init[0]) {
			at(init[i]);
			mod_step++;
			mod_ms = now + 200u;
		} else {
			module_done();
		}
	}
}

void link_bt_power(void)
{
	if (S.bt_off) {
		bt_power(false);	// the module unpowered: its link is gone at once, and no radio can find or reach it
		L.module = false;
		link_bt_conn = false;
		mod_run = false;
		if (L.port == PORT_BT) {
			restart_hello();
		} else if (L.state == L_MODULE) {
			L.state = L_HELLO;
		}
		con_log("Bluetooth off");
	} else if (bt_parked) {
		con_log("Bluetooth on: waits while the cable has the radio");
	} else {
		mod_step = 0;		// powered again and set up as at start; it reconnects to the radio it knew (AUTOCONN)
		mod_run = true;
		mod_ms = ms_now + 100u;
		con_log("Bluetooth on");
	}
	L.gen++;
}

// Our own radio firmware answers this with 'R' and sends its state frames (bt01_rf.h); any other acks 00
static void rf_hello(void)
{
	uint8_t h[23] = {BT01_RF_HELLO, 'R', 'F', BT01_RF_VERSION};
	h[22] = (uint8_t)(BT01_RF_HELLO + 'R' + 'F' + BT01_RF_VERSION);
	queue(h, sizeof h, 0x03, BT01_RF_HELLO);
}

// The link up: running, or moving from Bluetooth to the cable with the same radio (link_move)
bool link_up(void)
{
	return L.state == L_RUN || L.moving;
}

void link_poll(void)
{
	for (int p = 0; p < 2; p++) {
		for (int k = 0; k < 256; k++) {
			int c = uart_get(p);
			if (c < 0) {
				break;
			}
			rx_byte(p, (uint8_t)c);
		}
	}
	uint32_t now = ms_now;
	if (mod_run) {
		module_step(now);
	}
	if (L.state <= L_HELLO && L.port < 0 && (int32_t)(now - hello_ms) >= 0) {
		hello_ms = now + (link_bt_conn ? 400u : 1000u);	// linked: the radio is there, its data tunnel opens any moment
		hello(PORT_CABLE);
		if (L.state == L_HELLO && L.module) {
			hello(PORT_BT);
		}
	}
	if (L.state == L_SYNC && idle()) {
		if (sync_i < SYNC_N) {
			request(sync_items[sync_i][0], sync_items[sync_i][1]);
			sync_i++;
			L.sync_done = sync_i;
			L.gen++;
		} else if (!end_sent) {
			if (!L.moving || !L.rf) {
				rf_hello();	// a link that moved with our radio said it first (link_move)
			}
			static const uint8_t e[14] = {0x64, 'C', 'O', 'M', ' ', 'C', 'H', 'E', 'C', 'K', ' ', 'E', 'N', 'D'};
			queue(e, sizeof e, 0x03, 0x64);
			end_sent = true;
		} else {
			L.state = L_RUN;	// answered or not: carry on
			L.moving = false;
			L.sync_done = L.sync_total;
			last_rx_ms = alive_ms = now;
			clock_ms = now + 18000u;
			link_levels();
			L.gen++;
		}
	}
	if (L.state >= L_SYNC) {
		jobs_run(now);
		zone_poll();
		zn_poll(now);
	}
	// Not while PTT is held: the move would end the transmission
	if (L.state == L_RUN && L.port == PORT_BT && !L.ptt && (int32_t)(now - cable_ask_ms) >= 0) {
		cable_ask_ms = now + 2000u;
		hello(PORT_CABLE);	// a radio on the cable answers: the link moves there (on_frame)
	}
	if (L.state == L_RUN) {
		// Keep-alive: a 61 after a second without a radio frame, and at least every 1.5 s while the radio talks:
		// the radio's link timer runs on what the mic sends, so a reception over 4.5 s without one dropped the
		// link there and the end of the reception never came (the RX pill stayed). Six sent with no radio frame
		// between them on Bluetooth, or four on the cable, and the link is gone
		bool cab = L.port == PORT_CABLE;
		uint32_t gap = cab ? CABLE_QUIET_MS : 1000u;
		bool quiet = now - last_rx_ms > gap;
		if ((quiet && now - alive_ms > gap) || now - alive_ms > 1500u) {
			alive_ms = now;
			uint8_t k = 0x61;
			send(&k, 1);
			if (quiet && ++misses >= 2u) {
				con_log("link: no radio frame for %lu ms (%u keep-alives)", (unsigned long)(now - last_rx_ms), misses);
			}
			if (quiet && misses >= (cab ? CABLE_MISSES : 6u)) {
				restart_hello();
			}
		}
		if ((int32_t)(now - clock_ms) >= 0 && idle()) {
			clock_ms = now + 18000u;
			request(0x51, 0);
		}
	}
	ptt_poll(now);
}


// ---- the radio's settings, a copy kept on the mic (frames 77 / 78) ----
#define RS_MAX		160u	// rows kept (the radio has about 110)
#define RS_GROUPS	16u
static bt01_rf_set_t rs_head[RS_GROUPS];
static uint32_t rs_have;	// the heads that came, a bit a group
static bt01_rf_set_t rs_rows[RS_MAX];
static uint32_t rs_ms[RS_MAX];	// when each came
static uint8_t rs_n;
static uint8_t rs_gen_radio;
static uint32_t rs_gen;
static uint32_t rs_sync_ms;

static void rs_clear(void)
{
	rs_have = 0;
	rs_n = 0;
	rs_gen++;
}

static void rs_send(uint8_t op, uint8_t g, uint8_t i, uint8_t id, int32_t v)
{
	uint8_t f[23] = {BT01_RF_SET, op, g, i, id};
	bt01_rf_le32(f + 5, v);
	uint8_t s = 0;
	for (unsigned k = 0; k < 22u; k++) {
		s = (uint8_t)(s + f[k]);
	}
	f[22] = s;
	queue(f, sizeof f, 0x03, BT01_RF_SET);
}

void link_set_sync(void)
{
	rs_clear();
	rs_sync_ms = MS_STAMP();
	rs_send(BT01_RF_S_SYNC, 0, 0, 0, 0);
}

uint32_t link_set_sync_ms(void)
{
	return rs_sync_ms;
}

void link_set_put(const bt01_rf_set_t *r, uint8_t op, int32_t v)
{
	if (link_rf()) {
		rs_send(op, r->g, r->i, r->id, v);
	}
}

uint8_t link_set_groups(void)
{
	for (unsigned g = 0; g < RS_GROUPS; g++) {
		if ((rs_have >> g) & 1u) {
			return (uint8_t)(rs_head[g].value < (int32_t)RS_GROUPS ? rs_head[g].value : (int32_t)RS_GROUPS);
		}
	}
	return 0;
}

const bt01_rf_set_t *link_set_head(uint8_t g)
{
	return g < RS_GROUPS && ((rs_have >> g) & 1u) ? &rs_head[g] : NULL;
}

static int rs_find(uint8_t g, uint8_t i)
{
	for (unsigned k = 0; k < rs_n; k++) {
		if (rs_rows[k].g == g && rs_rows[k].i == i) {
			return (int)k;
		}
	}
	return -1;
}

const bt01_rf_set_t *link_set_row(uint8_t g, uint8_t i, uint32_t *ms)
{
	int k = rs_find(g, i);
	if (k < 0) {
		return NULL;
	}
	if (ms != NULL) {
		*ms = rs_ms[k];
	}
	return &rs_rows[k];
}

uint32_t link_set_gen(void)
{
	return rs_gen;
}

// The radio's Theme row (Settings > Display): the mic takes the radio's colors when it first sees them and each time
// they change there. The mic's own Theme setting holds until then. The radio lists Dark, Light, High contrast, Night
static void follow_theme(const bt01_rf_set_t *r)
{
	static const uint8_t from_radio[4] = {THEME_DARK, THEME_LIGHT, THEME_CONTRAST, THEME_NIGHT};
	static int32_t seen = -1;
	if (r->type != BT01_RF_ST_LIST || r->id != BT01_RF_SET_THEME || r->value < 0 || r->value > 3 ||
	    r->value == seen) {
		return;
	}
	seen = r->value;
	uint8_t t = from_radio[r->value];
	if (S.theme == t) {
		return;
	}
	S.theme = t;
	lcd_theme(t);
	settings_changed();
	if (menu_active()) {
		menu_draw(true);
	} else {
		ui_refresh();
	}
}

static void rs_frame(const uint8_t *f, uint16_t n)
{
	static bt01_rf_set_t r;
	if (!bt01_rf_set_parse(f, n, &r)) {
		return;
	}
	if (L.rf) {
		L.rf_ms = MS_STAMP();	// our radio's frame: it is there
	}
	if ((rs_have != 0u || rs_n != 0u) && r.gen != rs_gen_radio) {
		rs_clear();		// rows came or went on the radio: its new copy only
	}
	rs_gen_radio = r.gen;
	if (r.i == BT01_RF_SET_HEAD) {
		if (r.g < RS_GROUPS) {
			rs_head[r.g] = r;
			rs_have |= 1u << r.g;
		}
	} else {
		int k = rs_find(r.g, r.i);
		if (k < 0 && rs_n < RS_MAX) {
			k = rs_n++;
		}
		if (k >= 0) {
			rs_rows[k] = r;
			rs_ms[k] = MS_STAMP();
		}
		follow_theme(&r);
	}
	rs_gen++;
}

// --- The radio's pages (bt01_rf.h 79 / 7A) ---
static uint8_t pg_page;
static int pg_count = -1;
static pg_row_t pg_rows[PG_MAX];
static uint16_t pg_base;	// the first row kept: a window of PG_MAX rows that moves as the list scrolls
static char pg_body[PG_TEXT + 1u];
static uint8_t pg_parts, pg_got;	// the text's parts, and those that came (bit k: part k)
static uint32_t pg_gen;
static uint32_t pg_changes;	// rows that came with another label or value than they had (link_page_changes)
static struct {
	bool head, go;
	bool pre, live;		// its copy came from the store; its head came from the radio
	uint8_t key_scr;	// the screen as the mic knows it (the store's key): asked for, or opened by OK
	uint16_t key_arg;
	uint32_t kept;		// what the store's record says (mc_sum), 0 none
	uint16_t asked;		// rows asked for ahead of the screen (to keep the list whole in the store)
	uint16_t pick;		// the row OK was sent for (0xFFFF none)
	bool ahead, wrong;	// its screen opened ahead of the answer (ahead_*); the answer said elsewhere
	uint8_t ahead_scr;
	uint16_t ahead_arg;
	uint8_t scr, flags, go_kind, go_scr;
	uint16_t arg, go_arg;
	char title[BT01_RF_PROW_LABEL + 1u];
	char name[BT01_RF_PROW_LABEL + 1u];
} mn;

static void pg_send4(uint8_t page, uint8_t op, uint8_t b3, uint8_t b4, uint8_t b5)
{
	if (!link_rf()) {
		return;
	}
	uint8_t f[23] = {BT01_RF_PAGE, page, op, b3, b4, b5};
	uint8_t s = 0;
	for (unsigned k = 0; k < 22u; k++) {
		s = (uint8_t)(s + f[k]);
	}
	f[22] = s;
	queue(f, sizeof f, 0x03, BT01_RF_PAGE);
}

static void pg_send(uint8_t page, uint8_t op, uint16_t index)
{
	pg_send4(page, op, (uint8_t)index, (uint8_t)(index >> 8), 0);
}

// A list's rows asked for and on their way (fly_from, a page of BT01_RF_PAGE_ROWS): another LIST meanwhile makes the
// radio start again from there and drop the rest, so none goes until they came or stopped coming (FLY_MS without one)
#define FLY_MS		400u
static uint16_t fly_from = 0xFFFFu;
static uint32_t fly_ms;

static void pg_list(uint16_t from)
{
	if (fly_from != 0xFFFFu && MS_STAMP() - fly_ms < FLY_MS) {
		return;		// rows on their way: the caller asks again later (menu.c) if it still lacks them
	}
	fly_from = from;
	fly_ms = MS_STAMP();
	pg_send(pg_page, BT01_RF_PO_LIST, from);
}

// A new screen's copy: nothing of the last one
static void mn_clear(void)
{
	pg_page = BT01_RF_P_MENU;
	pg_count = -1;
	pg_base = 0;
	memset(pg_rows, 0, sizeof pg_rows);
	pg_body[0] = '\0';
	pg_parts = pg_got = 0;
	mn.head = false;
	mn.pre = mn.live = false;
	mn.kept = 0;
	mn.asked = 0;
	mn.title[0] = '\0';
	fly_from = 0xFFFFu;
	pg_gen++;
}

// A screen opened: its copy from the store, at once (the radio's rows then bring it up to date)
static void mn_key(uint8_t scr, uint16_t arg)
{
	mn_clear();
	mn.key_scr = scr;
	mn.key_arg = arg;
	const mc_rec_t *r = mc_get(scr, arg);
	if (r == NULL) {
		return;
	}
	memcpy(mn.title, r->title, sizeof mn.title);
	mn.title[sizeof mn.title - 1u] = '\0';
	mn.flags = r->flags;
	pg_count = r->count;
	if (r->tlen != 0u) {
		// the text above its rows: whole, as its parts would have made it
		memset(pg_body, 0, sizeof pg_body);
		memcpy(pg_body, mc_text(r), r->tlen < PG_TEXT ? r->tlen : PG_TEXT);
		pg_parts = (uint8_t)((r->tlen + BT01_RF_PAGE_TEXT - 1u) / BT01_RF_PAGE_TEXT);
		pg_got = (uint8_t)((1u << pg_parts) - 1u);
	}
	for (unsigned i = 0; i < r->n && i < PG_MAX; i++) {
		const mc_row_t *k = mc_row(r, i);
		memcpy(pg_rows[i].label, k->label, sizeof pg_rows[i].label);
		memcpy(pg_rows[i].value, k->value, sizeof pg_rows[i].value);
		pg_rows[i].label[sizeof pg_rows[i].label - 1u] = '\0';
		pg_rows[i].value[sizeof pg_rows[i].value - 1u] = '\0';
		pg_rows[i].flags = k->flags;
		pg_rows[i].go_kind = k->go_kind;
		pg_rows[i].go_scr = k->go_scr;
		pg_rows[i].go_arg = k->go_arg;
		pg_rows[i].have = true;
	}
	mn.head = mn.pre = true;
	mn.kept = r->sum;
}

static void mn_row(unsigned i, mc_row_t *o)
{
	memset(o, 0, sizeof *o);
	memcpy(o->label, pg_rows[i].label, MC_LABEL - 1u);
	memcpy(o->value, pg_rows[i].value, MC_VALUE - 1u);
	o->flags = pg_rows[i].flags;
	o->go_kind = pg_rows[i].go_kind;
	o->go_scr = pg_rows[i].go_scr;
	o->go_arg = pg_rows[i].go_arg;
}

// What came from the radio of the screen into the store, if what it says changed: its head, its text once whole, and
// its rows from the first as far as they came (up to PG_MAX). The rest of a list is asked for ahead, a page at a time,
// so the store holds the whole of it for the next time
static void mn_keep(void)
{
	static mc_rec_t r;
	if (!mn.live || pg_count < 0 || pg_base != 0u) {
		return;		// the head not come, or the list scrolled past the window
	}
	if (pg_parts != 0u && pg_got != (uint8_t)((1u << pg_parts) - 1u)) {
		return;		// its text not whole yet
	}
	unsigned want = (unsigned)pg_count < PG_MAX ? (unsigned)pg_count : PG_MAX, n = 0;
	while (n < want && pg_rows[n].fresh) {
		n++;
	}
	if (n < want && n != 0u && n % BT01_RF_PAGE_ROWS == 0u && mn.asked <= n) {
		mn.asked = (uint16_t)(n + 1u);
		pg_list((uint16_t)n);	// the next page, ahead
	}
	if (n < want && n % BT01_RF_PAGE_ROWS != 0u) {
		return;		// a page part way: kept when it is whole
	}
	memset(&r, 0, sizeof r);
	r.scr = mn.key_scr;
	r.arg = mn.key_arg;
	r.flags = mn.flags;
	r.count = (uint16_t)pg_count;
	r.n = (uint8_t)n;
	r.tlen = (uint16_t)(pg_parts * BT01_RF_PAGE_TEXT);	// its parts as they came (label, then value: zeros between)
	memcpy(r.title, mn.title, sizeof r.title - 1u);
	uint32_t sum = mc_sum(&r, pg_body, mn_row);
	if (sum != mn.kept) {
		mc_put(&r, pg_body, mn_row);
		mn.kept = sum;
	}
}

void link_menu_node(uint8_t scr, uint16_t arg)
{
	mn_key(scr, arg);
	mn.go = false;
	pg_send4(BT01_RF_P_MENU, BT01_RF_PO_NODE, scr, (uint8_t)arg, (uint8_t)(arg >> 8));
	fly_from = 0;		// the radio sends its head and first page by itself
	fly_ms = MS_STAMP();
}

void link_menu_pick(uint16_t index)
{
	mn.go = mn.ahead = mn.wrong = false;
	mn.pick = index;
	pg_send(BT01_RF_P_MENU, BT01_RF_PO_PICK, index);
	const pg_row_t *r = link_page_row(index);
	if (r != NULL && r->go_kind == BT01_RF_GO_OPEN) {
		// It opened a screen last time: that screen now, from the store, ahead of the radio's answer (pg_frame
		// checks the answer against it)
		mn.ahead = true;
		mn.ahead_scr = r->go_scr;
		mn.ahead_arg = r->go_arg;
		mn.go_kind = BT01_RF_GO_OPEN;
		mn.go_scr = r->go_scr;
		mn.go_arg = r->go_arg;
		mn.name[0] = '\0';
		mn_key(mn.ahead_scr, mn.ahead_arg);
		mn.go = true;
	}
	fly_from = 0;		// a screen it opens comes with its first page, unasked (none: FLY_MS ends the wait)
	fly_ms = MS_STAMP();
}

const char *link_menu_title(void)
{
	return mn.title;
}

bool link_menu_head(uint8_t *scr, uint16_t *arg, uint8_t *flags)
{
	*scr = mn.scr;
	*arg = mn.arg;
	*flags = mn.flags;
	return mn.head;
}

bool link_menu_live(uint8_t scr, uint16_t arg)
{
	return mn.live && mn.scr == scr && mn.arg == arg;
}

bool link_menu_go(uint8_t *kind, uint8_t *scr, uint16_t *arg, const char **name, bool *wrong)
{
	if (!mn.go) {
		return false;
	}
	mn.go = false;
	*wrong = mn.wrong;
	mn.wrong = false;
	*kind = mn.go_kind;
	*scr = mn.go_scr;
	*arg = mn.go_arg;
	*name = mn.name;
	return true;
}

void link_page_open(uint8_t page)
{
	pg_page = page;
	pg_count = -1;
	pg_base = 0;
	memset(pg_rows, 0, sizeof pg_rows);
	pg_gen++;
	fly_from = 0xFFFFu;
	pg_list(0);
}

void link_page_more(uint16_t from)
{
	if (from < pg_base || from + BT01_RF_PAGE_ROWS > pg_base + PG_MAX) {
		// past the window: it moves, so the rows asked for and those around them fit
		pg_base = from > PG_MAX / 2u ? (uint16_t)(from - PG_MAX / 2u) : 0u;
		memset(pg_rows, 0, sizeof pg_rows);
	}
	pg_list(from);
}

void link_page_text(uint16_t index)
{
	pg_body[0] = '\0';
	pg_parts = pg_got = 0;
	pg_gen++;
	pg_send(pg_page, BT01_RF_PO_OPEN, index);
}

void link_page_talk(uint16_t index)
{
	pg_send(pg_page, BT01_RF_PO_TALK, index);
}

uint8_t link_page(void)
{
	return pg_page;
}

int link_page_count(void)
{
	return pg_count;
}

const pg_row_t *link_page_row(uint16_t i)
{
	return i >= pg_base && (unsigned)(i - pg_base) < PG_MAX && pg_rows[i - pg_base].have ? &pg_rows[i - pg_base] : NULL;
}

const char *link_page_body(bool *whole)
{
	*whole = pg_parts != 0u && pg_got == (uint8_t)((1u << pg_parts) - 1u);	// PG_PARTS 8: a byte's bits
	return pg_body;
}

uint32_t link_page_changes(void)
{
	return pg_changes;
}

uint32_t link_page_gen(void)
{
	return pg_gen;
}

static void pg_frame(const uint8_t *f, uint16_t n)
{
	static bt01_rf_prow_t r;
	if (!bt01_rf_prow_parse(f, n, &r) || r.page != pg_page) {
		return;
	}
	L.rf_ms = MS_STAMP();
	if (r.kind == BT01_RF_PK_GO) {
		uint16_t picked = mn.pick;
		mn.pick = 0xFFFFu;
		if (mn.ahead) {
			mn.ahead = false;
			if (r.part == BT01_RF_GO_OPEN && (uint8_t)r.index == mn.ahead_scr && r.count == mn.ahead_arg) {
				pg_gen++;
				return;		// where the mic went already
			}
			mn.wrong = true;	// elsewhere: the screen opened ahead is left (menu.c rm_tick)
		} else if (r.part == BT01_RF_GO_OPEN && picked >= pg_base && (unsigned)(picked - pg_base) < PG_MAX &&
			   pg_rows[picked - pg_base].have) {
			// Where the row's OK went, kept with its screen: the next OK opens it at once
			pg_row_t *o = &pg_rows[picked - pg_base];
			o->go_kind = r.part;
			o->go_scr = (uint8_t)r.index;
			o->go_arg = r.count;
			mn_keep();
		}
		mn.go_kind = r.part;
		mn.go_scr = (uint8_t)r.index;
		mn.go_arg = r.count;
		memcpy(mn.name, r.label, sizeof mn.name);
		if (r.part == BT01_RF_GO_OPEN) {
			mn_key((uint8_t)r.index, r.count);	// the screen opened: its copy at once
			fly_from = 0;		// its first page on its way
			fly_ms = MS_STAMP();
		}
		mn.go = true;
		pg_gen++;
		return;
	}
	if (r.kind == BT01_RF_PK_HEAD) {
		if (mn.key_scr == BT01_RF_SCR_MENU) {
			// The main menu's head says whose it is: "<radio> <build>"; another radio: the store's copy isn't its
			uint32_t w = 0, b = 2166136261u;
			unsigned k = 0;
			for (; k < 8u && r.value[k] != '\0'; k++) {
				char c = r.value[k];
				w = w << 4 | (uint32_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
			}
			for (; r.value[k] != '\0'; k++) {
				b = (b ^ (uint8_t)r.value[k]) * 16777619u;
			}
			if (w != 0u && !mc_same(w, b)) {
				mc_radio(w, b);
				mn_key(mn.key_scr, mn.key_arg);
			}
		}
		if (!mn.pre) {
			uint8_t ks = mn.key_scr;
			uint16_t ka = mn.key_arg;
			uint16_t ff = fly_from;
			mn_clear();
			mn.key_scr = ks;
			mn.key_arg = ka;
			fly_from = ff;		// its first page still on its way
		}
		mn.scr = (uint8_t)r.index;
		mn.arg = r.count;
		mn.flags = r.flags;
		pg_parts = r.part <= PG_PARTS ? r.part : PG_PARTS;
		pg_got = 0;
		pg_body[0] = '\0';
		memcpy(mn.title, r.label, sizeof mn.title);
		mn.head = mn.live = true;
		pg_gen++;
		return;
	}
	if (r.kind == BT01_RF_PK_TEXT) {
		if (r.part < PG_PARTS) {
			// label then value, BT01_RF_PAGE_TEXT bytes a part (the value starts where a full label ends)
			char *o = pg_body + (size_t)r.part * BT01_RF_PAGE_TEXT;
			memset(o, 0, BT01_RF_PAGE_TEXT);
			memcpy(o, r.label, strlen(r.label));
			memcpy(o + BT01_RF_PROW_LABEL, r.value, strlen(r.value));
			pg_parts = (uint8_t)(r.count <= PG_PARTS ? r.count : PG_PARTS);
			pg_got |= (uint8_t)(1u << r.part);
			pg_body[PG_TEXT] = '\0';
			if (pg_page == BT01_RF_P_MENU) {
				mn_keep();
			}
		}
	} else {
		pg_count = r.count;
		if (fly_from != 0xFFFFu && r.index >= fly_from && r.index < fly_from + BT01_RF_PAGE_ROWS) {
			fly_ms = MS_STAMP();	// the page asked for, coming: done at its last row (or the list's)
			if (r.index + 1u >= fly_from + BT01_RF_PAGE_ROWS || r.index + 1u >= r.count) {
				fly_from = 0xFFFFu;
			}
		}
		if (r.kind == BT01_RF_PK_ROW && r.index >= pg_base && (unsigned)(r.index - pg_base) < PG_MAX) {
			pg_row_t *o = &pg_rows[r.index - pg_base];
			if (strncmp(o->label, r.label, sizeof o->label) != 0) {
				o->go_kind = 0;		// another row: where its OK goes isn't known
			}
			if (o->have && (strncmp(o->label, r.label, sizeof o->label) != 0 ||
					strncmp(o->value, r.value, sizeof o->value) != 0)) {
				pg_changes++;
			}
			memcpy(o->label, r.label, sizeof o->label);
			memcpy(o->value, r.value, sizeof o->value);
			o->flags = r.flags;
			o->have = true;
			o->fresh = true;
		}
		if (pg_page == BT01_RF_P_MENU && r.kind == BT01_RF_PK_ROW && r.index < PG_MAX) {
			mn_keep();
		}
	}
	pg_gen++;
}

void link_radio_fn(uint8_t keyfn, bool long_press)
{
	if (!link_rf()) {
		return;
	}
	uint8_t f[23] = {BT01_RF_FN, keyfn, long_press ? 1u : 0u};
	f[22] = (uint8_t)(f[0] + f[1] + f[2]);
	queue(f, sizeof f, 0x03, BT01_RF_FN);
}

void link_go(uint8_t kind, uint32_t value)
{
	if (!link_rf()) {
		return;
	}
	uint8_t f[23] = {BT01_RF_GO, kind, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16),
			 (uint8_t)(value >> 24)};
	uint8_t s = 0;
	for (unsigned i = 0; i < 22u; i++) {
		s = (uint8_t)(s + f[i]);
	}
	f[22] = s;
	queue(f, sizeof f, 0x03, BT01_RF_GO);
}

bool link_rf(void)
{
	return L.rf && L.rf_ms != 0u && ms_now - L.rf_ms < 6000u && link_up();
}

static bool zn_known(unsigned z)
{
	return z < ZN_MAX && ((zn_have[z >> 3] >> (z & 7u)) & 1u) != 0u;
}

const char *link_zone_name(uint8_t z)
{
	return zn_known(z) ? zn_name[z] : NULL;
}

void link_zone_names_fetch(void)
{
	zn_fetch = true;
	zn_next = 0;
	zn_wait_ms = 0;
	zn_tries = 0;
}

static void zn_poll(uint32_t now)
{
	if (!zn_fetch || !link_rf() || (zn_wait_ms != 0u && (int32_t)(now - zn_wait_ms) < 0) || !idle()) {
		return;
	}
	if (zn_wait_ms != 0u && ++zn_tries >= 3u) {
		zn_fetch = false;	// no answer three times: the radio can't, for now
		return;
	}
	while (zn_next < ZN_MAX && (((L.zones[zn_next >> 3] >> (zn_next & 7u)) & 1u) == 0u || zn_known(zn_next))) {
		zn_next++;	// the next zone the radio has whose name the mic doesn't
	}
	if (zn_next >= ZN_MAX) {
		zn_fetch = false;
		zn_wait_ms = 0;
		return;
	}
	uint8_t f[23] = {BT01_RF_ZONES, (uint8_t)zn_next, (uint8_t)(zn_next >> 8)};
	f[22] = (uint8_t)(f[0] + f[1] + f[2]);
	queue(f, sizeof f, 0x03, BT01_RF_ZONES);
	zn_wait_ms = (now + 1500u) | 1u;
}

static void zn_frame(const uint8_t *f, uint16_t n)
{
	static char nm[BT01_RF_ZONES_N][BT01_RF_ZONE_NAME + 1u];
	uint16_t first;
	int c = bt01_rf_zones_parse(f, n, &first, nm);
	if (c < 0) {
		return;
	}
	for (int k = 0; k < c; k++) {
		unsigned z = first + (unsigned)k;
		if (z < ZN_MAX) {
			memcpy(zn_name[z], nm[k], sizeof zn_name[z]);
			zn_have[z >> 3] |= (uint8_t)(1u << (z & 7u));
		}
	}
	if (c == 0 && first == zn_next) {
		zn_next++;	// no name for it: the next
	}
	zn_wait_ms = 0;
	zn_tries = 0;
	L.gen++;
}

void link_ptt(bool down)
{
	if (down == ptt_want) {
		return;
	}
	ptt_want = down;
	L.ptt = down;
	if (down) {
		ptt_down_ms = ms_now;
	}
	con_log("PTT %s", down ? "down" : "up");
	ptt_step = down ? 1u : 4u;
	ptt_tries = 0;
	ptt_acked = false;
	ptt_ms = ms_now;
	ptt_poll(ms_now);	// out now, not after the screen has drawn
	L.gen++;
}

// The main band: in our radio's dual watch the band PTT talks on (its info frame, bt01_rf.h dual bit 1, current at
// once); otherwise settings A byte 0x23 as read
static uint8_t main_band(void)
{
	if (link_rf() && (L.rfi.dual & 1u) != 0u) {
		return (L.rfi.dual >> 1) & 1u;
	}
	return L.rec05[35] != 0u ? 1u : 0u;
}

void link_channel_step(bool up)
{
	if (L.state != L_RUN) {
		return;
	}
	uint8_t b = main_band();
	// the position to go to, one past either end (0xFF below the first, the count above the
	// last) and the radio wraps it. The current one made the radio stay where it was
	uint8_t to = (uint8_t)(up ? L.ch[b].pos + 1u : L.ch[b].pos - 1u);
	uint8_t f[6] = {0x04, b ? 0x2D : 0x2C, 0x01, 0x55, to, up ? 1u : 0u};
	queue(f, 6, 0x04, f[1]);
}

void link_zone_step(bool up)
{
	if (L.state != L_RUN) {
		return;
	}
	uint8_t b = main_band();
	int z = L.zidx[b];
	for (int i = 0; i < 256; i++) {
		z = (z + (up ? 1 : 255)) & 255;
		bool there = (L.zones[z >> 3] >> (z & 7)) & 1u, hidden = (L.zones[32 + (z >> 3)] >> (z & 7)) & 1u;
		if (there && !hidden) {
			break;
		}
		if (i == 255) {
			return;		// no zone listed
		}
	}
	uint8_t f[23] = {0x08, 0x39, (uint8_t)z};
	queue(f, sizeof f, 0x03, 0x08);
	request(b ? 0x2A : 0x29, 0);
	request(b ? 0x2D : 0x2C, 1);
}

// ---- what comes in ----
static void copy_str(char *d, const uint8_t *s, unsigned n)
{
	unsigned i = 0;
	for (; i < n && s[i] != 0u; i++) {
		d[i] = (s[i] >= 0x20u && s[i] < 0x7Fu) ? (char)s[i] : '?';
	}
	d[i] = '\0';
}

static void channel(uint8_t b, const uint8_t *f, uint16_t n)
{
	chan_t *c = &L.ch[b];
	const uint8_t *d = f + 2;
	uint32_t v = 0;
	for (int i = 0; i < 4; i++) {
		v = v * 100u + (uint32_t)(d[i] >> 4) * 10u + (d[i] & 15u);
	}
	c->freq10 = v;
	c->flags = d[8];
	copy_str(c->name, d + 35, 16);
	if (n >= 120u) {
		c->pos = f[72];
		// the channel's number, 1-based, most significant byte first at d[0x43] (a radio may number them by their place
		// in the zone, as its Home's "2/4"); read one byte on (d[0x47], the zone's entry) it showed "Ch 257"
		uint16_t no = (uint16_t)(d[0x43] << 8 | d[0x44]);
		c->number = no != 0u ? (uint16_t)(no - 1u) : 0xFFFFu;
	}
	c->valid = true;
}

static void item(const uint8_t *f, uint16_t n)
{
	const uint8_t *d = f + 2;
	switch (f[1]) {
	case 0x02:
		copy_str(L.radio_ver, d, n > 3u && n - 3u < 15u ? n - 3u : 15u);
		break;
	case 0x05:
		if (n == 99u) {
			memcpy(L.rec05, d, 96);
			L.have05 = true;
			L.zidx[0] = d[23];
			L.zidx[1] = d[24];
		}
		break;
	case 0x09:
		if (n == 163u) {
			mic_level = d[70];
			memcpy(L.side, d + 63, 3);
			memcpy(L.side + 3, d + 80, 3);
			nr_tx_radio = d[83];
			nr_rx_radio = d[78];
			nr_levels(link_nr_tx(), nr_rx_radio);
		}
		break;
	case 0x11:
		if (n == 67u) {
			memcpy(L.zones, d, 64);
		}
		break;
	case 0x29:
	case 0x2A:
		if (n == 37u) {
			uint8_t b = f[1] == 0x2Au;
			copy_str(L.zname[b], d, 32);
			L.zidx[b] = d[32];
			L.ch[b].pos = d[33];
		}
		break;
	case 0x2C:
	case 0x2D:
		if (n >= 73u) {
			channel(f[1] == 0x2Du, f, n);
		}
		break;
	case 0x52:
		if (n == 94u) {
			memcpy(L.gps, d, sizeof L.gps);
			L.gps_ms = MS_STAMP();
		}
		break;
	case 0x51:
		if (n == 12u) {
			L.hour = d[0];
			L.minute = d[1];
			L.have_clock = true;
		}
		break;
	case 0x5A:
		if (n == 17u) {
			memcpy(L.status + 1, d, 14);
		}
		break;
	default:
		break;
	}
}

// The radio answered the hello on port: the link is there now, and what the mic shows is synced
static void take_port(int port)
{
	if (port == PORT_CABLE && !bt_parked) {
		// The module off while the cable has the radio: no whine on its line. With Bluetooth off in the settings
		// too, so turned on there it waits for the cable to lose the radio (link_bt_power)
		bt_power(false);
		L.module = false;
		link_bt_conn = false;
		mod_run = false;
		bt_parked = true;
		if (!S.bt_off) {
			con_log("cable: Bluetooth off while the cable has the radio");
		}
	}
	L.port = port;
	L.audio = false;
	L.state = L_SYNC;
	sync_i = 0;
	end_sent = false;
	misses = 0;
	jobs_clear();
	L.gen++;
}

// The cable plugged in while linked over Bluetooth: the same radio on another port, so the link stays up for the screen,
// an open menu and the beeps (link_up). Our radio's frames are asked for before the sync here, so that what a menu asks
// for meanwhile is known there
static void link_move(int port)
{
	L.moving = true;
	memset(zn_have, 0, sizeof zn_have);	// the cable's could be another radio: its zones asked for again
	zn_fetch = false;
	take_port(port);
	if (L.rf) {
		L.rf_ms = MS_STAMP();
		rf_hello();
	}
}

static void on_frame(int port, const uint8_t *f, uint16_t n)
{
	con_hex(TR_LINK, port == PORT_BT ? "link < bt" : "link < cable", f, n);
	if (n == 0u || f[0] == '+') {
		return;		// a text line in the tunnel (+RADIO OK)
	}
	uint8_t s = 0;
	for (uint16_t i = 0; i + 1u < n; i++) {
		s = (uint8_t)(s + f[i]);
	}
	if (n < 2u || s != f[n - 1u]) {
		return;		// garbled
	}
	if (L.port == PORT_BT && port == PORT_CABLE && f[0] == 0x03u && f[1] == 0x01u) {
		con_log("cable: the radio answered there, the link moves to the cable");
		link_move(port);
		return;
	}
	if (L.port < 0) {
		if (f[0] == 0x03u && f[1] == 0x01u) {
			take_port(port);
		}
		return;
	}
	if (port != L.port) {
		return;
	}
	L.rx_frames++;
	last_rx_ms = ms_now;
	misses = 0;
	uint8_t op = f[0];
	switch (op) {
	case 0x03:
		if (n >= 5u) {
			if (f[1] == 0x56u) {
				ptt_acked = true;
			}
			if (f[1] == BT01_RF_HELLO) {
				L.rf = f[2] == 'R';
				if (L.rf) {
					answered(0x03, f[1]);
					link_set_sync();	// the radio's settings, a copy for the menu
					link_levels();		// its volume (BT01_RF_VOL)
					break;
				}
			}
			bool ours = f[1] == BT01_RF_FN || f[1] == BT01_RF_GO || f[1] == BT01_RF_ZONES ||
				    f[1] == BT01_RF_SET || f[1] == BT01_RF_PAGE || f[1] == BT01_RF_VOL;
			if (ours && f[2] != 0u && busy && cur.op == 0x03u && cur.item == f[1]) {
				job_ms = MS_STAMP() + BUSY_MS;	// the radio still had the last one: again shortly
				break;
			}
			answered(0x03, f[1]);
		}
		break;
	case 0x04:
		item(f, n);
		answered(0x04, f[1]);
		L.gen++;
		break;
	case 0x5A:
		if (n == 16u) {
			bool was = L.status[12] != 0u && L.status[12] != 4u;
			bool is = f[12] != 0u && f[12] != 4u;
			memcpy(L.status, f, 16);
			if (was != is) {	// the radio's "look again": its main band's channel, long form
				request(main_band() ? 0x2D : 0x2C, 1);
			}
			L.gen++;
		}
		break;
	case BT01_RF_ZONES:
		zn_frame(f, n);
		break;
	case BT01_RF_SETTING:
		rs_frame(f, n);
		break;
	case BT01_RF_PROW:
		pg_frame(f, n);
		break;
	case BT01_RF_TALK: {
		uint8_t k = bt01_rf_talk_parse(f, n);
		if (k != BT01_RF_T_NONE) {
			con_log("radio: %s, %lu ms after PTT", k == BT01_RF_T_PERMIT ? "talk now" : "PTT refused",
				(unsigned long)(ms_now - ptt_down_ms));
			ui_talk(k == BT01_RF_T_PERMIT);
		}
		break;
	}
	case BT01_RF_NOTE: {
		static char t[BT01_RF_NOTE_LEN + 1u];
		if (bt01_rf_note_parse(f, n, t) && t[0] != '\0') {
			con_trace(TR_KEYS, "radio says %s", t);
			ui_radio_note(t);
		}
		break;
	}
	case BT01_RF_INFO:
		if (bt01_rf_info_parse(f, n, &L.rfi)) {
			const bt01_rf_info_t *ri = &L.rfi;
			if ((ri->flags & BT01_RF_RX) != 0u && (ri->caller_id != 0u || ri->caller[0] != '\0')) {
				if (ri->caller_id != 0u) {
					dl_fmt(L.call, sizeof L.call, "%lu %s", (unsigned long)ri->caller_id, ri->caller);
				} else {
					dl_fmt(L.call, sizeof L.call, "%s", ri->caller);
				}
			}
			L.rf = true;
			L.rf_ms = MS_STAMP();
			L.gen++;
		}
		break;
	case 0x5B:
		if (L.audio != (f[1] != 0u)) {
			con_log("radio: speaker %s (volume %u)", f[1] != 0u ? "on" : "off", link_volume());
		}
		L.audio = f[1] != 0u;
		L.gen++;
		break;
	case 0x5E:
		L.radio_tx = n >= 3u && f[1] != 0u;
		ack(op);
		L.gen++;
		break;
	case 0x58:
		if (n >= 30u) {
			if ((f[1] & 0x7Fu) == 0u) {
				L.call[0] = '\0';
			} else {
				char *o = L.call;
				for (int i = 6; i < 10; i++) {	// the ID, BCD
					if ((f[i] >> 4) != 0u || o != L.call) {
						*o++ = (char)('0' + (f[i] >> 4));
					}
					if ((f[i] & 15u) != 0u || o != L.call) {
						*o++ = (char)('0' + (f[i] & 15u));
					}
				}
				*o++ = ' ';
				copy_str(o, f + 10, (unsigned)(sizeof L.call - 1u - (unsigned)(o - L.call)));
			}
		}
		ack(op);
		L.gen++;
		break;
	case 0x52:
	case 0x53:
	case 0x59:
	case 0x5C:
	case 0x5F:
	case 0x60:
		ack(op);
		break;
	case 0x63:		// the radio is turning off, and the user asked the mic to follow
		ack(op);
		con_log("radio: turning off%s", n >= 3u && f[1] != 0u ? ", the mic follows" : "");
		if (n >= 3u && f[1] != 0u) {
			link_radio_off = true;
		}
		break;
	case 0x62:		// the radio went away
		ack(op);
		con_log("radio: left the link");
		restart_hello();
		break;
	default:
		break;
	}
}

static void on_line(int port, const char *s)
{
	con_trace(TR_AT, "%s < %s", port == PORT_BT ? "bt" : "cable", s);
	if (port != PORT_BT) {
		return;
	}
	if (strncmp(s, "+VER", 4) == 0) {
		L.module = true;
		copy_str(L.module_ver, (const uint8_t *)s + (s[4] == ':' || s[4] == '=' ? 5 : 4), sizeof L.module_ver - 1u);
		L.gen++;
	} else if (strncmp(s, "+CONN", 5) == 0 && strchr(s, '?') == NULL) {
		link_bt_conn = true;
		hello_ms = ms_now;	// ask now, not up to a second later
		L.gen++;
		con_log("module: linked (%s)", s);
	} else if (strncmp(s, "+DISC", 5) == 0) {
		link_bt_conn = false;
		L.gen++;
		con_log("module: link ended (%s)", s);
	} else if (strncmp(s, "+AUDIO", 6) == 0 || strncmp(s, "+SCO", 4) == 0 || strncmp(s, "+HF", 3) == 0) {
		con_log("module: %s", s);	// its voice link
	}
}

// ---- the menus' commands (menu.c) ----
bool link_vfo(uint8_t band)
{
	return L.rec05[13u + (band & 1u)] != 0u;
}

uint8_t link_main_band(void)
{
	return main_band();
}

void link_band_set(uint8_t b)
{
	if (L.state != L_RUN || b == main_band()) {
		return;
	}
	uint8_t f[23] = {0x08, 0x19, b};
	queue(f, sizeof f, 0x03, 0x08);
	request(0x05, 0);
	request(b ? 0x2A : 0x29, 0);
	request(b ? 0x2D : 0x2C, 1);
}

// Our radio takes 08 39 as one zone key (up when it names the next zone, else down), so a
// zone further away is reached one key at a time: a step, then 1.8 s for the radio to move and say so
static int16_t zone_target = -1;
static uint8_t zone_steps;
static uint32_t zone_ms;

void link_zone_goto(uint8_t z)
{
	zone_target = z;
	zone_steps = 0;
	zone_ms = ms_now;
}

bool link_zone_going(void)
{
	return zone_target >= 0;
}

static void zone_poll(void)
{
	if (zone_target < 0 || (int32_t)(ms_now - zone_ms) < 0 || !idle()) {
		return;
	}
	uint8_t b = main_band();
	if (L.state != L_RUN || L.zidx[b] == zone_target || zone_steps >= 64u) {
		zone_target = -1;
		return;
	}
	// the shorter way round, counted over the zones listed (item 11), as the zone keys skip the others
	int fwd = 0, back = 0;
	for (int z = L.zidx[b], i = 0; z != zone_target && i < 256; i++) {
		z = (z + 1) & 255;
		fwd += (L.zones[z >> 3] >> (z & 7)) & 1u;
	}
	for (int z = L.zidx[b], i = 0; z != zone_target && i < 256; i++) {
		z = (z + 255) & 255;
		back += (L.zones[z >> 3] >> (z & 7)) & 1u;
	}
	link_zone_step(fwd <= back);
	zone_steps++;
	zone_ms = ms_now + 1800u;
}

void link_gps_ask(void)
{
	if (L.state == L_RUN) {
		request(0x52, 0xFF);
	}
}

// Band A's volume (SET_RADIO, saved by an older build: the default)
static uint8_t volume_a(void)
{
	return S.volume <= 10u ? S.volume : VOLUME_DEFAULT;
}

// In a dual watch each band keeps its own volume: the keys and the menu set the main band's
static bool volume_on_b(void)
{
	return link_rf() && (L.rfi.dual & 1u) != 0u && main_band() == 1u;
}

uint8_t link_volume(void)
{
	return volume_on_b() && S.volume_b <= 10u ? S.volume_b : volume_a();	// band B's not set yet: as band A's
}

uint8_t link_volume_band(void)
{
	return link_rf() && (L.rfi.dual & 1u) != 0u ? main_band() : 0xFFu;
}

void link_volume_set(uint8_t v)
{
	if (volume_on_b()) {
		S.volume_b = v;
	} else {
		S.volume = v;
	}
}

uint8_t link_mic_gain(void)
{
	return S.mic_gain != SET_RADIO ? S.mic_gain : (mic_level > 16u ? 16u : mic_level);
}

uint8_t link_nr_tx(void)
{
	return S.nr_tx != SET_RADIO ? S.nr_tx : (uint8_t)(nr_tx_radio & 15u);
}

static bool muted;
void link_mute(bool on)
{
	muted = on;
	link_levels();
}

// The module's levels: the speaker 0 (off) or 165-255 in steps of 10 (the radio's 0-4 are 1-5), the microphone 15-255
// in steps of 16 (the radio's level 16 is the module's 255, 0 silent)
static void module_levels(void)
{
	char b[16] = "SPKGAIN=";
	uint8_t v = muted ? 0u : link_volume();
	put3(b + 8, v == 0u ? 0u : 155u + 10u * v);
	b[11] = '\0';
	at(b);
	uint8_t m = link_mic_gain();
	memcpy(b, "MICGAIN=", 8);
	put3(b + 8, m == 0u ? 0u : 16u * m - 1u);
	b[11] = '\0';
	at(b);
}

// Every level where it now belongs: the noise chip's at its next wake, the module's over Bluetooth, and our radio's
// own volume for the mic on either port
void link_levels(void)
{
	nr_levels(link_nr_tx(), nr_rx_radio);
	if (L.state != L_RUN) {
		return;
	}
	if (L.port == PORT_BT) {
		module_levels();
	}
	if (L.rf) {
		// The module's speaker gain did nothing (Off and 10 sounded the same, 2026-12-12): our radio plays to the mic at
		// this level instead (BT01_RF_VOL): band A's, then band B's + 1 for a dual watch (0: as band A's)
		uint8_t a = muted ? 0u : volume_a();
		uint8_t vb = muted ? 0u : S.volume_b <= 10u ? S.volume_b : a;
		uint8_t f[23] = {BT01_RF_VOL, a, (uint8_t)(vb + 1u)};
		f[22] = (uint8_t)(f[0] + f[1] + f[2]);
		queue(f, sizeof f, 0x03, BT01_RF_VOL);
	}
}

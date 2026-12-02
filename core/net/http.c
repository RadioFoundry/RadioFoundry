// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An HTTP/1.0 status server on port 80 (RFC 1945; docs/spec/tcp-services.md 5): static files (http_assets.h), the
// radio's state as JSON, the debug link's view sections as JSON, the screen as a BMP. GET and HEAD, one request per
// connection (Connection: close), no keep-alive, no chunking. With CONFIG_NET_WEBCTL, GET /ws upgrades to a WebSocket
// (RFC 6455 4.2) and the connection is handed to webctl.c. Responses are streamed into TCP as its buffer frees up:
// the files from flash, the screen straight from the frame buffer, JSON from one shared buffer (a second JSON request
// waits for it).
#include "config.h"
#if CONFIG_NET_HTTP	// the whole file
#include <string.h>
#include "net/net_svc.h"
#include "net/tcp.h"
#include "board.h"
#include "hal_time.h"
#include "radio/radio.h"
#include "codeplug/codeplug.h"
#include "ui/gfx.h"
#include "debuglink/dl_fmt.h"
#include "ui/fmt.h"
#if CONFIG_DEBUGLINK
#include "debuglink/debuglink.h"
#endif
#if CONFIG_NET_APRSIS
#include "net/aprsis.h"
#endif
#include "ui/ui.h"
#include "hostlink/hostlink.h"
#include "dmr/ipGateway.h"
#if CONFIG_MDNS
#include "net/mdns.h"
#endif
#if CONFIG_NET_WEBCTL
#include "net/ws.h"
#include "net/webctl.h"
#endif
#include "net/http_assets.h"
#include "http_assets_gen.h"	// the build's gen directory: core/net/http_assets/* (tools/gen_http_assets.py)

#ifndef RFOUNDRY_GIT
#define RFOUNDRY_GIT "unknown"
#endif

#define LINE_MAX	96	// request line ("GET /api/view?section=dmr_data_stats HTTP/1.1" and room)
#define HDR_MAX		208	// the longest header: an asset's, with Content-Encoding, or a reply to an allowed page
#define ORIGIN_MAX	40	// an allowed page's Origin, kept at the end of hdr until the reply (NUL included)
#define BUF_MAX		1536	// JSON bodies; a view section's text is rendered into its upper part first
#define VIEW_AT		512	// where the section's text goes (the JSON written from 0 never catches up with it)
#define REQ_TIMEOUT_MS	10000u
#define BMP_HEADER_MAX	118	// file header 14, BITMAPINFOHEADER 40, then 16 palette entries (bpp 4) at most
#define SHOT_HOLD_MS	1000u	// UI redraws are held while the screen goes out, so it is one frame
#define USB_SWITCH_MS	500u	// /api/usb: the answer goes out and the connection closes before the link goes away

enum { H_FREE, H_REQ, H_WAIT, H_SEND, H_WS };	// H_WS: webctl.c has the connection
enum { SRC_NONE, SRC_MEM, SRC_BUF, SRC_BMP };
// What the request's headers said about where it came from (tcp-services.md 5)
enum {
	HF_FOREIGN = 1,		// Origin: a page that isn't the radio's own
	HF_XSITE = 2,		// Sec-Fetch-Site: sent by another site's page
	HF_NAME = 4,		// Host: a name that isn't the radio's (a name pointed at it, not it)
	HF_ALLOWED = 8,		// Origin: a page allowed to use the radio (allowed_origin), kept at ORIGIN_AT
	HF_PREFLIGHT = 16,	// OPTIONS: a browser asking before an allowed page's request
};
#define ORIGIN_AT	(HDR_MAX - ORIGIN_MAX)

typedef struct {
	uint8_t state;
	uint8_t src;
	bool head;		// HEAD: the header only
	bool line_done;		// the request line is in
	bool at_bol;		// at the start of a header line (an empty one ends the request)
	uint8_t ln;
	uint8_t hn;		// the header line under way, in hdr (free until the response)
	uint8_t hf;		// HF_*
	bool cors;		// an API reply: an allowed page may read it
	bool cors_any;		// any page may read it (/status)
#if CONFIG_NET_WEBCTL
	bool ws;		// the 101 is going out: the connection is webctl's once it's sent
	char key[WS_KEY_LEN + 1];	// Sec-WebSocket-Key, "" = none
#endif
	char line[LINE_MAX];
	uint16_t hlen, hoff;
	char hdr[HDR_MAX];
	const uint8_t *body;
	uint32_t blen, boff;
	uint32_t since;
} hconn_t;

static hconn_t hc[TCP_CONNS];
static char buf[BUF_MAX];
static int buf_owner = -1;
static struct {
	uint32_t requests, ok, not_found, bad, busy_waits;
} st;
#if CONFIG_USB_SERIAL_REQUEST
static bool usb_serial_due;	// /api/usb?mode=serial was answered: the switch is asked for at usb_serial_at
static uint32_t usb_serial_at;
// What a browser tab shows for the moment the request takes: a web page on the host opens it, since it can't send
// UDP and may not fetch plain http, and the tab closes itself
static const char usb_serial_page[] =
	"<!doctype html><meta charset=utf-8><title>RadioFoundry</title>"
	"<p>The radio's USB is switching to a serial port. You can close this tab."
	"<script>setTimeout(function(){window.close()},300)</script>";
#endif

static void put16le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32le(uint8_t *p, uint32_t v)
{
	put16le(p, v);
	put16le(p + 2, v >> 16);
}

// ---- JSON ----

static const char *bool_s(bool b)
{
	return b ? "true" : "false";
}

// A channel tone as the tone picker writes it: "none", "100.0" (CTCSS), "D023N" / "D023I" (DCS)
static void json_tone(dl_text_t *t, const char *key, const subtone_t *tone)
{
	char text[8];
	sbuf_t b;

	sb_init(&b, text, sizeof(text));
	sb_tone(&b, tone);
	dl_text(t, ",\"%s\":", key);
	dl_json_str(t, text[0] ? text : "none");
}

void http_status_json(dl_text_t *t)
{
	static const char *const states[] = { "idle", "rx", "tx", "tx_denied" };
	const radio_view_t *v = net_radio_view();
	const channel_t *ch = &v->ch;
	const char *pw = board_power_name(v->power, v->ch.tx_hz);
	dl_text(t, "{\"radio\":");
	dl_json_str(t, board.name);
	dl_text(t, ",\"version\":\"%s\",\"uptime_s\":%u,\"state\":\"%s\",\"vfo\":%s,\"codeplug\":%u,\"zone\":%u,"
		"\"pos\":%u,\"zone_name\":", RFOUNDRY_GIT, (unsigned)(hal_millis() / 1000u),
		(v->state < 4) ? states[v->state] : "?", bool_s(v->vfo), (unsigned)codeplug_serial(), v->zone_index,
		v->zone_pos);
	dl_json_str(t, v->zone_name);
	dl_text(t, ",\"channel_number\":%u,\"channel\":", v->channel_number);
	dl_json_str(t, ch->name);
	dl_text(t, ",\"rx_hz\":%u,\"tx_hz\":%u,\"mode\":\"%s\",\"bw\":\"%s\",\"power\":", (unsigned)ch->rx_hz,
		(unsigned)ch->tx_hz, (ch->mode == RADIO_MODE_DMR) ? "dmr" : "fm", (ch->bw == RADIO_BW_25K) ? "25" : "12.5");
	dl_json_str(t, pw);
	json_tone(t, "rx_tone", &ch->rx_tone);
	json_tone(t, "tx_tone", &ch->tx_tone);
	dl_text(t, ",\"rssi_dbm\":%d,\"squelch\":%u", v->rssi_dbm, v->squelch);
	if (board_has_battery()) {	// a radio without a battery leaves both fields out
		dl_text(t, ",\"battery_pct\":%u,\"battery_mv\":%u", v->battery_pct, v->battery_mv);
	} else if (board_volts() == BOARD_VOLTS_SUPPLY) {
		dl_text(t, ",\"supply_mv\":%u", v->supply_mv);
	}
	dl_text(t, ",\"hotspot\":%s", bool_s(v->hotspot));
#if CONFIG_DMR
	if (ch->mode == RADIO_MODE_DMR) {
		dl_text(t, ",\"dmr\":{\"own_id\":%u,\"cc\":%u,\"ts\":%u,\"target\":%u,\"private\":%s,\"heard\":%u}",
			(unsigned)v->dmr.own_id, ch->color_code, ch->timeslot, (unsigned)v->dmr.target_id,
			bool_s(v->dmr.target_private), (unsigned)v->dmr.call.src);
	}
#endif
	ui_app_status_t ui;

	ui_get_status(&ui);
	dl_text(t, ",\"led_green\":%s,\"led_red\":%s,\"backlight\":%u,\"draws\":%u", bool_s((v->leds & RADIO_LED_GREEN) != 0),
		bool_s((v->leds & RADIO_LED_RED) != 0), ui_backlight(), (unsigned)ui.draws);
	dl_text(t, ",\"tcp_open\":%u}\n", (unsigned)tcp_open_count());
}

#if CONFIG_DEBUGLINK
// A number as JSON accepts it: -?(0|[1-9][0-9]*)
static bool is_number(const char *s, size_t n)
{
	size_t i = (n > 0 && s[0] == '-') ? 1u : 0u;

	if ((i >= n) || (n - i > 10) || ((s[i] == '0') && (n - i > 1))) {
		return false;
	}
	for (; i < n; i++) {
		if ((s[i] < '0') || (s[i] > '9')) {
			return false;
		}
	}
	return true;
}

// A view section's key=value lines as one flat JSON object; numbers stay numbers, the rest are strings
static bool view_json(dl_text_t *t, const char *query)
{
	int section = -1;
	const char *q = (query != NULL) ? strstr(query, "section=") : NULL;

	if (q == NULL) {
		const char *sep = "";

		dl_text(t, "{\"sections\":[");
		// A build can leave a section out: its name is NULL and the ones after it are still there
		for (uint8_t i = 0; i < DL_VIEW_COUNT; i++) {
			if (debuglink_view_name(i) != NULL) {
				dl_text(t, "%s\"%s\"", sep, debuglink_view_name(i));
				sep = ",";
			}
		}
		dl_text(t, "]}\n");
		return true;
	}
	q += 8;
	size_t qn = strcspn(q, "&");

	for (uint8_t i = 0; i < DL_VIEW_COUNT; i++) {
		const char *nm = debuglink_view_name(i);

		if ((nm != NULL) && (strlen(nm) == qn) && (memcmp(nm, q, qn) == 0)) {
			section = i;
		}
	}
	if ((section < 0) && (qn > 0) && (qn <= 2) && (q[0] >= '0') && (q[0] <= '9')) {
		section = (qn == 2) ? ((q[0] - '0') * 10 + (q[1] - '0')) : (q[0] - '0');
		if (debuglink_view_name((uint8_t)section) == NULL) {
			section = -1;
		}
	}
	if (section < 0) {
		return false;
	}
	dl_text_t v;

	dl_text_init(&v, buf + VIEW_AT, BUF_MAX - VIEW_AT);
	debuglink_view_section((uint8_t)section, net_radio_view(), &v);
	const char *p = buf + VIEW_AT, *end = p + v.len;
	bool first = true;

	dl_text(t, "{");
	while (p < end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		const char *eq;

		if (nl == NULL) {
			nl = end;
		}
		eq = memchr(p, '=', (size_t)(nl - p));
		if (eq != NULL) {
			char key[48], val[96];
			size_t kn = (size_t)(eq - p), vn = (size_t)(nl - eq - 1);

			kn = (kn < sizeof(key) - 1) ? kn : sizeof(key) - 1;
			vn = (vn < sizeof(val) - 1) ? vn : sizeof(val) - 1;
			memcpy(key, p, kn);
			key[kn] = '\0';
			memcpy(val, eq + 1, vn);
			val[vn] = '\0';
			dl_text(t, "%s", first ? "" : ",");
			dl_json_str(t, key);
			dl_text(t, ":");
			if (is_number(val, vn)) {
				dl_text(t, "%s", val);
			} else {
				dl_json_str(t, val);
			}
			first = false;
		}
		p = nl + 1;
	}
	dl_text(t, "}\n");
	return true;
}
#endif

// ---- responses ----

static const char *reason(int code)
{
	switch (code) {
	case 101: return "Switching Protocols";
	case 200: return "OK";
	case 204: return "No Content";
	case 400: return "Bad Request";
	case 403: return "Forbidden";
	case 404: return "Not Found";
	case 405: return "Method Not Allowed";
	case 414: return "URI Too Long";
	case 503: return "Service Unavailable";
	default: return "Error";
	}
}

// The header in hdr, n long, ends in "Access-Control-Allow-Origin: ": the allowed page's Origin follows, kept at
// ORIGIN_AT since its header line, then the header's end. Returns the header's length
static size_t with_origin(hconn_t *h, size_t n)
{
	size_t on = strlen(h->hdr + ORIGIN_AT);

	memmove(h->hdr + n, h->hdr + ORIGIN_AT, on);	// n < ORIGIN_AT - 4, and on < ORIGIN_MAX: it fits
	memcpy(h->hdr + n + on, "\r\n\r\n", 4);
	return n + on + 4;
}

static void respond_enc(int c, int code, const char *type, uint8_t src, const void *body, uint32_t len, bool gz)
{
	hconn_t *h = &hc[c];

	bool echo = h->cors && (h->hf & HF_ALLOWED);
	size_t n = dl_fmt(h->hdr, echo ? ORIGIN_AT - 4 : sizeof(h->hdr),
			  "HTTP/1.0 %d %s\r\nContent-Type: %s\r\n%sContent-Length: %u\r\nConnection: close\r\n"
			  "Cache-Control: no-store\r\n%s",
			  code, reason(code), type, gz ? "Content-Encoding: gzip\r\n" : "", (unsigned)len,
			  echo ? "Access-Control-Allow-Origin: " : h->cors_any ? "Access-Control-Allow-Origin: *\r\n\r\n" : "\r\n");

	h->hlen = (uint16_t)(echo ? with_origin(h, n) : n);
	h->hoff = 0;
	h->src = src;
	h->body = body;
	h->blen = h->head ? 0 : len;
	h->boff = 0;
	h->state = H_SEND;
	if (code == 200) {
		st.ok++;
	} else if (code == 404) {
		st.not_found++;
	} else {
		st.bad++;
	}
}

static void respond(int c, int code, const char *type, uint8_t src, const void *body, uint32_t len)
{
	respond_enc(c, code, type, src, body, len, false);
}

static void fail(int c, int code)
{
	respond(c, code, "text/plain", SRC_MEM, NULL, 0);	// the status line says it all
}

bool http_screen_ok(void)
{
	const hal_display_t *d = board.display;

	return (d != NULL) && (gfx_framebuffer() != NULL) && ((d->bpp == 1) || (GFX_INDEXED && d->bpp == 4) ||
	       ((d->bpp == 16) && ((uint32_t)d->width * d->height * 2u <= GFX_FB_BYTES)));
}

// The screen goes out at the panel's own depth, so a 1 or 4 bpp frame is 16 or 4 times smaller than as RGB565
// (over PPP at 115200 baud a 240x320 screen takes about 4 s instead of 15): file header, BITMAPINFOHEADER, then the
// palette (bpp 1, 4) or the three BI_BITFIELDS masks (bpp 16)
static uint32_t bmp_header(void)
{
	uint8_t bpp = board.display->bpp;

	return 54u + ((bpp == 16) ? 12u : (4u << bpp));
}

static uint32_t bmp_row(void)
{
	return (((uint32_t)board.display->width * board.display->bpp + 31u) / 32u) * 4u;
}

static uint32_t bmp_size(void)
{
	return bmp_header() + bmp_row() * board.display->height;
}

static void put_bgr(uint8_t *p, color_t c)
{
	p[0] = (uint8_t)((c & 0x1Fu) << 3);
	p[1] = (uint8_t)(((c >> 5) & 0x3Fu) << 2);
	p[2] = (uint8_t)((c >> 11) << 3);
	p[3] = 0;
}

// Bytes of the BMP at off: a top-down (negative height) bitmap of the panel. bpp 1 and 4: the frame's rows as they
// are (both pack the leftmost pixel in the high bits, as BMP does; gfx_read_packed), with gfx_palette. bpp 16:
// BI_BITFIELDS RGB565
static void bmp_bytes(uint32_t off, uint8_t *out, size_t n)
{
	const hal_display_t *d = board.display;
	uint32_t head = bmp_header(), row = bmp_row(), raw = ((uint32_t)d->width * d->bpp + 7u) / 8u;
	uint8_t h[BMP_HEADER_MAX];

	if (off < head) {
		memset(h, 0, sizeof(h));
		h[0] = 'B';
		h[1] = 'M';
		put32le(h + 2, bmp_size());
		put32le(h + 10, head);
		put32le(h + 14, 40);
		put32le(h + 18, d->width);
		put32le(h + 22, (uint32_t)-(int32_t)d->height);
		put16le(h + 26, 1);
		put16le(h + 28, d->bpp);
		put32le(h + 34, row * d->height);
		if (d->bpp == 16) {
			put32le(h + 30, 3);	// BI_BITFIELDS
			put32le(h + 54, 0xF800u);
			put32le(h + 58, 0x07E0u);
			put32le(h + 62, 0x001Fu);
		} else {
			put32le(h + 46, 1u << d->bpp);	// colors used
			for (uint8_t i = 0; i < (1u << d->bpp); i++) {
				put_bgr(h + 54 + 4u * i, gfx_palette(i));
			}
		}
	}
	for (size_t i = 0; i < n; i++, off++) {
		if (off < head) {
			out[i] = h[off];
		} else {
			uint32_t p = off - head, y = p / row, x = p % row;

			if (x >= raw) {
				out[i] = 0;
			} else if (d->bpp == 16) {
				gfx_read_rgb565(y * raw + x, &out[i], 1);
			} else {
				gfx_read_packed(y * raw + x, &out[i], 1);	// the panel's rows, also from a safe-area frame buffer
			}
		}
	}
	// Held while it goes out; the last byte lets the UI draw again at once (a page polling the screen would
	// otherwise keep it frozen)
	gfx_hold((off >= bmp_size()) ? 0 : hal_millis() + SHOT_HOLD_MS);
}

static bool claim_buf(int c)
{
	if ((buf_owner >= 0) && (buf_owner != c)) {
		return false;
	}
	buf_owner = c;
	return true;
}

static void release(int c)
{
	if (buf_owner == c) {
		buf_owner = -1;
	}
	hc[c].state = H_FREE;
}

// Sent by a page in a browser that is neither the radio's own nor an allowed one (tcp-services.md 5). Programs
// outside a browser send neither header
#if CONFIG_NET_WEBCTL || CONFIG_NET_APRSIS
static bool other_page(const hconn_t *h)
{
	return (h->hf & HF_FOREIGN) || ((h->hf & HF_XSITE) && !(h->hf & HF_ALLOWED));
}
#endif

// The request line is in h->line: pick the response
static void dispatch(int c)
{
	hconn_t *h = &hc[c];
	char *sp1 = strchr(h->line, ' ');
	char *path = (sp1 != NULL) ? sp1 + 1 : NULL;
	char *sp2 = (path != NULL) ? strchr(path, ' ') : NULL;

	st.requests++;
	if ((sp1 == NULL) || (sp2 == NULL)) {
		fail(c, 400);
		return;
	}
	*sp1 = '\0';
	*sp2 = '\0';
	h->head = strcmp(h->line, "HEAD") == 0;
	if ((strcmp(h->line, "OPTIONS") == 0) && (h->hf & HF_ALLOWED)) {
		// An allowed page's request that the browser asks about first (a public page reaching a private address):
		// yes, for that page
		size_t n = dl_fmt(h->hdr, ORIGIN_AT - 4, "HTTP/1.0 %d %s\r\nAccess-Control-Allow-Private-Network: true\r\n"
				  "Content-Length: 0\r\nConnection: close\r\nAccess-Control-Allow-Origin: ", 204, reason(204));

		h->hlen = (uint16_t)with_origin(h, n);
		h->hoff = 0;
		h->src = SRC_NONE;
		h->blen = 0;
		h->boff = 0;
		h->state = H_SEND;
		st.ok++;
		return;
	}
	if (!h->head && (strcmp(h->line, "GET") != 0)) {
		fail(c, 405);
		return;
	}
	char *query = strchr(path, '?');

	if (query != NULL) {
		*query++ = '\0';
	}
	// The static files, gzip compressed with CONFIG_NET_HTTP_GZIP: sent so whatever the request's Accept-Encoding
	// (without one any coding is acceptable, RFC 9110 12.5.3; every browser takes gzip; curl needs --compressed)
	for (int i = 0; i < HTTP_ASSET_COUNT; i++) {
		if (strcmp(path, http_assets[i].path) == 0) {
			respond_enc(c, 200, http_assets[i].type, SRC_MEM, http_assets[i].data, http_assets[i].length,
				    http_assets[i].gzip != 0);
			return;
		}
	}
	// The radio's data and controls answer only at the radio's own names (its address or its .local name). The
	// page's files above answer at any name
	if (h->hf & HF_NAME) {
		fail(c, 403);
		return;
	}
	h->cors = true;
#if CONFIG_NET_WEBCTL
	if (strcmp(path, "/ws") == 0) {
		char acc[WS_ACCEPT_LEN + 1];

		if (h->head || !ws_accept(h->key, strlen(h->key), acc)) {
			fail(c, 400);	// not a WebSocket handshake
			return;
		}
		if (other_page(h)) {
			fail(c, 403);	// the radio's own page or an allowed one: a browser says which page opens it
			return;
		}
		if (webctl_conn() >= 0) {
			fail(c, 503);	// one client at a time
			return;
		}
		h->hlen = (uint16_t)dl_fmt(h->hdr, sizeof(h->hdr), "HTTP/1.1 101 %s\r\nUpgrade: websocket\r\n"
					   "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", reason(101), acc);
		h->hoff = 0;
		h->src = SRC_NONE;
		h->blen = 0;
		h->boff = 0;
		h->ws = true;
		h->state = H_SEND;
		st.ok++;
		return;
	}
#endif
	if (strcmp(path, "/api/screen.bmp") == 0) {
		if (!http_screen_ok()) {
			fail(c, 404);
			return;
		}
		respond(c, 200, "image/bmp", SRC_BMP, NULL, bmp_size());
		return;
	}
#if CONFIG_USB_SERIAL_REQUEST
	if (strcmp(path, "/api/usb") == 0) {
		// The USB personality back to serial, for a tool that needs the serial port (docs/spec/usb-network.md 1):
		// from the host only, and only over the USB network link (not PPP, which is the serial port)
		if (tcp_remote_ip(c) != ipGatewayHostIP()) {
			fail(c, 403);
			return;
		}
		if ((query == NULL) || (strcmp(query, "mode=serial") != 0) || !hostlink_network_mode()) {
			fail(c, 400);
			return;
		}
		if (!h->head) {
			usb_serial_due = true;
			usb_serial_at = hal_millis() + USB_SWITCH_MS;
		}
		respond(c, 200, "text/html", SRC_MEM, usb_serial_page, sizeof(usb_serial_page) - 1);
		return;
	}
#endif
	bool status = strcmp(path, "/status") == 0;

	h->cors_any = status;	// any page on the host may poll the status (no position in it); the rest only allowed pages
	bool viewp = strcmp(path, "/api/view") == 0;
#if CONFIG_NET_APRSIS
	bool setp = strcmp(path, "/api/aprsis") == 0;
#else
	bool setp = false;
#endif

	if (!status && !viewp && !setp) {
		fail(c, 404);
		return;
	}
	if (!claim_buf(c)) {
		*sp1 = ' ';	// the request line as it came, for the second dispatch
		*sp2 = ' ';
		if (query != NULL) {
			query[-1] = '?';
		}
		h->state = H_WAIT;	// another JSON response is going out: dispatched again when it's done
		st.busy_waits++;
		return;
	}
	dl_text_t t;
	bool ok = true;

	dl_text_init(&t, buf, BUF_MAX);
	if (status) {
		http_status_json(&t);
	} else if (viewp) {
#if CONFIG_DEBUGLINK
		ok = view_json(&t, query);
#else
		ok = false;
#endif
	} else {
#if CONFIG_NET_APRSIS
		// The APRS-IS client's settings, changed from the host only (not from beyond it), and not by another site's
		// page in a browser there unless it is an allowed one
		int code = other_page(h) ? 403 : aprsis_http(&t, query, tcp_remote_ip(c));

		if (code != 200) {
			buf_owner = -1;
			fail(c, code);
			return;
		}
#endif
	}
	if (!ok || t.full) {
		buf_owner = -1;
		fail(c, ok ? 500 : 404);
		return;
	}
	respond(c, 200, "application/json", SRC_BUF, buf, (uint32_t)t.len);
}

static void send_more(int c)
{
	hconn_t *h = &hc[c];
	uint8_t chunk[64];

	while (h->state == H_SEND) {
		int room = tcp_space(c);

		if (room <= 0) {
			return;
		}
		if (h->hoff < h->hlen) {
			int n = tcp_write(c, h->hdr + h->hoff, h->hlen - h->hoff);

			h->hoff = (uint16_t)(h->hoff + n);
			continue;
		}
		if (h->boff >= h->blen) {
#if CONFIG_NET_WEBCTL
			if (h->ws) {
				h->state = H_WS;
				webctl_open(c, hal_millis());
				return;
			}
#endif
			tcp_close(c);
			release(c);
			return;
		}
		uint32_t n = h->blen - h->boff;

		if (n > (uint32_t)room) {
			n = (uint32_t)room;
		}
		if (h->src == SRC_BMP) {
			n = (n > sizeof(chunk)) ? sizeof(chunk) : n;
			bmp_bytes(h->boff, chunk, n);
			n = (uint32_t)tcp_write(c, chunk, (int)n);
		} else {
			n = (uint32_t)tcp_write(c, h->body + h->boff, (int)n);
		}
		h->boff += n;
	}
}

static void h_opened(int c)
{
	memset(&hc[c], 0, sizeof(hc[c]));
	hc[c].state = H_REQ;
	hc[c].since = hal_millis();
}

// The value of header line l when it is field name (lower case, with its colon), else NULL. Field names are
// case-insensitive (RFC 9110 5.1)
static const char *field(const char *l, const char *name)
{
	for (; *name != '\0'; name++, l++) {
		char ch = *l;

		if ((ch >= 'A') && (ch <= 'Z')) {
			ch = (char)(ch - 'A' + 'a');
		}
		if (ch != *name) {
			return NULL;
		}
	}
	while ((*l == ' ') || (*l == '\t')) {
		l++;
	}
	return l;
}

// One of the radio's addresses: its own on the link, or the one any radio answers at
static bool own_ip(uint32_t ip)
{
	return (ip != 0) && ((ip == ipGatewayRadioIP()) || (ip == IPGW_ANY_RADIO_IP));
}

// host[:port], n long: an IPv4 address (*ip, else 0) or the radio's mDNS name; false for anything else
static bool own_host(const char *v, size_t n, uint32_t *ip)
{
	const char *colon = memchr(v, ':', n);

	*ip = 0;
	if (colon != NULL) {
		for (const char *p = colon + 1; p < v + n; p++) {
			if ((*p < '0') || (*p > '9')) {
				return false;
			}
		}
		n = (size_t)(colon - v);
	}
	uint32_t part = 0, a = 0;
	uint8_t dots = 0;
	bool digits = n > 0;

	for (size_t i = 0; digits && (i < n); i++) {
		if (v[i] == '.') {
			digits = (i > 0) && (v[i - 1] != '.') && (++dots <= 3);
			a = (a << 8) | part;
			part = 0;
		} else if ((v[i] >= '0') && (v[i] <= '9') && (part * 10u + (uint32_t)(v[i] - '0') <= 255u)) {
			part = part * 10u + (uint32_t)(v[i] - '0');
		} else {
			digits = false;
		}
	}
	if (digits && (dots == 3) && (v[n - 1] != '.')) {
		*ip = (a << 8) | part;
		return true;
	}
#if CONFIG_MDNS
	const char *name = mdnsHostName();
	size_t nn = strlen(name);

	if ((nn == 0) || (n != nn + 6)) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		char ch = v[i], want = (i < nn) ? name[i] : ".local"[i - nn];

		if ((ch >= 'A') && (ch <= 'Z')) {
			ch = (char)(ch - 'A' + 'a');
		}
		if ((want >= 'A') && (want <= 'Z')) {
			want = (char)(want - 'A' + 'a');
		}
		if (ch != want) {
			return false;
		}
	}
	return true;
#else
	return false;
#endif
}

// Whether a and b, n long, are the same but for case
static bool same_ci(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		char x = a[i], y = b[i];

		if ((x >= 'A') && (x <= 'Z')) {
			x = (char)(x - 'A' + 'a');
		}
		if (x != y) {
			return false;
		}
	}
	return true;
}

// An Origin, n long, of a page allowed to use the radio from a browser: the project's site (radiofoundry.org or a
// name under it) and pages served on the host itself (localhost, 127.0.0.1), over http or https, any port. Matched
// whole, so radiofoundry.org.example.com is not one. Longer than ORIGIN_MAX - 1: not one (it is kept for the reply)
static bool allowed_origin(const char *v, size_t n)
{
	static const char site[] = "radiofoundry.org";
	size_t sn = sizeof(site) - 1;

	if (n >= ORIGIN_MAX) {
		return false;
	}
	if ((n > 7) && same_ci(v, "http://", 7)) {
		v += 7;
		n -= 7;
	} else if ((n > 8) && same_ci(v, "https://", 8)) {
		v += 8;
		n -= 8;
	} else {
		return false;
	}
	const char *colon = memchr(v, ':', n);

	if (colon != NULL) {
		if (colon + 1 == v + n) {
			return false;
		}
		for (const char *p = colon + 1; p < v + n; p++) {
			if ((*p < '0') || (*p > '9')) {
				return false;
			}
		}
		n = (size_t)(colon - v);
	}
	if (((n == 9) && same_ci(v, "localhost", 9)) || ((n == 9) && (memcmp(v, "127.0.0.1", 9) == 0))) {
		return true;
	}
	if ((n < sn) || !same_ci(v + n - sn, site, sn)) {
		return false;
	}
	if (n == sn) {
		return true;
	}
	// A name under it: labels of letters, digits and hyphens, the last one before the site's
	if ((n < sn + 2) || (v[n - sn - 1] != '.')) {
		return false;
	}
	for (size_t i = 0; i < n - sn - 1; i++) {
		char ch = v[i];
		bool ok = ((ch >= 'a') && (ch <= 'z')) || ((ch >= 'A') && (ch <= 'Z')) || ((ch >= '0') && (ch <= '9')) ||
			  (ch == '-') || ((ch == '.') && (i > 0) && (v[i - 1] != '.'));

		if (!ok) {
			return false;
		}
	}
	return (v[0] != '.') && (v[n - sn - 2] != '.');	// no empty label
}

// A header line is in: the ones that say where the request comes from (HF_*), and Sec-WebSocket-Key for /ws.
// Host: any address (a page can't make a browser send one it isn't loaded from) or the radio's mDNS name. Origin:
// the radio's own page, at one of its addresses or its name. Sec-Fetch-Site: the browser's own word for it
static void header_line(hconn_t *h)
{
	const char *v;
	uint32_t ip;

	h->hdr[h->hn] = '\0';
	h->hn = 0;
	if ((v = field(h->hdr, "host:")) != NULL) {
		if (!own_host(v, strcspn(v, " \t"), &ip)) {
			h->hf |= HF_NAME;
		}
	} else if ((v = field(h->hdr, "origin:")) != NULL) {
		size_t vn = strcspn(v, " \t");

		h->hf &= (uint8_t)~(HF_FOREIGN | HF_ALLOWED);	// the last Origin line counts
		if ((vn > 7) && (strncmp(v, "http://", 7) == 0) && own_host(v + 7, vn - 7, &ip) && ((ip == 0) || own_ip(ip))) {
			// the radio's own page
		} else if (allowed_origin(v, vn)) {
			memcpy(h->hdr + ORIGIN_AT, v, vn);	// for the reply's Access-Control-Allow-Origin
			h->hdr[ORIGIN_AT + vn] = '\0';
			h->hf |= HF_ALLOWED;
		} else {
			h->hf |= HF_FOREIGN;
		}
	} else if ((v = field(h->hdr, "sec-fetch-site:")) != NULL) {
		if ((strncmp(v, "same-origin", 11) != 0) && (strncmp(v, "none", 4) != 0)) {
			h->hf |= HF_XSITE;
		}
	}
#if CONFIG_NET_WEBCTL
	else if ((v = field(h->hdr, "sec-websocket-key:")) != NULL) {
		size_t vn = strcspn(v, " \t");

		if (vn <= WS_KEY_LEN) {
			memcpy(h->key, v, vn);
			h->key[vn] = '\0';
		}
	}
#endif
}

static void h_recv(int c, const uint8_t *d, int n)
{
	hconn_t *h = &hc[c];

#if CONFIG_NET_WEBCTL
	if (h->state == H_WS) {
		webctl_recv(c, d, n);
		return;
	}
#endif
	for (int i = 0; (i < n) && (h->state == H_REQ); i++) {
		char ch = (char)d[i];

		if (ch == '\r') {
			continue;
		}
		if (ch != '\n') {
			if (!h->line_done) {
				if (h->ln < LINE_MAX - 1) {
					h->line[h->ln] = ch;
				}
				h->ln = (uint8_t)((h->ln < LINE_MAX) ? (h->ln + 1u) : LINE_MAX);
			}
			else if (h->hn < ORIGIN_AT - 1) {	// past that, an allowed page's Origin is kept
				h->hdr[h->hn++] = ch;
			}
			h->at_bol = false;
			continue;
		}
		if (!h->line_done) {
			h->line_done = true;
			h->at_bol = true;
			if (h->ln >= LINE_MAX - 1) {
				fail(c, 414);
				send_more(c);
				return;
			}
			h->line[h->ln] = '\0';
		} else if (h->at_bol) {
			dispatch(c);	// the empty line: the request is complete
			send_more(c);
			return;
		} else {
			h->at_bol = true;
			header_line(h);
		}
	}
}

static void h_sent(int c)
{
#if CONFIG_NET_WEBCTL
	if (hc[c].state == H_WS) {
		webctl_sent(c);
		return;
	}
#endif
	send_more(c);
}

static void h_peer_closed(int c)
{
#if CONFIG_NET_WEBCTL
	if (hc[c].state == H_WS) {
		webctl_peer_closed(c);	// closes it
		hc[c].state = H_FREE;
		return;
	}
#endif
	if (hc[c].state != H_SEND) {
		tcp_close(c);
		release(c);
	}
}

static void h_closed(int c, bool error_)
{
	(void)error_;
#if CONFIG_NET_WEBCTL
	if (hc[c].state == H_WS) {
		webctl_closed(c);
	}
#endif
	release(c);
}

static const tcp_app_t app = {
	.opened = h_opened, .recv = h_recv, .sent = h_sent, .peer_closed = h_peer_closed, .closed = h_closed,
};

void http_start(void)
{
	memset(hc, 0, sizeof(hc));
	buf_owner = -1;
#if CONFIG_USB_SERIAL_REQUEST
	usb_serial_due = false;
#endif
	tcp_listen(NET_HTTP_PORT, &app);
}

void http_poll(uint32_t now_ms)
{
#if CONFIG_NET_WEBCTL
	webctl_poll(now_ms);
#endif
#if CONFIG_USB_SERIAL_REQUEST
	if (usb_serial_due && ((int32_t)(now_ms - usb_serial_at) >= 0)) {
		usb_serial_due = false;
		hostlink_request_usb_network(false);
	}
#endif
	for (int c = 0; c < TCP_CONNS; c++) {
		hconn_t *h = &hc[c];

#if CONFIG_NET_WEBCTL
		if ((h->state == H_WS) && (webctl_conn() != c)) {
			h->state = H_FREE;	// webctl.c closed it
		}
#endif
		if ((h->state == H_REQ) && ((now_ms - h->since) > REQ_TIMEOUT_MS)) {
			tcp_abort(c);
			release(c);
		} else if ((h->state == H_WAIT) && (buf_owner < 0)) {
			dispatch(c);
			send_more(c);
		} else if (h->state == H_SEND) {
			send_more(c);
		}
	}
}

void http_view(dl_text_t *t)
{
	dl_text(t, "http.requests=%u\nhttp.ok=%u\nhttp.not_found=%u\nhttp.bad=%u\nhttp.busy_waits=%u\n",
		(unsigned)st.requests, (unsigned)st.ok, (unsigned)st.not_found, (unsigned)st.bad, (unsigned)st.busy_waits);
#if CONFIG_NET_WEBCTL
	webctl_view(t);
#endif
}

#endif	// CONFIG_NET_HTTP

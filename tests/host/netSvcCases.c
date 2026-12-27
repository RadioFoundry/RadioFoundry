// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// netSvcTest's cases: each TCP service against the scripted peer, with fakes for the APRS engine and the radio core
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "netSvcFakes.h"
#include "hostlink/hostlink_view.h"
extern hal_audio_tap_t fake_tap;
#include "fuzz.h"
#include "net/net.h"
#include "net/net_svc.h"
#include "net/tcp.h"
#include "dmr/ipGateway.h"
#include "config.h"
#include "radio/radio.h"
#include "codeplug/codeplug_modes.h"
#include "codeplug/codeplug.h"
#include "hostlink/hostlink_view.h"
#include "ui/gfx.h"
#include "debuglink/debuglink.h"
#include "debuglink/dl_fmt.h"
#include "settings/settings.h"
#include "ui/ui.h"
#include "input/input.h"
#include "net/webctl.h"
#include "aprs/aprs.h"
#include "aprs/aprs_host.h"
#include "aprs/kiss.h"
#include "net/aprsis.h"
#include "position/position.h"
#include "net/http_assets.h"
#include "http_assets_gen.h"	// generated here by the Makefile (gzip, as the firmware's default)

// ---- fake APRS engine (aprs.h / aprs_host.h) ----
static bool kiss_on = true;
static uint8_t got[1024];
static size_t got_n;
static int got_frames;
static uint8_t ring[4096];
static size_t ring_n;

void aprs_host_kiss_frame(const uint8_t *f, size_t n, uint32_t t)
{
	(void)t;
	memcpy(got, f, n);
	got_n = n;
	got_frames++;
}

// The shared decoder's TCP side, as aprs_host.c (one source here)
static kiss_dec_t fake_kiss;

size_t aprs_host_kiss_bytes(aprs_kiss_src_t src, const uint8_t *buf, size_t len, uint32_t t)
{
	(void)src;
	size_t frames = 0;
	for (size_t i = 0; i < len; i++) {
		size_t m = kiss_dec_byte(&fake_kiss, buf[i]);
		if (m != 0) {
			aprs_host_kiss_frame(fake_kiss.buf, m, t);
			frames++;
		}
	}
	return frames;
}

static int kiss_ends;

void aprs_host_kiss_end(aprs_kiss_src_t src)
{
	CHECK(src == APRS_KISS_TCP);
	kiss_ends++;
	kiss_dec_init(&fake_kiss);
}

uint32_t aprs_host_kiss_contended(void)
{
	return 0;
}

// The engine's output a frame at a time; the tests queue it KISS-encoded, as the serial port sees it
static kiss_dec_t fake_out;

size_t aprs_host_frame_take(uint8_t *out, size_t max)
{
	size_t used = 0, n = 0;
	while (n == 0 && used < ring_n) {
		n = kiss_dec_byte(&fake_out, ring[used++]);
	}
	memmove(ring, ring + used, ring_n - used);
	ring_n -= used;
	if (n > max) {
		return 0;
	}
	memcpy(out, fake_out.buf, n);
	return n;
}

bool aprs_host_enabled(void)
{
	return kiss_on;
}

static void ring_put(const void *d, size_t n)
{
	memcpy(ring + ring_n, d, n);
	ring_n += n;
}

// ---- KISS over TCP ----
static void test_kiss(void)
{
	static peer_t a, b;
	CHECK(peer_connect(&a, net_test_host_ip(), 50001, NET_KISS_PORT));
	CHECK(net_tnc_taken());

	// A data frame from the client, with an escaped FEND and FESC: the engine gets it decoded
	static const uint8_t frame[] = { 0xC0, 0x00, 'A', 0xDB, 0xDC, 'B', 0xDB, 0xDD, 'C', 0xC0 };
	peer_send(&a, frame, sizeof(frame));
	CHECK(got_frames == 1 && got_n == 6 && got[0] == 0 && got[1] == 'A' && got[2] == 0xC0 && got[4] == 0xDB);
	// Split across segments
	peer_send(&a, frame, 4);
	peer_send(&a, frame + 4, sizeof(frame) - 4);
	CHECK(got_frames == 2 && got_n == 6);

	// The engine's output goes to the client, frame for frame (the host link leaves it alone)
	static const uint8_t out1[] = { 0xC0, 0x00, 'x', 0xDB, 0xDC, 'y', 0xC0 };
	static const uint8_t out2[] = { 0xC0, 0x06, 'G', 'Q', '0', 'T', 'E', 'S', 'T', 0xC0 };
	ring_put(out1, sizeof(out1));
	ring_put(out2, sizeof(out2));
	pump();
	CHECK(ring_n == 0 && a.rxn == (int)(sizeof(out1) + sizeof(out2)));
	CHECK(memcmp(a.rx, out1, sizeof(out1)) == 0 && memcmp(a.rx + sizeof(out1), out2, sizeof(out2)) == 0);

	// A lot of output: it goes as the client acknowledges, nothing lost
	peer_clear(&a);
	static uint8_t big[300];
	big[0] = 0xC0;
	big[1] = 0x00;
	for (int i = 2; i < 299; i++) {
		big[i] = (uint8_t)('a' + i % 26);
	}
	big[299] = 0xC0;
	for (int k = 0; k < 10; k++) {
		ring_put(big, sizeof(big));
	}
	pump();
	CHECK(ring_n == 0 && a.rxn == 10 * (int)sizeof(big));

	// A web page's request (its body holding a frame), or a client from beyond the host: dropped, the first client
	// kept, no frame taken
	static peer_t w;
	static const char post[] = "POST / HTTP/1.1\r\nHost: 12.255.255.254:8001\r\nContent-Type: text/plain\r\n\r\n"
				   "\xC0\x00" "ABC\xC0";
	int frames = got_frames;
	CHECK(peer_connect(&w, 0xC0000201u, 50010, NET_KISS_PORT) == false || w.reset);
	CHECK(!a.reset && got_frames == frames);
	CHECK(peer_connect(&w, net_test_host_ip(), 50011, NET_KISS_PORT));
	peer_send(&w, post, sizeof(post) - 1);
	run_for(20);
	CHECK(w.reset && got_frames == frames && !net_tnc_taken());
	CHECK(peer_connect(&a, net_test_host_ip(), 50012, NET_KISS_PORT));

	// A second client replaces the first
	CHECK(peer_connect(&b, net_test_host_ip(), 50002, NET_KISS_PORT));
	CHECK(a.reset && b.established);
	ring_put(out1, sizeof(out1));
	pump();
	CHECK(b.rxn == (int)sizeof(out1));

	// KISS turned off in the settings: the output stays with the host link
	kiss_on = false;
	CHECK(!net_tnc_taken());
	ring_put(out1, sizeof(out1));
	pump();
	CHECK(ring_n == sizeof(out1));
	kiss_on = true;
	ring_n = 0;

	// The client closes: the port is free, the host link has the output again, and a half frame of the client's no
	// longer holds the shared decoder
	int ends = kiss_ends;
	peer_close(&b);
	CHECK(b.fin && !net_tnc_taken() && kiss_ends > ends);
	run_for(3000);
}

// ---- fake radio core, frame buffer and debug link view ----
static radio_view_t fake_view;
void radio_get_view(radio_view_t *v) { *v = fake_view; }
static uint16_t fb[160 * 128];
static int holds;
static bool big_view;
const void *gfx_framebuffer(void) { return fb; }
void gfx_hold(uint32_t until) { (void)until; holds++; }
color_t gfx_palette(uint8_t i) { return (color_t)(0x0841u * i); }
// The rows the UI changed (gfx.h), and a frame being drawn
static bool rows_new[128], drawing;
bool gfx_frame_idle(uint32_t *frames) { *frames = 0; return !drawing; }
int gfx_row_next(int from)
{
	for (int y = from; y < 128; y++)
		if (rows_new[y])
			return y;
	return -1;
}
void gfx_rows_take(int from, int to) { for (int y = from; y <= to; y++) rows_new[y] = false; }
void gfx_rows_mark_all(void) { memset(rows_new, 1, sizeof rows_new); }
// The audio linking and PPP the web control asks about: built in, PPP not running unless a case says so
void usrp_net_start(void) {}
void usrp_net_poll(uint32_t t, bool link_up) { (void)t; (void)link_up; }
static bool fake_host_tx;	// a USRP session keyed the radio (radio/host_tx.h)
bool audio_mux_host_transmits(void) { return fake_host_tx; }
#if USRP_ADPCM
static bool fake_usrp_voice;
bool usrp_net_voice(void) { return fake_usrp_voice; }
#endif
static bool fake_ppp;
bool ppp_running(void) { return fake_ppp; }
extern hal_display_t fake_display;
void gfx_read_rgb565(uint32_t off, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++, off++)
		out[i] = off < sizeof fb ? ((const uint8_t *)fb)[off] : 0;
}
// The panel's rows at its own depth: here the frame buffer is the whole panel, as gfx's is without fb_safe_area
void gfx_read_packed(uint32_t off, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++, off++)
		out[i] = off < sizeof fb ? ((const uint8_t *)fb)[off] : 0;
}
const char *debuglink_view_name(uint8_t s) { return s == 0 ? "core" : (s == 1 ? "net" : NULL); }
void debuglink_view_section(uint8_t s, const radio_view_t *v, dl_text_t *t)
{
	(void)v;
	dl_text(t, "section=%s\n", debuglink_view_name(s));
	if (s == 0) {
		dl_text(t, "rssi=-90\nhex=0c00\nzero=0\nlead=007\n");
		dl_text_kv_str(t, "name", "a\"b\\c");
	}
	for (int i = 0; big_view && i < 30; i++) {
		dl_text(t, "key_%02d=value_xxxxxxxxxxxxxx\n", i);
	}
}

// The host link's USB personality (core/hostlink/hostlink.h), as /api/usb sees it
static bool usb_net_mode = true;
static int usb_serial_requests;
bool hostlink_network_mode(void) { return usb_net_mode; }
bool hostlink_request_usb_network(bool network)
{
	usb_serial_requests += network ? 0 : 1;
	return true;
}

static int http_get_from(peer_t *p, uint32_t ip, uint16_t port, const char *req)
{
	if (!peer_connect(p, ip, port, NET_HTTP_PORT)) {
		return -1;
	}
	peer_send(p, req, (int)strlen(req));
	for (int i = 0; i < 100 && !p->fin && !p->reset; i++) {
		run_for(5);
	}
	p->rx[p->rxn] = 0;
	if (p->fin) {
		peer_close(p);
	}
	return p->rxn;
}

static int http_get(peer_t *p, uint16_t port, const char *req)
{
	return http_get_from(p, net_test_host_ip(), port, req);
}

static const char *body_of(peer_t *p)
{
	char *b = strstr((char *)p->rx, "\r\n\r\n");
	return b ? b + 4 : "";
}

// While a host transmits (usrp-adpcm.md 8): on a UART link the gateway takes only the USRP port and the services' polls
// wait, so a web request gets no answer at all; after the unkey the page comes again. Over USB nothing is held
static void test_host_tx(void)
{
	static peer_t a;
	fake_host_tx = true;
#if USRP_ADPCM
	ipGatewayQuiet(34001);
	CHECK(http_get(&a, 51900, "GET / HTTP/1.0\r\n\r\n") <= 0 && !a.established);
#else
	CHECK(http_get(&a, 51900, "GET / HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, "200 OK"));
#endif
	fake_host_tx = false;
#if USRP_ADPCM
	ipGatewayQuiet(0);
#endif
	CHECK(http_get(&a, 51901, "GET / HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, "200 OK"));
}

static void test_http(void)
{
	static peer_t a, b;

	// The page: the asset table's bytes as they are, gzip compressed with Content-Encoding (httpAssetsTest checks the
	// table against core/net/http_assets)
	CHECK(http_get(&a, 51000, "GET / HTTP/1.1\r\nHost: 12.0.39.21\r\nAccept: */*\r\n\r\n") > 0);
	CHECK(strncmp((char *)a.rx, "HTTP/1.0 200 OK\r\n", 17) == 0 && strstr((char *)a.rx, "Content-Type: text/html"));
	CHECK(strcmp(http_assets[0].path, "/") == 0 && http_assets[0].gzip &&
	      strstr((char *)a.rx, "\r\nContent-Encoding: gzip\r\n"));
	int body_at = (int)(body_of(&a) - (const char *)a.rx);
	CHECK(a.fin && (a.rxn - body_at) == (int)http_assets[0].length &&
	      memcmp(a.rx + body_at, http_assets[0].data, http_assets[0].length) == 0 && a.rx[body_at] == 0x1F);
	const char *cl = strstr((char *)a.rx, "Content-Length: ");
	CHECK(cl && atoi(cl + 16) == (int)http_assets[0].length);
	// Not a file: 404
	CHECK(http_get(&a, 51020, "GET /index.htm HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 404 "));

	// HEAD: the header only
	CHECK(http_get(&a, 51001, "HEAD / HTTP/1.0\r\n\r\n") > 0);
	CHECK(strstr((char *)a.rx, "200 OK") && strlen(body_of(&a)) == 0 && a.fin);

	// The status as JSON, names escaped
	memset(&fake_view, 0, sizeof(fake_view));
	strcpy(fake_view.ch.name, "Ch \"1\"");
	fake_view.ch.rx_hz = 145500000;
	fake_view.ch.tx_hz = 145500000;
	fake_view.rssi_dbm = -97;
	fake_view.power = 1;
	CHECK(http_get(&a, 51002, "GET /status HTTP/1.0\r\n\r\n") > 0);
	const char *j = body_of(&a);
	CHECK(strstr((char *)a.rx, "application/json") && j[0] == '{');
	CHECK(strstr(j, "\"rx_hz\":145500000") && strstr(j, "\"channel\":\"Ch \\\"1\\\"\"") && strstr(j, "\"rssi_dbm\":-97"));
	CHECK(strstr(j, "\"power\":\"High\"") && strstr(j, "\"mode\":\"fm\"") && strstr(j, "\"radio\":\"fake\""));
	// The services read the host link task's one view copy (hostlink_view.h), refreshed from the radio
	CHECK(net_radio_view() == &hostlink_view && hostlink_view.ch.rx_hz == 145500000 && hostlink_view.rssi_dbm == -97);
	// The channel's tones, as the tone picker writes them: "none", CTCSS in Hz, DCS with N / I
	CHECK(strstr(j, "\"rx_tone\":\"none\"") && strstr(j, "\"tx_tone\":\"none\""));
	fake_view.ch.rx_tone = (subtone_t){ TONE_DCS_INV, 0754 };
	fake_view.ch.tx_tone = (subtone_t){ TONE_CTCSS, 1000 };
	CHECK(http_get(&a, 51016, "GET /status HTTP/1.0\r\n\r\n") > 0);
	j = body_of(&a);
	CHECK(strstr(j, "\"rx_tone\":\"D754I\"") && strstr(j, "\"tx_tone\":\"100.0\""));
	fake_view.ch.tx_tone = (subtone_t){ TONE_DCS, 023 };
	CHECK(http_get(&a, 51019, "GET /status HTTP/1.0\r\n\r\n") > 0);
	CHECK(strstr(body_of(&a), "\"tx_tone\":\"D023N\"") != NULL);
	fake_view.ch.rx_tone = fake_view.ch.tx_tone = (subtone_t){ TONE_NONE, 0 };

	// A view section as JSON: numbers stay numbers, the rest strings
	CHECK(http_get(&a, 51003, "GET /api/view?section=core HTTP/1.0\r\n\r\n") > 0);
	j = body_of(&a);
	CHECK(strstr(j, "{\"section\":\"core\",\"rssi\":-90,\"hex\":\"0c00\",\"zero\":0,\"lead\":\"007\",") != NULL);
	CHECK(strstr(j, "\"name\":\"a\\\"b\\\\c\"}") != NULL);
	CHECK(http_get(&a, 51004, "GET /api/view?section=1 HTTP/1.0\r\n\r\n") > 0 && strstr(body_of(&a), "\"net\""));
	CHECK(http_get(&a, 51005, "GET /api/view HTTP/1.0\r\n\r\n") > 0);
	CHECK(strstr(body_of(&a), "{\"sections\":[\"core\",\"net\"]}") != NULL);
	CHECK(http_get(&a, 51006, "GET /api/view?section=nope HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 404 "));
	// Any page may read the status; nothing else is shared with other pages
	CHECK(http_get(&a, 51130, "GET /status HTTP/1.0\r\n\r\n") > 0 &&
	      strstr((char *)a.rx, "\r\nAccess-Control-Allow-Origin: *\r\n"));
	CHECK(http_get(&a, 51131, "GET /api/view?section=core HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 200 ") &&
	      !strstr((char *)a.rx, "Access-Control"));
	CHECK(http_get(&a, 51132, "GET / HTTP/1.0\r\n\r\n") > 0 && !strstr((char *)a.rx, "Access-Control"));
	// An allowed page (the project's site or one served on the host) may read every API reply: its Origin comes back.
	// Matched whole: a name that only starts or ends like one is another page
	static const char *const allowed[] = { "https://radiofoundry.org", "http://radiofoundry.org",
		"https://editor.RadioFoundry.org", "https://a.b.radiofoundry.org", "http://localhost:8080",
		"http://127.0.0.1:5173", "https://localhost" };
	static const char *const other[] = { "https://radiofoundry.org.example.com", "https://evilradiofoundry.org",
		"https://.radiofoundry.org", "https://a..radiofoundry.org", "https://a_b.radiofoundry.org",
		"ftp://radiofoundry.org", "http://localhost.example.com", "http://127.0.0.10", "http://localhost:",
		"http://localhost:80x", "https://abcdefghijklmnopqrstuv.radiofoundry.org", "null" };
	char rq[400], want[120];
	for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; i++) {
		snprintf(rq, sizeof rq, "GET /api/view?section=core HTTP/1.1\r\nOrigin: %s\r\nSec-Fetch-Site: cross-site\r\n\r\n",
			 allowed[i]);
		snprintf(want, sizeof want, "\r\nAccess-Control-Allow-Origin: %s\r\n\r\n{", allowed[i]);
		CHECK(http_get(&a, (uint16_t)(51140 + i), rq) > 0 && strstr((char *)a.rx, " 200 ") && strstr((char *)a.rx, want));
	}
	for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {
		snprintf(rq, sizeof rq, "GET /api/view?section=core HTTP/1.1\r\nOrigin: %s\r\n\r\n", other[i]);
		CHECK(http_get(&a, (uint16_t)(51160 + i), rq) > 0 && !strstr((char *)a.rx, "Access-Control"));
	}
	// The status: any page, but an allowed one gets its own Origin
	CHECK(http_get(&a, 51180, "GET /status HTTP/1.1\r\nOrigin: https://radiofoundry.org\r\n\r\n") > 0 &&
	      strstr((char *)a.rx, "\r\nAccess-Control-Allow-Origin: https://radiofoundry.org\r\n\r\n{"));
	// The static files carry none
	CHECK(http_get(&a, 51181, "GET / HTTP/1.1\r\nOrigin: https://radiofoundry.org\r\n\r\n") > 0 &&
	      strstr((char *)a.rx, " 200 ") && !strstr((char *)a.rx, "Access-Control"));
	// A browser asks first for a public page reaching a private address: yes for an allowed page, else 405
	CHECK(http_get(&a, 51182, "OPTIONS /api/view HTTP/1.1\r\nOrigin: https://radiofoundry.org\r\n"
		       "Access-Control-Request-Method: GET\r\nAccess-Control-Request-Private-Network: true\r\n\r\n") > 0);
	CHECK(strncmp((char *)a.rx, "HTTP/1.0 204 No Content\r\n", 25) == 0 &&
	      strstr((char *)a.rx, "\r\nAccess-Control-Allow-Private-Network: true\r\n") &&
	      strstr((char *)a.rx, "\r\nAccess-Control-Allow-Origin: https://radiofoundry.org\r\n\r\n") &&
	      a.rxn == (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx));
	CHECK(http_get(&a, 51183, "OPTIONS /api/view HTTP/1.1\r\nOrigin: https://example.com\r\n\r\n") > 0 &&
	      strstr((char *)a.rx, " 405 "));
	// A header line longer than the room left before the kept Origin is cut, not run into it
	snprintf(rq, sizeof rq, "GET /api/view?section=core HTTP/1.1\r\nOrigin: http://localhost:1\r\nX-Long: %0200d\r\n\r\n", 0);
	CHECK(http_get(&a, 51184, rq) > 0 && strstr((char *)a.rx, "\r\nAccess-Control-Allow-Origin: http://localhost:1\r\n\r\n{"));
	// At a name that isn't the radio's (a page that pointed its own name at it): the page's files, nothing else
	CHECK(http_get(&a, 51133, "GET /status HTTP/1.1\r\nHost: radio.example.com\r\n\r\n") > 0 &&
	      strstr((char *)a.rx, " 403 "));
	CHECK(http_get(&a, 51134, "GET /api/view HTTP/1.1\r\nhost: radio.example.com:80\r\n\r\n") > 0 &&
	      strstr((char *)a.rx, " 403 "));
	CHECK(http_get(&a, 51135, "GET / HTTP/1.1\r\nHost: radio.example.com\r\n\r\n") > 0 && strstr((char *)a.rx, " 200 "));
	CHECK(http_get(&a, 51136, "GET /status HTTP/1.1\r\nHost: 12.0.39.21:80\r\n\r\n") > 0 && strstr((char *)a.rx, " 200 "));
	CHECK(http_get(&a, 51137, "GET /status HTTP/1.1\r\nHost: 1.2.3\r\n\r\n") > 0 && strstr((char *)a.rx, " 403 "));

	// The screen as a BMP, straight from the frame buffer
	for (int i = 0; i < 160 * 128; i++) {
		fb[i] = (uint16_t)(i * 7);
	}
	holds = 0;
	CHECK(http_get(&a, 51007, "GET /api/screen.bmp HTTP/1.0\r\n\r\n") > 0);
	const uint8_t *bmp = (const uint8_t *)body_of(&a);
	int blen = a.rxn - (int)(bmp - a.rx);
	CHECK(blen == 66 + 160 * 128 * 2 && bmp[0] == 'B' && bmp[1] == 'M' && holds > 0);
	CHECK(bmp[10] == 66 && bmp[18] == 160 && bmp[28] == 16 && bmp[30] == 3);
	CHECK(bmp[22] == 0x80 && bmp[23] == 0xFF && bmp[24] == 0xFF && bmp[25] == 0xFF);	// -128: top-down
	CHECK(memcmp(bmp + 66, fb, sizeof(fb)) == 0);

	// At the panel's own depth: bpp 4, the frame buffer's rows after a 16-entry palette
	fake_display.bpp = 4;
	CHECK(http_get(&a, 51017, "GET /api/screen.bmp HTTP/1.0\r\n\r\n") > 0);
	bmp = (const uint8_t *)body_of(&a);
	blen = a.rxn - (int)(bmp - a.rx);
	CHECK(blen == 118 + 80 * 128 && bmp[10] == 118 && bmp[28] == 4 && bmp[30] == 0 && bmp[46] == 16);
	CHECK(bmp[54 + 4 * 2] == 0x10 && bmp[54 + 4 * 2 + 1] == 0x10 && bmp[54 + 4 * 2 + 2] == 0x10);	// 0x1082: B, G, R
	CHECK(memcmp(bmp + 118, fb, 80 * 128) == 0);
	// bpp 1, a width whose rows need padding to 4 bytes: 13 bytes of pixels, 3 of zeros; the gallery's paper and ink
	fake_display.bpp = 1;
	fake_display.width = 100;
	CHECK(http_get(&a, 51018, "GET /api/screen.bmp HTTP/1.0\r\n\r\n") > 0);
	bmp = (const uint8_t *)body_of(&a);
	blen = a.rxn - (int)(bmp - a.rx);
	CHECK(blen == 62 + 16 * 128 && bmp[10] == 62 && bmp[18] == 100 && bmp[28] == 1 && bmp[46] == 2);
	CHECK(bmp[54] == 0 && bmp[58] == 0x08 && bmp[59] == 0x08 && bmp[60] == 0x08);	// gfx_palette's 0, 0x0841
	bool rows_ok = true;
	for (int y = 0; y < 128; y++) {
		const uint8_t *r = bmp + 62 + 16 * y;
		rows_ok &= memcmp(r, (const uint8_t *)fb + 13 * y, 13) == 0 && r[13] == 0 && r[14] == 0 && r[15] == 0;
	}
	CHECK(rows_ok);
	fake_display.bpp = 16;
	fake_display.width = 160;

	// The USB personality back to serial: from the host only, in network mode only, and after the answer went out
	static peer_t far;
	CHECK(http_get_from(&far, 0xC0000201u, 51030, "GET /api/usb?mode=serial HTTP/1.0\r\n\r\n") > 0 && strstr((char *)far.rx, " 403 "));
	CHECK(http_get(&a, 51031, "GET /api/usb HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 400 "));
	CHECK(http_get(&a, 51032, "GET /api/usb?mode=network HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 400 "));
	usb_net_mode = false;	// over PPP the port is the serial port already
	CHECK(http_get(&a, 51033, "GET /api/usb?mode=serial HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 400 "));
	usb_net_mode = true;
	CHECK(http_get(&a, 51034, "HEAD /api/usb?mode=serial HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 200 "));
	run_for(1000);
	CHECK(usb_serial_requests == 0);
	CHECK(http_get(&a, 51035, "GET /api/usb?mode=serial HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 200 "));
	CHECK(strstr((char *)a.rx, "Content-Type: text/html") && strstr(body_of(&a), "serial port") && a.fin);
	CHECK(usb_serial_requests == 0);	// the reply and the close first
	run_for(1000);
	CHECK(usb_serial_requests == 1);
	run_for(1000);
	CHECK(usb_serial_requests == 1);
	// ... and at the address every radio answers to (IPGW_ANY_RADIO_IP), for a page that knows no other: the replies
	// come from that address (checked for every segment in the peer)
	uint32_t own = net_test_radio_ip;
	net_test_radio_ip = IPGW_ANY_RADIO_IP;
	CHECK(http_get(&a, 51036, "GET /status HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 200 ") && a.fin);
	CHECK(http_get(&a, 51037, "GET /api/usb?mode=serial HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 200 "));
	CHECK(http_get(&a, 51038, "GET /nothing HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 404 "));
	static peer_t closed_port;
	CHECK(!peer_connect(&closed_port, net_test_host_ip(), 51039, 9) && closed_port.reset);	// a RST from there too
	net_test_radio_ip = own;
	run_for(1000);
	CHECK(usb_serial_requests == 2);
	CHECK(http_get(&a, 51040, "GET /status HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 200 "));

	// Errors
	CHECK(http_get(&a, 51008, "POST / HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 405 "));
	CHECK(http_get(&a, 51009, "GET /nothing HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, " 404 "));
	CHECK(http_get(&a, 51010, "garbage\r\n\r\n") > 0 && strstr((char *)a.rx, " 400 "));
	char longreq[300] = "GET /";
	memset(longreq + 5, 'x', 200);
	strcpy(longreq + 205, " HTTP/1.0\r\n\r\n");
	CHECK(http_get(&a, 51011, longreq) > 0 && strstr((char *)a.rx, " 414 "));

	// A slow client, a byte at a time
	CHECK(peer_connect(&a, net_test_host_ip(), 51012, NET_HTTP_PORT));
	static const char slow[] = "GET /status HTTP/1.0\r\nX: y\r\n\r\n";
	for (size_t i = 0; i < sizeof(slow) - 1; i++) {
		peer_send(&a, slow + i, 1);
	}
	run_for(50);
	CHECK(a.fin && strstr((char *)a.rx, "200 OK") && strstr((char *)a.rx, "\"rx_hz\""));

	// Two JSON requests at once: the second waits for the shared buffer, both are answered
	CHECK(peer_connect(&a, net_test_host_ip(), 51013, NET_HTTP_PORT));
	CHECK(peer_connect(&b, net_test_host_ip(), 51014, NET_HTTP_PORT));
	a.no_ack = true;	// a holds the buffer: its response is longer than the TCP buffer and a doesn't acknowledge
	big_view = true;
	static const char vreq[] = "GET /api/view?section=core HTTP/1.0\r\n\r\n";
	peer_send(&a, vreq, sizeof(vreq) - 1);
	peer_send(&b, vreq, sizeof(vreq) - 1);
	run_for(50);
	CHECK(!b.fin);
	a.no_ack = false;
	run_for(3000);
	CHECK(a.fin && b.fin && strstr(body_of(&b), "\"key_29\":\"value_xxxxxxxxxxxxxx\"}"));
	big_view = false;
	peer_close(&a);
	peer_close(&b);

	// A client that never sends its request is dropped after 10 s
	CHECK(peer_connect(&a, net_test_host_ip(), 51015, NET_HTTP_PORT));
	run_for(11000);
	CHECK(a.reset);
	run_for(3000);
	CHECK(tcp_open_count() == 0);
}

// ---- fake radio core requests ----
static int req_vfo_on, req_vfo_off, req_vfo_set, req_bw = -1, req_mode = -1;
static uint32_t req_hz;
static bool req_ptt;
static int ptt_downs;
void radio_req_vfo(bool on) { req_vfo_on += on; req_vfo_off += !on; }
void radio_req_vfo_set(uint32_t hz) { req_vfo_set++; req_hz = hz; }
void radio_req_ptt(bool down) { ptt_downs += down && !req_ptt; req_ptt = down; }
bool host_ptt;			// radio_req_ptt_host's last request
int host_ptt_downs, host_pushed;
int16_t host_first;
bool host_tx_on;
void radio_req_ptt_host(bool down) { host_ptt_downs += down && !host_ptt; host_ptt = down; }
void audio_mux_host_tx(bool on, bool dmr) { (void)dmr; host_tx_on = on; }
void audio_mux_host_push(const int16_t *pcm, uint32_t n) { if (host_pushed++ == 0) { host_first = pcm[0]; } (void)n; }
uint32_t audio_mux_host_tx_fill(void) { return 0; }
void radio_req_bandwidth(radio_bw_t bw) { req_bw = bw; }
void radio_req_mode(uint8_t mode) { req_mode = mode; }

// ---- zone and channel control (radio_ctl.c) ----
// Three zones; the control reads only their count and the codeplug's change count
static int req_zone = -1, req_zone_pos = -1, req_zone_n, req_pos_n, req_steps, req_step_n;
void radio_req_zone(uint16_t index) { req_zone = index; req_zone_n++; }
void radio_req_zone_pos(uint16_t pos) { req_zone_pos = pos; req_pos_n++; }
void radio_req_channel_step(int8_t dir) { req_steps += dir; req_step_n++; }
static int hold_zone = -1;
void input_switch_hold(uint16_t zone) { hold_zone = zone; }
uint16_t codeplug_zone_count(void) { return 3; }
static uint32_t fake_serial = 7;
uint32_t codeplug_serial(void) { return fake_serial; }

// Channel number n as the view holds it: odd ones DMR
static void fake_channel(uint16_t number, channel_t *out)
{
	memset(out, 0, sizeof(*out));
	snprintf(out->name, sizeof(out->name), "Ch%u", number);
	out->rx_hz = 446000000u + number * 12500u;
	out->tx_hz = out->rx_hz;
	out->mode = (number % 2u) ? RADIO_MODE_DMR : RADIO_MODE_FM;
	out->color_code = 1;
	out->timeslot = 2;
}

// One command line, the answer (waits for it)
static const char *rig(peer_t *p, const char *line)
{
	peer_clear(p);
	peer_send(p, line, (int)strlen(line));
	run_for(10);
	p->rx[p->rxn] = 0;
	return (const char *)p->rx;
}

static void test_rigctl(void)
{
	static peer_t a, far;
	memset(&fake_view, 0, sizeof(fake_view));
	fake_view.ch.rx_hz = 145500000;
	fake_view.ch.tx_hz = 145500000;
	fake_view.rssi_dbm = -73;
	CHECK(peer_connect(&a, net_test_host_ip(), 52000, NET_RIGCTL_PORT));

	CHECK(strcmp(rig(&a, "f\n"), "145500000\n") == 0);
	CHECK(strcmp(rig(&a, "\\get_freq\n"), "145500000\n") == 0);
	CHECK(strcmp(rig(&a, "f VFOA\n"), "145500000\n") == 0);
	CHECK(strcmp(rig(&a, "+f\n"), "get_freq:\nFrequency: 145500000\nRPRT 0\n") == 0);

	// A frequency moves a channel to the VFO; read back at once it is the new one, before the radio shows it
	CHECK(strcmp(rig(&a, "F 146520000.000000\n"), "RPRT 0\n") == 0);
	CHECK(req_vfo_on == 1 && req_vfo_set == 1 && req_hz == 146520000u);
	CHECK(strcmp(rig(&a, "f\n"), "146520000\n") == 0);
	// Two at once: the second waits out the request gap, then goes
	fake_view.vfo = true;
	peer_clear(&a);
	peer_send(&a, "F 146530000\nF 146540000\n", 24);
	a.rx[a.rxn] = 0;
	CHECK(strcmp((char *)a.rx, "RPRT 0\nRPRT 0\n") == 0);
	run_for(50);
	CHECK(req_hz == 146540000u && req_vfo_on == 1);
	CHECK(strcmp(rig(&a, "F 50000000\n"), "RPRT -1\n") == 0);	// no band there
	CHECK(strcmp(rig(&a, "F abc\n"), "RPRT -1\n") == 0);
	run_for(1100);
	CHECK(strcmp(rig(&a, "f\n"), "145500000\n") == 0);	// the hold is over: what the radio shows

	// Mode
	CHECK(strcmp(rig(&a, "m\n"), "FM\n12500\n") == 0);
	CHECK(strcmp(rig(&a, "M FM 25000\n"), "RPRT 0\n") == 0 && req_bw == RADIO_BW_25K);
	CHECK(strcmp(rig(&a, "M FMN 0\n"), "RPRT 0\n") == 0 && req_bw == RADIO_BW_12K5);
	CHECK(strcmp(rig(&a, "M USB 2400\n"), "RPRT -1\n") == 0);
	CHECK(req_mode == -1);	// FM already
	static const uint8_t digital[] = { RADIO_MODE_DMR, RADIO_MODE_P25, RADIO_MODE_NXDN, RADIO_MODE_YSF };
	for (size_t i = 0; i < sizeof(digital); i++) {
		fake_view.ch.mode = digital[i];
		req_mode = -1;
		CHECK(strcmp(rig(&a, "M FM 0\n"), "RPRT 0\n") == 0 && req_mode == RADIO_MODE_FM);
	}
	// A stored P25 channel keeps its mode, until a frequency moves the radio to the VFO
	fake_view.vfo = false;
	fake_view.ch.mode = RADIO_MODE_P25;
	fake_view.ch.kind = CODEPLUG_KIND_P25;
	req_mode = -1;
	CHECK(strcmp(rig(&a, "M FM 0\n"), "RPRT -9\n") == 0 && req_mode == -1);
	CHECK(strcmp(rig(&a, "F 146520000\n"), "RPRT 0\n") == 0);
	CHECK(strcmp(rig(&a, "M FM 0\n"), "RPRT 0\n") == 0 && req_mode == RADIO_MODE_FM);
	run_for(1100);
	fake_view.vfo = true;
	fake_view.ch.kind = CODEPLUG_KIND_NONE;
	fake_view.ch.mode = RADIO_MODE_FM;
	CHECK(strcmp(rig(&a, "+m\n"), "get_mode:\nMode: FM\nPassband: 12500\nRPRT 0\n") == 0);

	// A web page's POST, its body a PTT command: the connection is dropped at the request line, nothing runs
	static peer_t w;
	static const char post[] = "POST / HTTP/1.1\r\nHost: 12.255.255.254:4532\r\nContent-Type: text/plain\r\n"
				   "Content-Length: 8\r\n\r\nF 1\nT 1\n";
	int vfo_sets = req_vfo_set;
	CHECK(peer_connect(&w, net_test_host_ip(), 52010, NET_RIGCTL_PORT));
	peer_send(&w, post, sizeof(post) - 1);
	run_for(20);
	CHECK(w.fin && !req_ptt && req_vfo_set == vfo_sets);
	peer_close(&w);

	// PTT: keyed, released, rate limited, released when the client goes
	CHECK(strcmp(rig(&a, "t\n"), "0\n") == 0);
	CHECK(strcmp(rig(&a, "T 1\n"), "RPRT 0\n") == 0 && req_ptt);
	fake_view.state = RS_TX;
	CHECK(strcmp(rig(&a, "t\n"), "1\n") == 0);
	CHECK(strcmp(rig(&a, "T 0\n"), "RPRT 0\n") == 0 && !req_ptt);
	fake_view.state = RS_IDLE;
	CHECK(strcmp(rig(&a, "T 1\n"), "RPRT -9\n") == 0 && !req_ptt);
	run_for(1000);
	CHECK(strcmp(rig(&a, "T 1\n"), "RPRT 0\n") == 0 && req_ptt);
	// The safety limit
	run_for(181000);
	CHECK(!req_ptt);
	run_for(1000);
	CHECK(strcmp(rig(&a, "\\set_ptt 1\n"), "RPRT 0\n") == 0 && req_ptt);

	// The S meter, other levels, VFO, split, info, chk_vfo, dump_state, unknown commands
	CHECK(strcmp(rig(&a, "l STRENGTH\n"), "20\n") == 0);
	CHECK(strcmp(rig(&a, "l RFPOWER\n"), "0.00\n") == 0);
	CHECK(strcmp(rig(&a, "l AF\n"), "RPRT -11\n") == 0);
	CHECK(strcmp(rig(&a, "v\n"), "VFOA\n") == 0);
	CHECK(strcmp(rig(&a, "V VFOA\n"), "RPRT 0\n") == 0);
	CHECK(strcmp(rig(&a, "V VFOB\n"), "RPRT -1\n") == 0);
	CHECK(strcmp(rig(&a, "s\n"), "0\nVFOA\n") == 0);
	CHECK(strcmp(rig(&a, "\\get_info\n"), "RadioFoundry fake\n") == 0);
	CHECK(strcmp(rig(&a, "\\chk_vfo\n"), "0\n") == 0);
	const char *ds = rig(&a, "\\dump_state\n");
	CHECK(strncmp(ds, "0\n2\n2\n136000000 174000000 0x20 -1 -1", 35) == 0);
	CHECK(strstr(ds, "0x40000000\n0x0\n0x0\n0x0\n") != NULL);
	{	// every band listed, and the answer ends with its last line
		static const char tail[] = "0x0\n0x0\n0x40000000\n0x0\n0x0\n0x0\n";
		size_t n = strlen(ds), t = sizeof(tail) - 1u;
		CHECK(n > t && strcmp(ds + n - t, tail) == 0);
		CHECK(strstr(ds, "65000000 108000000 0x20 -1 -1") != NULL);
		CHECK(strstr(ds, "480000000 520000000 0x20 -1 -1") != NULL);
		CHECK(strstr(ds, "400000000 480000000 0x20 1000 5000") != NULL);	// the second TX range too
	}
	CHECK(strcmp(rig(&a, "xyz\n"), "RPRT -4\n") == 0);

	// A line longer than the line buffer is refused whole, never run cut short: 4.4652 GHz cut by a digit would be
	// 446.52 MHz, in band
	char longline[96];
	memset(longline, ' ', sizeof(longline));
	strcpy(longline + 52, "F 4465200000\n");	// 64 characters before the newline (63 fit)
	uint32_t sets = (uint32_t)req_vfo_set;
	run_for(1100);
	CHECK(strcmp(rig(&a, longline), "RPRT -1\n") == 0);
	run_for(50);
	CHECK((uint32_t)req_vfo_set == sets);
	// exactly 63 characters is still a line; the next line after a long one is taken as usual
	strcpy(longline + 52, "F 446520000\n");
	CHECK(strlen(longline) == 64 && strcmp(rig(&a, longline), "RPRT 0\n") == 0);
	run_for(50);
	CHECK(req_hz == 446520000u);
	memset(longline, 'x', 90);
	strcpy(longline + 90, "\n");
	peer_clear(&a);
	peer_send(&a, longline, 91);
	peer_send(&a, "f\n", 2);
	run_for(10);
	a.rx[a.rxn] = 0;
	CHECK(strncmp((char *)a.rx, "RPRT -1\n", 8) == 0 && strchr((char *)a.rx + 8, 'R') == NULL);
	run_for(1100);

	// The client goes while keyed: released
	peer_close(&a);
	CHECK(!req_ptt);

	// PTT only from the computer the radio is plugged into
	CHECK(peer_connect(&far, 0xC0000201u, 52001, NET_RIGCTL_PORT));
	CHECK(strcmp(rig(&far, "f\n"), "145500000\n") == 0);
	CHECK(strcmp(rig(&far, "T 1\n"), "RPRT -9\n") == 0 && !req_ptt);
	CHECK(strcmp(rig(&far, "q\n"), "") == 0 && far.fin);
	peer_close(&far);
	run_for(3000);
}

// ---- fake settings store and APRS view for the APRS-IS client ----
static settings_t settings;
static int settings_writes;
void settings_read(settings_t *out) { *out = settings; }
settings_t *settings_begin(void) { return &settings; }
void settings_end(uint32_t t) { (void)t; settings_writes++; }
static char my_call[12] = "Q0TEST-7";
void aprs_get_view(aprs_view_t *v) { memset(v, 0, sizeof(*v)); strcpy(v->call, my_call); }
static char is_line[256];
static int is_lines;
void aprs_host_is_line(const char *line, size_t n, uint32_t t)
{
	(void)t;
	memcpy(is_line, line, n);
	is_line[n] = 0;
	is_lines++;
}

#define SERVER_IP	0xC000020Au	// 192.0.2.10, beyond the host

static void test_aprsis(void)
{
	static peer_t srv, h, far;

	CHECK(aprsis_passcode("Q0TEST") == 9667 && aprsis_passcode("q0test-7") == 9667 && aprsis_passcode("W1AW") == 25988);

	// Off: no server set
	peer_listen(&srv, SERVER_IP, 14580);
	run_for(2000);
	CHECK(srv.syns == 0);

	// Set from beyond the host: refused; from the host: stored, the client connects and logs in
	CHECK(http_get_from(&far, 0xC0000201u, 53000, "GET /api/aprsis?server=192.0.2.10 HTTP/1.0\r\n\r\n") > 0);
	CHECK(strstr((char *)far.rx, " 403 ") && settings.aprsis_ip == 0);
	// From the host, but sent by another site's page in a browser there: refused
	CHECK(http_get(&h, 53040, "GET /api/aprsis?server=192.0.2.10 HTTP/1.1\r\nSec-Fetch-Site: cross-site\r\n\r\n") > 0);
	CHECK(strstr((char *)h.rx, " 403 ") && settings.aprsis_ip == 0);
	CHECK(http_get(&h, 53041, "GET /api/aprsis?server=192.0.2.10 HTTP/1.1\r\nOrigin: http://example.com\r\n\r\n") > 0);
	CHECK(strstr((char *)h.rx, " 403 ") && settings.aprsis_ip == 0);
	CHECK(http_get(&h, 53042, "GET /api/aprsis?server=999.0.2.10 HTTP/1.1\r\nSec-Fetch-Site: same-origin\r\n\r\n") > 0);
	CHECK(strstr((char *)h.rx, " 400 "));	// past the check: the address is what is wrong
	// An allowed page (the project's site) gets past it too; a lookalike name doesn't
	CHECK(http_get(&h, 53043, "GET /api/aprsis?server=999.0.2.10 HTTP/1.1\r\nSec-Fetch-Site: cross-site\r\n"
		       "Origin: https://radiofoundry.org\r\n\r\n") > 0 && strstr((char *)h.rx, " 400 "));
	CHECK(http_get(&h, 53044, "GET /api/aprsis?server=192.0.2.10 HTTP/1.1\r\nSec-Fetch-Site: cross-site\r\n"
		       "Origin: https://radiofoundry.org.example.com\r\n\r\n") > 0);
	CHECK(strstr((char *)h.rx, " 403 ") && settings.aprsis_ip == 0);
	CHECK(http_get(&h, 53001, "GET /api/aprsis?server=999.0.2.10 HTTP/1.0\r\n\r\n") > 0 && strstr((char *)h.rx, " 400 "));
	CHECK(http_get(&h, 53002, "GET /api/aprsis?server=192.0.2.10%3A14580&range=50 HTTP/1.0\r\n\r\n") > 0);
	CHECK(strstr(body_of(&h), "\"server\":\"192.0.2.10:14580\"") && strstr(body_of(&h), "\"range_km\":50"));
	CHECK(settings.aprsis_ip == SERVER_IP && settings.aprsis_port == 14580 && settings.aprsis_range_km == 50);
	run_for(2000);
	CHECK(srv.syns == 1 && srv.established);
	srv.rx[srv.rxn] = 0;
	CHECK(strcmp((char *)srv.rx, "user Q0TEST-7 pass 9667 vers RadioFoundry unknown filter m/50\r\n") == 0);
	CHECK(!net_tnc_taken());
	// A poll whose time was read before the login went out (frames handled after it): not a timed-out login
	aprsis_poll(now_ms - 1);
	CHECK(!srv.reset);
	static const char hello[] = "# aprsc 2.1.14\r\n# logresp Q0TEST-7 verified, server TIER2\r\n";
	peer_send(&srv, hello, sizeof(hello) - 1);
	CHECK(aprsis_online() && net_tnc_taken());
	aprsis_poll(now_ms - 1);	// nor, after a line, a silent server
	CHECK(!srv.reset && aprsis_online());

	// The engine's lines for APRS-IS go to the server; other frames don't
	peer_clear(&srv);
	static const uint8_t g[] = { 0xC0, 0x06, 'G', 'Q', '0', 'T', 'E', 'S', 'T', '-', '7', '>', 'A', 'P', 'Z', 'T', 'S',
				     'T', ',', 'T', 'C', 'P', 'I', 'P', '*', ':', '>', 'h', 'i', 0xC0 };
	static const uint8_t data[] = { 0xC0, 0x00, 'x', 0xC0 };
	ring_put(data, sizeof(data));
	ring_put(g, sizeof(g));
	pump();
	srv.rx[srv.rxn] = 0;
	CHECK(ring_n == 0 && strcmp((char *)srv.rx, "Q0TEST-7>APZTST,TCPIP*:>hi\r\n") == 0);

	// The server's lines go to the engine (its iGate rules decide); comments don't
	is_lines = 0;
	static const char msg[] = "# filter active\r\nW1AW>APRS,TCPIP*,qAC,TIER2::Q0TEST-7 :hello{12\r\n";
	peer_send(&srv, msg, sizeof(msg) - 1);
	CHECK(is_lines == 1 && strcmp(is_line, "W1AW>APRS,TCPIP*,qAC,TIER2::Q0TEST-7 :hello{12") == 0);

	// A silent server: dropped after 2 minutes, tried again 30 s later
	run_for(APRSIS_SILENCE_MS + 1000);
	CHECK(srv.reset && !aprsis_online());
	peer_listen(&srv, SERVER_IP, 14580);
	run_for(APRSIS_RETRY_MS + 1000);
	CHECK(srv.syns == 1 && srv.established);

	// Unverified (a wrong passcode): dropped, the next try much later
	static const char unv[] = "# logresp Q0TEST-7 unverified, server TIER2\r\n";
	peer_send(&srv, unv, sizeof(unv) - 1);
	CHECK(srv.reset && !aprsis_online());
	peer_listen(&srv, SERVER_IP, 14580);
	run_for(APRSIS_RETRY_MS * 2);
	CHECK(srv.syns == 0);
	run_for(APRSIS_RETRY_MAX_MS - APRSIS_RETRY_MS * 2 + 1000);
	CHECK(srv.syns == 1);
	peer_send(&srv, hello, sizeof(hello) - 1);
	CHECK(aprsis_online());

	// The callsign changes: a new login with the new one
	strcpy(my_call, "W1AW");
	peer_listen(&srv, SERVER_IP, 14580);
	run_for(2000);
	CHECK(srv.syns == 1);
	srv.rx[srv.rxn] = 0;
	CHECK(strncmp((char *)srv.rx, "user W1AW pass 25988 ", 21) == 0);

	// Turned off from the host: the connection goes
	CHECK(http_get(&h, 53003, "GET /api/aprsis?server=off HTTP/1.0\r\n\r\n") > 0 && strstr(body_of(&h), "\"state\""));
	run_for(2000);
	CHECK(srv.reset && settings.aprsis_ip == 0 && !aprsis_online());
	run_for(5000);
}

// ---- mutated input to every service (fuzz.h; RFOUNDRY_FUZZ_ITERS) ----

// KISS: frames with escapes at the ends, cut, doubled FENDs, over the decoder's buffer; HTTP: mutated requests, each
// on its own connection, always answered with a status line and closed; rigctld: mutated command lines on one
// connection, each answered with something and the connection kept unless it was a quit; APRS-IS: mutated server
// lines. All through the real TCP; afterwards the services still work and nothing is left open.
static void test_fuzz(void)
{
	static peer_t a;
	fuzz_t f;
	uint8_t buf[700];
	long iters = fuzz_iters(1500), bad = 0;
	net_capture = false;
	fuzz_init(&f, 0x4E455453u);

	// KISS
	CHECK(peer_connect(&a, net_test_host_ip(), 50100, NET_KISS_PORT));
	static const uint8_t kseeds[3][12] = {
		{ 0xC0, 0x00, 'A', 0xDB, 0xDC, 'B', 0xDB, 0xDD, 'C', 0xC0 },
		{ 0xC0, 0x00, 0xDB, 0xC0, 0xDB, 0xDB, 0xDC, 0xC0, 0xC0 },	// an escape right before a FEND
		{ 0xC0, 0x06, 'G', 'Q', '0', 'T', 'E', 'S', 'T', 0xDB },	// ends inside an escape
	};
	static const int klen[3] = { 10, 9, 10 };
	int frames0 = got_frames;
	for (long i = 0; i < iters; i++) {
		int s = (int)fuzz_below(&f, 4);
		int n;
		if (s == 3) {	// longer than the decoder's buffer
			n = 2 + (int)fuzz_below(&f, 600);
			memset(buf, 'z', (size_t)n);
			buf[0] = 0xC0;
			buf[1] = 0x00;
		} else {
			memcpy(buf, kseeds[s], (size_t)klen[s]);
			n = fuzz_mutate(&f, buf, klen[s], (int)sizeof(buf));
		}
		got_n = 0;
		peer_send(&a, buf, n);
		if (got_n > sizeof(got) || !a.established || a.reset) {
			bad++;
		}
	}
	CHECK(bad == 0 && got_frames > frames0);
	static const uint8_t frame[] = { 0xC0, 0xC0, 0x00, 'O', 'K', 0xC0 };	// after all that: decoded as usual
	got_n = 0;
	peer_send(&a, frame, sizeof(frame));
	CHECK(got_n == 3 && got[1] == 'O');
	peer_close(&a);
	run_for(3000);

	// HTTP
	static const char *const hseeds[] = {
		"GET / HTTP/1.1\r\nHost: 12.0.39.21\r\nAccept: */*\r\n\r\n",
		"GET /status HTTP/1.0\r\n\r\n",
		"GET /api/view?section=core&x=1 HTTP/1.0\r\n\r\n",
		"HEAD /api/view?section=1 HTTP/1.0\r\nX: y\r\n\r\n",
		"GET /api/screen.bmp HTTP/1.0\r\n\r\n",
		"GET /api/aprsis?server=off HTTP/1.0\r\n\r\n",
	};
	bad = 0;
	long answered = 0;
	for (long i = 0; i < iters / 3; i++) {
		int s = (int)fuzz_below(&f, 6);
		int n = (int)strlen(hseeds[s]);
		memcpy(buf, hseeds[s], (size_t)n);
		n = fuzz_mutate(&f, buf, n, (int)sizeof(buf) - 4);
		if (fuzz_below(&f, 2) == 0) {
			memcpy(buf + n, "\r\n\r\n", 4);	// mostly complete requests: the mutation is in the request
			n += 4;
		}
		uint16_t port = (uint16_t)(40000 + (i % 20000));
		if (!peer_connect(&a, net_test_host_ip(), port, NET_HTTP_PORT)) {
			bad++;
			continue;
		}
		peer_send(&a, buf, n);
		for (int k = 0; k < 40 && !a.fin && !a.reset; k++) {
			run_for(5);
		}
		if (a.fin) {
			answered++;
			if (strncmp((char *)a.rx, "HTTP/1.0 ", 9) != 0) {
				bad++;
			}
		}
		peer_close(&a);
		if (!a.fin) {
			run_for(10100);	// an incomplete request: the server drops it after 10 s
			if (!a.reset && !a.fin) {
				bad++;
			}
		}
	}
	run_for(3000);
	CHECK(bad == 0 && answered > iters / 12);
	CHECK(http_get(&a, 39999, "GET /status HTTP/1.0\r\n\r\n") > 0 && strstr((char *)a.rx, "200 OK"));
	run_for(3000);

	// rigctld (from beyond the host: PTT refused, so the fuzz never keys the radio)
	static const char *const rseeds[] = { "f\n", "F 146520000\n", "+M FM 12500\n", "\\set_ptt 1\n", "l STRENGTH\n",
					      "V VFOA\n", "\\dump_state\n", ";\\get_info\n", "f VFOA\n" };
	CHECK(peer_connect(&a, 0xC0000201u, 52100, NET_RIGCTL_PORT));
	bad = 0;
	for (long i = 0; i < iters; i++) {
		int s = (int)fuzz_below(&f, 9);
		int n = (int)strlen(rseeds[s]);
		memcpy(buf, rseeds[s], (size_t)n);
		n = fuzz_mutate(&f, buf, n, 200);
		if ((n == 0) || (buf[n - 1] != '\n')) {
			buf[n++] = '\n';
		}
		// q / Q / \quit would close: replace a line that starts so
		for (int k = 0; k < n; k++) {
			if ((k == 0 || buf[k - 1] == '\n') && (buf[k] == 'q' || buf[k] == 'Q' || buf[k] == '\\')) {
				buf[k] = 'x';
			}
		}
		peer_clear(&a);
		peer_send(&a, buf, n);
		run_for(25);
		if (!a.established || a.reset || a.fin || req_ptt) {
			bad++;
			if (a.reset || a.fin) {
				break;
			}
		}
	}
	CHECK(bad == 0);
	CHECK(strcmp(rig(&a, "\nf\n"), "") != 0);	// still answering
	peer_close(&a);
	run_for(3000);
	CHECK(tcp_open_count() == 0);
	net_capture = true;
	printf("# services fuzz: %ld KISS chunks (%d frames), %ld HTTP requests (%ld answered), %ld rigctld lines\n", iters,
	       got_frames - frames0, iters / 3, answered, iters);
}

#if CONFIG_NET_WEBCTL
// ---- fake UI and input task (the web control's keys) ----
static uint32_t ui_draws;
void ui_get_status(ui_app_status_t *s) { memset(s, 0, sizeof(*s)); s->draws = ui_draws; }
uint8_t ui_backlight(void) { return 80; }
static uint32_t inj_mask, inj_hold, inj_released;
static bool inj_ptt, inj_busy;
static uint32_t inj_ptt_max, inj_ptt_downs;
static int inj_enc;
input_inject_t input_inject_keys(uint32_t mask, uint32_t hold_ms)
{
	if (inj_busy || inj_mask != 0) {
		return INPUT_INJ_BUSY;
	}
	inj_mask = mask;
	inj_hold = hold_ms;
	return INPUT_INJ_OK;
}
void input_inject_release(uint32_t mask) { inj_released |= mask; inj_mask &= ~mask; }
input_inject_t input_inject_ptt(bool down, uint32_t max_ms)
{
	inj_ptt_downs += down && !inj_ptt;
	inj_ptt = down;
	inj_ptt_max = max_ms;
	return INPUT_INJ_OK;
}
input_inject_t input_inject_action(uint8_t action, uint8_t gesture, int8_t value)
{
	if (action == ACT_ENC_STEP && gesture == GESTURE_DOWN) {
		inj_enc += value;
		return INPUT_INJ_OK;
	}
	return INPUT_INJ_BAD;
}

// A client frame, masked (RFC 6455 5.3)
static void ws_send(peer_t *p, uint8_t op, const void *data, int len)
{
	uint8_t f[400];
	static const uint8_t mask[4] = { 0x12, 0x34, 0x56, 0x78 };
	int h = 2;
	f[0] = (uint8_t)(0x80 | op);
	if (len < 126) {
		f[1] = (uint8_t)(0x80 | len);
	} else {
		f[1] = 0x80 | 126;
		f[2] = (uint8_t)(len >> 8);
		f[3] = (uint8_t)len;
		h = 4;
	}
	memcpy(f + h, mask, 4);
	for (int i = 0; i < len; i++) {
		f[h + 4 + i] = ((const uint8_t *)data)[i] ^ mask[i & 3];
	}
	peer_send(p, f, h + 4 + len);
}

static void ws_text(peer_t *p, const char *s)
{
	ws_send(p, 0x1, s, (int)strlen(s));
}

// The server's frames in p->rx from *at on: the next one's opcode (-1: none complete), its payload copied to out
static int ws_next(peer_t *p, int *at, char *out, int max, int *len)
{
	const uint8_t *b = p->rx + *at;
	int n = p->rxn - *at;
	if (n < 2) {
		return -1;
	}
	CHECK((b[0] & 0x80) && !(b[1] & 0x80));	// final, unmasked
	int l = b[1] & 0x7F, h = 2;
	if (l == 126) {
		if (n < 4) {
			return -1;
		}
		l = (b[2] << 8) | b[3];
		h = 4;
	}
	if (n < h + l) {
		return -1;
	}
	int c = l < max - 1 ? l : max - 1;
	memcpy(out, b + h, (size_t)c);
	out[c] = 0;
	*len = l;
	*at += h + l;
	return b[0] & 0x0F;
}

// The last text frame holding needle since *at (frames before it skipped); false when none
static bool ws_find(peer_t *p, int *at, const char *needle, char *out, int max)
{
	int op, len;
	bool found = false;
	char tmp[1024];
	while ((op = ws_next(p, at, tmp, sizeof tmp, &len)) >= 0) {
		if (op == 0x1 && strstr(tmp, needle)) {
			snprintf(out, (size_t)max, "%s", tmp);
			found = true;
		}
	}
	return found;
}

static bool ws_open(peer_t *p, uint32_t ip, uint16_t port, const char *extra)
{
	char req[300];
	snprintf(req, sizeof req, "GET /ws HTTP/1.1\r\nHost: 12.255.255.254\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
		 "sec-WebSocket-KEY:  dGhlIHNhbXBsZSBub25jZQ==\r\n%sSec-WebSocket-Version: 13\r\n\r\n", extra);
	if (!peer_connect(p, ip, port, NET_HTTP_PORT)) {
		return false;
	}
	peer_send(p, req, (int)strlen(req));
	run_for(20);
	p->rx[p->rxn] = 0;
	return strncmp((char *)p->rx, "HTTP/1.1 101 Switching Protocols\r\n", 34) == 0;
}

// The screen frames from *at drawn into img (rows of raw bytes, as the frame buffer's); the frame count, -1 for a
// bad one. *raw: rows sent raw
static int screen_frames(peer_t *p, int *at, uint8_t *img, int *rows, int *raw)
{
	static char m[1024];
	int op, len, frames = 0, bpp = fake_display.bpp, rb = (fake_display.width * bpp + 7) / 8;

	while ((op = ws_next(p, at, m, sizeof m, &len)) >= 0) {
		const uint8_t *f = (const uint8_t *)m;
		if (op != 0x2 || f[0] != 'S' || f[1] != (bpp == 16 ? 0 : 1 << bpp))
			continue;
		frames++;
		int last = f[1] - 1;
		if (bpp != 16 && (f[2 + 2 * last] | f[3 + 2 * last] << 8) != 0x0841 * last)
			return -1;	// the palette, as gfx_palette has it
		for (int i = 2 + 2 * f[1]; i < len;) {
			int y = f[i] | f[i + 1] << 8;
			uint8_t *r = img + (y & 0x7FFF) * rb;
			i += 2;
			(*rows)++;
			if (y & 0x8000) {
				(*raw)++;
				memcpy(r, f + i, (size_t)rb);
				i += rb;
				continue;
			}
			memset(r, 0, (size_t)rb);
			for (int x = 0; x < fake_display.width;) {
				int c = f[i] >> 4, ix = f[i] & 15, n = c < 15 ? c + 1 : 16 + f[i + 1];
				i += c < 15 ? 1 : 2;
				for (; n > 0; n--, x++)
					r[x * bpp / 8] |= (uint8_t)(bpp == 4 ? ix << ((x & 1) ? 0 : 4) : ix << (7 - (x & 7)));
				if (x > fake_display.width)
					return -1;
			}
		}
	}
	return frames;
}

// The screen over /ws: after "s1" every row, then only the rows marked changed, never during a frame; runs or raw rows
static void test_webctl_screen(void)
{
	static peer_t a;
	static uint8_t img[160 * 128 * 2];
	char m[1024];
	int at, len, rows = 0, raw = 0;
	uint8_t *f8 = (uint8_t *)fb;

	fake_display.bpp = 4;
	memset(fb, 0x11, sizeof fb);
	for (int x = 0; x < 80; x++) {
		for (int y = 20; y < 40; y++)
			f8[80 * y + x] = (uint8_t)(x * 37 + y);	// rows 20 to 39: noise, raw (more than a frame holds)
		f8[80 * 9 + x] = (uint8_t)(x < 40 ? 0x22 : 0x33);	// row 9: two runs past 15 pixels
	}
	memset(rows_new, 0, sizeof rows_new);
	CHECK(ws_open(&a, net_test_host_ip(), 53021, ""));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1 && strstr(m, "\"screen\":[160,128,4,0,0,160,128],"));
	run_for(300);
	CHECK(screen_frames(&a, &at, img, &rows, &raw) == 0);	// not asked for
	ws_text(&a, "s1");
	run_for(300);
	int frames = screen_frames(&a, &at, img, &rows, &raw);
	CHECK(frames > 1 && rows == 128 && raw == 20 && memcmp(img, fb, 80 * 128) == 0);
	// One row changed: that row alone; none while a frame is being drawn
	f8[80 * 50 + 3] = 0x5A;
	rows_new[50] = true;
	drawing = true;
	rows = raw = 0;
	run_for(300);
	CHECK(screen_frames(&a, &at, img, &rows, &raw) == 0);
	drawing = false;
	run_for(300);
	CHECK(screen_frames(&a, &at, img, &rows, &raw) == 1 && rows == 1 && memcmp(img, fb, 80 * 128) == 0);
	// "s0": no more
	ws_text(&a, "s0");
	rows_new[51] = true;
	run_for(300);
	CHECK(screen_frames(&a, &at, img, &rows, &raw) == 0);
	peer_close(&a);
	run_for(3000);

	// bpp 1, a width that isn't a whole number of bytes
	fake_display.bpp = 1;
	fake_display.width = 100;
	memset(fb, 0, sizeof fb);
	f8[13 * 4 + 1] = 0xF0;
	f8[13 * 4 + 12] = 0x80;	// the last pixel of row 4
	CHECK(ws_open(&a, net_test_host_ip(), 53022, ""));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1 && strstr(m, "\"screen\":[100,128,1,0,0,100,128],"));
	ws_text(&a, "s1");
	rows = raw = 0;
	memset(img, 0xEE, sizeof img);
	run_for(300);
	frames = screen_frames(&a, &at, img, &rows, &raw);
	CHECK(frames >= 1 && rows == 128 && memcmp(img, fb, 13 * 128) == 0);
	peer_close(&a);
	run_for(3000);
	fake_display.bpp = 16;
	fake_display.width = 160;
}

// The computer microphone: m1 keys with host audio, 'T' frames carry it, m0, a closed page and the hold limit end it
static bool fake_inject(audio_tap_pull_t pull, audio_tap_mode_t mode) { (void)pull; (void)mode; return true; }

#if !WEBCTL_MIC
// A board that takes no audio into its FM transmitter (board.mk BOARD_FM_TX_TAP := n) builds no microphone: not in the
// hello whatever the tap says, m1 keys nothing, and a 'T' frame closes 1003 as any other binary frame
static void test_webctl_mic(void)
{
	static peer_t a;
	char m[1024];
	int at, len;
	const uint8_t frame[2 + 2 * 160] = { 'T', 0 };

	fake_tap.caps = AUDIO_TAP_FM_TX;
	fake_tap.fm_tx_inject = fake_inject;
	CHECK(ws_open(&a, net_test_host_ip(), 53140, ""));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1 && strstr(m, "\"audio\":true,\"keys\"") && !strstr(m, "\"mic"));
	ws_text(&a, "m1");
	run_for(10);
	CHECK(!host_ptt && !host_tx_on && host_ptt_downs == 0);
	at = a.rxn;
	ws_send(&a, 0x2, frame, sizeof frame);
	run_for(20);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x8 && len == 2 && (uint8_t)m[0] == 0x03);
	CHECK(host_pushed == 0);
	peer_close(&a);
	run_for(3000);
	fake_tap.caps = 0;
	fake_tap.fm_tx_inject = NULL;
}
#else
static void test_webctl_mic(void)
{
	static peer_t a;
	char m[1024];
	int at, len;
	uint8_t frame[2 + 2 * 160] = { 'T', 0 };

	frame[2] = 0x34;
	frame[3] = 0x12;
	// Without a transmit hook: no "mic" in the hello, m1 refused
	CHECK(ws_open(&a, net_test_host_ip(), 53140, ""));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1 && !strstr(m, "\"mic\""));
	ws_text(&a, "m1");
	run_for(10);
	CHECK(!host_ptt && host_ptt_downs == 0);
	peer_close(&a);
	run_for(3000);

	fake_tap.caps = AUDIO_TAP_FM_TX;
	fake_tap.fm_tx_inject = fake_inject;
	CHECK(ws_open(&a, net_test_host_ip(), 53141, ""));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1 && strstr(m, "\"audio\":true,\"mic\":true,\"micmax\":360,\"keys\""));
	// A frame before the key is dropped, the page stays
	ws_send(&a, 0x2, frame, sizeof frame);
	run_for(10);
	CHECK(host_pushed == 0);
	ws_text(&a, "m1");
	run_for(10);
	CHECK(host_ptt && host_tx_on && host_ptt_downs == 1);
	ws_send(&a, 0x2, frame, sizeof frame);
	run_for(10);
	CHECK(host_pushed == 1 && host_first == 0x1234);
	// A binary frame of any other size ends the page's connection (1003)
	ws_send(&a, 0x2, frame, 100);
	run_for(10);
	CHECK(!host_ptt && !host_tx_on);		// the close released the key
	peer_close(&a);
	run_for(3000);

	// The hello's ceiling follows the board's nominal level: its channel peak (nominal / 0.6) as thousandths of full scale
	static const struct { int16_t nominal; const char *want; } lvl[] = {
		{ 13800, "\"micmax\":701," }, { 7000, "\"micmax\":356," }, { 26000, "\"micmax\":1000," }, { 1000, "\"micmax\":100," },
	};
	for (unsigned i = 0; i < sizeof lvl / sizeof lvl[0]; i++) {
		fake_tap.fm_tx_nominal_peak = lvl[i].nominal;
		CHECK(ws_open(&a, net_test_host_ip(), (uint16_t)(53150 + i), ""));
		at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
		CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1 && strstr(m, lvl[i].want));
		peer_close(&a);
		run_for(3000);
	}
	fake_tap.fm_tx_nominal_peak = 0;

	// m0 unkeys; the page closing while keyed does too
	host_pushed = 0;
	CHECK(ws_open(&a, net_test_host_ip(), 53142, ""));
	ws_text(&a, "m1");
	run_for(10);
	CHECK(host_ptt);
	ws_text(&a, "m0");
	run_for(10);
	CHECK(!host_ptt && !host_tx_on);
	ws_send(&a, 0x2, frame, sizeof frame);
	run_for(10);
	CHECK(host_pushed == 0);
	ws_text(&a, "m1");
	run_for(10);
	CHECK(host_ptt);
	peer_close(&a);
	run_for(3000);
	CHECK(!host_ptt && !host_tx_on);

	// The hold limit ends it, and it stays ended until the page lets go; a transmission in progress refuses the key
	CHECK(ws_open(&a, net_test_host_ip(), 53143, ""));
	ws_text(&a, "m1");
	run_for(10);
	CHECK(host_ptt);
	for (uint32_t t = 0; t < WEBCTL_PTT_MAX_MS + 2000; t += 5000) {
		run_for(5000);
		ws_send(&a, 0xA, "", 0);	// a pong: the page is there (nothing for 15 s drops it)
	}
	CHECK(!host_ptt);
	ws_text(&a, "m1");
	run_for(10);
	CHECK(!host_ptt);
	ws_text(&a, "m0");
	hostlink_view.state = RS_TX;
	ws_text(&a, "m1");
	run_for(10);
	CHECK(!host_ptt);
	hostlink_view.state = RS_IDLE;
	ws_text(&a, "m1");
	run_for(10);
	CHECK(host_ptt);
	peer_close(&a);
	run_for(3000);
	fake_tap.caps = 0;
	fake_tap.fm_tx_inject = NULL;
}
#endif

#if CONFIG_FOTA
// The transfer engine's carrier entry, faked: echoes the request's op and length, and arms the restart on INSTALL
static uint8_t fota_req[300];
static size_t fota_req_len;
static bool fota_armed;
static int fota_restarts_later;
size_t debuglink_cmd_fota(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	CHECK(len <= sizeof fota_req && cap >= 64);
	memcpy(fota_req, req, len);
	fota_req_len = len;
	fota_armed = req[0] == 5;	// FOTA_OP_INSTALL
	out[0] = 0;
	out[1] = req[0];
	out[2] = (uint8_t)len;
	out[3] = (uint8_t)(len >> 8);
	return 4;
}
const char *image_stamp_model(void) { return "AT-TEST"; }
const char *image_stamp_model_from(void) { return "stamp"; }
void debuglink_restart_later(uint32_t t)
{
	(void)t;
	fota_restarts_later += fota_armed;
	fota_armed = false;
}

// FOTA requests as binary frames ('O' and the request): host only; the reply 'O' and the engine's; an install's
// restart waits for the reply to go out; other binary frames still close 1003, long text frames 1009
static void test_webctl_fota(void)
{
	peer_t a, far;
	char m[1024];
	int at, len;
	uint8_t req[1 + 9 + 256];

	CHECK(ws_open(&a, net_test_host_ip(), 53030, ""));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1 && strstr(m, "\"model\":\"AT-TEST\",\"model_from\":\"stamp\",\"fota_token\":305419896}"));	// the stamped model, the token
	run_for(300);
	req[0] = 'O';
	req[1] = 2;	// DATA: op, idx, crc, then a full chunk
	for (size_t i = 2; i < sizeof req; i++) {
		req[i] = (uint8_t)i;
	}
	at = a.rxn;
	ws_send(&a, 0x2, req, (int)sizeof req);
	run_for(20);
	CHECK(fota_req_len == sizeof req - 1 && memcmp(fota_req, req + 1, fota_req_len) == 0);
	int op;
	while ((op = ws_next(&a, &at, m, sizeof m, &len)) == 0x1) {
	}
	CHECK(op == 0x2 && len == 5 && m[0] == 'O' && m[1] == 0 && m[2] == 2 && (uint8_t)m[3] == ((sizeof req - 1) & 0xFF));
	const uint8_t install[] = { 'O', 5, 1, 2, 3, 4 };
	ws_send(&a, 0x2, install, (int)sizeof install);
	run_for(20);
	CHECK(fota_restarts_later == 1);
	at = a.rxn;
	ws_send(&a, 0x2, "X1", 2);
	run_for(20);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x8 && len == 2 && (uint8_t)m[0] == 0x03 && (uint8_t)m[1] == 0xEB);
	peer_close(&a);
	run_for(3000);

	// One byte over the largest FOTA request: 1009, whatever room a microphone frame leaves in the buffer
	uint8_t big[sizeof req + 1] = { 'O', 2 };
	fota_req_len = 0;
	CHECK(ws_open(&a, net_test_host_ip(), 53033, ""));
	run_for(300);
	at = a.rxn;
	ws_send(&a, 0x2, big, (int)sizeof big);
	run_for(20);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x8 && len == 2 && (uint8_t)m[0] == 0x03 && (uint8_t)m[1] == 0xF1);
	CHECK(fota_req_len == 0);
	peer_close(&a);
	run_for(3000);

	char text[200];
	memset(text, 'x', sizeof text);
	text[0] = 'd';
	CHECK(ws_open(&a, net_test_host_ip(), 53031, ""));
	run_for(300);
	at = a.rxn;
	ws_send(&a, 0x1, text, (int)sizeof text);
	run_for(20);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x8 && len == 2 && (uint8_t)m[0] == 0x03 && (uint8_t)m[1] == 0xF1);
	peer_close(&a);
	run_for(3000);

	fota_req_len = 0;
	CHECK(ws_open(&far, 0xC0000201u, 53032, ""));
	at = (int)(strstr((char *)far.rx, "\r\n\r\n") + 4 - (char *)far.rx);
	CHECK(ws_next(&far, &at, m, sizeof m, &len) == 0x1 && !strstr(m, "fota_token"));	// the host's only
	run_for(300);
	at = far.rxn;
	ws_send(&far, 0x2, install, (int)sizeof install);
	run_for(20);
	CHECK(fota_req_len == 0 && ws_find(&far, &at, "{\"err\":403}", m, sizeof m));
	peer_close(&far);
	run_for(3000);
}
#endif

static void test_webctl(void)
{
	static peer_t a, b, far;
	char m[1024];
	int at, op, len;

	memset(&fake_view, 0, sizeof(fake_view));
	fake_view.ch.rx_hz = 446006250;
	fake_view.leds = RADIO_LED_GREEN;

	// The handshake (RFC 6455 1.3's example key, the header name in any case), then the hello and the status
	CHECK(ws_open(&a, net_test_host_ip(), 53000, ""));
	CHECK(strstr((char *)a.rx, "\r\nUpgrade: websocket\r\n") && strstr((char *)a.rx, "\r\nConnection: Upgrade\r\n"));
	CHECK(strstr((char *)a.rx, "\r\nSec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n"));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1);
	CHECK(strcmp(m, "{\"hello\":1,\"proto\":1,\"caps\":[\"select\",\"step\",\"status\",\"gps\",\"fota\"],\"control\":true,\"audio\":true,\"keys\":[3,7],\"ptt\":7,\"encoder\":true,"
		"\"screen\":[160,128,16,0,0,160,128],\"model\":\"AT-TEST\",\"model_from\":\"stamp\",\"fota_token\":305419896}") == 0);
	run_for(300);
	CHECK(ws_find(&a, &at, "\"rx_hz\":446006250", m, sizeof m));
	CHECK(strstr(m, "\"led_green\":true,\"led_red\":false,\"led_blue\":false,\"backlight\":80,\"draws\":0"));
	// Unchanged: not sent again; a change goes out within one status period
	run_for(600);
	CHECK(!ws_find(&a, &at, "\"rx_hz\"", m, sizeof m) || strstr(m, "\"uptime_s\":11"));	// only the second ticking
	ui_draws = 5;
	fake_view.leds = RADIO_LED_RED;
	run_for(300);
	CHECK(ws_find(&a, &at, "\"draws\":5", m, sizeof m) && strstr(m, "\"led_red\":true"));
	// /status has the same fields
	CHECK(http_get(&b, 53001, "GET /status HTTP/1.0\r\n\r\n") > 0 && strstr(body_of(&b), "\"led_red\":true"));

	// One client: a second gets 503; a request that is no handshake 400
	CHECK(http_get(&b, 53002, "GET /ws HTTP/1.1\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n") > 0);
	CHECK(strstr((char *)b.rx, "HTTP/1.0 503 Service Unavailable"));
	CHECK(http_get(&b, 53003, "GET /ws HTTP/1.1\r\n\r\n") > 0 && strstr((char *)b.rx, " 400 "));
	CHECK(http_get(&b, 53004, "GET /ws HTTP/1.1\r\nSec-WebSocket-Key: short==\r\n\r\n") > 0 && strstr((char *)b.rx, " 400 "));
	// Only the radio's own page: another page's Origin (a name, another address, none it can name) is refused before
	// the client count; the radio's own address or a client that sends no Origin gets that far (503 here)
	static const char *const foreign[] = { "Origin: http://example.com\r\n", "Origin: http://192.0.2.1\r\n",
		"Origin: null\r\n", "Origin: https://12.255.255.254\r\n", "Origin: http://12.255.255.254.example.com\r\n",
		"Host: radio.example.com\r\n" };
	char rq[200];
	for (size_t i = 0; i < sizeof foreign / sizeof foreign[0]; i++) {
		snprintf(rq, sizeof rq, "GET /ws HTTP/1.1\r\n%sSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n", foreign[i]);
		CHECK(http_get(&b, (uint16_t)(53120 + i), rq) > 0 && strstr((char *)b.rx, " 403 "));
	}
	CHECK(http_get(&b, 53130, "GET /ws HTTP/1.1\r\nHost: 12.255.255.254\r\nOrigin: http://12.255.255.254\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n") > 0 &&
	      strstr((char *)b.rx, " 503 "));
	CHECK(http_get(&b, 53131, "GET /ws HTTP/1.1\r\nOrigin: http://12.255.255.254:80\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n") > 0 &&
	      strstr((char *)b.rx, " 503 "));
	CHECK(http_get(&b, 53132, "GET /ws HTTP/1.1\r\nOrigin: https://radiofoundry.org\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n") > 0 &&
	      strstr((char *)b.rx, " 503 "));	// an allowed page
	CHECK(http_get(&b, 53133, "GET /ws HTTP/1.1\r\nOrigin: http://localhost:3000\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n") > 0 &&
	      strstr((char *)b.rx, " 503 "));

	// Keys: down holds (capped by the input task), up releases; one at a time; keys not on the radio refused
	ws_text(&a, "d3");
	CHECK(inj_mask == 8u && inj_hold == INPUT_INJECT_MAX_MS);
	ws_text(&a, "u3");
	CHECK(inj_mask == 0 && inj_released == 8u);
	inj_released = 0;
	inj_busy = true;
	ws_text(&a, "d3");
	CHECK(inj_mask == 0);
	ws_text(&a, "u3");
	CHECK(inj_released == 0);	// it never went down
	inj_busy = false;
	ws_text(&a, "d4");
	ws_text(&a, "d99");
	ws_text(&a, "dx");
	ws_text(&a, "z1");
	CHECK(inj_mask == 0);
	ws_text(&a, "e-2");
	ws_text(&a, "e3");
	CHECK(inj_enc == 1);

	// PTT: held for WEBCTL_PTT_HOLD_MS, re-armed by each repeat, released at WEBCTL_PTT_MAX_MS and not again until
	// the page lets go
	ws_text(&a, "d7");
	CHECK(inj_ptt && inj_ptt_max == WEBCTL_PTT_HOLD_MS && inj_ptt_downs == 1);
	for (int i = 0; i < 91; i++) {
		run_for(2000);
		ws_text(&a, "d7");
	}
	CHECK(!inj_ptt && inj_ptt_downs == 1);
	ws_text(&a, "u7");
	ws_text(&a, "d7");
	CHECK(inj_ptt && inj_ptt_downs == 2);
	ws_text(&a, "u7");
	CHECK(!inj_ptt);

	// A ping is answered with its payload
	at = a.rxn;
	ws_send(&a, 0x9, "hi", 2);
	run_for(10);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0xA && len == 2 && strcmp(m, "hi") == 0);

	// The server pings; a client that answers nothing for WEBCTL_IDLE_MS is dropped, with its keys released
	ws_text(&a, "d3");
	ws_text(&a, "d7");
	CHECK(inj_mask == 8u && inj_ptt);
	run_for(10);
	peer_clear(&a);	// the screen frames so far have nearly filled the test peer's 64 KB: room for what follows
	at = 0;
	run_for(WEBCTL_PING_MS + 10);
	bool pinged = false;
	while ((op = ws_next(&a, &at, m, sizeof m, &len)) >= 0) {
		pinged |= op == 0x9;
	}
	CHECK(pinged);
	run_for(WEBCTL_IDLE_MS);
	CHECK(a.reset && inj_mask == 0 && !inj_ptt);
	run_for(3000);

	// Receive audio: only after "a1", only while the squelch is open, 20 ms little-endian frames
	int16_t pcm[WEBCTL_AUDIO_SAMPLES];
	for (int i = 0; i < (int)WEBCTL_AUDIO_SAMPLES; i++) {
		pcm[i] = (int16_t)(i * 300 - 20000);
	}
	CHECK(ws_open(&a, net_test_host_ip(), 53010, ""));
	run_for(300);
	at = a.rxn;
	webctl_audio(pcm, WEBCTL_AUDIO_SAMPLES, true);
	run_for(10);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) < 0);
	ws_text(&a, "a1");
	at = a.rxn;
	webctl_audio(pcm, WEBCTL_AUDIO_SAMPLES, false);
	webctl_audio(pcm, WEBCTL_AUDIO_SAMPLES, true);
	run_for(10);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x2 && len == 2 + 2 * (int)WEBCTL_AUDIO_SAMPLES);
	CHECK(m[0] == 'A' && m[1] == 0);
	CHECK((uint8_t)m[2] == (uint8_t)(pcm[0] & 0xFF) && (uint8_t)m[3] == (uint8_t)((uint16_t)pcm[0] >> 8));
	CHECK(ws_next(&a, &at, m, sizeof m, &len) < 0);
	peer_close(&a);
	run_for(3000);

	test_webctl_mic();

	test_webctl_screen();
#if CONFIG_FOTA
	test_webctl_fota();
#endif

	// Over PPP: no audio offered and "a1" refused (128 kbit/s doesn't fit the serial link), keys still work
	fake_ppp = true;
	CHECK(ws_open(&a, net_test_host_ip(), 53020, ""));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x1 && strstr(m, "\"control\":true,\"audio\":false,"));
	ws_text(&a, "a1");
	ws_text(&a, "d3");
	CHECK(inj_mask == 8u);
	ws_text(&a, "u3");
	inj_released = 0;
	at = a.rxn;
	webctl_audio(pcm, WEBCTL_AUDIO_SAMPLES, true);
	run_for(10);
	bool audio_frame = false;
	while ((op = ws_next(&a, &at, m, sizeof m, &len)) >= 0) {
		audio_frame |= op == 0x2;
	}
	CHECK(!audio_frame && inj_mask == 0);
	fake_ppp = false;

	// The client closes (code 1001): the code comes back and the connection ends; /ws is free again
	ws_text(&a, "d3");
	at = a.rxn;
	ws_send(&a, 0x8, "\x03\xe9", 2);
	run_for(20);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x8 && len == 2 && (uint8_t)m[0] == 0x03 && (uint8_t)m[1] == 0xE9);
	CHECK(a.fin && inj_mask == 0);
	peer_close(&a);
	run_for(3000);

	// The tab closes without a close frame (TCP FIN): keys released
	CHECK(ws_open(&a, net_test_host_ip(), 53011, ""));
	ws_text(&a, "d7");
	CHECK(inj_ptt);
	peer_close(&a);
	run_for(20);
	CHECK(!inj_ptt && a.fin);
	run_for(3000);

	// A protocol error (an unmasked frame): close 1002
	CHECK(ws_open(&a, net_test_host_ip(), 53012, ""));
	run_for(300);
	at = a.rxn;
	peer_send(&a, "\x81\x02u3", 4);
	run_for(20);
	CHECK(ws_next(&a, &at, m, sizeof m, &len) == 0x8 && len == 2 && (uint8_t)m[0] == 0x03 && (uint8_t)m[1] == 0xEA);
	CHECK(a.fin);
	peer_close(&a);
	run_for(3000);

	// From beyond the host: status only, no keys
	CHECK(ws_open(&far, 0xC0000201u, 53013, ""));
	at = (int)(strstr((char *)far.rx, "\r\n\r\n") + 4 - (char *)far.rx);
	CHECK(ws_next(&far, &at, m, sizeof m, &len) == 0x1 && strstr(m, "\"control\":false"));
	ws_text(&far, "d3");
	ws_text(&far, "d7");
	ws_text(&far, "e1");
	CHECK(inj_mask == 0 && !inj_ptt && inj_enc == 1);
	peer_close(&far);
	run_for(3000);
	CHECK(tcp_open_count() == 0);
}
#endif

// ---- zone, channel and the board GPS over /ws (webctl.c, radio_ctl.c) ----
static position_gps_t fake_gps;
static bool fake_gps_heard;
bool position_gps(position_gps_t *out, uint32_t now)
{
	(void)now;
	if (fake_gps_heard) {
		*out = fake_gps;
	}
	return fake_gps_heard;
}

// The next text frame from the radio after *at that isn't the status (an error or a fix), "" when none came
static const char *ws_last(peer_t *p, int *at, char *m, int max)
{
	int len;

	m[0] = '\0';
	while (ws_next(p, at, m, max, &len) >= 0) {
		if (m[0] == '{' && strncmp(m, "{\"radio\":", 9) != 0) {
			return m;
		}
	}
	m[0] = '\0';
	return m;
}

static void test_webctl_ctl(void)
{
	static peer_t a, far;
	char m[1024];
	int at, len, zn, pn, sn;

	memset(&fake_view, 0, sizeof(fake_view));
	fake_view.zone_index = 1;
	fake_view.zone_pos = 1;
	fake_view.zone_size = 2;
	strcpy(fake_view.zone_name, "Caf\xe9");
	fake_channel(101, &fake_view.ch);
	fake_view.channel_number = 101;
	CHECK(ws_open(&a, net_test_host_ip(), 53200, ""));
	at = (int)(strstr((char *)a.rx, "\r\n\r\n") + 4 - (char *)a.rx);
	run_for(300);
	// The status says where the radio is: the zone's position and name (Latin-1 as \u00XX), the codeplug's count
	CHECK(ws_find(&a, &at, "\"zone\":1,\"pos\":1,\"zone_name\":\"Caf\\u00e9\",\"channel_number\":101,", m, sizeof m));
	CHECK(strstr(m, "\"codeplug\":7,"));

	// Select: the current zone's position alone, another zone then a position; a channel switch leaves the choice.
	// Only an error is answered
	zn = req_zone_n;
	pn = req_pos_n;
	at = a.rxn;
	ws_text(&a, "select?zone=1&pos=0");
	CHECK(req_zone_n == zn && req_pos_n == pn + 1 && req_zone_pos == 0);
	run_for(30);
	ws_text(&a, "select?zone=2&pos=40");
	CHECK(req_zone_n == zn + 1 && req_zone == 2 && req_pos_n == pn + 2 && req_zone_pos == 40 && hold_zone == 2);
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "") == 0);
	run_for(30);
	// In the VFO: back to the channel first
	fake_view.vfo = true;
	int off = req_vfo_off;
	ws_text(&a, "select?zone=0");
	CHECK(req_vfo_off == off + 1 && req_zone == 0);
	fake_view.vfo = false;
	run_for(30);

	// Malformed: 400. Out of range, not a request; the current zone's size is the view's, another zone's position goes
	// to the radio, which ignores one past the end
	static const char *const bad[] = { "select?zone=3", "select?zone=1&pos=2", "select?zone=x1", "step?channel=0",
					   "step?channel=101", "step", "selectx", "stepx", "zz" };
	zn = req_zone_n;
	sn = req_step_n;
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		ws_text(&a, bad[i]);
		CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "{\"err\":400}") == 0);
	}
	CHECK(req_zone_n == zn && req_step_n == sn);
	ws_text(&a, "select?zone=2&pos=79");
	CHECK(req_zone_n == zn + 1);
	run_for(100);
	// Transmitting or a hotspot: 409, nothing asked of the radio
	zn = req_zone_n;
	fake_view.state = RS_TX;
	ws_text(&a, "select?zone=1");
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "{\"err\":409}") == 0);
	ws_text(&a, "step?channel=-1");
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "{\"err\":409}") == 0);
	fake_view.state = RS_IDLE;
	fake_view.hotspot = true;
	ws_text(&a, "step?zone=1");
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "{\"err\":409}") == 0);
	fake_view.hotspot = false;
	CHECK(req_zone_n == zn && req_step_n == sn);

	// Steps: a knob's quick turns add up into one request; the radio core wraps a channel step at the zone's ends
	run_for(30);
	req_steps = 0;
	ws_text(&a, "step?channel=1");
	CHECK(req_step_n == sn + 1 && req_steps == 1);
	ws_text(&a, "step?channel=-3");
	run_for(30);
	CHECK(req_steps == -2);
	// Zones wrap here: from zone 1 (of 3), +1 is 2, +1 again (before the view shows 2) wraps to 0, -1 back to 2;
	// from 0, -1 is the last
	run_for(1100);
	ws_text(&a, "step?zone=1");
	run_for(30);
	CHECK(req_zone == 2);
	ws_text(&a, "step?zone=1");
	run_for(30);
	CHECK(req_zone == 0);
	ws_text(&a, "step?zone=-1");
	run_for(30);
	CHECK(req_zone == 2);
	run_for(1100);
	fake_view.zone_index = 0;
	ws_text(&a, "step?zone=-1");
	run_for(30);
	CHECK(req_zone == 2);
	run_for(1100);
	ws_text(&a, "step?zone=4");
	run_for(30);
	CHECK(req_zone == 1);
	fake_view.zone_index = 1;
	// A channel step from the VFO: back to the channel the VFO came from is its first step (from position 5, +1 lands
	// on 5, +3 on 7); a second step before the view shows the channel is a plain step
	run_for(1100);
	fake_view.vfo = true;
	off = req_vfo_off;
	sn = req_step_n;
	req_steps = 0;
	ws_text(&a, "step?channel=1");
	CHECK(req_vfo_off == off + 1 && req_step_n == sn);
	run_for(30);
	ws_text(&a, "step?channel=2");
	CHECK(req_vfo_off == off + 1 && req_steps == 2);
	run_for(1100);
	ws_text(&a, "step?channel=3");
	CHECK(req_vfo_off == off + 2 && req_steps == 4);
	fake_view.vfo = false;
	run_for(150);

	// "status?changes": the status only when the zone or channel moves, not for the signal or the clock
	ws_text(&a, "status?changes");
	run_for(300);
	at = a.rxn;
	fake_view.rssi_dbm = -70;
	run_for(3000);
	CHECK(!ws_find(&a, &at, "\"rx_hz\"", m, sizeof m));
	fake_view.zone_pos = 0;
	run_for(300);
	CHECK(ws_find(&a, &at, "\"pos\":0,", m, sizeof m));
	// a quick run of changes (a knob turned fast) sends where it came to rest, not every step
	at = a.rxn;
	for (uint16_t i = 1; i <= 8; i++) {
		fake_view.zone_pos = i;
		run_for(20);
	}
	run_for(300);
	int n = 0;
	while (ws_find(&a, &at, "\"pos\":", m, sizeof m)) {
		n++;
	}
	CHECK(n >= 1 && n <= 2 && strstr(m, "\"pos\":8,"));
	// the talk target alone, the codeplug count alone, the VFO's frequency or mode (no index changes)
	at = a.rxn;
	fake_view.dmr.target_id = 91;
	run_for(300);
	CHECK(ws_find(&a, &at, "\"target\":91,", m, sizeof m));
	fake_serial = 8;
	run_for(300);
	CHECK(ws_find(&a, &at, "\"codeplug\":8,", m, sizeof m));
	fake_serial = 7;
	fake_view.ch.rx_hz = 446100000;
	run_for(300);
	CHECK(ws_find(&a, &at, "\"codeplug\":7,", m, sizeof m) && strstr(m, "\"rx_hz\":446100000"));
	fake_view.ch.mode = RADIO_MODE_FM;
	run_for(300);
	CHECK(ws_find(&a, &at, "\"mode\":\"fm\"", m, sizeof m));
	fake_view.ch.mode = RADIO_MODE_DMR;
	fake_view.dmr.target_id = 0;
	run_for(300);
	ws_text(&a, "status");
	at = a.rxn;
	run_for(1300);
	CHECK(ws_find(&a, &at, "\"uptime_s\"", m, sizeof m));	// every change again
	ws_text(&a, "status?all");
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "{\"err\":400}") == 0);

	// "gps": the board GPS's fix once per GPS second, unknown fields left out
	memset(&fake_gps, 0, sizeof(fake_gps));
	fake_gps.fix = true;
	fake_gps.lat = 337490000;
	fake_gps.lon = -843880000;
	fake_gps.alt_m = 320;
	fake_gps.speed_kmh = 4;
	fake_gps.course = 271;
	fake_gps.sats = 9;
	fake_gps.hdop10 = 9;
	fake_gps.utc_hms = 123519;
	fake_gps_heard = true;
	ws_text(&a, "status?changes");	// the fixes alone from here
	run_for(300);
	at = a.rxn;
	run_for(1000);
	CHECK(!ws_find(&a, &at, "\"gps\"", m, sizeof m));	// none until asked
	ws_text(&a, "gps");
	run_for(30);
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "{\"gps\":1,\"lat\":33.7490000,\"lon\":-84.3880000,\"alt_m\":320,\"kmh\":4,"
		     "\"course\":271,\"hdop\":0.9,\"sats\":9,\"utc\":123519}") == 0);
	run_for(1500);
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "") == 0);	// the same second: not again
	fake_gps.utc_hms++;
	fake_gps.alt_m = POSITION_ALT_NONE;
	fake_gps.speed_kmh = fake_gps.course = fake_gps.hdop10 = 0xFFFF;
	fake_gps.lat = -1;
	fake_gps.lon = -1800000000;
	run_for(30);
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "{\"gps\":1,\"lat\":-0.0000001,\"lon\":-180.0000000,\"sats\":9,"
		     "\"utc\":123520}") == 0);
#if USRP_ADPCM
	// USRP voice on a UART link: a fix every 3 GPS seconds, every second again once the voice stops
	fake_usrp_voice = true;
	for (int s = 0; s < 3; s++) {
		fake_gps.utc_hms++;
		run_for(1000);
		CHECK(strcmp(ws_last(&a, &at, m, sizeof m), s < 2 ? "" : "{\"gps\":1,\"lat\":-0.0000001,\"lon\":-180.0000000,"
			     "\"sats\":9,\"utc\":123523}") == 0);
	}
	fake_gps.utc_hms++;
	run_for(1000);
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "") == 0);
	fake_usrp_voice = false;
	fake_gps.utc_hms++;
	run_for(30);
	CHECK(strstr(ws_last(&a, &at, m, sizeof m), "\"utc\":123525}") != NULL);
	// the seconds counted across the minute: 59, then 00 and 01 held back, 02 sent
	fake_gps.utc_hms = 123559;
	run_for(30);
	CHECK(strstr(ws_last(&a, &at, m, sizeof m), "\"utc\":123559}") != NULL);
	fake_usrp_voice = true;
	for (int s = 0; s < 3; s++) {
		fake_gps.utc_hms = 123600u + (uint32_t)s;
		run_for(1000);
		CHECK((strstr(ws_last(&a, &at, m, sizeof m), "\"utc\":123602}") != NULL) == (s == 2));
	}
	fake_usrp_voice = false;
#endif
	// no fix or the GPS not heard: nothing
	fake_gps.fix = false;
	fake_gps.utc_hms++;
	run_for(30);
	fake_gps.fix = true;
	fake_gps_heard = false;
	fake_gps.utc_hms++;
	run_for(30);
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "") == 0);
	fake_gps_heard = true;
	ws_text(&a, "gps?off");
	fake_gps.utc_hms++;
	run_for(30);
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "") == 0);
	// a radio without a GPS refuses it
	fake_gps_fitted = false;
	ws_text(&a, "gps");
	CHECK(strcmp(ws_last(&a, &at, m, sizeof m), "{\"err\":409}") == 0);
	fake_gps_fitted = true;
	peer_close(&a);
	run_for(3000);

	// From beyond the host: no zone, channel or position
	CHECK(ws_open(&far, 0xC0000201u, 53201, ""));
	at = (int)(strstr((char *)far.rx, "\r\n\r\n") + 4 - (char *)far.rx);
	CHECK(ws_next(&far, &at, m, sizeof m, &len) == 0x1 && strstr(m, "\"control\":false"));
	run_for(300);
	at = far.rxn;	// past the status
	zn = req_zone_n;
	ws_text(&far, "select?zone=2");
	CHECK(strcmp(ws_last(&far, &at, m, sizeof m), "{\"err\":403}") == 0 && req_zone_n == zn);
	ws_text(&far, "gps");
	CHECK(strcmp(ws_last(&far, &at, m, sizeof m), "{\"err\":403}") == 0);
	fake_gps.utc_hms++;
	run_for(300);
	CHECK(!ws_find(&far, &at, "\"gps\"", m, sizeof m));
	peer_close(&far);
	run_for(3000);
	fake_gps_heard = false;
}

void tests_run(void)
{
	test_kiss();
	test_http();
	test_host_tx();
#if CONFIG_NET_WEBCTL
	test_webctl();
#endif
	test_rigctl();
	test_aprsis();
	test_fuzz();
#if CONFIG_NET_WEBCTL
	test_webctl_ctl();	// last: its waits move the clock the others' checks expect
#endif
}

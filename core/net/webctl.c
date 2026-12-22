// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Web control over the status server's /ws (webctl.h, docs/spec/tcp-services.md 5.1). The HTTP server does the
// upgrade; from then on the connection's bytes come here: client frames (ws.h) are parsed as they arrive, a text
// frame is one command, and the client gets the status JSON when it changes, pings, and the screen and receive audio
// it asked for. Nothing here blocks: what doesn't fit TCP's buffer waits for the next poll (the status and the
// screen's rows) or is dropped (audio).
#include "config.h"
#if CONFIG_NET_WEBCTL	// the whole file
#include <string.h>
#include "net/webctl.h"
#include "net/ws.h"
#include "net/net_svc.h"
#include "net/tcp.h"
#include "board.h"
#include "hal_time.h"
#include "input/input.h"
#include "dmr/ipGateway.h"
#include "debuglink/dl_fmt.h"
#include "ui/gfx.h"
#include "codeplug/codeplug.h"
#if CONFIG_NET_USRP
#include "usbaudio/audio_mux.h"
#include "usbaudio/usrp.h"
#include "radio/radio.h"
#include "hostlink/hostlink_view.h"
#endif
#if CONFIG_NET_PPP
#include "net/ppp.h"
#endif
#if CONFIG_GPS
#include "position/position.h"
#endif
#if CONFIG_GPS && USRP_ADPCM
#include "usbaudio/usrp_net.h"

#define GPS_VOICE_S	3u	// GPS seconds between fixes while USRP voice fills the UART link
#endif
#if CONFIG_FOTA
#include "debuglink/debuglink.h"
#include "fota/fota_xfer.h"
#include "app/image_stamp.h"
#endif

#define JSON_MAX	640	// the status (http.c's, about 450 bytes on a DMR channel), the hello and a screen frame
#define TEXT_MAX	WS_CTRL_MAX	// a command
#if CONFIG_NET_USRP
#define MIC_FRAME	(2u + 2u * USRP_FRAME_SAMPLES)	// a microphone frame: 'T', 0, 160 samples (5.1)
#else
#define MIC_FRAME	0u
#endif
#if CONFIG_FOTA
#define FOTA_FRAME	(1u + FOTA_DATA_HDR + FOTA_CHUNK)	// 'O' and the largest FOTA request (DATA)
#define FOTA_REPLY_MAX	128u	// a STATUS reply's bitmap fills what fits
#else
#define FOTA_FRAME	0u
#endif
#define BINARY_MAX	((MIC_FRAME > FOTA_FRAME) ? MIC_FRAME : FOTA_FRAME)
#define PAYLOAD_MAX	((BINARY_MAX > TEXT_MAX) ? BINARY_MAX : TEXT_MAX)

static struct {
	int c;			// the client's connection, -1 = none
	bool control;		// from the host: keys and PTT taken
	bool audio;		// the client asked for the receive audio
	bool screen;		// the client asked for the screen
	bool screen_all;	// and has none of it yet: every row next time
	bool closing;		// a close frame went out: the rest is ignored
	bool changes;		// "status?changes": the status only when the zone or channel changes
	bool gps;		// "gps": the board GPS's fixes
	uint8_t gps_sec;	// the GPS second (utc_hms % 100) of the last fix sent, 0xFF none
	uint8_t hn;		// header bytes collected
	uint8_t hb[WS_HDR_MAX];
	bool in_payload;
	ws_hdr_t h;
	uint16_t pn;
	uint8_t pay[PAYLOAD_MAX];
	uint32_t rx_ms, ping_ms, status_ms;
	uint32_t status_hash;
	uint32_t held;		// key bits this client holds down (not PTT)
	bool ptt;		// this client holds PTT
	bool ptt_expired;	// held to WEBCTL_PTT_MAX_MS: not again until the page lets go
	bool mic;		// this client transmits its microphone audio (m1)
	bool mic_expired;	// held to WEBCTL_PTT_MAX_MS, as ptt_expired
	uint32_t mic_ms;
	uint32_t mic_last_ms;	// when the last microphone frame came
	uint32_t ptt_ms;
} w = { .c = -1 };

static char json[JSON_MAX];
static struct {
	uint32_t conns, commands, refused, busy, frames_out, audio_out, audio_dropped, screen_out, ptt_downs, errors, fota;
} st;
#if CONFIG_NET_USRP
// What the microphone feed looks like on arrival (view keys webctl.mic_*): the gap between frames in ms (the page sends
// one every 20), the jitter buffer's fill just before each push, and why keyings ended
static struct {
	uint32_t gap[6];	// <5, <15, <25, <40, <80, 80 and more
	uint32_t frames, fill_min, fill_max, keyings;
	uint32_t end_m0, end_limit, end_other;
} mst = { .fill_min = UINT32_MAX };
#endif

// ---- sending ----

static bool send_frame(uint8_t op, const void *data, uint32_t len)
{
	uint8_t hdr[10];
	int hl = ws_frame_header(hdr, op, len);

	if ((w.c < 0) || w.closing || (tcp_space(w.c) < hl + (int)len)) {
		return false;
	}
	tcp_write(w.c, hdr, hl);
	if (len > 0) {
		tcp_write(w.c, data, (int)len);
	}
	st.frames_out++;
	return true;
}

static void close_with(uint16_t code)
{
	uint8_t p[2] = { (uint8_t)(code >> 8), (uint8_t)code };

	send_frame(WS_OP_CLOSE, p, 2);	// best effort: TCP's FIN follows either way
	w.closing = true;
}

// ---- keys ----

static const keymap_entry_t *key_entry(uint32_t bit)
{
	for (uint8_t i = 0; i < board.keymap_len; i++) {
		if (board.keymap[i].bit == bit) {
			return &board.keymap[i];
		}
	}
	return NULL;
}

static bool audio_ok(void);

#if CONFIG_NET_USRP
// A computer microphone's transmission: only where the board takes host audio into FM and the link carries audio
static bool mic_ok(void)
{
	const hal_audio_tap_t *t = board.audio_tap;

	return w.control && audio_ok() && t != NULL && t->fm_tx_inject != NULL && (t->caps & AUDIO_TAP_FM_TX) != 0;
}

// Ends the transmission, counting why in *why
static void mic_stop(uint32_t *why)
{
	if (w.mic) {
		w.mic = false;
		(*why)++;
		audio_mux_host_tx(false, false);
		radio_req_ptt_host(false);
	}
}

// m1: key with the client's audio (the radio's own microphone stays out, radio.h radio_req_ptt_host); m0: unkey
static void mic_key(bool down, uint32_t now)
{
	if (!down) {
		mic_stop(&mst.end_m0);
		w.mic_expired = false;
	} else if (!mic_ok() || w.ptt || hostlink_view.hotspot || hostlink_view.state == RS_TX) {
		st.refused++;
	} else if (!w.mic && !w.mic_expired) {
		w.mic = true;
		w.mic_ms = now;
		w.mic_last_ms = 0;
		mst.keyings++;
		st.ptt_downs++;
		audio_mux_host_tx(true, false);
		radio_req_ptt_host(true);
	}
}

// A microphone frame: 20 ms of 8 kHz PCM16 little-endian, taken only while the client holds m1
static void mic_audio(const uint8_t *p, uint32_t now)
{
	int16_t pcm[USRP_FRAME_SAMPLES];

	for (int i = 0; i < USRP_FRAME_SAMPLES; i++) {
		pcm[i] = (int16_t)(uint16_t)(p[2 + 2 * i] | (p[3 + 2 * i] << 8));
	}
	uint32_t fill = audio_mux_host_tx_fill();

	if (w.mic_last_ms != 0) {
		uint32_t g = now - w.mic_last_ms;

		mst.gap[g < 5u ? 0 : g < 15u ? 1 : g < 25u ? 2 : g < 40u ? 3 : g < 80u ? 4 : 5]++;
	}
	w.mic_last_ms = now;
	mst.frames++;
	if (fill < mst.fill_min) {
		mst.fill_min = fill;
	}
	if (fill > mst.fill_max) {
		mst.fill_max = fill;
	}
	audio_mux_host_push(pcm, USRP_FRAME_SAMPLES);
}
#endif

static void release_all(void)
{
#if CONFIG_NET_USRP
	mic_stop(&mst.end_other);
	w.mic_expired = false;
#endif
	if (w.held != 0) {
		input_inject_release(w.held);
		w.held = 0;
	}
	if (w.ptt) {
		input_inject_ptt(false, 0);
		w.ptt = false;
	}
	w.ptt_expired = false;
}

static void key(uint32_t bit, bool down, uint32_t now)
{
	const keymap_entry_t *k = key_entry(bit);

	if (!w.control || (k == NULL)) {
		st.refused++;
		return;
	}
	if (k->short_action == ACT_PTT) {
		if (!down) {
			if (w.ptt) {
				input_inject_ptt(false, 0);
			}
			w.ptt = false;
			w.ptt_expired = false;
		} else if (!w.ptt_expired) {
			if (!w.ptt) {
				w.ptt_ms = now;
				st.ptt_downs++;
			}
			w.ptt = input_inject_ptt(true, WEBCTL_PTT_HOLD_MS) == INPUT_INJ_OK;	// a repeat re-arms it
		}
		return;
	}
	uint32_t m = 1u << bit;

	if (!down) {
		if ((w.held & m) != 0) {
			input_inject_release(m);
			w.held &= ~m;
		}
	} else if ((w.held & m) == 0) {
		if (input_inject_keys(m, INPUT_INJECT_MAX_MS) == INPUT_INJ_OK) {
			w.held |= m;
		} else {
			st.busy++;	// another injected key is held: one at a time
		}
	}
}

// A signed decimal number, the whole rest of the command
static bool number(const uint8_t *s, uint8_t n, int32_t *v)
{
	int32_t x = 0;
	uint8_t i = ((n > 0) && (s[0] == '-')) ? 1u : 0u;

	if ((i >= n) || (n - i > 4)) {
		return false;
	}
	for (; i < n; i++) {
		if ((s[i] < '0') || (s[i] > '9')) {
			return false;
		}
		x = x * 10 + (s[i] - '0');
	}
	*v = (s[0] == '-') ? -x : x;
	return true;
}

// Receive audio is offered only on a link that carries it: 8 kHz PCM16 is 128 kbit/s, more than PPP gets from a
// 115200 baud UART (docs/spec/ppp.md 6). Keys, status and the screen work on either
static bool audio_ok(void)
{
#if CONFIG_NET_PPP
	if (ppp_running()) {
		return false;
	}
#endif
	return CONFIG_NET_USRP != 0;
}

// The ceiling the page keeps its microphone audio under, in thousandths of full scale: the channel's largest deviation
// (nominal is 60 % of it, hal_audio_tap_t.fm_tx_nominal_peak) as a share of the sample range; 360 where the board
// doesn't say (about 2.5 kHz on a board whose full scale is 7 kHz)
#define MIC_MAX_DEFAULT	360
static uint16_t mic_max(void)
{
#if CONFIG_NET_USRP
	const hal_audio_tap_t *t = board.audio_tap;

	if (t != NULL && t->fm_tx_nominal_peak > 0) {
		uint32_t m = (uint32_t)t->fm_tx_nominal_peak * 5u * 1000u / (3u * 32768u);	// peak / 0.6 / full scale

		return (uint16_t)(m > 1000u ? 1000u : m < 100u ? 100u : m);
	}
#endif
	return MIC_MAX_DEFAULT;
}

// The hello's "mic": the page may offer its microphone
static bool mic_cap(void)
{
#if CONFIG_NET_USRP
	return mic_ok();
#else
	return false;
#endif
}

static bool gps_ok(void)
{
#if CONFIG_GPS
	return board_has_gps();
#else
	return false;
#endif
}

// ---- the screen ----

// A screen frame (binary, docs/spec/tcp-services.md 5.1): 'S', the palette's size n (0 at bpp 16), n RGB565 colors,
// then rows. A row is its y (u16, bit 15 set: raw) and either the frame buffer's bytes for it (raw; RGB565 at bpp 16)
// or runs: a byte of count c (high nibble) and color index (low), c + 1 pixels, or for c 15, 16 + the next byte.
// The page keeps a copy and draws only the rows it is sent: after the first frame, the rows a redraw changed
#define SCREEN_HEAD_MAX	(2u + 2u * 16u)
#define RUN_MAX		(16 + 255)

static uint32_t row_raw(void)
{
	const hal_display_t *d = board.display;

	return ((uint32_t)d->width * d->bpp + 7u) / 8u;
}

// A row at 1 or 4 bits a pixel, read for its runs: 320 pixels at 4 bits
#define ROW_PACKED_MAX	160u

// Rows go out whole, so one must fit a frame
static bool screen_ok(void)
{
	return http_screen_ok() && (SCREEN_HEAD_MAX + 2u + row_raw() <= JSON_MAX) &&
	       (board.display->bpp == 16 || row_raw() <= ROW_PACKED_MAX);
}

static uint8_t pixel(const uint8_t *r, int x, uint8_t bpp)
{
	return (bpp == 4) ? (uint8_t)((r[x >> 1] >> ((x & 1) ? 0 : 4)) & 15u) : (uint8_t)((r[x >> 3] >> (7 - (x & 7))) & 1u);
}

// Row r as runs into out, at most max bytes; -1 when they don't fit
static int runs(const uint8_t *r, int width, uint8_t bpp, uint8_t *out, int max)
{
	int n = 0;

	for (int x = 0; x < width;) {
		uint8_t i = pixel(r, x, bpp);
		int len = 1;

		while ((x + len < width) && (len < RUN_MAX) && (pixel(r, x + len, bpp) == i)) {
			len++;
		}
		if (n + ((len < 16) ? 1 : 2) > max) {
			return -1;
		}
		if (len < 16) {
			out[n++] = (uint8_t)(((len - 1) << 4) | i);
		} else {
			out[n++] = (uint8_t)(0xF0u | i);
			out[n++] = (uint8_t)(len - 16);
		}
		x += len;
	}
	return n;
}

// Row y into out as runs, or raw when they aren't shorter; -1 when it doesn't fit max bytes
static int screen_row(int y, uint8_t *out, int max)
{
	const hal_display_t *d = board.display;
	int raw = (int)row_raw(), n = -1;
	static uint8_t r[ROW_PACKED_MAX];	// the panel's row, also from a safe-area frame buffer (gfx_read_packed)

	if (max < 2) {
		return -1;
	}
	if (d->bpp != 16) {
		gfx_read_packed((uint32_t)y * (uint32_t)raw, r, (size_t)raw);
		n = runs(r, d->width, d->bpp, out + 2, (raw - 1 < max - 2) ? raw - 1 : max - 2);
	}
	if (n < 0) {
		if (2 + raw > max) {
			return -1;
		}
		if (d->bpp == 16) {
			gfx_read_rgb565((uint32_t)y * (uint32_t)raw, out + 2, (size_t)raw);
		} else {
			memcpy(out + 2, r, (size_t)raw);
		}
		y |= 0x8000;
		n = raw;
	}
	out[0] = (uint8_t)y;
	out[1] = (uint8_t)(y >> 8);
	return 2 + n;
}

// The changed rows, as many frames as TCP's buffer takes now; the rest wait for the next poll. Rows are read only
// between UI frames (gfx.h): this task outranks the UI task, so a frame that was idle at the start stays whole
static void screen_poll(void)
{
	uint8_t *f = (uint8_t *)json;
	uint8_t bpp = board.display->bpp, pn = (bpp == 16) ? 0u : (uint8_t)(1u << bpp);
	uint32_t seq, again;
	int y;

	if (!w.screen || !gfx_frame_idle(&seq)) {
		return;
	}
	if (w.screen_all) {
		gfx_rows_mark_all();
		w.screen_all = false;
	}
	// Room left for a receive audio frame, so the screen doesn't crowd it out
	int keep = 4 + (w.audio ? 2 + 2 * WEBCTL_AUDIO_SAMPLES : 0);

	for (y = gfx_row_next(0); y >= 0;) {
		int room = tcp_space(w.c) - keep, n = 2 + 2 * pn, first = y, last = -1;

		if (room > JSON_MAX) {
			room = JSON_MAX;
		}
		if (room < n + 2) {
			return;
		}
		f[0] = 'S';
		f[1] = pn;
		for (uint8_t i = 0; i < pn; i++) {
			color_t c = gfx_palette(i);

			f[2 + 2 * i] = (uint8_t)c;
			f[3 + 2 * i] = (uint8_t)(c >> 8);
		}
		for (int r; (y >= 0) && ((r = screen_row(y, f + n, room - n)) > 0); y = gfx_row_next(y + 1)) {
			n += r;
			last = y;
		}
		if ((last < 0) || !gfx_frame_idle(&again) || (again != seq) || !send_frame(WS_OP_BINARY, f, (uint32_t)n)) {
			return;
		}
		gfx_rows_take(first, last);
		st.screen_out++;
	}
}

// ---- commands ----

// A request in words (radio_ctl.c): "select?zone=Z[&pos=P]", "step?channel=N", "step?zone=N";
// "gps" / "gps?off" the board GPS's fixes; "status?changes" / "status" the status only on a zone or channel change, or
// whenever it changes. Zone, channel and GPS only from the host. Only an error is answered: the status shows the rest
static void request(const char *r, uint32_t now)
{
	int err = 0;

	if (strncmp(r, "status", 6) == 0) {
		w.changes = strcmp(r + 6, "?changes") == 0;
		err = ((r[6] == '\0') || w.changes) ? 0 : 400;
	} else if (!w.control) {
		err = 403;
	} else if (strncmp(r, "gps", 3) == 0) {
		bool on = r[3] == '\0';

		err = (on && !gps_ok()) ? 409 : (on || (strcmp(r + 3, "?off") == 0)) ? 0 : 400;
		if (err == 0) {
			w.gps = on;
			w.gps_sec = 0xFFu;
		}
	} else {
		err = radio_ctl_request(r, now, net_radio_view());
	}
	if (err != 0) {
		dl_text_t t;

		st.refused++;
		dl_text_init(&t, json, sizeof(json));
		dl_text(&t, "{\"err\":%d}", err);
		send_frame(WS_OP_TEXT, json, (uint32_t)t.len);
	}
}

// One text frame: d<bit> key down, u<bit> key up, e<n> encoder detents, a1 / a0 receive audio on / off, s1 / s0 the
// screen on / off, or a request in words
static void command(const uint8_t *p, uint8_t n, uint32_t now)
{
	int32_t v;

	st.commands++;
	if ((n >= 2) && (p[1] >= 'a') && (p[1] <= 'z') && (n < TEXT_MAX)) {
		w.pay[n] = 0;	// p is w.pay: room for the NUL
		request((const char *)p, now);
		return;
	}
	if ((n < 2) || !number(p + 1, (uint8_t)(n - 1), &v)) {
		st.errors++;
		return;
	}
	switch (p[0]) {
	case 'd':
	case 'u':
		if ((v >= 0) && (v < 32)) {
			key((uint32_t)v, p[0] == 'd', now);
		} else {
			st.errors++;
		}
		break;
#if CONFIG_NET_USRP
	case 'm':
		mic_key(v != 0, now);
		break;
#endif
	case 'e':
		if (!w.control || (v == 0) || (v < -127) || (v > 127)) {
			st.refused++;
		} else if (input_inject_action(ACT_ENC_STEP, GESTURE_DOWN, (int8_t)v) != INPUT_INJ_OK) {
			st.busy++;
		}
		break;
	case 'a':
		if ((v != 0) && !audio_ok()) {
			st.refused++;
		} else {
			w.audio = (v != 0);
		}
		break;
	case 's':
		if ((v != 0) && !screen_ok()) {
			st.refused++;
		} else {
			w.screen = (v != 0);
			w.screen_all = w.screen;
		}
		break;
	default:
		st.errors++;
		break;
	}
}

static bool fota_ok(void)
{
#if CONFIG_FOTA
	return board.fota != NULL;
#else
	return false;
#endif
}

#if CONFIG_FOTA
// A binary frame 'O' and a FOTA request (docs/spec/fota.md 7) goes to the transfer engine, which runs in this task;
// the reply goes back as 'O' and the engine's reply. From the host only, as keys
static void fota_request(uint32_t now)
{
	uint8_t out[1u + FOTA_REPLY_MAX] = { 'O' };

	if (!w.control) {
		st.refused++;
		dl_text_t t;
		dl_text_init(&t, json, sizeof(json));
		dl_text(&t, "{\"err\":403}");
		send_frame(WS_OP_TEXT, json, (uint32_t)t.len);
		return;
	}
	st.fota++;
	const size_t n = debuglink_cmd_fota(w.pay + 1, (uint16_t)(w.pn - 1u), out + 1, FOTA_REPLY_MAX);
	debuglink_restart_later(now);	// an install's restart waits for the reply to leave
	send_frame(WS_OP_BINARY, out, (uint32_t)(1u + n));
}
#endif

// ---- receiving ----

// A binary frame: a FOTA request ('O') or a microphone frame ('T', 5.1); nothing takes any other
static void binary(uint32_t now)
{
	(void)now;
#if CONFIG_FOTA
	if ((w.pn >= 2) && (w.pay[0] == 'O')) {
		if (w.pn > FOTA_FRAME) {
			st.errors++;
			close_with(WS_CLOSE_TOO_BIG);	// the room beyond it is for a microphone frame
		} else {
			fota_request(now);
		}
		return;
	}
#endif
#if CONFIG_NET_USRP
	if ((w.pn == MIC_FRAME) && (w.pay[0] == 'T')) {
		if (w.mic) {
			mic_audio(w.pay, now);
		} else {
			st.refused++;	// the key came late or went early: the frame is dropped
		}
		return;
	}
#endif
	close_with(WS_CLOSE_UNSUPPORTED);
}

static void frame(uint32_t now)
{
	ws_unmask(w.pay, w.pn, w.h.mask, 0);
	switch (w.h.opcode) {
	case WS_OP_TEXT:
		command(w.pay, (uint8_t)w.pn, now);
		break;
	case WS_OP_BINARY:
		binary(now);
		break;
	case WS_OP_PING:
		send_frame(WS_OP_PONG, w.pay, w.pn);
		break;
	case WS_OP_CLOSE:
		// Echo the client's code (7.1.5) and end
		close_with((w.pn >= 2) ? (uint16_t)((w.pay[0] << 8) | w.pay[1]) : WS_CLOSE_NORMAL);
		release_all();
		tcp_close(w.c);
		w.c = -1;
		break;
	case WS_OP_PONG:
		break;
	default:
		close_with(WS_CLOSE_UNSUPPORTED);
		break;
	}
}

void webctl_recv(int c, const uint8_t *d, int n)
{
	uint32_t now = hal_millis();

	if (c != w.c) {
		return;
	}
	w.rx_ms = now;
	for (int i = 0; (i < n) && (w.c == c) && !w.closing; i++) {
		if (!w.in_payload) {
			w.hb[w.hn++] = d[i];
			int r = ws_parse_header(w.hb, w.hn, PAYLOAD_MAX, &w.h);

			if (r == WS_NEED_MORE) {
				continue;
			}
			w.hn = 0;
			if (r < 0) {
				st.errors++;
				close_with((r == WS_ERR_TOO_BIG) ? WS_CLOSE_TOO_BIG : WS_CLOSE_PROTOCOL);
				break;
			}
			if ((w.h.opcode == WS_OP_TEXT) && (w.h.len > TEXT_MAX)) {
				st.errors++;
				close_with(WS_CLOSE_TOO_BIG);	// commands keep the control frames' limit
				break;
			}
			w.in_payload = true;
			w.pn = 0;
		} else {
			w.pay[w.pn++] = d[i];
		}
		if (w.in_payload && (w.pn == w.h.len)) {
			w.in_payload = false;
			frame(now);
		}
	}
}

// ---- the connection ----

int webctl_conn(void)
{
	return w.c;
}

static void hello(void)
{
	const keymap_entry_t *ptt = NULL;
	dl_text_t t;

	dl_text_init(&t, json, sizeof(json));
	// proto and caps: what this radio takes, so a client checks instead of guessing from the version
	dl_text(&t, "{\"hello\":1,\"proto\":1,\"caps\":[\"select\",\"step\",\"status\"%s%s],\"control\":%s,\"audio\":%s",
		gps_ok() ? ",\"gps\"" : "", fota_ok() ? ",\"fota\"" : "", w.control ? "true" : "false",
		audio_ok() ? "true" : "false");
	if (mic_cap()) {
		dl_text(&t, ",\"mic\":true,\"micmax\":%u", (unsigned)mic_max());
	}
	dl_text(&t, ",\"keys\":[");
	for (uint8_t i = 0; i < board.keymap_len; i++) {
		dl_text(&t, "%s%u", (i > 0) ? "," : "", board.keymap[i].bit);
		if (board.keymap[i].short_action == ACT_PTT) {
			ptt = &board.keymap[i];
		}
	}
	dl_text(&t, "],\"ptt\":%d,\"encoder\":%s", (ptt != NULL) ? (int)ptt->bit : -1,
		(board.input != NULL && board.input->encoder != NULL) ? "true" : "false");
	if (screen_ok()) {
		const hal_display_t *d = board.display;

		// The panel, and the part of it that shows (inside the insets)
		dl_text(&t, ",\"screen\":[%u,%u,%u,%u,%u,%u,%u]", d->width, d->height, d->bpp, d->inset_left, d->inset_top,
			d->width - d->inset_left - d->inset_right, d->height - d->inset_top - d->inset_bottom);
	}
#if CONFIG_FOTA
	// The model and where it came from: a FOTA host stamps the new image with it and makes its delta from the image
	// as the radio holds it (image-stamp.md)
	const char *model = image_stamp_model();
	if (model != NULL && model[0] != '\0') {
		dl_text(&t, ",\"model\":");
		dl_json_str(&t, model);
		dl_text(&t, ",\"model_from\":");
		dl_json_str(&t, image_stamp_model_from());
	}
	// INSTALL's restart token (the chip UID's low word, as INFO_CHIP gives it): to the host only
	hal_chip_t c;
	if (w.control && fota_ok() && board.system != NULL && board.system->chip != NULL && board.system->chip(&c)) {
		dl_text(&t, ",\"fota_token\":%lu", (unsigned long)c.uid[0]);
	}
#endif
	dl_text(&t, "}");
	send_frame(WS_OP_TEXT, json, (uint32_t)t.len);
}

void webctl_open(int c, uint32_t now_ms)
{
	memset(&w, 0, sizeof(w));
	w.c = c;
	w.control = tcp_remote_ip(c) == ipGatewayHostIP();	// as rigctld's PTT: never from beyond the host
	w.rx_ms = now_ms;
	w.ping_ms = now_ms;
	w.status_ms = now_ms - WEBCTL_STATUS_MS;
	st.conns++;
	hello();
}

static void gone(int c)
{
	if (c == w.c) {
		release_all();
		w.c = -1;
	}
}

void webctl_sent(int c)
{
	(void)c;	// the status waits for the next poll
}

void webctl_peer_closed(int c)
{
	if (c == w.c) {
		gone(c);
		tcp_close(c);
	}
}

void webctl_closed(int c)
{
	gone(c);
}

#if CONFIG_GPS
// The board GPS's fix, once per GPS second (every GPS_VOICE_S while USRP voice fills a UART link). Never a host-fed
// or fixed position (position_gps is the board GPS alone), and exact: the ambiguity setting is for reports on the air
static void fix_poll(uint32_t now)
{
	position_gps_t g;
	char la[DL_DEG_LEN], lo[DL_DEG_LEN];
	dl_text_t t;

	if (!w.gps || !position_gps(&g, now) || !g.fix || (g.utc_hms == 0xFFFFFFFFu) ||
	    ((uint8_t)(g.utc_hms % 100u) == w.gps_sec)) {
		return;
	}
#if USRP_ADPCM
	// a fix every GPS_VOICE_S seconds while voice is on the link, so the fixes don't crowd the ADPCM frames out
	if (usrp_net_voice() && (w.gps_sec != 0xFFu) && ((g.utc_hms % 100u + 60u - w.gps_sec) % 60u < GPS_VOICE_S)) {
		return;
	}
#endif
	dl_text_init(&t, json, sizeof(json));
	dl_text(&t, "{\"gps\":1,\"lat\":%s,\"lon\":%s", dl_deg(la, g.lat), dl_deg(lo, g.lon));
	// the optional fields each in their own piece, then the ones every fix has in one
	if (g.alt_m != POSITION_ALT_NONE) {
		dl_text(&t, ",\"alt_m\":%d", (int)g.alt_m);
	}
	if (g.speed_kmh != 0xFFFFu) {
		dl_text(&t, ",\"kmh\":%u", g.speed_kmh);
	}
	if (g.course != 0xFFFFu) {
		dl_text(&t, ",\"course\":%u", g.course);
	}
	if (g.hdop10 != 0xFFFFu) {
		dl_text(&t, ",\"hdop\":%u.%u", g.hdop10 / 10u, g.hdop10 % 10u);
	}
	dl_text(&t, ",\"sats\":%u,\"utc\":%u}", g.sats, (unsigned)g.utc_hms);
	if (send_frame(WS_OP_TEXT, json, (uint32_t)t.len)) {
		w.gps_sec = (uint8_t)(g.utc_hms % 100u);	// else again at the next poll, while this second lasts
	}
}
#endif

// What the status is sent on with "status?changes": where the radio is and what it is on. rx_hz and mode: the VFO
// tuned, which no index shows
typedef struct {
	uint16_t zone, pos, number;
	bool vfo, priv;
	uint8_t ts, mode;
	uint32_t codeplug, tg, rx_hz;
} change_key_t;

static void change_key(const radio_view_t *v, change_key_t *k)
{
	memset(k, 0, sizeof(*k));	// padding too: the key is hashed whole
	k->zone = v->zone_index;
	k->pos = v->zone_pos;
	k->number = v->channel_number;
	k->vfo = v->vfo;
	k->codeplug = codeplug_serial();
	k->rx_hz = v->ch.rx_hz;
	k->mode = v->ch.mode;
#if CONFIG_DMR
	k->ts = v->ch.timeslot;
	k->tg = v->dmr.target_id;
	k->priv = v->dmr.target_private;
#endif
}

static uint32_t fnv(const void *p, size_t n)
{
	const uint8_t *s = p;

	uint32_t h = 2166136261u;

	for (size_t i = 0; i < n; i++) {
		h = (h ^ s[i]) * 16777619u;
	}
	return h;
}

void webctl_poll(uint32_t now_ms)
{
	if (w.c < 0) {
		return;
	}
	if (w.closing) {
		release_all();
		tcp_close(w.c);	// the close frame is in TCP's buffer: FIN after it
		w.c = -1;
		return;
	}
	if ((now_ms - w.rx_ms) >= WEBCTL_IDLE_MS) {
		release_all();
		tcp_abort(w.c);	// a page that went away without closing (a laptop asleep, the cable)
		w.c = -1;
		return;
	}
#if CONFIG_NET_USRP
	if (w.mic && ((now_ms - w.mic_ms) >= WEBCTL_PTT_MAX_MS)) {
		mic_stop(&mst.end_limit);
		w.mic_expired = true;
	}
#endif
	if (w.ptt && ((now_ms - w.ptt_ms) >= WEBCTL_PTT_MAX_MS)) {
		input_inject_ptt(false, 0);
		w.ptt = false;
		w.ptt_expired = true;
	}
	if ((now_ms - w.ping_ms) >= WEBCTL_PING_MS) {
		w.ping_ms = now_ms;
		send_frame(WS_OP_PING, NULL, 0);
	}
#if CONFIG_GPS
	fix_poll(now_ms);
#endif
	if ((now_ms - w.status_ms) >= WEBCTL_STATUS_MS) {
		dl_text_t t;
		uint32_t h = 0;

		// With "status?changes" only a zone or channel change sends it (the link is for the user's data): the
		// change key is checked first, and the status rendered only when it moved
		if (w.changes) {
			change_key_t k;

			change_key(net_radio_view(), &k);
			h = fnv(&k, sizeof(k));
		}
		if (!w.changes || (h != w.status_hash)) {
			dl_text_init(&t, json, sizeof(json));
			http_status_json(&t);
			if (!w.changes) {
				h = fnv(json, t.len);
			}
			if (!t.full && (h != w.status_hash) && send_frame(WS_OP_TEXT, json, (uint32_t)t.len)) {
				w.status_hash = h;
			}
		}
		w.status_ms = now_ms;
	}
	screen_poll();
}

void webctl_audio(const int16_t *pcm, uint32_t n, bool open)
{
	uint8_t le[2 + 2 * WEBCTL_AUDIO_SAMPLES] = { 'A', 0 };	// 'A' and a reserved byte: PCM16 at an even offset

	if ((w.c < 0) || !w.audio || !open || (n != WEBCTL_AUDIO_SAMPLES)) {
		return;
	}
	for (uint32_t i = 0; i < n; i++) {
		le[2 + 2 * i] = (uint8_t)pcm[i];
		le[3 + 2 * i] = (uint8_t)((uint16_t)pcm[i] >> 8);
	}
	if (send_frame(WS_OP_BINARY, le, sizeof(le))) {
		st.audio_out++;
	} else {
		st.audio_dropped++;
	}
}

void webctl_view(dl_text_t *t)
{
	dl_text(t, "webctl.client=%u\nwebctl.control=%u\nwebctl.conns=%u\nwebctl.commands=%u\nwebctl.refused=%u\n"
		"webctl.busy=%u\nwebctl.errors=%u\nwebctl.frames_out=%u\nwebctl.audio_out=%u\nwebctl.audio_dropped=%u\n"
		"webctl.screen=%u\nwebctl.screen_out=%u\nwebctl.ptt=%u\nwebctl.ptt_downs=%u\nwebctl.gps=%u\n"
		"webctl.changes=%u\nwebctl.fota=%u\n", w.c >= 0, w.control,
		(unsigned)st.conns, (unsigned)st.commands, (unsigned)st.refused, (unsigned)st.busy, (unsigned)st.errors,
		(unsigned)st.frames_out, (unsigned)st.audio_out, (unsigned)st.audio_dropped, w.screen,
		(unsigned)st.screen_out, w.ptt, (unsigned)st.ptt_downs, w.gps, w.changes, (unsigned)st.fota);
}

#if CONFIG_NET_USRP
// The microphone feed's counters, after the USRP view's (the net view's reply is full before them)
void webctl_mic_view(dl_text_t *t)
{
	dl_text(t, "webctl.mic_frames=%u\nwebctl.mic_keyings=%u\nwebctl.mic_gap_lt5=%u\nwebctl.mic_gap_lt15=%u\n"
		"webctl.mic_gap_lt25=%u\nwebctl.mic_gap_lt40=%u\nwebctl.mic_gap_lt80=%u\nwebctl.mic_gap_ge80=%u\n"
		"webctl.mic_fill_min=%u\nwebctl.mic_fill_max=%u\nwebctl.mic_end_m0=%u\nwebctl.mic_end_limit=%u\n"
		"webctl.mic_end_other=%u\n", (unsigned)mst.frames, (unsigned)mst.keyings, (unsigned)mst.gap[0],
		(unsigned)mst.gap[1], (unsigned)mst.gap[2], (unsigned)mst.gap[3], (unsigned)mst.gap[4],
		(unsigned)mst.gap[5], (unsigned)(mst.fill_min == UINT32_MAX ? 0 : mst.fill_min),
		(unsigned)mst.fill_max, (unsigned)mst.end_m0, (unsigned)mst.end_limit, (unsigned)mst.end_other);
}
#endif

#endif	// CONFIG_NET_WEBCTL

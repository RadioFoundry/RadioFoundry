// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The debug link's commands (docs/spec/debuglink.md). Everything runs in the host link task, between the bytes of the
// other protocols: each command is short (a reply of at most DL_REPLY_MAX bytes, no waiting on other tasks; radio
// requests are queued, injected keys are timed by the input task).
#include <string.h>
#include "config.h"
#include "radio/beep.h"
#include "board.h"
#include "app/image_stamp.h"
#include "crash/crash.h"
#include "hal_time.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "debuglink/debuglink_air.h"
#include "debuglink/dl_chip.h"
#include "debuglink/dl_shot.h"
#include "debuglink/dlog.h"
#include "hostlink/build_info.h"
#include "hostlink/hostlink.h"
#include "app/watchdog.h"
#include "hostlink/hostlink_view.h"
#include "stubentry/stub_entry.h"
#if CONFIG_HOTSPOT
#include "hotspot/hotspot.h"
#endif
#if CONFIG_CPS_FAST
#include "cps/cps_fast.h"
#endif
#include "input/input.h"
#include "radio/radio.h"
#include "storage/storage.h"
#include "settings/settings.h"
#include "ui/gfx.h"

#ifndef RFOUNDRY_GIT
#define RFOUNDRY_GIT "unknown"
#endif
#ifndef RFOUNDRY_RELEASE
#define RFOUNDRY_RELEASE ""
#endif
#ifndef RFOUNDRY_GIT_TIME
#define RFOUNDRY_GIT_TIME 0u
#endif
#ifndef RFOUNDRY_GIT_SOURCE
#define RFOUNDRY_GIT_SOURCE "unknown"
#endif
#ifndef RFOUNDRY_GIT_REPO
#define RFOUNDRY_GIT_REPO ""
#endif

#define SHOT_HOLD_MS		1000	// a screen capture freezes UI redraws at most this long
#define SHOT_TAIL_MS		250	// after the last chunk: long enough for the host's check pass to start
#define SHOT_CHUNK_MAX		1000u	// screenshot bytes per reply (the RGB565 form)
#define RADIO_OP_GAP_MS		20u	// radio requests at most this often (the radio core's queue holds 16)
#define REBOOT_DELAY_MS		250u	// the REBOOT reply goes out over USB before the reset
#define FOTA_REBOOT_DELAY_MS	1000u	// ... and the UI shows "Restarting to install"


static dl_parser_t parser;
static uint8_t reply[DL_HDR + DL_REPLY_MAX + 2u];
static uint32_t last_radio_op_ms;
static bool radio_op_done;
static bool reboot_pending;
static uint8_t reboot_mode;
static uint32_t reboot_token;
#if CONFIG_FOTA
static uint32_t reboot_delay_ms;
#else
#define reboot_delay_ms		REBOOT_DELAY_MS
#endif


// --- little endian helpers ---

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, (uint16_t)v);
	put16(p + 2, (uint16_t)(v >> 16));
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)get16(p) | ((uint32_t)get16(p + 2) << 16);
}

static size_t status_only(uint8_t *out, uint8_t st)
{
	out[0] = st;
	return 1;
}

// --- diagnostics lines: the radio summary, the DMR voice path, then the board's ---

#define SUMMARY_LINES	2

static const char *state_name(uint8_t s)
{
	switch (s) {
	case RS_IDLE:
		return "IDLE";
	case RS_RX:
		return "RX";
	case RS_TX:
		return "TX";
	case RS_TX_DENIED:
		return "TXDENY";
	default:
		return "?";
	}
}

// The summary's mode name for D-STAR, ahead of the other modes' names
#if CONFIG_DSTAR
#define DSTAR_NAME(mode)	(mode) == RADIO_MODE_DSTAR ? "DSTAR" :
#else
#define DSTAR_NAME(mode)
#endif

static bool summary_line(uint8_t i, char *buf, uint8_t len)
{
	const radio_view_t *v = &hostlink_view;
	const char *pw = board_power_name(v->power, v->ch.tx_hz);
	switch (i) {
	case 0:
		dl_fmt(buf, len, "radio %s %s ch %u '%s' %u.%05u %s%s",
		       DSTAR_NAME(v->ch.mode) v->ch.mode == RADIO_MODE_YSF ? "YSF" : v->ch.mode == RADIO_MODE_NXDN ? "NXDN" : v->ch.mode == RADIO_MODE_P25 ? "P25" : v->ch.mode == RADIO_MODE_DMR ? "DMR" : "FM", v->vfo ? "VFO" : "MEM", v->channel_number, v->ch.name, (unsigned)(v->ch.rx_hz / 1000000u),
		       (unsigned)((v->ch.rx_hz % 1000000u) / 10u), state_name((uint8_t)v->state),
		       v->hotspot ? " HOTSPOT" : "");
		return true;
	case 1:
		dl_fmt(buf, len, "radio rssi %d nz %u sq %u%s pw %s tx %ums", v->rssi_dbm, v->noise, v->squelch,
		       v->monitor ? " mon" : "", pw, (unsigned)v->tx_elapsed_ms);
		return true;
	default:
		return false;
	}
}

#if CONFIG_DMR
#define DMR_LINES	DL_DMR_DIAG_LINES
#else
#define DMR_LINES	0
#endif

static bool diag_line(uint8_t i, char *buf, uint8_t len)
{
	if (i < SUMMARY_LINES) {
		return summary_line(i, buf, len);
	}
	i -= SUMMARY_LINES;
#if CONFIG_DMR
	if (i < DMR_LINES) {
		if (debuglink_dmr_diag_line(i, buf, len)) {
			return true;
		}
		buf[0] = '\0';
		return true;	// a line the DMR side has nothing for: keep the numbering
	}
#endif
	i -= DMR_LINES;
	return (board.diag_line != NULL) && board.diag_line(i, buf, len);
}

static size_t cmd_get_diag(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	uint8_t first = len >= 1 ? req[0] : 0;
	dl_text_t t;
	char line[64];
	uint8_t i = first;

	radio_get_view(&hostlink_view);
	out[0] = DL_ST_OK;
	put32(out + 1, hal_millis());
	dl_text_init(&t, (char *)out + 6, cap - 6);
	for (;; i++) {
		if (!diag_line(i, line, sizeof(line))) {
			i = 0xFF;
			break;
		}
		dl_text(&t, "%s\n", line);
		if (t.full || i == 0xFE) {
			if (!t.full) {
				i++;
			}
			break;
		}
	}
	out[5] = i;	// next line to ask for, 0xFF: done
	return 6 + t.len;
}

static size_t cmd_reset(uint8_t *out)
{
	if (board.diag_reset != NULL) {
		board.diag_reset();
	}
#if CONFIG_DMR
	debuglink_dmr_reset();
#endif
#if CONFIG_BEEP
	beep_reset_stats();
#endif
	debuglink_dmr_data_reset();
	debuglink_p25_reset();
	debuglink_nxdn_reset();
	debuglink_ysf_reset();
#if CONFIG_DSTAR
	debuglink_dstar_reset();
#endif
	uint32_t now = hal_millis();
	dlog("debuglink: counters reset");
	out[0] = DL_ST_OK;
	put32(out + 1, now);
	return 5;
}

// --- version ---

// The build's keys. dl_text, not dl_text_kv_str: that cuts a value at 39 characters, and a cut off= list would read as
// complete
static void version_build(dl_text_t *t)
{
	dl_text(t, "start=%s\n", build_start_now());
	dl_text(t, "preset=%s\n", build_preset);
	dl_text(t, "off=%s\n", build_off);	// may be empty: present, it says the build is known in full
}

static size_t cmd_version(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	dl_text_t t;
	const hal_display_t *d = board.display;

	out[0] = DL_ST_OK;
	dl_text_init(&t, (char *)out + 1, cap - 1);
	if (len >= 1 && req[0] == DL_VERSION_BUILD) {
		version_build(&t);
		return 1 + t.len;
	}
	dl_text(&t, "proto=%u\nview=%u\n", DL_PROTO_VERSION, DL_VIEW_VERSION);
	dl_text_kv_str(&t, "git", RFOUNDRY_GIT);
	if (RFOUNDRY_GIT_TIME != 0u) {
		dl_text(&t, "git_time=%u\n", (unsigned)RFOUNDRY_GIT_TIME);
	}
	if (RFOUNDRY_RELEASE[0] != '\0') {
		dl_text_kv_str(&t, "release", RFOUNDRY_RELEASE);
	}
	dl_text_kv_str(&t, "source", RFOUNDRY_GIT_SOURCE);	// where the build came from (support-info.md 1)
	if (RFOUNDRY_GIT_REPO[0] != '\0') {
		dl_text_kv_str(&t, "repo", RFOUNDRY_GIT_REPO);
	}
	dl_text_kv_str(&t, "board", board.name);
	if (image_stamp_model()[0] != '\0') {
		dl_text_kv_str(&t, "model", image_stamp_model());
		dl_text_kv_str(&t, "model_from", image_stamp_model_from());
	}
	dl_text(&t, "features=%s%s\n", build_modes_now(), build_features_now());
	dl_text_kv_str(&t, "codec", board_codec_id());
	if (d != NULL) {
		dl_text(&t, "display=%ux%ux%u\ninset=%u,%u,%u,%u\n", d->width, d->height, d->bpp, d->inset_top,
			d->inset_bottom, d->inset_left, d->inset_right);
	}
	dl_text(&t, "uptime_ms=%u\nreq_max=%u\nreply_max=%u\ninject_max_ms=%u\n", (unsigned)hal_millis(), DL_REQ_MAX,
		DL_REPLY_MAX, INPUT_INJECT_MAX_MS);
	if (CONFIG_FM_TX_TONES) {
		dl_text(&t, "tone_burst_max_ms=%u\n", INPUT_INJECT_MAX_MS);	// the burst ends by itself (TONE_BURST, op 23)
	}
	// last: a long list that doesn't fit drops only itself, and the host asks for DL_VERSION_BUILD
	version_build(&t);
	return 1 + t.len;
}

// --- screenshot: the UI frame buffer, read live (see the doc on tearing) ---

// Hold the UI's redraws while the host reads the chunks, so the capture is one frame. Every chunk extends the hold;
// redraws resume SHOT_TAIL_MS after the last chunk (not the full hold: a key pressed right after a capture must show
// up in the next one)
static void shot_hold(bool last)
{
	gfx_hold(hal_millis() + (last ? SHOT_TAIL_MS : SHOT_HOLD_MS));
}

// The packed form: the frame buffer at the panel's depth, LZ4 (dl_shot.h)
static size_t shot_packed(const hal_display_t *d, uint32_t offset, uint8_t *out, size_t cap)
{
	static dl_shot_t s;	// static: the host link task's stack also holds the encoder's hash table
	gfx_fb_rect_t r;

	gfx_fb_rect(&r);	// the panel, or its safe area only: sent as it is, the host rebuilds the insets
	s.fb = gfx_framebuffer();
	s.size = r.stride * r.h;
	s.safe_area = r.safe_area;
	if (s.size > 0xFFFFu) {
		return status_only(out, DL_ST_UNAVAILABLE);
	}
	s.width = d->width;
	s.height = d->height;
	s.bpp = d->bpp;
	s.insets[0] = d->inset_top;
	s.insets[1] = d->inset_bottom;
	s.insets[2] = d->inset_left;
	s.insets[3] = d->inset_right;
	s.drawing = !gfx_frame_idle(&s.frame);
	for (uint8_t i = 0; i < 16; i++) {
		s.palette[i] = gfx_palette(i);
	}
	bool last;
	size_t n = dl_shot_reply(&s, offset, out, cap, &last);
	if (n == 0) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	shot_hold(last);
	return n;
}

static size_t cmd_screenshot(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	const hal_display_t *d = board.display;

	if ((len != 0 && len != 5 && len != 6) || (len == 5 && req[4] != DL_SHOT_LZ4)) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	if (d == NULL || gfx_width() <= 0 || gfx_framebuffer() == NULL) {
		return status_only(out, DL_ST_UNAVAILABLE);
	}
	if (len == 5) {
		return shot_packed(d, get32(req), out, cap);
	}
	// A 16-color frame (bpp 4) goes out as RGB565, read through its palette
	bool indexed = GFX_INDEXED && d->bpp == 4;
	uint32_t stride = d->bpp == 1 ? (d->width + 7u) / 8u : d->width * 2u;
	uint32_t total = stride * d->height;
	if (!indexed && total > GFX_FB_BYTES) {
		total = GFX_FB_BYTES;
	}
	uint32_t offset = len == 6 ? get32(req) : 0;
	uint32_t n = len == 6 ? get16(req + 4) : 0;
	if (offset > total) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	if (n > SHOT_CHUNK_MAX) {
		n = SHOT_CHUNK_MAX;
	}
	if (n > total - offset) {
		n = total - offset;
	}
	if (19u + n > cap) {
		n = (uint32_t)cap - 19u;
	}
	out[0] = DL_ST_OK;
	put16(out + 1, d->width);
	put16(out + 3, d->height);
	out[5] = indexed ? 16 : d->bpp;
	out[6] = d->bpp == 1 ? 2 : 1;	// 1: RGB565 little endian, 2: 1 bpp rows, MSB left
	out[7] = d->inset_top;
	out[8] = d->inset_bottom;
	out[9] = d->inset_left;
	out[10] = d->inset_right;
	put32(out + 11, total);
	put32(out + 15, offset);
	shot_hold(len == 6 && offset + n >= total);
	if (indexed) {
		gfx_read_rgb565(offset, out + 19, n);
	} else {
		gfx_read_packed(offset, out + 19, n);	// the whole panel's rows, whatever the frame buffer holds
	}
	return 19u + n;
}

// --- input ---

static uint8_t inject_status(input_inject_t r)
{
	switch (r) {
	case INPUT_INJ_OK:
		return DL_ST_OK;
	case INPUT_INJ_BUSY:
		return DL_ST_BUSY;
	case INPUT_INJ_NO_KEY:
		return DL_ST_UNAVAILABLE;
	default:
		return DL_ST_BAD_ARG;
	}
}

static size_t cmd_key(const uint8_t *req, uint16_t len, uint8_t *out)
{
	if (len >= 4 && req[0] == 0) {
		return status_only(out, inject_status(input_inject_action(req[1], req[2], (int8_t)req[3])));
	}
	if (len >= 7 && req[0] == 1) {
		return status_only(out, inject_status(input_inject_keys(get32(req + 1), get16(req + 5))));
	}
	if (len >= 1 && req[0] == 2) {
		input_inject_wake();
		return status_only(out, DL_ST_OK);
	}
	if (len >= 4 && req[0] == 3) {
		return status_only(out, inject_status(input_inject_action_hold(req[1], get16(req + 2))));
	}
	return status_only(out, DL_ST_BAD_ARG);
}

static size_t cmd_ptt(const uint8_t *req, uint16_t len, uint8_t *out)
{
	if (len != 1 && len != 3) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	bool down = req[0] != 0;
	uint32_t max_ms = len == 3 ? get16(req + 1) : 0;
	if (max_ms == 0 || max_ms > INPUT_INJECT_MAX_MS) {
		max_ms = INPUT_INJECT_MAX_MS;
	}
	uint8_t st = inject_status(input_inject_ptt(down, max_ms));
	if (st == DL_ST_OK) {
		dlog("debuglink: PTT %s (max %u ms)", down ? "down" : "up", (unsigned)max_ms);
	}
	out[0] = st;
	put16(out + 1, (uint16_t)max_ms);
	return 3;
}

// --- log ---

static size_t cmd_get_log(uint8_t *out, size_t cap)
{
	uint8_t more;
	uint32_t dropped;
	size_t n = dlog_read((char *)out + 6, cap - 6, &more, &dropped);

	out[0] = DL_ST_OK;
	put32(out + 1, dropped);
	out[5] = more;
	return 6 + n;
}

// --- view ---

static size_t cmd_get_view(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	uint8_t section = len >= 1 ? req[0] : 0;
	dl_text_t t;

	if (section >= DL_VIEW_COUNT) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	radio_get_view(&hostlink_view);
	out[0] = DL_ST_OK;
	put32(out + 1, hal_millis());
	out[5] = (uint8_t)(section + 1u < DL_VIEW_COUNT ? section + 1u : 0xFFu);
	dl_text_init(&t, (char *)out + 6, cap - 6 - 16);	// room kept for the truncation mark
	debuglink_view_section(section, &hostlink_view, &t);
	if (t.full) {
		t.cap += 16;
		t.full = false;
		dl_text(&t, "truncated=1\n");
	}
#if CONFIG_DEBUGLINK_DMRIP
	if (len >= 3) {
		// A page: offset u16, limit u16 (0 or none: the whole reply), a key prefix (3.7). Small replies over the air
		uint16_t limit = len >= 5 ? (uint16_t)(req[3] | (req[4] << 8)) : 0;
		if (limit == 0 || limit > cap - 6) {
			limit = (uint16_t)(cap - 6);
		} else if (limit < DL_VIEW_PAGE_MIN) {
			limit = DL_VIEW_PAGE_MIN;	// the section= line and the more= line always fit
		}
		t.len = dl_view_page((char *)out + 6, t.len, len > 5 ? (const char *)req + 5 : "", len > 5 ? len - 5u : 0,
				     (uint16_t)(req[1] | (req[2] << 8)), limit);
	}
#endif
	return 6 + t.len;
}

void debuglink_link_counters(uint32_t out[DL_LINK_COUNTERS])
{
	out[0] = parser.frames;
	out[1] = parser.bad_crc;
	out[2] = parser.too_long;
	out[3] = parser.timeouts;
}

// --- radio requests ---

static size_t cmd_radio(const uint8_t *req, uint16_t len, uint8_t *out)
{
	static const uint8_t arg_len[] = {
		[DL_OP_CHANNEL_STEP] = 1, [DL_OP_ZONE_POS] = 2, [DL_OP_ZONE] = 2, [DL_OP_VFO] = 1, [DL_OP_VFO_SET] = 4, [DL_OP_VFO_STEP] = 1,
		[DL_OP_POWER] = 1, [DL_OP_SQUELCH] = 1, [DL_OP_BANDWIDTH] = 1, [DL_OP_TONE] = 4, [DL_OP_MONITOR] = 1, [DL_OP_CLEAR_TEMP] = 0,
		[DL_OP_REPLY_CANCEL] = 0, [DL_OP_HOTSPOT_EXIT] = 0,
		[DL_OP_DMR_TARGET] = 4, [DL_OP_DMR_CONTACT] = 2, [DL_OP_DMR_CALL_BACK] = 0, [DL_OP_DMR_TARGET_CLEAR] = 0,
		[DL_OP_DMR_PRIVACY] = 3, [DL_OP_USB_NETWORK] = 1, [DL_OP_USB_NET_SETTINGS] = 5,
#if CONFIG_NET_PPP
		[DL_OP_PPP] = 1,
#endif
	};
	uint32_t now = hal_millis();

	if (len >= 1 && debuglink_is_feature_op(req[0])) {
		// The radio features' operations (debuglink_view_radio.c), under the same rate limit
		if (radio_op_done && (now - last_radio_op_ms) < RADIO_OP_GAP_MS) {
			return status_only(out, DL_ST_BUSY);
		}
		uint8_t st = debuglink_radio_feature_op(req[0], req + 1, (uint16_t)(len - 1u));
		if (st == DL_ST_OK) {
			last_radio_op_ms = now;
			radio_op_done = true;
		}
		return status_only(out, st);
	}
	if (len < 1 || req[0] == 0 || req[0] >= sizeof(arg_len) || len < 1u + arg_len[req[0]]) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	if (radio_op_done && (now - last_radio_op_ms) < RADIO_OP_GAP_MS) {
		return status_only(out, DL_ST_BUSY);
	}
	const uint8_t *a = req + 1;
	switch (req[0]) {
	case DL_OP_CHANNEL_STEP:
		radio_req_channel_step((int8_t)a[0]);
		break;
	case DL_OP_ZONE_POS:
		radio_req_zone_pos(get16(a));
		break;
	case DL_OP_ZONE:
		radio_req_zone(get16(a));
		break;
	case DL_OP_VFO:
		radio_req_vfo(a[0] != 0);
		break;
	case DL_OP_VFO_SET:	// RX, then TX if given: without it the VFO is simplex, whatever split it had
		radio_req_vfo_set_tx(get32(a), len >= 9u ? get32(a + 4) : get32(a));
		break;
	case DL_OP_VFO_STEP:
		radio_req_vfo_step((int8_t)a[0]);
		break;
	case DL_OP_POWER:
		radio_req_power((int8_t)a[0]);
		break;
	case DL_OP_SQUELCH:
		radio_req_squelch((int8_t)a[0]);
		break;
	case DL_OP_BANDWIDTH:
		if (a[0] > RADIO_BW_25K) {
			return status_only(out, DL_ST_BAD_ARG);
		}
		radio_req_bandwidth((radio_bw_t)a[0]);
		break;
	case DL_OP_TONE: {
		subtone_t tone = { .type = a[1], .value = get16(a + 2) };
		if ((a[0] & RADIO_TONE_BOTH) == 0 || a[0] > RADIO_TONE_BOTH || tone.type > TONE_DCS_INV) {
			return status_only(out, DL_ST_BAD_ARG);
		}
		radio_req_tone(a[0], tone);
		break;
	}
	case DL_OP_MONITOR:
		radio_req_monitor(a[0] != 0);
		break;
	case DL_OP_CLEAR_TEMP:
		radio_req_clear_temporary();
		break;
	case DL_OP_REPLY_CANCEL:
#if CONFIG_DMR
		radio_req_reply_cancel();
		break;
#else
		return status_only(out, DL_ST_UNAVAILABLE);
#endif
	case DL_OP_HOTSPOT_EXIT:
		hostlink_hotspot_exit();
		break;
#if CONFIG_DMR
	case DL_OP_DMR_TARGET:	// u32 LE: ID in bits 23:0, bit 24 private
		radio_req_dmr_target(get32(a) & 0xFFFFFFu, (get32(a) >> 24) & 1u, false);
		break;
	case DL_OP_DMR_CONTACT:
		radio_req_dmr_contact(get16(a));
		break;
	case DL_OP_DMR_CALL_BACK:
		radio_req_dmr_call_back();
		break;
	case DL_OP_DMR_TARGET_CLEAR:
		radio_req_dmr_target_clear();
		break;
#else
	case DL_OP_DMR_TARGET:
	case DL_OP_DMR_CONTACT:
	case DL_OP_DMR_CALL_BACK:
	case DL_OP_DMR_TARGET_CLEAR:
		return status_only(out, DL_ST_UNAVAILABLE);
#endif
	case DL_OP_DMR_PRIVACY:	// type u8, key u16 LE (RAM only, never stored)
#if CONFIG_DMR_PRIVACY
		radio_req_dmr_privacy(a[0], get16(a + 1));
		break;
#else
		return status_only(out, DL_ST_UNAVAILABLE);
#endif
	case DL_OP_USB_NETWORK:
		if (!hostlink_request_usb_network(a[0] != 0)) {
			return status_only(out, DL_ST_UNAVAILABLE);
		}
		break;
#if CONFIG_NET_PPP
	case DL_OP_PPP:
		hostlink_request_ppp(a[0] != 0);
		break;
#endif
	case DL_OP_USB_NET_SETTINGS: {	// bit 0 network at power-on, 1 passthrough, 2 fixed link; the link IP (0 = default)
#if CONFIG_USB_NETWORK
		uint32_t ip = (uint32_t)a[1] | ((uint32_t)a[2] << 8) | ((uint32_t)a[3] << 16) | ((uint32_t)a[4] << 24);
		settings_t *st = settings_begin();

		st->usb_mode = (a[0] & 1u) ? 1 : 0;
		st->net_flags = (uint8_t)((st->net_flags & SETTINGS_NET_TFTP_NO_WRITE) |	// not this op's
					  (CONFIG_DMR_CONTROL_STATION && (a[0] & 2u) ? SETTINGS_NET_PASSTHROUGH : 0) |
					  (CONFIG_DMR_CONTROL_STATION && (a[0] & 4u) ? SETTINGS_NET_FIXED_LINK : 0));
		st->net_link_ip = ip;
		settings_end(now);
		hostlink_settings_changed();
		break;
#else
		return status_only(out, DL_ST_UNAVAILABLE);
#endif
	}
	default:
		return status_only(out, DL_ST_BAD_ARG);
	}
	last_radio_op_ms = now;
	radio_op_done = true;
	return status_only(out, DL_ST_OK);
}

// --- chip: identity and option bytes, memory reads, reboot ---

static bool read_chip(hal_chip_t *c)
{
	return board.system != NULL && board.system->chip != NULL && board.system->chip(c);
}

static size_t cmd_info_chip(uint8_t *out)
{
	hal_chip_t c;

	if (!read_chip(&c)) {
		return status_only(out, DL_ST_UNAVAILABLE);
	}
	out[0] = DL_ST_OK;
	put32(out + 1, c.idcode);
	put16(out + 5, c.flash_kb);
	put32(out + 7, c.uid[0]);
	put32(out + 11, c.uid[1]);
	put32(out + 15, c.uid[2]);
	put32(out + 19, c.optcr);
	if (c.family == HAL_CHIP_STM32F4) {
		out[23] = dl_rdp_level(c.optcr);
		out[24] = dl_rdp_byte(c.optcr);
		put16(out + 25, dl_wrp_mask(c.optcr));
		out[27] = dl_bor_level(c.optcr);
		out[28] = dl_user_bits(c.optcr);
	} else {
		memset(out + 23, 0xFF, 6);	// no option bytes: nothing to decode
	}
	out[29] = c.family;
	return 30;
}

static size_t cmd_read_mem(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	if (len != 6) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	uint32_t addr = get32(req);
	uint32_t n = get16(req + 4);
	if (n == 0 || n > DL_MEM_READ_MAX || 5u + n > cap) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	// The address windows are the platform's
	if (board.system == NULL || board.system->read == NULL || board.system->mem_window == NULL) {
		return status_only(out, DL_ST_UNAVAILABLE);
	}
	if (!dl_mem_allowed(addr, n, board.system->mem_window)) {
		return status_only(out, DL_ST_REFUSED);
	}
	out[0] = DL_ST_OK;
	put32(out + 1, addr);
	board.system->read(addr, out + 5, n);
	return 5u + n;
}

bool debuglink_transmitting(void)
{
	radio_get_view(&hostlink_view);
	if (hostlink_view.state == RS_TX) {
		return true;
	}
#if CONFIG_HOTSPOT
	hotspot_view_t h;
	hotspot_get_view(&h);
	if (h.transmitting) {
		return true;
	}
#endif
	return false;
}

static uint8_t reboot_gate(uint8_t mode, uint32_t token)
{
	hal_chip_t c;
	bool have = read_chip(&c);
	return dl_reboot_check(mode, token, have ? &c : NULL, debuglink_transmitting());
}

static size_t cmd_reboot(const uint8_t *req, uint16_t len, uint8_t *out)
{
	if (len != 5 || req[0] > HAL_REBOOT_LOADER) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	if (board.system == NULL || board.system->reboot == NULL) {
		return status_only(out, DL_ST_UNAVAILABLE);
	}
	uint8_t mode = req[0];
	uint32_t token = get32(req + 1);
	uint8_t why = reboot_gate(mode, token);
#if !(defined(BOOT_LOADER_KEPT) && CONFIG_CRASH_LOG)
	// The loader is the BL2's, found through the kept restart word
	if (why == DL_REBOOT_OK && mode == HAL_REBOOT_LOADER) {
		why = DL_REBOOT_NO_LOADER;
	}
#endif
	if (why != DL_REBOOT_OK) {
		dlog("debuglink: reboot %u refused (%u)", mode, why);
		out[0] = DL_ST_REFUSED;
		out[1] = why;
		return 2;
	}
	reboot_pending = true;
	reboot_mode = mode;
	reboot_token = token;
#if CONFIG_FOTA
	reboot_delay_ms = REBOOT_DELAY_MS;
#endif
	dlog("debuglink: reboot %s in %u ms",
	     mode == HAL_REBOOT_ROM_DFU ? "ROM DFU" : mode == HAL_REBOOT_LOADER ? "loader" : "normal",
	     (unsigned)REBOOT_DELAY_MS);
	out[0] = DL_ST_OK;
	out[1] = DL_REBOOT_OK;
	return 2;
}

#if CONFIG_FOTA
uint8_t debuglink_restart_after_reply(uint32_t token)
{
	if (board.system == NULL || board.system->reboot == NULL) {
		return DL_REBOOT_ARM_FAILED;
	}
	const uint8_t why = reboot_gate(HAL_REBOOT_NORMAL, token);
	if (why == DL_REBOOT_OK) {
		reboot_pending = true;
		reboot_mode = HAL_REBOOT_NORMAL;
		reboot_token = token;
		reboot_delay_ms = FOTA_REBOOT_DELAY_MS;
	}
	return why;
}

void debuglink_restart_cancel(void)
{
	reboot_pending = false;
}
#endif

// After the reply went out: wait for USB to send it, check the gate again (a PTT may have come in), then reboot
static void reboot_now(void)
{
	reboot_pending = false;
	hal_delay_ms(reboot_delay_ms);
	uint8_t why = reboot_gate(reboot_mode, reboot_token);
	if (why != DL_REBOOT_OK) {
		dlog("debuglink: reboot %u aborted (%u)", reboot_mode, why);
		return;
	}
	settings_flush();	// a change still in its save delay (a mode picked just before) survives the restart
	if (!crash_reboot(board.system, reboot_mode, CRASH_WHY_DEBUGLINK)) {
		dlog("debuglink: reboot %u failed (%u)", reboot_mode, DL_REBOOT_ARM_FAILED);
	}
}

#if CONFIG_FOTA
static uint32_t later_at;	// a restart a network request armed: when it comes (bit 0 set), 0 none

void debuglink_restart_later(uint32_t now_ms)
{
	if (reboot_pending) {
		reboot_pending = false;
		later_at = (now_ms + reboot_delay_ms) | 1u;
	}
}

void debuglink_restart_poll(uint32_t now_ms)
{
	if (later_at != 0 && (int32_t)(now_ms - later_at) >= 0) {
		later_at = 0;
		reboot_delay_ms = 0;	// waited already: the network stack sent the reply meanwhile
		reboot_now();
	}
}
#endif

// --- the settings / journal region (docs/spec/debuglink.md 3.13) ---

static size_t cmd_storage(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	const hal_flash_map_t *m = storage_map();

	if (len < 1) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	if (m == NULL || board.flash == NULL) {
		return status_only(out, DL_ST_UNAVAILABLE);
	}
	switch (req[0]) {
	case DL_STORAGE_OP_INFO: {
		out[0] = DL_ST_OK;
		out[1] = (uint8_t)storage_region();
		out[2] = storage_claim_pending();
		put32(out + 3, m->settings_addr);
		put32(out + 7, m->settings_size);
		put32(out + 11, m->journal_addr);
		put32(out + 15, 2u * STORAGE_SECTOR);
		put32(out + 19, m->calibration_addr);
		put32(out + 23, m->calibration_size);
		out[27] = storage_range_foreign() ? 1u : 0u;	// flags; hosts that predate it read 27 bytes
		return 28;
	}
	case DL_STORAGE_OP_READ: {
		if (len != 7) {
			return status_only(out, DL_ST_BAD_ARG);
		}
		uint32_t addr = get32(req + 1);
		uint32_t n = get16(req + 5);
		if (n == 0 || n > DL_MEM_READ_MAX || 5u + n > cap) {
			return status_only(out, DL_ST_BAD_ARG);
		}
		if (!storage_debug_read_allowed(addr, n)) {
			return status_only(out, DL_ST_REFUSED);
		}
		storage_lock();
		bool ok = board.flash->read(addr, out + 5, n);
		storage_unlock();
		if (!ok) {
			return status_only(out, DL_ST_UNAVAILABLE);
		}
		out[0] = DL_ST_OK;
		put32(out + 1, addr);
		return 5u + n;
	}
	case DL_STORAGE_OP_CLAIM: {
		hal_chip_t c;
		if (len != 5) {
			return status_only(out, DL_ST_BAD_ARG);
		}
		bool have = read_chip(&c);
		uint8_t why = dl_reboot_check(HAL_REBOOT_NORMAL, get32(req + 1), have ? &c : NULL, false);
		if (why != DL_REBOOT_OK) {
			out[0] = DL_ST_REFUSED;
			out[1] = why;
			return 2;
		}
		if (!storage_claim_request()) {
			return status_only(out, DL_ST_UNAVAILABLE);	// not foreign: nothing to claim
		}
		dlog("debuglink: storage claimed, erasing");
		out[0] = DL_ST_OK;
		out[1] = DL_REBOOT_OK;
		return 2;
	}
	default:
		return status_only(out, DL_ST_BAD_ARG);
	}
}

// --- dispatch ---

#define LINK_WATCH	CONFIG_CRASH_LOG	// the tick that acts on it needs the crash log
#define LINK_WATCH_MIN_S	5u	// a typo must not become a restart loop

#if LINK_WATCH
static uint32_t link_watch_cause(uint32_t now_ms)
{
	return hostlink_port_state(now_ms) | ((parser.bad_crc > 0xFFFFu) ? 0xFFFFu : parser.bad_crc);
}
#endif

// A command from either transport: the host port's frames (handle) or over the air (debuglink_dispatch)
static size_t serve(uint8_t cmd, const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	uint32_t frame_ms = hal_millis();

	switch (cmd) {
	case DL_CMD_LINK_HOLD: {
		uint32_t watch_s = (len == 3) ? ((uint32_t)req[1] | ((uint32_t)req[2] << 8)) : 0u;

		if (((len != 1) && (len != 3)) || ((watch_s != 0u) && (watch_s < LINK_WATCH_MIN_S))) {
			out[0] = DL_ST_BAD_ARG;
			return 1;
		}
#if LINK_WATCH
		watchdog_link_watch(frame_ms, (req[0] != 0) ? (watch_s * 1000u) : 0u, link_watch_cause);
#else
		if (watch_s != 0u) {
			out[0] = DL_ST_UNAVAILABLE;
			return 1;
		}
#endif
		hostlink_side_hold(req[0] != 0, frame_ms);
		out[0] = DL_ST_OK;
		return 1;
	}
	case DL_CMD_PING:
		out[0] = DL_ST_OK;
		memcpy(out + 1, req, len);
		return 1u + len;
	case DL_CMD_VERSION:
		return cmd_version(req, len, out, cap);
	case DL_CMD_GET_DIAG:
		return cmd_get_diag(req, len, out, cap);
	case DL_CMD_RESET_COUNTERS:
		return cmd_reset(out);
	case DL_CMD_SCREENSHOT:
		return cmd_screenshot(req, len, out, cap);
	case DL_CMD_KEY:
		return cmd_key(req, len, out);
	case DL_CMD_PTT:
		return cmd_ptt(req, len, out);
	case DL_CMD_GET_LOG:
		return cmd_get_log(out, cap);
	case DL_CMD_GET_VIEW:
		return cmd_get_view(req, len, out, cap);
	case DL_CMD_RADIO:
		return cmd_radio(req, len, out);
	case DL_CMD_INFO_CHIP:
		return cmd_info_chip(out);
	case DL_CMD_READ_MEM:
		return cmd_read_mem(req, len, out, cap);
	case DL_CMD_REBOOT:
		return cmd_reboot(req, len, out);
	case DL_CMD_DMR_DATA:
		return debuglink_cmd_dmr_data(req, len, out, cap);
	case DL_CMD_STORAGE:
		return cmd_storage(req, len, out, cap);
	case DL_CMD_AUDIO_PROBE:
		return debuglink_cmd_audio_probe(req, len, out, cap);
#if CONFIG_HOTSPOT_SPLIT
	case DL_CMD_SPLIT:
		return debuglink_cmd_split(req, len, out, cap);
#endif
	case DL_CMD_APRS:
		if (debuglink_cmd_position(req, len, &out[0])) {
			return 1;
		}
		return debuglink_cmd_aprs(req, len, out, cap);
	case DL_CMD_SNMP:
		return debuglink_cmd_snmp(req, len, out, cap);
	case DL_CMD_STUB:
		if (hostlink_remote()) {
			return status_only(out, DL_ST_UNAVAILABLE);	// the RAM monitor answers on the cable only
		}
		return stub_entry_request(req, len, out, cap);	// core/stubentry; unavailable without CONFIG_STUB_ENTRY
	case DL_CMD_CRASH:
		return debuglink_cmd_crash(req, len, out, cap);
	case DL_CMD_WATCHDOG:
		return debuglink_cmd_watchdog(req, len, out, cap);
	case DL_CMD_RX2:
		return debuglink_cmd_rx2(req, len, out, cap);
	case DL_CMD_IDDB:
		return debuglink_cmd_iddb(req, len, out, cap);
	case DL_CMD_T3:
		return debuglink_cmd_t3(req, len, out, cap);
	case DL_CMD_CPKV:
		return debuglink_cmd_cpkv(req, len, out, cap);
	case DL_CMD_CHIP_REG:
		return debuglink_cmd_chip_reg(req, len, out, cap);
	case DL_CMD_HWOPT:
		return debuglink_cmd_hwopt(req, len, out, cap);
	case DL_CMD_SATELLITE:
		return debuglink_cmd_satellite(req, len, out, cap);
#if CONFIG_AIR_RAW
	case DL_CMD_AIR:
		return debuglink_cmd_air(req, len, out, cap);
#endif
	case DL_CMD_SUPPORT:
#if CONFIG_SUPPORT_INFO
		return debuglink_cmd_support(req, len, out, cap);
#else
		return status_only(out, DL_ST_UNAVAILABLE);
#endif
#if CONFIG_DEBUGLINK_DMRIP
	case DL_CMD_DETOUR:
		return debuglink_cmd_detour(req, len, out, cap);
	case DL_CMD_DMRIP:
		return debuglink_cmd_dmrip(req, len, out, cap);
#endif
	case DL_CMD_BT:
#if CONFIG_BT && CONFIG_BT_HOSTLINK
		return debuglink_cmd_bt(req, len, out, cap);
#else
		return status_only(out, DL_ST_UNAVAILABLE);
#endif
#if CONFIG_FOTA
	case DL_CMD_FOTA:
		return debuglink_cmd_fota(req, len, out, cap);
#endif
#if CONFIG_DSTAR
	case DL_CMD_DSTAR:
		return debuglink_cmd_dstar(req, len, out);
#endif
	case DL_CMD_CODEPLUG:
#if CONFIG_CPS_FAST
		return cps_fast_cmd(req, len, out, cap, hal_millis());
#else
		return status_only(out, DL_ST_UNAVAILABLE);
#endif
	default:
		return status_only(out, DL_ST_UNKNOWN_CMD);
	}
}

// A frame from the host port: the port's owner (a CPS session waiting to answer) and the link watch see the host
// alive. Only this port's frames: an over-the-air client polling must not keep a dead cable's watch fed
static size_t handle(uint8_t cmd, const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	uint32_t frame_ms = hal_millis();

	hostlink_side_frame(frame_ms);
#if LINK_WATCH
	watchdog_link_busy(true, frame_ms);
	size_t n = serve(cmd, req, len, out, cap);
	watchdog_link_busy(false, hal_millis());
	return n;
#else
	return serve(cmd, req, len, out, cap);
#endif
}

#if CONFIG_DEBUGLINK_DMRIP
size_t debuglink_dispatch(uint8_t cmd, const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	return serve(cmd, req, len, out, cap);
}

static uint32_t reply_gen;

uint8_t *debuglink_reply_buffer(void)
{
	return reply;
}

uint32_t debuglink_reply_gen(void)
{
	return reply_gen;
}
#endif

static void write_out(const uint8_t *buf, size_t len)
{
	hostlink_write(buf, len);
}

static size_t side_feed(const uint8_t *buf, size_t len, uint32_t now_ms)
{
#if CONFIG_DEBUGLINK_DMRIP
	reply_gen++;		// the over-the-air transport's last reply in reply[] may go
#endif
	size_t took = dl_parser_feed(&parser, buf, len, now_ms, handle, write_out, reply);
	if (reboot_pending) {
		reboot_now();
	}
	stub_entry_service();		// enters the RAM monitor after a verified STUB ENTER (noreturn); else a no-op
	debuglink_crash_service();	// a crash test asked for (noreturn); else a no-op
	debuglink_watchdog_service();	// a watchdog test asked for (ends in a reset); else a no-op
	debuglink_rx2_service();	// the second SoC's update bridge asked for (noreturn); else a no-op
	debuglink_keyrun_service();	// the host port's reattach a key run asked for; else a no-op
	return took;
}

static bool side_in_frame(uint32_t now_ms)
{
	return dl_parser_in_frame(&parser, now_ms);
}

static const hostlink_side_t side = {
	.start = DL_SOF1,
	.feed = side_feed,
	.in_frame = side_in_frame,
};

void debuglink_start(void)
{
	dl_parser_init(&parser);
	hostlink_set_side_protocol(&side);
	dlog("debuglink: up, %s %s", board.name, RFOUNDRY_GIT);
}

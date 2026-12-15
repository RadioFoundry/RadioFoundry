// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS on the debug link (docs/spec/debuglink.md 3.16, docs/spec/aprs.md 13): the "aprs" view section and the APRS
// command (send now, status, message, a RAM-only test callsign, configuration fields, NMEA injection). Built without
// CONFIG_APRS: "aprs.built=0" and the command answers unavailable. The position settings' fields and the NMEA
// injection are the position service's (debuglink_position.c), taken before the command gets here.
#include <string.h>
#include "config.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"

#if CONFIG_APRS
#include "hal_time.h"
#include "aprs/aprs.h"
#include "board.h"
#include "aprs/aprs_beacon.h"

static const char *word(uint8_t v, const char *const *names, uint8_t n)
{
	return v < n ? names[v] : "?";
}

static void view_settings(dl_text_t *t)
{
	static const char *const vias[] = { "rf", "dmr", "both" };
	aprs_cfg_t c;

	aprs_get_cfg(&c);
	dl_text(t, "aprs.built=1\naprs.tocall=%s\n", APRS_TOCALL);
	dl_text(t, "set.aprs_tx=%u\nset.aprs_region=%u\nset.aprs_ssid=%u\nset.aprs_symbol=%c%c\nset.aprs_path=%s\n",
		c.tx_on, c.region, c.ssid, c.sym_table, c.sym_code, aprs_path_text(c.path));
	dl_text(t, "set.aprs_interval_s=%u\nset.aprs_smart=%u\nset.aprs_distance_m=%u\nset.aprs_after_ptt=%u\n",
		c.interval_s, c.smart, c.distance_m, c.after_ptt);
	dl_text(t, "set.aprs_boot=%u\nset.aprs_level=%u\nset.aprs_txdelay=%u\nset.aprs_via=%s\nset.aprs_dmr_dst=%u\n"
		"set.aprs_power=%u\n", c.boot, c.level, c.txdelay, word(c.via, vias, 3), (unsigned)c.dmr_dst, c.power);
	dl_text(t, "set.aprs_dmr_udt=%u\nset.aprs_kiss=%u\nset.aprs_rx=%u\nset.aprs_igate=%u\n",
		c.dmr_udt, c.kiss, c.rx_on, c.igate);
	dl_text(t, "set.aprs_igate_tx=%u\nset.aprs_digi=%u\nset.aprs_to_is=%u\nset.aprs_mute=%u\n", c.igate_tx, c.digi, c.to_is,
		c.mute);
}

// The aprs_rx section: what was received (frames, gated, repeated, the decoder's counters, the newest message), apart
// from aprs, which outgrew a reply with them on radios with GPS and APRS receive (truncated=1 before pos.*)
static void view_rx(dl_text_t *t)
{
	dl_text(t, "aprs.rx_built=%u\n", CONFIG_APRS_RX);
#if CONFIG_APRS_RX
	aprs_view_t v;
	aprs_get_view(&v);
	dl_text(t, "aprs.rx_listening=%u\naprs.rx_frames=%u\naprs.rx_bad=%u\n", aprs_rx_listening() ? 1u : 0u,
		(unsigned)v.rx_frames, (unsigned)v.rx_bad);
	dl_text(t, "aprs.igated=%u\naprs.is_to_rf=%u\naprs.digi_sent=%u\n", (unsigned)v.igated, (unsigned)v.is_to_rf,
		(unsigned)v.digi_sent);
	aprs_rx_stats_t rs;
	aprs_rx_stats(&rs);
	dl_text(t, "aprs.rx_peak=%u\naprs.rx_bits=%u\naprs.rx_hdlc_frames=%u\naprs.rx_fcs_errors=%u\naprs.rx_aborts=%u\n"
		"aprs.rx_start_fails=%u\n", rs.peak, (unsigned)rs.bits, (unsigned)rs.frames, (unsigned)rs.fcs_errors,
		(unsigned)rs.aborts, (unsigned)rs.start_fails);
	uint32_t src_blocks = 0, src_lost = 0;	// the board's receive audio (hal_afsk_t.rx_stats), 0 where not counted
	if (board.afsk != NULL && board.afsk->rx_stats != NULL) {
		board.afsk->rx_stats(&src_blocks, &src_lost);
	}
	dl_text(t, "aprs.rx_src_blocks=%u\naprs.rx_src_lost=%u\n", (unsigned)src_blocks, (unsigned)src_lost);
	aprs_msg_t m;	// the newest message received (the inbox is small: its count stops at full)
	if (aprs_msg_peek(0, &m)) {
		dl_text_kv_str(t, "aprs.msg_from", m.from);
		dl_text_kv_str(t, "aprs.msg_text", m.text);
	}
#endif
}

void debuglink_view_aprs(uint8_t part, dl_text_t *t)
{
	static const char *const blocks[] = { "ok", "no_call", "no_freq", "not_amateur", "no_position", "no_afsk",
					      "busy" };
	static const char *const srcs[] = { "none", "gps", "host", "fixed" };
	static const char *const fails[] = { "none", "busy", "aborted", "no_key", "no_afsk", "timeout" };
	static const char *const whys[] = { "none", "interval", "smart", "turn", "distance", "ptt", "manual", "boot" };
	aprs_view_t v;

	if (part == 1) {
		view_settings(t);
		return;
	}
	if (part == 2) {
		view_rx(t);
		return;
	}
	aprs_get_view(&v);
	dl_text(t, "aprs.built=1\naprs.afsk_built=%u\naprs.dmr_built=%u\naprs.rx_built=%u\naprs.igate_built=%u\n",
		CONFIG_APRS_AFSK, (CONFIG_APRS && CONFIG_DMR), CONFIG_APRS_RX, CONFIG_APRS_IGATE);
	dl_text(t, "aprs.call=%s\naprs.block=%s\naprs.freq_hz=%u\n", v.call, word(v.block, blocks, 7),
		(unsigned)v.freq_hz);
	dl_text(t, "aprs.pos_src=%s\naprs.pos_valid=%u\n", word(v.pos_src, srcs, 4), v.pos_valid);
	if (v.pos_valid) {
		dl_text_deg(t, "aprs.lat", v.lat);
		dl_text_deg(t, "aprs.lon", v.lon);
		dl_text(t, "aprs.pos_age_s=%u\n", (unsigned)v.pos_age_s);
	}
	dl_text(t, "aprs.next_s=%d\naprs.last_why=%s\naprs.last_ms=%u\naprs.rf_active=%u\n",
		v.next_s == 0xFFFFu ? -1 : (int)v.next_s, word(v.last_why, whys, 8), (unsigned)v.last_ms, v.rf_active);
	dl_text_kv_str(t, "aprs.last_info", v.last_info);
	dl_text(t, "aprs.rf_sent=%u\naprs.rf_failed=%u\naprs.rf_fail=%s\naprs.rf_busy=%u\naprs.dmr_sent=%u\n"
		"aprs.dmr_failed=%u\n", (unsigned)v.rf_sent, (unsigned)v.rf_failed, word(v.rf_fail, fails, 6),
		(unsigned)v.rf_busy, (unsigned)v.dmr_sent, (unsigned)v.dmr_failed);
	dl_text(t, "aprs.host_in=%u\naprs.host_out=%u\naprs.host_dropped=%u\naprs.txq_dropped=%u\n",
		(unsigned)v.host_in, (unsigned)v.host_out, (unsigned)v.host_dropped, (unsigned)v.txq_dropped);
	dl_text(t, "aprs.stations=%u\naprs.messages=%u\n", v.stations, v.messages);
	dl_text(t, "aprs.msg_pending=%u\naprs.msg_tries=%u\naprs.msg_acked=%u\n", v.msg_pending, v.msg_tries, v.msg_acked);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// The text after the op byte, NUL terminated (n <= DL_REQ_MAX - 1)
static void text_arg(char *dst, const uint8_t *a, uint16_t n)
{
	memcpy(dst, a, n);
	dst[n] = '\0';
}

// DL_APRS_OP_SET: field u8, value u32 (signed fields as two's complement)
static uint8_t set_field(uint8_t field, uint32_t val)
{
	aprs_cfg_t c;

	aprs_get_cfg(&c);
	switch (field) {
	case DL_APRS_F_TX: c.tx_on = val != 0; break;
	case DL_APRS_F_REGION:
		if (val >= APRS_REGION_COUNT) {
			return DL_ST_BAD_ARG;
		}
		c.region = (uint8_t)val;
		break;
	case DL_APRS_F_FREQ_HZ: c.freq_hz = val; break;
	case DL_APRS_F_SSID:
		if (val > 15) {
			return DL_ST_BAD_ARG;
		}
		c.ssid = (uint8_t)val;
		break;
	case DL_APRS_F_INTERVAL_S: c.interval_s = (uint16_t)val; break;
	case DL_APRS_F_SMART: c.smart = val != 0; break;
	case DL_APRS_F_VIA:
		if (val >= APRS_VIA_COUNT) {
			return DL_ST_BAD_ARG;
		}
		c.via = (uint8_t)val;
		break;
	case DL_APRS_F_DMR_DST: c.dmr_dst = val; break;
	case DL_APRS_F_LEVEL:
		if (val > 100) {
			return DL_ST_BAD_ARG;
		}
		c.level = (uint8_t)val;
		break;
	case DL_APRS_F_PATH:
		if (val >= APRS_PATH_COUNT) {
			return DL_ST_BAD_ARG;
		}
		c.path = (uint8_t)val;
		break;
	case DL_APRS_F_KISS: c.kiss = val != 0; break;
	case DL_APRS_F_DMR_UDT: c.dmr_udt = val != 0; break;
	case DL_APRS_F_AFTER_PTT: c.after_ptt = val != 0; break;
	case DL_APRS_F_DISTANCE_M: c.distance_m = (uint16_t)val; break;
	case DL_APRS_F_RX: c.rx_on = val != 0; break;
	case DL_APRS_F_IGATE: c.igate = val != 0; break;
	case DL_APRS_F_IGATE_TX: c.igate_tx = val != 0; break;
	case DL_APRS_F_DIGI: c.digi = (uint8_t)val; break;
	case DL_APRS_F_TO_IS: c.to_is = val != 0; break;
	case DL_APRS_F_MUTE: c.mute = val != 0; break;
	case DL_APRS_F_POWER:
		if (val > board.power_count) {
			return DL_ST_BAD_ARG;
		}
		c.power = (uint8_t)val;
		break;
	case DL_APRS_F_TXDELAY:
		if (val < 5 || val > 100) {
			return DL_ST_BAD_ARG;
		}
		c.txdelay = (uint8_t)val;
		break;
	default:
		return DL_ST_BAD_ARG;
	}
	aprs_set_cfg(&c, hal_millis());
	return DL_ST_OK;
}

size_t debuglink_cmd_aprs(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	char text[DL_REQ_MAX];
	uint8_t st = DL_ST_OK;

	(void)cap;
	if (len < 1) {
		out[0] = DL_ST_BAD_ARG;
		return 1;
	}
	const uint8_t *a = req + 1;
	uint16_t n = (uint16_t)(len - 1u);
	switch (req[0]) {
	case DL_APRS_OP_SEND_NOW:
		st = aprs_send_now() ? DL_ST_OK : DL_ST_REFUSED;
		break;
	case DL_APRS_OP_STATUS:
		text_arg(text, a, n);
		st = aprs_send_status(text) ? DL_ST_OK : DL_ST_REFUSED;
		break;
	case DL_APRS_OP_MESSAGE: {
		// "CALL text": the addressee, one space, the text
		text_arg(text, a, n);
		char *sp = strchr(text, ' ');
		if (sp == NULL) {
			st = DL_ST_BAD_ARG;
			break;
		}
		*sp = '\0';
		st = aprs_send_message(text, sp + 1) ? DL_ST_OK : DL_ST_BUSY;
		break;
	}
	case DL_APRS_OP_TEST_CALL:
		if (n > 9) {
			st = DL_ST_BAD_ARG;
			break;
		}
		text_arg(text, a, n);
		aprs_set_test_call(text);
		break;
	case DL_APRS_OP_SET:
		st = n == 5 ? set_field(a[0], get32(a + 1)) : DL_ST_BAD_ARG;
		break;
	default:
		st = DL_ST_BAD_ARG;
		break;
	}
	out[0] = st;
	return 1;
}

#else

void debuglink_view_aprs(uint8_t part, dl_text_t *t)
{
	(void)part;
	dl_text(t, "aprs.built=0\n");
}

size_t debuglink_cmd_aprs(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	(void)req;
	(void)len;
	(void)cap;
	out[0] = DL_ST_UNAVAILABLE;
	return 1;
}

#endif

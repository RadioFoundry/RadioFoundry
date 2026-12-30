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
#include "packet/packet.h"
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
	dl_text(t, "aprs.\1built=1\ntocall=%s\n", APRS_TOCALL);
	dl_text(t, "set.aprs_\1tx=%u\nregion=%u\nssid=%u\nsymbol=%c%c\npath=%s\n",
		c.tx_on, c.region, c.ssid, c.sym_table, c.sym_code, aprs_path_text(c.path));
	dl_text(t, "set.aprs_\1interval_s=%u\nsmart=%u\ndistance_m=%u\nafter_ptt=%u\n",
		c.interval_s, c.smart, c.distance_m, c.after_ptt);
	dl_text(t, "set.aprs_\1boot=%u\nlevel=%u\ntxdelay=%u\nvia=%s\ndmr_dst=%u\n"
		"power=%u\n", c.boot, c.level, c.txdelay, word(c.via, vias, 3), (unsigned)c.dmr_dst, c.power);
	dl_text(t, "set.aprs_\1dmr_udt=%u\nkiss=%u\nrx=%u\nigate=%u\n",
		c.dmr_udt, c.kiss, c.rx_on, c.igate);
	dl_text(t, "set.aprs_\1igate_tx=%u\ndigi=%u\nto_is=%u\nmute=%u\npacket=%u\n", c.igate_tx, c.digi, c.to_is,
		c.mute, c.packet);
}

// The receiver's counters and the newest message, in a section of their own: in the aprs section they outgrew a reply
static void view_rx(dl_text_t *t)
{
	dl_text(t, "aprs.\1built=1\nrx_built=%u\n", CONFIG_APRS_RX);
#if CONFIG_APRS_RX
	packet_rx_stats_t rs;
	packet_rx_stats(&rs);
	dl_text(t, "aprs.rx_\1peak=%u\nbits=%u\nhdlc_frames=%u\nfcs_errors=%u\naborts=%u\n"
		"start_fails=%u\n", rs.peak, (unsigned)rs.bits, (unsigned)rs.frames, (unsigned)rs.fcs_errors,
		(unsigned)rs.aborts, (unsigned)rs.start_fails);
	uint32_t src_blocks = 0, src_lost = 0;	// the board's receive audio (hal_afsk_t.rx_stats), 0 where not counted
	if (board.afsk != NULL && board.afsk->rx_stats != NULL) {
		board.afsk->rx_stats(&src_blocks, &src_lost);
	}
	dl_text(t, "aprs.rx_src_\1blocks=%u\nlost=%u\n", (unsigned)src_blocks, (unsigned)src_lost);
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
					      "busy", "not_fm", "scanning", "packet" };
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
	dl_text(t, "aprs.\1built=1\nafsk_built=%u\ndmr_built=%u\nrx_built=%u\nigate_built=%u\n",
		CONFIG_APRS_AFSK, (CONFIG_APRS && CONFIG_DMR), CONFIG_APRS_RX, CONFIG_APRS_IGATE);
	dl_text(t, "aprs.\1call=%s\nblock=%s\nfreq_hz=%u\n", v.call, word(v.block, blocks, 10),
		(unsigned)v.freq_hz);
	dl_text(t, "aprs.\1packet_built=%u\npacket=%u\npk_block=%s\nduty_holds=%u\n", CONFIG_PACKET_TNC, v.packet,
		word(v.pk_block, blocks, 10), (unsigned)v.duty_holds);
	dl_text(t, "aprs.pos_\1src=%s\nvalid=%u\n", word(v.pos_src, srcs, 4), v.pos_valid);
	if (v.pos_valid) {
		dl_text_deg(t, "aprs.lat", v.lat);
		dl_text_deg(t, "aprs.lon", v.lon);
		dl_text(t, "aprs.pos_age_s=%u\n", (unsigned)v.pos_age_s);
	}
	dl_text(t, "aprs.\1next_s=%d\nlast_why=%s\nlast_ms=%u\nrf_active=%u\n",
		v.next_s == 0xFFFFu ? -1 : (int)v.next_s, word(v.last_why, whys, 8), (unsigned)v.last_ms, v.rf_active);
	dl_text_kv_str(t, "aprs.last_info", v.last_info);
	dl_text(t, "aprs.\1rf_sent=%u\nrf_failed=%u\nrf_fail=%s\nrf_busy=%u\ndmr_sent=%u\n"
		"dmr_failed=%u\n", (unsigned)v.rf_sent, (unsigned)v.rf_failed, word(v.rf_fail, fails, 6),
		(unsigned)v.rf_busy, (unsigned)v.dmr_sent, (unsigned)v.dmr_failed);
	dl_text(t, "aprs.\1rx_frames=%u\nrx_bad=%u\nhost_in=%u\nhost_out=%u\nhost_dropped=%u\n"
		"txq_dropped=%u\n", (unsigned)v.rx_frames, (unsigned)v.rx_bad, (unsigned)v.host_in,
		(unsigned)v.host_out, (unsigned)v.host_dropped, (unsigned)v.txq_dropped);
	dl_text(t, "aprs.\1igated=%u\nis_to_rf=%u\ndigi_sent=%u\nstations=%u\nmessages=%u\n",
		(unsigned)v.igated, (unsigned)v.is_to_rf, (unsigned)v.digi_sent, v.stations, v.messages);
	dl_text(t, "aprs.\1msg_pending=%u\nmsg_tries=%u\nmsg_acked=%u\nrx_listening=%u\n", v.msg_pending,
		v.msg_tries, v.msg_acked, packet_rx_listening() ? 1u : 0u);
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
#if CONFIG_APRS && CONFIG_DMR
	const aprs_cfg_t was = c;	// not read again below: a key a CPS writes meanwhile isn't this change
#endif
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
	case DL_APRS_F_DMR_DST:
		if (val > CODEPLUG_DMR_ID_MAX) {
			return DL_ST_BAD_ARG;
		}
		c.dmr_dst = val != 0 ? val : APRS_DMR_DST_DEFAULT;
		break;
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
	case DL_APRS_F_PACKET:
		if (!CONFIG_PACKET_TNC) {
			return DL_ST_BAD_ARG;
		}
		c.packet = val != 0;
		break;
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
#if CONFIG_APRS && CONFIG_DMR
	if (!aprs_dst_store(&was, &c)) {
		return DL_ST_BUSY;
	}
#endif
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

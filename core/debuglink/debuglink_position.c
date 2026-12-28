// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The position service on the debug link (docs/spec/debuglink.md 3.16, docs/spec/position.md): the "pos" keys of the
// aprs view sections and the position part of the APRS command (the position settings' fields, NMEA as from the
// host). There with or without APRS; built without CONFIG_POSITION: "pos.built=0".
#include <string.h>
#include "config.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"

#if CONFIG_POSITION
#include "hal_time.h"
#include "board.h"
#include "position/position.h"

void debuglink_view_position(uint8_t part, dl_text_t *t)
{
	static const char *const srcs[] = { "none", "gps", "host", "fixed" };
	position_cfg_t c;

	position_get_cfg(&c);
	if (part == 1) {
		// The first two keep the names they had as APRS settings
		dl_text(t, "set.\1aprs_pos_src=%u\naprs_dmr_gps=%u\nysf_gps=%u\npos_ambiguity=%u\n", c.pref, c.dmr_gps,
			c.ysf_gps, c.ambiguity);
		dl_text_deg(t, "set.pos_lat", c.fix_lat);
		dl_text_deg(t, "set.pos_lon", c.fix_lon);
#if CONFIG_GPS
		// The board's receiver (board_t.gps): its fix, the module heard, powered and listened to now, its counters
		// and rate. Here, not in the aprs part: that part outgrew a reply on radios with APRS receive and a fix
		uint32_t good, bad, bytes, baud;
		uint32_t now_ms = hal_millis();
		position_gps_t g;
		bool heard = position_gps(&g, now_ms);
		dl_text(t, "pos.gps_\1heard=%u\nfix=%u\nsats=%u\n", heard, heard && g.fix, heard ? g.sats : 0u);
#if CONFIG_GPS_SKY
		dl_text(t, "pos.gps_sky=%u/%u\n", heard ? g.mode : 0u, heard ? g.in_view : 0u);
#endif
#if CONFIG_BENCH_DIAG
		if (heard) {
			// The first fix's timing (position_start_t), 65535 not yet: now / heard / signal / fix, satellites / signal
			dl_text(t, "pos.gps_start=%u/%u/%u/%u/%u/%u\n", g.on_s, g.start.heard_s, g.start.signal_s, g.start.fix_s,
				g.start.sats, g.start.snr);
		}
		if (board_gps_has_systems()) {
			dl_text(t, "set.gps_systems=%u\n", settings_gps_systems_of(SETTINGS_FIELD(gps)));
		}
#endif
		board_gps_counts(&good, &bad, &bytes, &baud);
		dl_text(t, "pos.gps_\1present=%u\non=%u\nnmea=%u/%u/%u\nbaud=%u\n", board_has_gps(),
			board_gps_running(), (unsigned)good, (unsigned)bad, (unsigned)bytes, (unsigned)baud);
#if CONFIG_BENCH_DIAG
		if (board.gps != NULL && board.gps->errors != NULL) {
			uint32_t lines, uart, dropped;
			board.gps->errors(&lines, &uart, &dropped);
			dl_text(t, "pos.gps_errs=%u/%u/%u\n", (unsigned)lines, (unsigned)uart, (unsigned)dropped);
		}
#endif
#endif
		return;
	}
	position_fix_t f;
	uint32_t err_m = 0, now_ms = hal_millis();
	uint8_t src = position_report(&f, &err_m, now_ms);
	dl_text(t, "pos.\1built=1\nhost_built=%u\nsrc=%s\n", CONFIG_POSITION_HOST, srcs[src < 4 ? src : 0]);
	if (src != POSITION_SRC_NONE) {
		// As a DMR report gives it: the ambiguity applied
		dl_text_deg(t, "pos.lat", f.lat);
		dl_text_deg(t, "pos.lon", f.lon);
		dl_text(t, "pos.\1err_m=%u\nage_s=%u\n", (unsigned)err_m, (unsigned)((now_ms - f.ms) / 1000u));
	}
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool debuglink_cmd_position(const uint8_t *req, uint16_t len, uint8_t *st)
{
	if (len < 1) {
		return false;
	}
#if CONFIG_POSITION_HOST
	if (req[0] == DL_APRS_OP_NMEA) {
		position_nmea((const char *)req + 1, (size_t)len - 1u, false, hal_millis());
		*st = DL_ST_OK;
		return true;
	}
#endif
	if (req[0] != DL_APRS_OP_SET || len != 6) {
		return false;
	}
	uint32_t val = get32(req + 2);
	position_cfg_t c;
	position_get_cfg(&c);
	*st = DL_ST_OK;
	switch (req[1]) {
	case DL_APRS_F_LAT: c.fix_lat = (int32_t)val; break;
	case DL_APRS_F_LON: c.fix_lon = (int32_t)val; break;
	case DL_APRS_F_DMR_GPS: c.dmr_gps = val != 0; break;
	case DL_APRS_F_YSF_GPS: c.ysf_gps = val != 0; break;
	case DL_APRS_F_POS_SRC:
		if (val >= POSITION_PREF_COUNT) {
			*st = DL_ST_BAD_ARG;
			return true;
		}
		c.pref = (uint8_t)val;
		break;
	case DL_APRS_F_AMBIGUITY:
		if (val > 4) {
			*st = DL_ST_BAD_ARG;
			return true;
		}
		c.ambiguity = (uint8_t)val;
		break;
	default:
		return false;	// an APRS field
	}
	position_set_cfg(&c, hal_millis());
	return true;
}

#else

void debuglink_view_position(uint8_t part, dl_text_t *t)
{
	if (part == 0) {
		dl_text(t, "pos.built=0\n");
	}
}

bool debuglink_cmd_position(const uint8_t *req, uint16_t len, uint8_t *st)
{
	(void)req;
	(void)len;
	(void)st;
	return false;
}

#endif

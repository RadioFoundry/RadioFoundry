// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 ChrisVDev
#include <stdio.h>
#include <string.h>
#include "debuglink/dl_frame.h"
#include "../../core/debuglink/debuglink_view.c"

static const band_t bands[] = {
	{ .lo_hz = 100000000, .hi_hz = 199999999 },
	{ .lo_hz = 200000000, .hi_hz = 299999999 },
	{ .lo_hz = 400000000, .hi_hz = 499999999 },
};
static const char *const names[] = { "Low", "Medium", "High", "Turbo" };
const board_t board = { .bands = bands, .band_count = 3,
	.power_names = names, .power_count = 4 };

void tx_limit_get(tx_limit_info_t *info, uint32_t *hz, uint8_t cap)
{
	(void)hz; (void)cap;
	*info = (tx_limit_info_t){ 0 };
}
uint16_t codeplug_zone_count(void) { return 255; }
uint32_t codeplug_channel_errors(void) { return UINT32_MAX; }
void radio_req_stats(uint32_t *handled, uint32_t *dropped) { *handled = *dropped = UINT32_MAX; }
uint32_t radio_view_serial(void) { return UINT32_MAX; }
bool radio_view_wakes(const radio_view_t *v) { return v->state != RS_IDLE; }
#if CONFIG_SATELLITE_TLE
bool radio_get_satellite_view(radio_satellite_view_t *v) { memset(v, 0, sizeof *v); return false; }
#endif

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void check_view(radio_view_t *v, const char *expected)
{
	char text[DL_REPLY_MAX];
	dl_text_t t;
	dl_text_init(&t, text, DL_REPLY_MAX - 6u - 16u);
	dl_text(&t, "section=core\n");
	core_section(v, &t);
	text[t.len] = '\0';
	CHECK(!t.full);
	CHECK(strstr(text, "serial=") != NULL);
	dl_text_init(&t, text, DL_REPLY_MAX - 6u - 16u);
	dl_text(&t, "section=channel\n");
	channel_section(v, &t);
	text[t.len] = '\0';
	CHECK(!t.full);
	CHECK(strstr(text, expected) != NULL);
}

int main(void)
{
	radio_view_t v = { 0 };
	v.ch.mode = RADIO_MODE_FM;
	v.ch.rx_hz = v.ch.tx_hz = 499999999;
	memset(v.zone_name, 'Z', sizeof v.zone_name - 1);
	memset(v.ch.name, 'C', sizeof v.ch.name - 1);
	v.zone_index = v.zone_pos = v.zone_size = UINT16_MAX;
	v.channel_number = UINT16_MAX;
	v.rssi_dbm = -127;
	v.noise = v.sql_close = UINT8_MAX;
	v.tx_elapsed_ms = v.last_rx_ms = v.last_tx_ms = UINT32_MAX;
	v.state = RS_IDLE;
	v.sql_diag_valid = true;
	v.squelch = 1;
	v.adaptive_squelch = 4;
	check_view(&v, "sql_open_below=64\n");
	v.adaptive_sql = RADIO_ADAPTIVE_SQL_WAITING;
	check_view(&v, "sql_open_below=64\n");
	check_view(&v, "sql_mode=waiting\n");
	v.adaptive_sql = RADIO_ADAPTIVE_SQL_LEARNING;
	check_view(&v, "sql_mode=learning\n");
	v.adaptive_sql = RADIO_ADAPTIVE_SQL_ACTIVE;
	v.adaptive_rssi_floor = -80;
	v.adaptive_noise_floor = 100;
	v.adaptive_bucket = 10;
	check_view(&v, "sql_open_below=adaptive\n");
	check_view(&v, "sql_mode=adaptive\n");
	char channel[DL_REPLY_MAX];
	dl_text_t t;
	dl_text_init(&t, channel, DL_REPLY_MAX - 6u - 16u);
	channel_section(&v, &t);
	channel[t.len] = '\0';
	CHECK(!t.full);
	CHECK(strstr(channel, "sql_floor_valid=1\nsql_floor_rssi=-80\nsql_floor_noise=100\nsql_bucket=10\n") != NULL);
	CHECK(strstr(channel, "sql_fixed_level=1\nsql_adaptive_level=4\n") != NULL);
	v.adaptive_squelch = 0;
	check_view(&v, "sql_floor_valid=0\n");
	v.adaptive_sql = 0;
	v.squelch = 9;
	check_view(&v, "sql_open_below=40\n");
	v.monitor = true;
	v.tone_ok = false;
	check_view(&v, "sql_open_below=40\n");
	v.squelch = 0;
	check_view(&v, "sql_open_below=always\n");
	v.state = RS_TX;
	check_view(&v, "sql_open_below=unavailable\n");
	v.state = RS_IDLE;
	v.ch.mode = RADIO_MODE_DMR;
	check_view(&v, "sql_open_below=unavailable\n");
	v.ch.mode = RADIO_MODE_FM;
	v.am = true;
	check_view(&v, "sql_open_below=unavailable\n");
	v.am = false;
	v.bcast = true;
	check_view(&v, "sql_open_below=unavailable\n");
	v.bcast = false;
	v.hotspot = true;
	check_view(&v, "sql_open_below=unavailable\n");
	v.hotspot = false;
	v.aprs_tx = true;
	check_view(&v, "sql_open_below=unavailable\n");
	v.aprs_tx = false;
	v.rx_sleeping = true;
	check_view(&v, "sql_open_below=unavailable\n");
	v.rx_sleeping = false;
	v.scan = 1;
	check_view(&v, "sql_open_below=unavailable\n");
	v.scan = 0;
	v.sql_diag_valid = false;
	check_view(&v, "sql_open_below=unavailable\n");
	printf("coreViewTest: %d failures\n", failures);
	return failures != 0;
}

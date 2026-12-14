// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The debug link's APRS sections (core/debuglink/debuglink_aprs.c, debuglink_position.c): aprs as cmd_get_view builds
// it (the APRS keys, aprs.tx_power, the position keys) and aprs_rx each fit one GET_VIEW reply with every field at its
// widest, so no key is cut off by truncated=1 (docs/spec/debuglink.md 3.7). A radio with GPS and APRS receive, a fixed
// position, a beacon sent and a message received used to lose the pos.* keys.
#include <stdio.h>
#include <string.h>
#include "debuglink/debuglink.h"
#include "debuglink/dl_frame.h"
#include "aprs/aprs.h"
#include "position/position.h"
#include "board.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void counts(uint32_t *good, uint32_t *bad, uint32_t *bytes)
{
	*good = *bad = *bytes = 0xFFFFFFFFu;
}
static uint32_t baud(void) { return 0xFFFFFFFFu; }
static void afsk_stats(uint32_t *blocks, uint32_t *lost) { *blocks = *lost = 0xFFFFFFFFu; }
static const hal_gps_t gps = { .counts = counts, .baud = baud };
static const hal_afsk_t afsk = { .rx_stats = afsk_stats };
const board_t board = { .caps = CAP_GPS, .gps = &gps, .afsk = &afsk };

static void fill(char *s, size_t size)
{
	memset(s, 'W', size - 1u);
	s[size - 1u] = '\0';
}

// The APRS and position services at their widest
uint32_t hal_millis(void) { return 0xFFFFFFFFu; }
void aprs_get_view(aprs_view_t *v)
{
	memset(v, 0xFF, sizeof *v);
	fill(v->call, sizeof v->call);
	fill(v->last_info, sizeof v->last_info);
	v->block = 3;		// the longest names: "not_amateur", "fixed", "distance", "aborted"
	v->pos_src = 3;
	v->last_why = 4;
	v->rf_fail = 2;
	v->pos_valid = v->rf_active = v->msg_pending = v->msg_acked = true;
	v->lat = v->lon = -1799999999;
	v->next_s = 0xFFFEu;
#if CONFIG_APRS_RX
	fill(v->last_msg_from, sizeof v->last_msg_from);
#endif
}
void aprs_get_cfg(aprs_cfg_t *c) { memset(c, 0, sizeof *c); }
void aprs_set_cfg(const aprs_cfg_t *c, uint32_t now_ms) { (void)c; (void)now_ms; }
#if CONFIG_APRS_RX
void aprs_rx_stats(aprs_rx_stats_t *out)
{
	memset(out, 0xFF, sizeof *out);
}
bool aprs_msg_peek(uint8_t i, aprs_msg_t *out)
{
	(void)i;
	memset(out, 0, sizeof *out);
	fill(out->from, sizeof out->from);
	fill(out->text, sizeof out->text);
	return true;
}
bool aprs_rx_listening(void) { return true; }
#endif
#if CONFIG_APRS
const char *aprs_path_text(uint8_t path) { (void)path; return ""; }
bool aprs_send_now(void) { return false; }
bool aprs_send_status(const char *text) { (void)text; return false; }
bool aprs_send_message(const char *to, const char *text) { (void)to; (void)text; return false; }
void aprs_set_test_call(const char *call) { (void)call; }
#endif
void position_get_cfg(position_cfg_t *c) { memset(c, 0, sizeof *c); }
void position_set_cfg(const position_cfg_t *c, uint32_t now_ms) { (void)c; (void)now_ms; }
void position_nmea(const char *s, size_t n, bool g, uint32_t now_ms) { (void)s; (void)n; (void)g; (void)now_ms; }
uint8_t position_report(position_fix_t *out, uint32_t *err_m, uint32_t now_ms)
{
	(void)now_ms;
	memset(out, 0, sizeof *out);
	out->lat = out->lon = -1799999999;
	*err_m = 0xFFFFFFFFu;
	return POSITION_SRC_FIXED;
}
bool position_gps(position_gps_t *out, uint32_t now_ms)
{
	(void)now_ms;
	memset(out, 0, sizeof *out);
	out->fix = true;
	out->sats = 0xFF;
	return true;
}

// The room cmd_get_view gives a section: after status, uptime and next, less the truncation mark's
static void start(dl_text_t *t, char *buf)
{
	dl_text_init(t, buf, DL_REPLY_MAX - 6u - 16u);
}

static size_t end(dl_text_t *t, char *buf, bool *full)
{
	*full = t->full;
	buf[t->len] = '\0';
	return t->len;
}

int main(void)
{
	static char text[DL_REPLY_MAX];
	dl_text_t t;
	bool full;
	size_t n;

	// aprs as debuglink_view_section builds it
	start(&t, text);
	debuglink_view_aprs(0, &t);
	dl_text(&t, "aprs.tx_power=%u\n", 255u);
	debuglink_view_position(0, &t);
	n = end(&t, text, &full);
	printf("aprs: %u bytes of %u\n", (unsigned)n, (unsigned)(DL_REPLY_MAX - 6u - 16u));
	CHECK(!full);
	CHECK(strstr(text, "aprs.last_info=") != NULL);
	CHECK(strstr(text, "pos.gps_sats=") != NULL);
	CHECK(strstr(text, "aprs.msg_text=") == NULL);	// in aprs_rx since view version 8

	start(&t, text);
	debuglink_view_aprs(2, &t);
	n = end(&t, text, &full);
	printf("aprs_rx: %u bytes\n", (unsigned)n);
	CHECK(!full);
	CHECK(strstr(text, "aprs.rx_built=") != NULL);
#if CONFIG_APRS_RX
	CHECK(strstr(text, "aprs.msg_text=") != NULL);
#endif

	if (failures != 0) {
		printf("aprsViewTest: %d failures\n", failures);
		return 1;
	}
	printf("aprsViewTest: all passed\n");
	return 0;
}

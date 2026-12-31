// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01 mic's own firmware (boards/bt01), its logic against a model of its flash and of the radio's side of the link
// (drivers/accessory/bt01.h, the code a radio runs): the two sync over the cable, PTT and a channel step arrive, noise
// and a garbled frame are passed over, the volume reaches our radio firmware, a silent radio is given up on (with PTT
// held: sent again) and found again, the Bluetooth module stays off while the cable has the radio, a menu's text of
// more parts than the mic keeps; the settings records (saved, kept across a start, an earlier build's place, a later
// build's records, a damaged one passed over, a full sector); the menu cache (a screen comes back, only a change is
// written again, a write cut short is not read, a clear); the battery curve
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "hw.h"
#include "flash_bt01.h"
#include "lcd.h"
#include "settings.h"
#include "mcache.h"
#include "batt.h"
#include "link.h"
#include "console.h"
#include "dlink.h"
#include "menu.h"
#include "keyfn.h"
#include "accessory/bt01_rf.h"
#include "nr.h"
#include "ui.h"
#include "accessory/bt01.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// ---- the hardware layer ----
static uint32_t now_ms = 1000;
uint32_t hal_millis(void) { return now_ms; }
void hal_delay_ms(uint32_t ms) { now_ms += ms; }
void hal_delay_us(uint32_t us) { (void)us; }
void delay_ms(uint32_t ms) { now_ms += ms; }
void wdg_kick(void) {}
static bool module_on;
void bt_power(bool on) { module_on = on; }
static uint16_t adc_value;
uint16_t adc_read(unsigned ch) { (void)ch; return adc_value; }

// The flash: an erase sets a sector to ones, a program only clears bits, as the chip's
static uint8_t flash[SETTINGS_END - MCACHE_BASE] __attribute__((aligned(4)));
static uint32_t programs, erases;
static uint32_t fail_after = 0xFFFFFFFFu;	// the power gone after so many programs
const void *flash2_at(uint32_t a) { return flash + (a - MCACHE_BASE); }
void flash2_init(void) {}
bool flash2_erase_busy(void) { return false; }
void flash2_settle(void) {}
bool flash2_erase(uint32_t a)
{
	CHECK(a >= MCACHE_BASE && a < SETTINGS_END && a % FLASH_SECTOR == 0u);
	memset(flash + (a - MCACHE_BASE), 0xFF, FLASH_SECTOR);
	erases++;
	return true;
}
void flash2_erase_start(uint32_t a) { (void)flash2_erase(a); }
bool flash2_program(uint32_t a, const uint32_t *w, unsigned n)
{
	CHECK(a >= MCACHE_BASE && a + 4u * n <= SETTINGS_END && a % 4u == 0u);
	if (programs >= fail_after) {
		return true;	// lost with the power: the test starts the mic again
	}
	programs++;
	for (unsigned i = 0; i < 4u * n; i++) {
		flash[a - MCACHE_BASE + i] &= ((const uint8_t *)w)[i];
	}
	return memcmp(flash + (a - MCACHE_BASE), w, 4u * n) == 0;
}

// ---- the mic's other files, silent here ----
void con_log(const char *fmt, ...) { (void)fmt; }
void con_trace(unsigned kind, const char *fmt, ...) { (void)kind; (void)fmt; }
void con_hex(unsigned kind, const char *what, const uint8_t *p, unsigned n) { (void)kind; (void)what; (void)p; (void)n; }
void lcd_theme(unsigned t) { (void)t; }
bool menu_active(void) { return false; }
bool menu_draw(bool all) { (void)all; return false; }
void ui_refresh(void) { }
void nr_levels(uint8_t tx, uint8_t rx) { (void)tx; (void)rx; }
void ui_talk(bool permit) { (void)permit; }
void ui_radio_note(const char *text) { (void)text; }
void dl_bt_rx(uint8_t c) { (void)c; }

// ---- the radio: its driver, behind the cable ----
static bt01_t radio;
static bt01_cable_t radio_rx;
static hal_bt_mic_view_t view;
static bt01_zone_t zone = { .index = BT01_NO_ZONE };
static bool radio_on = true;
static uint8_t to_mic[8192];
static unsigned mic_head, mic_tail;

static void mic_byte(uint8_t c)
{
	to_mic[mic_head++ % sizeof(to_mic)] = c;
}

static void to_mic_frame(const uint8_t *p, uint16_t n)
{
	char h[BT01_HEAD];
	uint8_t k = bt01_cable_head(h, n);
	for (uint8_t i = 0; i < k; i++) {
		mic_byte((uint8_t)h[i]);
	}
	for (uint16_t i = 0; i < n; i++) {
		mic_byte(p[i]);
	}
	mic_byte('\r');
	mic_byte('\n');
}

static int cable_volume = -1;	// the last BT01_RF_VOL frame's
void uart_put(int port, const void *b, unsigned n)
{
	const uint8_t *v = b;
	for (unsigned i = 0; port == PORT_CABLE && i + 23u <= n; i++) {
		if (v[i] == BT01_RF_VOL && v[i + 22] == (uint8_t)(v[i] + v[i + 1] + v[i + 2])) {
			cable_volume = v[i + 1];
		}
	}
	if (port != PORT_CABLE || !radio_on) {
		return;
	}
	for (unsigned i = 0; i < n; i++) {
		if (bt01_cable_byte(&radio_rx, ((const uint8_t *)b)[i])) {
			bt01_cable_take(&radio_rx, &radio);
		}
	}
}

int uart_get(int port)
{
	return port != PORT_CABLE || mic_tail == mic_head ? -1 : to_mic[mic_tail++ % sizeof(to_mic)];
}

static void run(uint32_t ms)
{
	uint8_t out[BT01_OUT];
	for (uint32_t end = now_ms + ms; now_ms != end; now_ms++) {
		link_poll();
		if (radio_on) {
			(void)bt01_tick(&radio, now_ms);
			uint8_t z = bt01_ask_zone(&radio, &view, &zone);
			if (z != BT01_NO_ZONE) {
				memset(&zone, 0, sizeof(zone));
				zone.index = z;		// no name, no channels: no such zone
			}
			uint16_t n = bt01_next(&radio, &view, "BT Soft Ver:1.0", &zone, now_ms, out);
			if (n != 0u) {
				to_mic_frame(out, n);
			}
		}
	}
}

static void test_link(void)
{
	view.mode = RADIO_MODE_FM;
	strcpy(view.name, "Dispatch");
	strcpy(view.zone_name, "Metro");
	view.rx_10hz = view.tx_10hz = 46085000;
	view.pos = 1;
	view.zones = 3;
	view.zone_size = 5;
	view.zone = 1;
	bt01_init(&radio);
	S.bt_off = 1;			// the cable only
	link_init();
	run(6000);
	CHECK(L.state == L_RUN && L.port == PORT_CABLE && link_up());
	CHECK(radio.linked && radio.checked);
	CHECK(!L.rf && L.sync_done == L.sync_total);	// a driver without RadioFoundry's own frames
	CHECK(L.ch[link_main_band()].valid && L.ch[link_main_band()].freq10 == 46085000u);
	CHECK(strncmp(L.ch[link_main_band()].name, "Dispatch", 8) == 0);

	link_ptt(true);
	run(1000);
	CHECK(L.ptt && radio.ptt);
	link_ptt(false);
	run(1000);
	CHECK(!L.ptt && !radio.ptt);

	radio.acts = 0;
	link_channel_step(true);
	run(500);
	CHECK(radio.acts != 0u);

	// Noise, half a header and a frame with a wrong sum: passed over, and the next good frame still read
	uint32_t frames = L.rx_frames;
	static const char noise[] = "\x00\xFF+ADATA:00,\r\nxx\r\n+ADATA:00,005\r\n\x03\x61\x00\x00\x65\r\n";
	for (unsigned i = 0; i < sizeof(noise) - 1u; i++) {
		mic_byte((uint8_t)noise[i]);
	}
	run(3);
	CHECK(L.rx_frames == frames);
	run(3000);
	CHECK(L.state == L_RUN && L.rx_frames > frames);

	// The volume and the mute go to our radio firmware over the cable too, and only to it
	S.volume = 7;
	link_levels();
	run(1000);
	CHECK(cable_volume == -1);
	L.rf = true;
	link_levels();
	run(1000);
	CHECK(cable_volume == 7);
	link_mute(true);
	run(1000);
	CHECK(cable_volume == 0);
	link_mute(false);
	L.rf = false;

	link_ptt(true);
	run(1000);
	CHECK(radio.ptt);
	radio_on = false;		// the cable pulled, PTT held
	run(4000);
	CHECK(!link_up() && !L.ptt);
	radio_on = true;
	bt01_init(&radio);
	run(6000);
	CHECK(link_up() && L.port == PORT_CABLE && !radio.ptt);
	link_ptt(true);			// the main loop, PTT still held
	run(1000);
	CHECK(L.ptt && radio.ptt);
	link_ptt(false);
	run(1000);
	CHECK(!radio.ptt);

	// Bluetooth, off in the settings when the cable answered: turned on it waits, and starts once the cable is pulled
	S.bt_off = 0;
	link_bt_power();
	run(2000);
	CHECK(link_up() && L.port == PORT_CABLE && !module_on);
	radio_on = false;
	run(4000);
	CHECK(!link_up() && module_on);
	radio_on = true;
	bt01_init(&radio);
	run(6000);
	CHECK(link_up() && L.port == PORT_CABLE && !module_on);
	S.bt_off = 1;
	link_bt_power();
	radio_on = false;
	run(4000);
	CHECK(!link_up() && !module_on);	// off in the settings: the cable gone doesn't start it
	radio_on = true;
	bt01_init(&radio);
	run(6000);
	CHECK(link_up() && !module_on);
}

// A menu's head that counts more text parts than the mic keeps: its text is whole with those it keeps, not before
static void test_menu_text(void)
{
	static const uint8_t counts[] = {PG_PARTS, PG_PARTS + 1u, 32, 255};
	for (unsigned c = 0; c < sizeof(counts); c++) {
		uint8_t f[BT01_RF_INFO_LEN];
		bool whole = true;
		link_page_open(BT01_RF_P_MENU);
		bt01_rf_prow_t r = { .page = BT01_RF_P_MENU, .kind = BT01_RF_PK_HEAD, .part = counts[c], .label = "About" };
		(void)bt01_rf_prow_frame(&r, f);
		to_mic_frame(f, sizeof(f));
		run(10);
		CHECK(strcmp(link_menu_title(), "About") == 0);
		(void)link_page_body(&whole);
		CHECK(!whole);
		for (uint8_t k = 0; k < PG_PARTS; k++) {
			bt01_rf_prow_t t = { .page = BT01_RF_P_MENU, .kind = BT01_RF_PK_TEXT, .part = k, .count = counts[c],
					     .label = "text" };
			(void)bt01_rf_prow_frame(&t, f);
			to_mic_frame(f, sizeof(f));
			run(10);
			(void)link_page_body(&whole);
			CHECK(whole == (k + 1u == PG_PARTS));
		}
	}
}

// ---- settings ----
static void fresh(void)			// the mic starts: its settings from the flash over the defaults
{
	static const settings_t none;
	S = none;
	settings_reset();
	now_ms += 1;
	settings_t d = S;
	settings_flush();		// what the reset put down, undone below by the caller's flash
	S = d;
}

static void blank(void)
{
	memset(flash, 0xFF, sizeof(flash));
	fail_after = 0xFFFFFFFFu;
}

static void restart(void)		// S as a start leaves it, the flash as it is
{
	static uint8_t keep[sizeof(flash)];
	memcpy(keep, flash, sizeof(flash));
	fresh();
	memcpy(flash, keep, sizeof(flash));
	settings_load();
}

static uint8_t *place(uint32_t a)
{
	return flash + (a - MCACHE_BASE);
}

static void test_settings(void)
{
	blank();
	restart();
	const uint8_t volume = S.volume;	// the default
	S.volume = (uint8_t)(volume - 1u);
	settings_changed();
	settings_poll();
	CHECK(flash[SETTINGS_BASE - MCACHE_BASE] == 0xFFu);	// not before its 2 s
	now_ms += 2001;
	settings_poll();
	CHECK(flash[SETTINGS_BASE - MCACHE_BASE] != 0xFFu);
	restart();
	CHECK(S.volume == volume - 1u);

	// The newest record damaged: the one before it counts
	S.volume = 1;
	settings_changed();
	settings_flush();
	place(SETTINGS_BASE)[32 + 4 + offsetof(settings_t, volume)] ^= 2u;	// still a volume
	restart();
	CHECK(S.volume == volume - 1u);

	// A later build's record after ours, then this build again: what it saves is read at the next start
	blank();
	S.volume = 5;
	settings_changed();
	settings_flush();
	memcpy(place(SETTINGS_BASE) + 32, place(SETTINGS_BASE), 32);
	place(SETTINGS_BASE)[32 + 2] = 5;
	restart();
	CHECK(S.volume == 5);
	S.volume = 6;
	settings_changed();
	settings_flush();
	restart();
	CHECK(S.volume == 6);

	// Beta 3's number for the Talkaround key
	S.pf[4] = 24;
	settings_changed();
	settings_flush();
	restart();
	CHECK(S.pf[4] == FN_R_SPLIT && FN_R_SPLIT < FN_N);
	S.pf[4] = FN_DEFAULT;

	// An earlier build's records, in the sector's second half under what was the menu cache: read there, added to there
	uint8_t recs[64];
	blank();
	S.volume = 3;
	settings_changed();
	settings_flush();
	memcpy(recs, place(SETTINGS_BASE), 32);
	blank();
	memset(place(SETTINGS_BASE), 0x43, 64);
	memcpy(place(0x080FF800u), recs, 32);
	restart();
	CHECK(S.volume == 3);
	uint32_t was = erases;
	S.volume = 4;
	settings_changed();
	settings_flush();
	CHECK(erases == was);
	restart();
	CHECK(S.volume == 4);
	// Full there: the whole sector erased once, and the records start at its beginning
	for (unsigned i = 0; i < 70u; i++) {
		S.volume = (uint8_t)(1u + i % 9u);
		settings_changed();
		settings_flush();
	}
	CHECK(erases == was + 1u);
	restart();
	CHECK(S.volume == 1u + 69u % 9u);
	// ... which holds 128
	for (unsigned i = 0; i < 128u; i++) {
		S.volume = (uint8_t)(1u + i % 9u);
		settings_changed();
		settings_flush();
	}
	CHECK(erases == was + 2u);
	restart();
	CHECK(S.volume == 1u + 127u % 9u);
}

// ---- the menu cache ----
static mc_row_t rows[3];
static void row(unsigned i, mc_row_t *o)
{
	*o = rows[i];
}

static mc_rec_t head(uint8_t scr, uint16_t arg)
{
	mc_rec_t r;
	memset(&r, 0, sizeof(r));
	r.scr = scr;
	r.arg = arg;
	r.count = 3;
	r.n = 3;
	r.tlen = 5;
	strcpy(r.title, "Zones");
	return r;
}

static void test_cache(void)
{
	blank();
	memset(rows, 0, sizeof(rows));
	for (unsigned i = 0; i < 3u; i++) {
		sprintf(rows[i].label, "Row %u", i);
	}
	mc_init();
	mc_clear();			// from the test's own start: nothing known
	while (mc_clearing()) {
		mc_poll();
	}
	mc_radio(0x1234u, 7u);
	CHECK(mc_get(0xFF, 0) == NULL && mc_used() == 0u);
	mc_rec_t r = head(0xFF, 0);
	mc_put(&r, "Hello", row);
	const mc_rec_t *g = mc_get(0xFF, 0);
	CHECK(g != NULL && g->n == 3u && memcmp(mc_text(g), "Hello", 5) == 0 && strcmp(mc_row(g, 2)->label, "Row 2") == 0);
	uint32_t used = mc_used();
	strcpy(rows[1].value, "12s ago");	// a value alone isn't written again
	r = head(0xFF, 0);
	mc_put(&r, "Hello", row);
	CHECK(mc_used() == used);
	strcpy(rows[1].label, "New");
	r = head(0xFF, 0);
	mc_put(&r, "Hello", row);
	CHECK(mc_used() == 2u * used && strcmp(mc_row(mc_get(0xFF, 0), 1)->label, "New") == 0);
	CHECK(mc_get(0xFF, 1) == NULL);
	mc_radio(0x9999u, 7u);
	CHECK(mc_get(0xFF, 0) == NULL);		// another radio's

	// The next start knows the radio by its main menu, and a record the power cut short isn't read
	mc_radio(0x1234u, 7u);
	fail_after = programs + 3u;
	r = head(5, 0);
	mc_put(&r, "Hello", row);
	fail_after = 0xFFFFFFFFu;
	mc_radio(0, 0);
	mc_init();
	CHECK(mc_same(0x1234u, 7u) && mc_get(0xFF, 0) != NULL && mc_get(5, 0) == NULL);

	// Filled up: cleared by itself, then used again
	for (unsigned i = 0; i < 2000u && !mc_clearing(); i++) {
		r = head(6, (uint16_t)i);
		mc_put(&r, "Hello", row);
	}
	CHECK(mc_clearing() && mc_get(0xFF, 0) == NULL);
	while (mc_clearing()) {
		mc_poll();
	}
	CHECK(mc_used() == 0u);
	r = head(6, 1);
	mc_put(&r, "Hello", row);
	CHECK(mc_get(6, 1) != NULL);
}

static void test_battery(void)
{
	CHECK(batt_curve(0) == 0 && batt_curve(2065) == 0 && batt_curve(2250) == 51 && batt_curve(4095) == 100);
	for (uint16_t r = 2000; r < 2700; r++) {
		CHECK(batt_curve((uint16_t)(r + 1u)) >= batt_curve(r));
	}
	CHECK(!batt_known());
	adc_value = 2570;
	batt_poll();
	CHECK(batt_known() && batt_pct() == 100 && batt_cv() == 414 && !batt_low());
	adc_value = 2090;
	for (unsigned i = 0; i < 2000u; i++) {
		now_ms += 500;
		batt_poll();
	}
	CHECK(batt_low() && batt_pct() <= 10);
}

int main(void)
{
	test_link();
	test_menu_text();
	test_settings();
	test_cache();
	test_battery();
	printf(failures ? "bt01MicTest: %d FAILED\n" : "bt01MicTest PASSED\n", failures);
	return failures != 0;
}

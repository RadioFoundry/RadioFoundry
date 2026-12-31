// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the link to the radio (docs/spec/bluetooth.md), on the
// Bluetooth module (USART2, the module's serial tunnel) or the microphone cable (USART1), whichever answers first
#ifndef LINK_H
#define LINK_H

#include <stdint.h>
#include "accessory/bt01_rf.h"
#include <stdbool.h>

enum { L_MODULE, L_HELLO, L_SYNC, L_RUN };

typedef struct {
	bool valid;
	char name[17];
	uint32_t freq10;	// receive frequency, 10 Hz units
	uint8_t flags;		// record byte 8: bit 0 digital, bits 2-3 power, bit 4 wide
	uint16_t number;	// 0-based channel number (long form), 0xFFFF unknown
	uint8_t pos;		// position in its zone (long form)
} chan_t;

typedef struct {
	uint8_t state;		// L_...
	bool moving;		// from Bluetooth to the cable, syncing there: the link counts as up (link_up)
	int port;		// PORT_BT or PORT_CABLE once the radio answered, else -1
	bool module;		// the BT module answered at start
	char module_ver[24];
	uint8_t sync_done, sync_total;
	char radio_ver[16];	// block 02: our radio sends its build ("573a8c47", "-dirty" after it)
	uint8_t rec05[96];
	bool have05;
	uint8_t zones[64];	// item 11: zones there are (0-31), hidden (32-63)
	char zname[2][33];
	uint8_t zidx[2];
	chan_t ch[2];
	uint8_t status[16];	// the radio's 5A
	uint8_t hour, minute;
	bool have_clock;
	bool audio;		// 5B: the radio plays audio to the mic
	bool radio_tx;		// 5E: the radio transmits (our call)
	char call[24];		// the last call shown (58)
	bool ptt;		// our PTT is down (sent)
	uint32_t gen;		// bumped at every change the screen shows
	uint32_t rx_frames, tx_frames;
	char gps[92];		// item 52, the radio's GPS page (docs/spec/bluetooth.md), as it came
	uint32_t gps_ms;	// when it came (0 never)
	bool rf;		// the radio runs RadioFoundry and sends its state frames (bt01_rf.h)
	uint32_t rf_ms;		// when the last one came (0 never)
	bt01_rf_info_t rfi;
	uint8_t side[6];	// item 09: the side keys P1-P3 short press, then long press, as the radio numbers them
} link_t;

extern link_t L;
extern bool link_bt_conn;	// the module reported a Bluetooth link (+CONN), until +DISC

void link_init(void);
bool link_up(void);	// the radio is there: running, or moving between the ports
bool link_rf(void);
void link_go(uint8_t kind, uint32_t value);	// a keypad entry (bt01_rf.h 72): 0 zone position, 1 VFO Hz
// The radio's settings, a copy on the mic (bt01_rf.h 77 / 78): asked for when the radio answers the hello, and kept
// current by the radio as they change there
void link_set_sync(void);		// the whole copy again
uint32_t link_set_sync_ms(void);	// when it was last asked for
uint8_t link_set_groups(void);		// the radio's Settings groups, 0 until a head came
const bt01_rf_set_t *link_set_head(uint8_t g);	// group g: its name, its rows (count), NULL until it came
const bt01_rf_set_t *link_set_row(uint8_t g, uint8_t i, uint32_t *ms);	// row i, when it came; NULL until it did
void link_set_put(const bt01_rf_set_t *r, uint8_t op, int32_t v);	// a change: BT01_RF_S_PUT / _STEP
uint32_t link_set_gen(void);		// counts each setting that came (a redraw)
// The radio's pages (bt01_rf.h 79 / 7A): Recent, Messages, Net. A page's rows come as asked, PG_MAX at most kept
#define PG_MAX		40u
#define PG_PARTS	8u	// a text's parts kept (a message's, a menu's text above its rows)
#define PG_TEXT		(PG_PARTS * BT01_RF_PAGE_TEXT)
typedef struct {
	char label[BT01_RF_PROW_LABEL + 1u];
	char value[BT01_RF_PROW_VALUE + 1u];
	uint8_t flags;
	uint8_t go_kind, go_scr;	// where OK on it went last time (the store's): BT01_RF_GO_OPEN opens that at once
	uint16_t go_arg;
	bool have;
	bool fresh;		// from the radio since the screen opened (else the store's copy: asked for again)
} pg_row_t;
void link_page_open(uint8_t page);		// the page's rows from the first (the copy dropped)
void link_page_more(uint16_t from);		// its rows from `from` (scrolled down past what came)
void link_page_text(uint16_t index);		// message index's text (link_page_body)
void link_page_talk(uint16_t index);		// PTT talks to row index's station
uint8_t link_page(void);			// the page asked for (0 none)
int link_page_count(void);			// its rows (-1 not known yet)
const pg_row_t *link_page_row(uint16_t i);	// NULL until it came
const char *link_page_body(bool *whole);	// the message text as it came, *whole when every part did
uint32_t link_page_gen(void);			// counts each row that came (a redraw)
uint32_t link_page_changes(void);		// counts each row that came changed (the page is live: menu.c's idle)
// The radio's own menus (page MENU): a screen by its number and arg (BT01_RF_SCR_MENU: the main menu); its head
// (title, number, arg) comes first, then the text above its rows, then the rows as for a page
void link_menu_node(uint8_t scr, uint16_t arg);
void link_menu_pick(uint16_t index);		// OK on row index, as on the radio: link_menu_go says where it went
const char *link_menu_title(void);		// "" until the head came
bool link_menu_head(uint8_t *scr, uint16_t *arg, uint8_t *flags);	// false until it came
bool link_menu_live(uint8_t scr, uint16_t arg);	// that screen's head came from the radio (not only the store's copy)
// A PICK's answer, once per answer (false: none new): kind BT01_RF_GO_*, the screen opened, the name (RADIO)
// wrong: the screen opened ahead (the row's OK went there last time) was not where it went: it is to be left first
bool link_menu_go(uint8_t *kind, uint8_t *scr, uint16_t *arg, const char **name, bool *wrong);
void link_radio_fn(uint8_t keyfn, bool long_press);	// a radio key function (bt01_rf.h 71)	// a state frame from our own radio firmware in the last 6 s (L.rfi)
void link_poll(void);
void link_ptt(bool down);
// Turning off together (the radio's Settings > Connections > Bluetooth > Mic powers radio, 63 01): tell
// a RadioFoundry radio the mic is turning off (it follows if the user asked it to). link_radio_off: the radio said
// it is turning off, so the mic turns off too (main.c)
void link_power_off(void);
extern volatile bool link_radio_off;
void link_channel_step(bool up);
void link_zone_step(bool up);
void link_at_raw(const char *line);
void link_bt_power(void);	// S.bt_off changed: the Bluetooth module off (its link dropped) or on again
// The menus (menu.c)
void link_band_set(uint8_t b);		// 08 19 b: the radio's main band
void link_zone_goto(uint8_t z);		// one zone key at a time (08 39) until the radio is on zone z
bool link_zone_going(void);
void link_gps_ask(void);		// 04 52: the GPS page
void link_levels(void);			// the module's MICGAIN / SPKGAIN and the chip's level, from the radio or the mic's own
uint8_t link_volume(void);		// the speaker level in use, 0-10: the main band's in a dual watch
void link_volume_set(uint8_t v);
uint8_t link_volume_band(void);		// the band the volume is for in a dual watch (0 A, 1 B); 0xFF one volume	// sets it (S.volume or, band B the main band in a dual watch, S.volume_b)
uint8_t link_mic_gain(void);		// the mic level in use, 0-16
uint8_t link_nr_tx(void);		// the chip's transmit level in use, 0-15
uint8_t link_main_band(void);
bool link_vfo(uint8_t band);
const char *link_zone_name(uint8_t z);	// a zone's name from our own radio firmware, or NULL
void link_zone_names_fetch(void);	// ask it for the names the mic doesn't have (the Zone list opened)	// the band is in its VFO (record 05)
void link_mute(bool on);		// the mic speaker silent (SPKGAIN=0), the volume kept	// the console's "at": a line to the BT module as given

#endif

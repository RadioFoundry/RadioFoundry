// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the link to the radio (docs/spec/bt01-mic.md), on the
// Bluetooth module (USART2, the module's serial tunnel) or the microphone cable (USART1), whichever answers first
#ifndef LINK_H
#define LINK_H

#include <stdint.h>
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
	int port;		// PORT_BT or PORT_CABLE once the radio answered, else -1
	bool module;		// the BT module answered at start
	char module_ver[24];
	uint8_t sync_done, sync_total;
	char radio_ver[8];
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
} link_t;

extern link_t L;
extern bool link_bt_conn;	// the module reported a Bluetooth link (+CONN), until +DISC

void link_init(void);
void link_poll(void);
void link_ptt(bool down);
void link_channel_step(bool up);
void link_zone_step(bool up);
void link_at_raw(const char *line);	// the console's "at": a line to the BT module as given

#endif

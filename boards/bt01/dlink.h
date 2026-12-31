// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the debug link (docs/spec/debuglink.md) on the mic's USB serial port, beside the text
// console: frames start with A5 5A, which typing never sends. The commands that mean something on a mic answer as a
// radio's do, so tools/rfoundry_debug.py and the flashing tools work with it: ping, version, diag, view, log,
// screenshot, key, ptt, chip, peek, reboot, crash, watchdog, support, bt, and the flash stub's entry (updates)
#ifndef DLINK_H
#define DLINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

size_t dl_feed(const uint8_t *b, size_t n);	// received bytes: how many of the first the debug link took (a frame's)
void dl_poll(void);		// main loop: frame time-out, delayed actions (reboot, tests), injected key and PTT timers
uint8_t dl_key_take(void);	// an injected key press (keys.h code), or 0
bool dl_ptt(void);		// an injected PTT is held
bool dl_ui_held(void);		// a screenshot is being read: the screen isn't redrawn
bool dl_wdg_starved(void);	// a watchdog test: the feeds stop
void dl_bt_rx(uint8_t c);	// a byte from the BT module (recorded after a BT SEND)

// From console.c
extern uint32_t log_total;
char con_log_byte(uint32_t at);
uint8_t con_get_trace(void);

#endif

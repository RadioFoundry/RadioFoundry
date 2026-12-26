// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: RadioFoundry's debug link (RadioFoundry-d578 docs/spec/debuglink.md) on the
// mic's USB serial port, beside the text console: frames start with A5 5A, which typing never sends. The commands
// that mean something on a mic answer as the radio's do, so tools/rfoundry_debug.py --port COMx works against it
// (ping, version, diag, view, log, screenshot, key, ptt, chip, peek, dump, reboot, crash, watchdog, support, bt);
// bt01_debug.py adds the mic's own (trace). Read-only for memory: nothing here writes flash or the option bytes
#ifndef DLINK_H
#define DLINK_H

#include <stdbool.h>
#include <stdint.h>

bool dl_feed(uint8_t c);	// a received byte: true if the debug link took it (a frame)
void dl_poll(void);		// main loop: frame time-out, delayed actions (reboot, tests), injected key and PTT timers
uint8_t dl_key_take(void);	// an injected key press (keys.h code), or 0
bool dl_ptt(void);		// an injected PTT is held
bool dl_ui_held(void);		// a screenshot is being read: the screen isn't redrawn
bool dl_wdg_starved(void);	// a watchdog test: the feeds stop
void dl_bt_rx(uint8_t c);	// a byte from the BT module (recorded after a BT SEND)

// From console.c
extern uint32_t log_total;
extern uint32_t con_rst_flags, con_boot_no;
char con_log_byte(uint32_t at);
void con_out_bin(const uint8_t *b, unsigned n);
void con_text_off(void);
void con_set_trace(uint8_t t);
uint8_t con_get_trace(void);
void con_reset_cause(char *b, unsigned n);

#endif

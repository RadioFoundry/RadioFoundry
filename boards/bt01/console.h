// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the debug console on the mic's USB serial port, beside the debug link (dlink.h). A
// boot log kept in RAM, the reset cause, the last crash, a switchable live trace (Bluetooth module AT lines, radio link
// frames, keys, PTT) and text commands; "help" lists them. Any serial terminal works, at any speed
#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdbool.h>
#include <stdint.h>

enum { TR_AT = 1, TR_LINK = 2, TR_KEYS = 4 };

// The steps of the start-up and of the link, for the log
enum { ST_LCD, ST_UI, ST_LINK, ST_USB, ST_LOOP, ST_MODULE, ST_RADIO, ST_RUN, ST_OFF, ST_N };

const char *con_version(void);		// the release, or the commit of any other build
const char *con_built(void);		// the commit's date
void con_init(void);			// the log starts: the version, the reset cause, a crash kept
// fmt: what to add to the step's name, or NULL
void con_stage(unsigned st, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define CON_LOG_RING	4096u	// the boot log ring (console.c): a drive's link and audio events, read on the BT01 page
void con_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));	// kept in the boot log
void con_trace(unsigned kind, const char *fmt, ...) __attribute__((format(printf, 2, 3)));	// live only
void con_hex(unsigned kind, const char *what, const uint8_t *p, unsigned n);
bool con_tracing(unsigned kind);
void con_poll(void);			// main loop: commands, output, link changes

void power_off(bool radio);		// main.c; radio: the radio turned off, so the mic follows

#endif

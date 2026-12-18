// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the debug console on the mic's USB serial port (the same port as the bootloader
// dump, USB ID 1209:0001). A boot log kept in RAM, the reset cause, the last crash, a switchable live trace (Bluetooth
// module AT lines, radio link frames, keys, PTT) and text commands; "help" lists them. The PC side is bt01_console.py,
// or any serial terminal (PuTTY: Serial, the mic's COM port, any speed).
#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdbool.h>
#include <stdint.h>

#define BUILD_NO 85

enum { TR_AT = 1, TR_LINK = 2, TR_KEYS = 4 };

// Start-up stages, kept across a reset in a RAM block the C start-up doesn't clear: after a watchdog reset the next
// boot says how far the previous run got
enum {
	ST_RESET, ST_WDG, ST_CLOCK, ST_LATCH, ST_SYSTICK, ST_PINS, ST_LCD, ST_UI, ST_LINK, ST_USB, ST_LOOP,
	ST_MODULE, ST_RADIO, ST_RUN, ST_OFF, ST_N
};

// The block at 0x2000C000, just above the stack. magic says it was written by this firmware; a power-on leaves noise
typedef struct {
	uint32_t magic;
	uint32_t boots;
	uint32_t stage;
	uint32_t up_ms;		// uptime at the last main-loop pass
	uint32_t fmagic;	// FAULT_MAGIC: a crash record follows
	uint32_t pc, lr, psr, sp, exc, cfsr, hfsr, bfar, mmfar;
} noinit_t;
#define NOINIT_MAGIC	0xB701C0DEu
#define FAULT_MAGIC	0xFA017ED0u
extern noinit_t noinit;

void con_init(void);			// first thing in hw_init: reset cause, what the previous run left
void con_stage(unsigned st, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define CON_LOG_RING	4096u	// the boot log ring (console.c): a drive's link and audio events, read on the BT01 page
void con_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));	// kept in the boot log
void con_trace(unsigned kind, const char *fmt, ...) __attribute__((format(printf, 2, 3)));	// live only
void con_hex(unsigned kind, const char *what, const uint8_t *p, unsigned n);
bool con_tracing(unsigned kind);
void con_poll(void);			// main loop: commands, output, link changes

// From usbdump.c
void con_usb_rx(const uint8_t *d, unsigned n);	// USB interrupt: bytes the PC typed
unsigned con_usb_take(uint8_t *b, unsigned max);	// USB interrupt: the next bytes to send
bool con_usb_pending(void);
void con_usb_open(bool open);			// the PC opened (DTR on) or closed the port

void power_off(bool radio);		// main.c; radio: the radio turned off, so the mic follows

#endif

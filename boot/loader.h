// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BL2's loader (boot/README.md, docs/spec/fota.md 5): with no application to start, a USB serial port that answers the
// commands the flashing tools send a running RadioFoundry before the flash stub goes in (the stub entry's own listener,
// core/stubentry/stub_link.c: PING, VERSION, STUB), so `stubtool --rfoundry-enter` takes the radio from BL2 as from
// RadioFoundry. The stub comes from the host each time; the loader writes no flash.
//
// Portable: the USB device is the platform stub's own (usb_start .. usb_configured, e.g. stub/gd32f30x/gd32stub_usb.h),
// left configured so the stub adopts the port and the host sees no new one. The platform gives the rest below, and
// stub_ms / stub_delay_ms for the USB device.
#ifndef BOOT_LOADER_H
#define BOOT_LOADER_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	const char *board;	// VERSION board=: the board id (BOOT_BOARD_ID)
	const char *serial;	// the USB serial number RadioFoundry gives, so the host keeps the port's name
	uint32_t run_addr;	// where the platform's stub runs (STUB INFO's load address)
	// The platform's last check of a received image: its stub, and one that feeds a running watchdog
	bool (*image_ok)(const uint8_t *img, uint32_t len);
	// Copy the image to run_addr and start it as RadioFoundry starts the stub, the USB port to adopt. Returns only if
	// it refused
	void (*enter)(const uint8_t *img, uint32_t len, uint32_t entry);
	void (*attach)(void);	// the USB device is ready: the board's D+ pull-up on. May be NULL
	// Each pass, may be NULL: the power switch (the hold follows it)
	void (*poll)(void);
	// May be NULL: turn the radio off, or sleep until a computer is plugged in. Returning keeps the loader answering
	void (*off)(void);
	// The application asked for the loader: idle_ms counts from the host's last byte, a computer plugged in or not
	bool asked;
} loader_port_t;

// Answer until the stub goes in; never returns. buf (size bytes, at least the biggest stub) holds the image as it
// arrives. When no computer configured the port within idle_ms (asked: no byte came for idle_ms), off is called once
void loader_run(const loader_port_t *p, uint8_t *buf, uint32_t size, uint32_t idle_ms) __attribute__((noreturn));

#endif

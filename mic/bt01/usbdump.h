// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: a USB serial port (CDC-ACM) on the mic's USB socket: the debug console
// (console.h), and on its "dump" command a copy of
// the mic's 16 KB startup program (0x08000000-0x08003FFF), its user system data (0x1FFFF800, 48 bytes: the readout
// protection byte among them), the chip's unique ID, flash size and ID code. Plain memory reads only: the flash
// controller is never touched, nothing is written
#ifndef USBDUMP_H
#define USBDUMP_H

#include <stdbool.h>
#include <stdint.h>

void usb_init(void);		// after hw_init (needs the 120 MHz clock)
void usb_poll(void);		// main loop: console output, a dump the PC asked for
void usb_stop(void);		// detach from the bus (power-off)
const char *usb_status(void);	// a line for the screen: the USB state step by step, or the dump
bool usb_status_good(void);	// the line is a success
bool usb_status_home(void);	// the home screen should show it (a PC is involved)
unsigned usb_stage(void);	// 0 off, 1 on (no PC), 2 bus reset, 3 address, 4 configured
bool usb_dump_start(void);	// the console's "dump": false if USB isn't ready or a dump is under way
bool usb_ready(void);		// configured by a PC that is still there (its frame starts still come): frames can go out
bool usb_dump_busy(void);	// a dump asked for or being sent
void usb_dump_ack(const char *hex);	// the console's "ack": the CRC-32 the PC saved, 8 hex digits

#endif

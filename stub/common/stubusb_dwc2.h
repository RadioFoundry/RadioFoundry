// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The flash stubs' USB device on a DWC2 full-speed core (stubusb_dwc2.c): a polled CDC-ACM serial port (no
// interrupts) with the endpoints RadioFoundry uses (drivers/usb/usb_device.c: bulk OUT 0x01 / IN 0x81, 64 bytes;
// interrupt IN 0x82) and RadioFoundry's serial-port identity, so the host keeps its port.
#ifndef STUBUSB_DWC2_H
#define STUBUSB_DWC2_H

#include <stdbool.h>
#include <stdint.h>

// Start the device. adopt: RadioFoundry left the core configured as its CDC-ACM serial port, so keep the address, the
// endpoints and their packet buffers, and carry on without the host noticing. Returns true if it adopted; false means
// it disconnected, reset the core and is enumerating again (the host sees an unplug and a new port with the same
// serial number)
bool usb_start(bool adopt, const char *serial);
// Service the core: bus reset, enumeration, control requests, received data. Call often
void usb_poll(void);
// Received bytes, up to max; 0 when none
uint32_t usb_read(uint8_t *buf, uint32_t max);
// Send bytes (blocks while polling); false if the host is gone or stopped reading (1 s)
bool usb_write(const uint8_t *buf, uint32_t n);
// Wait until the last IN packet has gone (before a reset), at most ms
void usb_flush(uint32_t ms);
bool usb_configured(void);

// ---- what the target gives

// The core's register base
extern const uint32_t stubusb_base;
// Before the core's reset on a fresh start: its clocks and pins, as RadioFoundry's platform sets them (RadioFoundry
// may have had USB off). Each step must be harmless when it is done already
void stubusb_hw_init(void);
// After the core's reset: the transceiver on and the session valid with no VBUS pin (the chips' bits differ)
void stubusb_phy_on(void);
// Time: milliseconds since start, feeding the watchdog; a busy wait
uint32_t stub_ms(void);
void stub_delay_ms(uint32_t ms);

#endif

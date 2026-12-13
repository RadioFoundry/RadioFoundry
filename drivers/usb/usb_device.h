// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio as a USB device, on TinyUSB: descriptors from the board's IDs (usb_port.h), the device stack task, and
// the serial mode's CDC-ACM port as a hal_stream_t for the host link.
//
// One personality at a time (docs/spec/hardware-dm1701.md 16): serial (CDC-ACM), or with CONFIG_USB_NETWORK network
// (CDC-NCM, usb_ncm.h), a second set of descriptors with its own PID. The F405's three IN endpoints can't hold both
// functions (ACM and NCM need two each), so a composite device isn't possible there; switching re-enumerates.
#ifndef RFOUNDRY_USB_DEVICE_H
#define RFOUNDRY_USB_DEVICE_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hal_stream.h"

typedef enum {
	USB_MODE_SERIAL,	// CDC-ACM: MMDVM hotspot and CPS over a serial port
	USB_MODE_NETWORK,	// CDC-NCM (CONFIG_USB_NETWORK; without it, serial)
} usb_mode_t;

// Choose the personality; only before the stream's start()
void usb_device_set_mode(usb_mode_t mode);
// Switch now: the host sees an unplug and enumerates the other personality (task context, blocks ~100 ms). False if
// that personality isn't built
bool usb_device_switch_mode(usb_mode_t mode);
usb_mode_t usb_device_mode(void);

// Endpoint 0, network personality: a vendor request to the device with no data (bmRequestType 0x40) that asks for the
// serial personality (docs/spec/usb-network.md 1). usb_device_take_serial_request: one came in since the last call
#define USB_REQ_SERIAL_MODE	0x53
#if CONFIG_USB_SERIAL_REQUEST
bool usb_device_take_serial_request(void);
#endif

// Configured by the host (the reduced-power clock must not be used meanwhile, docs/spec/hardware-dm1701.md 1.3)
bool usb_device_configured(void);

// The CDC-ACM port. start() brings the stack up (its task included)
extern const hal_stream_t usb_cdc_stream;
// The serial port's troubles since start: IN endpoint stalls that reattached the stack (usb_device.c TX_STUCK_MS),
// writes given up on a host that took nothing for WRITE_TIMEOUT_MS
void usb_device_stats(uint32_t *stalls, uint32_t *timeouts);
// The last stuck IN endpoint's snapshot (usb_port_snapshot, then the CDC transmit FIFO's free bytes): the word count,
// 0 before the first or where the platform has none
uint8_t usb_device_snapshot(const uint32_t **words);

#endif

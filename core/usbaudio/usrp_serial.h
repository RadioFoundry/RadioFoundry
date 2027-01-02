// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * USRP on the serial host port in SLIP frames (CONFIG_USRP_SERIAL, docs/spec/usb-audio.md 4.3, 6.4 and 9.3): the
 * transport for a host that has the radio's serial port and no IP link to it (no PPP), such as a small bridge board.
 * Only the transport is here: the datagrams are the USRP service's (usrp_net.c), so keying, its watchdogs, the
 * receive audio and the ADPCM frame are the same as over UDP. Runs in the host link task.
 *
 * 0xC0 starts a SLIP frame and a KISS frame alike, and one owner takes it: this module holds the host link's TNC slot
 * and passes every byte on to the KISS TNC registered before it (core/aprs/aprs_host.c) as before. Frames are told
 * apart by content: one that is a USRP datagram ("USRP", then a valid header) goes to the USRP service; to KISS the
 * same frame is port 5's ('U' is 0x55), which it drops. Any other frame is KISS's and reaches nothing here.
 *
 * The port serves a USRP host from its first valid datagram until USRP_SERIAL_IDLE_MS pass without one (a host with
 * nothing to say sends PING, type 3), or until the port leaves the serial protocols (PPP, the USB network
 * personality). Meanwhile the receive audio goes to the host and the TNC's own output waits. Ending it unkeys, and
 * the host link leaves TNC mode, so CPS and PPP have the port at once. Bytes from UDP serial (network mode) go to KISS
 * only: a USRP host is one on the port.
 */
#ifndef RFOUNDRY_USRP_SERIAL_H
#define RFOUNDRY_USRP_SERIAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "hostlink/hostlink.h"
#if CONFIG_DEBUGLINK
#include "debuglink/dl_fmt.h"
#endif

#define USRP_SERIAL_IDLE_MS	2000u	// the port stops serving a USRP host this long after its last valid datagram
#define USRP_SERIAL_GAP_MS	50u	// a frame with no byte for this long is dropped
#define USRP_SERIAL_CUT_MS	1000u	// after a dropped frame, its rest is dropped too until an END, at most this long

typedef struct {
	bool host;		// serving a USRP host: its last valid datagram is under USRP_SERIAL_IDLE_MS old
	uint32_t starts;	// times a valid datagram started serving a host
	uint32_t idle_ends;	// times serving ended by USRP_SERIAL_IDLE_MS
	uint32_t frames;	// frames that started "USRP" (valid datagrams or not)
	uint32_t other;		// other frames: KISS's
	uint32_t bad;		// frames that started "USRP" and were dropped: longer than a datagram, or a bad escape
	uint32_t cut;		// such frames that stopped half way (USRP_SERIAL_GAP_MS)
	uint32_t short_writes;	// frames to the host the port didn't take whole
} usrp_serial_stats_t;

// Takes the host link's TNC slot, passing bytes on to the TNC registered so far (after aprs_host_start, before the
// host link task starts)
void usrp_serial_start(void);
void usrp_serial_stats(usrp_serial_stats_t *out);
// Serving a USRP host: the port's bytes are its frames, whatever the host link's mode (hostlink_tnc_takes)
bool usrp_serial_holds(void);
// Part of a 0xC0 frame (USRP or KISS: the decoder sees both) is in, and its bytes are still coming, under
// USRP_SERIAL_GAP_MS apart; or such a frame stopped half way (cut yet or not), and its rest, which may still come, is
// being dropped (until an END, at most USRP_SERIAL_CUT_MS), so that no byte of it reaches the hotspot probe, CPS or PPP
bool usrp_serial_in_frame(void);
// Every pass of the host link task. up: the port carries the serial protocols (not PPP, not the network personality).
// True when the host link should leave TNC mode for idle: a USRP host stopped being served (on the first pass after
// that the line allows: KISS not in a frame), or KISS is off, and the line has been quiet for USRP_SERIAL_GAP_MS (not
// while the rest of a frame cut off half way is being dropped)
bool usrp_serial_poll(uint32_t now_ms, bool up);
// A datagram to the host (usrp_net.c): true when the port took the whole frame
bool usrp_serial_send(const uint8_t *datagram, size_t n);
#if CONFIG_DEBUGLINK
// usrp.serial* key=value lines (the debug link's usrp view, after usrp_net_view)
void usrp_serial_view(dl_text_t *t);
#endif

// The TNC slot's calls (the tests drive them), and the state after start-up (tests)
const hostlink_tnc_t *usrp_serial_tnc(void);
void usrp_serial_reset(void);

#endif

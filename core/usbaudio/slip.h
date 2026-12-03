// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * SLIP framing (RFC 1055) of USRP datagrams on the serial host port (CONFIG_USRP_SERIAL, docs/spec/usb-audio.md 4.3).
 * A frame is END, the datagram with END and ESC escaped, END. An empty frame (END END) is ignored. Not to be confused
 * with pcm_slip.h, the jitter buffer's sample slipping. Hardware independent; host tested (tests/host/slipTest.c).
 */
#ifndef RFOUNDRY_SLIP_H
#define RFOUNDRY_SLIP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SLIP_END	0xC0u
#define SLIP_ESC	0xDBu
#define SLIP_ESC_END	0xDCu
#define SLIP_ESC_ESC	0xDDu

// One frame (END, the escaped datagram, END) through put, in pieces of at most SLIP_PIECE bytes from a stack buffer:
// no frame-sized buffer. Returns the bytes put took; a frame is whole only when that is slip_len(in, n)
#define SLIP_PIECE	32u
size_t slip_send(const uint8_t *in, size_t n, size_t (*put)(const uint8_t *buf, size_t len));
// The length of the frame slip_send makes of in
size_t slip_len(const uint8_t *in, size_t n);

typedef struct {
	uint8_t *buf;
	size_t cap;
	size_t len;
	bool open;	// an END was seen: the bytes belong to a frame
	bool esc;	// the last byte was ESC
	bool bad;	// overflow or a bad escape: the frame is dropped at its END
	uint32_t frames;	// frames completed
	uint32_t dropped;	// frames dropped: longer than cap, or a bad escape
} slip_dec_t;

void slip_dec_init(slip_dec_t *d, uint8_t *buf, size_t cap);
// Drops a frame in progress (a time-out)
void slip_dec_reset(slip_dec_t *d);
// One byte. Returns the length of the frame this byte completed (in d->buf), 0 otherwise. Bytes outside a frame
// (before its opening END) are ignored. After a frame's closing END, d->open is false: the next frame opens with
// its own END
size_t slip_dec_byte(slip_dec_t *d, uint8_t b);

#endif

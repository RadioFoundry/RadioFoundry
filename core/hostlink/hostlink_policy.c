// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// When the host link leaves hotspot mode (see hostlink.h). DTR is only an edge: a clear DTR from the start (MMDVMHost
// on Windows) never ends the session; a set DTR that drops (a POSIX host closing the port) does
// (docs/spec/mmdvm-protocol.md 5.1, test T-USB-2).
#include "hostlink/hostlink.h"
#include "hotspot/mmdvm.h"

#define MMDVM_CONFIG_LEN_MAX	64	// longer than any SET_CONFIG, SET_MODE or SET_FREQ

bool hostlink_mmdvm_first_frame(uint8_t len, uint8_t cmd)
{
	if ((len < 3) || (cmd >= MMDVM_ACK)) {
		return false;
	}
	switch (cmd) {
	case MMDVM_GET_VERSION:
	case MMDVM_GET_STATUS:
		return len == 3;
	case MMDVM_SET_CONFIG:
	case MMDVM_SET_MODE:
	case MMDVM_SET_FREQ:
		return len <= MMDVM_CONFIG_LEN_MAX;
	default:
		return true;
	}
}

hostlink_probe_verdict_t hostlink_probe_feed(hostlink_probe_t *p, const uint8_t *buf, size_t len, uint32_t now_ms,
					     bool new_request, int side_start, size_t *taken, uint32_t *noise)
{
	size_t k = 0;

	*taken = 0;
	if ((p->n > 0) && ((now_ms - p->start_ms) > HOSTLINK_PROBE_MS)) {
		*noise += p->n;
		p->n = 0;
	}
	if ((p->n == 0) && (!new_request || (len == 0) || (buf[0] != MMDVM_FRAME_START))) {
		return HOSTLINK_PROBE_NONE;
	}
	if (p->n == 0) {
		p->start_ms = now_ms;
	}
	while ((p->n < HOSTLINK_PROBE_LEN) && (k < len)) {
		if ((p->n > 0) && (side_start >= 0) && (buf[k] == (uint8_t)side_start)) {
			*noise += p->n;	// a side frame follows: the 0xE0 before it was noise
			p->n = 0;
			*taken = k;
			return k > 0 ? HOSTLINK_PROBE_HELD : HOSTLINK_PROBE_NONE;
		}
		p->b[p->n++] = buf[k++];
	}
	*taken = k;
	if (p->n < HOSTLINK_PROBE_LEN) {
		return HOSTLINK_PROBE_HELD;
	}
	p->n = 0;
	if (!hostlink_mmdvm_first_frame(p->b[1], p->b[2])) {
		*noise += 1;
		return HOSTLINK_PROBE_NOISE;
	}
	return HOSTLINK_PROBE_FRAME;
}

bool hostlink_kiss_second(uint8_t b)
{
	return (b == 0xC0) || (b <= 0x06);
}

#if CONFIG_USRP_SERIAL
// A USRP datagram starts "USRP"; usrp_serial.c checks the rest of its header
bool hostlink_tnc_second(uint8_t b)
{
	return (b == (uint8_t)'U') || hostlink_kiss_second(b);
}
#endif

void hostlink_side_hold_set(hostlink_side_hold_t *h, bool on, uint32_t now_ms)
{
	h->held = on;
	h->last_ms = now_ms;
}

void hostlink_side_hold_frame(hostlink_side_hold_t *h, uint32_t now_ms)
{
	if (h->held) {
		h->last_ms = now_ms;
	}
}

bool hostlink_side_hold_active(hostlink_side_hold_t *h, uint32_t now_ms)
{
	if (h->held && ((now_ms - h->last_ms) >= HOSTLINK_SIDE_HOLD_MS)) {
		h->held = false;
	}
	return h->held;
}

void hostlink_session_start(hostlink_session_t *s, bool connected)
{
	s->was_connected = connected;
	s->absent = false;
}

hostlink_leave_t hostlink_session_check(hostlink_session_t *s, bool connected, bool present, bool exit_requested,
				       uint32_t idle_ms, bool quiet)
{
	bool dropped = s->was_connected && !connected;

	s->was_connected = connected;
	if (exit_requested) {
		return HOSTLINK_LEAVE_USER;
	}
	if (present || (idle_ms < s->absent_ms)) {	// (a frame came: it is there)
		s->absent = false;
	}
	if (!present) {
		if (!s->absent) {
			s->absent = true;
			s->absent_ms = idle_ms;
		}
		if ((idle_ms - s->absent_ms) >= HOSTLINK_HOTSPOT_GONE_MS) {
			return HOSTLINK_LEAVE_GONE;
		}
	}
	if (dropped) {
		return HOSTLINK_LEAVE_CLOSED;
	}
	if (!quiet && (idle_ms > HOSTLINK_HOTSPOT_IDLE_MS)) {
		return HOSTLINK_LEAVE_IDLE;
	}
	return HOSTLINK_STAY;
}

bool hostlink_trial_failed(bool open, bool dropped, bool junk, uint32_t since_entry_ms)
{
	return !open && (dropped || junk || (since_entry_ms > HOSTLINK_HOTSPOT_OPEN_MS));
}

#if CONFIG_USRP_SERIAL
bool hostlink_tnc_takes(hostlink_mode_t mode, bool new_request, uint8_t b, bool holds, bool in_frame, bool claims,
			bool side_held)
{
	if (holds) {
		return true;
	}
	if (mode == HOSTLINK_TNC && in_frame) {
		return true;
	}
	// Opening the TNC from CPS: not while a debug link client holds the port (LINK_HOLD, debuglink.md 3.31)
	return !side_held && mode == HOSTLINK_CPS && new_request && b == 0xC0u && claims;
}
#endif

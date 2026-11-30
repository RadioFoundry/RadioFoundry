// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// When the host link leaves hotspot mode (see hostlink.h). DTR is only an edge: a clear DTR from the start (MMDVMHost
// on Windows) never ends the session; a set DTR that drops (a POSIX host closing the port) does
// (docs/spec/mmdvm-protocol.md 5.1, test T-USB-2).
#include "hostlink/hostlink.h"

void hostlink_session_start(hostlink_session_t *s, bool connected)
{
	s->was_connected = connected;
	s->sorted = false;
	s->quiet = true;	// until sorted; HOSTLINK_HOTSPOT_SORT_MS is below the short limit, so this never cuts one
}

hostlink_leave_t hostlink_session_check(hostlink_session_t *s, bool connected, bool present, bool exit_requested,
				       uint32_t idle_ms, uint32_t since_entry_ms, uint8_t polls)
{
	bool dropped = s->was_connected && !connected;

	s->was_connected = connected;
	if (exit_requested) {
		return HOSTLINK_LEAVE_USER;
	}
	if (!present) {
		return HOSTLINK_LEAVE_GONE;
	}
	if (dropped) {
		return HOSTLINK_LEAVE_CLOSED;
	}
	if (!s->sorted && (since_entry_ms >= HOSTLINK_HOTSPOT_SORT_MS)) {
		s->sorted = true;
		s->quiet = polls < HOSTLINK_HOTSPOT_POLLS;
	}
	if (idle_ms > (s->quiet ? HOSTLINK_HOTSPOT_QUIET_IDLE_MS : HOSTLINK_HOTSPOT_IDLE_MS)) {
		return HOSTLINK_LEAVE_IDLE;
	}
	return HOSTLINK_STAY;
}

bool hostlink_trial_failed(bool open, bool dropped, bool junk, uint32_t since_entry_ms)
{
	return !open && (dropped || junk || (since_entry_ms > HOSTLINK_HOTSPOT_OPEN_MS));
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// PTT on a pin shared with the serial line (shared_ptt.h)
#include "input/sharedptt/shared_ptt.h"

bool shared_ptt_pressed(shared_ptt_t *s, bool pin_low, const shared_ptt_line_t *line, uint32_t now_ms)
{
	(void)plug_ptt_pressed(&s->arm, pin_low, now_ms);	// only its arm: the idle high since start-up
	if (!pin_low) {
		s->state = SHARED_PTT_UP;
		s->high_rx_seen = line->rx_seen;
		s->high_rx_ms = line->rx_ms;
		s->high_tx_seen = line->tx_seen;
		s->high_tx_ms = line->tx_ms;
		s->after_send = false;
		s->stuck_timing = false;
		return false;
	}
	if (s->state == SHARED_PTT_UP && line->tx_seen && (uint32_t)(now_ms - line->tx_ms) < SHARED_PTT_TX_GUARD_MS) {
		s->after_send = true;
	}
	if (s->state == SHARED_PTT_NOISE) {
		return false;
	}
	// A good byte means the line carries data, whatever the state: a held key would ground it. While the radio
	// transmits, only a press already held stays trusted
	bool data = line->rx_seen && (uint32_t)(now_ms - line->rx_ms) < SHARED_PTT_QUIET_MS;
	if (data || (line->keyed && s->state != SHARED_PTT_PRESSED)) {
		s->ignored++;	// serial data, or the radio's own transmission on the line
		// A held press ended while keyed is the radio's own RF on the line, not a let-go key: released until it reads
		// high, as after noise (no re-press into its own RF, and the radio's answer to the garbage isn't the latch)
		s->state = (line->keyed && s->state == SHARED_PTT_PRESSED) ? SHARED_PTT_NOISE : SHARED_PTT_UP;
#if CONFIG_DIAG
		// Here NOISE means a good byte ended the press. A high scan clears the state before a host can read it.
		if (s->state == SHARED_PTT_NOISE && s->data_releases != 0xFFu)
			s->data_releases++;
#endif
		if (data) {
			s->stuck_timing = false;	// good bytes arrive: the line isn't clamped
		}
		return false;
	}
	uint16_t flagged = (uint16_t)line->flagged;
	if (s->state == SHARED_PTT_PRESSED) {
		if (flagged == s->flagged) {
			return true;
		}
		if ((uint32_t)(now_ms - s->low_ms) < SHARED_PTT_SETTLE_MS) {
			s->flagged = flagged;	// the press's own break or bounce
			return true;
		}
		// A character on a line the key should hold low: the key is up, the line is picking up noise
		s->state = SHARED_PTT_NOISE;
		if (s->noise_releases != 0xFFu) {
			s->noise_releases++;
		}
		return false;
	}
	if (s->state == SHARED_PTT_UP) {
		// Both directions since the last high read: the clamp's start (shared_ptt.h). A byte alone is the key's bounce
		bool rx_since = line->rx_seen && !(s->high_rx_seen && s->high_rx_ms == line->rx_ms);
		bool tx_since = line->tx_seen && !(s->high_tx_seen && s->high_tx_ms == line->tx_ms);
		bool high_since = s->arm.armed && !(rx_since && tx_since);
		if (!high_since || s->after_send) {
			if (!s->stuck_timing) {
				s->stuck_timing = true;
				s->stuck_ms = now_ms;
			}
			return false;
		}
		s->state = SHARED_PTT_LOW;
		s->low_ms = now_ms;
		s->flagged = flagged;
	} else if (flagged != s->flagged) {
		// A character on the low line: the press's own break or bounce, or noise. The hold counts only quiet low time
		s->ignored++;
		s->low_ms = now_ms;
		s->flagged = flagged;
	}
	if ((uint32_t)(now_ms - s->low_ms) < SHARED_PTT_HOLD_MS) {
		return false;
	}
	s->state = SHARED_PTT_PRESSED;
	s->low_ms = now_ms;	// the settle time runs from the report, however late the scan
	return true;
}

bool shared_ptt_stuck(const shared_ptt_t *s, uint32_t now_ms)
{
	return s->stuck_timing && (uint32_t)(now_ms - s->stuck_ms) >= SHARED_PTT_STUCK_MS;
}

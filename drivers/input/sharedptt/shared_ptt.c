// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// PTT on a pin shared with the serial line (shared_ptt.h)
#include "input/sharedptt/shared_ptt.h"

bool shared_ptt_pressed(shared_ptt_t *s, bool pin_low, const shared_ptt_line_t *line, uint32_t now_ms)
{
	(void)plug_ptt_pressed(&s->arm, pin_low, now_ms);	// only its arm: the idle high since start-up
	// The radio's own sound reaches a hand mic's line (shared_ptt_line_t.sound). A press held through it stays held:
	// the characters and the highs it makes are the sound, not the key coming up. The key is judged once it is over
	if (line->sound) {
		s->sound_seen = true;
		s->sound_ms = now_ms;
	}
	bool sound = s->state == SHARED_PTT_PRESSED && s->sound_seen &&
		     (uint32_t)(now_ms - s->sound_ms) < SHARED_PTT_SOUND_TAIL_MS;
	if (sound) {
		// The pin can't be read while the sound plays: it lifts the line high for whole stretches with the key held
		if (!pin_low || (uint16_t)line->flagged != s->flagged ||
		    (line->rx_seen && (uint32_t)(now_ms - line->rx_ms) < SHARED_PTT_QUIET_MS)) {
			s->sound_kept++;
		}
		s->flagged = (uint16_t)line->flagged;	// the sound's characters, not the key's: none counts after it
		return true;
	}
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

static uint8_t sat8(uint32_t v)
{
	return v > 0xFFu ? 0xFFu : (uint8_t)v;
}

void shared_ptt_log(shared_ptt_log_t *l, const shared_ptt_t *s, bool pin_low, const shared_ptt_line_t *line,
		    bool pressed, uint32_t now_ms)
{
	uint8_t bits = (uint8_t)((pin_low ? SHARED_PTT_EV_LOW : 0u) | (pressed ? SHARED_PTT_EV_PRESSED : 0u) |
				 (line->keyed ? SHARED_PTT_EV_KEYED : 0u) | ((s->state & 3u) << 3) |
				 (s->after_send ? SHARED_PTT_EV_AFTER_SEND : 0u) |
				 (s->stuck_timing ? SHARED_PTT_EV_STUCK : 0u) | (s->arm.armed ? SHARED_PTT_EV_ARMED : 0u));
	uint8_t was = l->started ? l->last_bits : 0u;
	bool data = line->rx_seen && (uint32_t)(now_ms - line->rx_ms) < SHARED_PTT_QUIET_MS;

	if (line->sound) {
		l->sound_scans++;
	}
	if (pin_low) {
		l->scans_low++;
		if (l->started && !(was & SHARED_PTT_EV_LOW)) {
			l->pin_falls++;
		}
		if (data) {
			l->data_lows++;
		} else if (line->keyed && !pressed) {
			l->keyed_lows++;
		}
	}
	if (pressed && !(was & SHARED_PTT_EV_PRESSED)) {
		l->presses++;
	}
	uint8_t st = (uint8_t)((bits & SHARED_PTT_EV_STATE) >> 3), was_st = (uint8_t)((was & SHARED_PTT_EV_STATE) >> 3);
	// The gate ends a held press as noise on a good byte while keyed, else on a flagged character: it tests the byte
	// first, so the line this scan says which
	if (st == SHARED_PTT_NOISE && was_st == SHARED_PTT_PRESSED) {
		if (data) {
			l->data_ends++;
		} else {
			l->flag_ends++;
		}
	}
	if ((bits & SHARED_PTT_EV_STUCK) && !(was & SHARED_PTT_EV_STUCK)) {
		l->stuck++;
	}
	if ((bits & SHARED_PTT_EV_AFTER_SEND) && !(was & SHARED_PTT_EV_AFTER_SEND)) {
		l->after_send++;
	}
	// The sound's tail under a held press: from the first scan without it to the first low read
	if (pressed && l->last_sound && !line->sound) {
		l->tails++;
		l->snd_off_ms = now_ms;
		l->snd_off_timing = true;
	}
	if (l->snd_off_timing && (pin_low || !pressed || line->sound)) {
		if (pressed && pin_low) {
			uint32_t d = now_ms - l->snd_off_ms;
			l->tail_max_ms = d > l->tail_max_ms ? d : l->tail_max_ms;
		} else if (!pressed) {
			l->tail_ends++;		// ended high: the key let go, or the tail too short
		}
		l->snd_off_timing = false;
	}
	l->last_sound = line->sound;
	l->started = true;
	l->last_bits = bits;

	// Since the event before: traffic on a high line (the debug link reading this log) is carried into the next
	// event, never an event of its own, or it would fill the log before the accessory is plugged in
	bool rx = line->rx_seen && (!l->last_rx_seen || line->rx_ms != l->last_rx_ms);
	bool tx = line->tx_seen && (!l->last_tx_seen || line->tx_ms != l->last_tx_ms);
	uint32_t flagged = l->n != 0u ? line->flagged - l->last_flagged : 0u;
	uint8_t txs = (uint8_t)((tx ? 1u : 0u) | (line->sound ? 2u : 0u));
	bool change = l->n == 0u || bits != l->ev[l->n - 1u].bits || (pin_low && (flagged != 0u || rx || tx)) ||
		      (line->sound != ((l->ev[l->n - 1u].tx & 2u) != 0u));
	if (!change || l->n >= SHARED_PTT_LOG_N) {
		return;
	}
	shared_ptt_ev_t *e = &l->ev[l->n++];
	e->ms = now_ms;
	e->bits = bits;
	e->flagged = sat8(flagged);
	e->rx = rx ? 1u : 0u;
	e->tx = txs;
	l->last_flagged = line->flagged;
	l->last_rx_seen = line->rx_seen;
	l->last_rx_ms = line->rx_ms;
	l->last_tx_seen = line->tx_seen;
	l->last_tx_ms = line->tx_ms;
}

// A tiny appender: drivers don't use the core's formatter
typedef struct {
	char *buf;
	size_t len, n;
} log_out_t;

static void put_c(log_out_t *o, char c)
{
	if (o->n + 1u < o->len) {
		o->buf[o->n++] = c;
	}
}

static void put_s(log_out_t *o, const char *s)
{
	while (*s != '\0') {
		put_c(o, *s++);
	}
}

static void put_u(log_out_t *o, uint32_t v)
{
	char d[10];
	uint8_t k = 0;
	do {
		d[k++] = (char)('0' + v % 10u);
		v /= 10u;
	} while (v != 0u);
	while (k > 0u) {
		put_c(o, d[--k]);
	}
}

static void put_kv(log_out_t *o, const char *k, uint32_t v)
{
	put_s(o, k);
	put_u(o, v);
}

#define LOG_PER_LINE	3u

bool shared_ptt_log_line(const shared_ptt_log_t *l, uint8_t i, char *buf, size_t len)
{
	log_out_t o = { buf, len, 0 };
	if (len == 0u) {
		return false;
	}
	if (i == 0u) {
		put_kv(&o, "ptt_gate=n", l->n);
		put_kv(&o, " low", l->scans_low);
		put_kv(&o, " fall", l->pin_falls);
		put_kv(&o, " press", l->presses);
		put_kv(&o, " nr", l->flag_ends);
		put_kv(&o, " dr", l->data_ends);
		put_kv(&o, " stuck", l->stuck);
		put_kv(&o, " send", l->after_send);
		put_kv(&o, " data", l->data_lows);
		put_kv(&o, " keyed", l->keyed_lows);
		put_kv(&o, " snd", l->sound_scans);
	} else if (i == 1u) {
		put_kv(&o, "ptt_tail=n", l->tails);
		put_kv(&o, " max_ms", l->tail_max_ms);
		put_kv(&o, " ended_high", l->tail_ends);
		put_kv(&o, " limit_ms", SHARED_PTT_SOUND_TAIL_MS);
	} else {
		uint32_t first = (uint32_t)(i - 2u) * LOG_PER_LINE;
		if (first >= l->n) {
			return false;
		}
		put_kv(&o, "ptt_log", (uint32_t)(i - 2u));
		put_c(&o, '=');
		for (uint32_t k = first; k < first + LOG_PER_LINE && k < l->n; k++) {
			const shared_ptt_ev_t *e = &l->ev[k];
			if (k != first) {
				put_c(&o, ' ');
			}
			// ms from the first event, then pin H/L, P pressed, K keyed, the state digit, A after_send,
			// S stuck timing, R armed; f<n> flagged characters, r a good byte, x a send of the radio's own,
			// s the radio's own sound
			put_u(&o, e->ms - l->ev[0].ms);
			put_c(&o, ':');
			put_c(&o, (e->bits & SHARED_PTT_EV_LOW) ? 'L' : 'H');
			put_c(&o, (e->bits & SHARED_PTT_EV_PRESSED) ? 'P' : '-');
			put_c(&o, (e->bits & SHARED_PTT_EV_KEYED) ? 'K' : '-');
			put_c(&o, (char)('0' + ((e->bits & SHARED_PTT_EV_STATE) >> 3)));
			put_c(&o, (e->bits & SHARED_PTT_EV_AFTER_SEND) ? 'A' : '-');
			put_c(&o, (e->bits & SHARED_PTT_EV_STUCK) ? 'S' : '-');
			put_c(&o, (e->bits & SHARED_PTT_EV_ARMED) ? 'R' : '-');
			if (e->flagged != 0u) {
				put_kv(&o, "f", e->flagged);
			}
			if (e->rx) {
				put_c(&o, 'r');
			}
			if (e->tx & 1u) {
				put_c(&o, 'x');
			}
			if (e->tx & 2u) {
				put_c(&o, 's');	// the radio's own sound plays
			}
		}
	}
	o.buf[o.n] = '\0';
	return true;
}

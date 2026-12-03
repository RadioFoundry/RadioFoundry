// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SLIP framing, RFC 1055 (slip.h)
#include "usbaudio/slip.h"

size_t slip_len(const uint8_t *in, size_t n)
{
	size_t len = 2;
	for (size_t i = 0; i < n; i++) {
		len += (in[i] == SLIP_END || in[i] == SLIP_ESC) ? 2u : 1u;
	}
	return len;
}

size_t slip_send(const uint8_t *in, size_t n, size_t (*put)(const uint8_t *buf, size_t len))
{
	uint8_t piece[SLIP_PIECE];
	size_t k = 0;
	size_t sent = 0;

	piece[k++] = SLIP_END;
	for (size_t i = 0; i <= n; i++) {
		if (k + 2u > sizeof piece) {
			size_t w = put(piece, k);
			sent += w;
			if (w != k) {
				// the port took less: the host's decoder ends the cut frame at the next frame's opening END
				// (too short for a datagram, so dropped there) and misses that next frame
				return sent;
			}
			k = 0;
		}
		if (i == n) {
			piece[k++] = SLIP_END;
		} else if (in[i] == SLIP_END) {
			piece[k++] = SLIP_ESC;
			piece[k++] = SLIP_ESC_END;
		} else if (in[i] == SLIP_ESC) {
			piece[k++] = SLIP_ESC;
			piece[k++] = SLIP_ESC_ESC;
		} else {
			piece[k++] = in[i];
		}
	}
	return sent + put(piece, k);
}

void slip_dec_init(slip_dec_t *d, uint8_t *buf, size_t cap)
{
	d->buf = buf;
	d->cap = cap;
	d->frames = 0;
	d->dropped = 0;
	slip_dec_reset(d);
}

void slip_dec_reset(slip_dec_t *d)
{
	d->len = 0;
	d->open = false;
	d->esc = false;
	d->bad = false;
}

size_t slip_dec_byte(slip_dec_t *d, uint8_t b)
{
	if (b == SLIP_END) {
		size_t n = d->len;
		bool bad = d->bad || d->esc;
		bool was_open = d->open;
		d->len = 0;
		d->esc = false;
		d->bad = false;
		if (!was_open || (n == 0 && !bad)) {
			d->open = true;	// an opening END, or END END: a frame starts
			return 0;
		}
		d->open = false;	// a closing END
		if (bad) {
			d->dropped++;
			return 0;
		}
		d->frames++;
		return n;
	}
	if (!d->open) {
		return 0;
	}
	if (d->esc) {
		d->esc = false;
		if (b == SLIP_ESC_END) {
			b = SLIP_END;
		} else if (b == SLIP_ESC_ESC) {
			b = SLIP_ESC;
		} else {
			d->bad = true;
			return 0;
		}
	} else if (b == SLIP_ESC) {
		d->esc = true;
		return 0;
	}
	if (d->len >= d->cap) {
		d->bad = true;
		return 0;
	}
	d->buf[d->len++] = b;
	return 0;
}

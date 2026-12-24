// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <stddef.h>
#include <string.h>
#include "sct_spi.h"

// The chip takes the host's bytes as 16-bit words and keeps a half word across a select. A select that ends after an
// odd number of bytes leaves every later packet a byte late: the chip answers each one with ACK 0x0F until it is
// reset. So every select ends on an even count, one more fill byte if need be (a read cut off mid-packet)
static void deselect(sct_spi_t *l)
{
	if (l->selected) {
		if (l->odd) {
			uint8_t b = l->fill;

			(void)l->bus->xfer(&b, &b, 1);
			l->evened++;
		}
		l->bus->select(false);
		l->selected = false;
	}
	l->odd = false;
}

static void framed_clear(sct_spi_t *l)
{
	l->hdr_n = 0;
	l->left = 0;
}

void sct_spi_reset(sct_spi_t *l)
{
	l->selected = true;	// deselect() raises chip select whatever a read left
	l->odd = false;		// a fresh chip: no half word to finish
	deselect(l);
	l->fill = 0;
	l->framed = false;
	framed_clear(l);
	l->stash_n = l->stash_at = 0;
}

void sct_spi_realign(void *ctx)
{
	sct_spi_t *l = ctx;
	uint8_t b = l->fill;

	deselect(l);
	framed_clear(l);
	l->stash_n = l->stash_at = 0;	// read under the framing now dropped
	l->bus->select(true);
	(void)l->bus->xfer(&b, &b, 1);
	l->bus->select(false);
}

static uint16_t read_framed(sct_spi_t *l, uint8_t *buf, uint16_t max);

bool sct_spi_write(const uint8_t *buf, uint16_t len, void *ctx)
{
	sct_spi_t *l = ctx;

	if (len == 0) {
		return true;
	}
	// The chip's packet waiting is read first and kept for the next read: a write while the packet line is up was
	// taken a byte short, and the chip answered every packet after it with ACK 0x0F (sct_link.c)
	if (l->framed && l->packet_waiting != NULL && l->packet_waiting()) {
		if (l->stash_at == l->stash_n) {
			l->stash_at = l->stash_n = 0;
		}
		l->stashed++;
		while (l->stash_n < sizeof(l->stash) && l->packet_waiting()) {
			uint16_t n = read_framed(l, &l->stash[l->stash_n], (uint16_t)(sizeof(l->stash) - l->stash_n));

			if (n == 0) {
				break;
			}
			l->stash_n = (uint16_t)(l->stash_n + n);
		}
	}
	// A read left open ends first: a packet goes under its own select
	deselect(l);
	framed_clear(l);
	l->bus->select(true);
	bool ok = l->bus->xfer(buf, NULL, len);
	if ((len & 1u) != 0u) {	// packets are padded to even; anything else gets the pad here
		const uint8_t pad = 0;

		ok = l->bus->xfer(&pad, NULL, 1) && ok;
		l->evened++;
	}
	l->bus->select(false);
	l->fill = buf[len - 1];
	return ok;
}

// A byte of a packet's sync or LEN: once LEN is in, the rest of the packet is left to read in one transfer
static void framed_header(sct_spi_t *l, uint8_t b)
{
	static const uint8_t sync[3] = { SCT_SYNC0, SCT_SYNC1, SCT_SYNC2 };

	if (l->hdr_n < 3u) {
		l->hdr_n = b == sync[l->hdr_n] ? (uint8_t)(l->hdr_n + 1u) : b == SCT_SYNC0 ? 1u : 0u;
		return;
	}
	if (l->hdr_n == 3u) {
		l->len_hi = b;
	} else if (l->hdr_n == 4u) {
		uint16_t body = (uint16_t)((l->len_hi << 8) | b);
		// What is left: TYPE, the body and the pad byte that makes the packet's count even. A LEN longer than the
		// receiver takes (SCT_RX_MAX, a microphone block): the rest a byte at a time, as the sync search finds it
		uint16_t total = (uint16_t)((SCT_HDR_BYTES + body + 1u) & ~1u);

		l->left = body <= SCT_RX_MAX - SCT_HDR_BYTES ? (uint16_t)(total - (SCT_HDR_BYTES - 1u)) : 0u;
		l->hdr_n = 0;
		return;
	}
	l->hdr_n++;
}

static uint16_t read_framed(sct_spi_t *l, uint8_t *buf, uint16_t max)
{
	uint16_t n = 0;
	unsigned waits = 0;

	while (n < max && l->packet_waiting()) {
		if (!l->selected) {
			l->bus->select(true);
			l->selected = true;
		}
		if (l->left != 0) {
			uint16_t k = (uint16_t)(max - n) < l->left ? (uint16_t)(max - n) : l->left;

			for (uint16_t i = 0; i < k; i++) {
				buf[n + i] = l->fill;
			}
			if (!l->bus->xfer(&buf[n], &buf[n], k)) {
				deselect(l);
				framed_clear(l);
				return n;
			}
			n = (uint16_t)(n + k);
			l->left = (uint16_t)(l->left - k);
			l->odd ^= (k & 1u) != 0u;
			continue;
		}
		if (!l->data_waiting()) {
			if (++waits > SCT_SPI_BYTE_WAITS) {
				return n;
			}
			l->pause();
			continue;
		}
		waits = 0;
		if (!l->bus->xfer(&l->fill, &buf[n], 1)) {
			deselect(l);
			framed_clear(l);
			return n;
		}
		l->odd = !l->odd;
		framed_header(l, buf[n]);
		n++;
	}
	if (!l->packet_waiting()) {
		deselect(l);
		framed_clear(l);
	}
	return n;
}

uint16_t sct_spi_read(uint8_t *buf, uint16_t max, void *ctx)
{
	sct_spi_t *l = ctx;
	uint16_t n = 0;

	if (l->stash_at < l->stash_n) {
		n = (uint16_t)(l->stash_n - l->stash_at) < max ? (uint16_t)(l->stash_n - l->stash_at) : max;
		memcpy(buf, &l->stash[l->stash_at], n);
		l->stash_at = (uint16_t)(l->stash_at + n);
		return n;
	}

	if (l->framed && l->packet_waiting != NULL) {
		return read_framed(l, buf, max);
	}

	while (n + 2u <= max && l->data_waiting()) {
		const uint8_t fill[2] = { l->fill, l->fill };

		if (!l->selected) {
			l->bus->select(true);
			l->selected = true;
		}
		if (!l->bus->xfer(fill, &buf[n], 2)) {
			deselect(l);
			return n;
		}
		n = (uint16_t)(n + 2u);
	}
	// The buffer full with the line still high: chip select stays low for the next read
	if (!l->data_waiting()) {
		deselect(l);
	}
	return n;
}

uint16_t sct_spi_read_bulk(uint8_t *buf, uint16_t n, void *ctx)
{
	sct_spi_t *l = ctx;

	// Not in the middle of a packet the framed reader started: the bytes would not start on a packet
	if (n == 0 || (n & 1u) != 0 || !l->framed || l->packet_waiting == NULL || l->hdr_n != 0 || l->left != 0 ||
	    !l->packet_waiting()) {
		return 0;
	}
	if (!l->selected) {
		l->bus->select(true);
		l->selected = true;
	}
	// The buffer is its own fill: byte i goes out before byte i comes in
	for (uint16_t i = 0; i < n; i++) {
		buf[i] = l->fill;
	}
	if (!l->bus->xfer(buf, buf, n)) {
		deselect(l);
		return 0;
	}
	if (!l->packet_waiting()) {
		deselect(l);
	}
	return n;
}

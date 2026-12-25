// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FOTA delta applier (fota_delta.h). A record is three varints (add, extra, zigzag seek): the old position moves by seek,
// add bytes are the predicted bytes plus differences (mod 256) sent as pairs of a zero run and literals, extra bytes
// are the stream's own. A small state machine carries a record or a run across blocks. The prediction is the old
// bytes with BL / B.W targets and aligned pointers moved by the add map; it reads old flash by offset, so an
// instruction may cross a block.
#include <string.h>
#include "fota/fota_delta.h"
#include "fota/fota_format.h"

#define IN_PIECE	64u

// Stream states: the first five read a varint, the last three a run
enum { ST_ADD_LEN, ST_EXTRA_LEN, ST_SEEK, ST_ZERO_LEN, ST_LIT_LEN, ST_ZEROS, ST_LITS, ST_EXTRA };

bool fota_delta_begin(fota_delta_t *d)
{
	fota_delta_hdr_t *h = &d->hdr;
	d->in_pos = sizeof *h;
	d->unit_n = 0;
	d->raw_pos = d->blk_len = d->blk_pos = d->out_pos = d->old_pos = d->add = d->extra = d->run = d->v = 0;
	d->v_shift = 0;
	d->st = ST_ADD_LEN;
	d->buf_n = 0;
	if (d->in_len < sizeof *h || !d->in->read(d->in->ctx, d->in_off, h, sizeof *h)) {
		return false;
	}
	const bool ok = h->magic == FOTA_DELTA_MAGIC && h->version == FOTA_DELTA_VERSION && h->hdr_size == sizeof *h &&
		fota_crc32(0, h, sizeof *h - 4u) == h->crc && h->block > 0 && h->block <= d->blk_size &&
		h->new_len > 0 && h->new_len <= d->out_max && d->out_max % d->out->erase_size == 0 &&
		d->out_off % d->out->erase_size == 0 && FOTA_DELTA_OUT % d->out->prog_size == 0 && d->out->erase_size % FOTA_DELTA_OUT == 0 &&
		h->old_len <= d->old->size && h->map_n <= (d->in_len - sizeof *h) / 12u;
	d->in_pos += ok ? h->map_n * 12u : 0;
	return ok;
}

// Program the output buffer; pad the image's last piece to the program unit
static bool flush(fota_delta_t *d)
{
	if (d->buf_n == 0) {
		return true;
	}
	const uint32_t at = d->out_pos - d->buf_n;
	const uint32_t n = (d->buf_n + d->out->prog_size - 1u) / d->out->prog_size * d->out->prog_size;
	memset(d->buf + d->buf_n, 0xFF, n - d->buf_n);
	d->buf_n = 0;
	if (at % d->out->erase_size == 0 && !d->out->erase(d->out->ctx, d->out_off + at)) {
		return false;
	}
	return d->out->program(d->out->ctx, d->out_off + at, d->buf, n);
}

static bool put(fota_delta_t *d, uint8_t b)
{
	if (d->out_pos >= d->hdr.new_len) {
		return false;
	}
	d->buf[d->buf_n++] = b;
	d->out_pos++;
	return d->buf_n < FOTA_DELTA_OUT || flush(d);
}

static uint32_t min3(uint32_t a, uint32_t b, uint32_t c)
{
	a = a < b ? a : b;
	return a < c ? a : c;
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

// The new offset of an old one by the add map (sorted by old offset): the last entry starting at or before it
static bool map_new(fota_delta_t *d, int64_t old_off, uint32_t *new_off, bool *ok)
{
	if (old_off < 0 || old_off >= (int64_t)d->hdr.old_len) {
		return false;
	}
	const uint32_t o = (uint32_t)old_off, at = d->in_off + sizeof d->hdr;
	uint8_t e[12];
	uint32_t lo = 0, hi = d->hdr.map_n;
	while (lo < hi) {
		const uint32_t mid = lo + (hi - lo) / 2u;
		if (!d->in->read(d->in->ctx, at + mid * 12u, e, 4)) {
			*ok = false;
			return false;
		}
		if (le32(e) <= o) {
			lo = mid + 1u;
		} else {
			hi = mid;
		}
	}
	if (lo == 0 || !d->in->read(d->in->ctx, at + (lo - 1u) * 12u, e, 12)) {
		*ok = lo == 0;
		return false;
	}
	if (o - le32(e) >= le32(e + 8)) {
		return false;
	}
	*new_off = le32(e + 4) + (o - le32(e));
	return true;
}

// The next predicted unit at old_pos (out_pos is its new offset): one odd lead byte, a tail under 4 bytes, a BL or
// B.W re-aimed, a pointer moved, or 2 old bytes
static bool next_unit(fota_delta_t *d)
{
	const uint32_t o = d->old_pos, rem = d->reg_end - o;
	bool ok = true;
	uint32_t t;
	d->unit_at = o;
	d->unit_n = (uint8_t)((o & 1u) ? 1u : rem < 4u ? rem : 4u);
	if (!d->old->read(d->old->ctx, o, d->unit, d->unit_n)) {
		return false;
	}
	if (d->unit_n < 4u) {
		return true;
	}
	const uint32_t h1 = d->unit[0] | (uint32_t)d->unit[1] << 8, h2 = d->unit[2] | (uint32_t)d->unit[3] << 8;
	if ((h1 & 0xF800u) == 0xF000u && (h2 & 0x9000u) == 0x9000u) {
		const uint32_t s = h1 >> 10 & 1u, i1 = 1u ^ (h2 >> 13 & 1u) ^ s, i2 = 1u ^ (h2 >> 11 & 1u) ^ s;
		int32_t off = (int32_t)(s << 24 | i1 << 23 | i2 << 22 | (h1 & 0x3FFu) << 12 | (h2 & 0x7FFu) << 1);
		off -= (int32_t)(s << 25);
		if (map_new(d, (int64_t)o + 4 + off, &t, &ok)) {
			const int64_t n = (int64_t)t - d->out_pos - 4;
			if (n >= -(1 << 24) && n < (1 << 24)) {
				const uint32_t u = (uint32_t)n & 0x1FFFFFFu, ns = u >> 24;
				put16(d->unit, 0xF000u | ns << 10 | (u >> 12 & 0x3FFu));
				put16(d->unit + 2, (h2 & 0xD000u) | (1u ^ (u >> 23 & 1u) ^ ns) << 13 |
					(1u ^ (u >> 22 & 1u) ^ ns) << 11 | (u >> 1 & 0x7FFu));
			}
		}
		return ok;
	}
	const uint32_t w = h1 | h2 << 16;
	if ((o & 3u) == 0 && w >= d->hdr.base && w - d->hdr.base < d->hdr.old_len && map_new(d, (int64_t)((w & ~1u) - d->hdr.base), &t, &ok)) {
		const uint32_t nw = (d->hdr.base + t) | (w & 1u);
		put16(d->unit, nw);
		put16(d->unit + 2, nw >> 16);
		return ok;
	}
	d->unit_n = 2;
	return ok;
}

// The record's next part once a run ends: another pair of runs, its extra bytes, or the next record
static void next_part(fota_delta_t *d)
{
	if (d->add > 0) {
		d->st = ST_ZERO_LEN;
	} else if (d->extra > 0) {
		d->run = d->extra;
		d->extra = 0;
		d->st = ST_EXTRA;
	} else {
		d->st = ST_ADD_LEN;
	}
}

// A whole varint in d->v for the state it was read in
static bool varint_done(fota_delta_t *d)
{
	const uint32_t v = d->v;
	switch (d->st) {
	case ST_ADD_LEN:
		d->add = v;
		d->st = ST_EXTRA_LEN;
		return true;
	case ST_EXTRA_LEN:
		d->extra = v;
		d->st = ST_SEEK;
		return true;
	case ST_SEEK: {
		const int64_t next = (int64_t)d->old_pos + (int32_t)((v >> 1) ^ (0u - (v & 1u)));
		// Every part stays inside the old and the new image
		if (next < 0 || next > (int64_t)d->hdr.old_len || d->add > d->hdr.old_len - (uint32_t)next ||
		    (uint64_t)d->add + d->extra > d->hdr.new_len - d->out_pos) {
			return false;
		}
		d->old_pos = (uint32_t)next;
		d->reg_end = d->old_pos + d->add;
		d->unit_at = d->old_pos;
		d->unit_n = 0;
		next_part(d);
		return true;
	}
	default:	// ST_ZERO_LEN, ST_LIT_LEN: a run inside what is left of the add
		if (v > d->add) {
			return false;
		}
		d->add -= v;
		d->run = v;
		d->st = d->st == ST_ZERO_LEN ? ST_ZEROS : ST_LITS;
		return true;
	}
}

// Take the decoded block's bytes until it runs out or the step has made FOTA_DELTA_STEP_OUT new bytes
static bool take(fota_delta_t *d)
{
	const uint32_t stop = d->out_pos + FOTA_DELTA_STEP_OUT;
	for (;;) {
		const uint32_t in = d->blk_len - d->blk_pos;
		const uint8_t *p = d->blk + d->blk_pos;
		if (d->st >= ST_ZEROS && d->run == 0) {
			if (d->st == ST_ZEROS) {
				d->st = ST_LIT_LEN;
			} else if (d->st == ST_LITS) {
				next_part(d);
			} else {
				d->st = ST_ADD_LEN;
			}
			continue;
		}
		if (d->st < ST_ZEROS) {
			if (in == 0) {
				return true;
			}
			// LEB128; a fifth byte holds only the top 4 bits of 32
			const uint8_t b = *p;
			d->blk_pos++;
			if (d->v_shift == 28u && (b & 0xF0u) != 0) {
				return false;
			}
			d->v |= (uint32_t)(b & 0x7Fu) << d->v_shift;
			d->v_shift += 7u;
			if ((b & 0x80u) == 0) {
				const bool ok = varint_done(d);
				d->v = 0;
				d->v_shift = 0;
				if (!ok) {
					return false;
				}
			}
			continue;
		}
		uint32_t k = min3(d->run, stop - d->out_pos, d->st == ST_ZEROS ? d->run : in);
		if (k == 0) {
			return true;
		}
		if (d->st == ST_EXTRA) {
			for (uint32_t j = 0; j < k; j++) {
				if (!put(d, p[j])) {
					return false;
				}
			}
		} else {
			for (uint32_t j = 0; j < k; j++) {
				if (d->old_pos - d->unit_at >= d->unit_n && !next_unit(d)) {
					return false;
				}
				if (!put(d, (uint8_t)(d->unit[d->old_pos - d->unit_at] + (d->st == ST_LITS ? p[j] : 0u)))) {
					return false;
				}
				d->old_pos++;
			}
		}
		if (d->st != ST_ZEROS) {
			d->blk_pos += k;
		}
		d->run -= k;
	}
}

// Decode the next block into blk
static bool block(fota_delta_t *d)
{
	const fota_delta_hdr_t *h = &d->hdr;
	uint8_t piece[IN_PIECE];
	if (d->in_len - d->in_pos < 2u || !d->in->read(d->in->ctx, d->in_off + d->in_pos, piece, 2)) {
		return false;
	}
	const uint32_t clen = (uint32_t)piece[0] | (uint32_t)piece[1] << 8;
	const uint32_t raw = h->raw_len - d->raw_pos < h->block ? h->raw_len - d->raw_pos : h->block;
	d->in_pos += 2u;
	if (clen > d->in_len - d->in_pos) {
		return false;
	}
	cps_lz4_dec_t dec;
	cps_lz4_dec_init(&dec, d->blk, raw);
	for (uint32_t done = 0; done < clen;) {
		const uint32_t k = clen - done < IN_PIECE ? clen - done : IN_PIECE;
		if (!d->in->read(d->in->ctx, d->in_off + d->in_pos + done, piece, k) || !cps_lz4_dec_feed(&dec, piece, k)) {
			return false;
		}
		done += k;
	}
	d->in_pos += clen;
	if (!cps_lz4_dec_done(&dec)) {
		return false;
	}
	d->raw_pos += raw;
	d->blk_len = raw;
	d->blk_pos = 0;
	return true;
}

int fota_delta_step(fota_delta_t *d)
{
	const fota_delta_hdr_t *h = &d->hdr;
	if (d->blk_pos == d->blk_len && d->raw_pos < h->raw_len && !block(d)) {
		return -1;
	}
	if (!take(d)) {
		return -1;
	}
	if (d->blk_pos < d->blk_len || d->raw_pos < h->raw_len || (d->st == ST_ZEROS && d->run > 0)) {
		return 0;
	}
	// The stream ended: it must end the image too, between records, with nothing left over
	if (d->in_pos != d->in_len || d->st != ST_ADD_LEN || d->v_shift != 0 || d->out_pos != h->new_len || !flush(d)) {
		return -1;
	}
	return 1;
}

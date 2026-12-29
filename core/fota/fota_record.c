// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA record log (fota_record.h)
#include <string.h>
#include "fota/fota_record.h"

uint32_t fota_crc32(uint32_t crc, const void *buf, uint32_t len)
{
	const uint8_t *p = buf;
	crc = ~crc;
	while (len-- > 0) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}
	return ~crc;
}

static bool erased(const void *p, uint32_t n)
{
	const uint8_t *b = p;
	while (n-- > 0) {
		if (*b++ != 0xFFu) {
			return false;
		}
	}
	return true;
}

void fota_log_read(const fota_flash_t *f, fota_log_t *log)
{
	memset(log, 0, sizeof *log);
	for (uint8_t pg = 0; pg < 2u; pg++) {
		const uint32_t base = pg * f->erase_size;
		log->free_off[pg] = base;
		for (uint32_t off = base; off < base + f->erase_size; off += sizeof(fota_rec_t)) {
			fota_rec_t e;
			if (!f->read(f->ctx, off, &e, sizeof e)) {
				log->torn[pg] = true;
				log->free_off[pg] = off + sizeof e;
				continue;
			}
			if (erased(&e, sizeof e)) {
				continue;
			}
			log->free_off[pg] = off + sizeof e;
			if (e.magic != FOTA_REC_MAGIC || fota_crc32(0, &e, 12) != e.crc) {
				log->torn[pg] = true;
			} else if (log->last.state == FOTA_ST_NONE || e.seq > log->last.seq) {
				log->last = e;
				log->page = pg;
			}
		}
		if (log->free_off[pg] >= base + f->erase_size) {
			log->free_off[pg] = FOTA_LOG_FULL;
		}
	}
}

static bool put(const fota_flash_t *f, uint32_t off, const fota_rec_t *e)
{
	fota_rec_t back;
	return f->program(f->ctx, off, e, sizeof *e) && f->read(f->ctx, off, &back, sizeof back) &&
	       memcmp(&back, e, sizeof back) == 0;
}

// Write e into the other page, erased first, then erase the page it leaves
static bool move(const fota_flash_t *f, fota_log_t *log, const fota_rec_t *e, uint8_t from)
{
	const uint8_t to = from ^ 1u;
	if (!f->erase(f->ctx, to * f->erase_size) || !put(f, to * f->erase_size, e)) {
		return false;
	}
	log->last = *e;
	log->page = to;
	log->torn[to] = false;
	log->free_off[to] = to * f->erase_size + sizeof *e;
	if (!f->erase(f->ctx, from * f->erase_size)) {
		return false;
	}
	log->torn[from] = false;
	log->free_off[from] = from * f->erase_size;
	return true;
}

bool fota_log_append_flags(const fota_flash_t *f, fota_log_t *log, uint8_t state, uint32_t value, uint8_t flags)
{
	fota_rec_t e = {
		.magic = FOTA_REC_MAGIC,
		.state = state,
		.flags = flags,
		.seq = log->last.state == FOTA_ST_NONE ? 1u : log->last.seq + 1u,
		.value = value,
	};
	e.crc = fota_crc32(0, &e, 12);
	const uint8_t pg = log->last.state == FOTA_ST_NONE ? 0u : log->page;
	if (log->free_off[pg] != FOTA_LOG_FULL && put(f, log->free_off[pg], &e)) {
		log->last = e;
		log->page = pg;
		log->free_off[pg] += sizeof e;
		if (log->free_off[pg] >= (pg + 1u) * f->erase_size) {
			log->free_off[pg] = FOTA_LOG_FULL;
		}
		return true;
	}
	return move(f, log, &e, pg);
}

bool fota_log_append(const fota_flash_t *f, fota_log_t *log, uint8_t state, uint32_t value)
{
	return fota_log_append_flags(f, log, state, value, log->last.state == FOTA_ST_NONE ? 0u : log->last.flags);
}

bool fota_log_tidy(const fota_flash_t *f, fota_log_t *log)
{
	for (uint8_t pg = 0; pg < 2u; pg++) {
		if (!log->torn[pg]) {
			continue;
		}
		if (log->last.state != FOTA_ST_NONE && log->page == pg) {
			fota_rec_t e = log->last;
			e.seq++;
			e.crc = fota_crc32(0, &e, 12);
			if (!move(f, log, &e, pg)) {
				return false;
			}
		} else {
			if (!f->erase(f->ctx, pg * f->erase_size)) {
				return false;
			}
			log->torn[pg] = false;
			log->free_off[pg] = pg * f->erase_size;
		}
	}
	return true;
}

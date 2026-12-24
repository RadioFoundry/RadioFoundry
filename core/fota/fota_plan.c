// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA install plan (fota_plan.h). The CRC runs over the hash lists, then the header with its crc field 0, so the
// app can write the lists first and the header last.
#include <string.h>
#include "fota/fota_plan.h"
#include "support/sha256.h"

bool fota_page_hash(const fota_flash_t *f, uint32_t off, uint32_t len, uint8_t *buf, uint32_t buf_len,
		   uint8_t out[FOTA_HASH_LEN])
{
	sha256_t s;
	uint8_t h[SHA256_LEN];
	sha256_init(&s);
	while (len > 0) {
		uint32_t n = len < buf_len ? len : buf_len;
		if (!f->read(f->ctx, off, buf, n)) {
			return false;
		}
		sha256_update(&s, buf, n);
		off += n;
		len -= n;
	}
	sha256_final(&s, h);
	memcpy(out, h, FOTA_HASH_LEN);
	return true;
}

uint32_t fota_plan_hash_off(const fota_plan_t *p, uint32_t i, bool old)
{
	return FOTA_PG_PLAN * p->unit_size + sizeof(fota_plan_t) + ((old ? p->units : 0u) + i) * FOTA_HASH_LEN;
}

uint32_t fota_plan_old_off(uint32_t app_max, uint8_t shift)
{
	return (app_max + (1u << shift) - 1u) >> shift << shift;
}

static uint32_t map_off(const fota_plan_t *p)
{
	return fota_plan_hash_off(p, p->units, true);
}

static uint32_t pages(uint32_t len, uint32_t unit)
{
	return (len + unit - 1u) / unit;
}

// Room for the hash lists and the map in the plan page, and for the images: after the area's fixed pages (a swap
// plan), or in the map's blocks (a copy plan)
static bool fits(const fota_plan_t *p, uint32_t area_size, uint32_t app_max)
{
	const uint32_t units = p->units, unit = p->unit_size;
	if (units == 0 || sizeof(fota_plan_t) + 2u * units * FOTA_HASH_LEN + p->map_len * 2u > unit ||
	    units * (uint64_t)unit > app_max) {
		return false;
	}
	if (p->version == FOTA_PLAN_VERSION) {
		return p->map_len == 0 && (FOTA_PG_IMAGE + units) * (uint64_t)unit <= area_size;
	}
	return FOTA_PG_META * (uint64_t)unit <= area_size && p->map_shift < 32u && p->map_len <= FOTA_PLAN_MAP_MAX &&
	       units * (uint64_t)unit <= (uint64_t)p->old_block << p->map_shift &&
	       ((uint64_t)p->old_block << p->map_shift) + units * (uint64_t)unit <= (uint64_t)p->map_len << p->map_shift;
}

bool fota_plan_begin(fota_plan_writer_t *w, const fota_flash_t *area, const fota_flash_t *app, const fota_image_t *ext,
		    uint32_t app_addr, uint32_t app_max, uint32_t old_len, uint32_t new_len, const uint8_t new_sha[32],
		    uint32_t flags)
{
	const uint32_t unit = area->erase_size;
	const uint32_t a = pages(old_len, unit), b = pages(new_len, unit);
	const uint32_t units = a > b ? a : b;
	memset(w, 0, sizeof *w);
	w->area = area;
	w->app = app;
	w->ext = ext;
	w->old_len = old_len;
	w->plan = (fota_plan_t){
		.magic = FOTA_PLAN_MAGIC,
		.version = ext != NULL ? FOTA_PLAN_VERSION_COPY : FOTA_PLAN_VERSION,
		.units = (uint16_t)units,
		.unit_size = unit,
		.app_addr = app_addr,
		.new_len = new_len,
		.flags = flags,
	};
	memcpy(w->plan.new_sha, new_sha, 32);
	if (ext != NULL) {
		const uint32_t old_off = fota_plan_old_off(app_max, ext->shift);
		const uint64_t end = (uint64_t)old_off + units * (uint64_t)unit;
		const uint32_t blocks = (uint32_t)((end + (1u << ext->shift) - 1u) >> ext->shift);
		if (end > ext->flash.size || blocks > FOTA_PLAN_MAP_MAX || (old_off >> ext->shift) > 0xFFFFu) {
			return false;
		}
		w->plan.map_len = (uint8_t)blocks;
		w->plan.map_shift = ext->shift;
		w->plan.old_block = (uint16_t)(old_off >> ext->shift);
	}
	if (units > 0xFFFFu || !fits(&w->plan, area->size, app_max) || area->prog_size > FOTA_HASH_LEN) {
		return false;
	}
	return area->erase(area->ctx, FOTA_PG_PLAN * unit);
}

uint32_t fota_plan_steps(const fota_plan_writer_t *w)
{
	return 2u * w->plan.units + (w->ext != NULL ? 2u : 1u);
}

// The copy plan's map: every block's physical one, as the external image has it now
static bool write_map(fota_plan_writer_t *w)
{
	const fota_plan_t *p = &w->plan;
	const uint32_t n = p->map_len * 2u, pn = (n + w->area->prog_size - 1u) / w->area->prog_size * w->area->prog_size;
	memset(w->buf, 0xFF, pn);
	// The blocks the new image and the old copy fill were written, so each must have a place: none is an error
	const uint32_t blk = (1u << w->ext->shift) - 1u;
	const uint32_t new_blocks = (p->new_len + blk) >> w->ext->shift, old_blocks = (w->old_len + blk) >> w->ext->shift;
	for (uint32_t b = 0; b < p->map_len; b++) {
		uint16_t phys = (uint16_t)b;
		if (w->ext->map != NULL && !w->ext->map(b, &phys)) {
			if (b < new_blocks || (b >= p->old_block && b < p->old_block + old_blocks)) {
				return false;
			}
			phys = FOTA_PLAN_UNMAPPED;
		}
		w->buf[2u * b] = (uint8_t)phys;
		w->buf[2u * b + 1u] = (uint8_t)(phys >> 8);
	}
	w->crc = fota_crc32(w->crc, w->buf, n);
	return w->area->program(w->area->ctx, map_off(p), w->buf, pn);
}

int fota_plan_step(fota_plan_writer_t *w)
{
	const fota_plan_t *p = &w->plan;
	if (w->i < 2u * p->units) {
		const bool old = w->i >= p->units;
		const uint32_t i = old ? w->i - p->units : w->i;
		uint8_t h[FOTA_HASH_LEN];
		bool ok;
		if (old) {
			ok = fota_page_hash(w->app, i * p->unit_size, p->unit_size, w->buf, sizeof w->buf, h);
		} else if (w->ext != NULL) {
			ok = fota_page_hash(&w->ext->flash, i * p->unit_size, p->unit_size, w->buf, sizeof w->buf, h);
		} else {
			ok = fota_page_hash(w->area, (FOTA_PG_IMAGE + i) * p->unit_size, p->unit_size, w->buf, sizeof w->buf, h);
		}
		if (!ok || !w->area->program(w->area->ctx, fota_plan_hash_off(p, i, old), h, sizeof h)) {
			return -1;
		}
		w->crc = fota_crc32(w->crc, h, sizeof h);
		w->i++;
		return 0;
	}
	if (w->ext != NULL && w->i == 2u * p->units) {
		if (!write_map(w)) {
			return -1;
		}
		w->i++;
		return 0;
	}
	fota_plan_t hdr = *p;
	hdr.crc = fota_crc32(w->crc, &hdr, sizeof hdr);	// crc is 0 in hdr here
	if (!w->area->program(w->area->ctx, FOTA_PG_PLAN * p->unit_size, &hdr, sizeof hdr)) {
		return -1;
	}
	w->i++;
	return 1;
}

bool fota_plan_load(const fota_flash_t *area, uint32_t app_addr, uint32_t app_max, uint32_t app_erase, fota_plan_t *p,
		   uint16_t *map)
{
	const uint32_t unit = area->erase_size;
	if (!area->read(area->ctx, FOTA_PG_PLAN * unit, p, sizeof *p) || p->magic != FOTA_PLAN_MAGIC ||
	    (p->version != FOTA_PLAN_VERSION && p->version != FOTA_PLAN_VERSION_COPY) || p->unit_size != unit ||
	    unit != app_erase || p->app_addr != app_addr || !fits(p, area->size, app_max) || p->new_len == 0 ||
	    p->new_len > p->units * unit) {
		return false;
	}
	uint32_t crc = 0;
	for (uint32_t k = 0; k < 2u * p->units; k++) {
		uint8_t h[FOTA_HASH_LEN];
		if (!area->read(area->ctx, fota_plan_hash_off(p, k, false), h, sizeof h)) {
			return false;
		}
		crc = fota_crc32(crc, h, sizeof h);
	}
	if (p->map_len > 0) {
		if (!area->read(area->ctx, map_off(p), map, p->map_len * 2u)) {
			return false;
		}
		crc = fota_crc32(crc, map, p->map_len * 2u);
	}
	fota_plan_t hdr = *p;
	hdr.crc = 0;
	return fota_crc32(crc, &hdr, sizeof hdr) == p->crc;
}

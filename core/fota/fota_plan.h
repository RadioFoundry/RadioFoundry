// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA install plan (docs/spec/fota.md 5): what the stage swaps, with a hash of every page before and after. The
// app writes it in steps once the staged image verified; the stage loads and checks it. Portable, no RTOS.
#ifndef FOTA_PLAN_H
#define FOTA_PLAN_H

#include <stdbool.h>
#include "hal_fota.h"
#include "fota/fota_format.h"

// The first FOTA_HASH_LEN bytes of the SHA-256 of len bytes at off, read through buf in pieces
bool fota_page_hash(const fota_flash_t *f, uint32_t off, uint32_t len, uint8_t *buf, uint32_t buf_len,
		   uint8_t out[FOTA_HASH_LEN]);
// Area offsets of page i's hashes in the plan: new (the staged page), old (the app's page)
uint32_t fota_plan_hash_off(const fota_plan_t *p, uint32_t i, bool old);
// With an external image: where the copy of the running image starts in it (the new image starts at 0), the first
// block after the largest app
uint32_t fota_plan_old_off(uint32_t app_max, uint8_t shift);

typedef struct {
	const fota_flash_t *area;
	const fota_flash_t *app;		// read only here
	const fota_image_t *ext;		// a copy plan's external image, NULL for a swap plan
	fota_plan_t plan;
	uint32_t i;		// next step: 2 x units hashes, then the map (copy plans), then the header
	uint32_t crc;
	uint32_t old_len;	// the running image's length: its copy's blocks must all be in the map
	uint8_t buf[256];
} fota_plan_writer_t;

// ext NULL: a swap plan, the new image in the area from FOTA_PG_IMAGE. Else a copy plan: the new image at ext's offset
// 0, the running one's copy at fota_plan_old_off. False when the plan can't hold the pages or there is no room
bool fota_plan_begin(fota_plan_writer_t *w, const fota_flash_t *area, const fota_flash_t *app, const fota_image_t *ext,
		    uint32_t app_addr, uint32_t app_max, uint32_t old_len, uint32_t new_len, const uint8_t new_sha[32],
		    uint32_t flags);
// One page per call: 1 when the plan is written, 0 for more, -1 on a flash error
int fota_plan_step(fota_plan_writer_t *w);
// Steps fota_plan_step takes in all
uint32_t fota_plan_steps(const fota_plan_writer_t *w);

// Read and check the plan (magic, version, units, bounds, CRC): false when it isn't one the stage can follow. A copy
// plan's map goes to map (FOTA_PLAN_MAP_MAX entries)
bool fota_plan_load(const fota_flash_t *area, uint32_t app_addr, uint32_t app_max, uint32_t app_erase, fota_plan_t *p,
		   uint16_t *map);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA delta applier (core/fota/fota_delta.c) on simulated flashes, for fota_delta_check.py: fotaDeltaSim OLD PATCH OUT
// [BLOCK_BUF] applies PATCH to OLD and writes the result; exit 0 when the applier says the image is whole, 1 when it
// refused the patch. Programs are checked to go once per erased 16-byte unit, inside the output.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fota/fota_delta.h"

#define UNIT	8192u
#define QW	16u
#define MAX	(2u * 1024u * 1024u)

typedef struct {
	uint8_t *mem;
	uint8_t *used;
	uint32_t size;
	bool erased_only;	// the output: programs only into erased units
} sim_t;

static int broken;

static bool rd(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	sim_t *s = ctx;
	if (off > s->size || len > s->size - off) {
		broken++;
		return false;
	}
	memcpy(dst, s->mem + off, len);
	return true;
}

static bool er(void *ctx, uint32_t off)
{
	sim_t *s = ctx;
	if (!s->erased_only || off % UNIT != 0 || off >= s->size) {
		broken++;
		return false;
	}
	memset(s->mem + off, 0xFF, UNIT);
	memset(s->used + off / QW, 0, UNIT / QW);
	return true;
}

static bool pg(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	sim_t *s = ctx;
	if (!s->erased_only || off % QW != 0 || len % QW != 0 || off > s->size || len > s->size - off) {
		broken++;
		return false;
	}
	for (uint32_t q = off / QW; q < (off + len) / QW; q++) {
		if (s->used[q]) {
			broken++;
			return false;
		}
		s->used[q] = 1;
	}
	memcpy(s->mem + off, src, len);
	return true;
}

static uint8_t *load(const char *path, uint32_t *len)
{
	FILE *f = fopen(path, "rb");
	uint8_t *b = malloc(MAX);
	if (f == NULL || b == NULL) {
		exit(2);
	}
	*len = (uint32_t)fread(b, 1, MAX, f);
	fclose(f);
	return b;
}

int main(int argc, char **argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: fotaDeltaSim OLD PATCH OUT [BLOCK_BUF]\n");
		return 2;
	}
	uint32_t old_len, patch_len;
	uint8_t *old = load(argv[1], &old_len), *patch = load(argv[2], &patch_len);
	static uint8_t out_mem[MAX], out_used[MAX / QW], dummy[1];
	memset(out_mem, 0x00, sizeof out_mem);	// not erased: the applier must erase each page before it programs
	memset(out_used, 1, sizeof out_used);
	sim_t old_s = { old, dummy, old_len, false }, in_s = { patch, dummy, patch_len, false };
	sim_t out_s = { out_mem, out_used, MAX, true };
	fota_flash_t old_f = { &old_s, old_len, UNIT, QW, rd, er, pg };
	fota_flash_t in_f = { &in_s, patch_len, UNIT, QW, rd, er, pg };
	fota_flash_t out_f = { &out_s, MAX, UNIT, QW, rd, er, pg };
	const uint32_t blk_size = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 0) : 1024u;
	uint8_t *blk = malloc(blk_size);
	static fota_delta_t d;
	d = (fota_delta_t){ .in = &in_f, .in_off = 0, .in_len = patch_len, .old = &old_f, .out = &out_f, .out_off = 0,
			   .out_max = MAX, .blk = blk, .blk_size = blk_size };
	int r = fota_delta_begin(&d) ? 0 : -1;
	while (r == 0) {
		r = fota_delta_step(&d);
	}
	if (broken) {
		fprintf(stderr, "fotaDeltaSim: %d flash rule breaks\n", broken);
		return 3;
	}
	if (r != 1) {
		return 1;
	}
	FILE *f = fopen(argv[3], "wb");
	if (f == NULL || fwrite(out_mem, 1, d.hdr.new_len, f) != d.hdr.new_len) {
		return 2;
	}
	fclose(f);
	return 0;
}

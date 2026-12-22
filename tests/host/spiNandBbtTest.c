// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A per-block bad-block substitution table over an SPI NAND (drivers/flash/spi_nand/spi_nand_bbt.c, docs/spec/spi-nand-bbt.md)
#include <stdio.h>
#include <string.h>
#include "flash/spi_nand/spi_nand_bbt.h"

#define BLOCKS	1024u	// larger than any chip under test, so no mapped block ever exceeds it

static int fails;
static uint8_t copy[SPI_NAND_BBT_COPY_LEN];

static void check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL %s\n", what);
		fails++;
	}
}

static void fresh(void)
{
	memset(copy, 0xFF, sizeof copy);
	copy[0x1F4] = 0x55;
	copy[0x1F6] = 0;
	copy[0x1F7] = 0;
}

static void wr16(uint16_t off, uint16_t v)
{
	copy[off] = (uint8_t)v;
	copy[off + 1u] = (uint8_t)(v >> 8);
}

// Lists bad block b, replaced by r, as entry i (and raises the count to i+1 if it isn't already higher)
static void entry(uint16_t i, uint16_t b, uint16_t r)
{
	wr16((uint16_t)(2u * i), b);
	wr16((uint16_t)(0x0FAu + 2u * i), r);
	uint16_t n = (uint16_t)(copy[0x1F6] | copy[0x1F7] << 8);
	if (i + 1u > n) {
		wr16(0x1F6, (uint16_t)(i + 1u));
	}
}

static uint32_t map(uint32_t addr)
{
	uint32_t p = 0xFFFFFFFFu;
	return spi_nand_bbt_map(copy, BLOCKS, addr, &p) ? p : 0xFFFFFFFFu;
}

// A fake block 0: COPIES slots of COPY_LEN bytes, each either "fresh" copy data or left erased (0xFF, unwritten)
static uint8_t block0[SPI_NAND_BBT_COPIES][SPI_NAND_BBT_COPY_LEN];
static unsigned block0_copies;	// how many slots at the front are set up (the rest answer as erased)
static bool block0_fail_at;	// an address at or past this one fails the read, as a bus/NAND error
static uint32_t block0_fail_from = 0xFFFFFFFFu;

static bool block0_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
	(void)ctx;
	if (block0_fail_at && addr >= block0_fail_from) {
		return false;
	}
	for (uint32_t i = 0; i < len; i++) {
		uint32_t a = addr + i;
		uint32_t slot = a / SPI_NAND_BBT_COPY_STEP;
		uint32_t off = a % SPI_NAND_BBT_COPY_STEP;
		((uint8_t *)buf)[i] = slot < block0_copies && off < SPI_NAND_BBT_COPY_LEN ? block0[slot][off] : 0xFFu;
	}
	return true;
}

static void block0_reset(void)
{
	memset(block0, 0xFF, sizeof block0);
	block0_copies = 0;
	block0_fail_at = false;
	block0_fail_from = 0xFFFFFFFFu;
}

// Writes a fresh, empty copy into slot k, returning it so the caller can add entries with entry() into "copy" and
// then commit it with slot_commit()
static void slot_fresh(unsigned k)
{
	memset(block0[k], 0xFF, SPI_NAND_BBT_COPY_LEN);
	block0[k][0x1F4] = 0x55;
	block0[k][0x1F6] = 0;
	block0[k][0x1F7] = 0;
	if (k + 1u > block0_copies) {
		block0_copies = k + 1u;
	}
}

int main(void)
{
	// No bad blocks: an address maps to its own block
	fresh();
	check(map(0x02F60000u) == 0x02F60000u, "no table entries, address unchanged");
	check(map(0x0002F60Au) == 0x0002F60Au, "the offset within the block is kept");
	// Example entries: block 3 replaced by 384, block 768 by 385
	entry(0, 3, 384);
	entry(1, 768, 385);
	check(map(0x02F60000u) == 0x02F60000u, "calibration's own blocks (378, 379) aren't listed");
	check(map(3u << 17) == (384u << 17), "a listed block maps to its replacement");
	check(map((3u << 17) | 0x123u) == ((384u << 17) | 0x123u), "the offset survives the substitution");
	check(map(768u << 17) == (385u << 17), "the second entry");

	// A copy that was never written: no table, don't guess
	fresh();
	copy[0x1F4] = 0xFFu;
	check(map(0x02F60000u) == 0xFFFFFFFFu, "an unwritten copy is refused");

	// A torn or erased count field is rejected outright, not clamped
	fresh();
	wr16(0x1F6, 126);
	check(map(0x02F60000u) == 0xFFFFFFFFu, "a count over 125 is refused");
	fresh();
	wr16(0x1F6, 0xFFFFu);
	check(map(0x02F60000u) == 0xFFFFFFFFu, "an erased (0xFFFF) count is refused");

	// The boundary: exactly 125 entries is valid, and the 125th (index 124) is used
	fresh();
	wr16(0x1F6, 125);
	wr16((uint16_t)(2u * 124u), 500);
	wr16((uint16_t)(0x0FAu + 2u * 124u), 600);
	check(map(500u << 17) == (600u << 17), "entry 124 (the 125th) is read");

	// The byte right after the count (0x1F7) is not part of it: garbage there doesn't inflate the count past 125
	fresh();
	entry(0, 3, 384);
	copy[0x1F7] = 0xAAu;
	check(map(3u << 17) == (384u << 17), "garbage at 0x1F7 doesn't affect the count");

	// An entry at or past the declared count is ignored, even though its slot holds data
	fresh();
	entry(0, 3, 384);
	wr16((uint16_t)(2u * 1u), 768);		// entry 1's slot is filled in...
	wr16((uint16_t)(0x0FAu + 2u * 1u), 385u);
	// ...but the count (set by entry(0, ...)) stays at 1
	check(map(768u << 17) == (768u << 17), "an entry past count is ignored");

	// A corrupt or out-of-range replacement block is refused rather than mapped past the chip
	fresh();
	entry(0, 3, 0xFFFFu);
	check(map(3u << 17) == 0xFFFFFFFFu, "a replacement of 0xFFFF is refused");
	fresh();
	entry(0, 3, (uint16_t)BLOCKS);
	check(map(3u << 17) == 0xFFFFFFFFu, "a replacement past the chip's own block count is refused");

	// NULL physical: refused, not a crash
	fresh();
	check(!spi_nand_bbt_map(copy, BLOCKS, 0x02F60000u, NULL), "a NULL physical pointer is refused");

	// spi_nand_bbt_load(): the multi-copy selection over physical block 0
	block0_reset();
	slot_fresh(0);
	check(spi_nand_bbt_load(block0_read, NULL, copy), "copy 0 alone is found");
	check(map(0x02F60000u) == 0x02F60000u, "copy 0's (empty) table is the one loaded");

	block0_reset();
	slot_fresh(0);
	slot_fresh(1);
	entry(0, 3, 384);			// written into "copy", not into block0[1]; redo it on the real slot
	memcpy(block0[1], copy, SPI_NAND_BBT_COPY_LEN);
	slot_fresh(2);				// copy 2 unwritten: the scan stops there
	block0[2][0x1F4] = 0xFFu;
	check(spi_nand_bbt_load(block0_read, NULL, copy), "the last written copy (1) is found");
	check(map(3u << 17) == (384u << 17), "copy 1's table is the one loaded, not copy 0's empty one");

	block0_reset();
	check(!spi_nand_bbt_load(block0_read, NULL, copy), "copy 0 unwritten: no table at all");

	// A read failure partway through the scan fails outright, rather than keep the last good copy
	block0_reset();
	slot_fresh(0);
	slot_fresh(1);
	block0_fail_at = true;
	block0_fail_from = 2u * SPI_NAND_BBT_COPY_STEP;
	check(!spi_nand_bbt_load(block0_read, NULL, copy), "a bus error during the scan is not a stale copy 1");

	// spi_nand_bbt_find() + spi_nand_bbt_map_at(): the same mapping, without ever holding a whole copy (a board too
	// RAM-tight for SPI_NAND_BBT_COPY_LEN bytes, e.g. the AnyTone mobile family)
	block0_reset();
	slot_fresh(0);
	slot_fresh(1);
	entry(0, 3, 384);
	entry(1, 768, 385);
	memcpy(block0[1], copy, SPI_NAND_BBT_COPY_LEN);
	{
		uint32_t slot = 0xFFFFFFFFu, p = 0xFFFFFFFFu;
		check(spi_nand_bbt_find(block0_read, NULL, &slot) && slot == 1u, "find() picks the last written copy");
		check(spi_nand_bbt_map_at(block0_read, NULL, slot, BLOCKS, 0x02F60000u, &p) && p == 0x02F60000u,
		      "map_at(): calibration's own block, unmapped");
		check(spi_nand_bbt_map_at(block0_read, NULL, slot, BLOCKS, 3u << 17, &p) && p == (384u << 17),
		      "map_at(): a listed block maps to its replacement");
		check(spi_nand_bbt_map_at(block0_read, NULL, slot, BLOCKS, (3u << 17) | 0x123u, &p) &&
		      p == ((384u << 17) | 0x123u), "map_at(): the offset survives the substitution");
		check(spi_nand_bbt_map_at(block0_read, NULL, slot, BLOCKS, 768u << 17, &p) && p == (385u << 17),
		      "map_at(): the second entry");
		check(!spi_nand_bbt_map_at(block0_read, NULL, slot, BLOCKS, 0x02F60000u, NULL),
		      "map_at(): a NULL physical pointer is refused");
	}
	// map_at(): the same 0x1F7-is-not-the-count check, over the one-byte-at-a-time read path
	block0_reset();
	slot_fresh(0);
	entry(0, 3, 384);
	copy[0x1F7] = 0xAAu;
	memcpy(block0[0], copy, SPI_NAND_BBT_COPY_LEN);
	{
		uint32_t slot = 0xFFFFFFFFu, p = 0xFFFFFFFFu;
		check(spi_nand_bbt_find(block0_read, NULL, &slot), "find(): the copy is written");
		check(spi_nand_bbt_map_at(block0_read, NULL, slot, BLOCKS, 3u << 17, &p) && p == (384u << 17),
		      "map_at(): garbage at 0x1F7 doesn't affect the count");
	}
	// reserved_at(): a listed block and its replacement are never RadioFoundry's; any other block is
	{
		bool r = false;
		check(spi_nand_bbt_reserved_at(block0_read, NULL, 0, 3, &r) && r, "reserved_at(): the listed bad block");
		check(spi_nand_bbt_reserved_at(block0_read, NULL, 0, 384, &r) && r, "reserved_at(): its replacement");
		check(spi_nand_bbt_reserved_at(block0_read, NULL, 0, 4, &r) && !r, "reserved_at(): an unlisted block");
		block0[0][0x1F6] = 0xFFu;
		check(!spi_nand_bbt_reserved_at(block0_read, NULL, 0, 3, &r), "reserved_at(): an erased count is refused");
	}
	block0_reset();
	{
		uint32_t slot = 0xFFFFFFFFu;
		check(!spi_nand_bbt_find(block0_read, NULL, &slot), "find(): copy 0 unwritten, no table at all");
	}
	// A corrupt count or an out-of-range replacement is refused the same way as spi_nand_bbt_map()
	block0_reset();
	slot_fresh(0);
	wr16(0x1F6, 0xFFFFu);
	memcpy(block0[0], copy, SPI_NAND_BBT_COPY_LEN);
	{
		uint32_t slot = 0xFFFFFFFFu, p;
		check(spi_nand_bbt_find(block0_read, NULL, &slot),
		      "find(): the copy itself is written, count aside");
		check(!spi_nand_bbt_map_at(block0_read, NULL, slot, BLOCKS, 0x02F60000u, &p),
		      "map_at(): an erased (0xFFFF) count is refused");
	}
	block0_reset();
	slot_fresh(0);
	entry(0, 3, (uint16_t)BLOCKS);
	memcpy(block0[0], copy, SPI_NAND_BBT_COPY_LEN);
	{
		uint32_t slot = 0xFFFFFFFFu, p;
		(void)spi_nand_bbt_find(block0_read, NULL, &slot);
		check(!spi_nand_bbt_map_at(block0_read, NULL, slot, BLOCKS, 3u << 17, &p),
		      "map_at(): a replacement past the chip's own block count is refused");
	}

	if (fails) {
		printf("spiNandBbtTest: %d failures\n", fails);
		return 1;
	}
	printf("spiNandBbtTest: all passed\n");
	return 0;
}

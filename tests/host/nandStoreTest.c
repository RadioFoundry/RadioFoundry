// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// drivers/flash/nand_store: one simulated SPI NAND, its write window split into the ID database's range, the sector
// layer and a range of the board's own (nand_store_span_t). Ranges that cross either edge of the ID database's range
// land in the right layer at the right address, erases and replaces go to the layer that owns the sector, the range
// failing to mount leaves the sector layer working and moves openfw_end back, the mount waits for board.flash->init
// (late_init), the sector layer stops at sector_blocks, and every chip access holds the mutex.
#include <stdio.h>
#include <string.h>
#include "flash/nand_store/nand_store.h"
#include "flash/spi_nand/spi_nand_lut.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// --- The RTOS, the clock and the watchdog as nand_store uses them ---

static int depth, max_depth;
static int mutex;

SemaphoreHandle_t xSemaphoreCreateRecursiveMutexStatic(StaticSemaphore_t *buf)
{
	(void)buf;
	return &mutex;
}

int xSemaphoreTakeRecursive(SemaphoreHandle_t m, TickType_t wait)
{
	(void)m;
	(void)wait;
	if (++depth > max_depth) {
		max_depth = depth;
	}
	return 1;
}

int xSemaphoreGiveRecursive(SemaphoreHandle_t m)
{
	(void)m;
	depth--;
	return 1;
}

int xTaskGetSchedulerState(void)
{
	return taskSCHEDULER_RUNNING;
}

void vTaskDelay(TickType_t ticks)
{
	(void)ticks;
}

uint32_t hal_millis(void)
{
	static uint32_t t;
	return t += 7u;
}

void watchdog_kick(uint32_t now_ms)
{
	(void)now_ms;
}

// --- The chip: pages programmed once, blocks erased whole, writes only in the window ---

#define PAGE		4096u
#define SPARE		64u
#define RAW		(PAGE + SPARE)
#define PPB		16u
#define BLOCKS		26u
#define FIRST		2u		// the window's first block: blocks 0-1 and 24-25 are the radio's own
#define EXT_BLOCKS	6u
#define LBLOCKS		4u
#define SEC_BLOCKS	12u
#define SPAN_FIRST	(FIRST + EXT_BLOCKS + SEC_BLOCKS + 1u)	// one block kept between, then the board's range
#define SPAN_BLOCKS	3u
#define WINDOW		(SPAN_FIRST + SPAN_BLOCKS - FIRST)
#define SECTORS		16u
#define EXT		(8u * NAND_SECTORS_SECTOR)	// the ID database's range sits after the sector layer's first 8 sectors

// How block 0 reads: as it is, not at all, with ECC errors (spi_nand_read_any passes the data on), its table's
// marks and count only, or its first copy only
enum { B0_OK, B0_DEAD, B0_ECC, B0_NO_ENTRIES, B0_FIRST_COPY };

static bool tolerant;			// inside spi_nand_read_any
static int b0_reads = -1;		// >= 0: reads of block 0 that still succeed, then each fails

static struct {
	bool present;
	uint8_t block0;
	uint8_t data[BLOCKS * PPB][RAW];
	bool programmed[BLOCKS * PPB];
	unsigned unlocked;		// accesses without the mutex
	unsigned outside;		// programs and erases outside the window
} chip;

static void chip_create(void)
{
	memset(&chip, 0, sizeof(chip));
	chip.present = true;
	chip.block0 = B0_OK;
	memset(chip.data, 0xFF, sizeof(chip.data));
}

static void held(void)
{
	if (depth == 0) {
		chip.unlocked++;
	}
}

static bool in_window(const spi_nand_t *n, uint32_t block)
{
	bool in = block >= n->write_first && block < (uint32_t)n->write_first + n->write_blocks;
	if (!in) {
		chip.outside++;
	}
	return in;
}

bool spi_nand_probe(spi_nand_t *n)
{
	held();
	n->manufacturer = 0x98;
	n->device = 0xCD;
	n->cached = SPI_NAND_NO_PAGE;
	return chip.present;
}

void spi_nand_fit(spi_nand_t *n)
{
	(void)n;
}

static uint32_t fail_page = UINT32_MAX;	// a page whose reads fail (an uncorrectable ECC error)

bool spi_nand_read_page(spi_nand_t *n, uint32_t page, uint16_t column, void *buf, uint32_t len)
{
	(void)n;
	held();
	if (page >= BLOCKS * PPB || column + len > RAW || page == fail_page) {
		return false;
	}
	if (page < PPB && b0_reads >= 0 && b0_reads-- == 0) {
		b0_reads = 0;
		return false;
	}
	if (page < PPB && (chip.block0 == B0_DEAD || (chip.block0 == B0_ECC && !tolerant) ||
			   (chip.block0 == B0_NO_ENTRIES && column % 0x400u < 0x1F4u) ||
			   (chip.block0 == B0_FIRST_COPY && page * PAGE + column + len > 0x400u))) {
		return false;
	}
	memcpy(buf, &chip.data[page][column], len);
	return true;
}

bool spi_nand_read(spi_nand_t *n, uint32_t addr, void *buf, uint32_t len)
{
	uint8_t *p = buf;
	while (len > 0) {
		uint32_t col = addr % PAGE, k = PAGE - col < len ? PAGE - col : len;
		if (!spi_nand_read_page(n, addr / PAGE, (uint16_t)col, p, k)) {
			return false;
		}
		addr += k;
		p += k;
		len -= k;
	}
	return true;
}

bool spi_nand_read_any(spi_nand_t *n, uint32_t addr, void *buf, uint32_t len, uint32_t *ecc_failed)
{
	if (ecc_failed != NULL) {
		*ecc_failed = 0;
	}
	tolerant = true;
	bool ok = spi_nand_read(n, addr, buf, len);
	tolerant = false;
	return ok;
}

bool spi_nand_block_bad(spi_nand_t *n, uint32_t block, bool *bad)
{
	(void)n;
	held();
	*bad = false;
	return block < BLOCKS;
}

spi_nand_result_t spi_nand_mark_bad(spi_nand_t *n, uint32_t block)
{
	held();
	return in_window(n, block) ? SPI_NAND_DONE : SPI_NAND_ERROR;
}

spi_nand_result_t spi_nand_program(spi_nand_t *n, uint32_t page, uint32_t src, const spi_nand_chunk_t *chunks, unsigned cnt)
{
	uint8_t buf[RAW];
	held();
	if (page >= BLOCKS * PPB || !in_window(n, page / PPB) || chip.programmed[page]) {
		return SPI_NAND_ERROR;
	}
	if (src != SPI_NAND_NO_PAGE) {
		memcpy(buf, chip.data[src], RAW);
	} else {
		memset(buf, 0xFF, RAW);
	}
	for (unsigned i = 0; i < cnt; i++) {
		memcpy(&buf[chunks[i].column], chunks[i].data, chunks[i].len);
	}
	memcpy(chip.data[page], buf, RAW);
	chip.programmed[page] = true;
	return SPI_NAND_DONE;
}

spi_nand_result_t spi_nand_erase(spi_nand_t *n, uint32_t block)
{
	held();
	if (block >= BLOCKS || !in_window(n, block)) {
		return SPI_NAND_ERROR;
	}
	memset(chip.data[block * PPB], 0xFF, PPB * RAW);
	memset(&chip.programmed[block * PPB], 0, PPB);
	return SPI_NAND_DONE;
}

// --- The board's side ---

static spi_nand_t nand = {
	.page_size = PAGE,
	.spare_size = SPARE,
	.pages_per_block = PPB,
	.blocks = BLOCKS,
	.write_first = FIRST,
	.write_blocks = WINDOW,
};
static const hal_flash_map_t map = { .openfw_end = 0x7FFFFFFFu };
static uint16_t sec_map[SECTORS];
// write_blocks entries, as nand_store.h asks: a sector_blocks of 0 takes the rest of the window
static uint8_t sec_live[WINDOW], sec_flags[WINDOW];
static uint32_t sec_order[WINDOW];
static uint16_t ext_map[LBLOCKS];
static uint8_t ext_flags[EXT_BLOCKS];
static nand_store_cfg_t cfg = {
	.nand = &nand,
	.map = &map,
	.sectors = SECTORS,
	.sector_blocks = SEC_BLOCKS,
	.sector_map = sec_map,
	.block_live = sec_live,
	.block_flags = sec_flags,
	.block_order = sec_order,
	.ext_blocks = EXT_BLOCKS,
	.ext_logical = LBLOCKS,
	.ext_addr = EXT,
	.ext_map = ext_map,
	.ext_flags = ext_flags,
};

#define EXT_SIZE	(LBLOCKS * PPB * PAGE)

// The board's probe, then core/app's late mount
static bool mount(void)
{
	nand_store_flash.size = 0;
	if (!nand_store_init(&cfg)) {
		return false;
	}
	return nand_store_flash.init();
}

static void fill(uint8_t *buf, uint32_t len, uint32_t seed)
{
	for (uint32_t i = 0; i < len; i++) {
		buf[i] = (uint8_t)(seed + i * 7u + (i >> 8));
	}
}

// The first page of a range's block holding data: where a layer put a write
static bool block_used(uint32_t first, uint32_t count)
{
	for (uint32_t b = first; b < first + count; b++) {
		if (chip.programmed[b * PPB]) {
			return true;
		}
	}
	return false;
}

static uint8_t a[3 * NAND_SECTORS_SECTOR], b[3 * NAND_SECTORS_SECTOR];

static void test_late_mount(void)
{
	chip_create();
	CHECK(nand_store_flash.late_init);
	nand_store_flash.size = 0;
	CHECK(nand_store_init(&cfg));
	CHECK(nand_store_flash.size == 0);		// the probe alone mounts nothing
	CHECK(nand_store_flash.init());
	CHECK(nand_store_flash.size == SECTORS * NAND_SECTORS_SECTOR + EXT_SIZE);
	CHECK(nand_store_flash.map->openfw_end == 0x7FFFFFFFu);
	CHECK(nand_store_flash.jedec != NULL && nand_store_flash.jedec() == 0x9800CDu);
	CHECK(depth == 0 && chip.unlocked == 0);
}

static void test_composite(void)
{
	chip_create();
	CHECK(mount());

	// Across the ID database's start: the first half in sector 7, the rest at its address 0
	fill(a, 2 * NAND_SECTORS_SECTOR, 1);
	CHECK(nand_store_flash.write(EXT - NAND_SECTORS_SECTOR, a, 2 * NAND_SECTORS_SECTOR));
	memset(b, 0, sizeof(b));
	CHECK(nand_store_flash.read(EXT - NAND_SECTORS_SECTOR, b, 2 * NAND_SECTORS_SECTOR));
	CHECK(memcmp(a, b, 2 * NAND_SECTORS_SECTOR) == 0);

	// Across its end: its last sector, then the sector layer's sector 8
	uint32_t end = EXT + EXT_SIZE;
	fill(a, 2 * NAND_SECTORS_SECTOR, 2);
	CHECK(nand_store_flash.write(end - NAND_SECTORS_SECTOR, a, 2 * NAND_SECTORS_SECTOR));
	CHECK(nand_store_flash.read(end - NAND_SECTORS_SECTOR, b, 2 * NAND_SECTORS_SECTOR));
	CHECK(memcmp(a, b, 2 * NAND_SECTORS_SECTOR) == 0);

	// One read over the whole range plus a sector each side: three pieces
	static uint8_t whole[2 * NAND_SECTORS_SECTOR + EXT_SIZE];
	CHECK(nand_store_flash.read(EXT - NAND_SECTORS_SECTOR, whole, sizeof(whole)));
	fill(a, 2 * NAND_SECTORS_SECTOR, 1);
	CHECK(memcmp(whole, a, 2 * NAND_SECTORS_SECTOR) == 0);
	fill(a, 2 * NAND_SECTORS_SECTOR, 2);
	CHECK(memcmp(whole + EXT_SIZE, a, 2 * NAND_SECTORS_SECTOR) == 0);

	// Each layer wrote its own blocks, nothing past the sector layer's sector_blocks
	CHECK(block_used(FIRST, EXT_BLOCKS));
	CHECK(block_used(FIRST + EXT_BLOCKS, SEC_BLOCKS));
	CHECK(!block_used(FIRST + EXT_BLOCKS + SEC_BLOCKS, WINDOW - EXT_BLOCKS - SEC_BLOCKS));

	// Erase and replace go to the layer that owns the sector
	CHECK(nand_store_flash.erase(EXT));
	CHECK(nand_store_flash.read(EXT, b, NAND_SECTORS_SECTOR));
	bool blank = true;
	for (uint32_t i = 0; i < NAND_SECTORS_SECTOR; i++) {
		blank = blank && b[i] == 0xFF;
	}
	CHECK(blank);
	CHECK(nand_store_flash.read(EXT - NAND_SECTORS_SECTOR, b, NAND_SECTORS_SECTOR));
	fill(a, NAND_SECTORS_SECTOR, 1);
	CHECK(memcmp(a, b, NAND_SECTORS_SECTOR) == 0);	// sector 7 untouched by the range's erase
	fill(a, NAND_SECTORS_SECTOR, 3);
	CHECK(nand_store_flash.replace(end, a));
	fill(a, NAND_SECTORS_SECTOR, 4);
	CHECK(nand_store_flash.replace(EXT + NAND_SECTORS_SECTOR, a));
	CHECK(nand_store_flash.sync());

	// Past the device: refused
	CHECK(!nand_store_flash.read(nand_store_flash.size, b, 1));

	// What was written survives a remount
	CHECK(mount());
	CHECK(nand_store_flash.read(EXT + NAND_SECTORS_SECTOR, b, NAND_SECTORS_SECTOR));
	CHECK(memcmp(a, b, NAND_SECTORS_SECTOR) == 0);
	fill(a, NAND_SECTORS_SECTOR, 3);
	CHECK(nand_store_flash.read(end, b, NAND_SECTORS_SECTOR));
	CHECK(memcmp(a, b, NAND_SECTORS_SECTOR) == 0);

	nand_sectors_stats_t ss;
	nand_blocks_stats_t bs;
	nand_store_stats(&ss);
	nand_store_ext_stats(&bs);
	CHECK(ss.sectors_used > 0 && bs.blocks_used > 0);
	CHECK(depth == 0 && max_depth >= 1 && chip.unlocked == 0 && chip.outside == 0);
}

static void test_ext_fallback(void)
{
	// Foreign data in the ID database's range: the sector layer mounts, the range refuses, openfw_end moves back to it
	chip_create();
	memset(chip.data[FIRST * PPB], 0x5A, PAGE);
	chip.programmed[FIRST * PPB] = true;
	CHECK(mount());
	CHECK(nand_store_flash.map->openfw_end == EXT);
	CHECK(nand_store_flash.size == SECTORS * NAND_SECTORS_SECTOR + EXT_SIZE);	// the addresses above it stay
	CHECK(map.openfw_end == 0x7FFFFFFFu);		// the board's own map stays as it is
	fill(a, NAND_SECTORS_SECTOR, 5);
	CHECK(nand_store_flash.write(0, a, NAND_SECTORS_SECTOR));
	CHECK(nand_store_flash.read(0, b, NAND_SECTORS_SECTOR));
	CHECK(memcmp(a, b, NAND_SECTORS_SECTOR) == 0);
	CHECK(!nand_store_flash.read(EXT, b, NAND_SECTORS_SECTOR));
	CHECK(!nand_store_flash.write(EXT, a, NAND_SECTORS_SECTOR));
	CHECK(!nand_store_flash.erase(EXT));
	CHECK(chip.data[FIRST * PPB][0] == 0x5A);	// the foreign data untouched
	CHECK(nand_store_flash.write(EXT + EXT_SIZE, a, NAND_SECTORS_SECTOR));	// above the range: still works
	CHECK(depth == 0);
}

// The board's own range on the shared mutex: a block layer of its own, its pages in its blocks only
static nand_store_span_t span = { .first = SPAN_FIRST, .blocks = SPAN_BLOCKS };
static const nand_dev_t span_dev = {
	.ctx = &span,
	.pages_per_block = PPB,
	.blocks = SPAN_BLOCKS,
	.spare_size = SPARE,
	.page_size = PAGE,
	NAND_STORE_DEV_OPS,
};

static void test_span(void)
{
	chip_create();
	CHECK(mount());
	uint16_t m[2];
	uint8_t f[SPAN_BLOCKS];
	nand_blocks_t nb = { .dev = &span_dev, .blocks = 2, .map = m, .flags = f };
	CHECK(nand_blocks_mount(&nb));
	fill(a, NAND_SECTORS_SECTOR, 6);
	CHECK(nand_blocks_write(&nb, 0, a, NAND_SECTORS_SECTOR));
	CHECK(nand_blocks_sync(&nb));
	CHECK(block_used(SPAN_FIRST, SPAN_BLOCKS));
	CHECK(!block_used(FIRST + EXT_BLOCKS + SEC_BLOCKS, 1));	// the block kept between stays blank
	CHECK(nand_blocks_read(&nb, 0, b, NAND_SECTORS_SECTOR));
	CHECK(memcmp(a, b, NAND_SECTORS_SECTOR) == 0);
	// Past the span: refused before the chip sees it
	CHECK(nand_store_dev_erase(&span, SPAN_BLOCKS) == NAND_ERROR);
	CHECK(depth == 0 && chip.unlocked == 0 && chip.outside == 0);
}

// A chip with a bad-block table in block 0 (spi-nand-bbt.md, 128 KB table blocks: two of this chip's): reads at a byte
// address go through it, and the blocks it lists, bad or spare, are bad to every range
static void test_bbt(void)
{
	chip_create();
	uint8_t *t = chip.data[0];
	t[0x1F4] = 0x55;
	t[0x1F6] = 1;
	t[0x1F7] = 0x01;			// the byte after the count isn't part of it
	t[0] = 11;				// table block 11 (chip blocks 22-23, in the span) is bad...
	t[1] = 0;
	t[0x0FA] = 12;				// ...its data moved to table block 12 (chip blocks 24-25, the radio's own)
	t[0x0FB] = 0;
	chip.data[24 * PPB][5] = 0xA5;
	cfg.bbt = true;
	CHECK(mount());
	CHECK(nand_store_read((11u << 17) + 5u, b, 1) && b[0] == 0xA5);
	CHECK(nand_store_read_any((11u << 17) + 5u, b, 1, NULL) && b[0] == 0xA5);
	bool bad = true;
	CHECK(nand_store_dev_block_bad(&span, 0, &bad) && !bad);	// chip block 21
	CHECK(nand_store_dev_block_bad(&span, 1, &bad) && bad);		// 22: listed as bad
	CHECK(nand_store_dev_block_bad(&span, 2, &bad) && bad);		// 23: the same table block
	// No table: addresses as given, nothing reserved
	chip_create();
	chip.data[11u * 2u * PPB][5] = 0x5A;
	CHECK(mount());
	CHECK(nand_store_read((11u << 17) + 5u, b, 1) && b[0] == 0x5A);
	CHECK(nand_store_dev_block_bad(&span, 1, &bad) && !bad);
	cfg.bbt = false;
	CHECK(depth == 0 && chip.unlocked == 0);
}

// Refused: nothing mounted, every call fails, no block of any range vouched for, and the chip as it was
static void expect_bbt_refused(const char *what)
{
	static uint8_t before[BLOCKS * PPB][RAW];
	bool bad = false;
	memcpy(before, chip.data, sizeof(before));
	int was = failures;
	CHECK(!nand_store_mount() && nand_store_flash.size == 0);
	nand_sectors_stats_t ss;
	nand_blocks_stats_t bs;
	nand_store_stats(&ss);
	nand_store_ext_stats(&bs);
	CHECK(ss.status == NAND_SECTORS_UNMOUNTED && bs.status == NAND_BLOCKS_UNMOUNTED);	// not an earlier mount's
	CHECK(!nand_store_flash.read(0, b, 16) && !nand_store_flash.write(0, a, 16));
	CHECK(!nand_store_flash.replace(0, a) && !nand_store_flash.replace(EXT, a));
	CHECK(!nand_store_dev_block_bad(&span, 0, &bad));
	CHECK(!nand_store_dev_block_bad(&span, 1, &bad));	// chip block 22, which the test's table lists
	uint16_t m[2];
	uint8_t f[SPAN_BLOCKS];
	nand_blocks_t nb = { .dev = &span_dev, .blocks = 2, .map = m, .flags = f };
	(void)nand_blocks_mount(&nb);		// a range of the board's own: nothing written there either
	CHECK(!nand_blocks_write(&nb, 0, a, NAND_SECTORS_SECTOR));
	CHECK(memcmp(before, chip.data, sizeof(before)) == 0);
	if (failures != was) {
		printf("  the table: %s\n", what);
	}
}

// A table on the chip that can't be read: a block it lists could be in any range, so the storage doesn't mount until
// it can. A chip with no table mounts, and so does a board that doesn't name one
static void test_bbt_unreadable(void)
{
	bool bad = false;
	chip_create();
	uint8_t *t = chip.data[0];
	t[0x1F4] = 0x55;
	t[0x1F6] = 1;
	t[0] = 11;				// table block 11 (chip blocks 22-23, in the span)
	t[1] = 0;
	t[0x0FA] = 12;
	t[0x0FB] = 0;
	cfg.bbt = true;
	CHECK(mount());
	fill(a, NAND_SECTORS_SECTOR, 7);
	CHECK(nand_store_flash.replace(0, a));

	// A start with a block 0 that can't give the table: refused each time
	CHECK(nand_store_init(&cfg));		// forgets the table found
	chip.block0 = B0_DEAD;
	expect_bbt_refused("block 0 doesn't answer");
	chip.block0 = B0_FIRST_COPY;		// before a table is found, which the store keeps
	expect_bbt_refused("its first copy reads, the next copy's mark doesn't");
	chip.block0 = B0_NO_ENTRIES;
	expect_bbt_refused("its mark reads, its entries don't");
	chip.block0 = B0_OK;
	t[0x1F6] = 0xFF;
	expect_bbt_refused("a corrupt entry count");
	t[0x1F6] = 1;

	// Readable again: the next mount takes it, with what was stored
	CHECK(nand_store_mount());
	CHECK(nand_store_flash.read(0, b, NAND_SECTORS_SECTOR) && memcmp(a, b, NAND_SECTORS_SECTOR) == 0);

	// An ECC error on a marked table's page: the table is used as it reads, so the storage still mounts
	CHECK(nand_store_init(&cfg));
	chip.block0 = B0_ECC;
	CHECK(nand_store_mount());
	CHECK(nand_store_flash.read(0, b, NAND_SECTORS_SECTOR) && memcmp(a, b, NAND_SECTORS_SECTOR) == 0);
	CHECK(nand_store_dev_block_bad(&span, 1, &bad) && bad);
	chip.block0 = B0_OK;

	// No mark, but the page has an ECC error: that could be a damaged mark, so it doesn't say there is no table
	chip_create();
	CHECK(nand_store_init(&cfg));
	chip.block0 = B0_ECC;
	expect_bbt_refused("an unmarked first copy with an ECC error");
	chip.block0 = B0_OK;
	CHECK(nand_store_mount());		// read clean and unmarked: no table

	cfg.bbt = false;
	chip_create();
	chip.block0 = B0_DEAD;
	CHECK(mount());
	chip.block0 = B0_OK;
	CHECK(depth == 0 && chip.unlocked == 0 && chip.outside == 0);
}

// The table reads at the mount's first look, then a lookup for one block fails, at each read of the mount in turn: the
// mount fails with nothing programmed or erased, and the update's range is refused too (nand_store_writable). The next
// mount that reads the table finds what was stored
static void test_bbt_lookup_fails(void)
{
	static uint8_t before[BLOCKS * PPB][RAW];
	chip_create();
	uint8_t *t = chip.data[0];
	t[0x1F4] = 0x55;
	t[0x1F6] = 1;
	t[0] = 11;
	t[1] = 0;
	t[0x0FA] = 12;
	t[0x0FB] = 0;
	cfg.bbt = true;
	CHECK(mount());
	fill(a, NAND_SECTORS_SECTOR, 9);
	CHECK(nand_store_flash.replace(0, a) && nand_store_flash.replace(EXT, a) && nand_store_flash.sync());
	unsigned refused = 0, changed = 0, writable = 0;
	for (int n = 0;; n++) {
		CHECK(nand_store_init(&cfg));	// forgets the table found
		memcpy(before, chip.data, sizeof(before));
		b0_reads = n;
		bool up = nand_store_mount();
		b0_reads = -1;
		if (up) {
			break;
		}
		refused++;
		changed += memcmp(before, chip.data, sizeof(before)) != 0;
		writable += nand_store_writable();
		CHECK(n < 1000);
		if (n >= 1000) {
			break;
		}
	}
	printf("  a table lookup that fails during a mount: %u mounts refused, %u changed the chip, %u left writable\n",
	       refused, changed, writable);
	CHECK(refused > 2 && changed == 0 && writable == 0);
	CHECK(nand_store_writable());
	CHECK(nand_store_flash.read(0, b, NAND_SECTORS_SECTOR) && memcmp(a, b, NAND_SECTORS_SECTOR) == 0);
	CHECK(nand_store_flash.read(EXT, b, NAND_SECTORS_SECTOR) && memcmp(a, b, NAND_SECTORS_SECTOR) == 0);
	cfg.bbt = false;
	CHECK(depth == 0 && chip.unlocked == 0 && chip.outside == 0);
}

// Foreign data in the block range combined with a later table lookup failure: the mount fails without offering a
// foreign-data claim, and mark_bad is refused while bbt_failed is latched
static void test_bbt_lookup_fails_foreign_and_mark_bad(void)
{
	static uint8_t before[BLOCKS * PPB][RAW];
	chip_create();
	uint8_t *t = chip.data[0];
	t[0x1F4] = 0x55;
	t[0x1F6] = 1;
	t[0] = 11;
	t[1] = 0;
	t[0x0FA] = 12;
	t[0x0FB] = 0;
	// Foreign data in the first block of the ID database range (FIRST); the later blocks still look up the BBT
	chip.data[FIRST * PPB][0] = 0x42;
	cfg.bbt = true;
	unsigned refused = 0, false_foreign = 0, mark_changed = 0;
	for (int n = 0;; n++) {
		CHECK(nand_store_init(&cfg));
		memcpy(before, chip.data, sizeof(before));
		b0_reads = n;
		bool up = nand_store_mount();
		b0_reads = -1;
		if (up) {
			break;
		}
		refused++;
		if (nand_store_range.foreign()) {
			false_foreign++;
		}
		nand_store_dev_mark_bad(&span, 0);
		if (memcmp(before, chip.data, sizeof(before)) != 0) {
			mark_changed++;
			memcpy(chip.data, before, sizeof(before));
		}
		CHECK(n < 1000);
		if (n >= 1000) {
			break;
		}
	}
	printf("  foreign + table lookup failure: %u mounts refused, %u falsely offered claim, %u allowed mark_bad\n",
	       refused, false_foreign, mark_changed);
	CHECK(refused > 2 && false_foreign == 0 && mark_changed == 0);
	// Once every BBT lookup succeeds, the sector layer mounts and the genuine foreign block is reported
	CHECK(nand_store_writable() && nand_store_range.foreign());
	cfg.bbt = false;
	CHECK(depth == 0 && chip.unlocked == 0 && chip.outside == 0);
}

// Factory data through the factory block map (spi-nand-lut.md): block 0 never usable, so logical block L is chip
// block L + 1 plus the bad blocks below it. Without a map the address is its own only when the caller says so
static void test_lut(void)
{
	const uint32_t block = PAGE * PPB;
	chip_create();
	CHECK(mount());
	chip.data[1u * PPB][5] = 0x11;
	chip.data[3u * PPB][5] = 0x33;
	CHECK(nand_store_read_lut(block + 5u, b, 1, true) && b[0] == 0x11);	// no map: plain
	CHECK(!nand_store_read_lut(block + 5u, b, 1, false));
	fail_page = 0;						// block 0 can't be read: plain still reads
	CHECK(nand_store_read_lut(block + 5u, b, 1, true) && b[0] == 0x11);
	CHECK(!nand_store_read_lut(block + 5u, b, 1, false));
	fail_page = UINT32_MAX;
	uint8_t *t = chip.data[0];
	memcpy(t, SPI_NAND_LUT_MAGIC, 4);
	memset(t + 4, 0xFF, (BLOCKS + 7u) / 8u);
	t[4] &= (uint8_t)~(1u << 2);			// chip block 2 bad
	CHECK(nand_store_read_lut(block + 5u, b, 1, true) && b[0] == 0x33);	// logical 1: past blocks 0 and 2
	CHECK(nand_store_read_lut(block + 5u, b, 1, false) && b[0] == 0x33);
	CHECK(!nand_store_read_lut(20u * block, b, 1, true));		// in the pool: no plain read with a map
	CHECK(!nand_store_read_lut(block - 1u, b, 2, true));		// across a block
	CHECK(depth == 0 && chip.unlocked == 0);
}

static void test_no_chip(void)
{
	// Nothing answers: no mount, nothing stored, every call refused
	chip_create();
	chip.present = false;
	CHECK(!mount());
	CHECK(nand_store_flash.size == 0);
	CHECK(!nand_store_flash.init());
	CHECK(!nand_store_read(0, b, 1));
	CHECK(nand_store_dev_erase(&span, 0) == NAND_ERROR);
	CHECK(depth == 0);
}

static void test_sector_blocks_too_many(void)
{
	// A sector_blocks past the window: the store refuses to mount rather than write outside it
	chip_create();
	cfg.sector_blocks = WINDOW - EXT_BLOCKS + 1u;
	CHECK(!mount());
	CHECK(nand_store_flash.size == 0 && chip.outside == 0);
	cfg.sector_blocks = 0;				// 0: the rest of the window
	CHECK(mount());
	CHECK(nand_store_flash.size == SECTORS * NAND_SECTORS_SECTOR + EXT_SIZE);
	cfg.sector_blocks = SEC_BLOCKS;
}

int main(void)
{
	test_late_mount();
	test_composite();
	test_ext_fallback();
	test_span();
	test_bbt();
	test_bbt_unreadable();
	test_bbt_lookup_fails();
	test_bbt_lookup_fails_foreign_and_mark_bad();
	test_lut();
	test_no_chip();
	test_sector_blocks_too_many();
	printf("nandStoreTest: %s\n", failures == 0 ? "PASSED" : "FAILED");
	return failures != 0;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// One SPI NAND shared by the radio's tasks, and the core's storage in a window of its blocks (nand_store.h)
#include "nand_store.h"
#include "flash/spi_nand/spi_nand_bbt.h"
#include "flash/spi_nand/spi_nand_lut.h"
#include <string.h>
#include "hal_time.h"
#include "app/watchdog.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "app/rtos_static.h"

static const nand_store_cfg_t *cfg;
static bool ready;
static SemaphoreHandle_t lock;
static uint32_t bbt_slot;	// the chip's bad-block table (cfg->bbt): its current copy, once found
static bool bbt_found;
static bool bbt_none;		// the last mount found no table on the chip (cfg->bbt)
static bool bbt_failed;		// a table lookup failed since the last mount began: nothing is programmed or erased
#if CONFIG_NAND_STORAGE && NAND_STORE_BLOCKS
// The board's map, with openfw_end moved down to ext_addr when the ID database's range doesn't mount
static hal_flash_map_t map;
#endif

void nand_store_lock(void)
{
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTakeRecursive(lock, portMAX_DELAY);
	}
}

void nand_store_unlock(void)
{
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGiveRecursive(lock);
	}
}

bool nand_store_init(const nand_store_cfg_t *c)
{
	cfg = c;
#if CONFIG_NAND_STORAGE && NAND_STORE_BLOCKS
	if (cfg->ext_blocks != 0) {
		map = *cfg->map;
		nand_store_flash.map = &map;
	} else {
		nand_store_flash.map = cfg->map;
	}
#elif CONFIG_NAND_STORAGE
	nand_store_flash.map = cfg->small_map != NULL ? cfg->small_map : cfg->map;
#endif
	if (lock == NULL) {
		lock = RTOS_RECURSIVE_MUTEX();
	}
	nand_store_lock();
	bbt_found = false;
	ready = spi_nand_probe(cfg->nand);
	if (ready) {
		spi_nand_fit(cfg->nand);	// the size and the write window from the part fitted
	}
	nand_store_unlock();
	return ready;
}

bool nand_store_ready(void)
{
	return ready;
}

bool nand_store_writable(void)
{
	return ready && !bbt_failed && (!cfg->bbt || bbt_none || bbt_found);
}

uint16_t nand_store_id(void)
{
	return cfg == NULL ? 0 : (uint16_t)(cfg->nand->manufacturer << 8 | cfg->nand->device);
}

uint32_t nand_store_blocks(void)
{
	return ready ? cfg->nand->blocks : 0;
}

static bool bbt_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
	(void)ctx;
	return spi_nand_read_any(cfg->nand, addr, buf, len, NULL);
}

// The table's current copy (cfg->bbt). Kept once found; until then every read scans again, so a failed scan never
// stands for the boot. With no table, addresses are their own: factory data's own marks say whether it is there
static bool bbt_have(void)
{
	if (!bbt_found) {
		bbt_found = spi_nand_bbt_find(bbt_read, NULL, &bbt_slot);
	}
	return bbt_found;
}

// A read at a byte address, each block's part through the table when the board has one
static bool read_mapped(uint32_t addr, uint8_t *buf, uint32_t len, bool any, uint32_t *ecc_failed)
{
	while (len != 0) {
		uint32_t phys = addr, n = len;
		if (cfg->bbt) {
			uint32_t left = SPI_NAND_BBT_BLOCK_SIZE - (addr & (SPI_NAND_BBT_BLOCK_SIZE - 1u));
			n = left < len ? left : len;
			if (bbt_have() && !spi_nand_bbt_map_at(bbt_read, NULL, bbt_slot, cfg->nand->blocks, addr, &phys)) {
				return false;
			}
		}
		if (!(any ? spi_nand_read_any(cfg->nand, phys, buf, n, ecc_failed) : spi_nand_read(cfg->nand, phys, buf, n))) {
			return false;
		}
		addr += n;
		buf += n;
		len -= n;
	}
	return true;
}

bool nand_store_read(uint32_t addr, void *buf, uint32_t len)
{
	nand_store_lock();
	bool ok = ready && read_mapped(addr, buf, len, false, NULL);
	nand_store_unlock();
	return ok;
}

bool nand_store_read_lut(uint32_t addr, void *buf, uint32_t len, bool plain)
{
	// Static: the start-up task, where calibration loads, has a small stack
	static uint8_t table[SPI_NAND_LUT_LEN(SPI_NAND_LUT_BLOCKS_MAX)];
	nand_store_lock();
	bool ok = false;
	if (ready) {
		const uint32_t block = (uint32_t)cfg->nand->page_size * cfg->nand->pages_per_block;
		const uint32_t n = SPI_NAND_LUT_LEN(cfg->nand->blocks);
		uint32_t phys;
		if (addr % block + len <= block && n <= sizeof table) {
			bool have = read_mapped(0, table, n, false, NULL);
			if (have && spi_nand_lut_map(table, n, cfg->nand->blocks, addr / block, &phys)) {
				ok = read_mapped(phys * block + addr % block, buf, len, false, NULL);
			} else if (plain && (!have || memcmp(table, SPI_NAND_LUT_MAGIC, 4) != 0)) {
				// No map, or a block 0 that can't be read: the plain address, as before the map was known (the
				// caller checks what it finds)
				ok = read_mapped(addr, buf, len, false, NULL);
			}
		}
	}
	nand_store_unlock();
	return ok;
}

bool nand_store_read_any(uint32_t addr, void *buf, uint32_t len, uint32_t *ecc_failed)
{
	nand_store_lock();
	bool ok = ready && read_mapped(addr, buf, len, true, ecc_failed);
	nand_store_unlock();
	return ok;
}

#if CONFIG_NAND_STORAGE
// The window's ranges as the layers see them (nand_dev_t): blocks and pages from the range's first block, the range in
// ctx. The ID database's range (ext) is the window's first ext_blocks, the sector layer's the rest. The driver's write
// window refuses anything outside both as well
#define MAX_CHUNKS	2u

typedef nand_store_span_t range_t;

static range_t sectors_range;
#if NAND_STORE_BLOCKS
static range_t ext_range;
#endif

static uint32_t first_page(const range_t *r)
{
	return (uint32_t)r->first * cfg->nand->pages_per_block;
}

static uint32_t pages(const range_t *r)
{
	return (uint32_t)r->blocks * cfg->nand->pages_per_block;
}

bool nand_store_dev_read(void *ctx, uint32_t page, uint16_t column, void *buf, uint32_t len)
{
	const range_t *r = ctx;
	nand_store_lock();
	bool ok = ready && page < pages(r) && spi_nand_read_page(cfg->nand, first_page(r) + page, column, buf, len);
	nand_store_unlock();
	return ok;
}

static nand_result_t result(spi_nand_result_t r)
{
	return r == SPI_NAND_DONE ? NAND_OK : r == SPI_NAND_FAILED ? NAND_FAILED : NAND_ERROR;
}

nand_result_t nand_store_dev_program(void *ctx, uint32_t page, uint32_t src, const nand_chunk_t *chunks, unsigned n)
{
	const range_t *rg = ctx;
	spi_nand_chunk_t c[MAX_CHUNKS];
	if (!ready || bbt_failed || page >= pages(rg) || (src != NAND_SECTORS_NO_PAGE && src >= pages(rg)) || n > MAX_CHUNKS ||
	    (rg->tail_reserved != 0 &&
	     page % cfg->nand->pages_per_block >= (uint32_t)(cfg->nand->pages_per_block - rg->tail_reserved))) {
		return NAND_ERROR;
	}
	for (unsigned i = 0; i < n; i++) {
		c[i].column = chunks[i].column;
		c[i].len = chunks[i].len;
		c[i].data = chunks[i].data;
	}
	nand_store_lock();
	spi_nand_result_t r = spi_nand_program(cfg->nand, first_page(rg) + page,
					       src == NAND_SECTORS_NO_PAGE ? SPI_NAND_NO_PAGE : first_page(rg) + src, c, n);
	nand_store_unlock();
	return result(r);
}

nand_result_t nand_store_dev_erase(void *ctx, uint16_t block)
{
	const range_t *rg = ctx;
	if (!ready || bbt_failed || block >= rg->blocks) {
		return NAND_ERROR;
	}
	nand_store_lock();
	spi_nand_result_t r = spi_nand_erase(cfg->nand, (uint32_t)rg->first + block);
	nand_store_unlock();
	return result(r);
}

// Whether the chip's bad-block table lists a table block (128 KB), as bad or as a spare holding moved factory data.
// Nothing is listed on a chip the mount found without a table. False when it can't be told (a table that can't be read,
// or one with a corrupt count): then no later lookup is trusted until the next mount, and nothing is programmed or
// erased, so a mount that met it fails without writing
static bool bbt_lists(uint32_t table_block, bool *listed)
{
	*listed = false;
	if (bbt_none) {
		return true;
	}
	if (!bbt_failed && bbt_have() && spi_nand_bbt_reserved_at(bbt_read, NULL, bbt_slot, table_block, listed)) {
		return true;
	}
	bbt_failed = true;
	return false;
}

bool nand_store_dev_block_bad(void *ctx, uint16_t block, bool *bad)
{
	const range_t *rg = ctx;
	nand_store_lock();
	uint32_t phys_block = (uint32_t)rg->first + block;
	bool ok = ready && block < rg->blocks && spi_nand_block_bad(cfg->nand, phys_block, bad);
	if (ok && !*bad && cfg->bbt) {
		// A block the chip's table lists is never ours. While the table can't be read no block can be vouched for:
		// each is unreadable, so the layers leave it alone
		uint32_t at = phys_block * cfg->nand->pages_per_block * cfg->nand->page_size;
		ok = bbt_lists(at >> SPI_NAND_BBT_BLOCK_BITS, bad);
	}
	nand_store_unlock();
	return ok;
}

void nand_store_dev_mark_bad(void *ctx, uint16_t block)
{
	const range_t *rg = ctx;
	if (ready && !bbt_failed && block < rg->blocks) {
		nand_store_lock();
		spi_nand_mark_bad(cfg->nand, (uint32_t)rg->first + block);
		nand_store_unlock();
	}
}

// The layers' long loops keep the CPU with busy waits: the watchdog is fed per block or sector, and every
// DEV_BUSY_YIELD_MS of such work gives the other tasks one tick (docs/spec/watchdog.md 4)
#define DEV_BUSY_YIELD_MS	20u

void nand_store_dev_busy(void *ctx)
{
	static uint32_t last_yield;
	(void)ctx;
	uint32_t now = hal_millis();
	watchdog_kick(now);
	if (now - last_yield >= DEV_BUSY_YIELD_MS && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		vTaskDelay(1);
		last_yield = hal_millis();
	}
}

static nand_dev_t dev = {
	.ctx = &sectors_range,
	NAND_STORE_DEV_OPS,
};

static nand_sectors_t layer = { .dev = &dev };

#if NAND_STORE_BLOCKS
static nand_dev_t ext_dev = {
	.ctx = &ext_range,
	NAND_STORE_DEV_OPS,
};

static nand_blocks_t ext = { .dev = &ext_dev };
static bool ext_up;

static uint32_t ext_size(void)
{
	return (uint32_t)cfg->ext_logical * (cfg->nand->pages_per_block - cfg->ext_tail_reserved) * cfg->nand->page_size;
}

// A device range in one of the two layers: true for the ID database's range (*a made relative to it), false for the
// sector layer (*a its address there). Ranges don't straddle the boundaries: the callers split them with span()
static bool in_ext(uint32_t *a)
{
	if (cfg->ext_blocks == 0 || *a < cfg->ext_addr) {
		return false;
	}
	if (*a - cfg->ext_addr < ext_size()) {
		*a -= cfg->ext_addr;
		return true;
	}
	*a -= ext_size();
	return false;
}

// Bytes from addr to the next boundary between the layers
static uint32_t span(uint32_t addr, uint32_t len)
{
	uint32_t edge = cfg->ext_blocks == 0 ? 0xFFFFFFFFu : addr < cfg->ext_addr ? cfg->ext_addr :
			addr - cfg->ext_addr < ext_size() ? cfg->ext_addr + ext_size() : 0xFFFFFFFFu;
	return edge - addr < len ? edge - addr : len;
}

// A change in the sector layer first finishes the ID database's open copy: whatever the core writes there next (an
// ID database header, a staging record, a setting) may count on what it wrote before
static bool sync_ext(void)
{
	return !ext_up || nand_blocks_sync(&ext);
}
#else
static bool in_ext(uint32_t *a)
{
	(void)a;
	return false;
}

static uint32_t span(uint32_t addr, uint32_t len)
{
	(void)addr;
	return len;
}

static bool sync_ext(void)
{
	return true;
}
#endif

static bool fl_init(void)
{
	return nand_store_mount();
}

static bool fl_read(uint32_t addr, void *buf, uint32_t len)
{
	uint8_t *p = buf;
	bool ok = true;
	nand_store_lock();
	while (ok && len > 0) {
		uint32_t n = span(addr, len), a = addr;
#if NAND_STORE_BLOCKS
		ok = in_ext(&a) ? ext_up && nand_blocks_read(&ext, a, p, n) : nand_sectors_read(&layer, a, p, n);
#else
		ok = !in_ext(&a) && nand_sectors_read(&layer, a, p, n);
#endif
		addr += n;
		p += n;
		len -= n;
	}
	nand_store_unlock();
	return ok;
}

static bool fl_write(uint32_t addr, const void *buf, uint32_t len)
{
	const uint8_t *p = buf;
	bool ok = true;
	nand_store_lock();
	while (ok && len > 0) {
		uint32_t n = span(addr, len), a = addr;
#if NAND_STORE_BLOCKS
		ok = in_ext(&a) ? ext_up && nand_blocks_write(&ext, a, p, n) : sync_ext() && nand_sectors_write(&layer, a, p, n);
#else
		ok = !in_ext(&a) && sync_ext() && nand_sectors_write(&layer, a, p, n);
#endif
		addr += n;
		p += n;
		len -= n;
	}
	nand_store_unlock();
	return ok;
}

static bool fl_erase(uint32_t addr)
{
	nand_store_lock();
#if NAND_STORE_BLOCKS
	bool ok = in_ext(&addr) ? ext_up && nand_blocks_erase(&ext, addr) : sync_ext() && nand_sectors_erase(&layer, addr);
#else
	bool ok = !in_ext(&addr) && sync_ext() && nand_sectors_erase(&layer, addr);
#endif
	nand_store_unlock();
	return ok;
}

// One sector's new content in one step (nand_sectors_replace, nand_blocks_replace): the core's codeplug sector
// rewrite uses it, with no journal and no erase first
static bool fl_replace(uint32_t addr, const void *data)
{
	nand_store_lock();
#if NAND_STORE_BLOCKS
	bool ok = in_ext(&addr) ? ext_up && nand_blocks_replace(&ext, addr, data) :
				  sync_ext() && nand_sectors_replace(&layer, addr, data);
#else
	bool ok = !in_ext(&addr) && sync_ext() && nand_sectors_replace(&layer, addr, data);
#endif
	nand_store_unlock();
	return ok;
}

#if NAND_STORE_BLOCKS
static bool fl_sync(void)
{
	nand_store_lock();
	bool ok = sync_ext();
	nand_store_unlock();
	return ok;
}

// The ID database's range left unmounted by foreign data, and its claim (hal_flash_range_t): the blocks
// found foreign erased, inside the range only (nand_store_dev_erase), then the range mounted and the image end moved back up
static bool range_foreign(void)
{
	return ext.stats.status == NAND_BLOCKS_FOREIGN;
}

// The claim itself runs outside the lock (the device ops take it per page): ext_up is false meanwhile, so nothing else
// touches the range, and the sector layer's users aren't held up for the whole erase and mount
static bool range_claim(void)
{
	bool ok = nand_blocks_claim(&ext);
	nand_store_lock();
	ext_up = ok;
	if (ok) {
		map.openfw_end = cfg->map->openfw_end;
	}
	nand_store_unlock();
	return ok;
}

const hal_flash_range_t nand_store_range = { .foreign = range_foreign, .claim = range_claim };
#endif

// The support line's flash ID: manufacturer << 16 | device, as a SPI NOR's JEDEC ID reads
static uint32_t fl_jedec(void)
{
	uint16_t id = nand_store_id();
	return (uint32_t)(id >> 8) << 16 | (id & 0xFFu);
}

hal_flash_t nand_store_flash = {
	.init = fl_init,
	.late_init = true,	// a mount reads every block of the window: core/app runs it after the boot splash
	.size = 0,
	.erase_size = NAND_SECTORS_SECTOR,
	.read = fl_read,
	.write = fl_write,
	.erase = fl_erase,
	.replace = fl_replace,
#if NAND_STORE_BLOCKS
	.sync = fl_sync,
#endif
	.jedec = fl_jedec,
};

bool nand_store_mount(void)
{
	bool ok = false;
	uint32_t ext_bytes = 0;
	nand_store_lock();
	layer.mounted = false;
	layer.stats.status = NAND_SECTORS_UNMOUNTED;
#if NAND_STORE_BLOCKS
	ext_up = false;
	ext.stats.status = NAND_BLOCKS_UNMOUNTED;	// no claim offered for an earlier mount's foreign data
#endif
	// A bad-block table that can't be read: no mount, rather than one with every block left alone, which looks like a
	// blank device. The next mount reads the table again. A chip has no table when copy 0 reads back cleanly without
	// its written mark; a read that fails says nothing. No entry names the block asked about, so all are read
	bbt_none = false;
	bbt_failed = false;
	if (ready && cfg->bbt && !bbt_have()) {
		uint8_t mark;
		bbt_none = spi_nand_read(cfg->nand, SPI_NAND_BBT_WRITTEN_OFFSET, &mark, sizeof mark) &&
			   mark != SPI_NAND_BBT_WRITTEN_MARK;
	}
	bool listed;
	bool usable = ready && (!cfg->bbt || bbt_lists(UINT32_MAX, &listed));
	// The ID database's range sits at the window's start unless the board placed it (ext_first, in the second window).
	// The sector layer's blocks follow: the board's count, else the rest of the window (none without a chip)
	uint16_t inline_ext = cfg->ext_first == 0 ? cfg->ext_blocks : 0;
	uint32_t room = usable && cfg->nand->write_blocks > inline_ext ? cfg->nand->write_blocks - inline_ext : 0;
	uint32_t blocks = usable && cfg->sector_blocks != 0 ? cfg->sector_blocks : room;
	if (blocks != 0 && blocks <= room) {
		sectors_range.first = (uint16_t)(cfg->nand->write_first + inline_ext);
		sectors_range.blocks = (uint16_t)blocks;
		sectors_range.tail_reserved = cfg->tail_reserved;
		dev.pages_per_block = cfg->nand->pages_per_block;
		dev.blocks = sectors_range.blocks;
		dev.page_size = cfg->nand->page_size;
		dev.spare_size = cfg->nand->spare_size;
		dev.factory_mark = cfg->factory_mark;
		dev.factory_mark_len = cfg->factory_mark_len;
		dev.tail_reserved = cfg->tail_reserved;
		dev.claimed = cfg->claimed;
		layer.sectors = (uint16_t)cfg->sectors;
		layer.map = cfg->sector_map;
		layer.live = cfg->block_live;
		layer.flags = cfg->block_flags;
		layer.order = cfg->block_order;
		ok = nand_sectors_mount(&layer);
#if NAND_STORE_BLOCKS
		// The ID database's range: its own mount. Without it (foreign data in the range, a bad setup) the image ends
		// at ext_addr, as on the NOR radios, and the database keeps that room
		if (cfg->ext_blocks != 0) {
			ext_range.first = cfg->ext_first != 0 ? cfg->ext_first : cfg->nand->write_first;
			ext_range.blocks = cfg->ext_blocks;
			ext_range.tail_reserved = cfg->ext_tail_reserved;
			ext_dev.pages_per_block = cfg->nand->pages_per_block;
			ext_dev.blocks = cfg->ext_blocks;
			ext_dev.page_size = cfg->nand->page_size;
			ext_dev.spare_size = cfg->nand->spare_size;
			ext_dev.factory_mark = cfg->factory_mark;
			ext_dev.factory_mark_len = cfg->factory_mark_len;
			ext_dev.tail_reserved = cfg->ext_tail_reserved;
			ext_dev.claimed = cfg->ext_claimed;
			ext.blocks = cfg->ext_logical;
			ext.map = cfg->ext_map;
			ext.flags = cfg->ext_flags;
			ext.page_buf = cfg->ext_page_buf;
			ext_up = ok && nand_blocks_mount(&ext);
			map.openfw_end = ext_up ? cfg->map->openfw_end : cfg->ext_addr;
			ext_bytes = ext_size();	// kept when it doesn't mount: the sector layer's addresses above it stay put
		}
#endif
		// A table lookup that failed left blocks out of a range: nothing mounts, and nothing was written after it
		if (bbt_failed) {
			ok = false;
			layer.mounted = false;
#if NAND_STORE_BLOCKS
			ext_up = false;
			ext.stats.status = NAND_BLOCKS_UNMOUNTED;
#endif
		}
	}
	nand_store_unlock();
	nand_store_flash.size = ok ? nand_sectors_size(&layer) + ext_bytes : 0;
	return ok;
}

void nand_store_stats(nand_sectors_stats_t *st)
{
	nand_store_lock();
	nand_sectors_get_stats(&layer, st);
	nand_store_unlock();
}

#if NAND_STORE_BLOCKS
void nand_store_ext_stats(nand_blocks_stats_t *st)
{
	nand_store_lock();
	nand_blocks_get_stats(&ext, st);
	nand_store_unlock();
}
#endif
#endif

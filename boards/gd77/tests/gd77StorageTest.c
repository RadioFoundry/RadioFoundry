// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 storage and calibration (docs/spec/hardware-gd77.md 6.2-6.4): the map per NOR size, the guard that keeps every
// write out of the first megabyte, the logical space split across the EEPROM and the NOR, and core/storage and
// core/settings running on a simulated NOR through the guard, with a power cut at every unit of a codeplug sector
// rewrite and of a settings save. Then the generic calibration loader (drivers/cal/cal_block) and the GD-77 layout
// on synthetic blocks: field offsets, the sanity check at each limit, the band rule, unreadable, glitchy and blank
// blocks.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "storage/storage.h"
#include "settings/settings.h"
#include "sim/sim_flash.h"
#include "storage_gd77.h"
#include "cal_blocks_gd77.h"
#include "cal_gd77.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}
void storage_quick_lock(void) {}
void storage_quick_unlock(void) {}

// ---- The board's flash as flash_gd77.c builds it: the simulated part behind the guard ----

static hal_flash_t gd77;
static uint32_t refusals;
const board_t board = { .name = "test", .flash = &gd77 };

static bool g_write(uint32_t addr, const void *buf, uint32_t len)
{
	if (!gd77_storage_writable(addr, len, sim_flash.size)) {
		refusals++;
		return false;
	}
	return sim_flash.write(addr, buf, len);
}

static bool g_erase(uint32_t addr)
{
	if (!gd77_storage_writable(addr & ~(STORAGE_SECTOR - 1u), STORAGE_SECTOR, sim_flash.size)) {
		refusals++;
		return false;
	}
	return sim_flash.erase(addr);
}

// A part of size bytes, its first megabyte holding a pattern that stands for the radio's own data
static void part_create(uint32_t size)
{
	sim_flash_create(size, NULL);
	for (uint32_t i = 0; i < GD77_NOR_FACTORY_END && i < size; i++) {
		sim_flash_data[i] = (uint8_t)(i * 13u + (i >> 12));
	}
	gd77 = sim_flash;
	gd77.write = g_write;
	gd77.erase = g_erase;
	gd77.map = gd77_storage_map(size);
	gd77.size = gd77.map != NULL ? size : 0;
	if (gd77_storage_inplace(gd77.map)) {	// as flash_gd77.c: the read-only window
		gd77.size = GD77_INPLACE_END;
		gd77.write = NULL;
		gd77.erase = NULL;
	}
	refusals = 0;
}

static bool factory_intact(void)
{
	for (uint32_t i = 0; i < GD77_NOR_FACTORY_END; i++) {
		if (sim_flash_data[i] != (uint8_t)(i * 13u + (i >> 12))) {
			return false;
		}
	}
	return true;
}

static bool overlaps(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen)
{
	return alen != 0 && blen != 0 && a < b + blen && b < a + alen;
}

// ---- The map ----

static void test_map(void)
{
	CHECK(gd77_storage_map(0) == NULL);
	CHECK(gd77_storage_map((1u << 20) - 1u) == NULL);
	// 8 Mbit: no room outside the radio's own megabyte, so the read-only window over the open firmware's codeplug
	const hal_flash_map_t *m1 = gd77_storage_map(1u << 20);
	CHECK(m1 != NULL && gd77_storage_inplace(m1) && gd77_storage_map((2u << 20) - 1u) == m1);
	CHECK(m1->settings_addr == GD77_INPLACE_SETTINGS && m1->settings_size == GD77_INPLACE_SETTINGS_SIZE &&
	      m1->native_size == 0 && m1->staging_size == 0);
	CHECK(m1->openfw_eeprom == GD77_INPLACE_EEPROM && m1->openfw_flash == GD77_INPLACE_FLASH &&
	      m1->openfw_end == GD77_INPLACE_END && hal_flash_map_end(m1, 0x1000u) == GD77_INPLACE_END);
	const hal_flash_map_t *m2 = gd77_storage_map(2u << 20);
	const hal_flash_map_t *m4 = gd77_storage_map(4u << 20);
	CHECK(m2 != NULL && m4 != NULL && gd77_storage_map(16u << 20) == m4 && gd77_storage_map(8u << 20) == m4);
	CHECK(gd77_storage_map(GD77_RFOUNDRY_STAGING + GD77_RFOUNDRY_STAGING_SIZE - 1u) == m2);
	CHECK(m2->native_size == 0 && m2->staging_size == 0 && m4->native_size != 0 && m4->staging_size != 0);

	const hal_flash_map_t *maps[] = { m2, m4 };
	const uint32_t sizes[] = { 2u << 20, 4u << 20 };
	for (int k = 0; k < 2; k++) {
		const hal_flash_map_t *m = maps[k];
		uint32_t size = sizes[k];
		// Every area in whole sectors, in the part, above the radio's megabyte
		const uint32_t areas[][2] = {
			{ m->openfw_eeprom, 0x10000u }, { m->settings_addr, m->settings_size },
			{ m->journal_addr, 2u * STORAGE_SECTOR }, { m->openfw_flash, m->openfw_end - m->openfw_flash },
			{ m->native_addr, m->native_size }, { m->staging_addr, m->staging_size },
		};
		for (int i = 0; i < 6; i++) {
			if (areas[i][1] == 0) {
				continue;
			}
			CHECK(areas[i][0] % STORAGE_SECTOR == 0 && areas[i][1] % STORAGE_SECTOR == 0);
			CHECK(areas[i][0] >= GD77_NOR_FACTORY_END && areas[i][0] + areas[i][1] <= size);
			CHECK(gd77_storage_writable(areas[i][0], areas[i][1], size));
			for (int j = i + 1; j < 6; j++) {
				CHECK(!overlaps(areas[i][0], areas[i][1], areas[j][0], areas[j][1]));
			}
		}
		// The layout tools rely on: the flash image 128 KB after the EEPROM image, the settings ring 2+ sectors
		CHECK(m->openfw_flash - m->openfw_eeprom == 0x20000u && m->settings_size >= 2u * STORAGE_SECTOR);
		CHECK(m->calibration_size == 0);
	}
	// The open-firmware flash image holds the codeplug (image offsets 0x7B000..0x8EE60)
	CHECK(m2->openfw_flash + 0x8EE60u <= m2->openfw_end);

	// The guard
	uint32_t s = 2u << 20;
	CHECK(!gd77_storage_writable(0, STORAGE_SECTOR, s));
	CHECK(!gd77_storage_writable(0x0FF000u, STORAGE_SECTOR, s));
	CHECK(!gd77_storage_writable(0x0FFFFFu, 2, s));		// straddles into the radio's megabyte
	CHECK(gd77_storage_writable(0x100000u, 1, s));
	CHECK(gd77_storage_writable(0x1FF000u, STORAGE_SECTOR, s));
	CHECK(!gd77_storage_writable(0x1FF001u, STORAGE_SECTOR, s));	// past the end
	CHECK(!gd77_storage_writable(0x200000u, 0, s));
	CHECK(!gd77_storage_writable(0x100000u, 0xFFFFFFFFu, s));
	CHECK(!gd77_storage_writable(0x100000u, 1, 1u << 20));
}

static void test_logical(void)
{
	gd77_logical_piece_t p;
	CHECK(gd77_logical_piece(0, 0x10, &p) && p.eeprom && p.addr == 0 && p.len == 0x10);
	CHECK(gd77_logical_piece(0x7C00, 0x70, &p) && p.eeprom && p.addr == 0x7C00);
	CHECK(gd77_logical_piece(0xB1AF, 1, &p) && p.eeprom && p.addr == 0xB1AF && p.len == 1);
	// Straddling: the EEPROM part first, then the NOR part at logical + 0x70000
	CHECK(gd77_logical_piece(0xB1A0, 0x20, &p) && p.eeprom && p.addr == 0xB1A0 && p.len == 0x10);
	CHECK(gd77_logical_piece(0xB1B0, 0x10, &p) && !p.eeprom && p.addr == 0x7B1B0u && p.len == 0x10);
	CHECK(gd77_logical_piece(0x1FFFF, 1, &p) && !p.eeprom && p.addr == 0x8FFFFu);
	CHECK(!gd77_logical_piece(0x1FFFF, 2, &p) && !gd77_logical_piece(0x20000, 1, &p) &&
	      !gd77_logical_piece(0, 0, &p) && !gd77_logical_piece(0x10, 0xFFFFFFFFu, &p));
	// The radio's own logical space is all in the region RadioFoundry never writes
	CHECK(GD77_LOGICAL_SIZE - 1u + GD77_LOGICAL_NOR_OFFSET < GD77_NOR_FACTORY_END);
	CHECK(GD77_REWRITE_SCRATCH + STORAGE_SECTOR <= GD77_NOR_FACTORY_END);
}

// ---- The core on the guarded part ----

static void boot(void)
{
	sim_flash_power_on();
	CHECK(storage_init());
	settings_init();
}

static void test_store(uint32_t size)
{
	part_create(size);
	const hal_flash_map_t *m = gd77.map;
	CHECK(storage_init() && storage_region() == STORAGE_REGION_OURS);
	CHECK(settings_init() == SETTINGS_DEFAULTS);
	// A setting survives a power cycle
	settings_t *st = settings_begin();
	st->brightness = 42;
	st->squelch = 3;
	settings_end(1000);
	CHECK(settings_flush());
	boot();
	settings_t now;
	settings_read(&now);
	CHECK(now.brightness == 42 && now.squelch == 3);
	// Codeplug writes into both open-firmware images, one across a sector end
	uint8_t rec[56];
	memset(rec, 0x5A, sizeof(rec));
	CHECK(storage_write(m->openfw_eeprom + 0x3790u, rec, sizeof(rec)));
	CHECK(storage_write(m->openfw_flash + 0x7B000u - 20u, rec, sizeof(rec)));
	CHECK(memcmp(&sim_flash_data[m->openfw_eeprom + 0x3790u], rec, sizeof(rec)) == 0);
	CHECK(memcmp(&sim_flash_data[m->openfw_flash + 0x7B000u - 20u], rec, sizeof(rec)) == 0);
	// Anything aimed at the radio's megabyte is refused by the board, and nothing there changes
	uint32_t r0 = refusals;
	CHECK(!storage_write(0x7B1B0u, rec, sizeof(rec)));
	uint8_t sector[STORAGE_SECTOR];
	memset(sector, 0, sizeof(sector));
	CHECK(!storage_sector_write(0x00D000u, sector));
	CHECK(refusals > r0);
	CHECK(factory_intact() && sim_flash_violations() == 0);
	if (m->staging_size != 0) {
		CHECK(storage_staging_size() == m->staging_size);
		CHECK(storage_native_erase() == STORAGE_NATIVE_BLANK);
	} else {
		CHECK(storage_staging_size() == 0);
		// no native area in this map: nothing to empty, so a factory reset goes on (storage.h)
		CHECK(storage_native_erase() == STORAGE_NATIVE_BLANK);
	}
	CHECK(factory_intact());
	sim_flash_free();
}

// The window's pieces on a 1 MB part: the EEPROM, the erased gap, the NOR from 0; nothing past them
static void test_inplace_pieces(void)
{
	gd77_inplace_piece_t pc;
	const uint32_t nor = 1u << 20;
	CHECK(!gd77_inplace_piece(0x0FFFFFu, 1, nor, &pc) && pc.kind == GD77_INPLACE_NONE);
	CHECK(!gd77_inplace_piece(GD77_INPLACE_EEPROM, 0, nor, &pc));
	CHECK(gd77_inplace_piece(GD77_INPLACE_EEPROM + 0x80u, 32, nor, &pc) && pc.kind == GD77_INPLACE_IS_EEPROM &&
	      pc.addr == 0x80u && pc.len == 32);
	CHECK(gd77_inplace_piece(GD77_INPLACE_BLANK - 16u, 64, nor, &pc) && pc.kind == GD77_INPLACE_IS_EEPROM &&
	      pc.addr == 0xFFF0u && pc.len == 16);
	CHECK(gd77_inplace_piece(GD77_INPLACE_BLANK, 64, nor, &pc) && pc.kind == GD77_INPLACE_IS_BLANK && pc.len == 64);
	CHECK(gd77_inplace_read_from(&pc) == GD77_READ_BLANK);
	// The journal with writes on reads back what was written: J0 from the EEPROM, J1 from the NOR scratch sector
	gd77_inplace_set_writes(true);
	CHECK(gd77_inplace_piece(GD77_INPLACE_JOURNAL + 0x10u, 16, nor, &pc) && pc.kind == GD77_INPLACE_IS_JOURNAL0 &&
	      pc.addr == GD77_EEPROM_JOURNAL + 0x10u && gd77_inplace_read_from(&pc) == GD77_READ_EEPROM);
	CHECK(gd77_inplace_piece(GD77_INPLACE_JOURNAL + 0x1000u, 4096, nor, &pc) && pc.kind == GD77_INPLACE_IS_JOURNAL1 &&
	      pc.addr == GD77_REWRITE_SCRATCH && pc.len == 4096 && gd77_inplace_read_from(&pc) == GD77_READ_NOR);
	gd77_inplace_set_writes(false);
	CHECK(gd77_inplace_piece(GD77_INPLACE_JOURNAL + 0x1000u, 16, nor, &pc) && gd77_inplace_read_from(&pc) == GD77_READ_BLANK);
	// The settings ring: EEPROM addresses, split at both of its ends
	CHECK(gd77_inplace_piece(GD77_INPLACE_SETTINGS - 16u, 64, nor, &pc) && pc.kind == GD77_INPLACE_IS_BLANK &&
	      pc.len == 16);
	CHECK(gd77_inplace_piece(GD77_INPLACE_SETTINGS + 0x100u, 64, nor, &pc) && pc.kind == GD77_INPLACE_IS_SETTINGS &&
	      pc.addr == GD77_EEPROM_SETTINGS + 0x100u && pc.len == 64);
	CHECK(gd77_inplace_piece(GD77_INPLACE_SETTINGS + GD77_INPLACE_SETTINGS_SIZE - 8u, 64, nor, &pc) &&
	      pc.kind == GD77_INPLACE_IS_SETTINGS && pc.len == 8);
	CHECK(gd77_inplace_piece(GD77_INPLACE_SETTINGS + GD77_INPLACE_SETTINGS_SIZE, 64, nor, &pc) &&
	      pc.kind == GD77_INPLACE_IS_BLANK);
	// Writable: the ring only, whole; the ring's EEPROM range clear of the codeplug (0xB1B4) and of the codeplug's
	// settings area (0xE000)
	CHECK(gd77_inplace_writable(GD77_INPLACE_SETTINGS, GD77_INPLACE_SETTINGS_SIZE));
	CHECK(!gd77_inplace_writable(GD77_INPLACE_SETTINGS - 1u, 2) && !gd77_inplace_writable(GD77_INPLACE_SETTINGS, 0));
	CHECK(!gd77_inplace_writable(GD77_INPLACE_SETTINGS + GD77_INPLACE_SETTINGS_SIZE - 1u, 2));
	CHECK(!gd77_inplace_writable(GD77_INPLACE_EEPROM + 0x3790u, 1) && !gd77_inplace_writable(GD77_INPLACE_BLANK, 1));
	CHECK(!gd77_inplace_writable(GD77_INPLACE_FLASH + 0x7B1B0u, 1));
	CHECK(GD77_EEPROM_SETTINGS >= 0xB1B4u && GD77_EEPROM_SETTINGS + GD77_INPLACE_SETTINGS_SIZE <= 0xE000u);
	CHECK(GD77_INPLACE_SETTINGS >= GD77_INPLACE_BLANK + 2u * STORAGE_SECTOR &&
	      GD77_INPLACE_SETTINGS + GD77_INPLACE_SETTINGS_SIZE <= GD77_INPLACE_FLASH);
	CHECK(gd77_inplace_piece(GD77_INPLACE_FLASH + 0x7B1B0u, 0x38, nor, &pc) && pc.kind == GD77_INPLACE_IS_NOR &&
	      pc.addr == 0x7B1B0u && pc.len == 0x38);
	CHECK(gd77_inplace_piece(GD77_INPLACE_END - 8u, 64, nor, &pc) && pc.kind == GD77_INPLACE_IS_NOR &&
	      pc.addr == 0xFFFF8u && pc.len == 8);
	CHECK(!gd77_inplace_piece(GD77_INPLACE_END, 1, nor, &pc));
}

// ---- A 1 MB part: the window as flash_gd77.c builds it, simulated flat (the EEPROM and the NOR at their window
// addresses), writes and erases only inside the settings ring ----

static uint8_t window_byte(uint32_t i)
{
	return (uint8_t)(i * 7u + (i >> 10) + 3u);
}

static bool window_kept(uint32_t i)
{
	return i >= GD77_INPLACE_EEPROM && !(i >= GD77_INPLACE_BLANK && i < GD77_INPLACE_FLASH);
}

// As flash_gd77.c: the settings ring and J0 are EEPROM (any bits, an erase writes 0xFF), the codeplug in the EEPROM
// takes only its changed bytes, all of them codeplug bytes, and needs no erase; J1 and the codeplug in the NOR are NOR
static bool w_write(uint32_t addr, const void *buf, uint32_t len)
{
	const uint8_t *p = buf;
	gd77_inplace_piece_t pc;
	if (!gd77_inplace_writable(addr, len) || !gd77_inplace_piece(addr, len, 1u << 20, &pc) || pc.len != len) {
		refusals++;
		return false;
	}
	switch (pc.kind) {
	case GD77_INPLACE_IS_SETTINGS:
	case GD77_INPLACE_IS_JOURNAL0:
		return gd77_eeprom_writable(pc.addr, len) && sim_flash_overwrite(addr, buf, len);
	case GD77_INPLACE_IS_EEPROM:
		for (uint32_t i = 0; i < len; i++) {
			if (sim_flash_data[addr + i] != p[i] && !gd77_eeprom_codeplug_byte(pc.addr + i)) {
				refusals++;
				return false;
			}
		}
		for (uint32_t i = 0; i < len; ) {
			uint32_t k = i;
			while (k < len && sim_flash_data[addr + k] != p[k]) {
				k++;
			}
			if (k > i && !(gd77_eeprom_writable(pc.addr + i, k - i) && sim_flash_overwrite(addr + i, p + i, k - i))) {
				return false;
			}
			i = k > i ? k : i + 1;
		}
		return true;
	case GD77_INPLACE_IS_JOURNAL1:
	case GD77_INPLACE_IS_NOR:
		if (!gd77_nor_inplace_writable(pc.addr, len)) {
			refusals++;
			return false;
		}
		return sim_flash.write(addr, buf, len);
	default:
		refusals++;
		return false;
	}
}

static bool w_erase(uint32_t addr)
{
	static const uint8_t ff[STORAGE_SECTOR] = { [0 ... STORAGE_SECTOR - 1] = 0xFF };
	uint32_t base = addr & ~(STORAGE_SECTOR - 1u);
	gd77_inplace_piece_t pc;
	if (!gd77_inplace_writable(base, STORAGE_SECTOR) || !gd77_inplace_piece(base, STORAGE_SECTOR, 1u << 20, &pc)) {
		refusals++;
		return false;
	}
	switch (pc.kind) {
	case GD77_INPLACE_IS_EEPROM: return !sim_flash_is_cut();
	case GD77_INPLACE_IS_JOURNAL1:
	case GD77_INPLACE_IS_NOR: return gd77_nor_inplace_writable(pc.addr, STORAGE_SECTOR) && sim_flash.erase(base);
	case GD77_INPLACE_IS_SETTINGS:
	case GD77_INPLACE_IS_JOURNAL0: return sim_flash_overwrite(base, ff, STORAGE_SECTOR);
	default: refusals++; return false;
	}
}

static void window_create(void)
{
	sim_flash_create(GD77_INPLACE_END, NULL);
	for (uint32_t i = 0; i < GD77_INPLACE_END; i++) {
		if (window_kept(i)) {
			sim_flash_data[i] = window_byte(i);
		}
	}
	gd77 = sim_flash;
	gd77.write = w_write;
	gd77.erase = w_erase;
	gd77.map = gd77_storage_map(1u << 20);
	gd77.size = GD77_INPLACE_END;
	refusals = 0;
	gd77_inplace_set_writes(false);
}

static bool window_intact(void)
{
	for (uint32_t i = 0; i < GD77_INPLACE_END; i++) {
		if (window_kept(i) && sim_flash_data[i] != window_byte(i)) {
			return false;
		}
	}
	return true;
}

// The settings (the VFO frequency among them) survive a power cycle, the ring wraps, and the codeplug in the window,
// the calibration and the NOR are never written
static void test_small_part(void)
{
	window_create();
	CHECK(gd77.map != NULL && gd77_storage_inplace(gd77.map));
	CHECK(storage_init() && storage_region() == STORAGE_REGION_OURS);
	CHECK(settings_init() == SETTINGS_DEFAULTS);
	settings_t *st = settings_begin();
	st->vfo = 1;
	st->vfo_rx_hz = 466410000u;
	st->squelch = 0;
	settings_end(1000);
	CHECK(settings_flush());
	boot();
	settings_t now;
	settings_read(&now);
	CHECK(now.vfo == 1 && now.vfo_rx_hz == 466410000u && now.squelch == 0);
	// Enough saves to go round the 2-sector ring a few times: the newest always comes back
	for (uint32_t k = 0; k < 100; k++) {
		st = settings_begin();
		st->vfo_rx_hz = 430000000u + k * 12500u;
		settings_end(2000 + k * 1000);
		CHECK(settings_flush());
	}
	boot();
	settings_read(&now);
	CHECK(now.vfo_rx_hz == 430000000u + 99u * 12500u);
	// The codeplug stays read only: the EEPROM image, the NOR image and the journal's place are refused
	uint8_t rec[56];
	memset(rec, 0x5A, sizeof(rec));
	uint32_t r0 = refusals;
	CHECK(!storage_write(GD77_INPLACE_EEPROM + 0x3790u, rec, sizeof(rec)));
	CHECK(!storage_write(GD77_INPLACE_FLASH + 0x7B1B0u, rec, sizeof(rec)));
	CHECK(refusals > r0);
	CHECK(window_intact() && sim_flash_violations() == 0);
	sim_flash_free();
}

// The window's bytes outside [lo, hi) and outside the journal and the settings ring as window_create left them
static bool window_kept_but(uint32_t lo, uint32_t hi)
{
	for (uint32_t i = 0; i < GD77_INPLACE_END; i++) {
		if (window_kept(i) && !(i >= lo && i < hi) && sim_flash_data[i] != window_byte(i)) {
			printf("window byte 0x%06x changed\n", (unsigned)i);
			return false;
		}
	}
	return true;
}

// Codeplug writes in place: a record in the EEPROM image and one across two NOR sectors are written, read back and
// survive a boot; the calibration in both chips, the rewrite pointer, the bytes past the logical codeplug, the ring and
// J0 through the EEPROM image, and the NOR outside the codeplug's sectors are refused and stay as they were
static void test_inplace_writes(void)
{
	window_create();
	gd77_inplace_set_writes(true);
	CHECK(gd77.map->journal_addr == GD77_INPLACE_JOURNAL);
	CHECK(storage_init() && storage_region() == STORAGE_REGION_OURS);
	settings_init();
	uint8_t rec[56], back[56];
	memset(rec, 0x5A, sizeof(rec));
	const uint32_t ee_rec = GD77_INPLACE_EEPROM + 0x3790u;
	const uint32_t nor_rec = GD77_INPLACE_FLASH + 0x7BFF0u;		// crosses into the next sector
	CHECK(storage_write(ee_rec, rec, sizeof(rec)));
	CHECK(storage_write(nor_rec, rec, sizeof(rec)));
	boot();
	CHECK(gd77.read(ee_rec, back, sizeof(back)) && memcmp(back, rec, sizeof(rec)) == 0);
	CHECK(gd77.read(nor_rec, back, sizeof(back)) && memcmp(back, rec, sizeof(rec)) == 0);
	// A whole EEPROM sector holding calibration bytes: refused when they would change, taken when only codeplug bytes do
	static uint8_t sec[STORAGE_SECTOR];
	const uint32_t cal_sec = GD77_INPLACE_EEPROM + 0x7000u;
	CHECK(gd77.read(cal_sec, sec, sizeof(sec)));
	sec[0x10] ^= 0xFF;
	CHECK(storage_sector_write(cal_sec, sec));
	sec[GD77_EEPROM_CAL - 0x7000u + 3u] ^= 0xFF;
	uint32_t r0 = refusals;
	CHECK(!storage_sector_write(cal_sec, sec));
	CHECK(refusals > r0);
	static const uint32_t refused[] = {
		GD77_INPLACE_EEPROM + GD77_EEPROM_CAL + 8u,	// the calibration in the EEPROM
		GD77_INPLACE_EEPROM + GD77_REWRITE_PTR,		// the rewrite pointer
		GD77_INPLACE_EEPROM + 0xB400u,			// past the logical codeplug
		GD77_INPLACE_EEPROM + GD77_EEPROM_SETTINGS + 16u,	// the ring through the image
		GD77_INPLACE_EEPROM + GD77_EEPROM_JOURNAL + 16u,	// J0 through the image
		GD77_INPLACE_FLASH + 0x8F010u,			// the factory calibration in the NOR
		GD77_INPLACE_FLASH + 0x30000u,			// the DMR ID database
		GD77_INPLACE_FLASH + GD77_REWRITE_SCRATCH + 16u,	// J1 through the image
		GD77_INPLACE_FLASH + 0x0F000u,			// the working calibration in the NOR
	};
	for (unsigned i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		r0 = refusals;
		CHECK(!storage_write(refused[i], rec, 8));
		CHECK(refusals > r0);
	}
	// Only the two records and the one codeplug byte changed (the journal and the ring aside)
	for (uint32_t i = 0; i < GD77_INPLACE_END; i++) {
		bool expect = (i >= ee_rec && i < ee_rec + sizeof(rec)) || (i >= nor_rec && i < nor_rec + sizeof(rec)) ||
			      i == cal_sec + 0x10u;
		if (window_kept(i) && !expect && sim_flash_data[i] != window_byte(i)) {
			printf("FAIL gd77 inplace: window byte 0x%06x changed\n", (unsigned)i);
			failures++;
			break;
		}
	}
	CHECK(sim_flash_violations() == 0);
	gd77_inplace_set_writes(false);
	sim_flash_free();
}

// A power cut at every unit of a record write in place, in the EEPROM image and across two NOR sectors: after the next
// boot the record is the old or the new one, never a mix, and nothing else of the codeplug changed
static void test_inplace_cuts(void)
{
	static const uint32_t at[] = { GD77_INPLACE_EEPROM + 0x3790u, GD77_INPLACE_FLASH + 0x7BFF0u };
	uint8_t rec[56], old[56], back[56];
	for (unsigned t = 0; t < 2; t++) {
		window_create();
		gd77_inplace_set_writes(true);
		CHECK(storage_init());
		settings_init();
		for (unsigned i = 0; i < sizeof(rec); i++) {
			rec[i] = (uint8_t)(0xA0 + i);
		}
		CHECK(gd77.read(at[t], old, sizeof(old)));
		uint8_t *snap = malloc(GD77_INPLACE_END);
		memcpy(snap, sim_flash_data, GD77_INPLACE_END);
		uint32_t u0 = sim_flash_units();
		CHECK(storage_write(at[t], rec, sizeof(rec)));
		uint32_t total = sim_flash_units() - u0;
		int old_seen = 0, new_seen = 0;
		for (uint32_t cut = 1; cut <= total; cut += (cut < 60 || total - cut < 60 || cut % 97 == 0) ? 1 : 13) {
			memcpy(sim_flash_data, snap, GD77_INPLACE_END);
			sim_flash_power_on();
			CHECK(storage_init());
			sim_flash_cut_after(cut);
			(void)storage_write(at[t], rec, sizeof(rec));
			sim_flash_cut_after(0);
			boot();
			CHECK(gd77.read(at[t], back, sizeof(back)));
			if (memcmp(back, rec, sizeof(rec)) == 0) {
				new_seen++;
			} else if (memcmp(back, old, sizeof(old)) == 0) {
				old_seen++;
			} else {
				printf("FAIL gd77 inplace cut: %u of %u units leaves a mixed record\n", cut, total);
				failures++;
			}
			if (!window_kept_but(at[t], at[t] + sizeof(rec))) {
				printf("FAIL gd77 inplace cut: %u of %u units changed the window elsewhere\n", cut, total);
				failures++;
			}
		}
		CHECK(old_seen > 0 && new_seen > 0);
		printf("gd77 inplace %s: old %d new %d (write = %u units)\n", t ? "nor" : "eeprom", old_seen, new_seen,
		       total);
		free(snap);
		gd77_inplace_set_writes(false);
		sim_flash_free();
	}
}

// Someone else's bytes where the settings ring goes (a first boot over unknown data): the core treats the region as
// foreign, runs on defaults in RAM and writes nothing
static void test_foreign(void)
{
	part_create(2u << 20);
	for (uint32_t i = 0; i < 64; i++) {
		sim_flash_data[GD77_RFOUNDRY_SETTINGS + i] = (uint8_t)(0x30 + i);
	}
	uint32_t u0 = sim_flash_units();
	CHECK(!storage_init() && storage_region() == STORAGE_REGION_FOREIGN);
	CHECK(settings_init() == SETTINGS_FOREIGN);
	settings_t *st = settings_begin();
	st->brightness = 7;
	settings_end(10);
	settings_flush();
	CHECK(sim_flash_units() == u0 && factory_intact());
	sim_flash_free();
}

// A power cut at every unit of a codeplug sector rewrite: after the next boot the sector is the old or the new one,
// never a mix, and the radio's megabyte is untouched
static void test_rewrite_cuts(void)
{
	static uint8_t old[STORAGE_SECTOR], neu[STORAGE_SECTOR];
	const uint32_t size = 2u << 20;
	part_create(size);
	uint32_t target = gd77.map->openfw_flash + 0x7B000u;
	for (unsigned i = 0; i < STORAGE_SECTOR; i++) {
		old[i] = (uint8_t)(i * 3u + 1u);
		neu[i] = (uint8_t)(i * 5u + 2u);
	}
	CHECK(storage_init() && storage_sector_write(target, old));
	uint8_t *snap = malloc(size);
	memcpy(snap, sim_flash_data, size);
	uint32_t u0 = sim_flash_units();
	CHECK(storage_sector_write(target, neu));
	uint32_t total = sim_flash_units() - u0;
	int old_seen = 0, new_seen = 0;
	for (uint32_t cut = 1; cut <= total; cut += (cut < 40 || total - cut < 40 || cut % 89 == 0) ? 1 : 11) {
		memcpy(sim_flash_data, snap, size);
		sim_flash_power_on();
		CHECK(storage_init());
		sim_flash_cut_after(cut);
		(void)storage_sector_write(target, neu);
		sim_flash_cut_after(0);
		boot();
		if (memcmp(&sim_flash_data[target], neu, STORAGE_SECTOR) == 0) {
			new_seen++;
		} else if (memcmp(&sim_flash_data[target], old, STORAGE_SECTOR) == 0) {
			old_seen++;
		} else {
			printf("FAIL gd77 rewrite: cut after %u of %u units leaves a mixed sector\n", cut, total);
			failures++;
		}
		CHECK(factory_intact());
	}
	CHECK(old_seen > 0 && new_seen > 0);
	printf("gd77 rewrite: old %d new %d (rewrite = %u units)\n", old_seen, new_seen, total);
	free(snap);
	sim_flash_free();
}

// A power cut at every unit of a settings save: the old or the new value loads
static void test_save_cuts(void)
{
	const uint32_t size = 2u << 20;
	part_create(size);
	CHECK(storage_init());
	settings_init();
	settings_t *st = settings_begin();
	st->brightness = 10;
	settings_end(1);
	CHECK(settings_flush());
	uint8_t *snap = malloc(size);
	memcpy(snap, sim_flash_data, size);
	uint32_t u0 = sim_flash_units();
	st = settings_begin();
	st->brightness = 90;
	settings_end(2);
	CHECK(settings_flush());
	uint32_t total = sim_flash_units() - u0;
	for (uint32_t cut = 1; cut <= total; cut++) {
		memcpy(sim_flash_data, snap, size);
		boot();
		st = settings_begin();
		st->brightness = 90;
		settings_end(3);
		sim_flash_cut_after(cut);
		(void)settings_flush();
		sim_flash_cut_after(0);
		boot();
		settings_t now;
		settings_read(&now);
		CHECK(now.brightness == 10 || now.brightness == 90);
		CHECK(factory_intact());
	}
	free(snap);
	sim_flash_free();
}

// ---- Calibration ----

static uint8_t eeprom[0x10000];
static int read_calls, glitch_every, fail_reads;

static bool ee_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
	(void)ctx;
	read_calls++;
	if (fail_reads > 0) {
		fail_reads--;
		return false;
	}
	if (addr + len > sizeof(eeprom)) {
		return false;
	}
	memcpy(buf, &eeprom[addr], len);
	if (glitch_every != 0 && read_calls % glitch_every == 0) {
		((uint8_t *)buf)[len / 2] ^= 0x01;	// a flipped bit on the shared bus
	}
	return true;
}

// A block that passes: type 1 range 136.0-174.0 (VHF) or 400.0-480.0 (UHF), field bytes = offset pattern, field 0x50
// within its limits
static void make_block(uint8_t *b, uint16_t lo, uint16_t hi, uint8_t seed)
{
	for (unsigned i = 0; i < GD77_CAL_BLOCK; i++) {
		b[i] = (uint8_t)(seed + i);
	}
	b[0] = 0x50; b[1] = 0x05; b[2] = 0x40; b[3] = 0x06;	// type 0 range, not checked
	b[4] = (uint8_t)lo; b[5] = (uint8_t)(lo >> 8);
	b[6] = (uint8_t)hi; b[7] = (uint8_t)(hi >> 8);
	b[0x64] = 0x1F; b[0x65] = 0x3F; b[0x66] = 0x0F;
}

static void test_cal_layout(void)
{
	// Field offsets from the block start (the 8-byte header included), as hardware-gd77.md 6.4 lists them
	static const struct { uint8_t id, size; int off; } want[] = {
		{ 0x40, 3, 0x08 }, { 0x41, 48, 0x0B }, { 0x42, 4, 0x3B }, { 0x43, 20, 0x3F }, { 0x44, 2, 0x53 },
		{ 0x01, 8, 0x55 }, { 0x30, 1, 0x5D }, { 0x31, 1, 0x5E }, { 0x32, 1, 0x5F }, { 0x33, 2, 0x60 },
		{ 0x34, 2, 0x62 }, { 0x50, 8, 0x64 }, { 0x51, 3, 0x6C },
	};
	for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		uint8_t size = 0;
		CHECK(cal_field_offset(&gd77_cal_layout, want[i].id, &size) == want[i].off && size == want[i].size);
	}
	// The last field ends at 0x6F, inside the 0x70-byte block; ids without bytes aren't fields
	CHECK(cal_field_offset(&gd77_cal_layout, 0x51, NULL) + 3 == 0x6F);
	CHECK(cal_field_offset(&gd77_cal_layout, 0x02, NULL) < 0 && cal_field_offset(&gd77_cal_layout, 0xFF, NULL) < 0);
	// A table that doesn't fit its block is refused rather than read past the end
	static const cal_field_t big[] = { { 1, 200 } };
	const cal_layout_t bad = { .size = 0x70, .header = 8, .fields = big, .count = 1 };
	CHECK(cal_field_offset(&bad, 1, NULL) < 0);
}

static void test_cal_check(void)
{
	uint8_t b[GD77_CAL_BLOCK];
	make_block(b, 1360, 1740, 0);
	CHECK(gd77_cal_check(b));
	// Each limit of the type 1 range
	static const struct { uint16_t lo, hi; bool ok; } r[] = {
		{ 1359, 1740, false }, { 1360, 1740, true }, { 4000, 5200, true }, { 4000, 5201, false },
		{ 1360, 2600, true }, { 1360, 2601, false }, { 3999, 4800, false }, { 4000, 4800, true },
		{ 1740, 1740, false }, { 1740, 1360, false }, { 0x5005, 0x4006, false },
	};
	for (unsigned i = 0; i < sizeof(r) / sizeof(r[0]); i++) {
		make_block(b, r[i].lo, r[i].hi, 0);
		CHECK(gd77_cal_check(b) == r[i].ok);
	}
	// Field 0x50's first three bytes
	make_block(b, 4000, 4800, 0);
	b[0x64] = 0x20;
	CHECK(!gd77_cal_check(b));
	make_block(b, 4000, 4800, 0);
	b[0x65] = 0x40;
	CHECK(!gd77_cal_check(b));
	make_block(b, 4000, 4800, 0);
	b[0x66] = 0x80;
	CHECK(!gd77_cal_check(b));
	make_block(b, 4000, 4800, 0);
	b[0x66] = 0x31;		// as measured on a radio
	CHECK(gd77_cal_check(b));
	// The range is little endian
	make_block(b, 4000, 4800, 0);
	uint8_t t = b[4]; b[4] = b[5]; b[5] = t;
	CHECK(!gd77_cal_check(b));
}

static void test_cal_load(void)
{
	uint8_t out[64];
	memset(eeprom, 0xFF, sizeof(eeprom));
	make_block(&eeprom[GD77_CAL_UHF_ADDR], 4000, 4800, 0x10);
	make_block(&eeprom[GD77_CAL_VHF_ADDR], 1360, 1740, 0x80);
	read_calls = glitch_every = fail_reads = 0;
	gd77_cal_load(ee_read, NULL);
	CHECK(gd77_cal_state(GD77_CAL_UHF) == CAL_BLOCK_OK && gd77_cal_state(GD77_CAL_VHF) == CAL_BLOCK_OK);
	// The band rule: 180 MHz and up is the UHF block
	CHECK(gd77_cal_band(179999999u) == GD77_CAL_VHF && gd77_cal_band(180000000u) == GD77_CAL_UHF);
	CHECK(gd77_cal_band(145500000u) == GD77_CAL_VHF && gd77_cal_band(446000000u) == GD77_CAL_UHF);
	CHECK(gd77_cal_ok(145500000u) && gd77_cal_ok(446000000u));
	// Fields come from the block of the frequency, raw
	CHECK(gd77_cal_field(446000000u, GD77_CAL_ID_41, out, sizeof(out)) == 48);
	CHECK(out[0] == (uint8_t)(0x10 + 0x0B) && out[47] == (uint8_t)(0x10 + 0x0B + 47));
	CHECK(gd77_cal_field(145500000u, GD77_CAL_ID_44, out, sizeof(out)) == 2 && out[0] == (uint8_t)(0x80 + 0x53));
	CHECK(gd77_cal_field(145500000u, GD77_CAL_ID_41, out, 4) == 4);	// truncated to the caller's room
	CHECK(gd77_cal_field(145500000u, 0x02, out, sizeof(out)) == 0);	// no bytes
	CHECK(gd77_cal_field(145500000u, 0x99, out, sizeof(out)) == 0);	// no such id
	uint16_t lo, hi;
	CHECK(gd77_cal_range(GD77_CAL_VHF, 1, &lo, &hi) && lo == 1360 && hi == 1740);
	CHECK(gd77_cal_range(GD77_CAL_UHF, 0, &lo, &hi) && lo == 0x0550 && hi == 0x0640);
	CHECK(!gd77_cal_range(GD77_CAL_UHF, 2, &lo, &hi) && !gd77_cal_range(GD77_CAL_BANDS, 0, &lo, &hi));
	CHECK(gd77_cal_raw(GD77_CAL_UHF) != NULL && memcmp(gd77_cal_raw(GD77_CAL_UHF), &eeprom[0x7C00], 0x70) == 0);
	CHECK(gd77_cal_raw(GD77_CAL_BANDS) == NULL && gd77_cal_state(GD77_CAL_BANDS) == CAL_BLOCK_NONE);

	// A VHF block that fails the check: rejected, the UHF one still used; the caller gets no bytes for VHF
	eeprom[GD77_CAL_VHF_ADDR + 0x64] = 0x77;
	gd77_cal_load(ee_read, NULL);
	CHECK(gd77_cal_state(GD77_CAL_VHF) == CAL_BLOCK_REJECTED && gd77_cal_state(GD77_CAL_UHF) == CAL_BLOCK_OK);
	CHECK(!gd77_cal_ok(145500000u) && gd77_cal_field(145500000u, GD77_CAL_ID_44, out, sizeof(out)) == 0);
	CHECK(gd77_cal_raw(GD77_CAL_VHF) == NULL);
	// Blank (never written) and all zero
	memset(&eeprom[GD77_CAL_VHF_ADDR], 0xFF, GD77_CAL_BLOCK);
	memset(&eeprom[GD77_CAL_UHF_ADDR], 0x00, GD77_CAL_BLOCK);
	gd77_cal_load(ee_read, NULL);
	CHECK(gd77_cal_state(GD77_CAL_VHF) == CAL_BLOCK_BLANK && gd77_cal_state(GD77_CAL_UHF) == CAL_BLOCK_BLANK);
	// A failed read, and two reads that disagree
	make_block(&eeprom[GD77_CAL_UHF_ADDR], 4000, 4800, 0x10);
	make_block(&eeprom[GD77_CAL_VHF_ADDR], 1360, 1740, 0x80);
	fail_reads = 1;
	read_calls = 0;
	glitch_every = 3;	// the second read of the second block (the first block stops at its failed read)
	gd77_cal_load(ee_read, NULL);
	CHECK(gd77_cal_state(GD77_CAL_UHF) == CAL_BLOCK_READ_FAILED && gd77_cal_state(GD77_CAL_VHF) == CAL_BLOCK_READ_FAILED);
	glitch_every = 0;
	gd77_cal_load(ee_read, NULL);
	CHECK(gd77_cal_state(GD77_CAL_UHF) == CAL_BLOCK_OK && gd77_cal_state(GD77_CAL_VHF) == CAL_BLOCK_OK);
	// The radio code's point from the loaded blocks (the conversion itself is gd77CalTest): the UHF block's
	// fill pattern puts its two-point bias (0x1918) above the limit, so no TX point, but its receive side is used
	gd77_cal_point_t pt;
	memset(&pt, 0x55, sizeof(pt));
	CHECK(!gd77_cal_at(446000000u, &pt) && !pt.valid && pt.rx_valid && pt.power_drive[0] == GD77_CAL_SAFE_DRIVE &&
	      pt.power_drive[1] == GD77_CAL_SAFE_DRIVE);
	// The generic band lookup outside every band
	static const cal_band_t one[] = { { 100, 200, 0 } };
	CHECK(cal_band_index(one, 1, 99) < 0 && cal_band_index(one, 1, 200) == 0 && cal_band_index(one, 1, 201) < 0);
}

int main(void)
{
	test_map();
	test_inplace_pieces();
	test_logical();
	test_store(2u << 20);
	test_store(4u << 20);
	test_small_part();
	test_inplace_writes();
	test_inplace_cuts();
	test_foreign();
	test_rewrite_cuts();
	test_save_cuts();
	test_cal_layout();
	test_cal_check();
	test_cal_load();
	printf("# gd77StorageTest %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
	return failures ? 1 : 0;
}

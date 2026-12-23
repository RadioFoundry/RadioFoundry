// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// drivers/flash/spi_nor against a model of a W25Q / GD25Q class chip at the SPI bus (the command set of the Winbond
// W25Q128JV and GigaDevice GD25Q128 data sheets: 03 read, 0B fast read, 02 page program, 20 sector erase, D8 64 KB
// block erase, C7 chip erase, 06 write enable, 05 / 35 / 15 status, 9F JEDEC ID, 48 security register read, 4B unique ID).
// The model keeps what the driver must get right:
// erase sets a 4 KB sector to 0xFF, programming only clears bits, a page program that runs past the end of its
// 256-byte page wraps to the start of the same page, program and erase need the write enable latch (and clear it),
// the chip stays busy for a while after each, addresses wrap at the chip's size (3-byte addresses reach 16 MB). It
// can fail the bus, refuse the write enable (write protected), stay busy forever and lose power in the middle of a
// program or an erase. Then core/storage and core/settings run on the driver as the boards wire it (16 MB and 1 MB
// parts), with power cuts at every program / erase of a settings save and a codeplug sector rewrite. Every command any
// test sent is checked at the end: none may erase or program a security register (the factory calibration lives
// there) or write a status register other than volatile, to clear block protection. A board's own storage test includes this file with SPI_NOR_TEST_LIB defined and
// brings its own main (boards/<id>/tests).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "flash/spi_nor/spi_nor.h"
#include "storage/storage.h"
#include "settings/settings.h"
#include "hal_time.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}
void storage_quick_lock(void) {}
void storage_quick_unlock(void) {}

static uint32_t delays_ms;
void hal_delay_ms(uint32_t ms) { delays_ms += ms; }
void hal_delay_us(uint32_t us) { (void)us; }
uint32_t hal_millis(void) { return 0; }

// ---- The chip model ----

static struct {
	uint8_t *mem;
	uint32_t size;		// the array (power of two); addresses wrap at it
	uint8_t id[3];
	uint8_t security[3][256];
	uint8_t uid[16];
	bool wel;		// write enable latch
	uint32_t busy;		// status polls left that still read busy
	uint32_t busy_polls;	// busy polls after a program / erase (UINT32_MAX: stuck)
	bool protect;		// write enable refused (WP / block protect)
	uint8_t sr1, sr2;	// status registers 1 and 2 (bits the driver may read: SR1 protect bits, SR2 as is)
	bool sr_locked;		// status register writes ignored (SRP with WP held low)
	bool vwe;		// 0x50 sent: the next status register write is volatile
	uint32_t sr_writes, sr_nv_writes, lb_changes;	// status writes, ones without 0x50 first, OTP lock bits touched
	// The command in progress (chip select low)
	bool selected;
	uint32_t pos;		// bytes clocked in this command
	uint8_t cmd;
	uint32_t addr;
	uint8_t page[256];	// page program data, by offset in the page
	bool page_set[256];
	uint32_t data_len;	// page program bytes clocked in
	// Bookkeeping and faults
	uint32_t selects, deselects, outside;	// xfer while not selected
	uint32_t programs, erases;		// operations done
	uint32_t block_erases, chip_erases;
	uint32_t page_overruns;			// page programs longer than the room to the page end
	uint32_t violations;			// programmed a 1 over a 0
	uint32_t fail_xfer_at;			// fail the n-th xfer from now (0 = never)
	uint32_t ops_left;			// program / erase operations before the power goes (0 = not armed)
	bool cut;				// no power: every transfer fails
	uint32_t status_reads[3];
} chip;

// Every command byte seen, over all tests (chip_create doesn't clear it)
static uint32_t cmds_seen[256];

static void chip_create(uint32_t size, uint8_t mfr, uint8_t type, uint8_t cap)
{
	free(chip.mem);
	memset(&chip, 0, sizeof(chip));
	chip.mem = malloc(size);
	memset(chip.mem, 0xFF, size);
	chip.size = size;
	chip.id[0] = mfr;
	chip.id[1] = type;
	chip.id[2] = cap;
	chip.busy_polls = 2;
	chip.sr2 = 0x10;	// LB2 set: a security register locked at the factory
	for (int r = 0; r < 3; r++) {
		for (int i = 0; i < 256; i++) {
			chip.security[r][i] = (uint8_t)(r * 0x40 + i);
		}
	}
}

static void chip_power_on(void)
{
	chip.cut = false;
	chip.ops_left = 0;
	chip.wel = false;
	chip.busy = 0;
	chip.selected = false;
}

// One program or erase starts: false when the power goes in the middle of it
static bool chip_op_survives(void)
{
	if (chip.ops_left == 0) {
		return true;
	}
	if (--chip.ops_left == 0) {
		chip.cut = true;
		return false;
	}
	return true;
}

// Block protection, simplified: any BP bit or CMP protects the whole array
static bool chip_protected(void)
{
	return (chip.sr1 & 0x7C) != 0 || (chip.sr2 & 0x40) != 0;
}

static void chip_execute(void)
{
	if ((chip.cmd == 0x02 || chip.cmd == 0x20) && chip_protected()) {
		chip.wel = false;	// accepted, ignored (issue 648)
		return;
	}
	if (chip.cmd == 0x02 && chip.pos >= 4 && chip.wel && chip.busy == 0) {
		uint32_t base = (chip.addr % chip.size) & ~0xFFu;
		bool whole = chip_op_survives();
		unsigned done = 0;
		for (unsigned i = 0; i < 256; i++) {
			if (!chip.page_set[i]) {
				continue;
			}
			if (!whole && done++ >= chip.data_len / 2) {
				break;		// torn: only part of the page programmed
			}
			if ((chip.page[i] & ~chip.mem[base + i]) != 0) {
				chip.violations++;
			}
			chip.mem[base + i] &= chip.page[i];
		}
		chip.programs++;
		chip.wel = false;
		chip.busy = chip.busy_polls;
	} else if (chip.cmd == 0x20 && chip.pos == 4 && chip.wel && chip.busy == 0) {
		uint32_t base = (chip.addr % chip.size) & ~0xFFFu;
		if (chip_op_survives()) {
			memset(&chip.mem[base], 0xFF, 4096);
		} else {
			memset(&chip.mem[base], 0xFF, 1024);	// torn: part erased, the rest scrambled
			for (uint32_t i = 1024; i < 4096; i++) {
				chip.mem[base + i] ^= (uint8_t)(i * 29u);
			}
		}
		chip.erases++;
		chip.wel = false;
		chip.busy = chip.busy_polls;
	} else if (chip.cmd == 0xD8 && chip.pos == 4 && chip.wel && chip.busy == 0) {
		memset(&chip.mem[(chip.addr % chip.size) & ~0xFFFFu], 0xFF, 0x10000);
		chip.block_erases++;
		chip.wel = false;
		chip.busy = chip.busy_polls;
	} else if (chip.cmd == 0xC7 && chip.pos == 1 && chip.wel && chip.busy == 0) {
		memset(chip.mem, 0xFF, chip.size);
		chip.chip_erases++;
		chip.wel = false;
		chip.busy = chip.busy_polls;
	}
}

static void bus_select(bool active)
{
	if (active) {
		chip.selects++;
		chip.selected = true;
		chip.pos = 0;
		chip.data_len = 0;
		memset(chip.page_set, 0, sizeof(chip.page_set));
	} else {
		chip.deselects++;
		if (chip.selected && !chip.cut) {
			chip_execute();
		}
		chip.selected = false;
	}
}

static uint8_t chip_byte(uint8_t in)
{
	uint32_t p = chip.pos++;
	if (p == 0) {
		cmds_seen[in]++;
		chip.cmd = in;
		chip.addr = 0;
		if (in == 0x06 && !chip.protect && chip.busy == 0) {
			chip.wel = true;
		}
		if (in == 0x50) {
			chip.vwe = true;
			return 0xFF;
		}
		if (in != 0x01 && in != 0x31) {
			chip.vwe = false;
		}
		return 0xFF;
	}
	switch (chip.cmd) {
	case 0x01:
	case 0x31:
		if (p == 1) {
			chip.sr_writes++;
			chip.sr_nv_writes += !chip.vwe;
			if ((chip.vwe || chip.wel) && !chip.sr_locked) {
				if (chip.cmd == 0x01) {
					chip.sr1 = (uint8_t)((chip.sr1 & 0x03) | (in & 0xFC));
				} else {
					chip.lb_changes += ((in ^ chip.sr2) & 0x38) != 0;
					chip.sr2 = (uint8_t)((in & ~0x38) | (chip.sr2 & 0x38));
				}
			}
			chip.vwe = false;
			chip.wel = false;
		}
		return 0xFF;
	case 0x05:
	case 0x35:
	case 0x15: {
		int which = chip.cmd == 0x05 ? 0 : chip.cmd == 0x35 ? 1 : 2;
		chip.status_reads[which]++;
		if (which != 0) {
			return which == 1 ? chip.sr2 : 0x20;
		}
		uint8_t st = (uint8_t)((chip.busy != 0 ? 0x01 : 0) | (chip.wel ? 0x02 : 0) | (chip.sr1 & 0xFC));
		if (chip.busy != 0 && chip.busy != UINT32_MAX) {
			chip.busy--;
		}
		return st;
	}
	case 0x9F:
		return p <= 3 ? chip.id[p - 1] : 0xFF;
	case 0x4B:
		return p >= 5 && p < 5 + sizeof(chip.uid) ? chip.uid[p - 5] : 0xFF;	// four dummy bytes, then the ID
	case 0x03:
	case 0x0B:
	case 0x02:
	case 0x20:
	case 0xD8:
	case 0x48:
		if (p <= 3) {
			chip.addr = (chip.addr << 8) | in;
			return 0xFF;
		}
		if (chip.cmd == 0x03) {
			return chip.busy != 0 ? 0xFF : chip.mem[chip.addr++ % chip.size];
		}
		if (chip.cmd == 0x0B) {
			if (p == 4) {
				return 0x5A;	// the dummy byte: data a driver that skips it would take as the first byte
			}
			return chip.busy != 0 ? 0xFF : chip.mem[chip.addr++ % chip.size];
		}
		if (chip.cmd == 0x48) {
			if (p == 4) {
				return 0xFF;	// dummy
			}
			uint32_t a = chip.addr++;
			unsigned reg = (a >> 12) & 0xF;
			return reg >= 1 && reg <= 3 ? chip.security[reg - 1][a & 0xFF] : 0xFF;
		}
		if (chip.cmd == 0x02) {
			uint32_t off = (chip.addr + chip.data_len) & 0xFFu;	// wraps inside the page
			if (chip.data_len == 256u - (chip.addr & 0xFFu)) {
				chip.page_overruns++;
			}
			chip.page[off] = in;
			chip.page_set[off] = true;
			chip.data_len++;
		}
		return 0xFF;
	default:
		return 0xFF;
	}
}

static bool bus_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	if (chip.fail_xfer_at != 0 && --chip.fail_xfer_at == 0) {
		return false;
	}
	if (chip.cut) {
		return false;
	}
	if (!chip.selected) {
		chip.outside++;
		return false;
	}
	for (uint32_t i = 0; i < len; i++) {
		uint8_t out = chip_byte(tx != NULL ? tx[i] : 0xFF);
		if (rx != NULL) {
			rx[i] = out;
		}
	}
	return true;
}

static const spi_bus_t bus = { .select = bus_select, .xfer = bus_xfer };

// ---- The driver ----

static void test_probe(void)
{
	spi_nor_t nor = { .bus = &bus };
	static const struct {
		uint8_t mfr, type, cap;
		uint32_t size;
		bool ok;
	} ids[] = {
		{ 0xEF, 0x40, 0x18, 16u << 20, true },	// W25Q128JV: 16 MB
		{ 0xC8, 0x40, 0x18, 16u << 20, true },	// GD25Q128
		{ 0x85, 0x20, 0x18, 16u << 20, true },	// PY25Q128HA (#1701)
		{ 0x68, 0x40, 0x18, 16u << 20, true },	// BY25Q128
		{ 0xC8, 0x40, 0x14, 1u << 20, true },	// GD25Q80
		// Not a family in flash/flash_parts.h: the size still comes from the capacity code
		{ 0x20, 0x40, 0x18, 16u << 20, true },
		{ 0xEF, 0x20, 0x18, 16u << 20, true },
		{ 0x85, 0x40, 0x18, 16u << 20, true },
		{ 0xC2, 0x20, 0x14, 1u << 20, true },
		{ 0xEF, 0x40, 0x17, 8u << 20, true },	// W25Q64: 8 MB
		{ 0xEF, 0x40, 0x14, 1u << 20, true },	// W25Q80: 1 MB
		{ 0xEF, 0x40, 0x10, 64u << 10, true },	// W25X05 class: 64 KB
		{ 0xEF, 0x40, 0x0F, 0, true },		// capacity code not known: size 0
		{ 0x85, 0x20, 0x01, 0, true },
		// Larger than 3-byte addresses reach: the driver can only address the first 16 MB (above that a read
		// or a program would wrap to the bottom of the chip, where the codeplug and the calibration are)
		{ 0xEF, 0x40, 0x19, 16u << 20, true },	// W25Q256: 32 MB
		{ 0xEF, 0x40, 0x20, 16u << 20, true },	// W25Q512: 64 MB (Winbond's code after 0x19 is 0x20)
		{ 0xEF, 0x40, 0x21, 16u << 20, true },	// W25Q01: 128 MB
		{ 0x00, 0x00, 0x00, 0, false },		// bus stuck low
		{ 0xFF, 0xFF, 0xFF, 0, false },		// nothing drives MISO
		{ 0x00, 0x00, 0x18, 0, false },
	};
	for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
		chip_create(64u << 10, ids[i].mfr, ids[i].type, ids[i].cap);
		nor.size = 123;
		bool ok = spi_nor_probe(&nor);
		CHECK(ok == ids[i].ok);
		if (ok != ids[i].ok || nor.size != ids[i].size) {
			printf("FAIL probe %02X %02X %02X: ok %d size 0x%X (want %d 0x%X)\n", ids[i].mfr, ids[i].type,
			       ids[i].cap, ok, nor.size, ids[i].ok, ids[i].size);
			failures++;
		}
		if (ok) {
			CHECK(nor.manufacturer == ids[i].mfr && nor.device == ((ids[i].type << 8) | ids[i].cap));
		} else {
			CHECK(nor.manufacturer == 0 && nor.device == 0 && nor.size == 0);
		}
		CHECK(chip.selects == chip.deselects && chip.outside == 0 && chip.sr_writes == 0);
		CHECK(nor.protect == 0);
	}
	// The bus fails: false, nothing filled in, chip select released
	chip_create(64u << 10, 0xEF, 0x40, 0x18);
	chip.fail_xfer_at = 1;
	CHECK(!spi_nor_probe(&nor) && nor.size == 0 && nor.manufacturer == 0);
	CHECK(chip.selects == chip.deselects && !chip.selected);
	chip.fail_xfer_at = 2;			// the command goes out, the ID doesn't come back
	CHECK(!spi_nor_probe(&nor) && nor.size == 0);
	CHECK(chip.selects == chip.deselects && !chip.selected);
}

// A chip that arrives with block protection set (issue 648): cleared at probe, volatile, the OTP lock bits untouched
static void test_unprotect(void)
{
	spi_nor_t nor = { .bus = &bus };
	static const struct {
		uint8_t sr1, sr2;
		bool locked;
		uint8_t protect;
		bool works;
	} cases[] = {
		{ 0x1C, 0x10, false, 0x1D, true },	// BP0-BP2
		{ 0x7C, 0x10, false, 0x7D, true },	// every protect bit of SR1
		{ 0x00, 0x50, false, 0x81, true },	// CMP alone: the whole chip
		{ 0x04, 0x52, false, 0x85, true },	// BP0 and CMP, QE kept
		{ 0x9C, 0x11, true, 0x1C, false },	// SRP with WP low: the writes are ignored, so not cleared
	};
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		chip_create(1u << 20, 0xEF, 0x40, 0x14);
		chip.sr1 = cases[i].sr1;
		chip.sr2 = cases[i].sr2;
		chip.sr_locked = cases[i].locked;
		uint8_t sr2_was = chip.sr2;
		CHECK(spi_nor_probe(&nor) && nor.size == (1u << 20));
		CHECK(nor.protect == cases[i].protect);
		CHECK(chip.sr_nv_writes == 0 && chip.lb_changes == 0 && (chip.sr2 & 0xBF) == (sr2_was & 0xBF));
		CHECK(chip.selects == chip.deselects && chip.outside == 0);
		uint8_t b = 0x5A, r = 0;
		bool ok = spi_nor_erase_sector(&nor, 0) && spi_nor_program(&nor, 0, &b, 1) && spi_nor_read(&nor, 0, &r, 1);
		CHECK(ok && (r == 0x5A) == cases[i].works);
	}
	// A part the table doesn't know: used, its status registers left alone (their bits differ between makers)
	chip_create(1u << 20, 0x20, 0x40, 0x14);
	chip.sr1 = 0x1C;
	CHECK(spi_nor_probe(&nor) && nor.size == (1u << 20) && nor.protect == 0 && chip.sr_writes == 0 &&
	      chip.sr1 == 0x1C);
}

static void test_read_program_erase(void)
{
	spi_nor_t nor = { .bus = &bus };
	uint8_t b[1024], r[1024];

	chip_create(1u << 20, 0xEF, 0x40, 0x14);
	CHECK(spi_nor_probe(&nor) && nor.size == (1u << 20));
	// Zero lengths: no bus traffic
	uint32_t s0 = chip.selects;
	CHECK(spi_nor_read(&nor, 0x100, r, 0) && spi_nor_program(&nor, 0x100, b, 0) &&
	      spi_nor_read_security(&nor, 0x1000, r, 0));
	CHECK(chip.selects == s0);

	// A program across three pages (16 + 256 + 28 bytes): split at the page ends, each page after a write enable
	for (unsigned i = 0; i < sizeof(b); i++) {
		b[i] = (uint8_t)(i * 7u + 3u);
	}
	uint32_t p0 = chip.programs;
	CHECK(spi_nor_program(&nor, 0x30F0, b, 300));
	CHECK(chip.programs == p0 + 3 && chip.page_overruns == 0 && chip.violations == 0);
	CHECK(memcmp(&chip.mem[0x30F0], b, 300) == 0);
	CHECK(chip.mem[0x30EF] == 0xFF && chip.mem[0x30F0 + 300] == 0xFF && chip.mem[0x3000] == 0xFF);
	CHECK(!chip.wel && chip.busy == 0);	// waited until done
	// Read it back, also across the pages and in odd lengths
	memset(r, 0, sizeof(r));
	CHECK(spi_nor_read(&nor, 0x30F0, r, 300) && memcmp(r, b, 300) == 0);
	CHECK(spi_nor_read(&nor, 0x30F1, r, 1) && r[0] == b[1]);
	// A whole page, page aligned: one program
	p0 = chip.programs;
	CHECK(spi_nor_program(&nor, 0x5000, b, 256) && chip.programs == p0 + 1);
	// Programming again only clears bits (the driver doesn't erase): the caller's business
	uint8_t z = 0x0F;
	CHECK(spi_nor_program(&nor, 0x5000, &z, 1) && chip.mem[0x5000] == (b[0] & 0x0F));
	chip.violations = 0;			// (that one was on purpose)

	// Sector erase: the sector holding addr, aligned down; the neighbors untouched
	memset(&chip.mem[0x6FFF], 0x00, 0x1002);
	CHECK(spi_nor_erase_sector(&nor, 0x7ABC));
	CHECK(chip.mem[0x6FFF] == 0x00 && chip.mem[0x7000] == 0xFF && chip.mem[0x7FFF] == 0xFF && chip.mem[0x8000] == 0x00);
	CHECK(!chip.wel && chip.selects == chip.deselects && chip.outside == 0);

	// Busy waits: the erase may take long (1 ms polls, up to the data sheet's 400 ms and some), a program not
	delays_ms = 0;
	chip.busy_polls = 300;
	CHECK(spi_nor_erase_sector(&nor, 0x9000) && delays_ms >= 299 && delays_ms <= 300);
	delays_ms = 0;
	chip.busy_polls = 30;			// a program that doesn't finish within its limit
	CHECK(!spi_nor_program(&nor, 0xA000, b, 4));
	CHECK(delays_ms > 3 && delays_ms < 30);
	chip.busy_polls = UINT32_MAX;		// stuck busy: the erase gives up instead of hanging
	chip.busy = 0;
	delays_ms = 0;
	CHECK(!spi_nor_erase_sector(&nor, 0xB000));
	CHECK(delays_ms >= 400 && delays_ms <= 1001);
	chip.busy = 0;
	chip.busy_polls = 2;

	// Write protected: the write enable latch doesn't set, nothing is sent
	chip.protect = true;
	p0 = chip.programs;
	uint32_t e0 = chip.erases;
	CHECK(!spi_nor_program(&nor, 0xC000, b, 16) && !spi_nor_erase_sector(&nor, 0x1000));
	CHECK(chip.programs == p0 && chip.erases == e0 && chip.mem[0xC000] == 0xFF);
	chip.protect = false;

	// A bus failure in each transfer of a program: false, chip select always released
	for (uint32_t k = 1; k <= 8; k++) {
		chip.fail_xfer_at = k;
		bool ok = spi_nor_program(&nor, 0xD0F0, b, 32);	// two pages
		CHECK(!ok || chip.fail_xfer_at != 0);
		CHECK(chip.selects == chip.deselects && !chip.selected);
		chip.fail_xfer_at = 0;
		chip.busy = 0;
		chip.wel = false;
	}
	for (uint32_t k = 1; k <= 4; k++) {
		chip.fail_xfer_at = k;
		CHECK(!spi_nor_erase_sector(&nor, 0xE000) || chip.fail_xfer_at != 0);
		chip.fail_xfer_at = 0;
		chip.busy = 0;
		chip.wel = false;
	}
	chip.fail_xfer_at = 2;			// the read's data phase
	CHECK(!spi_nor_read(&nor, 0, r, 16));
	chip.fail_xfer_at = 0;
	CHECK(chip.selects == chip.deselects && chip.outside == 0);

	// Status registers 1..3; anything else refused without bus traffic
	uint8_t st = 0xAA;
	CHECK(spi_nor_status(&nor, 1, &st) && st == 0x00);
	CHECK(spi_nor_status(&nor, 2, &st) && st == 0x10);
	CHECK(spi_nor_status(&nor, 3, &st) && st == 0x20);
	s0 = chip.selects;
	CHECK(!spi_nor_status(&nor, 0, &st) && !spi_nor_status(&nor, 4, &st) && chip.selects == s0);

	// Security registers (W25Q: reg << 12 | offset, a dummy byte after the address)
	CHECK(spi_nor_read_security(&nor, (2u << 12) | 0x10, r, 4));
	CHECK(r[0] == 0x50 && r[1] == 0x51 && r[3] == 0x53);
	CHECK(spi_nor_read_security(&nor, (3u << 12) | 0xFE, r, 2) && r[0] == 0x7E && r[1] == 0x7F);

	// Unique ID (0x4B, four dummy bytes, 16 bytes)
	uint8_t id[SPI_NOR_UID_LEN];
	for (unsigned i = 0; i < sizeof(chip.uid); i++) {
		chip.uid[i] = (uint8_t)(0xA0 + i);
	}
	CHECK(spi_nor_read_uid(&nor, id) && id[0] == 0xA0 && id[15] == 0xAF);
	CHECK(chip.violations == 0 && chip.page_overruns == 0);
}

// ---- core/storage and core/settings on the driver, as a board wires them ----

static spi_nor_t board_nor = { .bus = &bus };
static bool board_ready;

static bool f_init(void)
{
	board_ready = spi_nor_probe(&board_nor) && board_nor.size != 0;
	return board_ready;
}
static bool in_range(uint32_t addr, uint32_t len)
{
	return board_ready && addr < board_nor.size && len <= board_nor.size - addr;
}
static bool f_read(uint32_t addr, void *buf, uint32_t len)
{
	return in_range(addr, len) && spi_nor_read(&board_nor, addr, buf, len);
}
static bool f_write(uint32_t addr, const void *buf, uint32_t len)
{
	return in_range(addr, len) && spi_nor_program(&board_nor, addr, buf, len);
}
static bool f_erase(uint32_t addr)
{
	return in_range(addr, 1) && spi_nor_erase_sector(&board_nor, addr);
}

// The DM-1701's map (docs/spec/settings-store.md 1)
static const hal_flash_map_t map16 = {
	.settings_addr = 0x011000u, .settings_size = 0x8000u, .journal_addr = 0x019000u,
	.openfw_eeprom = 0, .openfw_flash = 0x020000u, .openfw_end = 0xE00000u,
	.calibration_addr = 0x010000u, .calibration_size = 0x200u,
	.native_addr = 0xE00000u, .native_size = 0x100000u,
	.staging_addr = 0xF00000u, .staging_size = 0x40000u,
};

static hal_flash_t flash = {
	.init = f_init, .erase_size = SPI_NOR_SECTOR_SIZE, .read = f_read, .write = f_write, .erase = f_erase,
	.map = &map16,
};

const board_t board = { .name = "spinor", .flash = &flash };

static bool boot(void)
{
	chip_power_on();
	flash.size = flash.init() ? board_nor.size : 0;
	bool ok = storage_init();
	settings_init();
	return ok;
}

static void fill(uint8_t *b, uint8_t seed)
{
	for (unsigned i = 0; i < STORAGE_SECTOR; i++) {
		b[i] = (uint8_t)(seed ^ (i * 11u) ^ (i >> 5));
	}
}

static uint8_t cal[0x200];

static void put_calibration(void)
{
	for (unsigned i = 0; i < sizeof(cal); i++) {
		cal[i] = (uint8_t)(i * 3u + 1u);
	}
	memcpy(&chip.mem[map16.calibration_addr], cal, sizeof(cal));
}

static bool calibration_intact(void)
{
	return memcmp(&chip.mem[map16.calibration_addr], cal, sizeof(cal)) == 0;
}

static void test_store_16mb(void)
{
	uint8_t a[STORAGE_SECTOR], b[STORAGE_SECTOR];
	settings_t s;

	chip_create(16u << 20, 0xEF, 0x40, 0x18);
	put_calibration();
	CHECK(boot() && flash.size == (16u << 20));
	// The top of the chip: a staging sector rewrite and a native area erase reach the last megabyte
	fill(a, 1);
	CHECK(storage_sector_write(0xFFF000u, a) && memcmp(&chip.mem[0xFFF000u], a, sizeof(a)) == 0);
	CHECK(chip.mem[0] == 0xFF && chip.mem[0xFFF] == 0xFF);	// no wrap to the bottom
	static const uint8_t magic[4] = { 0x4F, 0x44, 0x52, 0x4E };
	CHECK(f_write(map16.native_addr, magic, 4) && f_write(map16.native_addr + 0xFF000u, a, 64));
	CHECK(storage_native_erase() == STORAGE_NATIVE_ERASED);
	CHECK(chip.mem[map16.native_addr] == 0xFF && chip.mem[map16.native_addr + 0xFF000u] == 0xFF);
	CHECK(!storage_sector_write(16u << 20, a));		// past the end
	// Settings round trip through the driver
	settings_begin()->squelch = 6;
	settings_end(1);
	CHECK(settings_flush());
	CHECK(boot());
	settings_read(&s);
	CHECK(s.squelch == 6);
	// A codeplug range across a sector end
	fill(b, 9);
	CHECK(storage_write(0x20FF0u, b, 64) && memcmp(&chip.mem[0x20FF0u], b, 64) == 0);
	CHECK(calibration_intact() && chip.violations == 0 && chip.page_overruns == 0);
}

// A 1 MB part with the 16 MB part's map: the areas past its end are refused, the low ones work, and nothing wraps
// onto the bottom of the chip
static void test_store_small_part(void)
{
	uint8_t a[STORAGE_SECTOR];

	chip_create(1u << 20, 0xEF, 0x40, 0x14);
	put_calibration();
	uint8_t low[64];
	memset(low, 0x5A, sizeof(low));
	memcpy(&chip.mem[0x0], low, sizeof(low));		// the open-firmware "EEPROM" image's first bytes
	CHECK(boot() && flash.size == (1u << 20));
	fill(a, 4);
	CHECK(!storage_sector_write(0xF00000u, a));		// the staging area isn't there
	CHECK(storage_native_erase() == STORAGE_NATIVE_FAILED);
	CHECK(!storage_write(0xFFFFF0u, a, 32));
	CHECK(storage_sector_write(0x21000u, a) && memcmp(&chip.mem[0x21000u], a, sizeof(a)) == 0);
	settings_begin()->squelch = 2;
	settings_end(1);
	CHECK(settings_flush());
	CHECK(memcmp(&chip.mem[0x0], low, sizeof(low)) == 0 && calibration_intact());
	CHECK(chip.violations == 0);
}

// Power cuts at every program and erase of a settings save and of a codeplug sector rewrite, with the page
// programs and erases torn as the chip tears them: after the next boot the old or the new content, whole; the
// calibration copy untouched every time
static void test_store_cuts(void)
{
	uint8_t old[STORAGE_SECTOR], neu[STORAGE_SECTOR];
	const uint32_t target = 0x40000u;
	settings_t s;

	fill(old, 0x11);
	fill(neu, 0xC3);
	// How many operations a rewrite takes
	chip_create(16u << 20, 0xEF, 0x40, 0x18);
	put_calibration();
	boot();
	storage_sector_write(target, old);
	uint32_t ops0 = chip.programs + chip.erases;
	storage_sector_write(target, neu);
	uint32_t total = chip.programs + chip.erases - ops0;
	uint8_t *snap = malloc(16u << 20);
	int old_seen = 0, new_seen = 0;
	for (uint32_t cut = 1; cut <= total; cut++) {
		chip_create(16u << 20, 0xEF, 0x40, 0x18);
		put_calibration();
		boot();
		storage_sector_write(target, old);
		chip.ops_left = cut;
		bool ok = storage_sector_write(target, neu);
		CHECK(!ok || !chip.cut);
		boot();
		if (memcmp(&chip.mem[target], neu, STORAGE_SECTOR) == 0) {
			new_seen++;
		} else if (memcmp(&chip.mem[target], old, STORAGE_SECTOR) == 0) {
			old_seen++;
		} else {
			printf("FAIL spi_nor journal: cut at operation %u of %u leaves a mixed sector\n", cut, total);
			failures++;
		}
		CHECK(calibration_intact());
	}
	CHECK(old_seen > 0 && new_seen > 0);

	// A settings save, at a sector change (the save that erases the next ring sector) and inside a sector
	for (int variant = 0; variant < 2; variant++) {
		uint32_t saves_before = variant == 0 ? 15 : 3;	// (slot 0 holds the ownership mark)
		uint32_t n_ops = 0;
		old_seen = new_seen = 0;
		// cut 0: no cut, counts the operations of the save; the last cut point is past them (no cut either)
		for (uint32_t cut = 0; cut == 0 || cut <= n_ops + 1; cut++) {
			chip_create(16u << 20, 0xEF, 0x40, 0x18);
			put_calibration();
			boot();
			for (uint32_t i = 1; i <= saves_before; i++) {
				settings_begin()->vfo_rx_hz = 430000000u + i;
				settings_end(i);
				settings_flush();
			}
			memcpy(snap, chip.mem, 16u << 20);
			ops0 = chip.programs + chip.erases;
			chip.ops_left = cut;
			settings_begin()->vfo_rx_hz = 145000000u;
			settings_end(100);
			settings_flush();
			if (cut == 0) {
				n_ops = chip.programs + chip.erases - ops0;
			}
			boot();
			settings_read(&s);
			if (s.vfo_rx_hz == 145000000u) {
				new_seen++;
			} else if (s.vfo_rx_hz == 430000000u + saves_before) {
				old_seen++;
			} else {
				printf("FAIL spi_nor settings: cut %u after %u saves loads %u\n", cut, saves_before, s.vfo_rx_hz);
				failures++;
			}
			CHECK(calibration_intact());
			// Nothing outside the ring changed
			CHECK(memcmp(snap, chip.mem, map16.settings_addr) == 0);
			CHECK(memcmp(snap + map16.journal_addr, chip.mem + map16.journal_addr,
				     (16u << 20) - map16.journal_addr) == 0);
		}
		CHECK(new_seen > 0 && old_seen > 0);
	}
	free(snap);
	CHECK(chip.violations == 0 && chip.page_overruns == 0);
}

// Fast read (0x0B, one dummy byte), the 64 KB block erase and the chip erase, each with its bounded wait
static void test_fast_read_block_chip(void)
{
	spi_nor_t nor = { .bus = &bus, .fast_read = true };
	uint8_t b[300], r[300];

	chip_create(2u << 20, 0xEF, 0x40, 0x15);
	CHECK(spi_nor_probe(&nor) && nor.size == (2u << 20) && nor.fast_read);
	for (unsigned i = 0; i < sizeof(b); i++) {
		b[i] = (uint8_t)(i * 13u + 1u);
	}
	CHECK(spi_nor_program(&nor, 0x1230F0, b, sizeof(b)));
	memset(r, 0, sizeof(r));
	CHECK(spi_nor_read(&nor, 0x1230F0, r, sizeof(r)) && memcmp(r, b, sizeof(r)) == 0);
	CHECK(spi_nor_read(&nor, 0x1230F5, r, 1) && r[0] == b[5]);

	// Block erase: the 64 KB block holding addr, aligned down; its neighbors untouched
	chip.mem[0x10FFFF] = 0x00;
	chip.mem[0x130000] = 0x00;
	uint32_t e0 = chip.block_erases;
	CHECK(spi_nor_erase_block(&nor, 0x12ABCD));
	CHECK(chip.block_erases == e0 + 1 && chip.mem[0x1230F0] == 0xFF && chip.mem[0x12FFFF] == 0xFF);
	CHECK(chip.mem[0x10FFFF] == 0x00 && chip.mem[0x130000] == 0x00);
	CHECK(!chip.wel && chip.busy == 0);

	// Write protected: refused before any erase
	chip.protect = true;
	CHECK(!spi_nor_erase_block(&nor, 0x120000) && !spi_nor_erase_chip(&nor));
	CHECK(chip.block_erases == e0 + 1 && chip.chip_erases == 0 && chip.mem[0x130000] == 0x00);
	chip.protect = false;

	// A chip that never finishes: the wait gives up instead of hanging
	chip.busy_polls = UINT32_MAX;
	CHECK(!spi_nor_erase_block(&nor, 0x140000));
	chip_power_on();
	chip.busy_polls = 2;

	// Chip erase: everything 0xFF
	CHECK(spi_nor_erase_chip(&nor) && chip.chip_erases == 1);
	CHECK(chip.mem[0x10FFFF] == 0xFF && chip.mem[0x130000] == 0xFF && !chip.wel && chip.busy == 0);
	CHECK(chip.violations == 0 && chip.page_overruns == 0);
	// The block and chip erase are sent on purpose here only; test_commands_sent checks no other test sends them
	cmds_seen[0xD8] = 0;
	cmds_seen[0xC7] = 0;
}

// Over every test: only the commands the driver is meant to send. None may erase (0x44) or program (0x42) a security
// register, write status register 3 (0x11) or erase more than a sector. Status registers 1 and 2 (0x01, 0x31) only
// after 0x50, volatile, so the security register lock bits can't be set (checked per write). 0x4B reads the unique ID
static void test_commands_sent(void)
{
	static const uint8_t allowed[] = { 0x03, 0x0B, 0x02, 0x20, 0x06, 0x05, 0x35, 0x15, 0x9F, 0x48, 0x4B, 0x50, 0x01, 0x31 };
	for (unsigned c = 0; c < 256; c++) {
		bool ok = false;
		for (unsigned i = 0; i < sizeof allowed; i++) {
			ok |= allowed[i] == c;
		}
		if (!ok && cmds_seen[c] != 0) {
			printf("FAIL spi_nor: command 0x%02X sent %u times\n", c, cmds_seen[c]);
			failures++;
		}
	}
#ifndef SPI_NOR_TEST_LIB
	CHECK(cmds_seen[0x48] != 0 && cmds_seen[0x20] != 0);	// the tests did read security registers and erase
#endif
}

#ifndef SPI_NOR_TEST_LIB
int main(void)
{
	test_probe();
	test_unprotect();
	test_read_program_erase();
	test_fast_read_block_chip();
	test_store_16mb();
	test_store_small_part();
	test_store_cuts();
	test_commands_sent();
	free(chip.mem);
	printf("# spiNorTest %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
	return failures ? 1 : 0;
}
#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The CJK flash face (CONFIG_CJK_FONT_FLASH, core/ui/cjk_font.c) and its TFTP writer (core/net/tftp_cjkfont.c) on
// simulated NOR: header validation, the fallback to the flash face, the glyph cache and reset, and the write order
// that leaves either a whole face or none.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "ui/cjk_font.h"
#include "net/tftp_cjkfont.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures, checks;

#define CHECK(cond)                                                                                                \
	do {                                                                                                       \
		checks++;                                                                                          \
		if (!(cond)) {                                                                                     \
			failures++;                                                                                \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                     \
		}                                                                                                  \
	} while (0)

void storage_lock(void) { }
void storage_unlock(void) { }
void storage_quick_lock(void) { }
void storage_quick_unlock(void) { }

static bool allow_write = true;
bool tftp_codeplug_write_allowed(void) { return allow_write; }

#define FLASH_SIZE 0x200000u
#define CJK_ADDR 0x100000u
#define CJK_SIZE 0x0A5000u

static band_t test_band = { .lo_hz = 100000000u, .hi_hz = 999999999u, .tx = true };
static const hal_flash_map_t map = {
	.settings_addr = 0x01000u, .settings_size = 0x02000u, .journal_addr = 0x03000u,
	.openfw_eeprom = 0x08000u, .openfw_flash = 0x18000u, .openfw_end = 0x80000u,
	.cjk_font_addr = CJK_ADDR, .cjk_font_size = CJK_SIZE,
};
const board_t board = { .name = "cjk-flash-test", .bands = &test_band, .band_count = 1u, .flash = &sim_flash };

static void write_image_at(uint32_t start, uint32_t count, uint8_t pat)
{
	uint8_t h[CJK_FONT_FLASH_HEADER] = { 0 };
	h[0] = 0x43;
	h[1] = 0x4A;
	h[2] = 0x4B;
	h[3] = 0x31;
	h[4] = (uint8_t)(start & 0xFF);
	h[5] = (uint8_t)((start >> 8) & 0xFF);
	h[6] = (uint8_t)(count & 0xFF);
	h[7] = (uint8_t)((count >> 8) & 0xFF);
	h[8] = CJK_FONT_BYTES & 0xFF;
	h[9] = (CJK_FONT_BYTES >> 8) & 0xFF;
	h[10] = CJK_FONT_FLASH_VERSION & 0xFF;
	h[11] = (CJK_FONT_FLASH_VERSION >> 8) & 0xFF;
	sim_flash.write(CJK_ADDR, h, sizeof(h));
	// The image's empty slots are zeros (tools/cjkfont.py --out-bin), and the flash starts erased: program them, or a
	// read would see 0xFF and take it for ink
	uint32_t body = count * CJK_FONT_BYTES;
	uint8_t zero[256] = { 0 };
	for (uint32_t off = 0; off < body; off += sizeof(zero)) {
		uint32_t n = body - off < sizeof(zero) ? body - off : sizeof(zero);
		sim_flash.write(CJK_ADDR + CJK_FONT_FLASH_HEADER + off, zero, n);
	}
	// A glyph at slot 0 (start): a single bit of ink so it isn't blank
	uint8_t g[CJK_FONT_BYTES];
	memset(g, 0, sizeof(g));
	g[0] = pat;
	sim_flash.write(CJK_ADDR + CJK_FONT_FLASH_HEADER, g, sizeof(g));
}

static void write_image(uint32_t start, uint32_t count)
{
	write_image_at(start, count, 0x80);
}

static void test_no_image(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	cjk_font_flash_reset();
	uint32_t start, count;
	bool ok = cjk_font_flash_load(&start, &count);
	CHECK(!ok);
	const uint8_t *g = cjk_font_glyph(0x4E00);
	CHECK(g == NULL);
	sim_flash_free();
}

static void test_bad_magic(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	uint8_t h[CJK_FONT_FLASH_HEADER] = { 0 };
	sim_flash.write(CJK_ADDR, h, sizeof(h));
	cjk_font_flash_reset();
	CHECK(!cjk_font_flash_load(NULL, NULL));
	sim_flash_free();
}

static void test_valid_image(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	write_image(0x4E00, 0x100);
	cjk_font_flash_reset();
	uint32_t start, count;
	bool ok = cjk_font_flash_load(&start, &count);
	CHECK(ok);
	CHECK(start == 0x4E00);
	CHECK(count == 0x100);
	const uint8_t *g = cjk_font_glyph(0x4E00);
	CHECK(g != NULL);
	CHECK(g[0] == 0x80);
	g = cjk_font_glyph(0x4E01);
	CHECK(g == NULL);		// blank slot: the face has no glyph
	g = cjk_font_glyph(0x4F00);
	CHECK(g == NULL);		// outside the face's range
	sim_flash_free();
}

static void test_cache(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	write_image(0x4E00, 0x100);
	cjk_font_flash_reset();
	const uint8_t *g1 = cjk_font_glyph(0x4E00);
	CHECK(g1 != NULL);
	const uint8_t *g2 = cjk_font_glyph(0x4E00);
	CHECK(g2 == g1);		// same pointer: the cache answered
	uint32_t reads_before = sim_flash_reads();
	(void)cjk_font_glyph(0x4E00);
	uint32_t reads_after = sim_flash_reads();
	CHECK(reads_after == reads_before);	// no read: the cache answered
	sim_flash_free();
}

static void test_reset(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	write_image(0x4E00, 0x100);
	cjk_font_flash_reset();
	CHECK(cjk_font_glyph(0x4E00)[0] == 0x80);		// the cache holds it
	// Replace the face: erase the sector (NOR programs only clear bits) and store a different glyph
	sim_flash.erase(CJK_ADDR);
	write_image_at(0x4E00, 0x100, 0x40);
	CHECK(cjk_font_glyph(0x4E00)[0] == 0x80);		// the old cache still answers
	cjk_font_flash_reset();
	CHECK(cjk_font_glyph(0x4E00)[0] == 0x40);		// the new glyph: the cache dropped
	sim_flash_free();
}

// An image header as tools/cjkfont.py --out-bin writes it
static void make_hdr(uint8_t *h, uint32_t magic, uint16_t start, uint16_t count)
{
	memset(h, 0, CJK_FONT_FLASH_HEADER);
	h[0] = (uint8_t)magic;
	h[1] = (uint8_t)(magic >> 8);
	h[2] = (uint8_t)(magic >> 16);
	h[3] = (uint8_t)(magic >> 24);
	h[4] = (uint8_t)start;
	h[5] = (uint8_t)(start >> 8);
	h[6] = (uint8_t)count;
	h[7] = (uint8_t)(count >> 8);
	h[8] = (uint8_t)CJK_FONT_BYTES;
	h[9] = (uint8_t)(CJK_FONT_BYTES >> 8);
	h[10] = (uint8_t)CJK_FONT_FLASH_VERSION;
	h[11] = (uint8_t)(CJK_FONT_FLASH_VERSION >> 8);
}

// A whole face through the TFTP file: header, glyphs in 512-byte blocks as TFTP sends them, commit; then the reader
// sees it
static void test_tftp_write(void)
{
	const uint16_t count = 0x100;
	const uint32_t size = CJK_FONT_FLASH_HEADER + (uint32_t)count * CJK_FONT_BYTES;
	uint8_t *img = calloc(size, 1);
	make_hdr(img, CJK_FONT_FLASH_MAGIC, 0x4E00, count);
	img[CJK_FONT_FLASH_HEADER] = 0x80;				// slot 0: U+4E00
	img[CJK_FONT_FLASH_HEADER + 128u * CJK_FONT_BYTES] = 0x20;	// slot 128: U+4E80
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	allow_write = true;
	const char *msg;
	CHECK(tftp_cjkfont_file.open_write(size, &msg) == TFTP_OK);
	CHECK(tftp_cjkfont_file.write(0, img, CJK_FONT_FLASH_HEADER, &msg) == TFTP_OK);
	for (uint32_t off = CJK_FONT_FLASH_HEADER; off < size; off += 512u) {
		uint32_t n = size - off < 512u ? size - off : 512u;
		CHECK(tftp_cjkfont_file.write(off, img + off, (uint16_t)n, &msg) == TFTP_OK);
	}
	CHECK(tftp_cjkfont_file.commit(size, &msg) == TFTP_OK);
	cjk_font_flash_reset();
	uint32_t start, got;
	CHECK(cjk_font_flash_load(&start, &got) && start == 0x4E00 && got == count);
	const uint8_t *g = cjk_font_glyph(0x4E00);
	CHECK(g != NULL && g[0] == 0x80);
	g = cjk_font_glyph(0x4E80);
	CHECK(g != NULL && g[0] == 0x20);
	g = cjk_font_glyph(0x4E01);
	CHECK(g == NULL);		// a blank slot
	free(img);
	sim_flash_free();
}

// A header the radio won't store: refused, and the area is left as it was
static void test_tftp_bad_header(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	allow_write = true;
	const char *msg;
	uint8_t h[CJK_FONT_FLASH_HEADER];
	make_hdr(h, 0x12345678u, 0x4E00, 0x100);		// not our magic
	CHECK(tftp_cjkfont_file.open_write(CJK_FONT_FLASH_HEADER + 0x100u * CJK_FONT_BYTES, &msg) == TFTP_OK);
	CHECK(tftp_cjkfont_file.write(0, h, sizeof(h), &msg) != TFTP_OK);
	CHECK(sim_flash_data[CJK_ADDR] == 0xFF);	// nothing erased
	cjk_font_flash_reset();
	CHECK(!cjk_font_flash_load(NULL, NULL));
	sim_flash_free();
}

// A transfer that stops: the header's sector stays erased, so the radio has no face, never a half one
static void test_tftp_abort(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	allow_write = true;
	const char *msg;
	uint8_t h[CJK_FONT_FLASH_HEADER];
	make_hdr(h, CJK_FONT_FLASH_MAGIC, 0x4E00, 0x100);
	CHECK(tftp_cjkfont_file.open_write(0, &msg) == TFTP_OK);	// no tsize announced
	CHECK(tftp_cjkfont_file.write(0, h, sizeof(h), &msg) == TFTP_OK);
	tftp_cjkfont_file.abort();
	cjk_font_flash_reset();
	CHECK(!cjk_font_flash_load(NULL, NULL));
	sim_flash_free();
}

// Writes are off: the file is refused at the door
static void test_tftp_refused(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	allow_write = false;
	const char *msg;
	CHECK(tftp_cjkfont_file.open_write(CJK_FONT_FLASH_HEADER, &msg) == TFTP_FAIL(TFTP_ERR_ACCESS));
	allow_write = true;
	sim_flash_free();
}

int main(void)
{
	test_no_image();
	test_bad_magic();
	test_valid_image();
	test_cache();
	test_reset();
	test_tftp_write();
	test_tftp_bad_header();
	test_tftp_abort();
	test_tftp_refused();
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}

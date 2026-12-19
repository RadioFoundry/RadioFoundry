// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 flash stub's portable parts (stub/stm32u5/u5stub_board.c, u5stub_header.h; docs/spec/stub-stm32u5.md)
// with the shared protocol engine (stub/common/stubeng.c) on a simulated flash: the 8 KB page map, the board record,
// the image header RadioFoundry checks before the copy (and that the other targets' images fail it), and the engine's
// rules with a 16-byte program unit at a 48 KB bootloader end.
#include <stdio.h>
#include <string.h>
#include "u5stub.h"
#include "u5stub_header.h"
#include "at32stub_header.h"
#include "f4stub_header.h"
#include "gd32stub_header.h"
#include "stubeng.h"

static int failures, checks;

#define CHECK(cond, ...)                                                                                            \
	do {                                                                                                        \
		checks++;                                                                                           \
		if (!(cond)) {                                                                                      \
			failures++;                                                                                 \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                 \
			printf(__VA_ARGS__);                                                                        \
			printf("\n");                                                                               \
		}                                                                                                   \
	} while (0)

#define FLASH_KB	2048u
#define FLASH_SIZE	(FLASH_KB * 1024u)
#define APP		0x0800C000u	// a bootloader of 48 KB: six pages

static uint8_t flash[FLASH_SIZE];
static unsigned erased[U5_STUB_PAGES];
static uint8_t sent[16 * 1024];
static uint32_t sent_len;
static unsigned programs;
static stubeng_port_t port;
static stubeng_t eng;

static uint8_t *at(uint32_t addr)
{
	return flash + (addr - U5_FLASH_START);
}

static void sim_write(void *ctx, const uint8_t *buf, uint32_t n)
{
	(void)ctx;
	if (sent_len + n <= sizeof(sent)) {
		memcpy(sent + sent_len, buf, n);
		sent_len += n;
	}
}

static void sim_read(void *ctx, uint32_t addr, void *dst, uint32_t n)
{
	(void)ctx;
	if (addr >= U5_FLASH_START && addr - U5_FLASH_START + n <= FLASH_SIZE) {
		memcpy(dst, at(addr), n);
	} else {
		memset(dst, 0, n);
	}
}

static bool sim_erase(void *ctx, unsigned sector)
{
	(void)ctx;
	uint32_t a = stubeng_sector_addr(&port.flash, sector);
	memset(at(a), 0xFF, stubeng_sector_size(&port.flash, sector));
	erased[sector]++;
	return true;
}

// As the chip: whole aligned quad-words only, each once between erases (its ECC is written with it)
static bool sim_program(void *ctx, uint32_t addr, const uint32_t *words, uint32_t n)
{
	(void)ctx;
	if (addr % U5_PROG_UNIT != 0 || n % (U5_PROG_UNIT / 4u) != 0) {
		return false;
	}
	for (uint32_t i = 0; i < n * 4u; i++) {
		if (at(addr)[i] != 0xFF) {
			return false;
		}
	}
	memcpy(at(addr), words, n * 4u);
	programs++;
	return true;
}

static void sim_reset(void *ctx)
{
	(void)ctx;
}

static bool sim_configure(void *ctx, const uint8_t *rec, uint32_t n, stubeng_config_t *out)
{
	(void)ctx;
	u5_board_t b;
	if (!u5_board_parse(rec, n, &b)) {
		return false;
	}
	out->app_base = b.app_base;
	return true;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint8_t request(uint8_t op, const uint8_t *payload, uint16_t n)
{
	static uint8_t buf[STUBENG_FRAME_HDR + STUBENG_MAX_PAYLOAD];
	uint8_t sum = 0;
	for (uint16_t i = 0; i < n; i++) {
		sum = (uint8_t)(sum + payload[i]);
	}
	buf[0] = 0x02;
	buf[1] = op;
	buf[2] = (uint8_t)(n >> 8);
	buf[3] = (uint8_t)n;
	buf[4] = sum;
	buf[5] = 0x03;
	if (n != 0) {
		memcpy(buf + 6, payload, n);
	}
	sent_len = 0;
	stubeng_feed(&eng, buf, 6u + n);
	return sent_len >= 6 ? sent[1] : 0xFF;
}

static uint8_t config(uint8_t board, uint32_t app_base)
{
	uint8_t rec[U5_REC_LEN] = { board, U5_REC_LAYOUT, 0, 0 };
	put32(rec + U5_REC_APP_BASE, app_base);
	return request(STUB_OP_CONFIG, rec, sizeof(rec));
}

static uint8_t erase(unsigned sector)
{
	uint8_t p[5] = { (uint8_t)sector };
	put32(p + 1, U5STUB_MAGIC);
	return request(STUB_OP_ERASE, p, 5);
}

// n bytes at addr, each byte from fill
static uint8_t program(uint32_t addr, uint32_t n, uint8_t fill)
{
	uint8_t p[4 + 64];
	put32(p, addr);
	memset(p + 4, fill, n);
	return request(STUB_OP_PROGRAM, p, (uint16_t)(4u + n));
}

static void test_geometry(void)
{
	stubeng_flash_t f = u5_flash(2048), big = u5_flash(4096), huge = u5_flash(8192), small = u5_flash(512);
	CHECK(f.size == 2048u * 1024u && stubeng_sector_count(&f) == 256, "a 2 MB part: 256 pages of 8 KB");
	CHECK(stubeng_sector_count(&big) == 512 && stubeng_sector_count(&small) == 64, "4 MB and 512 KB parts");
	CHECK(huge.size == U5_STUB_FLASH_MAX, "the map stops at the family's largest flash");
	CHECK(stubeng_sector_of(&f, APP) == 6 && stubeng_sector_addr(&f, 6) == APP, "0x0800C000 starts page 6");
	CHECK(stubeng_sector_of(&f, 0x081FE000u) == 255 && stubeng_sector_of(&f, 0x08200000u) == -1,
	      "the last page of 2 MB is 255, nothing past it");
	CHECK(stubeng_sector_of(&big, 0x08200000u) == 256, "past 2 MB on a 4 MB part: page 256");
	CHECK(f.prog_unit == 16 && f.min_app_base == 0x08002000u, "quad-word programming; page 0 never opened");
}

static void test_record(void)
{
	uint8_t rec[U5_REC_LEN] = { 8, U5_REC_LAYOUT, 0, 0, 0x08, 0x00, 0xC0, 0x00 };
	u5_board_t b;
	CHECK(u5_board_parse(rec, sizeof(rec), &b) && b.board == 8 && b.app_base == APP, "a record decodes");
	CHECK(!u5_board_parse(rec, sizeof(rec) - 1u, &b), "a short record is refused");
	rec[0] = 0;
	CHECK(!u5_board_parse(rec, sizeof(rec), &b), "board id 0 is refused");
	rec[0] = 8;
	rec[1] = 2;
	CHECK(!u5_board_parse(rec, sizeof(rec), &b), "another layout is refused");
	rec[1] = U5_REC_LAYOUT;
	rec[2] = 1;
	CHECK(!u5_board_parse(rec, sizeof(rec), &b), "the reserved bytes must be 0");

	// Layout 2: an SPI NAND on PC5 (CS), PE15 (CLK), PB10 (IO0), PB8 (IO1), 4 KB pages, 512 MB
	uint8_t n2[U5_REC_LEN_NAND] = { 8, U5_REC_LAYOUT_NAND, 0, 0, 0x08, 0x00, 0xE0, 0x00,
					0x25, 0x4F, 0x1A, 0x18, STUBNAND_PAGE_4K, 0, 0x02, 0x00 };
	CHECK(u5_board_parse(n2, sizeof(n2), &b) && b.nand && b.app_base == 0x0800E000u && b.nand_cfg.pin[0] == 0x25 &&
	      b.nand_cfg.pin[3] == 0x18 && b.nand_cfg.flags == STUBNAND_PAGE_4K && b.nand_cfg.mb == 512,
	      "a NAND record decodes");
	CHECK(!u5_board_parse(n2, U5_REC_LEN, &b), "layout 2 cut to 8 bytes is refused");
	n2[1] = U5_REC_LAYOUT;
	CHECK(!u5_board_parse(n2, sizeof(n2), &b), "16 bytes of layout 1 are refused");
	n2[1] = U5_REC_LAYOUT_NAND;
	n2[9] = 0x95;
	CHECK(!u5_board_parse(n2, sizeof(n2), &b), "a port past I is refused");
	n2[9] = 0x85;
	CHECK(u5_board_parse(n2, sizeof(n2), &b), "port I is taken");
}

static void make_image(uint8_t *img, uint32_t len, uint32_t magic, uint32_t version, uint32_t flags)
{
	memset(img, 0, len);
	u5stub_header_t h = { magic, U5STUB_HDR_LAYOUT, U5STUB_HDR_SIZE, version, flags };
	memcpy(img + U5STUB_HDR_OFFSET, &h, sizeof(h));	// little endian on the host, as on the target
}

static void test_header(void)
{
	static uint8_t img[U5STUB_LOADER_MAX + 4u];
	make_image(img, 7000, U5STUB_HDR_MAGIC, U5STUB_VERSION, U5STUB_FLAG_FEEDS_IWDG);
	CHECK(u5stub_image_ok(img, 7000, true) && u5stub_image_ok(img, 7000, false), "a stub that feeds runs");
	CHECK(!u5stub_image_ok(img, U5STUB_IMAGE_MAX + 4u, false), "an image over 8 KB is refused");
	CHECK(u5stub_image_fits(img, U5STUB_IMAGE_MAX + 4u, false, U5STUB_LOADER_MAX) &&
	      !u5stub_image_fits(img, U5STUB_LOADER_MAX + 4u, false, U5STUB_LOADER_MAX), "the first stage's loader: 28 KB");
	CHECK(!u5stub_image_ok(img, U5STUB_HDR_OFFSET + 8u, false), "a cut header is refused");
	CHECK(!at32stub_image_ok(img, 7000, false) && !gd32stub_image_ok(img, 7000, false),
	      "the AT32F43x and GD32F30x checks refuse this one");
	make_image(img, 7000, U5STUB_HDR_MAGIC, U5STUB_VERSION, 0);
	CHECK(!u5stub_image_ok(img, 7000, true) && u5stub_image_ok(img, 7000, false),
	      "without the feed flag only while the watchdog is off");
	make_image(img, 7000, F4STUB_HDR_MAGIC, 5, F4STUB_FLAG_FEEDS_IWDG);
	CHECK(!u5stub_image_ok(img, 7000, false), "the STM32F4 stub's image is refused");
	make_image(img, 7000, AT32STUB_HDR_MAGIC, AT32STUB_VERSION, AT32STUB_FLAG_FEEDS_WDT);
	CHECK(!u5stub_image_ok(img, 7000, false), "the AT32F43x stub's image is refused");
	make_image(img, 7000, GD32STUB_HDR_MAGIC, GD32STUB_VERSION, GD32STUB_FLAG_FEEDS_FWDGT);
	CHECK(!u5stub_image_ok(img, 7000, false), "the GD32F30x stub's image is refused");
	memset(img, 0, 7000);
	CHECK(!u5stub_image_ok(img, 7000, false), "an image with no header is refused");
}

static void reset_flash(void)
{
	memset(flash, 0xFF, sizeof(flash));
	for (uint32_t i = 0; i < APP - U5_FLASH_START; i++) {
		flash[i] = (uint8_t)(i * 7u + 1u);	// "the bootloader"
	}
	for (uint32_t i = APP - U5_FLASH_START; i < 0x40000u; i++) {
		flash[i] = (uint8_t)(i ^ (i >> 8));	// an installed application
	}
	memset(erased, 0, sizeof(erased));
	programs = 0;
}

static void test_engine(void)
{
	port = (stubeng_port_t){
		.name = U5STUB_NAME,
		.version = U5STUB_VERSION,
		.magic = U5STUB_MAGIC,
		.flash = u5_flash(FLASH_KB),
		.peek = u5_peek_ranges,
		.npeek = 2,
		.write = sim_write,
		.read = sim_read,
		.erase = sim_erase,
		.program = sim_program,
		.reset = sim_reset,
		.configure = sim_configure,
	};
	stubeng_init(&eng, &port);
	reset_flash();

	CHECK(request(STUB_OP_HELLO, NULL, 0) == STUB_ST_OK && memcmp(sent + 6, "U5STUB", 6) == 0, "HELLO names the target");
	CHECK(((sent[6 + 9] << 8) | sent[6 + 10]) == FLASH_KB, "HELLO: all 2048 KB");
	CHECK(erase(6) == STUB_ST_NOCONFIG, "no write before CONFIG");
	CHECK(config(8, U5_FLASH_START) == STUB_ST_BADARG, "page 0 as the application base is refused");
	CHECK(config(8, APP + 0x1000u) == STUB_ST_BADARG, "a base off an 8 KB page is refused");
	CHECK(config(8, APP) == STUB_ST_OK, "the 48 KB bootloader's end is accepted");

	CHECK(erase(5) == STUB_ST_REFUSED && erased[5] == 0, "the bootloader's last page is never erased");
	CHECK(program(APP - 16u, 16, 0) == STUB_ST_REFUSED, "nor programmed");
	CHECK(erase(7) == STUB_ST_REFUSED && erased[7] == 0, "the interlock: page 7 waits for the commit page");
	CHECK(erase(6) == STUB_ST_OK && erased[6] == 1, "the commit page first");
	CHECK(erase(7) == STUB_ST_OK && erase(255) == STUB_ST_OK, "then any application page, up to 0x081FE000");
	CHECK(erase(0) == STUB_ST_REFUSED && erased[0] == 0, "page 0 (the vector table) is never erased");

	unsigned before = programs;
	CHECK(program(0x081FE000u, 4, 0x11) == STUB_ST_BADARG, "a 4-byte program is refused: the unit is 16");
	CHECK(program(0x081FE004u, 16, 0x11) == STUB_ST_BADARG, "a quad-word off its 16-byte boundary is refused");
	CHECK(program(0x081FE000u, 20, 0x11) == STUB_ST_BADARG, "a length that isn't whole quad-words is refused");
	CHECK(programs == before, "nothing reached the flash");
	CHECK(program(0x081FE000u, 32, 0x11) == STUB_ST_OK && at(0x081FE01Fu)[0] == 0x11, "two quad-words at once");
	CHECK(program(0x081FE000u, 16, 0x11) == STUB_ST_REFUSED, "a quad-word is never programmed twice");
	CHECK(program(APP + 16u, 16, 0x22) == STUB_ST_OK, "the commit page after its first quad-word");
	CHECK(program(APP, 16, 0x33) == STUB_ST_OK && at(APP)[15] == 0x33, "the first quad-word, the commit, last");
	CHECK(program(0x081FE020u, 16, 0) == STUB_ST_REFUSED, "and no program outside the commit page after it");
	for (uint32_t i = 0; i < APP - U5_FLASH_START; i++) {
		if (flash[i] != (uint8_t)(i * 7u + 1u)) {
			CHECK(false, "the bootloader changed at 0x%08X", (unsigned)(U5_FLASH_START + i));
			break;
		}
	}
}

int main(void)
{
	test_geometry();
	test_record();
	test_header();
	test_engine();
	printf("u5stubTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The update mode's protocol engine (core/appupdate/app_update.c, docs/spec/app-update.md) on a simulated NAND: the
// hello and the identity, a whole write across a block boundary as the host tools send it, the sum, the retransmit,
// the ignored low frames, the window, the program-once and in-order rules, erase failures and the byte time-out.
#include <stdio.h>
#include <string.h>
#include "appupdate/app_update.h"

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

#define BASE		0x08000000u	// the simulated NAND span: blocks 512-519
#define SPAN		0x200000u
#define FIRST		0x0800C000u
#define BLOCK		0x40000u
#define PAGE		4096u
#define PAGES		(SPAN / PAGE)

static uint8_t nand[SPAN];
static uint8_t page_done[PAGES];	// programmed since the block's erase
static unsigned erases[SPAN / BLOCK];
static unsigned programs;
static bool fail_erase, fail_program, rule_broken;
static uint8_t page_buf[PAGE];
static uint8_t out[256];
static size_t out_len;

static bool erase(uint32_t addr)
{
	if (addr % BLOCK != 0 || addr < BASE || addr >= BASE + SPAN) {
		rule_broken = true;
		return false;
	}
	if (fail_erase) {
		return false;
	}
	uint32_t o = addr - BASE;
	memset(nand + o, 0xFF, BLOCK);
	memset(page_done + o / PAGE, 0, BLOCK / PAGE);
	erases[o / BLOCK]++;
	return true;
}

static bool program(uint32_t addr, const uint8_t *data)
{
	if (addr % PAGE != 0 || addr < BASE || addr >= BASE + SPAN) {
		rule_broken = true;
		return false;
	}
	uint32_t p = (addr - BASE) / PAGE;
	// once per erase, and in order within the block
	for (uint32_t q = p; q < (p | (BLOCK / PAGE - 1u)) + 1u; q++) {
		if (page_done[q]) {
			rule_broken = true;
		}
	}
	page_done[p] = 1;
	programs++;
	if (fail_program) {
		return false;
	}
	memcpy(nand + (addr - BASE), data, PAGE);
	return true;
}

static bool begin(void)
{
	return true;
}

static const hal_app_update_t target = {
	.keys = 3,
	.model = "DMR-7X2",
	.version = "V100",
	.first = FIRST,
	.end = BASE + SPAN,
	.block_size = BLOCK,
	.page_size = PAGE,
	.page_buf = page_buf,
	.begin = begin,
	.erase = erase,
	.program = program,
};

static void reply(const uint8_t *buf, size_t len)
{
	if (out_len + len <= sizeof(out)) {
		memcpy(out + out_len, buf, len);
	}
	out_len += len;
}

static app_update_t u;
static uint32_t now;

static void feed(const void *buf, size_t len)
{
	out_len = 0;
	app_update_feed(&u, buf, len, now);
}

static void make_frame(uint8_t f[APP_UPDATE_FRAME], uint32_t addr, const uint8_t *data, size_t n)
{
	uint16_t sum = 0;

	f[0] = 0x01;
	f[1] = (uint8_t)addr;
	f[2] = (uint8_t)(addr >> 8);
	f[3] = (uint8_t)(addr >> 16);
	f[4] = (uint8_t)(addr >> 24);
	memset(f + 5, 0, APP_UPDATE_DATA);
	memcpy(f + 5, data, n);
	for (unsigned i = 1; i < 37u; i++) {
		sum = (uint16_t)(sum + f[i]);
	}
	f[37] = (uint8_t)sum;
	f[38] = (uint8_t)(sum >> 8);
	f[39] = 0x06;
}

// One frame; the single reply byte (or -1 for none or more)
static int send_frame(uint32_t addr, const uint8_t *data, size_t n)
{
	uint8_t f[APP_UPDATE_FRAME];

	make_frame(f, addr, data, n);
	feed(f, sizeof(f));
	return out_len == 1 ? out[0] : -1;
}

static int send1(uint8_t b)
{
	feed(&b, 1);
	return out_len == 1 ? out[0] : -1;
}

static void reset(void)
{
	memset(nand, 0x5A, sizeof(nand));	// not erased: an erase must come first
	memset(page_done, 0, sizeof(page_done));
	memset(erases, 0, sizeof(erases));
	programs = 0;
	fail_erase = fail_program = rule_broken = false;
	app_update_init(&u, &target, reply);
	now += 1000;
}

static void hello(void)
{
	feed("PROGRAM", 7);
	CHECK(out_len == 1 && out[0] == APP_UPDATE_ACK, "hello: %zu bytes", out_len);
}

static void test_hello_identity(void)
{
	reset();
	CHECK(send1(0x02) == -1 && out_len == 0, "identity before the hello: no reply");
	CHECK(send1(0x01) == -1 && out_len == 0, "a frame start before the hello: dropped");
	feed("PRXPROGRAM", 10);	// a wrong byte restarts the match
	CHECK(out_len == 1 && out[0] == APP_UPDATE_ACK && u.open, "hello after noise");
	feed("\x02", 1);
	static const uint8_t want[16] = { 'I', 'D', 'M', 'R', '-', '7', 'X', '2', 0, 'V', '1', '0', '0', 1, 0, 6 };
	CHECK(out_len == 16 && memcmp(out, want, 16) == 0, "identity: %zu bytes", out_len);
	feed("END", 3);
	CHECK(out_len == 1 && out[0] == APP_UPDATE_ACK && !u.open, "END closes");
	CHECK(send1(0x02) == -1, "identity after END: no reply");
	feed("ENPROGRAM", 9);
	CHECK(out_len == 1 && u.open, "hello right after a broken word");
	feed("END", 3);
	feed("UPXUPDATE", 9);	// the factory update mode's word opens the same session
	CHECK(out_len == 1 && out[0] == APP_UPDATE_ACK && u.open, "UPDATE opens");
}

// A write as the host tools send it: 32-byte frames from the first address, the last padded with zeros, then 0x18
static void test_whole_write(void)
{
	static uint8_t image[300010];	// not a whole number of frames: the last is padded

	reset();
	for (size_t i = 0; i < sizeof(image); i++) {
		image[i] = (uint8_t)(i * 7u + (i >> 9));
	}
	hello();
	bool all_ack = true;
	for (size_t o = 0; o < sizeof(image); o += APP_UPDATE_DATA) {
		size_t n = sizeof(image) - o < APP_UPDATE_DATA ? sizeof(image) - o : APP_UPDATE_DATA;
		if (send_frame(FIRST + (uint32_t)o, image + o, n) != APP_UPDATE_ACK) {
			all_ack = false;
		}
	}
	CHECK(all_ack, "every frame confirmed");
	CHECK(u.status == APP_UPDATE_RECEIVING, "receiving");
	CHECK(send1(0x18) == APP_UPDATE_ACK, "the end confirmed");
	CHECK(u.status == APP_UPDATE_DONE && !u.open, "done, closed");
	CHECK(memcmp(nand + (FIRST - BASE), image, sizeof(image)) == 0, "the image staged at its own address");
	size_t tail = sizeof(image) % APP_UPDATE_DATA;
	uint32_t end = FIRST - BASE + (uint32_t)sizeof(image);
	CHECK(nand[end] == 0 && nand[end + APP_UPDATE_DATA - tail - 1u] == 0 && nand[end + APP_UPDATE_DATA - tail] == 0xFF,
	      "the last frame's padding, then erased");
	CHECK(erases[0] == 1 && erases[1] == 1 && erases[2] == 0, "blocks 512 and 513 erased once: %u %u %u", erases[0],
	      erases[1], erases[2]);
	CHECK(programs == (end + PAGE - 1u) / PAGE - (FIRST - BASE) / PAGE, "each page programmed once: %u", programs);
	CHECK(!rule_broken, "NAND rules kept");
	CHECK(nand[FIRST - BASE - 1u] == 0xFF, "the block's bytes before the image erased");
}

static void test_sum_retransmit_low(void)
{
	uint8_t d[32], f[APP_UPDATE_FRAME];

	reset();
	hello();
	memset(d, 0xA1, sizeof(d));
	make_frame(f, FIRST, d, sizeof(d));
	f[37] ^= 1;
	feed(f, sizeof(f));
	CHECK(out_len == 1 && out[0] == APP_UPDATE_NAK && u.frames == 0, "a bad sum: NAK, nothing staged");
	CHECK(u.status != APP_UPDATE_FAILED, "a bad sum is not a failure: the host sends it again");
	CHECK(send_frame(FIRST, d, sizeof(d)) == APP_UPDATE_ACK, "sent again");
	memset(d, 0xB2, sizeof(d));
	CHECK(send_frame(FIRST, d, sizeof(d)) == APP_UPDATE_ACK && u.frames == 1, "a retransmit: ACK, ignored");
	CHECK(send_frame(0x1000, d, sizeof(d)) == APP_UPDATE_ACK && u.frames == 1, "below 0x40000: ACK, ignored");
	CHECK(send_frame(FIRST + 32, d, sizeof(d)) == APP_UPDATE_ACK, "the next frame");
	CHECK(send1(0x18) == APP_UPDATE_ACK, "end");
	CHECK(nand[FIRST - BASE] == 0xA1 && nand[FIRST - BASE + 32] == 0xB2, "the first copy kept, the next staged");
	CHECK(send1(0x01) == -1 && out_len == 0, "closed after the end: a frame start dropped");
}

static void test_refusals(void)
{
	uint8_t d[32];

	memset(d, 0x33, sizeof(d));
	reset();
	hello();
	CHECK(send_frame(BASE, d, sizeof(d)) == APP_UPDATE_NAK, "below the window: NAK");
	CHECK(u.status == APP_UPDATE_FAILED, "failed");
	CHECK(send_frame(BASE + SPAN, d, sizeof(d)) == APP_UPDATE_NAK, "past the window: NAK");
	CHECK(send_frame(BASE + SPAN - 32u, d, sizeof(d)) == APP_UPDATE_ACK, "the window's last frame");
	CHECK(send_frame(FIRST + 16, d, sizeof(d)) == APP_UPDATE_NAK, "not on a 32-byte boundary: NAK");
	CHECK(send1(0x18) == APP_UPDATE_NAK && u.status == APP_UPDATE_FAILED, "an end after a refusal: NAK");
	CHECK(!rule_broken, "NAND rules kept");

	reset();
	hello();
	CHECK(send_frame(FIRST + PAGE, d, sizeof(d)) == APP_UPDATE_ACK, "a page");
	CHECK(send_frame(FIRST + 64, d, sizeof(d)) == APP_UPDATE_NAK, "back to an earlier page of the block: NAK");
	CHECK(send_frame(FIRST + PAGE + 64, d, sizeof(d)) == APP_UPDATE_ACK, "forward in the page");
	CHECK(send_frame(FIRST + PAGE + 32, d, sizeof(d)) == APP_UPDATE_NAK, "back in the page: NAK");
	CHECK(send_frame(FIRST + 2 * PAGE, d, sizeof(d)) == APP_UPDATE_ACK, "a later page");
	CHECK(send_frame(FIRST + PAGE + 96, d, sizeof(d)) == APP_UPDATE_NAK, "into a programmed page: NAK");
	CHECK(!rule_broken, "NAND rules kept");

	reset();
	hello();
	CHECK(send_frame(FIRST, d, sizeof(d)) == APP_UPDATE_ACK, "a frame in the first block");
	CHECK(send_frame(FIRST + BLOCK, d, sizeof(d)) == APP_UPDATE_ACK, "a frame in the next block");
	CHECK(send_frame(FIRST + 2 * PAGE, d, sizeof(d)) == APP_UPDATE_NAK, "back to the earlier block: NAK");
	CHECK(erases[0] == 1, "the earlier block not erased again");
	CHECK(nand[FIRST - BASE] == 0x33, "its staged page kept");
	CHECK(!rule_broken, "NAND rules kept");

	reset();
	hello();
	fail_erase = true;
	CHECK(send_frame(FIRST, d, sizeof(d)) == APP_UPDATE_NAK, "an erase failure: NAK");
	fail_erase = false;
	CHECK(send_frame(FIRST + 32, d, sizeof(d)) == APP_UPDATE_ACK, "the next frame erases again");
	CHECK(erases[0] == 1, "erased once it worked");

	reset();
	hello();
	CHECK(send_frame(FIRST, d, sizeof(d)) == APP_UPDATE_ACK, "a frame");
	fail_program = true;
	CHECK(send1(0x18) == APP_UPDATE_NAK && u.status == APP_UPDATE_FAILED, "a program failure at the end: NAK");

	reset();
	hello();
	CHECK(send1(0x18) == APP_UPDATE_NAK, "an end with nothing written: NAK");
}

static void test_timeout_and_new_write(void)
{
	uint8_t d[32], f[APP_UPDATE_FRAME];

	memset(d, 0x44, sizeof(d));
	reset();
	hello();
	make_frame(f, FIRST, d, sizeof(d));
	feed(f, 20);
	CHECK(out_len == 0, "half a frame: no reply");
	now += APP_UPDATE_BYTE_MS + 1u;
	feed(f, sizeof(f));
	CHECK(out_len == 1 && out[0] == APP_UPDATE_ACK, "the late rest dropped, the frame sent whole again");
	now += 1;
	CHECK(send1(0x18) == APP_UPDATE_ACK, "end");
	CHECK(nand[FIRST - BASE] == 0x44, "staged once whole");

	// a second write from the start: erases again, the retransmit filter forgets the last write
	memset(d, 0x55, sizeof(d));
	hello();
	CHECK(send_frame(FIRST, d, sizeof(d)) == APP_UPDATE_ACK, "a new write's first frame");
	CHECK(send1(0x18) == APP_UPDATE_ACK && nand[FIRST - BASE] == 0x55 && erases[0] == 2, "the new write staged");
	CHECK(!rule_broken, "NAND rules kept");
}

int main(void)
{
	test_hello_identity();
	test_whole_write();
	test_sum_retransmit_low();
	test_refusals();
	test_timeout_and_new_write();
	printf("appUpdateTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}

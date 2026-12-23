// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA BL2's install logic (core/fota/fota_stage.c), the record log and the plan on a simulated internal
// flash: program once per 16-byte unit, a cut erase or program leaves units that fail to read (ECC). A power cut at
// every erase and program of an install and of a rollback must still end with the new or the old app in place. Every
// test runs twice: a swap plan through the area, and a copy plan from an external image whose blocks a map scatters.
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "fota/fota_stage.h"
#include "fota/fota_record.h"
#include "fota/fota_plan.h"
#include "support/sha256.h"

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

#define UNIT		1024u
#define QW		16u
#define APP_PAGES	12u
#define AREA_PAGES	20u
#define APP_ADDR	0x0800E000u
#define BOARD		"testboard"

typedef struct {
	uint8_t *mem;
	uint8_t *torn;		// per unit: reads fail
	uint8_t *used;		// per unit: programmed since the erase
	uint32_t size;
} sim_t;

static uint8_t app_mem[APP_PAGES * UNIT], area_mem[AREA_PAGES * UNIT];
static uint8_t app_torn[APP_PAGES * UNIT / QW], area_torn[AREA_PAGES * UNIT / QW];
static uint8_t app_used[APP_PAGES * UNIT / QW], area_used[AREA_PAGES * UNIT / QW];
static sim_t app_sim = { app_mem, app_torn, app_used, sizeof app_mem };
static sim_t area_sim = { area_mem, area_torn, area_used, sizeof area_mem };

static long ops, cut_at = -1;	// erase and program calls; the one numbered cut_at is cut
static long fail_at = -1;	// this program call fails without a cut
static bool app_dead;		// every program of the application region fails
static bool rule_broken;
static jmp_buf reset;

static bool sim_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	sim_t *s = ctx;
	if (off + len > s->size || off + len < off) {
		rule_broken = true;
		return false;
	}
	for (uint32_t q = off / QW; q * QW < off + len; q++) {
		if (s->torn[q]) {
			return false;
		}
	}
	memcpy(dst, s->mem + off, len);
	return true;
}

static void cut(void)
{
	longjmp(reset, 1);
}

static bool sim_erase(void *ctx, uint32_t off)
{
	sim_t *s = ctx;
	if (off % UNIT != 0 || off >= s->size) {
		rule_broken = true;
		return false;
	}
	const long n = ops++;
	if (n == cut_at) {
		// Half erased: the page reads back as errors until it is erased again
		memset(s->mem + off, 0x5A, UNIT / 2);
		memset(s->torn + off / QW, 1, UNIT / QW);
		cut();
	}
	memset(s->mem + off, 0xFF, UNIT);
	memset(s->torn + off / QW, 0, UNIT / QW);
	memset(s->used + off / QW, 0, UNIT / QW);
	return true;
}

static bool sim_program(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	sim_t *s = ctx;
	if (off % QW != 0 || len % QW != 0 || off + len > s->size) {
		rule_broken = true;
		return false;
	}
	const long n = ops++;
	if (n == fail_at || (app_dead && s == &app_sim)) {
		return false;
	}
	for (uint32_t k = 0; k < len; k += QW) {
		const uint32_t q = (off + k) / QW;
		if (s->used[q] || s->torn[q]) {
			rule_broken = true;	// program once per unit after an erase
			return false;
		}
		if (n == cut_at && k + QW > len / 2) {
			s->torn[q] = 1;
			s->used[q] = 1;
			cut();
		}
		memcpy(s->mem + off + k, (const uint8_t *)src + k, QW);
		s->used[q] = 1;
	}
	return true;
}

static fota_flash_t app_f = { &app_sim, sizeof app_mem, UNIT, QW, sim_read, sim_erase, sim_program };
static fota_flash_t area_f = { &area_sim, sizeof area_mem, UNIT, QW, sim_read, sim_erase, sim_program };
static uint8_t stage_buf[UNIT];
static unsigned feeds;
static void feed(void)
{
	feeds++;
}
// The screen's progress: calls, the last page and total, whether a call went backward or past the total, how many
// were a rollback's
static unsigned prog_calls, prog_last, prog_total, prog_back;
static bool prog_bad;
static void progress(uint32_t done, uint32_t total, bool back)
{
	prog_bad |= done >= total || (prog_calls != 0 && (done < prog_last || total != prog_total));
	prog_calls++, prog_last = done, prog_total = total, prog_back += back;
}
static fota_stage_io_t io = { &app_f, &area_f, stage_buf, feed, BOARD, APP_ADDR, NULL, progress, NULL };

// The external image: 2-page blocks, scattered over the physical ones (logical block b at physical (5b + 3) mod 16);
// blocks 4 and 5 (between the new image and the old one's copy) are never written
#define EXT_SHIFT	11u
#define EXT_BLOCK	(1u << EXT_SHIFT)
#define EXT_BLOCKS	16u
static uint8_t ext_phys[EXT_BLOCKS * EXT_BLOCK];
static bool copy_mode;

static uint32_t ext_where(uint32_t off)
{
	return (off / EXT_BLOCK * 5u + 3u) % EXT_BLOCKS * EXT_BLOCK + off % EXT_BLOCK;
}

static bool ext_map(uint32_t b, uint16_t *phys);
static const fota_flash_t phys_f;
static bool nand_dead;		// the external image's chip doesn't answer
static unsigned image_calls;
static const fota_flash_t *image_get(void)
{
	image_calls++;
	return nand_dead ? NULL : &phys_f;
}

// The app's view: a block never written reads 0xFF, as a NAND layer's does
static bool ext_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	(void)ctx;
	for (uint32_t k = 0; k < len; k++) {
		uint16_t p;
		if (off + k >= sizeof ext_phys) {
			rule_broken = true;
			return false;
		}
		((uint8_t *)dst)[k] = ext_map((off + k) / EXT_BLOCK, &p) ? ext_phys[ext_where(off + k)] : 0xFFu;
	}
	return true;
}

static uint32_t phys_bad = UINT32_MAX;	// a physical byte whose page reads with an error

static bool phys_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	(void)ctx;
	if (phys_bad - off < len) {
		return false;
	}
	if (off + len > sizeof ext_phys) {
		rule_broken = true;
		return false;
	}
	memcpy(dst, ext_phys + off, len);
	return true;
}

static bool no_write(void *ctx, uint32_t off)
{
	(void)ctx;
	(void)off;
	rule_broken = true;	// the stage never writes the external image
	return false;
}

static bool no_program(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	(void)src;
	(void)len;
	return no_write(ctx, off);
}

static bool short_new;	// a new image of 5 pages: block 3 (pages 6, 7) is erased, never written
static int map_lost = -1;	// a block whose place the NAND layer can't give (a failed sync)

static bool ext_map(uint32_t b, uint16_t *phys)
{
	if (b == 4u || b == 5u || (short_new && b == 3u) || (int)b == map_lost) {
		return false;
	}
	*phys = (uint16_t)((b * 5u + 3u) % EXT_BLOCKS);
	return true;
}

static const fota_image_t ext_img = { { NULL, sizeof ext_phys, EXT_BLOCK, EXT_BLOCK, ext_read, no_write, no_program },
				     EXT_SHIFT, ext_map, NULL };
static const fota_flash_t phys_f = { NULL, sizeof ext_phys, EXT_BLOCK, EXT_BLOCK, phys_read, no_write, no_program };
// The area as a copy plan needs it: the fixed pages only
static fota_flash_t meta_f = { &area_sim, FOTA_PG_META * UNIT, UNIT, QW, sim_read, sim_erase, sim_program };

// Where a byte of the staged new image is
static uint8_t *staged(uint32_t off)
{
	return copy_mode ? &ext_phys[ext_where(off)] : &area_mem[FOTA_PG_IMAGE * UNIT + off];
}

static uint8_t old_img[APP_PAGES * UNIT], new_img[APP_PAGES * UNIT];
static uint32_t old_len, new_len;

static void make_image(uint8_t *img, uint32_t len, uint32_t seed, uint16_t flags, const char *board)
{
	memset(img, 0xFF, APP_PAGES * UNIT);
	uint32_t x = seed;
	for (uint32_t k = 0; k < len; k++) {
		x = x * 1103515245u + 12345u;
		img[k] = (uint8_t)(x >> 16);
	}
	// Page 2 is the same in both images: the swap skips it
	for (uint32_t k = 2 * UNIT; k < 3 * UNIT && k < len; k++) {
		img[k] = (uint8_t)k;
	}
	fota_app_hdr_t h = {
		.magic = FOTA_APP_MAGIC,
		.version = FOTA_APP_HDR_VERSION,
		.size = sizeof h,
		.app_start = APP_ADDR,
		.app_end = APP_ADDR + len,
		.build_seq = seed,
		.stage_abi = FOTA_STAGE_ABI,
		.flags = flags,
	};
	strncpy(h.board, board, sizeof h.board);
	memcpy(img + FOTA_APP_HDR_OFFSET, &h, sizeof h);
}

static void sim_reset(sim_t *s)
{
	memset(s->mem, 0xFF, s->size);
	memset(s->torn, 0, s->size / QW);
	memset(s->used, 0, s->size / QW);
}

static void sim_load(sim_t *s, uint32_t off, const uint8_t *src, uint32_t len)
{
	memcpy(s->mem + off, src, len);
	memset(s->used + off / QW, 1, (len + QW - 1) / QW);
}

// What the app does after a verified transfer: stage the image, write the plan, record PENDING
static void stage_install(uint16_t flags, const char *board)
{
	sim_reset(&app_sim);
	sim_reset(&area_sim);
	old_len = short_new ? 6 * UNIT + 300 : 5 * UNIT + 300;
	new_len = short_new ? 4 * UNIT + 40 : 6 * UNIT + 40;
	make_image(old_img, old_len, 1, flags, BOARD);
	make_image(new_img, new_len, 2, flags, board);
	sim_load(&app_sim, 0, old_img, APP_PAGES * UNIT);
	io.area = copy_mode ? &meta_f : &area_f;
	io.image = copy_mode ? image_get : NULL;
	nand_dead = false;
	memset(ext_phys, 0x5A, sizeof ext_phys);	// leftovers everywhere, blocks never written too
	if (copy_mode) {
		// What the app writes: the new image, the pages after it erased, the running image's copy
		const uint32_t old_off = fota_plan_old_off(sizeof app_mem, EXT_SHIFT);
		for (uint32_t k = 0; k < 7u * UNIT; k++) {
			if (!short_new || k < 6u * UNIT) {
				*staged(k) = k < new_len ? new_img[k] : 0xFF;	// else block 3 keeps leftovers
			}
			ext_phys[ext_where(old_off + k)] = old_img[k];
		}
	} else {
		sim_load(&area_sim, FOTA_PG_IMAGE * UNIT, new_img, new_len);
	}
	uint8_t sha[SHA256_LEN];
	sha256_t sh;
	sha256_init(&sh);
	sha256_update(&sh, new_img, new_len);
	sha256_final(&sh, sha);
	static fota_plan_writer_t w;
	cut_at = fail_at = -1;
	app_dead = false;
	CHECK(fota_plan_begin(&w, io.area, &app_f, copy_mode ? &ext_img : NULL, APP_ADDR, sizeof app_mem, old_len, new_len, sha,
			     (flags & FOTA_APP_CONFIRMS) ? FOTA_PLAN_CONFIRMS : 0),
	      "plan begins");
	int r;
	while ((r = fota_plan_step(&w)) == 0) {
	}
	CHECK(r == 1, "plan written");
	fota_log_t log;
	fota_log_read(&area_f, &log);
	CHECK(fota_log_append(&area_f, &log, FOTA_ST_PENDING, 0), "pending recorded");
}

static bool app_is(const uint8_t *img)
{
	return memcmp(app_mem, img, sizeof app_mem) == 0;
}

static uint8_t last_state(uint32_t *value)
{
	fota_log_t log;
	fota_log_read(&area_f, &log);
	if (value != NULL) {
		*value = log.last.value;
	}
	return log.last.state;
}

// One start of the stage; true when it ran to the end, false when the cut came
static bool start(uint8_t *state)
{
	if (setjmp(reset) != 0) {
		return false;
	}
	*state = fota_stage_run(&io);
	return true;
}

static uint8_t run_once(void)
{
	uint8_t st = 0;
	cut_at = -1;
	CHECK(start(&st), "no cut");
	return st;
}

static void test_install(void)
{
	stage_install(0, BOARD);
	prog_calls = 0, prog_back = 0, prog_bad = false;
	CHECK(run_once() == FOTA_ST_CONFIRMED, "installed without trial");
	CHECK(prog_back == 0, "an install's progress goes forward (Updating)");
	CHECK(app_is(new_img), "app is the new image");
	CHECK(prog_calls == prog_total && prog_last == prog_total - 1u && !prog_bad, "progress once a page, in order");
	prog_calls = 0;
	CHECK(run_once() == FOTA_ST_CONFIRMED, "next start leaves it");
	CHECK(prog_calls == 0, "no progress on a normal start");
	CHECK(app_is(new_img), "still the new image");
	CHECK(feeds > 0, "watchdog fed");
	CHECK(!rule_broken, "flash rules kept");
}

static void test_trial_and_rollback(void)
{
	stage_install(FOTA_APP_CONFIRMS, BOARD);
	uint32_t v;
	CHECK(run_once() == FOTA_ST_TRIAL && last_state(&v) == FOTA_ST_TRIAL && v == 1, "trial 1");
	CHECK(app_is(new_img), "new app on trial");
	CHECK(run_once() == FOTA_ST_TRIAL && last_state(&v) == FOTA_ST_TRIAL && v == 2, "trial 2");
	CHECK(run_once() == FOTA_ST_TRIAL && last_state(&v) == FOTA_ST_TRIAL && v == 3, "trial 3");
	prog_calls = 0, prog_back = 0;
	CHECK(run_once() == FOTA_ST_ROLLED_BACK, "no confirm: rolled back");
	CHECK(prog_calls > 0 && prog_back == prog_calls, "a rollback's progress goes back (Restoring)");
	CHECK(app_is(old_img), "old app back");
	CHECK(!rule_broken, "flash rules kept");

	// The app confirms in time
	stage_install(FOTA_APP_CONFIRMS, BOARD);
	CHECK(run_once() == FOTA_ST_TRIAL, "trial");
	fota_log_t log;
	fota_log_read(&area_f, &log);
	CHECK(fota_log_append(&area_f, &log, FOTA_ST_CONFIRMED, 0), "app confirms");
	for (int k = 0; k < 5; k++) {
		CHECK(run_once() == FOTA_ST_CONFIRMED, "confirmed stays");
	}
	CHECK(app_is(new_img), "new app kept");
}

static void test_refusals(void)
{
	stage_install(0, "otherboard");
	CHECK(run_once() == FOTA_ST_FAILED && (last_state(NULL), 1), "other board refused");
	uint32_t v;
	last_state(&v);
	CHECK(v == FOTA_FAIL_HEADER, "header reason, got %u", (unsigned)v);
	CHECK(app_is(old_img), "app untouched");

	stage_install(0, BOARD);
	*staged(4 * UNIT + 7) ^= 1;	// a staged byte changed after the plan
	CHECK(run_once() == FOTA_ST_FAILED, "dry run fails");
	last_state(&v);
	CHECK(v == FOTA_FAIL_DRY_RUN, "dry run reason, got %u", (unsigned)v);
	CHECK(app_is(old_img), "app untouched");

	stage_install(0, BOARD);
	area_mem[FOTA_PG_PLAN * UNIT + 100] ^= 1;	// a plan hash
	CHECK(run_once() == FOTA_ST_FAILED, "bad plan CRC");
	last_state(&v);
	CHECK(v == FOTA_FAIL_PLAN, "plan reason, got %u", (unsigned)v);
	CHECK(app_is(old_img), "app untouched");

	// Every page as the plan says, but another image than its SHA-256 names, under a good CRC
	stage_install(0, BOARD);
	fota_plan_t p;
	uint8_t *plan = area_mem + FOTA_PG_PLAN * UNIT;
	memcpy(&p, plan, sizeof p);
	p.new_sha[0] ^= 1;
	p.crc = 0;
	const uint32_t crc = fota_crc32(0, plan + sizeof p, 2u * p.units * FOTA_HASH_LEN + 2u * p.map_len);
	p.crc = fota_crc32(crc, &p, sizeof p);
	memcpy(plan, &p, sizeof p);
	CHECK(run_once() == FOTA_ST_FAILED, "another image's SHA-256");
	last_state(&v);
	CHECK(v == FOTA_FAIL_DRY_RUN, "SHA-256 reason, got %u", (unsigned)v);
	CHECK(app_is(old_img), "app untouched");

	// Installed over the cable while on trial: the stage leaves the app alone
	stage_install(FOTA_APP_CONFIRMS, BOARD);
	CHECK(run_once() == FOTA_ST_TRIAL, "trial");
	memset(app_mem, 0x11, UNIT);
	CHECK(run_once() == FOTA_ST_SUPERSEDED, "foreign app seen");
	CHECK(app_mem[0] == 0x11, "foreign app kept");
	CHECK(run_once() == FOTA_ST_SUPERSEDED, "and stays");

	if (copy_mode) {
		// The old image's copy changed after the plan: no install that couldn't be undone
		stage_install(0, BOARD);
		ext_phys[ext_where(fota_plan_old_off(sizeof app_mem, EXT_SHIFT) + 3 * UNIT + 5)] ^= 1;
		CHECK(run_once() == FOTA_ST_FAILED, "old copy checked");
		last_state(&v);
		CHECK(v == FOTA_FAIL_DRY_RUN, "dry run reason, got %u", (unsigned)v);
		CHECK(app_is(old_img), "app untouched");

		// A copy plan on a stage without the external image
		stage_install(0, BOARD);
		nand_dead = true;
		CHECK(run_once() == FOTA_ST_FAILED, "no external image");
		last_state(&v);
		CHECK(v == FOTA_FAIL_PLAN, "plan reason, got %u", (unsigned)v);
		CHECK(app_is(old_img), "app untouched");
		nand_dead = false;

		// A copy cut halfway, then a start where the external image doesn't answer: the copy waits for it
		stage_install(0, BOARD);
		uint8_t cut_st = 0;
		ops = 0;
		cut_at = 4;
		CHECK(!start(&cut_st), "copy cut");
		cut_at = -1;
		CHECK(last_state(NULL) == FOTA_ST_WRITING, "writing when cut");
		nand_dead = true;
		CHECK(run_once() == FOTA_ST_WRITING && last_state(NULL) == FOTA_ST_WRITING, "no external image: copy waits");
		nand_dead = false;
		CHECK(run_once() == FOTA_ST_CONFIRMED && app_is(new_img), "copy resumed once it answers");

		// On trial without the external image: starts counted, the rollback waits for it
		stage_install(FOTA_APP_CONFIRMS, BOARD);
		CHECK(run_once() == FOTA_ST_TRIAL, "trial");
		nand_dead = true;
		for (int k = 0; k < 4; k++) {
			CHECK(run_once() == FOTA_ST_TRIAL && app_is(new_img), "no external image: still on trial");
		}
		nand_dead = false;
		CHECK(run_once() == FOTA_ST_ROLLED_BACK && app_is(old_img), "rolled back once it answers");

		// Nothing pending: a start never asks for the chip, so a dead one can't stop the app
		nand_dead = true;
		image_calls = 0;
		CHECK(run_once() == FOTA_ST_ROLLED_BACK && app_is(old_img) && image_calls == 0, "no install: the chip untouched");
		stage_install(0, BOARD);
		CHECK(run_once() == FOTA_ST_CONFIRMED, "installed");
		nand_dead = true;
		image_calls = 0;
		CHECK(run_once() == FOTA_ST_CONFIRMED && app_is(new_img) && image_calls == 0, "after an install too");
		nand_dead = false;

		// The external image reads with an error (a NAND page the chip's ECC can't correct): nothing written
		stage_install(0, BOARD);
		phys_bad = ext_where(3 * UNIT + 9);
		CHECK(run_once() == FOTA_ST_FAILED, "unreadable page");
		last_state(&v);
		CHECK(v == FOTA_FAIL_DRY_RUN, "dry run reason, got %u", (unsigned)v);
		CHECK(app_is(old_img), "app untouched");
		phys_bad = UINT32_MAX;
	}
}

static void test_flash_errors(void)
{
	// One failed program: the copy retries
	stage_install(0, BOARD);
	ops = 0;
	fail_at = 3;
	CHECK(run_once() == FOTA_ST_CONFIRMED, "a failed program retried");
	fail_at = -1;
	CHECK(app_is(new_img), "new app");
	CHECK(!rule_broken, "flash rules kept");
}

// A rollback the flash stops stays `rolling back` (no start meanwhile) and finishes once the flash works
static void test_rollback_stuck(void)
{
	stage_install(FOTA_APP_CONFIRMS, BOARD);
	for (int k = 0; k < 3; k++) {
		run_once();
	}
	app_dead = true;
	CHECK(run_once() == FOTA_ST_ROLLBACK, "flash stops the rollback");
	CHECK(run_once() == FOTA_ST_ROLLBACK, "still rolling back");
	app_dead = false;
	CHECK(run_once() == FOTA_ST_ROLLED_BACK, "then finishes");
	CHECK(app_is(old_img), "old app back");
	CHECK(!rule_broken, "flash rules kept");

	// The install's own swap: back to the old image, or rolling back until the flash lets it
	stage_install(0, BOARD);
	app_dead = true;
	CHECK(run_once() == FOTA_ST_ROLLBACK, "install stopped: rolling back");
	app_dead = false;
	CHECK(run_once() == FOTA_ST_ROLLED_BACK, "then back");
	CHECK(app_is(old_img), "old app");
}

static bool low(void)
{
	return true;
}

// A flat battery holds back only an install that hasn't begun: the old app starts, and the install waits
static void test_battery_low(void)
{
	stage_install(FOTA_APP_CONFIRMS, BOARD);
	io.battery_low = low;
	CHECK(run_once() == FOTA_ST_PENDING && run_once() == FOTA_ST_PENDING, "low: the install stays pending");
	CHECK(app_is(old_img), "the old app untouched");
	io.battery_low = NULL;
	CHECK(run_once() == FOTA_ST_TRIAL, "charged: installed");
	CHECK(app_is(new_img), "new app on trial");
	io.battery_low = low;
	uint32_t v;
	CHECK(run_once() == FOTA_ST_TRIAL && last_state(&v) == FOTA_ST_TRIAL && v == 2, "low: a trial start counts");
	run_once();
	CHECK(run_once() == FOTA_ST_ROLLED_BACK, "low: an app that never confirms still goes back");
	CHECK(app_is(old_img), "old app back");

	// Cut short: the app region may be half of each image, so it goes on
	stage_install(0, BOARD);
	fota_log_t log;
	fota_log_read(&area_f, &log);
	CHECK(fota_log_append(&area_f, &log, FOTA_ST_WRITING, 0), "under way");
	CHECK(run_once() == FOTA_ST_CONFIRMED, "low: an install under way finishes");
	CHECK(app_is(new_img), "new app whole");
	io.battery_low = NULL;
	CHECK(!rule_broken, "flash rules kept");
}

// A transfer's progress log torn by a power cut: the app can't read it, so the stage erases it
static void test_scratch_torn(void)
{
	stage_install(0, BOARD);
	CHECK(run_once() == FOTA_ST_CONFIRMED, "installed");
	memset(area_mem + FOTA_PG_SCRATCH * UNIT, 0x5A, UNIT / 2);
	memset(area_torn + FOTA_PG_SCRATCH * UNIT / QW, 1, UNIT / QW);
	CHECK(run_once() == FOTA_ST_CONFIRMED, "state kept");
	uint8_t page[UNIT];
	CHECK(sim_read(&area_sim, FOTA_PG_SCRATCH * UNIT, page, UNIT), "progress log readable");
	CHECK(page[0] == 0xFF && page[UNIT - 1] == 0xFF, "and erased");
	CHECK(app_is(new_img), "app untouched");
	CHECK(!rule_broken, "flash rules kept");
}

// An area with no record: another firmware's data in it stays as it was, and a page that can't be read is cleared
static void test_foreign_area(void)
{
	static uint8_t before[sizeof area_mem];
	stage_install(0, BOARD);
	sim_reset(&area_sim);
	memset(area_mem, 0x5A, sizeof area_mem);
	memset(area_used, 1, sizeof area_used);
	memcpy(before, area_mem, sizeof before);
	CHECK(run_once() == FOTA_ST_NONE, "no record");
	CHECK(memcmp(before, area_mem, sizeof before) == 0, "foreign data kept");
	memset(area_torn, 1, UNIT / QW);
	CHECK(run_once() == FOTA_ST_NONE && area_torn[0] == 0, "unreadable log page cleared");
	CHECK(memcmp(before + UNIT, area_mem + UNIT, sizeof before - UNIT) == 0, "the rest kept");
}

// A copy plan touches the area's fixed pages only; a block the map leaves out reads 0xFF
static void test_meta_only(void)
{
	if (!copy_mode) {
		return;
	}
	short_new = true;
	stage_install(FOTA_APP_CONFIRMS, BOARD);
	CHECK(run_once() == FOTA_ST_TRIAL, "short image on trial");
	CHECK(app_is(new_img), "short image installed, its tail erased");
	short_new = false;
	stage_install(FOTA_APP_CONFIRMS, BOARD);
	for (int k = 0; k < 4; k++) {
		run_once();
	}
	bool clean = true;
	for (uint32_t k = FOTA_PG_META * UNIT; k < sizeof area_mem; k++) {
		clean = clean && area_mem[k] == 0xFF;
	}
	CHECK(clean, "area past the fixed pages untouched");
	CHECK(app_is(old_img), "rolled back");
}

// A power cut at every erase and program from the given start state to the end; each cut start is followed by
// clean starts until the stage settles
static void cut_everywhere(uint16_t flags, int trials_first, uint8_t want, const uint8_t *want_img, const char *what)
{
	long total;
	stage_install(flags, BOARD);
	for (int k = 0; k < trials_first; k++) {
		run_once();
	}
	ops = 0;
	CHECK(run_once() == want, "%s: clean run", what);
	total = ops;
	int bad = 0;
	for (long c = 0; c < total; c++) {
		stage_install(flags, BOARD);
		for (int k = 0; k < trials_first; k++) {
			run_once();
		}
		uint8_t st = 0;
		ops = 0;
		cut_at = c;
		const bool done = start(&st);
		cut_at = -1;
		if (done) {
			continue;	// the cut call wasn't reached (a page skipped)
		}
		st = run_once();
		if (st != want || !app_is(want_img) || rule_broken) {
			if (bad++ < 5) {
				printf("  %s: cut at %ld of %ld: state %u, image %s\n", what, c, total, st,
				       app_is(want_img) ? "ok" : "wrong");
			}
		}
		// A second clean start must not change anything
		CHECK(run_once() == want || want == FOTA_ST_TRIAL, "%s: settles", what);
	}
	CHECK(bad == 0, "%s: %d of %ld cuts went wrong", what, bad, total);
	CHECK(!rule_broken, "%s: flash rules kept", what);
}

// Two cuts: the first anywhere, the next anywhere in the start after it
static void cut_twice(void)
{
	stage_install(0, BOARD);
	ops = 0;
	run_once();
	const long total = ops;
	int bad = 0, runs = 0;
	for (long c1 = 0; c1 < total; c1 += 7) {
		for (long c2 = 0; c2 < total; c2 += 11) {
			stage_install(0, BOARD);
			uint8_t st;
			ops = 0;
			cut_at = c1;
			if (start(&st)) {
				continue;
			}
			ops = 0;
			cut_at = c2;
			(void)start(&st);
			st = run_once();
			runs++;
			if (st != FOTA_ST_CONFIRMED || !app_is(new_img)) {
				if (bad++ < 5) {
					printf("  twice: cuts %ld, %ld: state %u\n", c1, c2, st);
				}
			}
		}
	}
	CHECK(bad == 0 && runs > 0, "double cuts: %d of %d went wrong", bad, runs);
}

static void test_log(void)
{
	sim_reset(&area_sim);
	fota_log_t log;
	fota_log_read(&area_f, &log);
	CHECK(log.last.state == FOTA_ST_NONE, "empty log");
	cut_at = -1;
	// The first entry into an empty log is one program, no erase
	ops = 0;
	CHECK(fota_log_append(&area_f, &log, FOTA_ST_TRIAL, 0) && ops == 1, "first entry: %ld flash calls", ops);
	sim_reset(&area_sim);
	fota_log_read(&area_f, &log);
	// Three pages' worth: the log moves between its two pages
	for (uint32_t k = 1; k <= 3 * UNIT / sizeof(fota_rec_t); k++) {
		CHECK(fota_log_append(&area_f, &log, FOTA_ST_TRIAL, k), "append %u", (unsigned)k);
		fota_log_t back;
		fota_log_read(&area_f, &back);
		if (back.last.value != k || back.last.seq != k) {
			CHECK(false, "read back %u: %u", (unsigned)k, (unsigned)back.last.value);
			break;
		}
	}
	// A cut append: the entry before counts, and tidy leaves no torn slot. The first cut falls on the move to the
	// other page (the newest page is full), the second on a slot in the newest page
	for (int round = 0; round < 2; round++) {
		fota_log_read(&area_f, &log);
		const uint32_t seq = log.last.seq;
		ops = 0;
		cut_at = 0;
		if (setjmp(reset) == 0) {
			fota_log_append(&area_f, &log, FOTA_ST_CONFIRMED, 0);
		}
		cut_at = -1;
		fota_log_read(&area_f, &log);
		CHECK(log.last.seq == seq && log.last.state == FOTA_ST_TRIAL, "torn entry ignored");
		CHECK(log.torn[0] || log.torn[1], "torn page seen");
		CHECK(fota_log_tidy(&area_f, &log), "tidy");
		fota_log_read(&area_f, &log);
		CHECK(!log.torn[0] && !log.torn[1] && log.last.state == FOTA_ST_TRIAL && log.last.seq >= seq, "tidied");
		CHECK(fota_log_append(&area_f, &log, FOTA_ST_TRIAL, 0), "append after tidy");
	}
	fota_log_read(&area_f, &log);
	CHECK(fota_log_append(&area_f, &log, FOTA_ST_CONFIRMED, 0), "append");
	fota_log_read(&area_f, &log);
	CHECK(log.last.state == FOTA_ST_CONFIRMED, "confirmed after tidy");
	CHECK(!rule_broken, "flash rules kept");
}

// A block that holds the new image or the old copy and has no place fails the plan: it would install nothing
static void test_map_lost(void)
{
	if (!copy_mode) {
		return;
	}
	stage_install(0, BOARD);
	const uint8_t sha[SHA256_LEN] = { 0 };
	const int lost[] = { 0, 2, (int)(fota_plan_old_off(sizeof app_mem, EXT_SHIFT) >> EXT_SHIFT) + 1 };
	for (unsigned k = 0; k < sizeof lost / sizeof lost[0]; k++) {
		static fota_plan_writer_t w;
		map_lost = lost[k];
		CHECK(fota_plan_begin(&w, &meta_f, &app_f, &ext_img, APP_ADDR, sizeof app_mem, old_len, new_len, sha, 0),
		      "plan begins");
		int r;
		while ((r = fota_plan_step(&w)) == 0) {
		}
		CHECK(r < 0, "a written block without a place fails the plan");
	}
	map_lost = -1;
}

int main(void)
{
	test_log();
	for (int m = 0; m < 2; m++) {
		copy_mode = m == 1;
		test_install();
		test_trial_and_rollback();
		test_refusals();
		test_flash_errors();
		test_scratch_torn();
		test_foreign_area();
		test_rollback_stuck();
		test_battery_low();
		test_meta_only();
		test_map_lost();
		cut_everywhere(0, 0, FOTA_ST_CONFIRMED, new_img, copy_mode ? "copy install" : "install");
		cut_everywhere(FOTA_APP_CONFIRMS, 3, FOTA_ST_ROLLED_BACK, old_img, copy_mode ? "copy rollback" : "rollback");
		cut_twice();
	}
	printf("fotaStageTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}

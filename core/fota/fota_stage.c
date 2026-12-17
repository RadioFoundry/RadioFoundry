// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The first stage's install logic (fota_stage.h). A swap plan: page i of the app region (A) and of the staged image (S)
// swap through the scratch page (C): C := S; S := A; A := C. At any reset the hashes of A, S and C say which step was
// cut. A copy plan: A := the new image's page i from the external image, and back from the old one's copy there.
#include <string.h>
#include "fota/fota_stage.h"
#include "fota/fota_record.h"
#include "fota/fota_plan.h"
#include "support/sha256.h"

#define TRIAL_STARTS	3u	// starts without a confirm before a rollback
#define COPY_TRIES	3u

enum { R_OK, R_FOREIGN, R_FLASH };
#define IMAGE_TRIES	3	// probes of the external image's chip before a start goes on without it

typedef struct {
	const fota_stage_io_t *io;
	fota_plan_t plan;
	fota_log_t log;
	uint16_t map[FOTA_PLAN_MAP_MAX];	// a copy plan's
	fota_flash_t img;		// a copy plan's external image, through the map
	const fota_flash_t *ext;		// the chip under it, NULL when none answers
} stage_t;

static void feed(const stage_t *s)
{
	if (s->io->feed != NULL) {
		s->io->feed();
	}
}

static uint32_t unit(const stage_t *s)
{
	return s->plan.unit_size;
}

// The page's hash; false when it can't be read (a torn page reads as unknown)
static bool hash(const stage_t *s, const fota_flash_t *f, uint32_t off, uint8_t out[FOTA_HASH_LEN])
{
	feed(s);
	return fota_page_hash(f, off, unit(s), s->io->buf, unit(s), out);
}

static bool same(const uint8_t *a, const uint8_t *b)
{
	return memcmp(a, b, FOTA_HASH_LEN) == 0;
}

static bool plan_hash(const stage_t *s, uint32_t i, bool old, uint8_t out[FOTA_HASH_LEN])
{
	return s->io->area->read(s->io->area->ctx, fota_plan_hash_off(&s->plan, i, old), out, FOTA_HASH_LEN);
}

// The page at off in f is the one in buf, byte for byte; stops at the first difference or an unreadable piece
static bool holds(const stage_t *s, const fota_flash_t *f, uint32_t off)
{
	uint8_t piece[64];
	for (uint32_t k = 0; k < unit(s); k += sizeof piece) {
		if (!f->read(f->ctx, off + k, piece, sizeof piece) || memcmp(piece, s->io->buf + k, sizeof piece) != 0) {
			return false;
		}
	}
	return true;
}

// Copy one page and check the copy hashes to want
static bool copy(const stage_t *s, const fota_flash_t *from, uint32_t from_off, const fota_flash_t *to, uint32_t to_off,
		 const uint8_t want[FOTA_HASH_LEN])
{
	uint8_t h[FOTA_HASH_LEN];
	for (uint32_t t = 0; t < COPY_TRIES; t++) {
		feed(s);
		if (!from->read(from->ctx, from_off, s->io->buf, unit(s))) {
			continue;
		}
		sha256_t sh;
		uint8_t full[SHA256_LEN];
		sha256_init(&sh);
		sha256_update(&sh, s->io->buf, unit(s));
		sha256_final(&sh, full);
		if (!same(full, want)) {
			continue;	// the source didn't read back as itself
		}
		feed(s);
		if (holds(s, to, to_off)) {
			return true;	// already there (a resumed swap): no erase or program
		}
		if (to->erase(to->ctx, to_off) && to->program(to->ctx, to_off, s->io->buf, unit(s)) && hash(s, to, to_off, h) &&
		    same(h, want)) {
			return true;
		}
	}
	return false;
}

// The external image's bytes through the plan's map; a block never written reads 0xFF
static bool img_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	const stage_t *s = ctx;
	const uint32_t sh = s->plan.map_shift, mask = (1u << sh) - 1u;
	uint8_t *d = dst;
	while (len > 0) {
		const uint32_t b = off >> sh;
		const uint32_t n = mask + 1u - (off & mask) < len ? mask + 1u - (off & mask) : len;
		if (b >= s->plan.map_len) {
			return false;
		}
		if (s->map[b] == FOTA_PLAN_UNMAPPED) {
			memset(d, 0xFF, n);
		} else if (!s->ext->read(s->ext->ctx, (uint32_t)s->map[b] << sh | (off & mask), d, n)) {
			return false;
		}
		off += n;
		d += n;
		len -= n;
	}
	return true;
}

// Constant in a stage that carries one kind, so the other's code drops out
static bool copy_plan(const stage_t *s)
{
	return FOTA_STAGE_COPY && (!FOTA_STAGE_SWAP || s->plan.version == FOTA_PLAN_VERSION_COPY);
}

// The new image's first byte: in the external image or the area
static const fota_flash_t *staged(const stage_t *s, uint32_t *off)
{
	*off = copy_plan(s) ? 0u : FOTA_PG_IMAGE * unit(s);
	return copy_plan(s) ? &s->img : s->io->area;
}

static void progress(const stage_t *s, uint32_t i, bool back)
{
	if (s->io->progress != NULL) {
		s->io->progress(i, s->plan.units, back);
	}
}

// A copy plan: every app page to the new image's (or the old one's: back), each copy read back and hashed. A page
// that already holds it is left alone, so a cut install resumes where it stopped
static int copy_all(const stage_t *s, bool back)
{
	const uint32_t from = back ? (uint32_t)s->plan.old_block << s->plan.map_shift : 0u;
	for (uint32_t i = 0; i < s->plan.units; i++) {
		uint8_t want[FOTA_HASH_LEN], h[FOTA_HASH_LEN];
		progress(s, i, back);
		if (!plan_hash(s, i, back, want)) {
			return R_FLASH;
		}
		if ((!hash(s, s->io->app, i * unit(s), h) || !same(h, want)) &&
		    !copy(s, &s->img, from + i * unit(s), s->io->app, i * unit(s), want)) {
			return R_FLASH;
		}
	}
	return R_OK;
}

// Bring page i to A = a_want, S = s_want, from A = s_want, S = a_want, whatever step a reset cut
static int swap_page(const stage_t *s, uint32_t i, const uint8_t *a_want, const uint8_t *s_want, bool back)
{
	const fota_flash_t *app = s->io->app, *area = s->io->area;
	const uint32_t a_off = i * unit(s), s_off = (FOTA_PG_IMAGE + i) * unit(s), c_off = FOTA_PG_SCRATCH * unit(s);
	uint8_t ha[FOTA_HASH_LEN], hs[FOTA_HASH_LEN], hc[FOTA_HASH_LEN];
	if (same(a_want, s_want)) {
		return R_OK;
	}
	const bool a_ok = hash(s, app, a_off, ha);
	if (a_ok && same(ha, a_want)) {
		return R_OK;	// done: A is written only after S holds the other
	}
	const bool a_old = a_ok && same(ha, s_want);
	const bool s_ok = hash(s, area, s_off, hs);
	if (s_ok && same(hs, a_want)) {
		// C may be torn: start the page over
		if (!a_old) {
			// Going back after the A write failed: S has the old page; the new one isn't needed again
			if (back && hash(s, area, c_off, hc) && same(hc, s_want)) {
				return copy(s, area, s_off, app, a_off, a_want) ? R_OK : R_FLASH;
			}
			return R_FOREIGN;
		}
		if (!copy(s, area, s_off, area, c_off, a_want)) {
			return R_FLASH;
		}
	} else {
		if (!hash(s, area, c_off, hc) || !same(hc, a_want)) {
			return R_FOREIGN;
		}
		if (!(s_ok && same(hs, s_want))) {
			// S was torn on its way to the old page: A still is that page
			if (!a_old) {
				return R_FOREIGN;
			}
		} else {
			return copy(s, area, c_off, app, a_off, a_want) ? R_OK : R_FLASH;
		}
	}
	if (!copy(s, app, a_off, area, s_off, s_want) || !copy(s, area, c_off, app, a_off, a_want)) {
		return R_FLASH;
	}
	return R_OK;
}

static int swap_all(const stage_t *s, bool back)
{
	for (uint32_t i = 0; i < s->plan.units; i++) {
		uint8_t hn[FOTA_HASH_LEN], ho[FOTA_HASH_LEN];
		progress(s, i, back);
		if (!plan_hash(s, i, false, hn) || !plan_hash(s, i, true, ho)) {
			return R_FLASH;
		}
		const int r = back ? swap_page(s, i, ho, hn, true) : swap_page(s, i, hn, ho, false);
		if (r != R_OK) {
			return r;
		}
	}
	return R_OK;
}

// A page the swap can't place may be a misread (a hash unit that stopped gives a zero digest once, then the software
// hash takes over): one more pass, which resumes where the first stopped, before the stage believes it
static int swap_twice(const stage_t *s, bool back)
{
	if (copy_plan(s)) {
		return copy_all(s, back);	// each copy reads and hashes up to COPY_TRIES times already
	}
	if (!FOTA_STAGE_SWAP) {
		return R_FLASH;
	}
	const int r = swap_all(s, back);
	return r == R_OK ? r : swap_all(s, back);
}

// SHA-256 of the new image's bytes at off in f
static bool image_sha(const stage_t *s, const fota_flash_t *f, uint32_t off)
{
	sha256_t sh;
	uint8_t h[SHA256_LEN];
	sha256_init(&sh);
	for (uint32_t done = 0; done < s->plan.new_len;) {
		uint32_t n = s->plan.new_len - done < unit(s) ? s->plan.new_len - done : unit(s);
		feed(s);
		if (!f->read(f->ctx, off + done, s->io->buf, n)) {
			return false;
		}
		sha256_update(&sh, s->io->buf, n);
		done += n;
	}
	sha256_final(&sh, h);
	return memcmp(h, s->plan.new_sha, SHA256_LEN) == 0;
}

// The staged image names this board, runs at the app's address and is as long as the plan says
static bool header_ok(const stage_t *s)
{
	fota_app_hdr_t h;
	char board[FOTA_BOARD_LEN] = { 0 };
	strncpy(board, s->io->board, sizeof board - 1u);
	uint32_t off;
	const fota_flash_t *f = staged(s, &off);
	return f->read(f->ctx, off + FOTA_APP_HDR_OFFSET, &h, sizeof h) &&
	       h.magic == FOTA_APP_MAGIC && h.version == FOTA_APP_HDR_VERSION && h.size == sizeof h &&
	       h.stage_abi <= FOTA_STAGE_ABI && memcmp(h.board, board, sizeof board) == 0 &&
	       h.app_start == s->io->app_addr && h.app_end - h.app_start == s->plan.new_len;
}

// Every page as the plan says before anything is written: the app's, the new image's, and a copy plan's copy of the
// old image
static bool dry_run(const stage_t *s)
{
	uint32_t off;
	const fota_flash_t *f = staged(s, &off);
	const uint32_t old = (uint32_t)s->plan.old_block << s->plan.map_shift;
	for (uint32_t i = 0; i < s->plan.units; i++) {
		uint8_t want[FOTA_HASH_LEN], h[FOTA_HASH_LEN];
		if (!plan_hash(s, i, true, want) || !hash(s, s->io->app, i * unit(s), h) || !same(h, want) ||
		    (copy_plan(s) && (!hash(s, f, old + i * unit(s), h) || !same(h, want))) ||
		    !plan_hash(s, i, false, want) || !hash(s, f, off + i * unit(s), h) || !same(h, want)) {
			return false;
		}
	}
	return image_sha(s, f, off);
}

static uint8_t record(stage_t *s, uint8_t state, uint32_t value)
{
	(void)fota_log_append(s->io->area, &s->log, state, value);
	return s->log.last.state;
}

// A rollback the flash stops stays `rolling back`: the application region is half of each image, so the next start
// tries again and none starts the application meanwhile
static uint8_t roll_back(stage_t *s)
{
	switch (swap_twice(s, true)) {
	case R_OK:
		return record(s, FOTA_ST_ROLLED_BACK, 0);
	case R_FOREIGN:
		return record(s, FOTA_ST_SUPERSEDED, 0);
	default:
		return FOTA_ST_ROLLBACK;
	}
}

static uint8_t write_new(stage_t *s)
{
	const int r = swap_twice(s, false);
	if (r == R_FOREIGN) {
		return record(s, FOTA_ST_SUPERSEDED, 0);
	}
	if (r != R_OK || !image_sha(s, s->io->app, 0)) {
		if (record(s, FOTA_ST_ROLLBACK, r == R_OK ? FOTA_FAIL_VERIFY : FOTA_FAIL_FLASH) != FOTA_ST_ROLLBACK) {
			return s->log.last.state;
		}
		return roll_back(s);
	}
	return (s->plan.flags & FOTA_PLAN_CONFIRMS) ? record(s, FOTA_ST_TRIAL, 1) : record(s, FOTA_ST_CONFIRMED, 0);
}

// A power cut while the app wrote the transfer's progress log can leave that page unreadable (ECC), and the app stops
// on such a read: the stage, which takes it as a failed read, clears the page and the transfer starts over
static void unreadable_clear(const stage_t *s, uint32_t page)
{
	const fota_flash_t *a = s->io->area;	// no plan loaded here: the page is the area's erase unit
	if (!a->read(a->ctx, page * a->erase_size, s->io->buf, a->erase_size)) {
		(void)a->erase(a->ctx, page * a->erase_size);
	}
}

uint8_t fota_stage_run(const fota_stage_io_t *io)
{
	stage_t s = { .io = io };
	fota_log_read(io->area, &s.log);
	// No record at all: what the area holds may be another firmware's data, so only a page that can't be read is
	// cleared. The application tidies the log before it stages an image
	if (s.log.last.state == FOTA_ST_NONE) {
		unreadable_clear(&s, 0);
		unreadable_clear(&s, 1);
		unreadable_clear(&s, FOTA_PG_SCRATCH);
		return FOTA_ST_NONE;
	}
	if ((s.log.torn[0] || s.log.torn[1]) && !fota_log_tidy(io->area, &s.log)) {
		return s.log.last.state;
	}
	const uint8_t st = s.log.last.state;
	if (st != FOTA_ST_PENDING && st != FOTA_ST_WRITING && st != FOTA_ST_TRIAL && st != FOTA_ST_ROLLBACK) {
		unreadable_clear(&s, FOTA_PG_SCRATCH);
		return st;
	}
	if (!fota_plan_load(io->area, io->app_addr, io->app->size, io->app->erase_size, &s.plan, s.map) ||
	    (s.plan.version == FOTA_PLAN_VERSION_COPY ? !FOTA_STAGE_COPY : !FOTA_STAGE_SWAP)) {
		return record(&s, FOTA_ST_FAILED, FOTA_FAIL_PLAN);
	}
	if (st == FOTA_ST_PENDING && io->battery_low != NULL && io->battery_low()) {
		return st;
	}
	// The external flash didn't answer this start: a pending install fails before any write; a copy under way, or a
	// rollback, waits for a start where it answers (a half-copied app never runs)
	if (copy_plan(&s) && io->image != NULL) {
		for (int k = 0; k < IMAGE_TRIES && s.ext == NULL; k++) {
			s.ext = io->image();
			feed(&s);
		}
	}
	const bool no_image = copy_plan(&s) && s.ext == NULL;
	if (no_image && st != FOTA_ST_TRIAL) {
		return st == FOTA_ST_PENDING ? record(&s, FOTA_ST_FAILED, FOTA_FAIL_PLAN) : st;
	}
	if (FOTA_STAGE_COPY) {
		s.img = (fota_flash_t){ .ctx = &s, .size = (uint32_t)s.plan.map_len << s.plan.map_shift, .read = img_read };
	}
	switch (st) {
	case FOTA_ST_PENDING:
		if (!header_ok(&s)) {
			return record(&s, FOTA_ST_FAILED, FOTA_FAIL_HEADER);
		}
		if (!dry_run(&s)) {
			return record(&s, FOTA_ST_FAILED, FOTA_FAIL_DRY_RUN);
		}
		if (record(&s, FOTA_ST_WRITING, 0) != FOTA_ST_WRITING) {
			return s.log.last.state;
		}
		return write_new(&s);
	case FOTA_ST_WRITING:
		return write_new(&s);
	case FOTA_ST_TRIAL: {
		// Somebody installed over the cable since: the first page isn't the new one
		uint8_t want[FOTA_HASH_LEN], h[FOTA_HASH_LEN];
		if (!plan_hash(&s, 0, false, want) ||
		    ((!hash(&s, io->app, 0, h) || !same(h, want)) && (!hash(&s, io->app, 0, h) || !same(h, want)))) {
			return record(&s, FOTA_ST_SUPERSEDED, 0);	// (read twice: see swap_twice)
		}
		if (s.log.last.value < TRIAL_STARTS) {
			return record(&s, FOTA_ST_TRIAL, s.log.last.value + 1u);
		}
		if (no_image) {
			return st;
		}
		if (record(&s, FOTA_ST_ROLLBACK, FOTA_FAIL_NO_CONFIRM) != FOTA_ST_ROLLBACK) {
			return s.log.last.state;
		}
		return roll_back(&s);
	}
	default:	// FOTA_ST_ROLLBACK
		return roll_back(&s);
	}
}

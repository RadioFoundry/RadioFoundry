// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA transfer engine (fota_xfer.h). A full image lands where the stage takes it (FOTA_PG_IMAGE); a delta lands at
// the top of the area and the image is built below it. Pages are erased as their first chunk arrives. The session
// lives in RAM, and each staged page that holds all its chunks is logged in the scratch page (fota_format.h): a host that
// lost the link, or a radio that restarted, gets the chunks still missing on the next START of the same object.
//
// With an external image (hal_fota_t.image) the new image lands at its offset 0 and a delta where the running image's
// copy goes (fota_plan_old_off); once the image is built the running image is copied there. Its program unit is larger
// than a chunk: chunks gather in a RAM buffer and each unit is programmed whole, in address order.
#include <string.h>
#include "fota/fota_xfer.h"
#include "fota/fota_delta.h"
#include "fota/fota_plan.h"
#include "fota/fota_record.h"
#include "fota/fota_keys.h"
#include "support/rsa_verify.h"
#include "support/sha256.h"

#define HASH_STEP	(32u * 1024u)	// bytes hashed per VERIFY call
#define PLAN_STEP	4u		// plan hashes per VERIFY call
#define MAX_PAGES	(FOTA_XFER_MAX_CHUNKS * FOTA_CHUNK / 4096u)	// staging pages the erase map covers (4 KB and up)
#define NO_UNIT		0xFFFFFFFFu
#define CONFIRM_TRIES	3u

static struct {
	const fota_xfer_cfg_t *cfg;
	uint8_t xs, kind, phase, fail;
	uint32_t len, chunks, have, base;	// base: the object's offset in the staging flash
	uint32_t log_off;			// the progress log's next free entry (area offset), 0: not logging
	uint32_t done, total;			// the phase's progress
	uint32_t new_len, old_len;
	uint8_t sha[SHA256_LEN];		// START's
	uint8_t new_sha[SHA256_LEN];
	uint16_t new_flags;
	uint32_t new_seq;			// the built image's build_seq
	uint32_t zlo, zhi;			// bytes the hash reads as zeros (from the hashed part's start), zhi 0: none
	uint8_t sig;				// SIG_*
	fota_manifest_t man;			// START's, when signed
	bool confirm_done;
	bool link_checked;	// the start's one look for FOTA_REC_LINK_BACK
	bool installing;	// INSTALL was taken: the restart is due
	uint8_t confirm_tries;
	sha256_t sh;
	uint8_t bits[FOTA_XFER_MAX_CHUNKS / 8u];
	uint8_t erased[MAX_PAGES / 8u];
	union {
		fota_delta_t delta;
		fota_plan_writer_t plan;
	} w;
	uint32_t pu;				// external image: the program unit in pbuf (offset), NO_UNIT for none
	uint8_t pbuf[FOTA_XFER_PROG_MAX > 0 ? FOTA_XFER_PROG_MAX : 1];
	// The delta's raw block; the hash's read buffer; the signature check's scratch (only while receiving)
	union {
		uint8_t blk[FOTA_DELTA_BLOCK_MAX];
		uint32_t blkw[FOTA_DELTA_BLOCK_MAX / 4u];
	};
} x;

enum { SIG_NONE, SIG_WAIT, SIG_OK };	// unsigned; a manifest waiting for SIGN; signature checked

_Static_assert(FOTA_DELTA_BLOCK_MAX >= RSA2048_WORK * 4u, "the signature check borrows the block buffer");

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, v);
	put16(p + 2, v >> 16);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static const fota_flash_t *area(void)
{
	return &x.cfg->hal->area;
}

static const fota_flash_t *app(void)
{
	return &x.cfg->hal->app;
}

static uint32_t unit(void)
{
	return area()->erase_size;
}

static const fota_image_t *ext(void)
{
	return x.cfg->hal->image;
}

// Where objects and the new image are staged: the external image, or the area
static const fota_flash_t *stg(void)
{
	return ext() != NULL ? &ext()->flash : area();
}

// The staging flash's erase unit (the progress log's pages)
static uint32_t spage(void)
{
	return stg()->erase_size;
}

// The new image's first byte in the staging flash
static uint32_t img_off(void)
{
	return ext() != NULL ? 0u : FOTA_PG_IMAGE * unit();
}

static uint32_t old_off(void)
{
	return fota_plan_old_off(x.cfg->hal->app_max, ext()->shift);
}

// An external image this build can write: its chip answers, whole units that fit the buffer, a whole number of them
// per app page, the area's fixed pages
static bool ext_ok(void)
{
	const fota_flash_t *f = &ext()->flash;
	return (ext()->ready == NULL || ext()->ready()) && f->prog_size > FOTA_CHUNK && f->prog_size % FOTA_CHUNK == 0 && f->prog_size <= FOTA_XFER_PROG_MAX &&
	       f->erase_size == f->prog_size && unit() % f->prog_size == 0 && area()->size >= FOTA_PG_META * unit() && old_off() < f->size;
}

// Bit pg of the erase map, pg a staging page from the object's first
static bool erased(uint32_t pg)
{
	const uint32_t k = pg - x.base / spage();
	return k < MAX_PAGES && ((x.erased[k / 8u] >> (k % 8u)) & 1u);
}

static void set_erased(uint32_t pg, bool on)
{
	const uint32_t k = pg - x.base / spage();
	if (k < MAX_PAGES) {
		x.erased[k / 8u] = (uint8_t)(on ? x.erased[k / 8u] | 1u << (k % 8u) : x.erased[k / 8u] & ~(1u << (k % 8u)));
	}
}

static uint32_t round_up(uint32_t v, uint32_t u)
{
	return (v + u - 1u) / u * u;
}

static uint32_t log_page(void)
{
	return FOTA_PG_SCRATCH * unit();
}

// The progress log goes: a failed object isn't resumed after a restart
static void log_drop(void)
{
	x.log_off = 0;
	(void)area()->erase(area()->ctx, log_page());
}

static bool running_hdr(fota_app_hdr_t *h)
{
	return app()->read(app()->ctx, FOTA_APP_HDR_OFFSET, h, sizeof *h) && h->magic == FOTA_APP_MAGIC &&
	       h->size == sizeof *h && h->app_end > h->app_start && h->app_end - h->app_start <= x.cfg->hal->app_max;
}

// The running image's length, 0 without a header
static uint32_t running_len(void)
{
	fota_app_hdr_t h;
	return running_hdr(&h) ? h.app_end - h.app_start : 0u;
}

static uint32_t page_bytes(uint32_t n)
{
	return round_up(n, unit());
}

// The area as far as the erase map reaches
static uint32_t area_size(void)
{
	return area()->size / unit() < MAX_PAGES ? area()->size : MAX_PAGES * unit();
}

// A copy plan's map reaches FOTA_PLAN_MAP_MAX blocks from the image's start, the running image's copy included: the
// bytes an image may have past that copy's start (fota_plan_begin)
static uint32_t map_room(void)
{
	const uint64_t reach = (uint64_t)FOTA_PLAN_MAP_MAX << ext()->shift;
	return reach > old_off() ? (uint32_t)(reach - old_off() < 0xFFFFFFFFu ? reach - old_off() : 0xFFFFFFFFu) : 0u;
}

// Bytes a full image may have: the area after the fixed pages, the app region, the plan's hash lists. The swap takes
// as many pages as the longer of the two images: a running image longer than the room leaves none
static uint32_t full_max(void)
{
	if (ext() != NULL && !ext_ok()) {
		return 0;
	}
	// The external image: up to the running image's copy, which must hold the longer of the two
	const uint32_t room = ext() != NULL ? (old_off() < stg()->size - old_off() ? old_off() : stg()->size - old_off())
					    : area_size() - FOTA_PG_IMAGE * unit();
	const uint32_t lists = (unit() - sizeof(fota_plan_t) - (ext() != NULL ? 2u * FOTA_PLAN_MAP_MAX : 0u)) /
			       (2u * FOTA_HASH_LEN) * unit();
	uint32_t m = room < x.cfg->hal->app_max ? room : x.cfg->hal->app_max;
	m = m < lists ? m : lists;
	if (ext() != NULL && map_room() < m) {
		m = map_room();
	}
	if (page_bytes(running_len()) > m) {
		return 0;
	}
	return m < FOTA_XFER_MAX_CHUNKS * FOTA_CHUNK ? m : FOTA_XFER_MAX_CHUNKS * FOTA_CHUNK;
}

// A delta sits at the area's top, above the image it builds and the running image's pages (INFO gives its length)
static uint32_t delta_max(void)
{
	if (ext() != NULL && !ext_ok()) {
		return 0;
	}
	const uint32_t room = ext() != NULL ? stg()->size - old_off() : area_size() - (FOTA_PG_IMAGE + 1u) * unit();
	return room < FOTA_XFER_MAX_CHUNKS * FOTA_CHUNK ? room : FOTA_XFER_MAX_CHUNKS * FOTA_CHUNK;
}

void fota_xfer_init(const fota_xfer_cfg_t *cfg)
{
	memset(&x, 0, sizeof x);
	x.cfg = cfg;
	x.pu = NO_UNIT;
}

static bool have(uint32_t i)
{
	return (x.bits[i / 8u] >> (i % 8u)) & 1u;
}

static size_t st_only(uint8_t *out, uint8_t st)
{
	out[0] = st;
	return 1;
}

static size_t info(uint8_t *out)
{
	fota_log_t log;
	fota_app_hdr_t h;
	fota_log_read(area(), &log);
	memset(out, 0, 60u + FOTA_KEY_SLOTS);
	out[0] = FOTA_X_OK;
	out[1] = FOTA_WIRE;
	out[2] = log.last.state;
	put32(out + 3, log.last.value);
	out[7] = x.xs;
	out[8] = x.kind;
	put16(out + 9, FOTA_CHUNK);
	put32(out + 11, unit());
	put32(out + 15, full_max());
	put32(out + 19, delta_max());
	put32(out + 23, x.len);
	put32(out + 27, x.have);
	put32(out + 31, x.chunks);
	if (running_hdr(&h)) {
		put32(out + 35, h.build_seq);
		memcpy(out + 39, h.board, FOTA_BOARD_LEN);
	}
	out[55] = (x.cfg->unsigned_ok ? 1u : 0u) | 2u | (ext() != NULL ? 4u : 0u);
	put32(out + 56, running_len());
	for (uint32_t k = 0; k < FOTA_KEY_SLOTS; k++) {
		out[60u + k] = fota_keys[k].alg;
	}
	return 60u + FOTA_KEY_SLOTS;
}

// An install the stage hasn't finished, or a new app not yet confirmed, keeps the area
static bool area_free(void)
{
	fota_log_t log;
	fota_log_read(area(), &log);
	const uint8_t s = log.last.state;
	return s == FOTA_ST_NONE || s == FOTA_ST_CONFIRMED || s == FOTA_ST_FAILED || s == FOTA_ST_ROLLED_BACK ||
	       s == FOTA_ST_SUPERSEDED;
}

// Chunks [first, end) of area page pg
static void page_chunks(uint32_t pg, uint32_t *first, uint32_t *end)
{
	*first = (pg * spage() - x.base) / FOTA_CHUNK;
	*end = ((pg + 1u) * spage() - x.base) / FOTA_CHUNK;
	*end = *end < x.chunks ? *end : x.chunks;
}

static void take_chunk(uint32_t i)
{
	x.bits[i / 8u] |= (uint8_t)(1u << (i % 8u));
	x.have++;
}

// A new object: its log starts over
static bool log_begin(const uint8_t sha[SHA256_LEN])
{
	fota_xlog_hdr_t h = { .magic = FOTA_XLOG_MAGIC, .kind = x.kind, .len = x.len };
	memcpy(h.sha, sha, SHA256_LEN);
	h.crc = fota_crc32(0, &h, sizeof h - 4u);
	x.log_off = 0;
	if (!area()->erase(area()->ctx, log_page()) || !area()->program(area()->ctx, log_page(), &h, sizeof h)) {
		return false;
	}
	x.log_off = log_page() + sizeof h;
	return true;
}

// The same object as the log's: the chunks of every page it lists count as received
static bool log_resume(void)
{
	fota_xlog_hdr_t h;
	if (!area()->read(area()->ctx, log_page(), &h, sizeof h) || h.magic != FOTA_XLOG_MAGIC ||
	    h.crc != fota_crc32(0, &h, sizeof h - 4u) || h.kind != x.kind || h.len != x.len ||
	    memcmp(h.sha, x.sha, SHA256_LEN) != 0) {
		return false;
	}
	x.log_off = log_page() + sizeof h;
	for (uint32_t off = x.log_off; off + sizeof(fota_xlog_page_t) <= log_page() + unit(); off += sizeof(fota_xlog_page_t)) {
		fota_xlog_page_t e;
		static const uint8_t blank[sizeof e] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
							 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
		const bool ok = area()->read(area()->ctx, off, &e, sizeof e);
		if (ok && memcmp(&e, blank, sizeof e) == 0) {
			continue;
		}
		x.log_off = off + sizeof e;	// a torn entry can't be programmed again: the next one goes after it
		const uint32_t pg = e.page;
		if (!ok || e.magic != FOTA_XLOG_PAGE || e.crc != fota_crc32(0, &e, sizeof e - 4u) || pg * spage() < x.base ||
		    pg * spage() >= x.base + x.len || pg - x.base / spage() >= MAX_PAGES || erased(pg)) {
			continue;
		}
		uint32_t i, end;
		set_erased(pg, true);
		for (page_chunks(pg, &i, &end); i < end; i++) {
			take_chunk(i);
		}
	}
	if (x.log_off + sizeof(fota_xlog_page_t) > log_page() + unit()) {
		x.log_off = 0;	// full: what is logged still counts
	}
	return true;
}

// Every chunk of page pg is staged: log it
static void log_page_done(uint32_t pg)
{
	uint32_t i, end;
	for (page_chunks(pg, &i, &end); i < end; i++) {
		if (!have(i)) {
			return;
		}
	}
	if (x.log_off == 0) {
		return;
	}
	fota_xlog_page_t e = { .magic = FOTA_XLOG_PAGE, .page = (uint16_t)pg };
	e.crc = fota_crc32(0, &e, sizeof e - 4u);
	// A failed entry only costs the page's chunks after a restart
	(void)area()->program(area()->ctx, x.log_off, &e, sizeof e);
	x.log_off += sizeof e;
	if (x.log_off + sizeof e > log_page() + unit()) {
		x.log_off = 0;
	}
}

// A manifest for this radio, before anything is erased: the board, the downgrade rule, and for a full image its
// length (the signature comes with SIGN; the image's hash once it is built)
static uint8_t manifest_ok(const uint8_t *m, uint8_t kind, uint32_t n)
{
	fota_manifest_t man;
	fota_app_hdr_t h;
	char board[FOTA_BOARD_LEN] = { 0 };
	memcpy(&man, m, sizeof man);
	strncpy(board, x.cfg->board, sizeof board - 1u);
	if (man.version != FOTA_MAN_VERSION || (kind == FOTA_KIND_FULL && man.len != n) ||
	    (man.stamp != FOTA_MAN_NO_STAMP && (man.stamp > man.len || man.len - man.stamp < 32u))) {
		return FOTA_X_BAD_ARG;
	}
	if (memcmp(man.board, board, sizeof board) != 0) {
		return FOTA_X_IMAGE;
	}
	if (!(man.flags & FOTA_MAN_DOWNGRADE) && running_hdr(&h) && man.build_seq < h.build_seq) {
		return FOTA_X_OLDER;
	}
	return FOTA_X_OK;
}

// SIGN: the manifest's signature by the key slot it names
static size_t sign(const uint8_t *req, size_t len, uint8_t *out)
{
	if (len != 1u + RSA2048_BYTES) {
		return st_only(out, FOTA_X_BAD_ARG);
	}
	if (x.xs != FOTA_XS_RECEIVING || x.sig == SIG_NONE) {
		return st_only(out, FOTA_X_REFUSED);
	}
	if (x.sig == SIG_OK) {
		return st_only(out, FOTA_X_OK);
	}
	uint8_t h[SHA256_LEN];
	sha256_init(&x.sh);
	sha256_update(&x.sh, &x.man, sizeof x.man);
	sha256_final(&x.sh, h);
	const fota_key_t *k = x.man.slot < FOTA_KEY_SLOTS ? &fota_keys[x.man.slot] : NULL;
	if (k == NULL || k->alg != x.man.alg || k->alg != FOTA_ALG_RSA2048 ||
	    !rsa2048_verify(k->n, req + 1, h, x.blkw)) {
		return st_only(out, FOTA_X_SIG);
	}
	x.sig = SIG_OK;
	return st_only(out, FOTA_X_OK);
}

static size_t start(const uint8_t *req, size_t len, uint8_t *out)
{
	const bool signed_ = len == 38u + sizeof(fota_manifest_t);
	if ((len != 38u && !signed_) || req[1] > FOTA_KIND_DELTA) {
		return st_only(out, FOTA_X_BAD_ARG);
	}
	const uint8_t kind = req[1];
	const uint32_t n = get32(req + 2);
	if (n == 0 || n > (kind == FOTA_KIND_FULL ? full_max() : delta_max())) {
		return st_only(out, FOTA_X_ROOM);
	}
	if (!area_free() || (!signed_ && !x.cfg->unsigned_ok)) {
		return st_only(out, FOTA_X_REFUSED);
	}
	if (signed_) {
		const uint8_t st = manifest_ok(req + 38, kind, n);
		if (st != FOTA_X_OK) {
			return st_only(out, st);
		}
	}
	// A failed object starts over
	const bool same = x.xs != FOTA_XS_IDLE && x.xs != FOTA_XS_FAILED && x.kind == kind && x.len == n &&
			  memcmp(x.sha, req + 6, SHA256_LEN) == 0;
	if (!same) {
		memset(x.bits, 0, sizeof x.bits);
		memset(x.erased, 0, sizeof x.erased);
		x.kind = kind;
		x.len = n;
		x.have = 0;
		x.chunks = (n + FOTA_CHUNK - 1u) / FOTA_CHUNK;
		x.base = kind == FOTA_KIND_FULL ? img_off() : ext() != NULL ? old_off() : area_size() - round_up(n, unit());
		x.pu = NO_UNIT;
		memcpy(x.sha, req + 6, SHA256_LEN);
		// A plan left from before must not install this; a restart since the same START resumes from the log
		if (x.xs == FOTA_XS_FAILED || !log_resume()) {
			memset(x.bits, 0, sizeof x.bits);
			memset(x.erased, 0, sizeof x.erased);
			x.have = 0;
			if (!area()->erase(area()->ctx, FOTA_PG_PLAN * unit()) || !log_begin(req + 6)) {
				x.xs = FOTA_XS_IDLE;
				return st_only(out, FOTA_X_FLASH);
			}
		} else if (!area()->erase(area()->ctx, FOTA_PG_PLAN * unit())) {
			x.xs = FOTA_XS_IDLE;
			return st_only(out, FOTA_X_FLASH);
		}
	}
	x.xs = FOTA_XS_RECEIVING;
	x.phase = FOTA_PH_NONE;
	x.fail = FOTA_X_OK;
	x.sig = signed_ ? SIG_WAIT : SIG_NONE;
	if (signed_) {
		memcpy(&x.man, req + 38, sizeof x.man);
	}
	out[0] = FOTA_X_OK;
	put16(out + 1, FOTA_CHUNK);
	put32(out + 3, x.chunks);
	put32(out + 7, x.have);
	return 11;
}

// The chunks staged in [from, to) are lost: they are sent again
static void drop_chunks(uint32_t from, uint32_t to)
{
	for (uint32_t k = (from - x.base) / FOTA_CHUNK; k < x.chunks && x.base + k * FOTA_CHUNK < to; k++) {
		if (have(k)) {
			x.bits[k / 8u] &= (uint8_t)~(1u << (k % 8u));
			x.have--;
		}
	}
}

// Program the external image's unit in pbuf, which replaces what it held, and read it back
static bool unit_flush(void)
{
	const fota_flash_t *f = stg();
	const uint32_t at = x.pu;
	x.pu = NO_UNIT;
	if (!f->program(f->ctx, at, x.pbuf, f->prog_size)) {
		return false;
	}
	// Small pieces: this runs deep in the carrier's task, under the image's flash layer
	for (uint32_t k = 0; k < f->prog_size; k += 64u) {
		uint8_t back[64];
		if (!f->read(f->ctx, at + k, back, sizeof back) || memcmp(back, x.pbuf + k, sizeof back) != 0) {
			return false;
		}
	}
	return true;
}

// A chunk for the external image: into pbuf, and the unit programmed once it has all its chunks. The units go in
// address order: while one isn't whole, chunks of others are left for later (busy)
static size_t data_unit(uint32_t i, uint32_t off, const uint8_t *b, uint32_t n, uint8_t *out)
{
	const uint32_t pu = off / stg()->prog_size * stg()->prog_size;
	if (x.pu != pu) {
		if (x.pu != NO_UNIT) {
			out[0] = FOTA_X_BUSY;
			return 5;
		}
		x.pu = pu;
		memset(x.pbuf, 0xFF, stg()->prog_size);
	}
	memcpy(x.pbuf + (off - pu), b, n);
	take_chunk(i);
	uint32_t k, end;
	for (page_chunks(pu / spage(), &k, &end); k < end; k++) {
		if (!have(k)) {
			return 5;
		}
	}
	if (!unit_flush()) {
		drop_chunks(pu, pu + stg()->prog_size);
		out[0] = FOTA_X_FLASH;
		return 5;
	}
	// A NAND layer loses a block's new units at a restart until the block commits: they are logged once the block,
	// or the object, ends and map has committed it, so a resumed START never counts a lost unit
	const uint32_t blk = 1u << ext()->shift, top = pu + stg()->prog_size, first = (top - 1u) / blk * blk;
	uint16_t phys;
	if ((top % blk == 0 || top >= x.base + x.len) && (ext()->map == NULL || ext()->map(first / blk, &phys))) {
		for (uint32_t u = first > x.base ? first : x.base; u < top; u += stg()->prog_size) {
			log_page_done(u / spage());
		}
	}
	return 5;
}

// The delta applier's output into the external image, in address order: gathered into whole units (an erase is the
// program that replaces the unit)
static bool out_erase(void *ctx, uint32_t off)
{
	(void)ctx;
	(void)off;
	return true;
}

static bool out_program(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	(void)ctx;
	const uint32_t u = stg()->prog_size, pu = off / u * u;
	if (x.pu != pu) {
		if (x.pu != NO_UNIT && !unit_flush()) {
			return false;
		}
		x.pu = pu;
		memset(x.pbuf, 0xFF, u);
	}
	if (off - pu + len > u) {
		return false;
	}
	memcpy(x.pbuf + (off - pu), src, len);
	return (off + len) % u != 0 || unit_flush();
}

static bool out_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	(void)ctx;
	return stg()->read(stg()->ctx, off, dst, len);
}

static fota_flash_t out_flash;

static size_t data(const uint8_t *req, size_t len, uint8_t *out)
{
	if (len < FOTA_DATA_HDR) {
		return st_only(out, FOTA_X_BAD_ARG);
	}
	const uint32_t i = get32(req + 1);
	out[0] = FOTA_X_OK;
	put32(out + 1, i);
	if (x.xs != FOTA_XS_RECEIVING || x.sig == SIG_WAIT) {
		out[0] = FOTA_X_REFUSED;
		return 5;
	}
	const uint32_t n = (uint32_t)len - FOTA_DATA_HDR;
	if (i >= x.chunks || n != (i + 1u < x.chunks ? FOTA_CHUNK : x.len - i * FOTA_CHUNK) ||
	    fota_crc32(0, req + FOTA_DATA_HDR, n) != get32(req + 5)) {
		out[0] = FOTA_X_BAD_ARG;
		return 5;
	}
	if (have(i)) {
		return 5;	// sent again: the reply got lost
	}
	const uint32_t off = x.base + i * FOTA_CHUNK;
	if (ext() != NULL) {
		return data_unit(i, off, req + FOTA_DATA_HDR, n, out);
	}
	const uint32_t pg = off / unit();
	uint8_t buf[FOTA_CHUNK];
	const uint32_t pn = round_up(n, area()->prog_size);
	memcpy(buf, req + FOTA_DATA_HDR, n);
	memset(buf + n, 0xFF, pn - n);
	if (pg - x.base / unit() >= MAX_PAGES) {
		out[0] = FOTA_X_ROOM;
		return 5;
	}
	if (!erased(pg)) {
		if (!area()->erase(area()->ctx, pg * unit())) {
			out[0] = FOTA_X_FLASH;
			return 5;
		}
		set_erased(pg, true);
	}
	uint8_t back[FOTA_CHUNK];
	if (!area()->program(area()->ctx, off, buf, pn) || !area()->read(area()->ctx, off, back, n) ||
	    memcmp(back, buf, n) != 0) {
		// A unit programmed once can't be programmed again: the page starts over
		set_erased(pg, false);
		drop_chunks(pg * unit(), (pg + 1u) * unit());
		out[0] = FOTA_X_FLASH;
		return 5;
	}
	take_chunk(i);
	log_page_done(pg);
	return 5;
}

static size_t status(const uint8_t *req, size_t len, uint8_t *out, size_t cap)
{
	if (len != 5u) {
		return st_only(out, FOTA_X_BAD_ARG);
	}
	const uint32_t from = get32(req + 1) / 8u * 8u;
	out[0] = FOTA_X_OK;
	out[1] = x.xs;
	put32(out + 2, x.have);
	put32(out + 6, x.chunks);
	put32(out + 10, from);
	size_t n = 14;
	for (uint32_t j = from / 8u; n < cap && j * 8u < x.chunks; j++) {
		out[n++] = x.bits[j];
	}
	return n;
}

// Hash x.total bytes of f from off, HASH_STEP per call: true when done (x.done == x.total)
static bool hash_step(const fota_flash_t *f, uint32_t off, bool *ok)
{
	if (x.done == 0) {
		sha256_init(&x.sh);
	}
	const uint32_t end = x.done + HASH_STEP < x.total ? x.done + HASH_STEP : x.total;
	while (x.done < end) {
		const uint32_t n = end - x.done < sizeof x.blk ? end - x.done : (uint32_t)sizeof x.blk;
		if (!f->read(f->ctx, off + x.done, x.blk, n)) {
			*ok = false;
			return true;
		}
		for (uint32_t k = x.zlo; k < x.zhi; k++) {
			if (k >= x.done && k < x.done + n) {
				x.blk[k - x.done] = 0;
			}
		}
		sha256_update(&x.sh, x.blk, n);
		x.done += n;
	}
	*ok = true;
	return x.done == x.total;
}

static bool sha_is(const uint8_t want[SHA256_LEN])
{
	uint8_t h[SHA256_LEN];
	sha256_final(&x.sh, h);
	return memcmp(h, want, SHA256_LEN) == 0;
}

static void phase(uint8_t ph, uint32_t total)
{
	x.zlo = x.zhi = 0;
	x.phase = ph;
	x.done = 0;
	x.total = total;
}

// The image at FOTA_PG_IMAGE is for this radio: magic, board, address, length, and a stage no newer than the one this
// build came with (the stage would refuse it after the restart); records its confirm flag
static bool image_ok(void)
{
	fota_app_hdr_t h;
	char board[FOTA_BOARD_LEN] = { 0 };
	strncpy(board, x.cfg->board, sizeof board - 1u);
	if (!stg()->read(stg()->ctx, img_off() + FOTA_APP_HDR_OFFSET, &h, sizeof h)) {
		return false;
	}
	x.new_flags = h.flags;
	x.new_seq = h.build_seq;
	return h.magic == FOTA_APP_MAGIC && h.version == FOTA_APP_HDR_VERSION && h.size == sizeof h &&
	       h.stage_abi <= FOTA_STAGE_ABI && memcmp(h.board, board, sizeof board) == 0 &&
	       h.app_start == x.cfg->hal->app_addr &&
	       h.app_end - h.app_start == x.new_len;
}

static uint8_t fail(uint8_t st)
{
	log_drop();
	x.xs = FOTA_XS_FAILED;
	x.fail = st;
	return st;
}

// The built image passed its own checks: a signed one is hashed once more as it was signed, stamp model as zeros
static uint8_t after_image(void)
{
	if (x.sig != SIG_OK) {
		phase(FOTA_PH_PLAN, 0);
		return FOTA_X_BUSY;
	}
	if (x.new_len != x.man.len || x.new_seq != x.man.build_seq) {
		return fail(FOTA_X_SIG);
	}
	phase(FOTA_PH_SIGNED, x.new_len);
	if (x.man.stamp != FOTA_MAN_NO_STAMP) {
		x.zlo = x.man.stamp + 16u;
		x.zhi = x.man.stamp + 32u;
	}
	return FOTA_X_BUSY;
}

// Pages the install takes: the longer of the two images
static uint32_t plan_units(void)
{
	return round_up(x.old_len > x.new_len ? x.old_len : x.new_len, unit()) / unit();
}

// An app page's worth of the staging flash, from off, reads 0xFF
static bool erase_unit(uint32_t off)
{
	for (uint32_t k = 0; k < unit(); k += spage()) {
		if (!stg()->erase(stg()->ctx, off + k)) {
			return false;
		}
	}
	return true;
}

static bool plan_begin(void)
{
	if (!fota_plan_begin(&x.w.plan, area(), app(), ext(), x.cfg->hal->app_addr, x.cfg->hal->app_max, x.old_len,
			    x.new_len, x.new_sha, (x.new_flags & FOTA_APP_CONFIRMS) ? FOTA_PLAN_CONFIRMS : 0)) {
		return false;
	}
	phase(FOTA_PH_PLAN, fota_plan_steps(&x.w.plan));
	return true;
}

// One slice of the verification; FOTA_X_BUSY while there is more
static uint8_t verify_step(void)
{
	bool ok;
	switch (x.phase) {
	case FOTA_PH_NONE:
		phase(FOTA_PH_HASH, x.len);
		return FOTA_X_BUSY;
	case FOTA_PH_HASH:
		if (!hash_step(stg(), x.base, &ok)) {
			return FOTA_X_BUSY;
		}
		if (!ok) {
			return fail(FOTA_X_FLASH);
		}
		if (!sha_is(x.sha)) {
			// Some chunk isn't what the host sent: start the transfer over
			return fail(FOTA_X_HASH);
		}
		if (x.kind == FOTA_KIND_FULL) {
			x.new_len = x.len;
			memcpy(x.new_sha, x.sha, SHA256_LEN);
			if (!image_ok()) {
				return fail(FOTA_X_IMAGE);
			}
			return after_image();
		}
		if (ext() != NULL) {
			// Whole units in pbuf, the erase being the program that replaces the unit
			out_flash = (fota_flash_t){ NULL, stg()->size, stg()->prog_size, 16u, out_read, out_erase, out_program };
			x.pu = NO_UNIT;
		}
		x.w.delta = (fota_delta_t){ .in = stg(), .in_off = x.base, .in_len = x.len, .old = app(),
					   .out = ext() != NULL ? &out_flash : area(), .out_off = img_off(),
					   .out_max = x.base - img_off(), .blk = x.blk, .blk_size = sizeof x.blk };
		if (!fota_delta_begin(&x.w.delta)) {
			return fail(FOTA_X_DELTA);
		}
		// Pointers into the old image are predicted from its base: one linked elsewhere would build a wrong image
		if (x.w.delta.hdr.old_len > 0 && x.w.delta.hdr.base != x.cfg->hal->app_addr) {
			return fail(FOTA_X_BASE);
		}
		x.new_len = x.w.delta.hdr.new_len;
		memcpy(x.new_sha, x.w.delta.hdr.new_sha, SHA256_LEN);
		phase(FOTA_PH_OLD, x.w.delta.hdr.old_len);
		return FOTA_X_BUSY;
	case FOTA_PH_OLD: {
		// The applier's raw block buffer doubles as the hash's: no block is decoded yet
		fota_delta_t *d = &x.w.delta;
		if (!hash_step(app(), 0, &ok)) {
			return FOTA_X_BUSY;
		}
		if (!ok) {
			return fail(FOTA_X_FLASH);
		}
		if (!sha_is(d->hdr.old_sha)) {
			return fail(FOTA_X_DELTA);	// made for another image than the one running
		}
		phase(FOTA_PH_APPLY, d->hdr.new_len);
		return FOTA_X_BUSY;
	}
	case FOTA_PH_APPLY: {
		const int r = fota_delta_step(&x.w.delta);
		x.done = x.w.delta.out_pos;
		if (r == 0) {
			return FOTA_X_BUSY;
		}
		if (r < 0 || (x.pu != NO_UNIT && ext() != NULL && !unit_flush())) {
			return fail(r < 0 ? FOTA_X_DELTA : FOTA_X_FLASH);
		}
		phase(FOTA_PH_NEW, x.new_len);
		return FOTA_X_BUSY;
	}
	case FOTA_PH_NEW:
		if (!hash_step(stg(), img_off(), &ok)) {
			return FOTA_X_BUSY;
		}
		if (!ok) {
			return fail(FOTA_X_FLASH);
		}
		if (!sha_is(x.new_sha)) {
			return fail(FOTA_X_DELTA);
		}
		if (!image_ok()) {
			return fail(FOTA_X_IMAGE);
		}
		return after_image();
	case FOTA_PH_SIGNED:
		if (!hash_step(stg(), img_off(), &ok)) {
			return FOTA_X_BUSY;
		}
		x.zlo = x.zhi = 0;
		if (!ok) {
			return fail(FOTA_X_FLASH);
		}
		if (!sha_is(x.man.sha)) {
			return fail(FOTA_X_SIG);
		}
		phase(FOTA_PH_PLAN, 0);
		return FOTA_X_BUSY;
	case FOTA_PH_PLAN:
		if (x.total == 0) {
			fota_app_hdr_t h;
			if (!running_hdr(&h)) {
				return fail(FOTA_X_IMAGE);	// a running app without a header can't be put back by page hashes
			}
			x.old_len = h.app_end - h.app_start;
			// Pages the install takes past the new image's end hold no leftovers that fail to read
			const uint32_t top = ext() != NULL ? old_off() : x.kind == FOTA_KIND_DELTA ? x.base : area_size();
			for (uint32_t p = round_up(x.new_len, unit()) / unit(); p < plan_units(); p++) {
				if (img_off() + (p + 1u) * unit() > top || !erase_unit(img_off() + p * unit())) {
					return fail(FOTA_X_ROOM);
				}
			}
			if (ext() != NULL && plan_units() * unit() > map_room()) {
				return fail(FOTA_X_ROOM);	// before the copy goes over the delta: the plan couldn't map it
			}
			if (ext() != NULL) {
				// The running image's copy for a rollback, over the delta (applied by now): the log's object is gone,
				// and a START of the same delta again starts over instead of verifying what overwrote it
				log_drop();
				if (x.kind == FOTA_KIND_DELTA) {
					memset(x.sha, 0, SHA256_LEN);
				}
				phase(FOTA_PH_BACKUP, plan_units() * unit());
				return FOTA_X_BUSY;
			}
			if (!plan_begin()) {
				return fail(FOTA_X_ROOM);
			}
		}
		for (uint32_t k = 0; k < PLAN_STEP; k++) {
			const int r = fota_plan_step(&x.w.plan);
			x.done = x.w.plan.i;
			if (r < 0) {
				return fail(FOTA_X_FLASH);
			}
			if (r == 1) {
				x.done = x.total;
				x.phase = FOTA_PH_DONE;
				x.xs = FOTA_XS_READY;
				return FOTA_X_OK;
			}
		}
		return FOTA_X_BUSY;
	case FOTA_PH_BACKUP: {
		// One app page per step into pbuf, programmed whole units at a time
		const fota_flash_t *f = stg();
		const uint32_t end = x.done + HASH_STEP < x.total ? x.done + HASH_STEP : x.total;
		for (; x.done < end; x.done += f->prog_size) {
			x.pu = old_off() + x.done;
			if (!app()->read(app()->ctx, x.done, x.pbuf, f->prog_size) || !unit_flush()) {
				return fail(FOTA_X_FLASH);
			}
		}
		if (x.done < x.total) {
			return FOTA_X_BUSY;
		}
		x.phase = FOTA_PH_PLAN;
		if (!plan_begin()) {
			return fail(FOTA_X_ROOM);
		}
		return FOTA_X_BUSY;
	}
	default:
		return FOTA_X_OK;
	}
}

static size_t verify(uint8_t *out)
{
	uint8_t st;
	if (x.xs == FOTA_XS_READY) {
		st = FOTA_X_OK;
	} else if (x.xs == FOTA_XS_FAILED && x.phase != FOTA_PH_NONE) {
		st = x.fail;
	} else if (x.xs == FOTA_XS_RECEIVING || x.xs == FOTA_XS_VERIFYING) {
		if (x.xs == FOTA_XS_RECEIVING && (x.have != x.chunks || x.sig == SIG_WAIT)) {
			return st_only(out, FOTA_X_REFUSED);
		}
		x.xs = FOTA_XS_VERIFYING;
		const uint32_t t0 = x.cfg->now_ms != NULL ? x.cfg->now_ms() : 0u;
		do {
			st = verify_step();
		} while (st == FOTA_X_BUSY && x.cfg->now_ms != NULL && x.cfg->now_ms() - t0 < FOTA_VERIFY_MS);
	} else {
		return st_only(out, FOTA_X_REFUSED);
	}
	out[0] = st;
	out[1] = x.phase;
	put32(out + 2, x.done);
	put32(out + 6, x.total);
	return 10;
}

static size_t install(const uint8_t *req, size_t len, uint8_t *out)
{
	if (len != 5u) {
		return st_only(out, FOTA_X_BAD_ARG);
	}
	out[1] = 0;
	// Taken before, and the restart didn't come (the gate closed after the reply): asking again restarts
	if (!x.installing && (x.xs != FOTA_XS_READY || !area_free())) {
		out[0] = FOTA_X_REFUSED;
		return 2;
	}
	if (!x.installing && x.cfg->battery_low != NULL && x.cfg->battery_low()) {
		out[0] = FOTA_X_BATTERY;
		return 2;
	}
	const uint8_t why = x.cfg->restart != NULL ? x.cfg->restart(get32(req + 1)) : 0xFFu;
	if (why != 0) {
		out[0] = FOTA_X_REFUSED;
		out[1] = why;
		return 2;
	}
	if (x.installing) {
		out[0] = FOTA_X_OK;
		return 2;
	}
	// The restart comes after this reply; the stage installs at the start after it
	fota_log_t log;
	fota_log_read(area(), &log);
	const bool back = x.cfg->link_off_at_start != NULL && x.cfg->link_off_at_start();
	if (!fota_log_append_flags(area(), &log, FOTA_ST_PENDING, 0, back ? FOTA_REC_LINK_BACK : 0u)) {
		if (x.cfg->restart_cancel != NULL) {
			x.cfg->restart_cancel();
		}
		out[0] = FOTA_X_FLASH;
		return 2;
	}
	x.xs = FOTA_XS_IDLE;
	x.installing = true;
	out[0] = FOTA_X_OK;
	return 2;
}

size_t fota_xfer_handle(const uint8_t *req, size_t len, uint8_t *out, size_t cap)
{
	if (x.cfg == NULL || x.cfg->hal == NULL) {
		return st_only(out, FOTA_X_UNAVAILABLE);
	}
	if (len < 1u) {
		return st_only(out, FOTA_X_BAD_ARG);
	}
	switch (req[0]) {
	case FOTA_OP_INFO:
		return info(out);
	case FOTA_OP_START:
		return start(req, len, out);
	case FOTA_OP_DATA:
		return data(req, len, out);
	case FOTA_OP_STATUS:
		return status(req, len, out, cap);
	case FOTA_OP_VERIFY:
		return verify(out);
	case FOTA_OP_INSTALL:
		return install(req, len, out);
	case FOTA_OP_SIGN:
		return sign(req, len, out);
	case FOTA_OP_CANCEL:
		if (area_free()) {
			log_drop();	// a dropped transfer doesn't come back after a restart
		}
		x.xs = FOTA_XS_IDLE;
		x.pu = NO_UNIT;
		return st_only(out, FOTA_X_OK);
	default:
		return st_only(out, FOTA_X_BAD_ARG);
	}
}

void fota_xfer_service(uint32_t uptime_ms)
{
	if (!x.link_checked && x.cfg != NULL && x.cfg->hal != NULL) {
		x.link_checked = true;
		fota_log_t log;
		fota_log_read(area(), &log);
		if (log.last.flags & FOTA_REC_LINK_BACK) {
			// Once: the flag is cleared before the link comes on, so a start that fails here doesn't repeat it
			if (fota_log_append_flags(area(), &log, log.last.state, log.last.value, 0) && x.cfg->link_on != NULL) {
				x.cfg->link_on();
			}
		}
	}
	if (x.confirm_done || x.cfg == NULL || x.cfg->hal == NULL || uptime_ms < FOTA_CONFIRM_MS) {
		return;
	}
	// A failed append is tried again a few times: a working image left on trial is rolled back
	fota_log_t log;
	fota_log_read(area(), &log);
	x.confirm_done = log.last.state != FOTA_ST_TRIAL || fota_log_append(area(), &log, FOTA_ST_CONFIRMED, 0) ||
			 ++x.confirm_tries >= CONFIRM_TRIES;
}

void fota_xfer_status(fota_xfer_status_t *st)
{
	fota_log_t log;
	memset(st, 0, sizeof *st);
	if (x.cfg == NULL || x.cfg->hal == NULL) {
		return;
	}
	fota_log_read(area(), &log);
	st->rec_state = log.last.state;
	st->rec_value = log.last.value;
	st->xfer_state = x.xs;
	st->kind = x.kind;
	st->phase = x.phase;
	st->fail = x.fail;
	st->len = x.len;
	st->have = x.have;
	st->chunks = x.chunks;
	st->done = x.done;
	st->total = x.total;
}

uint8_t fota_xfer_progress(uint8_t *pct, uint32_t *step, bool *installing)
{
	const uint32_t have = x.have, chunks = x.chunks;
	*pct = chunks != 0u ? (uint8_t)((uint64_t)have * 100u / chunks) : 0u;
	*step = have + x.done;
	*installing = x.installing;
	return x.xs;
}

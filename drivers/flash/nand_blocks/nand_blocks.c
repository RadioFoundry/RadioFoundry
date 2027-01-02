// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A large linear device over NAND blocks (nand_blocks.h, docs/spec/nand-blocks.md).
//
// Each logical block has at most one current copy, a physical block. A write never changes a copy: it goes into the
// open copy, a fresh block filled in page order. Pages the writes skip are moved from the old copy inside the chip
// (or left erased where the old copy has nothing), and the copy takes over (the map moves) once its last page is
// programmed. A write to another block, or to a page below the open copy's next page, closes the open copy first.
// Every programmed page carries TAG_LEN bytes in its spare area at TAG_SPARE (column page size + TAG_SPARE):
//   0  u32 sequence number (one per copy; it only grows)
//   4  u16 logical block     6  u8 page in the block     7  u8 kind (KIND_DATA)
//   8  u32 CRC-32 of the page's data bytes (all of the main area: 2048 or 4096)
//   12 u32 CRC-32 of TAG_MAGIC and bytes 0-11: a page whose spare area doesn't check isn't ours
// The last page is always programmed, last: a block whose last page carries a valid tag with a matching data CRC is a
// complete copy, and of the complete copies of a logical block the one with the highest sequence number is current.
#include <string.h>
#include "nand_blocks.h"

#define TAG_SPARE	8u		// spare bytes 0-7 stay erased (the factory bad-block mark is byte 0), as nand_sectors
#define TAG_LEN		16u
#define TAG_MAGIC	0x314C424Eu	// "NBL1"
#define KIND_DATA	0xB1u
#define NONE		NAND_BLOCKS_NONE
#define CHUNK		128u
// page_kind()'s reads: smaller, since it runs deep in a block write on the caller's stack (a TFTP write on the radio task)
#define SCAN_CHUNK	32u
#define ATTEMPTS	3u
#define FF_CRC_2K	0x3F55D17Fu		// CRC-32 of a page of 0xFF: 2048 bytes and 4096
#define FF_CRC_4K	0xF154670Au

// Physical block flags
#define F_BAD		0x01u	// bad (factory mark or retired): never touched
#define F_FOREIGN	0x02u	// holds data the layer didn't write: never touched
#define F_OURS		0x04u	// holds pages of ours (the foreign check isn't needed before erasing it)
#define F_MAPPED	0x08u	// a logical block's current copy (map[] names it)

typedef struct {
	uint32_t seq;
	uint16_t logical;
	uint8_t page;
	uint32_t dcrc;
} tag_t;

typedef enum { TAG_BLANK, TAG_VALID, TAG_INVALID } tag_state_t;

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t tag_crc(const uint8_t *b)
{
	uint8_t magic[4];
	put32(magic, TAG_MAGIC);
	return ~nand_sectors_crc(nand_sectors_crc(~0u, magic, 4), b, 12);
}

static void tag_encode(const tag_t *t, uint8_t b[TAG_LEN])
{
	put32(&b[0], t->seq);
	b[4] = (uint8_t)t->logical;
	b[5] = (uint8_t)(t->logical >> 8);
	b[6] = t->page;
	b[7] = KIND_DATA;
	put32(&b[8], t->dcrc);
	put32(&b[12], tag_crc(b));
}

static uint16_t ppb(const nand_blocks_t *nb)
{
	return nb->dev->pages_per_block;
}

static uint32_t page_size(const nand_blocks_t *nb)
{
	return nb->dev->page_size;
}

static uint16_t tag_col(const nand_blocks_t *nb)
{
	return (uint16_t)(page_size(nb) + TAG_SPARE);
}

static uint16_t usable_pages(const nand_blocks_t *nb)
{
	return (uint16_t)(nb->dev->pages_per_block - nb->dev->tail_reserved);
}

static uint32_t block_bytes(const nand_blocks_t *nb)
{
	return (uint32_t)usable_pages(nb) * page_size(nb);
}

// Where a device address is: logical block, page in it, column in the page
typedef struct {
	uint16_t l, p, col;
} place_t;

// The place of addr. Returns how many of the len bytes from there are in the same page
static uint32_t place(const nand_blocks_t *nb, uint32_t addr, uint32_t len, place_t *at)
{
	uint32_t page = addr / page_size(nb), room;
	at->col = (uint16_t)(addr % page_size(nb));
	at->l = (uint16_t)(page / usable_pages(nb));
	at->p = (uint16_t)(page % usable_pages(nb));
	room = page_size(nb) - at->col;
	return room < len ? room : len;
}

static uint32_t page_of(const nand_blocks_t *nb, uint16_t b, uint16_t p)
{
	return (uint32_t)b * ppb(nb) + p;
}

// The board's hook for long work (nand_dev_t.busy: feed the watchdog, let the other tasks run): before each chip
// operation, so a host reading or writing megabytes back to back never keeps the CPU from the idle task
static void busy(const nand_blocks_t *nb)
{
	if (nb->dev->busy != NULL) {
		nb->dev->busy(nb->dev->ctx);
	}
}

// A read of the page wasn't good: true to read it again (nand_sectors_again). A page counts as torn, foreign or bad
// only if every read says so
static bool again(nand_blocks_t *nb, uint32_t page, unsigned *n)
{
	return nand_sectors_again(nb->dev, page, n, &nb->stats.rereads);
}

static uint32_t ff_crc(const nand_blocks_t *nb)
{
	return page_size(nb) == NAND_SECTORS_PAGE_MIN ? FF_CRC_2K : FF_CRC_4K;
}

// A page never programmed (NAND_SECTORS_NO_PAGE too) is TAG_BLANK, with the data CRC of all 0xFF
static tag_state_t read_tag_once(nand_blocks_t *nb, uint32_t page, tag_t *t)
{
	uint8_t b[TAG_LEN];
	t->dcrc = ff_crc(nb);
	if (page == NAND_SECTORS_NO_PAGE) {
		return TAG_BLANK;
	}
	if (!nb->dev->read(nb->dev->ctx, page, tag_col(nb), b, sizeof(b))) {
		return TAG_INVALID;		// ECC couldn't correct it: torn or worn
	}
	bool blank = true;
	for (unsigned i = 0; i < sizeof(b) && blank; i++) {
		blank = b[i] == 0xFF;
	}
	if (blank) {
		return TAG_BLANK;
	}
	if (get32(&b[12]) != tag_crc(b) || b[7] != KIND_DATA || b[6] != page % ppb(nb)) {
		return TAG_INVALID;
	}
	t->seq = get32(&b[0]);
	t->logical = (uint16_t)(b[4] | (b[5] << 8));
	t->page = b[6];
	t->dcrc = get32(&b[8]);
	return TAG_VALID;
}

// A blank tag counts once two reads say so: a misread can return all 0xFF, and a page taken for blank is taken as
// erased
static tag_state_t read_tag(nand_blocks_t *nb, uint32_t page, tag_t *t)
{
	unsigned n = 0, blanks = 0;
	tag_state_t st;
	do {
		st = read_tag_once(nb, page, t);
		if (st == TAG_BLANK && ++blanks == 2u) {
			return TAG_BLANK;
		}
	} while (st != TAG_VALID && again(nb, page, &n));
	return st == TAG_BLANK ? TAG_INVALID : st;
}

// A page's data as the chip reads it now (NAND_SECTORS_NO_PAGE: all 0xFF): its CRC-32 in was. Then with len bytes of data
// at column col in its place (len 0: none, and crc isn't set): the CRC-32 in crc, whether every byte is 0xFF in blank, and
// the page itself in the page buffer if there is one. The buffer must hold no unwritten page then
typedef struct {
	uint32_t was, crc;
	bool blank;
} content_t;

static bool read_content_once(nand_blocks_t *nb, uint32_t page, uint16_t col, const uint8_t *data, uint32_t len,
			      content_t *o)
{
	uint8_t chunk[CHUNK];
	o->was = o->crc = ~0u;
	o->blank = true;
	for (uint32_t at = 0; at < page_size(nb); at += CHUNK) {
		uint8_t *c = nb->page_buf != NULL ? &nb->page_buf[at] : chunk;
		if (page == NAND_SECTORS_NO_PAGE) {
			memset(c, 0xFF, CHUNK);
		} else if (!nb->dev->read(nb->dev->ctx, page, (uint16_t)at, c, CHUNK)) {
			return false;
		}
		o->was = nand_sectors_crc(o->was, c, CHUNK);
		for (uint32_t i = 0; i < CHUNK; i++) {
			if (at + i - col < len) {
				c[i] = data[at + i - col];
			}
			o->blank = o->blank && c[i] == 0xFFu;
		}
		if (len != 0) {
			o->crc = nand_sectors_crc(o->crc, c, CHUNK);
		}
	}
	o->was = ~o->was;
	o->crc = ~o->crc;
	return true;
}

// The same, checked: the page's data has the CRC its tag gives (dcrc, if the tag checks: known), or two reads, each
// from the flash, gave the same data. So a page whose tag is wrong can still be written and moved, and gets a tag that
// matches. Without a known CRC, one read isn't enough: a misread can return all 0xFF, the CRC a tag that doesn't check
// is read with
static bool read_content(nand_blocks_t *nb, uint32_t page, uint32_t dcrc, bool known, uint16_t col, const uint8_t *data,
			 uint32_t len, content_t *o)
{
	unsigned n = 0, have = 0;
	uint32_t seen[2] = { 0, 0 };
	do {
		if (read_content_once(nb, page, col, data, len, o)) {
			if ((known && o->was == dcrc) || (have > 0 && o->was == seen[0]) || (have > 1 && o->was == seen[1])) {
				return true;
			}
			seen[1] = seen[0];
			seen[0] = o->was;
			have++;
		}
	} while (again(nb, page, &n));
	return false;
}

// --- Physical blocks ---

static bool is_free(const nand_blocks_t *nb, uint16_t b)
{
	return (nb->flags[b] & (F_BAD | F_FOREIGN | F_MAPPED)) == 0 &&
	       !(nb->open_l != NONE && nb->open_p == b);
}

static void retire(nand_blocks_t *nb, uint16_t b)
{
	nb->dev->mark_bad(nb->dev->ctx, b);
	nb->flags[b] = F_BAD;
	nb->stats.retired++;
}

// --- Foreign data (the rules of nand_sectors, docs/spec/nand-sectors.md 4) ---

typedef enum { PAGE_BLANK, PAGE_OURS, PAGE_UNREADABLE, PAGE_OTHER } page_kind_t;

static page_kind_t page_kind_once(nand_blocks_t *nb, uint32_t page)
{
	tag_t t;
	tag_state_t st = read_tag_once(nb, page, &t);
	if (st == TAG_VALID) {
		return PAGE_OURS;
	}
	const uint8_t *mark = nb->dev->factory_mark;
	uint32_t mark_len = mark != NULL ? nb->dev->factory_mark_len : 0u;
	uint8_t c[SCAN_CHUNK];
	uint32_t end = page_size(nb) + nb->dev->spare_size;
	for (uint32_t col = 0; col < end; col += SCAN_CHUNK) {
		uint32_t n = end - col < SCAN_CHUNK ? end - col : SCAN_CHUNK;
		if (!nb->dev->read(nb->dev->ctx, page, (uint16_t)col, c, n)) {
			return PAGE_UNREADABLE;
		}
		for (uint32_t i = 0; i < n; i++) {
			uint32_t at = col + i;
			if (c[i] != 0xFFu && !(at < mark_len && c[i] == mark[at])) {
				return PAGE_OTHER;
			}
		}
	}
	return st == TAG_INVALID ? PAGE_UNREADABLE : PAGE_BLANK;
}

static page_kind_t page_kind(nand_blocks_t *nb, uint32_t page)
{
	unsigned n = 0;
	page_kind_t k;
	do {
		k = page_kind_once(nb, page);
	} while (k != PAGE_OURS && k != PAGE_BLANK && again(nb, page, &n));
	return k;
}

// A block's first and last pages: true if either is readable, programmed and not ours
static bool foreign(nand_blocks_t *nb, uint16_t b)
{
	if (nb->dev->claimed) {
		return false;
	}
	page_kind_t k0 = page_kind(nb, page_of(nb, b, 0));
	if (k0 == PAGE_OURS) {
		return false;
	}
	if (k0 == PAGE_OTHER || page_kind(nb, page_of(nb, b, (uint16_t)(usable_pages(nb) - 1u))) == PAGE_OTHER) {
		return true;
	}
	return nb->dev->tail_reserved != 0 &&
	       page_kind(nb, page_of(nb, b, (uint16_t)(ppb(nb) - 1u))) == PAGE_OTHER;
}

static void found_foreign(nand_blocks_t *nb, uint16_t b)
{
	if (nb->stats.foreign == 0) {
		nb->stats.foreign_block = b;
	}
	nb->stats.foreign++;
	nb->flags[b] |= F_FOREIGN;
}

// The next free block after the last one taken (wear goes round the region), erased. NONE when none is left
static uint16_t take_block(nand_blocks_t *nb)
{
	uint16_t blocks = nb->dev->blocks;
	for (uint16_t i = 1; i <= blocks; i++) {
		uint16_t b = (uint16_t)((nb->rotor + i) % blocks);
		if (!is_free(nb, b)) {
			continue;
		}
		busy(nb);
		// Checked just before the erase, so a block can't be lost to a read error at the mount
		if (!(nb->flags[b] & F_OURS) && foreign(nb, b)) {
			found_foreign(nb, b);
			continue;
		}
		nand_result_t r = nb->dev->erase(nb->dev->ctx, b);
		nb->stats.erases++;
		if (r == NAND_FAILED) {
			retire(nb, b);
			continue;
		}
		if (r != NAND_OK) {
			nb->stats.errors++;
			continue;
		}
		nb->flags[b] = F_OURS;
		nb->rotor = b;
		return b;
	}
	return NONE;
}

// --- The open copy ---

// The physical page that holds logical page p of logical block l now (NAND_SECTORS_NO_PAGE: it reads 0xFF)
static uint32_t current(const nand_blocks_t *nb, uint16_t l, uint16_t p)
{
	if (nb->open_l == l && p < nb->next) {
		return page_of(nb, nb->open_p, p);
	}
	if (nb->open_l == l && p < nb->erased_to) {
		return NAND_SECTORS_NO_PAGE;		// erased in the copy, not written yet
	}
	uint16_t b = nb->map[l];
	return b == NONE ? NAND_SECTORS_NO_PAGE : page_of(nb, b, p);
}

// The open copy's block failed at page k: a fresh block takes pages 0..k-1 from it (they carry the right tags
// already), then the failed one is retired
static bool relocate(nand_blocks_t *nb, uint16_t k)
{
	uint16_t old = nb->open_p;
	for (unsigned attempt = 0; attempt < ATTEMPTS; attempt++) {
		uint16_t b = take_block(nb);
		if (b == NONE) {
			return false;
		}
		bool ok = true;
		for (uint16_t q = 0; q < k && ok; q++) {
			tag_t t;
			tag_state_t st = read_tag(nb, page_of(nb, old, q), &t);
			if (st == TAG_BLANK) {
				continue;		// left erased: reads 0xFF in both
			}
			if (st != TAG_VALID) {
				return false;		// a page of the copy is lost: the write fails, the old copy stays
			}
			busy(nb);
			nand_result_t r = nb->dev->program(nb->dev->ctx, page_of(nb, b, q), page_of(nb, old, q), NULL, 0);
			nb->stats.moves++;
			if (r == NAND_FAILED) {
				retire(nb, b);
				ok = false;
			} else if (r != NAND_OK) {
				nb->stats.errors++;
				nb->flags[b] = F_OURS;	// erased again when next taken
				ok = false;
			}
		}
		if (ok) {
			nb->open_p = b;
			retire(nb, old);
			return true;
		}
	}
	return false;
}

// Program page p of the open copy: from src's data (NAND_SECTORS_NO_PAGE: all 0xFF), then len bytes at col
static bool program(nand_blocks_t *nb, uint16_t p, uint32_t src, uint16_t col, const uint8_t *data, uint32_t len,
		    uint32_t dcrc, bool move)
{
	tag_t t = { .seq = nb->open_seq, .logical = nb->open_l, .page = (uint8_t)p, .dcrc = dcrc };
	uint8_t tb[TAG_LEN];
	tag_encode(&t, tb);
	nand_chunk_t c[2];
	unsigned n = 0;
	if (len != 0) {
		c[n++] = (nand_chunk_t){ .column = col, .len = (uint16_t)len, .data = data };
	}
	c[n++] = (nand_chunk_t){ .column = tag_col(nb), .len = TAG_LEN, .data = tb };
	for (unsigned attempt = 0; attempt < ATTEMPTS; attempt++) {
		busy(nb);
		nand_result_t r = nb->dev->program(nb->dev->ctx, page_of(nb, nb->open_p, p), src, c, n);
		if (move) {
			nb->stats.moves++;
		} else {
			nb->stats.programs++;
		}
		if (r == NAND_OK) {
			return true;
		}
		nb->stats.errors++;
		// The page may be half programmed: it is never programmed again. The pages before it go to a new block
		if (!relocate(nb, p)) {
			return false;
		}
	}
	return false;
}

// A failed copy: the old copy stays current, and earlier writes into the dropped one (which returned true) are lost,
// so the loss sticks until a sync reports it
static void drop_open(nand_blocks_t *nb)
{
	nb->lost = nb->lost || (nb->open_l != NONE && nb->next > 0);
	nb->open_l = NONE;
}

static bool is_held(const nand_blocks_t *nb, uint16_t l, uint16_t p)
{
	return nb->held && nb->open_l != NONE && nb->open_l == l && nb->held_p == p;
}

// Program the held page (left erased if all 0xFF, as put_page does), then the copy goes on from the next page
static bool flush_held(nand_blocks_t *nb)
{
	if (!nb->held || nb->open_l == NONE) {
		nb->held = false;
		return true;
	}
	nb->held = false;
	bool blank = true;
	for (uint32_t i = 0; i < page_size(nb) && blank; i++) {
		blank = nb->page_buf[i] == 0xFFu;
	}
	if (blank) {
		return true;
	}
	uint32_t dcrc = ~nand_sectors_crc(~0u, nb->page_buf, page_size(nb));
	return program(nb, nb->held_p, NAND_SECTORS_NO_PAGE, 0, nb->page_buf, page_size(nb), dcrc, false);
}

// Where page q of the open copy's old copy is, to be moved (*src, its data CRC *dcrc). False: nothing to move, the
// page stays erased: no old copy, a page it never programmed, or one that can't be read (lost either way, and left
// erased so the block can still be written; the host's checksums show it and send it again)
static bool old_page(nand_blocks_t *nb, uint16_t q, uint32_t *src, uint32_t *dcrc)
{
	uint16_t old = nb->map[nb->open_l];
	if (old == NONE) {
		return false;
	}
	*src = page_of(nb, old, q);
	tag_t t;
	tag_state_t st = read_tag(nb, *src, &t);
	if (st == TAG_BLANK) {
		return false;
	}
	*dcrc = t.dcrc;
	if (st == TAG_INVALID) {
		content_t o;
		if (!read_content(nb, *src, t.dcrc, false, 0, NULL, 0, &o)) {
			nb->stats.lost++;
			return false;
		}
		*dcrc = o.was;
	}
	return true;
}

// Move pages next..to-1 from the old copy into the open one
static bool move_to(nand_blocks_t *nb, uint16_t to)
{
	while (nb->next < to) {
		uint16_t q = nb->next;
		uint32_t src, dcrc;
		if (q >= nb->erased_to && old_page(nb, q, &src, &dcrc) && !program(nb, q, src, 0, NULL, 0, dcrc, true)) {
			return false;
		}
		nb->next = (uint16_t)(q + 1u);
	}
	return true;
}

static bool close_open(nand_blocks_t *nb)
{
	if (nb->open_l == NONE) {
		return true;
	}
	if (!flush_held(nb)) {
		return false;
	}
	uint16_t last = (uint16_t)(usable_pages(nb) - 1u);
	if (!move_to(nb, last)) {
		return false;
	}
	if (nb->next == last) {
		// The last page: moved from the old copy, or programmed erased, so the commit is always there
		uint32_t src = NAND_SECTORS_NO_PAGE, dcrc = ff_crc(nb);
		if (last < nb->erased_to || !old_page(nb, last, &src, &dcrc)) {
			src = NAND_SECTORS_NO_PAGE;
			dcrc = ff_crc(nb);
		}
		if (!program(nb, last, src, 0, NULL, 0, dcrc, true)) {
			return false;
		}
		nb->next = usable_pages(nb);
	} else {
		// The writes passed the last page leaving it erased: it is programmed erased now, with the commit
		tag_t t;
		tag_state_t st = read_tag(nb, page_of(nb, nb->open_p, last), &t);
		if (st == TAG_INVALID) {
			return false;		// no commit page: the older copy would count at the next start
		}
		if (st == TAG_BLANK && !program(nb, last, NAND_SECTORS_NO_PAGE, 0, NULL, 0, ff_crc(nb), true)) {
			return false;
		}
	}
	uint16_t old = nb->map[nb->open_l];
	if (old != NONE) {
		nb->flags[old] &= (uint8_t)~F_MAPPED;
	}
	nb->map[nb->open_l] = nb->open_p;
	nb->flags[nb->open_p] |= F_MAPPED;
	nb->open_l = NONE;
	nb->stats.commits++;
	return true;
}

// Program the held page, then make logical page (l, p) the open copy's next page to program
static bool open_at(nand_blocks_t *nb, uint16_t l, uint16_t p)
{
	if (!flush_held(nb) || ((nb->open_l != l || p < nb->next) && !close_open(nb))) {
		drop_open(nb);		// the old copy stays current; the block taken is free again
		return false;
	}
	if (nb->open_l == NONE) {
		uint16_t b = take_block(nb);
		if (b == NONE) {
			return false;
		}
		nb->open_l = l;
		nb->open_p = b;
		nb->next = 0;
		nb->erased_to = 0;
		nb->held = false;
		nb->open_seq = nb->stats.seq++;
	}
	if (!move_to(nb, p)) {
		drop_open(nb);
		return false;
	}
	return true;
}

// The page at gets len bytes from its column on, over its current content (len the page size: the whole page). A page
// that comes out all 0xFF is left erased
static bool put_page(nand_blocks_t *nb, const place_t *at, const uint8_t *data, uint32_t len)
{
	uint16_t l = at->l, p = at->p, col = at->col;
	if (is_held(nb, l, p)) {
		memcpy(&nb->page_buf[col], data, len);	// the page written last: filled in place
		return true;
	}
	if (!open_at(nb, l, p)) {
		return false;
	}
	// The page's content now (from the old copy, or erased), with the new bytes
	uint32_t src = len == page_size(nb) ? NAND_SECTORS_NO_PAGE : current(nb, l, p);
	tag_t t;
	content_t o;
	bool known = read_tag(nb, src, &t) != TAG_INVALID;
	if (!read_content(nb, src, t.dcrc, known, col, data, len, &o)) {
		nb->stats.errors++;
		return false;		// the page's old bytes can't be read: this write fails, the open copy goes on
	}
	if (nb->page_buf != NULL) {
		nb->held = true;		// until a write moves on
		nb->held_p = p;
		nb->next = (uint16_t)(p + 1u);
		return true;
	}
	bool ok = o.blank || program(nb, p, src, col, data, len, o.crc, false);
	if (!ok) {
		drop_open(nb);
		return false;
	}
	nb->next = (uint16_t)(p + 1u);
	if (p + 1u == usable_pages(nb) && !close_open(nb)) {
		drop_open(nb);	// as a failed program: its last page may be half programmed, never committed
		return false;
	}
	return true;
}

// --- The device ---

static bool in_range(const nand_blocks_t *nb, uint32_t addr, uint32_t len)
{
	uint32_t size = nand_blocks_size(nb);
	return nb->mounted && addr <= size && len <= size - addr;
}

bool nand_blocks_mount(nand_blocks_t *nb)
{
	const nand_dev_t *d = nb->dev;
	memset(&nb->stats, 0, sizeof(nb->stats));
	nb->mounted = false;
	nb->lost = false;
	nb->open_l = NONE;
	nb->held = false;
	if (d == NULL || nb->map == NULL || nb->flags == NULL || d->pages_per_block < 2 || d->pages_per_block > 255 ||
	    d->tail_reserved >= d->pages_per_block - 1u || (usable_pages(nb) & 1u) != 0 ||
	    d->spare_size < TAG_SPARE + TAG_LEN || nb->blocks == 0 || nb->blocks >= d->blocks || d->blocks >= NONE ||
	    (d->page_size != NAND_SECTORS_PAGE_MIN && d->page_size != NAND_SECTORS_PAGE_MAX) ||
	    (uint64_t)nb->blocks * usable_pages(nb) * d->page_size > 0xFFFFFFFFull) {
		nb->stats.status = NAND_BLOCKS_BAD_SETUP;
		return false;
	}
	for (uint16_t l = 0; l < nb->blocks; l++) {
		nb->map[l] = NONE;
	}
	uint32_t seq = 0;
	uint16_t last = (uint16_t)(usable_pages(nb) - 1u), newest = (uint16_t)(d->blocks - 1u);
	for (uint16_t b = 0; b < d->blocks; b++) {
		busy(nb);
		nb->flags[b] = 0;
		if (nand_sectors_block_bad(d, b, &nb->stats.rereads)) {
			nb->flags[b] = F_BAD;
			continue;
		}
		tag_t t, t0;
		tag_state_t st = read_tag(nb, page_of(nb, b, last), &t);
		tag_state_t st0 = read_tag(nb, page_of(nb, b, 0), &t0);
		if (st0 == TAG_VALID) {
			nb->flags[b] |= F_OURS;
			if (t0.seq + 1u > seq) {
				seq = t0.seq + 1u;
				newest = b;
			}
		}
		if (st == TAG_VALID) {
			nb->flags[b] |= F_OURS;
			if (t.seq + 1u > seq) {
				seq = t.seq + 1u;
				newest = b;
			}
			content_t o;
			if (t.logical >= nb->blocks || !read_content(nb, page_of(nb, b, last), t.dcrc, true, 0, NULL, 0, &o) ||
			    o.was != t.dcrc) {
				nb->stats.torn++;	// cut while its last page was programmed: the copy never took over
				continue;
			}
			uint16_t cur = nb->map[t.logical];
			tag_t ct;
			if (cur == NONE || read_tag(nb, page_of(nb, cur, last), &ct) != TAG_VALID || t.seq > ct.seq) {
				nb->map[t.logical] = b;
			}
			continue;
		}
		if (st0 != TAG_VALID && foreign(nb, b)) {
			found_foreign(nb, b);
		}
	}
	if (nb->stats.foreign != 0) {
		nb->stats.status = NAND_BLOCKS_FOREIGN;
		return false;
	}
	for (uint16_t l = 0; l < nb->blocks; l++) {
		if (nb->map[l] != NONE) {
			nb->flags[nb->map[l]] |= F_MAPPED;
		}
	}
	nb->stats.seq = seq;
	nb->rotor = newest;	// wear goes on round the region from the block taken last, not from block 0 again
	nb->mounted = true;
	nb->stats.status = NAND_BLOCKS_MOUNTED;
	return true;
}

bool nand_blocks_claim(nand_blocks_t *nb)
{
	if (nb->stats.status != NAND_BLOCKS_FOREIGN) {
		return false;
	}
	for (uint16_t b = 0; b < nb->dev->blocks; b++) {
		if ((nb->flags[b] & (F_BAD | F_FOREIGN)) != F_FOREIGN) {
			continue;
		}
		busy(nb);
		nand_result_t r = nb->dev->erase(nb->dev->ctx, b);
		if (r == NAND_FAILED) {
			retire(nb, b);		// worn: retired as any block whose erase fails
		} else if (r != NAND_OK) {
			return false;
		}
	}
	return nand_blocks_mount(nb);
}

uint32_t nand_blocks_size(const nand_blocks_t *nb)
{
	return nb->dev == NULL ? 0 : (uint32_t)nb->blocks * block_bytes(nb);
}

bool nand_blocks_read(nand_blocks_t *nb, uint32_t addr, void *buf, uint32_t len)
{
	uint8_t *out = buf;
	if (!in_range(nb, addr, len)) {
		return false;
	}
	while (len > 0) {
		place_t at;
		uint32_t n = place(nb, addr, len, &at);
		uint32_t page = current(nb, at.l, at.p);
		if (is_held(nb, at.l, at.p)) {
			memcpy(out, &nb->page_buf[at.col], n);
		} else if (page == NAND_SECTORS_NO_PAGE) {
			memset(out, 0xFF, n);
		} else {
			busy(nb);
			if (!nb->dev->read(nb->dev->ctx, page, at.col, out, n)) {
				nb->stats.errors++;
				return false;
			}
		}
		out += n;
		addr += n;
		len -= n;
	}
	return true;
}

// What a write would do to what a page holds now
typedef enum { WRITE_NONE, WRITE_SAME, WRITE_CHANGES, WRITE_REFUSED } write_t;

static write_t compare_once(nand_blocks_t *nb, uint32_t addr, const uint8_t *in, uint32_t len)
{
	uint8_t c[CHUNK], set = 0, diff = 0;
	for (uint32_t n; len > 0; addr += n, len -= n) {
		n = len < CHUNK ? len : CHUNK;
		if (!nand_blocks_read(nb, addr, c, n)) {
			return WRITE_REFUSED;
		}
		for (uint32_t i = 0; i < n; i++, in++) {
			set |= *in & (uint8_t)~c[i];
			diff |= *in ^ c[i];
		}
	}
	return set != 0 ? WRITE_REFUSED : diff != 0 ? WRITE_CHANGES : WRITE_SAME;
}

// A write that is refused or changes nothing isn't made, so two reads in a row must say so. The confirming read isn't
// counted in rereads, only one after two reads disagreed
static write_t compare(nand_blocks_t *nb, uint32_t page, uint32_t addr, const uint8_t *in, uint32_t len)
{
	unsigned n = 0;
	uint16_t reads = 0;
	write_t before, w = WRITE_NONE;
	do {
		before = w;
		w = compare_once(nb, addr, in, len);
	} while (w != WRITE_CHANGES && w != before && page != NAND_SECTORS_NO_PAGE &&
		 nand_sectors_again(nb->dev, page, &n, &reads));
	if (reads > 1u) {
		nb->stats.rereads = (uint16_t)(nb->stats.rereads + reads - 1u);
	}
	return w;
}

bool nand_blocks_write(nand_blocks_t *nb, uint32_t addr, const void *buf, uint32_t len)
{
	const uint8_t *in = buf;
	if (!in_range(nb, addr, len) || nb->lost) {
		return false;
	}
	// NOR rule over the whole range first, so a refused write writes nothing
	bool same = true;
	for (unsigned put = 0; put < 2 && !(put && same); put++) {
		for (uint32_t off = 0, n; off < len; off += n) {
			place_t at;
			n = place(nb, addr + off, len - off, &at);
			if (put) {
				if (!put_page(nb, &at, in + off, n)) {
					return false;
				}
				continue;
			}
			write_t w = compare(nb, current(nb, at.l, at.p), addr + off, in + off, n);
			if (w == WRITE_REFUSED) {
				return false;
			}
			same = same && w == WRITE_SAME;
		}
	}
	return true;
}

bool nand_blocks_replace(nand_blocks_t *nb, uint32_t addr, const void *buf)
{
	const uint8_t *in = buf;
	if (addr % NAND_BLOCKS_SECTOR != 0 || !in_range(nb, addr, NAND_BLOCKS_SECTOR) || nb->lost) {
		return false;
	}
	for (uint32_t h = 0; h < NAND_BLOCKS_SECTOR; h += page_size(nb)) {
		place_t at;
		place(nb, addr + h, page_size(nb), &at);
		if (!put_page(nb, &at, in + h, page_size(nb))) {
			return false;
		}
	}
	return true;
}

bool nand_blocks_erase(nand_blocks_t *nb, uint32_t addr)
{
	if (addr % NAND_BLOCKS_SECTOR != 0 || !in_range(nb, addr, NAND_BLOCKS_SECTOR) || nb->lost) {
		return false;
	}
	for (uint32_t h = 0; h < NAND_BLOCKS_SECTOR; h += page_size(nb)) {
		place_t at;
		place(nb, addr + h, page_size(nb), &at);
		uint16_t l = at.l, p = at.p;
		if (is_held(nb, l, p)) {
			memset(nb->page_buf, 0xFF, page_size(nb));
			continue;
		}
		// The page's tag tells whether it is erased already: a page never programmed has none, and one programmed
		// all 0xFF gives that CRC. A page whose tag doesn't check is erased
		tag_t t;
		if (read_tag(nb, current(nb, l, p), &t) != TAG_INVALID && t.dcrc == ff_crc(nb)) {
			continue;		// nothing to write
		}
		// The page goes into the copy erased: left unprogrammed, so a write into it later (the sector's new content,
		// often in pieces) programs it in this copy instead of starting another. The erased pages run on from next
		if (nb->open_l == l && p >= nb->next && (p == nb->next || p == nb->erased_to)) {
			nb->erased_to = (uint16_t)(p + 1u);
			continue;
		}
		if (!open_at(nb, l, p)) {
			return false;
		}
		nb->erased_to = (uint16_t)(p + 1u);	// open_at left next at p
	}
	return true;
}

bool nand_blocks_sync(nand_blocks_t *nb)
{
	if (!nb->mounted) {
		return false;
	}
	if (!close_open(nb)) {
		drop_open(nb);
	}
	bool ok = !nb->lost && nb->open_l == NONE;
	nb->lost = false;
	return ok;
}

void nand_blocks_get_stats(const nand_blocks_t *nb, nand_blocks_stats_t *out)
{
	*out = nb->stats;
	out->blocks_bad = out->blocks_used = out->blocks_free = 0;
	for (uint16_t b = 0; b < (nb->dev != NULL ? nb->dev->blocks : 0u); b++) {
		if (nb->flags[b] & F_BAD) {
			out->blocks_bad++;
		} else if ((nb->flags[b] & F_MAPPED) != 0) {
			out->blocks_used++;
		} else if ((nb->flags[b] & F_FOREIGN) == 0) {
			out->blocks_free++;
		}
	}
}

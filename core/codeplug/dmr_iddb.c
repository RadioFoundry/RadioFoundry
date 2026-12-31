// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DMR ID database lookup (see dmr_iddb.h). Layout from docs/spec/open-firmware-cps.md 7.5: a 12-byte header
// ("Id", format, record size + 0x4A, version, LE record count) at the start of area 1, records sorted by ID, area 1
// holding as many whole records as fit in 256 KB with the header, the rest from the start of area 2. With
// CONFIG_IDDB_COMPACT also format C (docs/spec/iddb-compact.md): pages of records found through an index, names coded
// through a dictionary.
#include <string.h>
#include "codeplug/dmr_iddb.h"
#include "codeplug/codeplug.h"
#include "board.h"
#include "storage/storage.h"

#if CONFIG_DMR

// Flash image addresses (7.5) from where the flash image sits in the data flash: the board's map
// (hal_flash_map_t.openfw_flash), as codeplug.c reads the codeplug. Without a map (a driver drops one its chip is too
// small for), codeplug.c's fallback: the board's own base from board.mk, else the STM32 family's +128 KB
#ifdef CODEPLUG_OPENFW_FLASH_BASE
#define DEFAULT_FLASH_BASE	CODEPLUG_OPENFW_FLASH_BASE
#else
#define DEFAULT_FLASH_BASE	0x020000u
#endif
#define IDDB_AREA1		(flash_base() + 0x30000u)
#define IDDB_AREA2		(flash_base() + 0xB8000u)
#define IDDB_AREA2_VP		(flash_base() + 0x8F400u)	// format 'n': in the voice prompt area
#define IDDB_AREA1_SIZE		0x40000u
#define IDDB_HEADER		12u
#define IDDB_RECORD_MAX		DMR_IDDB_RECORD_MAX

static const hal_flash_map_t *flash_map(void)
{
	return (board.flash != NULL && board.flash->size != 0) ? board.flash->map : NULL;
}

static uint32_t flash_base(void)
{
	return (flash_map() != NULL) ? flash_map()->openfw_flash : DEFAULT_FLASH_BASE;
}

typedef struct {
	bool checked;
	uint32_t serial;	// codeplug_serial() when checked: a codeplug write (CPS, TFTP) re-reads the header
	bool valid;
	char format;		// header byte 2
	bool packed;		// formats 'N' / 'n': 3-byte LE IDs, 6-bit text
	uint8_t rec;		// record size
	uint32_t count;
	uint32_t per_area1;	// records in area 1
	uint32_t area2;
#if CONFIG_IDDB_COMPACT
	bool compact;		// format C: the fields below
	uint16_t pages;		// index entries
	uint16_t dict;		// dictionary entries
	uint32_t size;		// database offsets: where it ends, the index, the dictionary's table and strings
	uint32_t index;
	uint32_t table;
	uint32_t strings;
#endif
} iddb_t;
static iddb_t db;

static bool rd(uint32_t addr, void *buf, uint32_t len)
{
	return board.flash != NULL && board.flash->size != 0 && board.flash->read(addr, buf, len);
}

// Where the database's room ends: the open-firmware area's end (what follows it, such as the native codeplug, is not
// the database's), or the chip's end on a board without a map
static uint32_t room_end(void)
{
	uint32_t end = board.flash->size;
	if (board.flash->map != NULL && board.flash->map->openfw_end < end) {
		end = board.flash->map->openfw_end;
	}
	return end;
}

// Bytes of the database that fit from area 1's start, area 2 continuing at area2 (iddb-compact.md 2: area 1 then area
// 2, up to openfw_end). A header whose records or sections run past this is no database
static uint32_t room(uint32_t area2)
{
	uint32_t end = room_end();
	if (end > area2) {
		return IDDB_AREA1_SIZE + (end - area2);
	}
	if (end <= IDDB_AREA1) {
		return 0;
	}
	return end - IDDB_AREA1 < IDDB_AREA1_SIZE ? end - IDDB_AREA1 : IDDB_AREA1_SIZE;
}

// 6-bit packed text: 4 characters in 3 bytes, most significant first, alphabet space 0-9 A-Z a-z .
static char unpack6(uint8_t c)
{
	if (c == 0) {
		return ' ';
	}
	if (c <= 10) {
		return (char)('0' + c - 1);
	}
	if (c <= 36) {
		return (char)('A' + c - 11);
	}
	if (c <= 62) {
		return (char)('a' + c - 37);
	}
	return '.';
}

#if CONFIG_IDDB_COMPACT
// --- Format C (iddb-compact.md) ---
#define C_HEADER	32u
#define C_PAGE		4096u
#define C_DICT_MAX	16512u
#define C_TEXT_MAX	48u
#define C_EMPTY		0xFFFFu

static uint32_t le(const uint8_t *b, unsigned n)
{
	uint32_t v = 0;
	while (n-- > 0u) {
		v = (v << 8) | b[n];
	}
	return v;
}

// A database offset's flash address: area 1, then area 2
static uint32_t c_addr(uint32_t off)
{
	return off < IDDB_AREA1_SIZE ? IDDB_AREA1 + off : IDDB_AREA2 + (off - IDDB_AREA1_SIZE);
}

static bool c_read(uint32_t off, uint8_t *buf, uint32_t len)
{
	while (len > 0u) {
		uint32_t n = off < IDDB_AREA1_SIZE && off + len > IDDB_AREA1_SIZE ? IDDB_AREA1_SIZE - off : len;
		if (!rd(c_addr(off), buf, n)) {
			return false;
		}
		off += n;
		buf += n;
		len -= n;
	}
	return true;
}

static bool compact_init(iddb_t *d)
{
	uint8_t h[C_HEADER];
	uint32_t space = room(IDDB_AREA2);
	if (space < C_HEADER || !rd(IDDB_AREA1, h, sizeof(h)) || h[4] != 1u) {
		return false;
	}
	uint32_t count = le(h + 8, 4), size = le(h + 12, 4), index = le(h + 16, 4), table = le(h + 24, 4);
	uint32_t strings = le(h + 28, 4), pages = le(h + 20, 2), dict = le(h + 22, 2);
	// each section's length against the room after its offset, so no sum can wrap
	if (count == 0u || count > 0x400000u || pages == 0u || dict > C_DICT_MAX || size > space || size % C_PAGE != 0u ||
		index < C_PAGE || index > size || 5u * pages > size - index || table < C_PAGE || table > size ||
		3u * dict > size - table || strings < C_PAGE || strings > size) {
		return false;
	}
	d->compact = true;
	d->count = count;
	d->size = size;
	d->index = index;
	d->pages = (uint16_t)pages;
	d->table = table;
	d->dict = (uint16_t)dict;
	d->strings = strings;
	d->valid = true;
	return true;
}

// Bytes of the database read in order through a small window: the only buffer a lookup has (the radio task's stack
// is tight)
typedef struct {
	uint32_t off;		// offset of buf[0]
	uint32_t end;		// nothing at or past this is read
	uint8_t pos, n;
	uint8_t buf[32];
} reader_t;

static void seek(reader_t *r, uint32_t off, uint32_t end)
{
	r->off = off;
	r->end = end;
	r->pos = r->n = 0;
}

static int next(reader_t *r)
{
	if (r->pos == r->n) {
		r->off += r->n;
		uint32_t n = r->end > r->off ? r->end - r->off : 0u;
		n = n < sizeof(r->buf) ? n : sizeof(r->buf);
		if (n == 0u || !c_read(r->off, r->buf, n)) {
			return -1;
		}
		r->n = (uint8_t)n;
		r->pos = 0;
	}
	return r->buf[r->pos++];
}

// A token (3.4): a dictionary code, or a literal's length and offset (its bytes are skipped)
typedef struct {
	uint32_t at;
	uint16_t code;
	uint8_t chars;
} token_t;

static bool token(reader_t *r, token_t *t)
{
	int b = next(r);
	t->code = C_EMPTY;
	t->chars = 0;
	if (b < 0 || b > 0xF0) {
		return false;
	}
	if (b < 0x80) {
		t->code = (uint16_t)b;
	} else if (b < 0xC0) {
		int c = next(r);
		if (c < 0) {
			return false;
		}
		t->code = (uint16_t)(128u + (((unsigned)b - 0x80u) << 8) + (unsigned)c);
	} else if (b > 0xC0) {
		t->chars = (uint8_t)(b - 0xC0);
		t->at = r->off + r->pos;
		for (unsigned n = (6u * t->chars + 7u) / 8u; n > 0u; n--) {
			if (next(r) < 0) {
				return false;
			}
		}
	}
	return true;
}

// chars 6-bit characters from the reader onto out (n so far, cut at len - 1), a space before them unless first
static bool unpack(reader_t *r, unsigned chars, char *out, size_t len, size_t *n)
{
	uint32_t acc = 0;
	unsigned bits = 0;
	if (*n > 0u && *n + 1u < len) {
		out[(*n)++] = ' ';
	}
	for (unsigned j = 0; j < chars; j++) {
		while (bits < 6u) {
			int b = next(r);
			if (b < 0) {
				return false;
			}
			acc = ((acc << 8) | (uint32_t)b) & 0xFFFFu;
			bits += 8u;
		}
		bits -= 6u;
		if (*n + 1u < len) {
			out[(*n)++] = unpack6((uint8_t)((acc >> bits) & 0x3Fu));
		}
	}
	return true;
}

static bool compact_text(reader_t *r, const token_t *t, char *out, size_t len)
{
	size_t n = 0;
	for (unsigned k = 0; k < 3u; k++) {
		unsigned chars = t[k].chars;
		if (chars != 0u) {
			seek(r, t[k].at, db.size);
		} else if (t[k].code != C_EMPTY) {
			uint8_t e[3];
			if (t[k].code >= db.dict || !c_read(db.table + 3u * t[k].code, e, sizeof(e))) {
				return false;
			}
			seek(r, db.strings + le(e, 3), db.size);
			int c = next(r);
			if (c <= 0 || c > (int)C_TEXT_MAX) {
				return false;
			}
			chars = (unsigned)c;
		}
		if (chars != 0u && !unpack(r, chars, out, len, &n)) {
			return false;
		}
	}
	while (n > 0u && out[n - 1u] == ' ') {
		n--;
	}
	out[n] = '\0';
	return true;
}

static bool __attribute__((noinline)) compact_lookup(uint32_t id, char *out, size_t len)	// noinline: as rec_lookup
{
	reader_t r;
	uint8_t e[5];
	uint32_t lo = 0, hi = db.pages;

	// the last page whose first ID is at most id
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2u;
		if (!c_read(db.index + 5u * mid, e, sizeof(e))) {
			return false;
		}
		if (le(e, 3) <= id) {
			lo = mid + 1u;
		} else {
			hi = mid;
		}
	}
	if (lo == 0u || !c_read(db.index + 5u * (lo - 1u), e, sizeof(e))) {
		return false;
	}
	uint32_t at = le(e + 3, 2) * C_PAGE;
	if (at < C_PAGE || at + C_PAGE > db.size) {
		return false;
	}
	seek(&r, at, at + C_PAGE);
	int c0 = next(&r), c1 = next(&r);
	if (c0 < 0 || c1 < 0) {
		return false;
	}
	uint32_t count = (uint32_t)c0 | ((uint32_t)c1 << 8), rid = 0;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t v = 0;
		int b;
		unsigned shift = 0;
		do {
			b = next(&r);
			if (b < 0 || shift > 21u) {
				return false;
			}
			v |= (uint32_t)(b & 0x7F) << shift;
			shift += 7u;
		} while (b & 0x80);
		rid = i == 0u ? v : rid + v;
		token_t t[3];
		for (unsigned k = 0; k < 3u; k++) {
			if (!token(&r, &t[k])) {
				return false;
			}
		}
		if (rid == id) {
			return compact_text(&r, t, out, len);
		}
		if (rid > id) {
			return false;
		}
	}
	return false;
}
#endif

static bool iddb_fill(iddb_t *d)
{
	uint8_t h[IDDB_HEADER];

	d->checked = true;
	d->serial = codeplug_serial();
	// not even the header fits: nothing past the area is read (format C's is longer: compact_init checks its own)
	if (board.flash == NULL || board.flash->size == 0 || room(IDDB_AREA2) < IDDB_HEADER ||
	    !rd(IDDB_AREA1, h, sizeof(h)) || h[0] != 'I' || h[1] != 'd') {
		return false;
	}
	d->format = (char)h[2];
#if CONFIG_IDDB_COMPACT
	if (h[2] == 'C' && h[3] == 0u) {
		return compact_init(d);
	}
#endif
	if (h[3] < 0x4Au) {	// format C to a build without it: no database (iddb-compact.md 3.1)
		return false;
	}
	d->packed = h[2] == 'N' || h[2] == 'n';
	d->rec = (uint8_t)(h[3] - 0x4Au);
	d->count = (uint32_t)h[8] | ((uint32_t)h[9] << 8) | ((uint32_t)h[10] << 16) | ((uint32_t)h[11] << 24);
	uint8_t id_len = d->packed ? 3u : 4u;
	if (d->rec <= id_len || d->rec > IDDB_RECORD_MAX || d->count == 0 || d->count > 0x400000u) {
		d->count = 0;
		return false;
	}
	d->per_area1 = (IDDB_AREA1_SIZE - IDDB_HEADER) / d->rec;
	d->area2 = h[2] == 'n' ? IDDB_AREA2_VP : IDDB_AREA2;
	// the records within the room: count and rec are bounded above, so neither product wraps
	uint32_t space = room(d->area2);
	bool fits = d->count <= d->per_area1 ? IDDB_HEADER + d->count * d->rec <= space :
		    space > IDDB_AREA1_SIZE && (d->count - d->per_area1) * d->rec <= space - IDDB_AREA1_SIZE;
	if (!fits) {
		d->count = 0;
		return false;
	}
	d->valid = true;
	return true;
}

// The radio task, the UI, the debug link and TFTP all read the database with no lock, so a lookup on the radio task
// never waits for a storage job. A re-read works out the new state aside and copies it in under the quick lock (RAM
// only), db_gen odd meanwhile; a reader reads again when db_gen moved under it
static volatile uint32_t db_gen;
#define DB_BARRIER()	__asm__ volatile ("" ::: "memory")

static bool iddb_init(void)
{
	for (;;) {
		// another task's state put in while this one read the flash may be newer (an upload's erase): read again
		uint32_t g = db_gen;
		iddb_t d;
		memset(&d, 0, sizeof d);
		DB_BARRIER();
		bool ok = iddb_fill(&d);
		storage_quick_lock();
		bool fresh = g == db_gen;
		if (fresh) {
			db_gen++;
			DB_BARRIER();
			db = d;
			DB_BARRIER();
			db_gen++;
		}
		storage_quick_unlock();
		if (fresh) {
			return ok;
		}
	}
}

// Re-reads the header after a codeplug write, then waits out a copy in progress (the quick lock: a preempted writer
// is never spun against); the generation a reader checks again after reading db
static uint32_t db_begin(void)
{
	if (!db.checked || db.serial != codeplug_serial()) {
		iddb_init();
	}
	uint32_t g = db_gen;
	if (g & 1u) {
		storage_quick_lock();
		g = db_gen;
		storage_quick_unlock();
	}
	DB_BARRIER();
	return g;
}

static bool db_same(uint32_t g)
{
	DB_BARRIER();
	return g == db_gen;
}

uint32_t dmr_iddb_count(void)
{
	uint32_t g, n;
	do {
		g = db_begin();
		n = db.valid ? db.count : 0;
	} while (!db_same(g));
	return n;
}

static volatile uint32_t inits;	// dmr_iddb_init calls: an upload re-reads the database without a codeplug write

bool dmr_iddb_init(void)
{
	bool ok = iddb_init();
	inits++;	// after the new state is in: a reader that sees the new serial reads the new database
	return ok;
}

uint32_t dmr_iddb_serial(void)
{
	return codeplug_serial() + inits;
}


char dmr_iddb_format(void)
{
	uint32_t g;
	char f;
	do {
		g = db_begin();
		f = db.valid && db.count != 0u ? db.format : '\0';
	} while (!db_same(g));
	return f;
}

static uint32_t rec_addr(uint32_t i)
{
	return i < db.per_area1 ? IDDB_AREA1 + IDDB_HEADER + i * db.rec : db.area2 + (i - db.per_area1) * db.rec;
}

// The ID of a record: 3 bytes LE binary, or 8 BCD digits (stored as a LE word, like the other LE fields of the
// database; the interop spec doesn't say). 0 if malformed
static uint32_t rec_id(const uint8_t *r, bool packed)
{
	if (packed) {
		return (uint32_t)r[0] | ((uint32_t)r[1] << 8) | ((uint32_t)r[2] << 16);
	}
	uint32_t w = (uint32_t)r[0] | ((uint32_t)r[1] << 8) | ((uint32_t)r[2] << 16) | ((uint32_t)r[3] << 24);
	uint32_t v = 0;
	for (int i = 7; i >= 0; i--) {
		uint32_t d = (w >> (4 * i)) & 0xFu;
		if (d > 9u) {
			return 0;
		}
		v = v * 10u + d;
	}
	return v;
}

static void rec_text(const uint8_t *r, unsigned rec, bool packed, char *out, size_t len)
{
	size_t n = 0;

	if (packed) {
		const uint8_t *t = r + 3;
		unsigned chars = (rec - 3u) * 4u / 3u;
		for (unsigned j = 0; j < chars && n + 1 < len; j++) {
			unsigned bit = 6u * j;
			uint16_t w = (uint16_t)((t[bit / 8u] << 8) | (bit / 8u + 1u < rec - 3u ? t[bit / 8u + 1u] : 0u));
			out[n++] = unpack6((uint8_t)((w >> (10u - bit % 8u)) & 0x3Fu));
		}
	} else {
		for (unsigned i = 4; i < rec && n + 1 < len; i++) {
			uint8_t c = r[i];
			if (c == 0 || c == 0xFF) {
				break;
			}
			out[n++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
		}
	}
	while (n > 0 && out[n - 1] == ' ') {
		n--;
	}
	out[n] = '\0';
}

// noinline: its record and a re-read's copy of db (iddb_init) are never on the stack at once. What sizes a read is
// taken once and checked: a re-read on another task may replace db meanwhile (that answer is then read again)
static bool __attribute__((noinline)) rec_lookup(uint32_t id, char *out, size_t len)
{
	uint8_t r[IDDB_RECORD_MAX];
	uint32_t lo = 0, hi = db.count;
	uint8_t rec = db.rec;
	bool packed = db.packed;

	if (rec < 4u || rec > IDDB_RECORD_MAX) {
		return false;
	}
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2u;
		if (!rd(rec_addr(mid), r, rec)) {
			return false;
		}
		uint32_t rid = rec_id(r, packed);
		if (rid == id) {
			rec_text(r, rec, packed, out, len);
			return true;
		}
		if (rid < id) {
			lo = mid + 1u;
		} else {
			hi = mid;
		}
	}
	return false;
}

static bool db_lookup(uint32_t id, char *out, size_t len)
{
	if (!db.valid || db.count == 0u) {
		return false;
	}
#if CONFIG_IDDB_COMPACT
	if (db.compact) {
		return compact_lookup(id, out, len);
	}
#endif
	return rec_lookup(id, out, len);
}

bool dmr_iddb_lookup(uint32_t id, char *out, size_t len)
{
	uint32_t g;
	bool found;
	if (len == 0 || id == 0) {
		return false;
	}
	do {
		g = db_begin();
		found = db_lookup(id, out, len);
	} while (!db_same(g));
	return found;
}

#endif

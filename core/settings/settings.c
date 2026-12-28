// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The settings store (settings.h, docs/spec/settings-store.md 2). The settings area is a ring of sectors, each split
// into SLOT_SIZE slots:
//   0   u32 magic "OSET"     4  u32 sequence number     8  u16 layout     10  u16 payload length n
//   12  n bytes payload      12+n  u32 CRC-32 of bytes 0 .. 11+n
//   SLOT_SIZE-4  u32 commit word: programmed to 0 last; an erased (0xFFFFFFFF) commit word means "not finished"
// The layout field holds the page in bits 12-15: settings_t is stored as SETTINGS_PAGES records of up to
// SETTINGS_PAGE_BYTES. A save writes every page, the last pages first and page 0 last, each with the next sequence
// number. The set in force is the newest valid page 0 record and, for each other page, the newest valid record of that
// page older than it (the one its save wrote just before). A save goes to the next free slot after the newest record;
// when its sector is full, the next sector of the ring is erased and used (it only holds older records).
#include <stddef.h>
#include <string.h>
#include "config.h"
#include "settings/settings.h"
#include "storage/storage.h"

#define SLOT_SIZE	STORAGE_SLOT_SIZE	// the record format is storage.h's (the foreign region guard knows it)
#define SLOTS		(STORAGE_SECTOR / SLOT_SIZE)
#define HDR		STORAGE_SLOT_HDR
#define COMMIT		STORAGE_SLOT_COMMIT
#define PAYLOAD_MAX	STORAGE_SLOT_PAYLOAD_MAX
#define MAGIC		STORAGE_SLOT_MAGIC
#define RETRIES		4		// slots tried when a write doesn't read back

_Static_assert(SETTINGS_PAGE_BYTES == PAYLOAD_MAX, "a page is a slot's payload");
_Static_assert(SETTINGS_PAGES <= SETTINGS_PAGES_MAX, "settings_t outgrew its pages");
_Static_assert(sizeof(settings_t) % 4 == 0, "settings_t has tail padding");
_Static_assert(offsetof(settings_t, dual_b) == SETTINGS_PAGE_BYTES, "page 1 starts at its first field");
_Static_assert(offsetof(settings_t, ref_trim_ppb) % 2 == 0, "ref_trim_ppb is aligned");
#define NXDN_SEED_OFFSET	412u
#define NXDN_SEED_BYTES		8u
#define NXDN_SEED_PAGE		(NXDN_SEED_OFFSET / SETTINGS_PAGE_BYTES)
#define NXDN_SEED_IN_PAGE	(NXDN_SEED_OFFSET % SETTINGS_PAGE_BYTES)
#define NXDN_SEED_PAGE_LEN	(NXDN_SEED_IN_PAGE + NXDN_SEED_BYTES)
#if CONFIG_NXDN_AES
_Static_assert(offsetof(settings_t, nxdn_aes_seed_hi) == NXDN_SEED_OFFSET, "NXDN reservation moved");
_Static_assert(sizeof(settings_t) == NXDN_SEED_OFFSET + NXDN_SEED_BYTES, "settings_t changed size");
#else
_Static_assert(sizeof(settings_t) == NXDN_SEED_OFFSET, "settings_t changed size");
#endif

static settings_t live;			// under the quick lock
// Changes are found by a CRC-32 of each page: a change within 32 consecutive bits always shows, a wider one is
// missed once in 2^32
static uint32_t saved_crc[SETTINGS_PAGES];	// of what the newest records hold (or the defaults)
static uint32_t begin_crc[SETTINGS_PAGES];	// of live at settings_begin
static uint8_t saved_power_levels;		// what the newest record held (for settings_power_levels_loaded)
static bool unstored;			// a claimed area: nothing stored yet, so dirty whatever the CRCs say
static bool have_flash;
static bool dirty;
static uint32_t changed_ms;
static settings_stats_t stats;
static bool inited;			// live holds the defaults or a loaded record
static uint16_t sectors;		// ring length
#if CONFIG_RADIO_DETOUR
static bool held;			// settings_hold: nothing is saved until settings_release
static settings_t held_live;		// live as the hold began, which equals what is stored: what a discarding release restores
#else
#define held	false
#endif

void settings_defaults(settings_t *s)
{
	memset(s, 0, sizeof(*s));
	s->squelch = SETTINGS_UNSET8;
	s->vfo_power = SETTINGS_UNSET8;
	s->vfo_ts = 1;
	s->vfo_cc = 1;
	s->brightness = 100;
	s->backlight_s = SETTINGS_UNSET8;
	s->beeps = 1;
	s->hotspot_allowed = 1;
	s->master_power = SETTINGS_UNSET8;
	s->rs_reply_s = SETTINGS_UNSET8;
	s->mic_gain = 5;
	s->ui_flags = SETTINGS_UI_HINTS | SETTINGS_UI_MESSAGE_TONE | SETTINGS_UI_ALIAS | SETTINGS_UI_PTT_LOCKED;
	s->low_batt_pct = 15;
	s->roam_beacon_s = 60;		// ROAM_BEACON_DEFAULT_S
	s->roam_beacon_len_s = 4;	// ROAM_BEACON_LEN_DEFAULT
	s->roam_survey = 1;		// ROAM_SURVEY_SYNC
	s->gps = 1;			// powered only on radios where a module was heard (board_t.gps)
	s->vfo2_power = SETTINGS_UNSET8;
	s->vfo2_cc = 1;
	s->vfo2_ts = 1;
	s->satellite_index = SETTINGS_UNSET8;
	s->power_levels = board.power_count;
}

// Power levels stored against another level count (an older record, or a board whose levels changed) may name a
// higher power now than the one chosen: back to the defaults, which the radio shows, instead of a guess
static void power_levels_check(settings_t *s)
{
	if (s->power_levels == board.power_count) {
		return;
	}
	s->vfo_power = SETTINGS_UNSET8;
	s->vfo2_power = SETTINGS_UNSET8;
	s->master_power = SETTINGS_UNSET8;
	s->aprs_power = 0u;	// the radio's current level
	s->power_levels = board.power_count;
}

// Page k of a settings_t: its offset and length
static uint16_t page_len(unsigned k)
{
	size_t off = k * SETTINGS_PAGE_BYTES;
	size_t n = sizeof(settings_t) - off;
	return (uint16_t)(n < SETTINGS_PAGE_BYTES ? n : SETTINGS_PAGE_BYTES);
}

static void page_crcs(const settings_t *s, uint32_t crc[SETTINGS_PAGES])
{
	for (unsigned k = 0; k < SETTINGS_PAGES; k++) {
		crc[k] = storage_crc32(0, (const uint8_t *)s + k * SETTINGS_PAGE_BYTES, page_len(k));
	}
}

static bool same_crcs(const uint32_t a[SETTINGS_PAGES], const uint32_t b[SETTINGS_PAGES])
{
	return memcmp(a, b, SETTINGS_PAGES * sizeof(a[0])) == 0;
}

// What `s` holds is what is stored
static void mark_saved(const settings_t *s)
{
	page_crcs(s, saved_crc);
	saved_power_levels = s->power_levels;
	unstored = false;
}

// Whether live differs from what the newest records hold; crc gets live's page CRCs
static bool live_unsaved(uint32_t crc[SETTINGS_PAGES])
{
	page_crcs(&live, crc);
	return unstored || !same_crcs(crc, saved_crc);
}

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

static uint32_t slot_addr(uint16_t sector, uint16_t slot)
{
	return storage_map()->settings_addr + (uint32_t)sector * STORAGE_SECTOR + (uint32_t)slot * SLOT_SIZE;
}

typedef enum { SLOT_FREE, SLOT_VALID, SLOT_BAD } slot_state_t;

// Read a slot; for a valid one, its sequence number and payload (r holds the whole slot)
static slot_state_t read_slot(uint16_t sector, uint16_t slot, uint8_t *r)
{
	if (!board.flash->read(slot_addr(sector, slot), r, SLOT_SIZE)) {
		return SLOT_BAD;
	}
	switch (storage_slot_check(r)) {
	case STORAGE_SLOT_FREE:
		return SLOT_FREE;
	case STORAGE_SLOT_VALID:
		return SLOT_VALID;
	default:
		return SLOT_BAD;
	}
}

static bool have_newest;		// stats.sector / stats.slot point at the newest valid record (or a slot past it that failed)
// Sectors no save may erase, a bit each: those holding a page of the set in force (valid_mask), and those this save
// wrote a page to so far (save_mask)
static uint32_t valid_mask, save_mask;
#define SECTORS_MAX	32u
#if !CONFIG_NXDN_AES
// Slot holding the reservation in the committed set, plus one. Its sector is protected by valid_mask.
_Static_assert(SECTORS_MAX * SLOTS <= UINT16_MAX, "settings slot index outgrew uint16_t");
static uint16_t nxdn_seed_slot;
#endif
static uint32_t next_seq;		// the next record's sequence number: past every record in the ring
// The slot buffer, used only under the storage lock (kept off the small housekeeping and start-up task stacks). One is
// enough: next_slot's scan is over before put_record reads its record back, and settings_init calls neither. The
// record put_record builds has its own
static uint8_t slot_buf[SLOT_SIZE];

static uint16_t rec_page(const uint8_t *r) { return (uint16_t)((r[8] | (r[9] << 8)) >> SETTINGS_PAGE_SHIFT); }
static uint16_t rec_layout(const uint8_t *r) { return (uint16_t)((r[8] | (r[9] << 8)) & 0x0FFFu); }

settings_load_t settings_init(void)
{
	const hal_flash_map_t *m = storage_map();
	uint8_t *r = slot_buf;

	memset(&stats, 0, sizeof(stats));
	settings_defaults(&live);
	inited = true;
	have_newest = false;
	valid_mask = 0;
#if !CONFIG_NXDN_AES
	nxdn_seed_slot = 0;
#endif
	have_flash = storage_ready() && m != NULL && m->settings_size >= 2u * STORAGE_SECTOR;
	if (!have_flash) {
		mark_saved(&live);
		stats.load = storage_region() == STORAGE_REGION_FOREIGN ? SETTINGS_FOREIGN : SETTINGS_RAM;
		return (settings_load_t)stats.load;
	}
	sectors = (uint16_t)(m->settings_size / STORAGE_SECTOR);
	if (sectors > SECTORS_MAX) {
		sectors = SECTORS_MAX;	// the masks' width; a larger area leaves the rest unused
	}
	// First pass: the newest record of any page (where the next save follows) and the newest page 0 (the set)
	bool have0 = false;
	uint32_t seq0 = 0, seq_any = 0;
	uint16_t sec0 = 0, sl0 = 0;
	storage_lock();
	for (uint16_t sec = 0; sec < sectors; sec++) {
		for (uint16_t sl = 0; sl < SLOTS; sl++) {
			slot_state_t st = read_slot(sec, sl, r);
			if (st == SLOT_BAD) {
				stats.skipped++;
				continue;
			}
			if (st != SLOT_VALID) {
				continue;
			}
			uint32_t q = get32(&r[4]);
			if (!have_newest || (int32_t)(q - seq_any) > 0) {
				have_newest = true;
				seq_any = q;
				stats.sector = sec;
				stats.slot = sl;
			}
			if (rec_page(r) == 0 && (!have0 || (int32_t)(q - seq0) > 0)) {
				have0 = true;
				seq0 = q;
				sec0 = sec;
				sl0 = sl;
			}
		}
	}
	stats.load = SETTINGS_DEFAULTS;
	stats.seq = seq0;
	next_seq = seq_any + 1u;
	if (have0) {
		valid_mask = 1u << sec0;
	}
	if (have0 && read_slot(sec0, sl0, r) == SLOT_VALID && rec_layout(r) == SETTINGS_LAYOUT) {
		uint16_t n = (uint16_t)(r[10] | (r[11] << 8));
		memcpy(&live, &r[HDR], n < page_len(0) ? n : page_len(0));
		bool whole = n == page_len(0);
		// Second pass: each other page, the newest of it older than page 0 (an older firmware's save wrote
		// page 0 alone: the page from before it, else the defaults)
		for (unsigned k = 1; k < SETTINGS_PAGES; k++) {
			bool found = false;
			uint32_t qk = 0;
			uint16_t sk = 0, lk = 0;
			for (uint16_t sec = 0; sec < sectors; sec++) {
				for (uint16_t sl = 0; sl < SLOTS; sl++) {
					if (read_slot(sec, sl, r) != SLOT_VALID || rec_page(r) != k ||
					    rec_layout(r) != SETTINGS_LAYOUT) {
						continue;
					}
					uint32_t q = get32(&r[4]);
					if ((int32_t)(seq0 - q) > 0 && (!found || (int32_t)(q - qk) > 0)) {
						found = true;
						qk = q;
						sk = sec;
						lk = sl;
					}
				}
			}
			if (found && read_slot(sk, lk, r) == SLOT_VALID) {
				uint16_t nk = (uint16_t)(r[10] | (r[11] << 8));
				memcpy((uint8_t *)&live + k * SETTINGS_PAGE_BYTES, &r[HDR], nk < page_len(k) ? nk : page_len(k));
#if !CONFIG_NXDN_AES
				if (k == NXDN_SEED_PAGE && nk >= NXDN_SEED_PAGE_LEN) {
					nxdn_seed_slot = (uint16_t)(sk * SLOTS + lk + 1u);
					nk = (uint16_t)page_len(k);
				}
#endif
				whole = whole && nk == page_len(k) && qk == seq0 - k;
				valid_mask |= 1u << sk;	// part of the set in force: saves must not erase it either
			} else {
				whole = false;
			}
		}
		stats.load = whole ? SETTINGS_LOADED : SETTINGS_UPGRADED;
	}
	uint8_t levels = live.power_levels;	// as loaded (settings_power_levels_loaded reads it from saved_power_levels)
	power_levels_check(&live);	// the defaults hold the board's count: nothing to do
	storage_unlock();
	uint8_t cur_levels = live.power_levels;
	// The board's count goes into the next save: until then each start would read the record as of the old count
	live.power_levels = levels;
	mark_saved(&live);
	live.power_levels = cur_levels;
	dirty = levels != cur_levels;
	return (settings_load_t)stats.load;
}

uint8_t settings_power_levels_loaded(void)
{
	storage_quick_lock();
	uint8_t n = saved_power_levels;	// the stored record's until a save writes the board's
	storage_quick_unlock();
	return n;
}

void settings_power_levels_keep_loaded(void)
{
	uint32_t crc[SETTINGS_PAGES];
	storage_quick_lock();
	live.power_levels = saved_power_levels;	// saves keep the old count, so the next start migrates again
	dirty = live_unsaved(crc);
	storage_quick_unlock();
}

// Before settings_init: the defaults
static void ensure(void)
{
	if (!inited) {
		settings_defaults(&live);
		mark_saved(&live);
		inited = true;
	}
}

void settings_read(settings_t *out)
{
	storage_quick_lock();
	ensure();
	*out = live;
	storage_quick_unlock();
}

// noinline: LTO would copy it into its callers, which costs flash
uint32_t __attribute__((noinline)) settings_read_field(size_t offset, size_t size)
{
	uint32_t v = 0;
	if ((size != 1 && size != 2 && size != 4) || offset > sizeof(live) || size > sizeof(live) - offset) {
		return 0;
	}
	storage_quick_lock();
	ensure();
	const uint8_t *p = (const uint8_t *)&live + offset;
	if (size == 1) {
		v = *p;
	} else if (size == 2) {
		uint16_t h;
		memcpy(&h, p, sizeof h);
		v = h;
	} else {
		memcpy(&v, p, sizeof v);
	}
	storage_quick_unlock();
	return v;
}

// A field is stored when live holds `value` there and the page of live that holds it has the CRC of what the newest
// records hold: a change to any other field of that page keeps it unstored until the save
bool settings_u32_is_saved(size_t offset, uint32_t value)
{
	if (offset > sizeof(live) - sizeof(value)) {
		return false;
	}
	unsigned k = (unsigned)(offset / SETTINGS_PAGE_BYTES);
	if ((offset + sizeof(value) - 1u) / SETTINGS_PAGE_BYTES != k) {
		return false;	// across two pages: no one record holds it
	}
	storage_quick_lock();
	ensure();
	bool match = have_flash && !unstored &&
		memcmp((const uint8_t *)&live + offset, &value, sizeof(value)) == 0 &&
		storage_crc32(0, (const uint8_t *)&live + k * SETTINGS_PAGE_BYTES, page_len(k)) == saved_crc[k];
	storage_quick_unlock();
	return match;
}

#if CONFIG_NXDN_AES
bool settings_nxdn_aes_seed_is_saved(uint64_t seed)
{
	uint32_t hi = (uint32_t)(seed >> 32), lo = (uint32_t)seed;

	storage_quick_lock();
	ensure();
	bool match = have_flash && !unstored && live.nxdn_aes_seed_hi == hi && live.nxdn_aes_seed_lo == lo &&
		storage_crc32(0, (const uint8_t *)&live + NXDN_SEED_PAGE * SETTINGS_PAGE_BYTES,
			      page_len(NXDN_SEED_PAGE)) == saved_crc[NXDN_SEED_PAGE];
	storage_quick_unlock();
	return match;
}
#endif

settings_t *settings_begin(void)
{
	storage_quick_lock();
	ensure();
	page_crcs(&live, begin_crc);
	return &live;
}

void settings_end(uint32_t now_ms)
{
	uint32_t crc[SETTINGS_PAGES];
	bool unsaved = live_unsaved(crc);	// false when changed back to what is stored
	if (!same_crcs(crc, begin_crc)) {
		changed_ms = now_ms;	// the save waits until changes rest
	}
	// Last: settings_poll reads both without the lock, and must not see the new dirty with the old time
	dirty = unsaved;
	storage_quick_unlock();
}

// Where the next record goes: the first free slot after the newest one in its sector, else slot 0 of the next sector
// that holds no page of the set in force or of this save (erased first). False when every sector does
static bool next_slot(uint16_t *sector, uint16_t *slot, bool *erase)
{
	uint8_t *r = slot_buf;
	uint16_t sec = have_newest ? stats.sector : 0;
	uint16_t sl = have_newest ? (uint16_t)(stats.slot + 1u) : 0;

	for (; sl < SLOTS; sl++) {
		if (read_slot(sec, sl, r) == SLOT_FREE) {
			*sector = sec;
			*slot = sl;
			*erase = false;
			return true;
		}
	}
	*slot = 0;
	*erase = true;
	for (uint16_t i = 0; i < sectors; i++) {
		*sector = have_newest ? (uint16_t)((sec + 1u + i) % sectors) : i;
		if (((valid_mask | save_mask) & (1u << *sector)) == 0) {
			return true;
		}
	}
	return false;
}

// One record (page `page`, n bytes of payload) to the next free slot, retried past slots that don't read back
static bool put_record(uint16_t page, const uint8_t *payload, uint16_t n)
{
	static uint8_t r[SLOT_SIZE];
	uint32_t seq = next_seq;
	uint16_t layout = (uint16_t)(SETTINGS_LAYOUT | (page << SETTINGS_PAGE_SHIFT));

	memset(r, 0xFF, sizeof(r));
	put32(&r[0], MAGIC);
	put32(&r[4], seq);
	r[8] = (uint8_t)layout;
	r[9] = (uint8_t)(layout >> 8);
	memcpy(&r[HDR], payload, n);
#if !CONFIG_NXDN_AES
	if (page == NXDN_SEED_PAGE && nxdn_seed_slot) {
		uint16_t old = nxdn_seed_slot - 1u;
		if (read_slot(old / SLOTS, old % SLOTS, slot_buf) != SLOT_VALID ||
		    rec_page(slot_buf) != page || rec_layout(slot_buf) != SETTINGS_LAYOUT ||
		    (uint16_t)(slot_buf[10] | (slot_buf[11] << 8)) < NXDN_SEED_PAGE_LEN)
			return false;
		memcpy(&r[HDR + NXDN_SEED_IN_PAGE], &slot_buf[HDR + NXDN_SEED_IN_PAGE], NXDN_SEED_BYTES);
		n = NXDN_SEED_PAGE_LEN;
	}
#endif
	r[10] = (uint8_t)n;
	r[11] = (uint8_t)(n >> 8);
	put32(&r[HDR + n], storage_crc32(0, r, HDR + n));

	for (int attempt = 0; attempt < RETRIES; attempt++) {
		uint16_t sec, sl;
		bool erase;
		if (!next_slot(&sec, &sl, &erase)) {
			return false;
		}
		uint32_t a = slot_addr(sec, sl);
		if (erase) {
			if (!board.flash->erase(slot_addr(sec, 0))) {
				return false;
			}
			stats.erases++;
		}
		// The record, then the commit word: a cut in between leaves an unfinished slot, which load skips
		static const uint8_t commit[4] = { 0, 0, 0, 0 };
		uint8_t *back = slot_buf;
		bool written = board.flash->write(a, r, HDR + n + 4u) && board.flash->write(a + COMMIT, commit, 4) &&
			       read_slot(sec, sl, back) == SLOT_VALID && get32(&back[4]) == seq;
		// Whatever happened, this slot is used now: the next attempt (or record) goes past it
		stats.sector = sec;
		stats.slot = sl;
		have_newest = true;
		if (written) {
			next_seq = seq + 1u;
			save_mask |= 1u << sec;
			return true;
		}
	}
	return false;
}

// Every page, the last first and page 0 last: page 0's commit makes the set the one in force
static bool save(const settings_t *s)
{
	bool ok = true;

	storage_lock();
	save_mask = 0;
#if !CONFIG_NXDN_AES
	uint16_t new_seed_slot = 0;
#endif
	for (unsigned k = SETTINGS_PAGES; ok && k-- > 0;) {
		ok = put_record((uint16_t)k, (const uint8_t *)s + k * SETTINGS_PAGE_BYTES, page_len(k));
#if !CONFIG_NXDN_AES
		if (ok && k == NXDN_SEED_PAGE && nxdn_seed_slot)
			new_seed_slot = (uint16_t)(stats.sector * SLOTS + stats.slot + 1u);
#endif
	}
	if (ok) {
#if !CONFIG_NXDN_AES
		nxdn_seed_slot = new_seed_slot;
#endif
		valid_mask = save_mask;
		stats.seq = next_seq - 1u;
	}
	save_mask = 0;
	storage_unlock();
	if (ok) {
		stats.saves++;
	} else {
		stats.failures++;
	}
	return ok;
}

static bool save_now(void)
{
	settings_t copy;

	storage_quick_lock();
	copy = live;
	bool need = dirty;
	storage_quick_unlock();
	if (!need) {
		return true;
	}
	if (!have_flash) {
		return false;
	}
	if (!save(&copy)) {
		return false;
	}
	uint32_t crc[SETTINGS_PAGES];
	storage_quick_lock();
	mark_saved(&copy);
	dirty = live_unsaved(crc);	// changed again meanwhile: saved later
	storage_quick_unlock();
	return true;
}

// After a claim (storage.h): the settings area is ours and blank now; what the radio runs with is saved there
static void attach(uint32_t now_ms)
{
	const hal_flash_map_t *m = storage_map();
	if (!storage_ready() || m == NULL || m->settings_size < 2u * STORAGE_SECTOR) {
		return;
	}
	storage_quick_lock();
	ensure();
	sectors = (uint16_t)(m->settings_size / STORAGE_SECTOR);
	if (sectors > SECTORS_MAX) {
		sectors = SECTORS_MAX;
	}
	have_newest = false;
	valid_mask = 0;
#if !CONFIG_NXDN_AES
	nxdn_seed_slot = 0;
#endif
	next_seq = 1;
	stats.seq = 0;
	stats.sector = 0;
	stats.slot = 0;
	stats.skipped = 0;
	stats.load = SETTINGS_DEFAULTS;
	// Nothing stored: unlike anything live holds, so the first poll saves. Under a hold the stored state is kept
	// (saved_crc, and the snapshot the release goes back to), and the release leaves the blank area to be saved
	unstored = true;
	dirty = true;
	changed_ms = now_ms - SETTINGS_SAVE_DELAY_MS;
	have_flash = true;
	storage_quick_unlock();
}

void settings_poll(uint32_t now_ms)
{
	if (storage_claim_pending()) {
		bool region = storage_region() == STORAGE_REGION_FOREIGN;	// not a range claim: the settings area is new
		if (storage_claim() && region) {
			attach(now_ms);
		}
	}
	if (dirty && have_flash && !held && (now_ms - changed_ms) >= SETTINGS_SAVE_DELAY_MS) {
		save_now();
	}
}

bool settings_flush(void)
{
	if (held) {
		return false;	// nothing is saved: what is stored is the state before the hold, the one the radio returns to
	}
	return save_now() && !dirty;
}

#if CONFIG_RADIO_DETOUR
bool settings_hold(void)
{
	storage_quick_lock();
	ensure();
	// Unsaved changes would be dropped with the hold's: the caller waits for the save. Without a flash nothing is
	// ever saved: the hold's start is the state a release goes back to
	bool ok = !dirty || !have_flash;
	if (ok) {
		if (!have_flash) {
			mark_saved(&live);
			dirty = false;
		}
		held_live = live;
		held = true;
	}
	storage_quick_unlock();
	return ok;
}

void settings_release(bool discard)
{
	storage_quick_lock();
	if (held && discard) {
		live = held_live;
		dirty = have_flash && !have_newest;	// an area claimed during the hold holds no record yet
	}
	held = false;
	storage_quick_unlock();
}

bool settings_held(void)
{
	return held;
}
#endif

void settings_get_stats(settings_stats_t *s)
{
	storage_quick_lock();
	*s = stats;
	s->dirty = dirty;
	storage_quick_unlock();
}

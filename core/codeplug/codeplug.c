// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codeplug: an open-firmware codeplug in the board's data flash (docs/spec/open-firmware-cps.md 7,
// docs/spec/hardware-dm1701.md 13.2), or a small built-in set of simplex FM channels when there is none.
// Records are read from flash on demand; RAM holds only an in-use bitmap of the channels and the used zone slots.
// Edits rewrite records through the sector journal (core/storage) and keep every byte the model doesn't own.
#include <string.h>
#include "codeplug.h"
#include "codeplug_kv.h"	// CODEPLUG_KV_ADDR: Start new clears the settings area
#include "codeplug_tag.h"
#include "contact_scope.h"
#include "codeplug_records.h"	// CODEPLUG_SYS_HDR
#include "board.h"
#include "storage/storage.h"

// Where the two open-firmware images sit in the data flash when the board gives no map (a driver drops a map its chip
// is too small for): the board's own bases from board.mk, as dmr_iddb.c reads them, so a board whose low flash holds
// the radio's own data never has that read as a codeplug. Without them, the STM32 family's: the 64 KB EEPROM image at
// 0 and the flash image at +128 KB
#ifdef CODEPLUG_OPENFW_EEPROM_BASE
#define DEFAULT_EEPROM_BASE	CODEPLUG_OPENFW_EEPROM_BASE
#else
#define DEFAULT_EEPROM_BASE	0x000000u
#endif
#ifdef CODEPLUG_OPENFW_FLASH_BASE
#define DEFAULT_FLASH_BASE	CODEPLUG_OPENFW_FLASH_BASE
#else
#define DEFAULT_FLASH_BASE	0x020000u
#endif

static uint32_t ee_base = DEFAULT_EEPROM_BASE;
static uint32_t fl_base = DEFAULT_FLASH_BASE;

#define EE(a)		(ee_base + (a))
#define FL(a)		(fl_base + (a))

// Channels (7.3.3): bank 0 = channels 1-128 in the EEPROM image, banks 1-7 = 129-1024 in the flash image.
// Every bank is a 16-byte in-use bitmap followed by 128 records of 56 bytes
#define CH_MAX		CODEPLUG_CHANNELS_MAX
#define CH_PER_BANK	128u
#define CH_BANKS	(CH_MAX / CH_PER_BANK)
#define CH_SIZE		CODEPLUG_OPENFW_CHANNEL_SIZE
#define BANK0_BITMAP	EE(0x3780u)
#define BANK1_BITMAP	FL(0x7B1B0u)
#define BANK_STRIDE	(16u + CH_PER_BANK * CH_SIZE)

// Channel record offsets
#define CH_NAME		0x00u
#define CH_RX		0x10u
#define CH_TX		0x14u
#define CH_MODE		0x18u
#define CH_POWER	0x19u
#define CH_TOT		0x1Bu	// 15 s units, 0 = off
#define CH_RX_TONE	0x20u
#define CH_TX_TONE	0x22u
#define CH_SFR_A	0x25u	// SFR byte A (ours, open-firmware-cps.md 7.3.3)
#define CH_LFLAG1	0x26u
#define CH_DMR_ID	0x27u
#define CH_SFR_B	0x2Au	// SFR byte B (ours); bit 6 the FM tone burst, read without the SFR flag
#define SFRB_TONE_BURST	0x40u
// Bits 5-4: 2 = accept a failed CRC on control messages and LC (channel_t.accept_bad_crc); any other value is off.
// A pattern, not one bit, so the 0xFF a writer fills unknown bytes with, and the 0xBF earlier versions of ours left
// there, read as off
#define SFRB_BAD_CRC_MASK	0x30u
#define SFRB_BAD_CRC_ON		0x20u
#define CH_RX_GROUP	0x2Bu
#define CH_CC		0x2Cu
#define CH_CONTACT	0x2Eu
#define CH_FLAG1	0x30u	// bits 0-1 talker alias on TS1, 2-3 on TS2: 0 off, 1 APRS, 2 text, 3 both
#define CH_FLAG2	0x31u
#define CH_FLAG4	0x33u
#define FLAG2_TS2	0x40u
#define FLAG4_VOX	0x40u
#define FLAG4_ZONE_SKIP	0x20u	// zone scan skip
#define FLAG4_RX_ONLY	0x04u
#define FLAG4_25K	0x02u
#define LFLAG1_ID	0x80u	// per-channel DMR ID present
#define LFLAG1_NO_BEEP	0x40u
#define LFLAG1_NO_ECO	0x20u	// no power saving on this channel
#define LFLAG1_DMO	0x04u	// force direct mode
#define LFLAG1_SFR	0x02u	// SFR set for this channel (read only, like the SFR bytes)
#define LFLAG1_ROAM	0x01u	// roaming (read only: the encoder keeps the bit as read)

// General settings (7.3.2): the callsign (radio name) and the radio's DMR ID, 8 BCD digits big endian
#define GEN_CALLSIGN	EE(0x00E0u)
#define GEN_NAME_LEN	8u
#define QUICK_KEYS	EE(0x7524u)	// CODEPLUG_QUICK_KEYS x 2 bytes, LE (open-firmware-cps.md 7.2)
#define BOOT_TEXT	EE(0x7540u)	// two 16 byte lines (open-firmware-cps.md 7, CPS section 2)
#define GEN_BASE	GEN_CALLSIGN	// the general settings block
#define GEN_DMR_ID	EE(0x00E8u)
#define GEN_GROUP_HANG	0x18u	// offsets in the block
#define GEN_PRIV_HANG	0x19u
#define GEN_CLEAR	0x1Au	// the bytes up to the hang times: what the radio reads of the block
#define GEN_HANG_UNIT_MS 500u	// assumed, not confirmed: no unit in the interop spec, the ref notes or the vendor
				// guide (docs/spec/dmr-voice.md 8); check with the vendor CPS on the bench

// Contacts (7.3.5) and RX group lists (7.3.6), flash image
#define CONTACT_BASE	FL(0x87620u)
#define CONTACT_SIZE	24u
#define LIST_COUNTS	FL(0x8D620u)
#define LIST_BASE	FL(0x8D6A0u)
#define LIST_SIZE	80u
#define CONTACT_COUNT	1024u	// CODEPLUG_CONTACTS_MAX, CODEPLUG_LISTS_MAX: the layout's, built with DMR or not
#define LIST_COUNT	76u

// Zones (7.2, 7.3.4)
#define ZONE_SLOTS	CODEPLUG_ZONES_MAX
#define ZONE_BITMAP	EE(0x8010u)
#define ZONE_DATA	EE(0x8030u)
#define ZONE_LAYOUT	EE(0x806Fu)	// 0x00-0x04: 80 channels per zone, else the old 16-channel layout
#define ZONE_NAME_LEN	16u
#define ZONE_RECORD_80	(ZONE_NAME_LEN + 2u * 80u)

static codeplug_source_t source = CODEPLUG_NONE;
static uint32_t serial;
// Open-firmware evidence (codeplug-stock-tyt.md 2, step 1), which codeplug_foreign() decides from (no flag of its own:
// RAM is tight on some radios)
static uint16_t ev_good, ev_bad;
static uint8_t accept;	// codeplug_accept_t: the owner's "Use anyway", which turns the verdict off; | ACCEPT_UNSTORED
#define ACCEPT_UNSTORED	0x80u	// changed since codeplug_accept_take

// Open-firmware codeplug index
static uint8_t used[CH_MAX / 8];	// bit set = channel record passed the checks
// Bit per bank where a read failed at the index (its in-use bitmap, or a record it marks): which of its channels exist
// isn't known, so until an index reads it nothing writes that bitmap (it would clear their bits) or a free slot there
static uint8_t banks_unread;
_Static_assert(CH_BANKS <= 8u, "banks_unread");
static uint16_t channel_max;		// highest used channel number
static uint8_t zone_slot[ZONE_SLOTS];
static uint8_t zone_count;
static uint8_t zone_channels;		// 80 or 16
static uint16_t zone_written;		// the index codeplug_set_zone wrote last
static uint16_t zone_record;		// 0xB0 or 0x30

// Built-in channels: common simplex calling and working frequencies, kept where the radio transmits (index_builtin)
typedef struct {
	const char *name;
	uint32_t hz;
	uint8_t bw;
} builtin_t;

static const builtin_t builtin[] = {
	{ "Simplex 145.500", 145500000u, RADIO_BW_25K },
	{ "Simplex 146.520", 146520000u, RADIO_BW_25K },
	{ "Simplex 146.550", 146550000u, RADIO_BW_25K },
	{ "Simplex 433.500", 433500000u, RADIO_BW_12K5 },
	{ "Simplex 446.000", 446000000u, RADIO_BW_12K5 },
	{ "Simplex 446.500", 446500000u, RADIO_BW_12K5 },
};

#define BUILTIN_COUNT	(sizeof(builtin) / sizeof(builtin[0]))

static uint8_t builtin_map[BUILTIN_COUNT];	// channel number - 1 -> builtin[] index
static uint8_t builtin_count;

static bool have_flash(void)
{
	return board.flash != NULL && board.flash->size != 0;
}

static bool flash_read(uint32_t addr, void *buf, uint32_t len)
{
	return have_flash() && board.flash->read(addr, buf, len);
}

static bool flash_write(uint32_t addr, const void *buf, uint32_t len)
{
	return storage_write(addr, buf, len);
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Packed BCD, digits most significant first in the word; false if a nibble is not 0-9
static bool bcd(uint32_t word, uint8_t digits, uint32_t *out)
{
	uint32_t v = 0;
	for (int i = digits - 1; i >= 0; i--) {
		uint32_t d = (word >> (4 * i)) & 0xFu;
		if (d > 9u) {
			return false;
		}
		v = v * 10u + d;
	}
	*out = v;
	return true;
}

static uint32_t to_bcd(uint32_t v, uint8_t digits)
{
	uint32_t w = 0;
	for (uint8_t i = 0; i < digits; i++) {
		w |= (v % 10u) << (4u * i);
		v /= 10u;
	}
	return w;
}

// Frequency field: BCD of 10 Hz units as a LE word (438.500 MHz = bytes 00 00 85 43)
static bool freq(const uint8_t *p, uint32_t *hz)
{
	uint32_t v;
	if (!bcd(le32(p), 8, &v) || v == 0) {
		return false;
	}
	*hz = v * 10u;
	return true;
}

static void put_freq(uint8_t *p, uint32_t hz)
{
	uint32_t w = to_bcd(hz / 10u, 8);
	p[0] = (uint8_t)w;
	p[1] = (uint8_t)(w >> 8);
	p[2] = (uint8_t)(w >> 16);
	p[3] = (uint8_t)(w >> 24);
}

// Tone field (7.3.3): 0 / 0xFFFF none; bit 15 DCS (bit 14 inverted) with the octal digits written as hex digits;
// otherwise CTCSS as BCD tenths of Hz. Anything malformed reads as no tone
static subtone_t tone(uint16_t v)
{
	subtone_t t = { TONE_NONE, 0 };
	if (v == 0 || v == 0xFFFFu) {
		return t;
	}
	if (v & 0x8000u) {
		uint16_t code = 0;
		for (int i = 2; i >= 0; i--) {
			uint16_t d = (v >> (4 * i)) & 0xFu;
			if (d > 7u) {
				return t;
			}
			code = (uint16_t)(code * 8u + d);
		}
		t.type = (v & 0x4000u) ? TONE_DCS_INV : TONE_DCS;
		t.value = code;
	} else if ((v & 0x4000u) == 0) {
		uint32_t tenths;
		if (bcd(v, 4, &tenths) && tenths >= 300u && tenths <= 3000u) {
			t.type = TONE_CTCSS;
			t.value = (uint16_t)tenths;
		}
	}
	return t;
}

static uint16_t tone_word(const subtone_t *t)
{
	switch (t->type) {
	case TONE_CTCSS:
		return (uint16_t)to_bcd(t->value, 4);
	case TONE_DCS:
	case TONE_DCS_INV: {
		// Octal digits written as hex digits
		uint16_t v = (uint16_t)(((t->value >> 6) & 7u) << 8 | ((t->value >> 3) & 7u) << 4 | (t->value & 7u));
		return (uint16_t)(v | 0x8000u | (t->type == TONE_DCS_INV ? 0x4000u : 0));
	}
	default:
		return 0xFFFFu;
	}
}

static void copy_name(char *dst, const uint8_t *src, unsigned len)
{
	unsigned n = 0;
	while (n < len && src[n] != 0x00 && src[n] != 0xFF) {
		dst[n] = (char)src[n];
		n++;
	}
	dst[n] = '\0';
}

// A name field: the text, then 0xFF padding. A 0xFF byte in the text would end the field there, so it is written as '?',
// the byte the CPS writes for a character a name can't hold (U+00FF): the name is never cut where it stood
static void put_name(uint8_t *dst, const char *src, unsigned len)
{
	unsigned n = 0;
	memset(dst, 0xFF, len);
	while (n < len && src[n] != '\0') {
		uint8_t c = (uint8_t)src[n];
		dst[n++] = c == 0xFFu ? '?' : c;
	}
}

static uint32_t bank_bitmap(unsigned bank)
{
	return bank == 0 ? BANK0_BITMAP : BANK1_BITMAP + (bank - 1u) * BANK_STRIDE;
}

static uint32_t channel_addr(uint16_t number)
{
	uint32_t i = number - 1u;
	return bank_bitmap(i / CH_PER_BANK) + 16u + (i % CH_PER_BANK) * CH_SIZE;
}

static bool is_used(uint16_t number)
{
	return number >= 1 && number <= CH_MAX && (used[(number - 1u) / 8u] & (1u << ((number - 1u) % 8u))) != 0;
}

static void set_used(uint16_t number, bool on)
{
	uint8_t bit = (uint8_t)(1u << ((number - 1u) % 8u));
	if (on) {
		used[(number - 1u) / 8u] |= bit;
	} else {
		used[(number - 1u) / 8u] &= (uint8_t)~bit;
	}
}

// A single byte of a name field: printable ASCII, a Latin-1 byte (U+00A0..U+00FE, one byte), or a font.h glyph byte
// (0x80..0x85). Control bytes (0x01-0x1F) and 0x7F-0x9F are invalid, except the glyph bytes 0x80-0x85 that sit in
// that range
static bool name_byte_ok(uint8_t c)
{
	if (c >= 0x20u && c <= 0x7Eu) {
		return true;				// printable ASCII
	}
	if (c >= 0x80u && c <= 0x85u) {
		return true;				// font.h's glyph bytes
	}
	if (c >= 0xA0u && c <= 0xFEu) {
		return true;				// Latin-1 printable
	}
	return false;					// 0x00, 0xFF, 0x01-0x1F, 0x7F, 0x86-0x9F
}

// A name field: printable text up to the first 0x00 or 0xFF, only 0x00 or 0xFF after it. The text the CPS or the radio
// writes is ASCII and Latin-1 (U+00A0..U+00FF) one byte each, font.h's glyph bytes (0x80..0x85) too, and 3-byte UTF-8
// sequences for the rest (a Chinese name). Latin-1 and UTF-8 mix freely: a valid UTF-8 sequence where there is one and a
// Latin-1 byte where there isn't. A 3-byte lead (0xE0-0xEF) without its two continuation bytes is a Latin-1 byte (à, ï, …),
// so "Café" or "à la" stays valid; a control byte (0x01-0x1F, 0x7F) or a stray continuation byte (0x86-0x9F) is invalid
bool name_field_ok(const uint8_t *p, unsigned len, bool *empty)
{
	unsigned n = 0;
	while (n < len && p[n] != 0x00 && p[n] != 0xFF) {
		n++;
	}
	*empty = n == 0;
	for (unsigned i = n; i < len; i++) {
		if (p[i] != 0x00 && p[i] != 0xFF) {
			return false;
		}
	}
	if (n == 0) {
		return true;
	}
	for (unsigned i = 0; i < n; ) {
		uint8_t c = p[i];
		// A 3-byte UTF-8 sequence (the face covers the BMP only): a lead 0xE0-0xEF with two
		// continuation bytes. Without two continuations it is a Latin-1 byte, accepted below.
		if ((c & 0xF0u) == 0xE0u && i + 2 < n &&
				(p[i + 1] & 0xC0u) == 0x80u && (p[i + 2] & 0xC0u) == 0x80u) {
			uint32_t cp = ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)(p[i + 1] & 0x3Fu) << 6) | (p[i + 2] & 0x3Fu);
			if (cp >= 0x800u) {		// not overlong
				i += 3;
				continue;
			}
		}
		// a single byte: ASCII, a Latin-1 byte, or a font glyph byte (0x80-0x85); invalid otherwise
		if (!name_byte_ok(c)) {
			return false;
		}
		i += 1;
	}
	return true;
}

// A record that counts by its name: good when the name is valid and not empty
static void named(const uint8_t *p)
{
	bool empty;
	if (name_field_ok(p, CODEPLUG_NAME_LEN, &empty) && !empty) {
		ev_good++;
	} else {
		ev_bad++;
	}
}

static bool all_ff(const uint8_t *p, unsigned len)
{
	while (len > 0 && p[len - 1u] == 0xFF) {
		len--;
	}
	return len == 0;
}

// Erased flash (all 0xFF), read in pieces; a read that fails counts as erased (the record isn't counted)
static bool erased(uint32_t addr, unsigned len, uint8_t *buf, unsigned size)
{
	while (len > 0) {
		unsigned n = len < size ? len : size;
		if (!flash_read(addr, buf, n)) {
			return true;
		}
		if (!all_ff(buf, n)) {
			return false;
		}
		addr += n;
		len -= n;
	}
	return true;
}

static bool bank_known(uint16_t number)
{
	return (banks_unread & (1u << ((number - 1u) / CH_PER_BANK))) == 0;
}

static void find_max(void)
{
	channel_max = 0;
	for (uint16_t n = CH_MAX; n >= 1; n--) {
		if (is_used(n)) {
			channel_max = n;
			break;
		}
	}
}

// In-use bitmaps, then the frequencies of every marked record: an erased bank (all 0xFF) fails the BCD check. Counts
// the channels' evidence on the way: a marked record that isn't erased is good with valid frequencies and name. A read
// that fails is no evidence that a record is unused: what it hides is left out and its bank marked unknown
// (banks_unread). Otherwise a save in the bank would write the drop to flash and a new channel could take the slot
static void index_channels(void)
{
	uint8_t r[CH_SIZE];

	for (unsigned bank = 0; bank < CH_BANKS; bank++) {
		uint8_t *bits = &used[bank * (CH_PER_BANK / 8u)];
		if (!flash_read(bank_bitmap(bank), bits, CH_PER_BANK / 8u)) {
			memset(bits, 0, CH_PER_BANK / 8u);
			banks_unread |= (uint8_t)(1u << bank);
			continue;
		}
		for (unsigned k = 0; k < CH_PER_BANK; k++) {
			uint16_t number = (uint16_t)(bank * CH_PER_BANK + k + 1u);
			if (!is_used(number)) {
				continue;
			}
			uint32_t rx, tx;
			if (!flash_read(channel_addr(number), r, sizeof(r))) {
				set_used(number, false);
				banks_unread |= (uint8_t)(1u << bank);
				continue;
			}
			if (!freq(&r[CH_RX], &rx) || !freq(&r[CH_TX], &tx)) {
				set_used(number, false);
				ev_bad += all_ff(r, sizeof(r)) ? 0u : 1u;
			} else {
				named(&r[CH_NAME]);
			}
		}
	}
	find_max();
}

static void index_zones(void)
{
	uint8_t layout, bits[(ZONE_SLOTS + 7u) / 8u];
	zone_count = 0;
	zone_channels = 80;
	zone_record = ZONE_RECORD_80;
	if (!flash_read(ZONE_LAYOUT, &layout, 1) || !flash_read(ZONE_BITMAP, bits, sizeof(bits))) {
		return;
	}
	zone_channels = layout <= 0x04 ? 80 : 16;
	zone_record = (uint16_t)(ZONE_NAME_LEN + 2u * zone_channels);
	for (unsigned slot = 0; slot < ZONE_SLOTS; slot++) {
		if ((bits[slot / 8u] & (1u << (slot % 8u))) == 0) {
			continue;
		}
		uint8_t first;
		if (flash_read(ZONE_DATA + slot * zone_record, &first, 1) && first != 0x00 && first != 0xFF) {
			zone_slot[zone_count++] = (uint8_t)slot;
		}
	}
}

// The rest of the open-firmware evidence (codeplug-stock-tyt.md 2, step 1, the web editor's rule in
// site/static/js/codeplug/detect.js) for what the radio shows from the codeplug: the zones and the RX group lists. Not
// the contacts or the general settings: another firmware's contacts left beside a codeplug edited on the radio
// mustn't hide it, and the checks cost flash
static void index_evidence(void)
{
	uint8_t r[CH_SIZE];

	// Zones whose in-use bit is set and whose record isn't erased
	uint8_t layout, bits[(ZONE_SLOTS + 7u) / 8u];
	if (flash_read(ZONE_LAYOUT, &layout, 1) && flash_read(ZONE_BITMAP, bits, sizeof(bits))) {
		uint32_t rec = ZONE_NAME_LEN + 2u * (layout <= 0x04 ? 80u : 16u);
		for (unsigned slot = 0; slot < ZONE_SLOTS; slot++) {
			uint32_t a = ZONE_DATA + slot * rec;
			if ((bits[slot / 8u] & (1u << (slot % 8u))) != 0 && !erased(a, rec, r, sizeof(r)) &&
			    flash_read(a, r, ZONE_NAME_LEN)) {
				named(r);
			}
		}
	}
	// RX group lists whose count is set: a count past 32 members is bad
	for (unsigned i = 0; i < LIST_COUNT; i++) {
		uint8_t n;
		if (!flash_read(LIST_COUNTS + i, &n, 1) || n == 0 || n == 0xFF) {
			continue;
		}
		if (n > 33u) {
			ev_bad++;
		} else if (flash_read(LIST_BASE + i * LIST_SIZE, r, CODEPLUG_NAME_LEN)) {
			named(r);
		}
	}
}

static void index_builtin(void)
{
	// A radio that transmits takes the calling channels of its transmit bands: one it only receives on is no use in an
	// empty radio, and on one without a screen it hides that the codeplug is missing
	bool tx = board_can_tx();
	builtin_count = 0;
	for (unsigned i = 0; i < BUILTIN_COUNT; i++) {
		if (board_band_count() == 0 || board_in_band(builtin[i].hz, tx)) {
			builtin_map[builtin_count++] = (uint8_t)i;
		}
	}
}

static codeplug_source_t index_all(void)
{
	const hal_flash_map_t *m = have_flash() ? board.flash->map : NULL;

	ee_base = m != NULL ? m->openfw_eeprom : DEFAULT_EEPROM_BASE;
	fl_base = m != NULL ? m->openfw_flash : DEFAULT_FLASH_BASE;
	memset(used, 0, sizeof(used));
	banks_unread = 0;
	channel_max = 0;
	zone_count = 0;
	ev_good = ev_bad = 0;
	index_builtin();
	if (have_flash()) {
		index_channels();
		index_evidence();
	}
	// Records in use that fail the rule are another firmware's codeplug: shown as none (the built-in set), the bytes
	// left alone
	if (codeplug_foreign()) {
		memset(used, 0, sizeof(used));
		channel_max = 0;
	}
	if (channel_max > 0) {
		index_zones();
		source = CODEPLUG_OPENFW;
	} else {
		source = CODEPLUG_BUILTIN;
	}
	return source;
}

codeplug_source_t codeplug_init(void)
{
	storage_lock();
	codeplug_source_t s = index_all();
	storage_unlock();
	return s;
}

codeplug_source_t codeplug_reload(void)
{
	storage_sync();		// every write session ends here: what it left pending in the flash is finished first
	storage_lock();
	codeplug_source_t s = index_all();
	serial++;
	storage_unlock();
	return s;
}

codeplug_source_t codeplug_source(void)
{
	return source;
}

// At least one good record and at most one bad one for every four good: the open-firmware layout. No record in use:
// blank
bool codeplug_foreign(void)
{
	return codeplug_acceptance() != CODEPLUG_ACCEPT_YES && ev_bad != 0 && (uint32_t)ev_bad * 4u > ev_good;
}

void codeplug_accept(bool on)
{
	accept = (uint8_t)((on ? CODEPLUG_ACCEPT_YES : CODEPLUG_ACCEPT_NO) | ACCEPT_UNSTORED);
}

codeplug_accept_t codeplug_acceptance(void)
{
	return (codeplug_accept_t)(accept & ~ACCEPT_UNSTORED);
}

bool codeplug_accept_take(codeplug_accept_t *store)
{
	uint8_t a = accept;
	if ((a & ACCEPT_UNSTORED) == 0) {
		return false;
	}
	*store = (a & ~ACCEPT_UNSTORED) == CODEPLUG_ACCEPT_YES ? CODEPLUG_ACCEPT_YES : CODEPLUG_ACCEPT_NO;
	accept = (uint8_t)*store;
	return true;
}

codeplug_source_t codeplug_written(void)
{
	accept = CODEPLUG_ACCEPT_DROPPED | ACCEPT_UNSTORED;
	return codeplug_reload();
}

void codeplug_evidence(uint16_t *good, uint16_t *bad)
{
	*good = ev_good;
	*bad = ev_bad;
}

uint32_t codeplug_serial(void)
{
	return serial;
}

uint16_t codeplug_channel_count(void)
{
	switch (source) {
	case CODEPLUG_OPENFW:
		return channel_max;
	case CODEPLUG_BUILTIN:
		return builtin_count;
	default:
		return 0;
	}
}

static bool builtin_channel(uint16_t number, channel_t *out)
{
	if (number < 1 || number > builtin_count) {
		return false;
	}
	const builtin_t *b = &builtin[builtin_map[number - 1u]];
	memset(out, 0, sizeof(*out));
	strncpy(out->name, b->name, CODEPLUG_NAME_LEN);
	out->rx_hz = out->tx_hz = b->hz;
	out->mode = RADIO_MODE_FM;
	out->bw = b->bw;
	out->power = CODEPLUG_POWER_DEFAULT;
	out->rx_only = board_band_count() != 0 && !board_in_band(b->hz, true);
	out->color_code = 1;
	out->timeslot = 1;
	return true;
}

// The power byte is qdmr's 10-step scale (1 min ... 10 max, 7.x). A radio with fewer than POWER_DIRECT_MIN levels gets
// the scale spread over them, so a 2-level radio runs Min and Low at its low level and Mid and above at its high one.
// Radios with more read one byte per level, the top level at 9 (High) and down from there: byte n is level
// n - 1 - (9 - count), clamped to the levels. A level dropped at the bottom or added at the top then keeps what the
// channels the radio saved transmit, as spreading would not
#define POWER_DIRECT_MIN	7u

static uint8_t power_spread(uint8_t count, uint8_t n)
{
	uint8_t step = (uint8_t)(n - 1u);
	if (step > 9u) {
		step = 9u;
	}
	return (uint8_t)((step * (count - 1u) + 4u) / 9u);
}

static uint8_t power_direct(uint8_t count, uint8_t n)
{
	uint8_t skip = count < 9u ? (uint8_t)(9u - count) : 0u;
	uint8_t step = (uint8_t)(n - 1u);
	step = step > skip ? (uint8_t)(step - skip) : 0u;
	return step >= count ? (uint8_t)(count - 1u) : step;
}

static uint8_t power_from_byte(uint8_t n)
{
	uint8_t count = board.power_count;
	if (count == 0) {
		return (uint8_t)(n - 1u);
	}
	return count >= POWER_DIRECT_MIN ? power_direct(count, n) : power_spread(count, n);
}

static uint8_t power_to_byte(uint8_t level)
{
	uint8_t count = board.power_count;
	if (count < 2u) {
		return (uint8_t)(level + 1u);
	}
	if (count >= POWER_DIRECT_MIN) {
		return (uint8_t)(level + 1u + (count < 9u ? 9u - count : 0u));
	}
	return (uint8_t)((level * 9u + (count - 1u) / 2u) / (count - 1u) + 1u);
}

bool codeplug_openfw_decode(const uint8_t *r, channel_t *out)
{
	memset(out, 0, sizeof(*out));
	if (!freq(&r[CH_RX], &out->rx_hz) || !freq(&r[CH_TX], &out->tx_hz)) {
		return false;
	}
	copy_name(out->name, &r[CH_NAME], CODEPLUG_NAME_LEN);
	out->mode = r[CH_MODE] == 1 ? RADIO_MODE_DMR : RADIO_MODE_FM;
	out->bw = (r[CH_FLAG4] & FLAG4_25K) ? RADIO_BW_25K : RADIO_BW_12K5;
	out->rx_tone = tone(le16(&r[CH_RX_TONE]));
	out->tx_tone = tone(le16(&r[CH_TX_TONE]));
	out->power = r[CH_POWER] == 0 ? CODEPLUG_POWER_DEFAULT : power_from_byte(r[CH_POWER]);
	out->rx_only = (r[CH_FLAG4] & FLAG4_RX_ONLY) != 0;
	out->color_code = r[CH_CC] & 0x0Fu;
	out->timeslot = (r[CH_FLAG2] & FLAG2_TS2) ? 2 : 1;
	out->contact = le16(&r[CH_CONTACT]);
	out->listen_list = r[CH_RX_GROUP];
	if (r[CH_LFLAG1] & LFLAG1_ID) {
		out->dmr_id = ((uint32_t)r[CH_DMR_ID] << 16) | ((uint32_t)r[CH_DMR_ID + 1] << 8) | r[CH_DMR_ID + 2];
	}
	out->dmo = (r[CH_LFLAG1] & LFLAG1_DMO) != 0;
	out->tot_s = (uint16_t)(r[CH_TOT] * 15u);
	out->scan_skip = (r[CH_FLAG4] & FLAG4_ZONE_SKIP) != 0;
	out->vox = (r[CH_FLAG4] & FLAG4_VOX) != 0;
	out->no_beep = (r[CH_LFLAG1] & LFLAG1_NO_BEEP) != 0;
	out->no_eco = (r[CH_LFLAG1] & LFLAG1_NO_ECO) != 0;
	out->roam = (r[CH_LFLAG1] & LFLAG1_ROAM) != 0;
	out->tone_burst = r[CH_SFR_B] != 0xFFu && (r[CH_SFR_B] & SFRB_TONE_BURST) != 0;	// 0xFF: a writer that fills unknown bytes
	out->accept_bad_crc = (r[CH_SFR_B] & SFRB_BAD_CRC_MASK) == SFRB_BAD_CRC_ON;
	if (r[CH_LFLAG1] & LFLAG1_SFR) {
		out->sfr_flag1 = LFLAG1_SFR;
		out->sfr_a = r[CH_SFR_A];
		out->sfr_b = r[CH_SFR_B];
	}
	out->alias_tx = (uint8_t)(((r[CH_FLAG1] & 0x02u) ? CODEPLUG_ALIAS_TS1_TEXT : 0u) |
				  ((r[CH_FLAG1] & 0x08u) ? CODEPLUG_ALIAS_TS2_TEXT : 0u) |
				  ((r[CH_FLAG1] & 0x01u) ? CODEPLUG_ALIAS_TS1_GPS : 0u) |
				  ((r[CH_FLAG1] & 0x04u) ? CODEPLUG_ALIAS_TS2_GPS : 0u));
	return true;
}

// A fresh record: what a CPS writes for a channel with nothing set (7.3.3)
static void blank_channel(uint8_t *r)
{
	memset(r, 0, CH_SIZE);
	memset(&r[CH_NAME], 0xFF, CODEPLUG_NAME_LEN);
	put16(&r[CH_RX_TONE], 0xFFFFu);
	put16(&r[CH_TX_TONE], 0xFFFFu);
	r[CH_DMR_ID + 1] = 0x16;	// the vendor defaults these bytes replaced
}

void codeplug_openfw_encode(const channel_t *ch, uint8_t *r)
{
	uint32_t rx;
	if (!freq(&r[CH_RX], &rx)) {
		blank_channel(r);	// not a record yet (erased or junk): start from the blank one
	}
	put_name(&r[CH_NAME], ch->name, CODEPLUG_NAME_LEN);
	put_freq(&r[CH_RX], ch->rx_hz);
	put_freq(&r[CH_TX], ch->tx_hz);
	r[CH_MODE] = ch->mode == RADIO_MODE_DMR ? 1 : 0;
	r[CH_POWER] = ch->power == CODEPLUG_POWER_DEFAULT ? 0 : power_to_byte(ch->power);
	put16(&r[CH_RX_TONE], tone_word(&ch->rx_tone));
	put16(&r[CH_TX_TONE], tone_word(&ch->tx_tone));
	r[CH_FLAG4] = (uint8_t)((r[CH_FLAG4] & ~(FLAG4_VOX | FLAG4_ZONE_SKIP | FLAG4_RX_ONLY | FLAG4_25K)) |
				(ch->vox ? FLAG4_VOX : 0) | (ch->scan_skip ? FLAG4_ZONE_SKIP : 0) |
				(ch->rx_only ? FLAG4_RX_ONLY : 0) | (ch->bw == RADIO_BW_25K ? FLAG4_25K : 0));
	r[CH_FLAG2] = (uint8_t)((r[CH_FLAG2] & ~FLAG2_TS2) | (ch->timeslot == 2 ? FLAG2_TS2 : 0));
	r[CH_CC] = ch->color_code & 0x0Fu;
	put16(&r[CH_CONTACT], ch->contact);
	r[CH_RX_GROUP] = (uint8_t)(ch->listen_list <= 0xFFu ? ch->listen_list : 0);
	r[CH_LFLAG1] = (uint8_t)((r[CH_LFLAG1] & ~(LFLAG1_ID | LFLAG1_NO_BEEP | LFLAG1_NO_ECO | LFLAG1_DMO)) |
				 (ch->dmr_id != 0 ? LFLAG1_ID : 0) | (ch->no_beep ? LFLAG1_NO_BEEP : 0) |
				 (ch->no_eco ? LFLAG1_NO_ECO : 0) | (ch->dmo ? LFLAG1_DMO : 0));
	// The rest of SFR byte B is kept as read (the SFR fields are read only here). Bits 5-4 are always written, so the
	// byte is never 0xFF, which reads as "not set"
	r[CH_SFR_B] = (uint8_t)((r[CH_SFR_B] & ~(SFRB_TONE_BURST | SFRB_BAD_CRC_MASK)) |
				(ch->tone_burst ? SFRB_TONE_BURST : 0) | (ch->accept_bad_crc ? SFRB_BAD_CRC_ON : 0));
	uint32_t tot = (ch->tot_s + 14u) / 15u;
	r[CH_TOT] = (uint8_t)(tot > 255u ? 255u : tot);
	// Each timeslot's talker alias field: its text bit and its position (APRS) bit
	r[CH_FLAG1] = (uint8_t)((r[CH_FLAG1] & ~0x0Fu) | ((ch->alias_tx & CODEPLUG_ALIAS_TS1_TEXT) ? 0x02u : 0u) |
				((ch->alias_tx & CODEPLUG_ALIAS_TS2_TEXT) ? 0x08u : 0u) |
				((ch->alias_tx & CODEPLUG_ALIAS_TS1_GPS) ? 0x01u : 0u) |
				((ch->alias_tx & CODEPLUG_ALIAS_TS2_GPS) ? 0x04u : 0u));
	if (ch->dmr_id != 0) {
		r[CH_DMR_ID] = (uint8_t)(ch->dmr_id >> 16);
		r[CH_DMR_ID + 1] = (uint8_t)(ch->dmr_id >> 8);
		r[CH_DMR_ID + 2] = (uint8_t)ch->dmr_id;
	} else {
		r[CH_DMR_ID] = 0x00;
		r[CH_DMR_ID + 1] = 0x16;
		r[CH_DMR_ID + 2] = 0x00;
	}
}

static uint32_t ch_errors;	// a used channel that couldn't be read or decoded (codeplug_channel_errors)

static bool openfw_channel(uint16_t number, channel_t *out)
{
	uint8_t r[CH_SIZE];
	if (!is_used(number)) {
		return false;
	}
	if (!flash_read(channel_addr(number), r, sizeof(r)) || !codeplug_openfw_decode(r, out)) {
		ch_errors++;
		return false;
	}
	return true;
}

uint32_t codeplug_channel_errors(void)
{
	return ch_errors;
}

bool codeplug_channel(uint16_t number, channel_t *out)
{
	bool ok;
	storage_lock();
	switch (source) {
	case CODEPLUG_OPENFW:
		ok = openfw_channel(number, out);
		if (ok) {
			codeplug_tag_apply(number, out);	// so no caller takes a tagged channel for a plain one
		}
		break;
	case CODEPLUG_BUILTIN:
		ok = builtin_channel(number, out);
		break;
	default:
		ok = false;
		break;
	}
	storage_unlock();
	return ok;
}

// The scans' block buffer (codeplug_contacts_each, codeplug_channel_names_each). Static, used only under the storage
// lock: on the stack it overflowed the radio task, whose DMR set-up scans through codeplug_contact_find (a DMR VFO whose
// talk target is a contact, at boot). in_scan marks it in use, so a scan nested in a scan's callback (same task: the
// lock is recursive) reads record by record instead of reusing it
#define CONTACTS_PER_READ	32u	// records per flash read in a scan: 768 bytes
#define CHANNELS_PER_READ	13u	// 728 bytes
static uint8_t scan_blk[CONTACTS_PER_READ * CONTACT_SIZE];
static bool in_scan;
_Static_assert(CHANNELS_PER_READ * CH_SIZE <= sizeof scan_blk, "channel block");

bool codeplug_channel_used(uint16_t number)
{
	return source == CODEPLUG_BUILTIN ? number >= 1 && number <= builtin_count : source == CODEPLUG_OPENFW && is_used(number);
}

bool codeplug_channel_name(uint16_t number, char out[CODEPLUG_NAME_LEN + 1])
{
	if (source == CODEPLUG_BUILTIN) {
		if (number < 1 || number > builtin_count) {
			return false;
		}
		strncpy(out, builtin[builtin_map[number - 1u]].name, CODEPLUG_NAME_LEN);
		out[CODEPLUG_NAME_LEN] = '\0';
		return true;
	}
	if (source != CODEPLUG_OPENFW) {
		return false;
	}
	uint8_t r[CODEPLUG_NAME_LEN];
	storage_lock();
	bool ok = is_used(number) && flash_read(channel_addr(number) + CH_NAME, r, sizeof(r));
	storage_unlock();
	if (ok) {
		copy_name(out, r, CODEPLUG_NAME_LEN);
	}
	return ok;
}

bool codeplug_channel_names_each(codeplug_name_fn fn, void *ctx, bool names)
{
	char name[CODEPLUG_NAME_LEN + 1];
	uint16_t top = codeplug_channel_count();
	bool ok = true, go = true;
	uint16_t n;
	for (uint16_t first = 1; first <= top && ok && go; first = (uint16_t)(first + n)) {
		// A block never crosses a bank: the next one starts after the bitmap
		n = (uint16_t)(CH_PER_BANK - (first - 1u) % CH_PER_BANK);
		n = n < CHANNELS_PER_READ ? n : CHANNELS_PER_READ;
		n = n < top - first + 1u ? n : (uint16_t)(top - first + 1u);
		storage_lock();
		bool table = source == CODEPLUG_BUILTIN, nested = in_scan;
		// Only the span from the first used record to the last
		uint16_t lo = first, hi = (uint16_t)(first + n - 1u);
		while (!table && lo <= hi && !is_used(lo)) {
			lo++;
		}
		while (!table && hi >= lo && !is_used(hi)) {
			hi--;
		}
		in_scan = true;
		ok = table || !names || nested || lo > hi ||
		     flash_read(channel_addr(lo), scan_blk, (uint32_t)(hi - lo + 1u) * CH_SIZE);
		for (uint16_t k = first; k < first + n && ok && go; k++) {
			const char *got = NULL;
			if (!names && (table || is_used(k))) {
				got = "";
			} else if (table || nested) {
				got = codeplug_channel_name(k, name) ? name : NULL;
			} else if (is_used(k)) {
				copy_name(name, &scan_blk[(k - lo) * CH_SIZE + CH_NAME], CODEPLUG_NAME_LEN);
				got = name;
			}
			go = fn(k, got, ctx);
		}
		in_scan = nested;
		storage_unlock();
	}
	return ok;
}

uint16_t codeplug_zone_count(void)
{
	if (source == CODEPLUG_NONE) {
		return 0;
	}
	return zone_count > 0 ? zone_count : 1;
}

bool codeplug_zones_stored(void)
{
	return source == CODEPLUG_OPENFW && zone_count > 0;
}

// The virtual zone: every used channel, as many as a zone_t holds
#define ALL_CHANNELS	"All channels"	// the zone there is without stored ones

static void all_channels(zone_t *out)
{
	strncpy(out->name, ALL_CHANNELS, CODEPLUG_NAME_LEN);
	uint16_t top = codeplug_channel_count();
	for (uint16_t n = 1; n <= top && out->count < CODEPLUG_ZONE_MAX; n++) {
		if (source == CODEPLUG_BUILTIN || is_used(n)) {
			out->channels[out->count++] = n;
		}
	}
}

bool codeplug_zone(uint16_t index, zone_t *out)
{
	bool ok = true;
	storage_lock();
	if (index >= codeplug_zone_count()) {
		storage_unlock();
		return false;
	}
	memset(out, 0, sizeof(*out));
	if (zone_count == 0) {
		all_channels(out);
	} else {
		uint8_t r[ZONE_RECORD_80];
		ok = flash_read(ZONE_DATA + zone_slot[index] * zone_record, r, zone_record);
		if (ok) {
			copy_name(out->name, r, ZONE_NAME_LEN);
			for (unsigned i = 0; i < zone_channels && out->count < CODEPLUG_ZONE_MAX; i++) {
				uint16_t n = le16(&r[ZONE_NAME_LEN + 2u * i]);
				if (n == 0) {
					break;
				}
				if (is_used(n)) {
					out->channels[out->count++] = n;	// skip references to empty or broken records
				}
			}
		}
	}
	storage_unlock();
	return ok;
}

bool codeplug_zone_name(uint16_t index, char out[CODEPLUG_NAME_LEN + 1])
{
	uint8_t r[ZONE_NAME_LEN];
	bool ok;
	storage_lock();
	if (index >= codeplug_zone_count()) {
		ok = false;
	} else if (zone_count == 0) {
		strncpy(out, ALL_CHANNELS, CODEPLUG_NAME_LEN + 1);
		ok = true;
	} else {
		ok = flash_read(ZONE_DATA + zone_slot[index] * zone_record, r, sizeof(r));
		if (ok) {
			copy_name(out, r, ZONE_NAME_LEN);
		}
	}
	storage_unlock();
	return ok;
}

#if CONFIG_BT01
uint16_t codeplug_zone_size(uint16_t index)
{
	uint16_t count = 0;
	storage_lock();
	if (index >= codeplug_zone_count()) {
		count = 0;
	} else if (zone_count == 0) {
		for (uint16_t n = 1; n <= codeplug_channel_count() && count < CODEPLUG_ZONE_MAX; n++) {
			count += source == CODEPLUG_BUILTIN || is_used(n) ? 1u : 0u;
		}
	} else {
		uint8_t r[16];	// a few entries a read: the caller's stack is small
		bool end = false;
		for (unsigned i = 0; !end && i < zone_channels && count < CODEPLUG_ZONE_MAX; i += sizeof(r) / 2u) {
			end = !flash_read(ZONE_DATA + zone_slot[index] * zone_record + ZONE_NAME_LEN + 2u * i, r, sizeof(r));
			for (unsigned k = 0; !end && k < sizeof(r) / 2u && i + k < zone_channels; k++) {
				uint16_t n = le16(&r[2u * k]);
				end = n == 0;
				count += !end && is_used(n) && count < CODEPLUG_ZONE_MAX ? 1u : 0u;
			}
		}
	}
	storage_unlock();
	return count;
}
#endif

// --- Editing ---

static const uint8_t zero[32];	// what the bitmaps and the quick keys are cleared with

// A codeplug to edit: the built-in set first becomes a stored one (its channels written, the bitmaps, zones and
// lists that may hold junk from other firmware cleared). Never over another firmware's codeplug (foreign): only
// codeplug_start_new clears that
static bool materialize(void)
{
	if (source == CODEPLUG_OPENFW) {
		return true;
	}
	// An unread bitmap may be what made it look blank: clearing the bitmaps could drop a whole codeplug
	if (source != CODEPLUG_BUILTIN || !storage_ready() || codeplug_foreign() || banks_unread != 0) {
		return false;
	}
	bool ok = true;
	for (unsigned bank = 0; bank < CH_BANKS && ok; bank++) {
		ok = flash_write(bank_bitmap(bank), zero, CH_PER_BANK / 8u);
	}
	ok = ok && flash_write(ZONE_BITMAP, zero, sizeof(zero)) && flash_write(LIST_COUNTS, NULL, LIST_COUNT);
	memset(used, 0, sizeof(used));
	channel_max = 0;
	zone_count = 0;
	zone_channels = 80;
	zone_record = ZONE_RECORD_80;
	source = CODEPLUG_OPENFW;
	for (uint16_t n = 1; n <= builtin_count && ok; n++) {
		channel_t ch;
		builtin_channel(n, &ch);
		ok = codeplug_set_channel(n, &ch);
	}
	if (!ok) {
		index_all();
	}
	return ok;
}

// Also the rest the evidence reads (the callsign and DMR ID, the contacts) and what the radio reads (boot text, quick
// keys), so the codeplug made is a clean one and the next start-up finds it ours
bool codeplug_start_new(void)
{
	_Static_assert(sizeof(zero) >= CODEPLUG_QUICK_KEYS * 2u, "zero clears the quick keys");
	storage_lock();
	bool ok = !codeplug_foreign();	// nothing to clear: the edit makes the codeplug as for a blank flash
	if (!ok && storage_ready()) {
		ok = flash_write(GEN_BASE, NULL, GEN_CLEAR) && flash_write(BOOT_TEXT, NULL, 2u * CODEPLUG_NAME_LEN) &&
		     flash_write(QUICK_KEYS, zero, CODEPLUG_QUICK_KEYS * 2u) &&
		     flash_write(CONTACT_BASE, NULL, CONTACT_COUNT * CONTACT_SIZE) &&
		     // The settings area: keys from before the other firmware (it never wrote there) would come back to
		     // life in a codeplug meant to be clean (docs/spec/codeplug-settings.md 5)
		     flash_write(EE(CODEPLUG_KV_ADDR), NULL, STORAGE_SECTOR);
		ev_bad = 0;	// cleared: ours from now on (a failure re-reads it, materialize)
		banks_unread = 0;	// the owner chose to clear it: materialize writes every bitmap
		ok = ok && materialize();
		if (!ok) {
			index_all();
		}
	}
	storage_unlock();
	return ok;
}

static bool write_bitmap(uint16_t number)
{
	unsigned bank = (number - 1u) / CH_PER_BANK;
	return flash_write(bank_bitmap(bank), &used[bank * (CH_PER_BANK / 8u)], CH_PER_BANK / 8u);
}

uint16_t codeplug_free_channel(void)
{
	uint16_t n;
	storage_lock();
	for (n = 1; n <= CH_MAX && (source == CODEPLUG_BUILTIN ? n <= builtin_count : is_used(n) || !bank_known(n)); n++) {
	}
	storage_unlock();
	return n <= CH_MAX ? n : 0;
}

bool codeplug_set_channel(uint16_t number, const channel_t *ch)
{
	uint8_t r[CH_SIZE];
	if (number < 1 || number > CH_MAX || ch->rx_hz == 0 || ch->tx_hz == 0 || ch->rx_hz >= 1000000000u ||
	    ch->tx_hz >= 1000000000u) {
		return false;
	}
	codeplug_tag_t tag;
	uint8_t action = CODEPLUG_TAG_W_NONE;
	storage_lock();
	// A channel shown may be rewritten in an unknown bank: its in-use bit is set already, the bitmap isn't written
	bool ok = materialize() && (is_used(number) || bank_known(number)) &&
		  flash_read(channel_addr(number), r, sizeof(r));
	if (ok) {
		// The channel's tag follows it, or goes (docs/spec/channel-modes.md 2.4); a tagged kind keeps its safe base
		bool safe;
		action = codeplug_tag_before_write(number, ch, is_used(number), (const char *)&r[CH_NAME], &tag, &safe);
		if (!is_used(number)) {
			blank_channel(r);	// a free slot's bytes aren't ours to keep (another firmware's, or deleted)
		}
		uint8_t base_mode = r[CH_MODE], base_flag4 = r[CH_FLAG4];
		codeplug_openfw_encode(ch, r);
		if (safe) {
			r[CH_MODE] = 1;
			r[CH_FLAG4] |= FLAG4_RX_ONLY;
		} else if (ch->kind != CODEPLUG_KIND_NONE) {
			// The tag that follows says the base record is a channel of its own (flag bit 1). Its mode, receive-only
			// bit and bandwidth are that channel's: ch has the kind's in their place, so they stay as stored
			const uint8_t own = FLAG4_RX_ONLY | FLAG4_25K;
			r[CH_MODE] = base_mode;
			r[CH_FLAG4] = (uint8_t)((r[CH_FLAG4] & ~own) | (base_flag4 & own));
		}
		ok = flash_write(channel_addr(number), r, sizeof(r));
	}
	if (ok && !is_used(number)) {
		set_used(number, true);		// the record first, then its in-use bit
		ok = write_bitmap(number);
		if (!ok) {
			set_used(number, false);
		}
	}
	if (ok) {
		find_max();
		serial++;
	}
	storage_unlock();
	// The record first: a cut between the two leaves a harmless record
	return ok && codeplug_tag_after_write(number, ch, action, &tag);
}

// The power byte as firmware read it before POWER_DIRECT_MIN: spread under 9 levels, one byte per level from 9
static uint8_t power_from_byte_legacy(uint8_t count, uint8_t n)
{
	return count >= 9u ? power_direct(count, n) : power_spread(count, n);
}

codeplug_migrate_t codeplug_power_migrate(uint8_t saved_levels)
{
	uint8_t old = board.power_legacy_count;
	if (board.power_legacy == NULL || old == 0 || board.power_count == 0 || old == board.power_count ||
	    (saved_levels != old && saved_levels != 0u)) {
		return CODEPLUG_MIGRATE_NONE;
	}
	storage_lock();
	uint8_t *buf = storage_buffer_acquire();
	bool ok = buf != NULL;
	bool changed = false;
	uint32_t base = 0;
	bool loaded = false, patched = false;
	// Each sector read once and written once with all its channels: a journaled write per channel would cost two erases
	for (uint16_t n = 1; ok && source == CODEPLUG_OPENFW && n <= channel_max; n++) {
		if (!is_used(n)) {
			continue;
		}
		uint32_t addr = channel_addr(n) + CH_POWER;
		uint32_t sec = addr & ~(uint32_t)(STORAGE_SECTOR - 1u);
		if (!loaded || sec != base) {
			if (patched) {
				ok = storage_sector_write(base, buf);
				changed = changed || ok;
				patched = false;
			}
			base = sec;
			loaded = true;
			ok = ok && flash_read(base, buf, STORAGE_SECTOR);
			if (!ok) {
				break;
			}
		}
		uint8_t b = buf[addr - base];
		if (b == 0) {
			continue;
		}
		uint8_t level = board.power_legacy[power_from_byte_legacy(old, b)];
		if (level >= board.power_count) {
			level = (uint8_t)(board.power_count - 1u);
		}
		if (power_from_byte(b) != level) {
			buf[addr - base] = power_to_byte(level);
			patched = true;
		}
	}
	if (ok && patched) {
		ok = storage_sector_write(base, buf);
		changed = changed || ok;
	}
	if (buf != NULL) {
		storage_buffer_release();
	}
	if (changed) {
		serial++;
	}
	storage_unlock();
	return ok ? CODEPLUG_MIGRATE_DONE : CODEPLUG_MIGRATE_FAILED;
}

bool codeplug_base_copy(uint16_t from, uint16_t to)
{
	uint8_t r[CH_SIZE];
	uint8_t mode, flag4;
	if (source != CODEPLUG_OPENFW || from < 1 || from > CH_MAX || to < 1 || to > CH_MAX || from == to) {
		return false;
	}
	const uint8_t own = FLAG4_RX_ONLY | FLAG4_25K;
	storage_lock();
	bool ok = is_used(from) && is_used(to) && flash_read(channel_addr(from) + CH_MODE, &mode, 1) &&
		  flash_read(channel_addr(from) + CH_FLAG4, &flag4, 1) && flash_read(channel_addr(to), r, sizeof(r));
	if (ok) {
		r[CH_MODE] = mode;
		r[CH_FLAG4] = (uint8_t)((r[CH_FLAG4] & ~own) | (flag4 & own));
		ok = flash_write(channel_addr(to), r, sizeof(r));
	}
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

bool codeplug_delete_channel(uint16_t number)
{
	if (number < 1 || number > CH_MAX) {
		return false;
	}
	storage_lock();
	bool ok = materialize() && bank_known(number);
	if (ok && is_used(number)) {
		set_used(number, false);
		ok = write_bitmap(number);
		if (!ok) {
			set_used(number, true);
		}
	}
	if (ok) {
		find_max();
		serial++;
	}
	storage_unlock();
	// Its tag goes too: a channel written at this number later is a new one. Nothing is written when there is none
	return ok && codeplug_tag_remove(number);
}

static bool write_zone_bitmap(uint8_t slot, bool on)
{
	uint8_t byte;
	uint32_t a = ZONE_BITMAP + slot / 8u;
	if (!flash_read(a, &byte, 1)) {
		return false;
	}
	byte = on ? (uint8_t)(byte | (1u << (slot % 8u))) : (uint8_t)(byte & ~(1u << (slot % 8u)));
	return flash_write(a, &byte, 1);
}

bool codeplug_set_zone(uint16_t index, const zone_t *z)
{
	uint8_t r[ZONE_RECORD_80];
	if (z->count > CODEPLUG_ZONE_MAX || z->name[0] == '\0') {
		return false;
	}
	storage_lock();
	bool ok = materialize();
	// Every channel must exist
	for (uint16_t i = 0; ok && i < z->count; i++) {
		ok = is_used(z->channels[i]);
	}
	// A bank with a read that failed at the index: the virtual zone, or a stored one listing the bank's channels,
	// was read without the ones it hides, and written back would lose them
	if (ok && banks_unread != 0) {
		ok = zone_count > 0;
		if (ok && index < zone_count) {
			ok = flash_read(ZONE_DATA + zone_slot[index] * zone_record, r, zone_record);
			for (unsigned i = 0; ok && i < zone_channels; i++) {
				uint16_t n = le16(&r[ZONE_NAME_LEN + 2u * i]);
				if (n == 0) {
					break;
				}
				ok = n > CH_MAX || bank_known(n);
			}
		}
	}
	// The old 16-channel layout holds at most 16 per zone; switching layouts would need every zone rewritten
	if (ok && zone_channels != 80 && zone_count > 0 && z->count > zone_channels) {
		ok = false;
	}
	uint8_t slot = 0;
	bool append = zone_count == 0 || index >= zone_count;
	if (ok && zone_count == 0) {
		zone_channels = 80;		// a fresh zone table: the 80-channel layout (slot 0's padding selects it)
		zone_record = ZONE_RECORD_80;
	}
	if (ok && append) {
		if (index != zone_count) {
			ok = false;
		}
		bool taken[ZONE_SLOTS] = { false };
		for (uint8_t i = 0; i < zone_count; i++) {
			taken[zone_slot[i]] = true;
		}
		for (slot = 0; slot < ZONE_SLOTS && taken[slot]; slot++) {
		}
		ok = ok && slot < ZONE_SLOTS;
	} else if (ok) {
		slot = zone_slot[index];
	}
	if (ok) {
		memset(r, 0, sizeof(r));
		put_name(r, z->name, ZONE_NAME_LEN);
		for (uint16_t i = 0; i < z->count && i < zone_channels; i++) {
			put16(&r[ZONE_NAME_LEN + 2u * i], z->channels[i]);
		}
		ok = flash_write(ZONE_DATA + slot * zone_record, r, zone_record) && write_zone_bitmap(slot, true);
	}
	if (ok) {
		index_zones();
		for (uint16_t i = 0; i < zone_count; i++) {
			if (zone_slot[i] == slot) {
				zone_written = i;	// an added zone takes the lowest free slot: not always the last index
			}
		}
		serial++;
	}
	storage_unlock();
	return ok;
}

uint16_t codeplug_zone_written(void)
{
	return zone_written;
}

uint16_t codeplug_zone_add_index(void)
{
	// The lowest free slot; zones are indexed in slot order, so the slots before it are zones 0..slot-1
	storage_lock();
	bool taken[ZONE_SLOTS] = { false };
	for (uint8_t i = 0; i < zone_count; i++) {
		taken[zone_slot[i]] = true;
	}
	uint16_t slot = 0;
	while (slot < ZONE_SLOTS && taken[slot]) {
		slot++;
	}
	storage_unlock();
	return slot;
}

uint16_t codeplug_zone_capacity(void)
{
	storage_lock();
	uint16_t n = codeplug_zones_stored() ? zone_channels : CODEPLUG_ZONE_MAX;
	storage_unlock();
	return n;
}

bool codeplug_delete_zone(uint16_t index)
{
	storage_lock();
	bool ok = source == CODEPLUG_OPENFW && index < zone_count && write_zone_bitmap(zone_slot[index], false);
	if (ok) {
		index_zones();
		serial++;
	}
	storage_unlock();
	return ok;
}

void codeplug_radio_name(char out[CODEPLUG_NAME_LEN + 1])
{
	uint8_t b[GEN_NAME_LEN];
	out[0] = '\0';
	storage_lock();
	if (source == CODEPLUG_OPENFW && flash_read(GEN_CALLSIGN, b, sizeof(b))) {
		copy_name(out, b, GEN_NAME_LEN);
	}
	storage_unlock();
}

bool codeplug_quick_keys(uint16_t out[CODEPLUG_QUICK_KEYS])
{
	uint8_t b[CODEPLUG_QUICK_KEYS * 2u];
	storage_lock();
	bool ok = source == CODEPLUG_OPENFW && flash_read(QUICK_KEYS, b, sizeof(b));
	storage_unlock();
	for (unsigned i = 0; i < CODEPLUG_QUICK_KEYS; i++) {
		out[i] = ok ? le16(&b[2u * i]) : 0;
	}
	return ok;
}

bool codeplug_set_quick_keys(const uint16_t in[CODEPLUG_QUICK_KEYS])
{
	uint8_t b[CODEPLUG_QUICK_KEYS * 2u];
	for (unsigned i = 0; i < CODEPLUG_QUICK_KEYS; i++) {
		put16(&b[2u * i], in[i]);
	}
	storage_lock();
	bool ok = materialize() && flash_write(QUICK_KEYS, b, sizeof(b));
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

void codeplug_boot_text(char line1[CODEPLUG_NAME_LEN + 1], char line2[CODEPLUG_NAME_LEN + 1])
{
	uint8_t b[2u * CODEPLUG_NAME_LEN];
	line1[0] = line2[0] = '\0';
	storage_lock();
	if (source == CODEPLUG_OPENFW && flash_read(BOOT_TEXT, b, sizeof(b))) {
		copy_name(line1, b, CODEPLUG_NAME_LEN);
		copy_name(line2, b + CODEPLUG_NAME_LEN, CODEPLUG_NAME_LEN);
	}
	storage_unlock();
}

#if CONFIG_APRS_AFSK
// APRS configuration records (the AX.25 half reads them) (open-firmware-cps.md 7.3.8)
#define APRS_BASE	EE(0x1588u)
#define APRS_SIZE	0x40u
#define APRS_MAGIC	0x4153u	// 0x4152: the older layout, ambiguity one bit lower

static void aprs_path(char *out, const uint8_t *p)
{
	char call[7];
	copy_name(call, p, 6);
	unsigned n = 0;
	while (call[n] != '\0' && call[n] != ' ') {
		n++;
	}
	call[n] = '\0';
	out[0] = '\0';
	if (n == 0) {
		return;
	}
	memcpy(out, call, n);
	if (p[6] >= 1 && p[6] <= 15) {
		out[n++] = '-';
		if (p[6] >= 10) {
			out[n++] = '1';
		}
		out[n++] = (char)('0' + p[6] % 10u);
	}
	out[n] = '\0';
}

bool codeplug_aprs(uint8_t n, codeplug_aprs_t *out)
{
	uint8_t b[APRS_SIZE];
	memset(out, 0, sizeof(*out));
	if (n < 1 || n > CODEPLUG_APRS_CONFIGS) {
		return false;
	}
	storage_lock();
	bool ok = source == CODEPLUG_OPENFW && flash_read(APRS_BASE + (uint32_t)(n - 1u) * APRS_SIZE, b, sizeof(b));
	storage_unlock();
	uint16_t magic = le16(&b[0x3E]);
	if (!ok || b[0] == 0xFF || b[0] == 0x00 || (magic != APRS_MAGIC && magic != APRS_MAGIC - 1u)) {
		return false;
	}
	out->ssid = b[0x08] <= 15 ? b[0x08] : 0;
	aprs_path(out->path[0], &b[0x0F]);
	aprs_path(out->path[1], &b[0x16]);
	out->sym_table = (char)b[0x1D];
	out->sym_code = (char)b[0x1E];
	if (out->sym_code < '!' || out->sym_code > '~') {
		out->sym_table = out->sym_code = 0;
	}
	copy_name(out->comment, &b[0x1F], CODEPLUG_APRS_COMMENT);
	uint8_t amb = magic == APRS_MAGIC ? (uint8_t)(b[0x3D] >> 5) : (uint8_t)((b[0x3D] >> 4) & 7u);
	out->ambiguity = amb <= 4 ? amb : 4;
	if (!freq(&b[0x37], &out->tx_hz)) {
		out->tx_hz = 0;
	}
	return true;
}

// One path entry from "CALL-N" (or "" for none): the callsign space padded, then the SSID
static void put_aprs_path(uint8_t *p, const char *text)
{
	unsigned n = 0;
	memset(p, ' ', 6);
	p[6] = 0;
	while (n < 6 && text[n] != '\0' && text[n] != '-') {
		p[n] = (uint8_t)text[n];
		n++;
	}
	if (text[n] == '-') {
		unsigned ssid = 0;
		for (const char *d = &text[n + 1u]; *d >= '0' && *d <= '9'; d++) {
			ssid = ssid * 10u + (unsigned)(*d - '0');
		}
		p[6] = ssid <= 15 ? (uint8_t)ssid : 0;
	}
}

// Rewrite len bytes at off of configuration n's record, after checking it holds a configuration
static bool aprs_patch(uint8_t n, uint8_t off, const uint8_t *bytes, uint8_t len)
{
	uint8_t b[APRS_SIZE];
	if (n < 1 || n > CODEPLUG_APRS_CONFIGS) {
		return false;
	}
	uint32_t addr = APRS_BASE + (uint32_t)(n - 1u) * APRS_SIZE;
	storage_lock();
	bool ok = source == CODEPLUG_OPENFW && flash_read(addr, b, sizeof(b));
	uint16_t magic = le16(&b[0x3E]);
	ok = ok && b[0] != 0xFF && b[0] != 0x00 && (magic == APRS_MAGIC || magic == APRS_MAGIC - 1u) &&
	     flash_write(addr + off, bytes, len);
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

bool codeplug_set_aprs_path(uint8_t n, const char *path1, const char *path2)
{
	uint8_t p[14];
	put_aprs_path(&p[0], path1);
	put_aprs_path(&p[7], path2);
	return aprs_patch(n, 0x0Fu, p, sizeof(p));
}

bool codeplug_set_aprs_ssid(uint8_t n, uint8_t ssid)
{
	return ssid <= 15 && aprs_patch(n, 0x08u, &ssid, 1);
}

bool codeplug_set_aprs_freq(uint8_t n, uint32_t hz)
{
	uint8_t f[4];
	put_freq(f, hz);
	return aprs_patch(n, 0x37u, f, sizeof(f));
}
#endif

bool codeplug_set_radio_name(const char *name)
{
	uint8_t b[GEN_NAME_LEN];
	put_name(b, name, GEN_NAME_LEN);
	storage_lock();
	bool ok = materialize() && flash_write(GEN_CALLSIGN, b, sizeof(b));
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

bool codeplug_set_boot_text(const char *line1, const char *line2)
{
	uint8_t b[2u * CODEPLUG_NAME_LEN];
	put_name(b, line1, CODEPLUG_NAME_LEN);
	put_name(b + CODEPLUG_NAME_LEN, line2, CODEPLUG_NAME_LEN);
	storage_lock();
	bool ok = materialize() && flash_write(BOOT_TEXT, b, sizeof(b));
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

#if CONFIG_DMR
// DMR ID or talkgroup: 8 BCD digits, bytes in reading order; 0 if malformed or out of the 24-bit range
static uint32_t bcd_id(const uint8_t *p)
{
	uint32_t word = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
	uint32_t v;
	if (!bcd(word, 8, &v) || v > 0xFFFFFFu) {
		return 0;
	}
	return v;
}

static void put_bcd_id(uint8_t *p, uint32_t id)
{
	uint32_t w = to_bcd(id, 8);
	p[0] = (uint8_t)(w >> 24);
	p[1] = (uint8_t)(w >> 16);
	p[2] = (uint8_t)(w >> 8);
	p[3] = (uint8_t)w;
}

uint32_t codeplug_dmr_id(void)
{
	uint8_t b[4];
	uint32_t id = 0;
	storage_lock();
	if (source == CODEPLUG_OPENFW && flash_read(GEN_DMR_ID, b, sizeof(b))) {
		id = bcd_id(b);
	}
	storage_unlock();
	return id;
}

bool codeplug_set_dmr_id(uint32_t id)
{
	uint8_t b[4];
	if (id > 0xFFFFFFu) {
		return false;
	}
	if (id == 0) {
		memset(b, 0xFF, sizeof(b));
	} else {
		put_bcd_id(b, id);
	}
	storage_lock();
	bool ok = materialize() && flash_write(GEN_DMR_ID, b, sizeof(b));
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

// --- Contact scope (docs/spec/codeplug-native.md 2.1) ---
// What scopes need of the systems, half a byte each: their modes, 0 for a system that doesn't exist. systems_read()
// fills it in one walk of the settings area when codeplug_kv_serial() has moved, so a scan never reads the area per
// contact. Every function here that decodes contacts calls it first, not contact_decode: the walk needs some 200 bytes of
// stack, too many below a scan on the UI's (the two readers are noinline to stay out of its way). Under storage_lock
static uint8_t sys_modes[CONTACT_SCOPE_SYSTEMS / 2u];
static uint8_t sys_serial;
static bool sys_read;

static uint8_t systype_modes(uint8_t type)
{
	switch (type) {
	case 0x00:
	case 0xFF:
		return 0;		// no system
	case CODEPLUG_SYSTYPE_DMR_TRUNK:
	case CODEPLUG_SYSTYPE_DMR_AES:
		return CONTACT_SCOPE_DMR;
	case CODEPLUG_SYSTYPE_P25_TRUNK:
		return CONTACT_SCOPE_P25;
	case CODEPLUG_SYSTYPE_NXDN:
		return CONTACT_SCOPE_NXDN;
	default:
		return CONTACT_SCOPE_ALL;	// a type of a later version: its mode isn't known, so nothing is ruled out
	}
}

static void systems_read(void)
{
	storage_lock();
	uint8_t serial_now = codeplug_kv_serial();
	if (!sys_read || serial_now != sys_serial) {
		static codeplug_kv_cursor_t c;	// static, as the lock allows: less stack
		uint16_t key;
		uint8_t type;
		int len;
		memset(sys_modes, 0, sizeof(sys_modes));
		codeplug_kv_begin(&c, CODEPLUG_KEY_SYSTEM, CODEPLUG_KEY_SYSTEM + CONTACT_SCOPE_SYSTEMS - 1u);
		while ((len = codeplug_kv_next(&c, &key, &type, 1)) >= 0) {
			if (len >= (int)CODEPLUG_SYS_HDR) {
				unsigned i = key - CODEPLUG_KEY_SYSTEM;
				sys_modes[i / 2u] |= (uint8_t)(systype_modes(type) << (4u * (i & 1u)));
			}
		}
		sys_serial = serial_now;
		sys_read = true;
	}
	storage_unlock();
}

// After systems_read(): the modes of a scope value, 0 when it is no scope: 0x00, 0xFF, a reserved value or a system that
// doesn't exist
static uint8_t scope_modes(uint8_t scope)
{
	if (scope <= CONTACT_SCOPE_ALL) {
		return scope;
	}
	if (scope < CONTACT_SCOPE_SYSTEM || scope >= CONTACT_SCOPE_SYSTEM + CONTACT_SCOPE_SYSTEMS) {
		return 0;
	}
	unsigned n = scope - CONTACT_SCOPE_SYSTEM;
	return (sys_modes[n / 2u] >> (4u * (n & 1u))) & 0x0Fu;
}

uint8_t codeplug_scope_modes(uint8_t scope)
{
	storage_lock();		// from the check of the table to its use
	systems_read();
	uint8_t m = scope_modes(scope);
	storage_unlock();
	return m != 0 ? m : CONTACT_SCOPE_ALL;
}

// The check ties the scope to its contact: a tool that rebuilds the contacts can leave the two bytes in the old slot
static uint8_t scope_check(const uint8_t *r)
{
	return (uint8_t)storage_crc32(0, &r[0x10], 6);	// the ID, the call type and the scope as stored
}

// A record's scope, 0 when it has none that counts
static uint8_t scope_read(const uint8_t *r)
{
	uint8_t s = r[0x15];
	return s != 0 && s != 0xFF && r[0x16] == scope_check(r) && scope_modes(s) != 0 ? s : 0;
}

// One contact record decoded; false for an empty or unusable slot
static bool contact_decode(const uint8_t *r, contact_t *out)
{
	if (r[0] == 0xFF || r[0x14] > CONTACT_ALL_CALL) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	copy_name(out->name, r, CODEPLUG_NAME_LEN);
	out->type = r[0x14];
	out->id = out->type == CONTACT_ALL_CALL ? 0xFFFFFFu : bcd_id(&r[0x10]);
	if (out->id == 0) {
		return false;
	}
	if (r[0x17] != 0xFF && (r[0x17] & 0x01u) == 0) {
		out->timeslot = (r[0x17] & 0x02u) ? 2 : 1;	// whatever the scope says: a wrong one must not change a call
	}
	out->scope = scope_read(r);
	return true;
}

// The contacts are read on the built-in set too: the first contact saved from the keypad (a new or a sanitized radio)
// needs its free slot and duplicate check, and a contact the CPS stored beside no channels is still there. Not
// another firmware's: codeplug_start_new clears them before the first edit
static bool contacts_shown(void)
{
	return source == CODEPLUG_OPENFW || (source == CODEPLUG_BUILTIN && !codeplug_foreign());
}

static __attribute__((noinline)) bool contact_read(uint16_t index, contact_t *out)
{
	uint8_t r[CONTACT_SIZE];
	storage_lock();
	bool ok = contacts_shown() && index >= 1 && index <= CODEPLUG_CONTACTS_MAX &&
		  flash_read(CONTACT_BASE + (index - 1u) * CONTACT_SIZE, r, sizeof(r)) && contact_decode(r, out);
	storage_unlock();
	return ok;
}

bool codeplug_contact(uint16_t index, contact_t *out)
{
	systems_read();
	return contact_read(index, out);
}

static __attribute__((noinline)) bool contacts_scan(codeplug_contact_fn fn, void *ctx)
{
	if (source == CODEPLUG_BUILTIN && codeplug_foreign()) {
		// Another firmware's contacts: none shown, every slot free (the first edit clears them)
		for (uint16_t index = 1; index <= CODEPLUG_CONTACTS_MAX && fn(index, NULL, ctx); index++) {
		}
		return true;
	}
	if (!contacts_shown()) {
		return false;
	}
	contact_t c;
	bool ok = true, go = true;
	// The lock is taken per read, so the radio task's own reads wait for one block's callbacks at most
	for (unsigned first = 0; first < CODEPLUG_CONTACTS_MAX && ok && go; first += CONTACTS_PER_READ) {
		unsigned n = CODEPLUG_CONTACTS_MAX - first < CONTACTS_PER_READ ? CODEPLUG_CONTACTS_MAX - first
									  : CONTACTS_PER_READ;
		storage_lock();
		bool nested = in_scan;
		in_scan = true;
		ok = nested || flash_read(CONTACT_BASE + first * CONTACT_SIZE, scan_blk, n * CONTACT_SIZE);
		for (unsigned i = 0; i < n && ok && go; i++) {
			uint16_t index = (uint16_t)(first + i + 1u);
			bool have = nested ? contact_read(index, &c) : contact_decode(&scan_blk[i * CONTACT_SIZE], &c);
			go = fn(index, have ? &c : NULL, ctx);
		}
		in_scan = nested;
		storage_unlock();
	}
	return ok;
}

bool codeplug_contacts_each(codeplug_contact_fn fn, void *ctx)
{
	systems_read();
	return contacts_scan(fn, ctx);
}

bool codeplug_set_contact(uint16_t index, const contact_t *c)
{
	uint8_t r[CONTACT_SIZE];
	if (index < 1 || index > CODEPLUG_CONTACTS_MAX || c->type > CONTACT_ALL_CALL || c->name[0] == '\0' ||
	    (c->type != CONTACT_ALL_CALL && (c->id == 0 || c->id > 0xFFFFFFu)) || c->timeslot > 2) {
		return false;
	}
	put_name(r, c->name, CODEPLUG_NAME_LEN);
	put_bcd_id(&r[0x10], c->type == CONTACT_ALL_CALL ? 0xFFFFFFu : c->id);
	r[0x14] = c->type;
	// Only DMR has timeslots: a contact for other modes stores no override
	uint8_t ts = codeplug_scope_modes(c->scope) & CONTACT_SCOPE_DMR ? c->timeslot : 0;
	r[0x17] = ts == 0 ? 0x01u : (uint8_t)((ts - 1u) << 1);
	uint32_t at = CONTACT_BASE + (index - 1u) * CONTACT_SIZE;
	uint8_t old[CONTACT_SIZE];
	storage_lock();
	bool ok = materialize() && flash_read(at, old, sizeof(old));
	if (ok && old[0] != 0xFF && memcmp(&old[0x10], &r[0x10], 5) == 0 && scope_read(old) == c->scope) {
		// The same contact and scope: both bytes stay as they are, one that doesn't count too (a system may return)
		r[0x15] = old[0x15];
		r[0x16] = old[0x16];
	} else {
		r[0x15] = scope_modes(c->scope) != 0 && c->scope != CONTACT_SCOPE_ALL ? c->scope : 0;
		r[0x16] = r[0x15] != 0 ? scope_check(r) : 0;
	}
	ok = ok && flash_write(at, r, sizeof(r));
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

bool codeplug_delete_contact(uint16_t index)
{
	uint8_t r[CONTACT_SIZE];
	if (index < 1 || index > CODEPLUG_CONTACTS_MAX) {
		return false;
	}
	memset(r, 0xFF, sizeof(r));
	storage_lock();
	bool ok = materialize() && flash_write(CONTACT_BASE + (index - 1u) * CONTACT_SIZE, r, sizeof(r));
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

bool codeplug_listen_list(uint16_t index, listen_list_t *out)
{
	uint8_t n;
	uint8_t r[LIST_SIZE];
	storage_lock();
	bool ok = source == CODEPLUG_OPENFW && index >= 1 && index <= CODEPLUG_LISTS_MAX &&
		  flash_read(LIST_COUNTS + (index - 1u), &n, 1) && n != 0 && n != 0xFF &&
		  flash_read(LIST_BASE + (index - 1u) * LIST_SIZE, r, sizeof(r));
	storage_unlock();
	if (!ok) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	copy_name(out->name, r, CODEPLUG_NAME_LEN);
	unsigned members = n - 1u;
	if (members > CODEPLUG_LIST_LEN) {
		members = CODEPLUG_LIST_LEN;
	}
	for (unsigned i = 0; i < members; i++) {
		uint16_t c = le16(&r[ZONE_NAME_LEN + 2u * i]);
		if (c == 0 || c > CODEPLUG_CONTACTS_MAX) {
			break;
		}
		out->contacts[out->count++] = c;
	}
	return true;
}

bool codeplug_set_listen_list(uint16_t index, const listen_list_t *l)
{
	uint8_t r[LIST_SIZE];
	if (index < 1 || index > CODEPLUG_LISTS_MAX || l->count > CODEPLUG_LIST_LEN || l->name[0] == '\0') {
		return false;
	}
	memset(r, 0, sizeof(r));
	put_name(r, l->name, CODEPLUG_NAME_LEN);
	for (unsigned i = 0; i < l->count; i++) {
		if (l->contacts[i] == 0 || l->contacts[i] > CODEPLUG_CONTACTS_MAX) {
			return false;
		}
		put16(&r[ZONE_NAME_LEN + 2u * i], l->contacts[i]);
	}
	uint8_t n = (uint8_t)(l->count + 1u);
	storage_lock();
	// The record first, then the count that makes it visible
	bool ok = materialize() && flash_write(LIST_BASE + (index - 1u) * LIST_SIZE, r, sizeof(r)) &&
		  flash_write(LIST_COUNTS + (index - 1u), &n, 1);
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

bool codeplug_delete_listen_list(uint16_t index)
{
	uint8_t n = 0;
	if (index < 1 || index > CODEPLUG_LISTS_MAX) {
		return false;
	}
	storage_lock();
	bool ok = materialize() && flash_write(LIST_COUNTS + (index - 1u), &n, 1);
	if (ok) {
		serial++;
	}
	storage_unlock();
	return ok;
}

typedef struct {
	uint32_t id;
	bool group;
	contact_t *out;
	uint16_t index;
} find_t;

static bool find_one(uint16_t index, const contact_t *c, void *ctx)
{
	find_t *f = ctx;
	if (c == NULL || c->id != f->id || (c->type == CONTACT_PRIVATE) == f->group) {
		return true;
	}
	if (f->out != NULL) {
		*f->out = *c;
	}
	f->index = index;
	return false;
}

uint16_t codeplug_contact_find_index(uint32_t id, bool group, contact_t *out)
{
	if (id == 0 || id > 0xFFFFFFu) {
		return 0;
	}
	// Locked like every other reader: the radio task and the UI task both search, and an edit may be writing
	find_t f = { .id = id, .group = group, .out = out };
	codeplug_contacts_each(find_one, &f);
	return f.index;
}

bool codeplug_contact_find(uint32_t id, bool group, contact_t *out)
{
	return codeplug_contact_find_index(id, group, out) != 0;
}

// The searches that weigh several contacts with one ID: the best rank, the lowest slot of equal ones
typedef struct {
	uint32_t id;
	contact_t *out;
	uint16_t index;
	bool group;
	uint8_t best;		// the rank of the one found, 0 none yet
	uint8_t mode;		// 0: a call's target, by its timeslot override (always without CONFIG_CONTACT_SCOPE)
	uint8_t system;
} rank_t;

static bool rank_one(uint16_t index, const contact_t *c, void *ctx)
{
	rank_t *f = ctx;
	if (c == NULL || c->id != f->id || (c->type == CONTACT_PRIVATE) == f->group) {
		return true;
	}
	uint8_t rank, top;
	if (!CONFIG_CONTACT_SCOPE || f->mode == 0) {
		rank = c->timeslot != 0 ? 2 : 1;
		top = 2;
	} else {
		rank = c->name[0] != '\0' ? codeplug_scope_rank(c->scope, f->mode, f->system) : 0;
		top = 3;
	}
	if (rank > f->best) {
		f->best = rank;
		f->index = index;
		if (f->out != NULL) {
			*f->out = *c;
		}
	}
	return f->best < top;
}

// False when the contacts couldn't be read to the end of the search
static bool rank_find(rank_t *f)
{
	if (f->id == 0 || f->id > 0xFFFFFFu) {
		return true;
	}
	systems_read();
	return contacts_scan(rank_one, f);
}

uint16_t codeplug_contact_find_target(uint32_t id, bool group, contact_t *out)
{
	rank_t f = { .id = id, .group = group, .out = out };
	return rank_find(&f) ? f.index : 0;	// half a search may have missed the one with an override
}

#if CONFIG_CONTACT_SCOPE
bool codeplug_contact_find_name(uint32_t id, bool group, uint8_t mode, uint8_t system, contact_t *out)
{
	rank_t f = { .id = id, .group = group, .out = out, .mode = mode, .system = system };
	rank_find(&f);
	return f.index != 0;
}
#endif

// A stored hang time in ms. A byte above 131 is more than the field holds: the longest time, not what is left of it
static uint16_t hang_ms(uint8_t v)
{
	uint32_t ms = v * GEN_HANG_UNIT_MS;
	return (uint16_t)(ms > UINT16_MAX ? UINT16_MAX : ms);
}

bool codeplug_dmr_settings(codeplug_dmr_settings_t *out)
{
	uint8_t g[0x1A];

	memset(out, 0, sizeof(*out));
	if (source != CODEPLUG_OPENFW || !flash_read(GEN_BASE, g, sizeof(g))) {
		return false;
	}
	unsigned n = 0;
	while (n < CODEPLUG_RADIO_NAME_LEN && g[n] >= 0x20 && g[n] < 0x7F) {
		out->radio_name[n] = (char)g[n];
		n++;
	}
	while (n > 0 && out->radio_name[n - 1] == ' ') {
		n--;
	}
	out->radio_name[n] = '\0';
	if (g[GEN_GROUP_HANG] != 0xFF) {
		out->group_hang_ms = hang_ms(g[GEN_GROUP_HANG]);
	}
	if (g[GEN_PRIV_HANG] != 0xFF) {
		out->private_hang_ms = hang_ms(g[GEN_PRIV_HANG]);
	}
	return true;
}
#endif

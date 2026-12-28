// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 in the codeplug (core/p25/p25_codeplug.c, docs/spec/p25-codeplug.md) on a simulated NOR flash: the shared vectors
// (tests/vectors/channel-modes.txt, also read by the Codeplug Editor's tests), defaults, zeroed and short blocks, a
// conventional channel's set-up from its tag, the radio-wide record and its record; with CONFIG_P25_TRUNK a trunked
// system with several sites, its control channels in hunt order, the identifier plan and the fallback
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "codeplug/codeplug_tag.h"
#include "codeplug/codeplug_records.h"
#include "p25/p25_codeplug.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// Another task's key write at the write_at-th lock from now (0: none)
static unsigned write_at;
void storage_lock(void)
{
	if (write_at != 0 && --write_at == 0) {
		static uint32_t v;
		(void)codeplug_kv_set_u32(CODEPLUG_KEY_ARS_SERVER, ++v);
	}
}
void storage_unlock(void) {}

// The board's air interface (core/radio/radio_p25.c in the firmware): whether the radio runs kind 2 here
static bool fits;
bool radio_p25_fits(void) { return fits; }

#define FLASH_SIZE	0x200000u

static const hal_flash_map_t map = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};

static band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 900000000, true } };

const board_t board = { .name = "test", .bands = bands, .band_count = 2, .power_count = 9, .flash = &sim_flash };

static void fresh(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	codeplug_init();
}

static int unhex(const char *s, uint8_t *out, int max)
{
	if (strcmp(s, "-") == 0) {
		return 0;
	}
	int n = 0;
	while (s[0] != '\0' && s[1] != '\0' && n < max) {
		char b[3] = { s[0], s[1], 0 };
		out[n++] = (uint8_t)strtoul(b, NULL, 16);
		s += 2;
	}
	return n;
}

static uint32_t h(const char *s) { return (uint32_t)strtoul(s, NULL, 16); }

// The shared vectors, each kind against the codec
static void test_vectors(void)
{
	FILE *f = fopen("../vectors/channel-modes.txt", "r");
	CHECK(f != NULL);
	if (f == NULL) {
		return;
	}
	char line[256];
	int counted = 0;
	while (fgets(line, sizeof line, f) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '#' || line[0] == '\0') {
			continue;
		}
		char *w[10] = { 0 };
		int n = 0;
		char *rest = NULL;
		for (char *p = strtok_r(line, " ", &rest); p != NULL && n < 10; p = strtok_r(NULL, " ", &rest)) {
			w[n++] = p;
		}
		uint8_t b[64];
		if (strcmp(w[0], "check") == 0) {
			// the name is the rest of the line, rebuilt from its words
			char name[CODEPLUG_NAME_LEN + 1] = "";
			for (int i = 2; i < n; i++) {
				if (i > 2) {
					strcat(name, " ");
				}
				strcat(name, w[i]);
			}
			CHECK(codeplug_name_check(name) == h(w[1]));
		} else if (strcmp(w[0], "p25conv") == 0) {
			p25_conv_t c;
			p25_conv_decode(b, unhex(w[1], b, sizeof b), &c);
			CHECK(c.rx_nac == h(w[2]) && c.tx_nac == h(w[3]) && c.squelch == h(w[4]));
		} else if (strcmp(w[0], "p25enc") == 0) {
			p25_conv_t c = { (uint16_t)h(w[1]), (uint16_t)h(w[2]), (uint8_t)h(w[3]) };
			uint8_t e[P25_CP_CONV_LEN];
			p25_conv_encode(&c, e);
			CHECK(unhex(w[4], b, sizeof b) == P25_CP_CONV_LEN && memcmp(e, b, P25_CP_CONV_LEN) == 0);
		} else if (strcmp(w[0], "p25unit") == 0) {
			int len = unhex(w[1], b, sizeof b);
			CHECK(p25_unit_id_decode(b, len == 0 ? -1 : len, h(w[2])) == h(w[3]));
#if CONFIG_P25_TRUNK
		} else if (strcmp(w[0], "p25tsys") == 0) {
			p25_tsys_t s;
			uint16_t legacy = p25_tsys_decode(b, unhex(w[1], b, sizeof b), &s);
			CHECK(s.wacn == h(w[2]) && s.sysid == h(w[3]) && legacy == h(w[4]) && s.options == h(w[5]) &&
			      s.hold_s == h(w[6]) && (uint8_t)s.roam_dbm == h(w[7]));
		} else if (strcmp(w[0], "p25iden") == 0) {
			p25_iden_t i;
			int len = unhex(w[1], b, sizeof b);
			p25_iden_decode(b, len, &i);
			CHECK(i.base_hz == h(w[2]) && i.spacing_hz == h(w[3]) && (uint32_t)i.tx_offset_hz == h(w[4]) &&
			      i.bw_hz == h(w[5]) && i.type == h(w[6]) && i.slots == h(w[7]));
			if (len == (int)P25_CP_IDEN_LEN && b[17] != 0) {
				uint8_t e[P25_CP_IDEN_LEN];
				p25_iden_encode(&i, e);
				CHECK(memcmp(e, b, P25_CP_IDEN_LEN) == 0);
			}
#endif
		} else {
			continue;
		}
		counted++;
	}
	fclose(f);
	CHECK(counted >= 30);
}

static channel_t make(const char *name, uint32_t rx, uint32_t tx)
{
	channel_t c;
	memset(&c, 0, sizeof c);
	strncpy(c.name, name, CODEPLUG_NAME_LEN);
	c.rx_hz = rx;
	c.tx_hz = tx;
	c.mode = RADIO_MODE_DMR;
	c.rx_only = true;
	c.power = CODEPLUG_POWER_DEFAULT;
	c.color_code = 1;
	c.timeslot = 1;
	c.system = CODEPLUG_SYSTEM_NONE;
	return c;
}

static void test_conv_load(void)
{
	fresh();
	CHECK(codeplug_set_dmr_id(1234567));
	channel_t c = make("P25 Ops", 453100000, 458100000);
	CHECK(codeplug_set_channel(10, &c));
	p25_conv_t pc = { 0x34, 0x293, P25_SQUELCH_SELECTIVE };
	uint8_t blk[P25_CP_CONV_LEN];
	p25_conv_encode(&pc, blk);
	codeplug_tag_t t = { .kind = CODEPLUG_KIND_P25, .system = CODEPLUG_SYSTEM_NONE, .flags = CODEPLUG_TAG_TX };
	CHECK(codeplug_tag_write(10, "P25 Ops", &t, blk, sizeof blk));
	CHECK(codeplug_channel(10, &c) && c.kind == CODEPLUG_KIND_P25 && !c.rx_only);
	// Run where the board's air interface carries P25, parked elsewhere, whatever the codec says
	fits = false;
	CHECK(!codeplug_kind_built(CODEPLUG_KIND_P25) && strcmp(codeplug_kind_name(c.kind), "P25") == 0);
	fits = true;
	CHECK(codeplug_kind_built(CODEPLUG_KIND_P25));
	p25_conv_t only;
	CHECK(p25_conv_params(10, &c, &only) && only.rx_nac == 0x34 && only.squelch == P25_SQUELCH_SELECTIVE);

	p25_conv_cfg_t cfg;
	CHECK(p25_conv_load(10, &c, &cfg));
	CHECK(cfg.conv.rx_nac == 0x34 && cfg.conv.tx_nac == 0x293 && cfg.conv.squelch == P25_SQUELCH_SELECTIVE);
	CHECK(cfg.unit_id == 1234567 && cfg.target == P25_CP_TG_DEFAULT && !cfg.target_unit && !cfg.talkaround);
	// The radio-wide unit ID, then the channel's own
	uint8_t u[4] = { 0x40, 0xE2, 0x01, 0x00 };	// 123456
	CHECK(p25_radio_unit_id(3101276) == 3101276);
	CHECK(codeplug_kv_set((uint16_t)(CODEPLUG_KEY_MODE_SET + CODEPLUG_KIND_P25), u, 4));
	CHECK(p25_conv_load(10, &c, &cfg) && cfg.unit_id == 123456);
	CHECK(p25_radio_unit_id(3101276) == 123456);
	c.dmr_id = 7654321;
	c.dmo = true;
	CHECK(p25_conv_load(10, &c, &cfg) && cfg.unit_id == 7654321 && cfg.talkaround);

	// A tag without a block: the defaults, receive only
	c = make("Zeroed", 453200000, 453200000);
	CHECK(codeplug_set_channel(11, &c));
	t.flags = 0;
	CHECK(codeplug_tag_write(11, "Zeroed", &t, NULL, 0));
	CHECK(codeplug_channel(11, &c) && c.kind == CODEPLUG_KIND_P25 && c.rx_only);
	CHECK(p25_conv_load(11, &c, &cfg) && cfg.conv.rx_nac == P25_NAC_DEFAULT && cfg.conv.tx_nac == P25_NAC_DEFAULT &&
	      cfg.conv.squelch == P25_SQUELCH_NORMAL && cfg.talkaround);
	// Another kind's channel, or a plain one: no set-up
	channel_t plain = make("Plain", 453300000, 453300000);
	CHECK(codeplug_set_channel(12, &plain) && codeplug_channel(12, &plain) && !p25_conv_load(12, &plain, &cfg));
	CHECK(!p25_conv_params(12, &plain, &only));
}

// A P25 channel written from the radio (2.3): the safe stand-in first, then a new tag; an edit after lets it follow
static void test_conv_save(void)
{
	fresh();
	channel_t c = make("Save", 453100000, 458100000);
	c.mode = RADIO_MODE_P25;	// as the radio core runs it
	c.rx_only = false;
	c.contact = 0;
	p25_conv_t pc = { 0x2A0, 0x2A1, P25_SQUELCH_SELECTIVE };
	// Over a plain channel with a stale tag of another kind at the number: the tag is replaced
	channel_t old = make("Old", 453100000, 453100000);
	CHECK(codeplug_set_channel(30, &old));
	codeplug_tag_t t = { .kind = 0x77, .system = CODEPLUG_SYSTEM_NONE, .flags = CODEPLUG_TAG_TX };
	CHECK(codeplug_tag_write(30, "Old", &t, NULL, 0));
	CHECK(p25_conv_save(30, &c, &pc));
	channel_t r;
	CHECK(codeplug_channel(30, &r) && r.kind == CODEPLUG_KIND_P25 && !r.rx_only && r.mode == RADIO_MODE_DMR);
	codeplug_tag_t rt;
	CHECK(codeplug_tag_read(30, &rt) && rt.kind == CODEPLUG_KIND_P25 && rt.system == CODEPLUG_SYSTEM_NONE &&
	      (rt.flags & CODEPLUG_TAG_TX) != 0 && (rt.flags & CODEPLUG_TAG_BASE_OWN) == 0);
	p25_conv_t back;
	CHECK(p25_conv_params(30, &r, &back) && back.rx_nac == 0x2A0 && back.tx_nac == 0x2A1 &&
	      back.squelch == P25_SQUELCH_SELECTIVE);
	// The record underneath is the stand-in: a reader that knows no tags sees DMR, receive only
	codeplug_tag_remove(30);
	CHECK(codeplug_channel(30, &r) && r.kind == CODEPLUG_KIND_NONE && r.mode == RADIO_MODE_DMR && r.rx_only);
	CHECK(p25_conv_save(30, &c, &pc) && codeplug_channel(30, &r) && r.kind == CODEPLUG_KIND_P25);
	// Renamed from the radio: the tag follows, its block kept
	strcpy(r.name, "Saved");
	r.rx_only = true;
	CHECK(codeplug_set_channel(30, &r) && codeplug_channel(30, &r) && r.kind == CODEPLUG_KIND_P25 && r.rx_only);
	CHECK(p25_conv_params(30, &r, &back) && back.rx_nac == 0x2A0);
	// Receive only from the radio: the tag says so
	c.rx_only = true;
	CHECK(p25_conv_save(31, &c, &pc) && codeplug_channel(31, &r) && r.kind == CODEPLUG_KIND_P25 && r.rx_only);
	// The block edited on a channel that is P25 already (the channel editor's NAC): the tag keeps its system, its
	// fallback, its other flags and what its block holds after this firmware's; transmit allowed from the channel
	uint8_t longer[P25_CP_CONV_LEN + 3];
	uint8_t raw[sizeof longer + CODEPLUG_TAG_HEAD_MAX];
	p25_conv_encode(&pc, longer);
	memcpy(&longer[P25_CP_CONV_LEN], "\xA1\xA2\xA3", 3);
	channel_t base = make("Keep", 453100000, 458100000);
	CHECK(codeplug_set_channel(33, &base));
	codeplug_tag_t kt = { .kind = CODEPLUG_KIND_P25, .system = 2, .fb_chan = 30, .fb_check = 0x1234,
			      .flags = CODEPLUG_TAG_FALLBACK | 0x40u };
	CHECK(codeplug_tag_write(33, "Keep", &kt, longer, sizeof longer));
	CHECK(codeplug_channel(33, &r) && r.kind == CODEPLUG_KIND_P25 && r.system == 2 && r.rx_only);
	strcpy(r.name, "Kept");
	r.rx_only = false;
	r.mode = RADIO_MODE_P25;
	p25_conv_t ed = { 0x123, 0x124, P25_SQUELCH_NORMAL };
	CHECK(p25_conv_save(33, &r, &ed));
	CHECK(codeplug_channel(33, &r) && r.kind == CODEPLUG_KIND_P25 && r.system == 2 && !r.rx_only &&
	      r.mode == RADIO_MODE_DMR && strcmp(r.name, "Kept") == 0);
	CHECK(codeplug_tag_read(33, &rt) && rt.flags == (CODEPLUG_TAG_FALLBACK | CODEPLUG_TAG_TX | 0x40u) &&
	      rt.fb_chan == 30 && rt.fb_check == 0x1234 && rt.len == CODEPLUG_TAG_HEAD_MAX + sizeof longer);
	CHECK(p25_conv_params(33, &r, &back) && back.rx_nac == 0x123 && back.tx_nac == 0x124 &&
	      back.squelch == P25_SQUELCH_NORMAL);
	CHECK(codeplug_tag_params(33, &r, raw, sizeof longer) == (int)sizeof longer &&
	      memcmp(&raw[P25_CP_CONV_LEN], "\xA1\xA2\xA3", 3) == 0);
	// A mixed channel: its record is an FM channel of its own (wide, transmitting), its tag the P25 side (receive
	// only). The NAC edited on the radio, which holds the channel as it runs (P25, narrow, the tag's receive only):
	// the FM side stays as stored, and so does the tag's flag that says the record is its own
	channel_t fm = make("Mixed", 453200000, 458200000);
	fm.mode = RADIO_MODE_FM;
	fm.bw = RADIO_BW_25K;
	fm.rx_only = false;
	CHECK(codeplug_set_channel(34, &fm));
	codeplug_tag_t mt = { .kind = CODEPLUG_KIND_P25, .flags = CODEPLUG_TAG_BASE_OWN };
	p25_conv_encode(&pc, longer);
	CHECK(codeplug_tag_write(34, "Mixed", &mt, longer, P25_CP_CONV_LEN));
	CHECK(codeplug_channel(34, &r) && r.kind == CODEPLUG_KIND_P25 && r.rx_only && r.mode == RADIO_MODE_FM &&
	      r.bw == RADIO_BW_25K);
	r.mode = RADIO_MODE_P25;
	r.bw = RADIO_BW_12K5;
	CHECK(p25_conv_save(34, &r, &ed));
	CHECK(codeplug_channel(34, &r) && r.kind == CODEPLUG_KIND_P25 && r.rx_only && r.mode == RADIO_MODE_FM &&
	      r.bw == RADIO_BW_25K && r.tx_hz == 458200000);
	CHECK(codeplug_tag_read(34, &rt) && rt.flags == CODEPLUG_TAG_BASE_OWN);
	CHECK(p25_conv_params(34, &r, &back) && back.rx_nac == 0x123 && back.tx_nac == 0x124);
	CHECK(codeplug_tag_remove(34) && codeplug_channel(34, &r) && r.kind == CODEPLUG_KIND_NONE && !r.rx_only &&
	      r.mode == RADIO_MODE_FM && r.bw == RADIO_BW_25K);
}

#if CONFIG_P25_TRUNK
static void put(uint16_t key, const uint8_t *head, unsigned hlen, const uint8_t *body, unsigned blen)
{
	uint8_t v[96];
	memcpy(v, head, hlen);
	memcpy(&v[hlen], body, blen);
	CHECK(codeplug_kv_set(key, v, (uint16_t)(hlen + blen)));
}

static void put_ctl(uint8_t n, uint8_t site, uint32_t rx)
{
	uint8_t hd[4] = { 2, CODEPLUG_ENTRY_CHANNEL, site, CODEPLUG_ENTRY_CONTROL };
	uint8_t b[10] = { 0 };
	for (int i = 0; i < 4; i++) {
		b[2 + i] = (uint8_t)(rx >> (8 * i));
	}
	put((uint16_t)(CODEPLUG_KEY_SYS_CHAN + n), hd, 4, b, 10);
}

static void test_trunk_load(void)
{
	fresh();
	CHECK(codeplug_set_dmr_id(1234567));
	// System 2: listen only (flag bit 1 clear), its own unit ID, a fallback
	uint8_t hd[CODEPLUG_SYS_HDR];
	memset(hd, 0, sizeof hd);
	hd[0] = CODEPLUG_SYSTYPE_P25_TRUNK;
	hd[3] = 5;
	hd[4] = 0x15;	// unit 0x000115
	hd[5] = 0x01;
	hd[8] = 20;
	uint16_t fbc = codeplug_name_check("Fallback");
	hd[10] = (uint8_t)fbc;
	hd[11] = (uint8_t)(fbc >> 8);
	memset(&hd[12], 0xFF, CODEPLUG_NAME_LEN);
	memcpy(&hd[12], "County", 6);
	p25_tsys_t s = { 0xBEE00, 0x3A1, P25_TSYS_SKIP_ENC, 3, -95 };
	uint8_t blk[P25_CP_TSYS_LEN];
	p25_tsys_encode(&s, blk);
	put(CODEPLUG_KEY_SYSTEM + 2, hd, sizeof hd, blk, sizeof blk);
	// Two sites, three control channels in hunt order (stored out of order), two plan rows
	uint8_t sh[4] = { 2, CODEPLUG_ENTRY_SITE, 0, 0 }, sb[2] = { 1, 4 };
	put(CODEPLUG_KEY_SYS_CHAN + 0, sh, 4, sb, 2);
	sh[2] = 1;
	sb[1] = 7;
	put(CODEPLUG_KEY_SYS_CHAN + 1, sh, 4, sb, 2);
	put_ctl(9, 1, 851500000);
	put_ctl(3, 0, 851012500);
	put_ctl(4, 0, 851025000);
	p25_iden_t id = { 851006250, 6250, -45000000, 12500, P25_IDEN_FDMA, 1 };
	uint8_t ib[P25_CP_IDEN_LEN];
	p25_iden_encode(&id, ib);
	uint8_t ph[4] = { 2, CODEPLUG_ENTRY_PLAN, 0, 0 };
	put(CODEPLUG_KEY_SYS_CHAN + 20, ph, 4, ib, sizeof ib);
	id.type = P25_IDEN_TDMA;
	id.slots = 2;
	id.spacing_hz = 12500;
	p25_iden_encode(&id, ib);
	ph[2] = 3;
	put(CODEPLUG_KEY_SYS_CHAN + 21, ph, 4, ib, sizeof ib);

	channel_t fb = make("Fallback", 453500000, 453500000);
	fb.mode = RADIO_MODE_FM;
	fb.rx_only = false;
	CHECK(codeplug_set_channel(20, &fb));
	channel_t c = make("County TG", 851012500, 806012500);
	contact_t tx = { .name = "County Dispatch", .id = 500, .type = CONTACT_GROUP };
	contact_t rx[] = {
		{ .name = "County A", .id = 200, .type = CONTACT_GROUP },
		{ .name = "Private", .id = 55, .type = CONTACT_PRIVATE },
		{ .name = "All call", .id = 0xFFFFFF, .type = CONTACT_ALL_CALL },
		{ .name = "County A again", .id = 200, .type = CONTACT_GROUP },
		{ .name = "County B", .id = 300, .type = CONTACT_GROUP },
		{ .name = "Too large", .id = 65536, .type = CONTACT_GROUP },
	};
	listen_list_t list = { .name = "County", .count = 6, .contacts = { 30, 31, 32, 33, 34, 35 } };

	CHECK(codeplug_set_contact(30, &rx[0]));
	CHECK(codeplug_set_contact(31, &rx[1]));
	CHECK(codeplug_set_contact(32, &rx[2]));
	CHECK(codeplug_set_contact(33, &rx[3]));
	CHECK(codeplug_set_contact(34, &rx[4]));
	CHECK(codeplug_set_contact(35, &rx[5]));
	CHECK(codeplug_set_contact(40, &tx));
	CHECK(codeplug_set_listen_list(1, &list));
	c.contact = 40;
	c.listen_list = 1;
	CHECK(codeplug_set_channel(21, &c));
	codeplug_tag_t t = { .kind = CODEPLUG_KIND_P25_TRUNK, .system = 2 };
	uint8_t p = P25_TCH_FOLLOW_ALL;
	CHECK(codeplug_tag_write(21, "County TG", &t, &p, 1));
	CHECK(codeplug_channel(21, &c) && c.kind == CODEPLUG_KIND_P25_TRUNK && c.system == 2 && c.rx_only);

	static p25_trunk_cfg_t cfg;
	CHECK(p25_trunk_load(21, &c, &cfg));
	CHECK(cfg.sys.wacn == 0xBEE00 && cfg.sys.sysid == 0x3A1 && cfg.sys.hold_s == 3);
	CHECK(cfg.sys.options == P25_TSYS_SKIP_ENC && cfg.sys.roam_dbm == -95 && cfg.listen_only && cfg.unit_id == 0x115);
	CHECK(cfg.legacy_nac == P25_NAC_ANY);
	CHECK(cfg.ctl_count == 3 && cfg.ctl[0].hz == 851012500 && cfg.ctl[1].hz == 851025000 &&
	      cfg.ctl[2].hz == 851500000 && cfg.ctl[2].site == 1);
	CHECK(cfg.ctl[0].nac == P25_NAC_ANY && cfg.ctl[2].nac == P25_NAC_ANY);
	CHECK(cfg.iden_set == 0x0009 && cfg.iden[0].tx_offset_hz == -45000000 && cfg.iden[3].type == P25_IDEN_TDMA &&
	      cfg.iden[3].slots == 2);
	CHECK(cfg.follow_all && cfg.talk_group == 500 && cfg.fallback == 20);
	uint16_t groups[CODEPLUG_LIST_LEN], small[2];
	CHECK(p25_trunk_rx_groups(&c, groups, CODEPLUG_LIST_LEN) == 3 && groups[0] == 200 &&
	      groups[1] == P25_CP_TG_ALL && groups[2] == 300);
	CHECK(p25_trunk_rx_groups(&c, small, 2) == 2 && small[0] == 200 && small[1] == P25_CP_TG_ALL);
	channel_t no_contact = c, no_list = c;
	no_contact.contact = 0;
	no_list.listen_list = 0;
	CHECK(p25_trunk_load(21, &no_contact, &cfg) && cfg.talk_group == 200);	// the list's first group
	no_contact.listen_list = 0;
	CHECK(p25_trunk_load(21, &no_contact, &cfg) && cfg.talk_group == P25_CP_TG_DEFAULT);
	CHECK(p25_trunk_rx_groups(&no_list, groups, CODEPLUG_LIST_LEN) == 0);

	// The channel's own "no fallback"; a fallback renamed under the system: none
	t.flags = P25_TAG_NO_FALLBACK;
	CHECK(codeplug_tag_write(21, "County TG", &t, NULL, 0));
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.fallback == 0 && !cfg.follow_all);
	t.flags = 0;
	CHECK(codeplug_tag_write(21, "County TG", &t, NULL, 0));
	strcpy(fb.name, "Renamed");
	CHECK(codeplug_set_channel(20, &fb));
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.fallback == 0);

	// Old system NAC, before the editor migrates it. Both channels of site 0 change together.
	blk[5] = 0x23;
	blk[6] = 0x81;
	put(CODEPLUG_KEY_SYSTEM + 2, hd, sizeof hd, blk, sizeof blk);
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.ctl[0].nac == 0x123 && cfg.ctl[2].nac == 0x123);
	CHECK(cfg.legacy_nac == 0x123);
	uint8_t site[4] = { 1, 4, 0x56, 0x84 };
	sh[2] = 0;
	put(CODEPLUG_KEY_SYS_CHAN, sh, 4, site, sizeof site);
	// An obsolete control channel suffix cannot override the site.
	uint8_t ch[4] = { 2, CODEPLUG_ENTRY_CHANNEL, 0, CODEPLUG_ENTRY_CONTROL };
	uint8_t ctl[12] = { 4, 0x10, [10] = 0x7E, 0x8F };
	put(CODEPLUG_KEY_SYS_CHAN + 4, ch, 4, ctl, sizeof ctl);
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.ctl[0].nac == 0x456 && cfg.ctl[1].nac == 0x456 &&
	      cfg.ctl[2].nac == 0x123);
	site[2] = 0;
	site[3] = 0x80;
	put(CODEPLUG_KEY_SYS_CHAN, sh, 4, site, sizeof site);
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.ctl[0].nac == 0 && cfg.ctl[1].nac == 0);
	site[2] = 0x7E;
	site[3] = 0x8F;
	put(CODEPLUG_KEY_SYS_CHAN, sh, 4, site, sizeof site);
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.ctl[0].nac == P25_NAC_ANY && cfg.ctl[1].nac == P25_NAC_ANY);
	// A partial field, a reserved bit or a repeater NAC leaves the old filter alone.
	put(CODEPLUG_KEY_SYS_CHAN, sh, 4, site, 3);
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.ctl[0].nac == 0x123);
	site[3] = 0x90;
	put(CODEPLUG_KEY_SYS_CHAN, sh, 4, site, sizeof site);
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.ctl[0].nac == 0x123);
	site[2] = 0x7F;
	site[3] = 0x8F;
	put(CODEPLUG_KEY_SYS_CHAN, sh, 4, site, sizeof site);
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.ctl[0].nac == 0x123);
	p25_tsys_encode(&cfg.sys, blk);
	CHECK(blk[5] == 0 && blk[6] == 0);

	// A zeroed system block: any identity, any NAC, the radio's defaults; the system's transmit side allowed
	memset(blk, 0, sizeof blk);
	hd[1] = CODEPLUG_SYS_TX;
	hd[4] = hd[5] = 0;
	put(CODEPLUG_KEY_SYSTEM + 2, hd, sizeof hd, blk, 0);
	CHECK(p25_trunk_load(21, &c, &cfg) && cfg.sys.wacn == 0 && cfg.ctl[0].nac == P25_NAC_ANY && !cfg.listen_only);
	CHECK(cfg.unit_id == 1234567);
	// No system: no set-up
	CHECK(codeplug_kv_remove(CODEPLUG_KEY_SYSTEM + 2));
	CHECK(!p25_trunk_load(21, &c, &cfg));
}

// Load more control channels than fit, stored highest number first, alongside other systems' entries.
// Check the hunt order, the lowest-numbered plan row of each group and the number of reads. Scanning
// the area for every entry could trip the watchdog (#1214).
static void test_trunk_load_many(void)
{
	fresh();
	uint8_t hd[CODEPLUG_SYS_HDR];
	memset(hd, 0, sizeof hd);
	hd[0] = CODEPLUG_SYSTYPE_P25_TRUNK;
	memset(&hd[12], 0xFF, CODEPLUG_NAME_LEN);
	p25_tsys_t s = { 0xBEE00, 0x3A1, 0, 3, -95 };
	uint8_t blk[P25_CP_TSYS_LEN];
	p25_tsys_encode(&s, blk);
	p25_iden_t id = { 851006250, 6250, -45000000, 12500, P25_IDEN_FDMA, 1 };
	uint8_t ib[P25_CP_IDEN_LEN];
	uint8_t key = 0;
	for (uint8_t sy = 1; sy <= 4; sy++) {
		memcpy(&hd[12], "Sys", 3);
		put((uint16_t)(CODEPLUG_KEY_SYSTEM + sy), hd, sizeof hd, blk, sizeof blk);
		if (sy == 2) {
			continue;	// written below, out of order
		}
		for (int i = 0; i < 14; i++) {
			uint8_t eh[4] = { sy, CODEPLUG_ENTRY_CHANNEL, 0, CODEPLUG_ENTRY_CONTROL };
			uint8_t b[10] = { 0 };
			put((uint16_t)(CODEPLUG_KEY_SYS_CHAN + key++), eh, 4, b, sizeof b);
		}
	}
	// A site before and one after the control channels, which are stored highest number first.
	uint8_t sh[4] = { 2, CODEPLUG_ENTRY_SITE, 1, 0 }, sb[4] = { 1, 4, 0x93, 0x82 };
	put(CODEPLUG_KEY_SYS_CHAN + 80, sh, 4, sb, sizeof sb);
	for (int i = 0; i < 20; i++) {
		put_ctl((uint8_t)(219 - i), (uint8_t)(i & 1), 851000000u + (uint32_t)(19 - i) * 12500u);
	}
	sh[2] = 0;
	sb[2] = 0;
	sb[3] = 0x80;
	put(CODEPLUG_KEY_SYS_CHAN + 81, sh, 4, sb, sizeof sb);
	uint8_t ph[4] = { 2, CODEPLUG_ENTRY_PLAN, 3, 0 };
	p25_iden_encode(&id, ib);
	put(CODEPLUG_KEY_SYS_CHAN + 231, ph, 4, ib, sizeof ib);
	id.tx_offset_hz = 5000000;
	p25_iden_encode(&id, ib);
	put(CODEPLUG_KEY_SYS_CHAN + 230, ph, 4, ib, sizeof ib);

	codeplug_tag_t t = { .kind = CODEPLUG_KIND_P25_TRUNK, .system = 2 };
	channel_t c;
	char nm[CODEPLUG_NAME_LEN + 1];
	for (uint16_t n = 1; n <= 150; n++) {
		snprintf(nm, sizeof nm, "TG %u", (unsigned)n);
		c = make(nm, 851012500, 806012500);
		CHECK(codeplug_set_channel(n, &c));
		CHECK(codeplug_tag_write(n, nm, &t, NULL, 0));
	}
	CHECK(codeplug_channel(150, &c));
	uint16_t len, entries;
	CHECK(codeplug_kv_info(&len, &entries) == CODEPLUG_KV_VALID);
	static p25_trunk_cfg_t cfg;
	uint32_t r0 = sim_flash_reads();
	CHECK(p25_trunk_load(150, &c, &cfg));
	uint32_t reads = sim_flash_reads() - r0, check = len / CODEPLUG_KV_HDR + entries;
	CHECK(cfg.ctl_count == P25_CP_CTL_MAX);
	for (unsigned i = 0; i < P25_CP_CTL_MAX; i++) {
		CHECK(cfg.ctl[i].hz == 851000000u + i * 12500u && cfg.ctl[i].site == ((19 - i) & 1));
		CHECK(cfg.ctl[i].nac == (cfg.ctl[i].site ? 0x293 : 0));
	}
	// The rest is the system's second list, and nothing follows it
	uint8_t next;
	CHECK(cfg.ctl_next == 216);
	p25_follow_cc_t l2[P25_CP_CTL_MAX];
	CHECK(p25_ctl_list(2, cfg.ctl_next, l2, &next, cfg.legacy_nac) == 4 && next == 0);
	for (unsigned i = 0; i < 4; i++) {
		CHECK(l2[i].hz == 851000000u + (16 + i) * 12500u && l2[i].site == ((3 - i) & 1));
		CHECK(l2[i].nac == (l2[i].site ? 0x293 : 0));
	}
	CHECK(p25_ctl_list(2, 0, l2, &next, cfg.legacy_nac) == P25_CP_CTL_MAX && next == 216 && l2[0].hz == 851000000u);
	CHECK(l2[0].nac == 0x293 && l2[1].nac == 0);
	CHECK(cfg.iden_set == 0x0008 && cfg.iden[3].tx_offset_hz == 5000000);
	// The number of walks stays bounded even with sites before and after the channels
	CHECK(reads < 8 * check);
	// A key written during the load, at any point of it, leaves out no entry
	for (unsigned n = 1; n <= 200; n++) {
		write_at = n;
		memset(&cfg, 0, sizeof cfg);
		CHECK(p25_trunk_load(150, &c, &cfg) && cfg.ctl_count == P25_CP_CTL_MAX && cfg.iden_set == 0x0008);
		CHECK(cfg.ctl[0].hz == 851000000u && cfg.iden[3].tx_offset_hz == 5000000);
		CHECK(cfg.ctl[0].nac == 0x293 && cfg.ctl[1].nac == 0);
		write_at = 0;
	}
	// More than 16 sites, including a channel on the last site. Never fall back to the system NAC by mistake.
	for (uint8_t i = 0; i < P25_CP_CTL_MAX; i++) {
		sh[2] = (uint8_t)(239 + i);
		sb[2] = sh[2];
		put((uint16_t)(CODEPLUG_KEY_SYS_CHAN + 90 + i), sh, 4, sb, sizeof sb);
	}
	// The 17th channel also uses the last site. Only the unassigned channel inherits the old system NAC.
	blk[5] = 0x23;
	blk[6] = 0x81;
	put(CODEPLUG_KEY_SYSTEM + 2, hd, sizeof hd, blk, sizeof blk);
	put_ctl(89, 254, 852000000);
	put_ctl(215, 254, 852012500);
	put_ctl(219, CODEPLUG_GROUP_NONE, 852025000);
	CHECK(p25_trunk_load(150, &c, &cfg));
	CHECK(cfg.ctl[0].nac == 254 && cfg.ctl[1].nac == 0x293 && cfg.ctl[2].nac == 0);
	CHECK(cfg.ctl_next == 215 && cfg.legacy_nac == 0x123);
	// A write during either walk of the second list must not leave a channel with the wrong filter.
	for (unsigned n = 0; n <= 200; n++) {
		write_at = n;
		CHECK(p25_ctl_list(2, cfg.ctl_next, l2, &next, cfg.legacy_nac) == 5 && next == 0);
		CHECK(l2[0].hz == 852012500 && l2[0].nac == 254);
		CHECK(l2[1].nac == 0x293 && l2[2].nac == 0 && l2[4].nac == 0x123);
		write_at = 0;
	}
}
#endif

int main(void)
{
	test_vectors();
	test_conv_load();
	test_conv_save();
#if CONFIG_P25_TRUNK
	test_trunk_load();
	test_trunk_load_many();
#endif
	sim_flash_free();
	if (failures) {
		printf("p25CodeplugTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("p25CodeplugTest: all passed\n");
	return 0;
}

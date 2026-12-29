// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR in the codeplug (core/dpmr/dpmr_codeplug.c, docs/spec/dpmr-codeplug.md) on a simulated NOR flash: the
// shared vectors (tests/vectors/channel-modes.txt, also read by the Codeplug Editor's tests), a channel's block from
// its tag, the radio-wide own ID, what a channel runs with on air, and a channel written from the radio
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "codeplug/codeplug_tag.h"
#include "codeplug/codeplug_records.h"
#include "dpmr/dpmr_codeplug.h"
#include "dpmr/dpmr.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures, counted;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}

// The board's air interface (core/radio/radio_dpmr.c in the firmware): whether the radio runs kind 7 here
static bool fits = true;
bool radio_dpmr_fits(void) { return fits; }
bool radio_nxdn_fits(void) { return false; }	// CONFIG_DPMR builds with CONFIG_NXDN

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
	int n = 0;

	if (strcmp(s, "-") == 0)
		return 0;
	while (s[0] != '\0' && s[1] != '\0' && n < max) {
		char b[3] = { s[0], s[1], 0 };
		out[n++] = (uint8_t)strtoul(b, NULL, 16);
		s += 2;
	}
	return n;
}

static uint32_t h(const char *s) { return (uint32_t)strtoul(s, NULL, 16); }

static void test_vectors(void)
{
	FILE *f = fopen("../vectors/channel-modes.txt", "r");
	char line[256];

	CHECK(f != NULL);
	if (f == NULL)
		return;
	while (fgets(line, sizeof line, f) != NULL) {
		char *w[10] = { 0 };
		char *rest = NULL;
		uint8_t b[64];
		int n = 0;

		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '#' || line[0] == '\0')
			continue;
		for (char *p = strtok_r(line, " ", &rest); p != NULL && n < 10; p = strtok_r(NULL, " ", &rest))
			w[n++] = p;
		if (strcmp(w[0], "dpmrchan") == 0 && n == 9) {
			dpmr_chan_t c;
			dpmr_chan_decode(b, unhex(w[1], b, sizeof b), &c);
			CHECK(c.csf == h(w[2]) && c.cc_set == h(w[3]) && c.cc == h(w[4]) && c.open == h(w[5]) && c.cid == h(w[6]) &&
			      c.called == h(w[7]) && c.own == h(w[8]));
		} else if (strcmp(w[0], "dpmrenc") == 0 && n == 9) {
			dpmr_chan_t c = { h(w[1]) != 0, h(w[2]) != 0, (uint8_t)h(w[3]), h(w[4]) != 0, (uint8_t)h(w[5]), h(w[6]), h(w[7]) };
			uint8_t e[DPMR_CP_CHAN_LEN];
			dpmr_chan_encode(&c, e);
			CHECK(unhex(w[8], b, sizeof b) == (int)DPMR_CP_CHAN_LEN && memcmp(e, b, DPMR_CP_CHAN_LEN) == 0);
		} else if (strcmp(w[0], "dpmrown") == 0 && n == 4) {
			int len = unhex(w[1], b, sizeof b);
			CHECK(dpmr_own_decode(b, len == 0 ? -1 : len, (uint32_t)strtoul(w[2], NULL, 10)) == h(w[3]));
		} else {
			continue;
		}
		counted++;
	}
	fclose(f);
	CHECK(counted >= 24);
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

static void test_load(void)
{
	dpmr_chan_t dc = { .csf = true, .cc_set = true, .cc = 23, .cid = 5, .called = 0x1B91FDu, .own = 0xAAFDBBu }, back;
	uint8_t blk[DPMR_CP_CHAN_LEN];
	codeplug_tag_t t = { .kind = CODEPLUG_KIND_DPMR, .system = CODEPLUG_SYSTEM_NONE, .flags = CODEPLUG_TAG_TX };
	channel_t c;

	fresh();
	c = make("dPMR", 446003125, 446003125);
	CHECK(codeplug_set_channel(10, &c));
	dpmr_chan_encode(&dc, blk);
	CHECK(codeplug_tag_write(10, "dPMR", &t, blk, sizeof blk));
	CHECK(codeplug_channel(10, &c) && c.kind == CODEPLUG_KIND_DPMR && !c.rx_only);
	fits = false;
	CHECK(!codeplug_kind_built(CODEPLUG_KIND_DPMR) && strcmp(codeplug_kind_name(c.kind), "dPMR") == 0);
	fits = true;
	CHECK(codeplug_kind_built(CODEPLUG_KIND_DPMR));
	CHECK(dpmr_chan_load(10, &c, &back) && back.csf && back.cc_set && back.cc == 23 && !back.open && back.cid == 5 &&
	      back.called == 0x1B91FDu && back.own == 0xAAFDBBu);
	// No block: a Common ID 1 channel, the code from the frequency; receive only with the tag's flag clear
	c = make("Bare", 446103125, 446103125);
	CHECK(codeplug_set_channel(11, &c));
	t.flags = 0;
	CHECK(codeplug_tag_write(11, "Bare", &t, NULL, 0));
	CHECK(codeplug_channel(11, &c) && c.kind == CODEPLUG_KIND_DPMR && c.rx_only);
	CHECK(dpmr_chan_load(11, &c, &back) && !back.csf && !back.cc_set && back.cid == 1 && back.called == 0 && back.own == 0);
	// A plain channel: no block
	channel_t plain = make("Plain", 438950000, 438950000);
	CHECK(codeplug_set_channel(12, &plain) && codeplug_channel(12, &plain) && !dpmr_chan_load(12, &plain, &back));
}

static void test_own_record(void)
{
	uint8_t rec[DPMR_CP_OWN_LEN] = { 0xBB, 0xFD, 0xAA };

	fresh();
	CHECK(codeplug_set_dmr_id(1234567));
	CHECK(dpmr_own_load() == 0x1B91FDu);		// none stored: the DMR ID as a dialed number
	CHECK(codeplug_kv_set((uint16_t)(CODEPLUG_KEY_MODE_SET + CODEPLUG_KIND_DPMR), rec, sizeof rec));
	CHECK(dpmr_own_load() == 0xAAFDBBu);
}

// What a channel runs with (dpmr-codeplug.md 2.1, 2.2, 3)
static void test_air(void)
{
	dpmr_chan_t c = { .cid = 7 };
	dpmr_chan_air_t a;

	// A Common ID: its address both ways; the channel code of the dPMR446 channel and group
	dpmr_chan_air(&c, 446003125, 0x1B91FDu, &a);
	CHECK(a.own == 0x07FFFFu && a.called == 0x07FFFFu && a.cc == dpmr_cc_auto(446003125, false));
	c.cid = 0;
	dpmr_chan_air(&c, 446003125, 0x1B91FDu, &a);
	CHECK(a.own == 0x01FFFFu);
	// Configured: the radio's own ID and every station unless the channel names them; a set code wins
	c = (dpmr_chan_t){ .csf = true, .cc_set = true, .cc = 41 };
	dpmr_chan_air(&c, 446003125, 0x1B91FDu, &a);
	CHECK(a.own == 0x1B91FDu && a.called == DPMR_ID_ALL && a.cc == 41);
	c.own = 0xAAFDBBu;
	c.called = 0x123456u;
	c.cc_set = false;
	dpmr_chan_air(&c, 446003125, 0x1B91FDu, &a);
	CHECK(a.own == 0xAAFDBBu && a.called == 0x123456u && a.cc == dpmr_cc_auto(446003125, true));
	CHECK(dpmr_cc_auto(446003125, true) != dpmr_cc_auto(446003125, false));	// group B and group A
}

static void test_save(void)
{
	dpmr_chan_t dc = { .cid = 9, .open = true }, back;
	codeplug_tag_t rt;
	channel_t c, r;

	fresh();
	c = make("Saved", 446003125, 446003125);
	c.mode = RADIO_MODE_DPMR;	// as the radio core runs it
	c.rx_only = false;
	CHECK(dpmr_chan_save(20, &c, &dc));
	CHECK(codeplug_channel(20, &r) && r.kind == CODEPLUG_KIND_DPMR && !r.rx_only && r.mode == RADIO_MODE_DMR);
	CHECK(codeplug_tag_read(20, &rt) && rt.kind == CODEPLUG_KIND_DPMR && (rt.flags & CODEPLUG_TAG_TX) != 0);
	CHECK(dpmr_chan_load(20, &r, &back) && back.cid == 9 && back.open && !back.csf);
	// The record underneath is the safe stand-in
	codeplug_tag_remove(20);
	CHECK(codeplug_channel(20, &r) && r.kind == CODEPLUG_KIND_NONE && r.mode == RADIO_MODE_DMR && r.rx_only);
	// Saved again over a dPMR channel: the block changes, the tag stays
	CHECK(dpmr_chan_save(20, &c, &dc) && codeplug_channel(20, &r));
	dc = (dpmr_chan_t){ .csf = true, .cid = 1, .called = 0x1B91FDu };
	CHECK(dpmr_chan_save(20, &r, &dc) && codeplug_channel(20, &r) && dpmr_chan_load(20, &r, &back) && back.csf &&
	      back.called == 0x1B91FDu && !back.open);
}

int main(void)
{
	test_vectors();
	test_load();
	test_own_record();
	test_air();
	test_save();
	printf("# dpmrCodeplugTest %s (%d vectors, %d failures)\n", failures ? "FAILED" : "PASSED", counted, failures);
	return failures != 0;
}

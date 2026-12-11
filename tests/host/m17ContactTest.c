// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 contacts in the contact table (core/m17/m17_contact.c, docs/spec/m17-codeplug.md 5) over a simulated NOR flash:
// the shared vectors (record bytes, address, callsign; tests/vectors/channel-modes.txt, also read by the Codeplug
// Editor's tests), a contact written and read back, found by address, kept beside numeric contacts, deleted.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codeplug/codeplug.h"
#include "m17/m17.h"
#include "m17/m17_codeplug.h"
#include "m17/m17_contact.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}

#define FLASH_SIZE	0x200000u
#define EE		0x000000u
#define FL		0x020000u
#define CONTACT_AT(n)	(FL + 0x87620u + 24u * ((n) - 1u))

static const hal_flash_map_t map = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = EE, .openfw_flash = FL, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};

static band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 480000000, true } };

const board_t board = { .name = "test", .bands = bands, .band_count = 2, .power_count = 9, .flash = &sim_flash };

static void fresh(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	codeplug_init();
}

static int unhex(const char *s, uint8_t *out, size_t max)
{
	size_t n = strlen(s) / 2;

	if (n > max)
		return -1;
	for (size_t i = 0; i < n; i++) {
		char t[3] = { s[2 * i], s[2 * i + 1], 0 };

		out[i] = (uint8_t)strtoul(t, NULL, 16);
	}
	return (int)n;
}

// Bytes 0x10-0x17 of a record as the model has them
static void record_to_contact(const uint8_t r[8], contact_t *c)
{
	memset(c, 0, sizeof *c);
	strcpy(c->name, "V");
	c->id = (uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3];
	c->type = r[4];
	c->id_lo = (uint16_t)(r[5] << 8 | r[6]);
}

// m17contact <bytes 0x10-0x17, 16 hex digits> <address, 12 hex digits; - = not an M17 contact> <callsign: the rest>
static void test_vectors(void)
{
	FILE *f = fopen("../vectors/channel-modes.txt", "r");
	char line[256];
	int n = 0, valid = 0;

	CHECK(f != NULL);
	if (f == NULL)
		return;
	while (fgets(line, sizeof line, f) != NULL) {
		char *rest = NULL;
		uint8_t r[8];
		contact_t c;
		uint64_t addr;

		line[strcspn(line, "\r\n")] = '\0';
		char *kind = strtok_r(line, " ", &rest);
		if (kind == NULL || strcmp(kind, "m17contact") != 0)
			continue;
		CHECK(unhex(strtok_r(NULL, " ", &rest), r, sizeof r) == 8);
		char *a = strtok_r(NULL, " ", &rest);
		record_to_contact(r, &c);
		n++;
		if (strcmp(a, "-") == 0) {
			CHECK(!m17_contact_addr(&c, &addr));
			continue;
		}
		valid++;
		uint64_t want = strtoull(a, NULL, 16);
		CHECK(m17_contact_addr(&c, &addr) && addr == want);
		// The callsign is the same address, and make gives the same record
		uint64_t dst;
		CHECK(m17_dst_parse(rest, &dst) && dst == want);
		contact_t made;
		CHECK(m17_contact_make(&made, "V", want));
		CHECK(made.type == c.type && made.id == c.id && made.id_lo == c.id_lo && made.timeslot == 0);
		// Stored: the record's bytes are the vector's
		fresh();
		CHECK(codeplug_set_contact(3, &made));
		CHECK(memcmp(&sim_flash_data[CONTACT_AT(3) + 0x10], r, sizeof r) == 0);
		contact_t back;
		CHECK(codeplug_kind_contact(3, 6, &back) && m17_contact_addr(&back, &addr) && addr == want);
	}
	fclose(f);
	CHECK(n >= 8 && valid >= 3);
}

static void test_make(void)
{
	contact_t c;

	CHECK(!m17_contact_make(&c, "", 0x9943));
	CHECK(!m17_contact_make(&c, NULL, 0x9943));
	CHECK(!m17_contact_make(&c, "X", 0));
	CHECK(!m17_contact_make(&c, "X", M17_ADDR_BROADCAST));
	CHECK(!m17_contact_make(&c, "X", M17_CP_ADDR_RESERVED));
	CHECK(!m17_contact_make(&c, "X", 40));	// a callsign can't start with a space
	CHECK(m17_contact_make(&c, "A name that is much too long", 0x9FDD51));
	CHECK(strlen(c.name) == CODEPLUG_NAME_LEN && c.type == 0x86);
}

static void test_store_find(void)
{
	contact_t c, num = { .name = "Main Ops", .id = 201, .type = CONTACT_GROUP };
	char name[CODEPLUG_NAME_LEN + 1];
	uint64_t addr;

	fresh();
	CHECK(codeplug_set_contact(1, &num));
	CHECK(m17_contact_make(&c, "Paddy", 0x99434315ull));
	CHECK(codeplug_set_contact(2, &c));
	CHECK(m17_contact_make(&c, "Echo", 0x0ED87D));
	CHECK(codeplug_set_contact(5, &c));
	CHECK(m17_contact_make(&c, "Twin", 0x0ED87D));
	CHECK(codeplug_set_contact(6, &c));
	// A kind-6 record the module rejects: kept, unlisted, never found
	c.id = 0;
	c.id_lo = 0;
	strcpy(c.name, "Zero");
	CHECK(codeplug_set_contact(7, &c));
	CHECK(!m17_contact_addr(&c, &addr));
	// The numeric reader sees the numeric contact only
	CHECK(codeplug_contact(1, &c) && c.id == 201 && !codeplug_contact(2, &c) && !codeplug_contact(5, &c));
	CHECK(m17_contact_find(0x99434315ull, name) == 2 && strcmp(name, "Paddy") == 0);
	CHECK(m17_contact_find(0x0ED87D, name) == 5 && strcmp(name, "Echo") == 0);	// the first slot
	CHECK(m17_contact_find(0x9FDD51, name) == 0 && name[0] == '\0');
	CHECK(m17_contact_find(0, name) == 0 && m17_contact_find(M17_ADDR_BROADCAST, NULL) == 0);
	// A numeric contact whose ID is the address's top octets is not a match
	CHECK(codeplug_contact_find(0x9943, false, &c) == false);
	CHECK(m17_contact_find(0x9943, name) == 0);
	// Deleting frees the slot
	CHECK(codeplug_delete_contact(2));
	CHECK(m17_contact_find(0x99434315ull, name) == 0);
	// Writing a numeric contact over an M17 slot gives it back to DMR
	CHECK(codeplug_set_contact(5, &num));
	CHECK(codeplug_contact(5, &c) && c.id == 201 && m17_contact_find(0x0ED87D, name) == 6);
}

int main(void)
{
	test_vectors();
	test_make();
	test_store_find();
	if (failures == 0)
		printf("# m17ContactTest PASSED\n");
	else
		printf("# m17ContactTest FAILED (%d)\n", failures);
	return failures != 0;
}

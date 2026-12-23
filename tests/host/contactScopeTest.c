// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A contact's scope (core/codeplug/contact_scope.h, docs/spec/codeplug-native.md 2.1) on a simulated flash: the shared
// vectors (tests/vectors/contact-scope.txt, also read by the Codeplug Editor's tests), the name lookup's order in every
// slot order, the searches for a call blind to the scope, and what the systems cost to read.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "codeplug/codeplug_records.h"
#include "codeplug/contact_scope.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures, checks;

#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}

#define FLASH_SIZE	0x200000u
#define FL		0x020000u
#define CONTACT(n)	(&sim_flash_data[FL + 0x87620u + 24u * ((n) - 1u)])

static const hal_flash_map_t map = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = 0, .openfw_flash = FL, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};
static band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 480000000, true } };
const board_t board = { .name = "test", .bands = bands, .band_count = 2, .power_count = 9, .flash = &sim_flash };

static void fresh(void)
{
	channel_t ch;
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	codeplug_init();
	memset(&ch, 0, sizeof ch);
	strcpy(ch.name, "Home");
	ch.rx_hz = ch.tx_hz = 146520000;
	ch.timeslot = 1;
	CHECK(codeplug_set_channel(1, &ch) && codeplug_source() == CODEPLUG_OPENFW);
}

// The systems that exist, as the vectors list them: n:type or first-last:type, commas between
static void set_systems(char *list)
{
	static uint8_t head[CONTACT_SCOPE_SYSTEMS][CODEPLUG_SYS_HDR];
	codeplug_kv_op_t ops[CONTACT_SCOPE_SYSTEMS];
	for (unsigned n = 0; n < CONTACT_SCOPE_SYSTEMS; n++) {
		codeplug_kv_remove((uint16_t)(CODEPLUG_KEY_SYSTEM + n));
	}
	uint8_t count = 0;
	char *rest = NULL;
	for (char *p = strtok_r(list, ",", &rest); p != NULL && *p != '-'; p = strtok_r(NULL, ",", &rest)) {
		char *e;
		unsigned long a = strtoul(p, &e, 16), b = a;
		if (*e == '-') {
			b = strtoul(e + 1, &e, 16);
		}
		CHECK(*e == ':' && b < CONTACT_SCOPE_SYSTEMS);
		uint8_t type = (uint8_t)strtoul(e + 1, NULL, 16);
		for (; a <= b; a++, count++) {
			memset(head[count], 0, CODEPLUG_SYS_HDR);
			head[count][0] = type;
			ops[count] = (codeplug_kv_op_t){ .key = (uint16_t)(CODEPLUG_KEY_SYSTEM + a), .value = head[count],
							 .len = CODEPLUG_SYS_HDR };
		}
	}
	CHECK(count == 0 || codeplug_kv_write(ops, count));
}

static void record_at(uint16_t slot, const char *hex)
{
	CHECK(strlen(hex) == 48);
	for (int i = 0; i < 24; i++) {
		char b[3] = { hex[2 * i], hex[2 * i + 1], 0 };
		CONTACT(slot)[i] = (uint8_t)strtoul(b, NULL, 16);
	}
}

static void test_vectors(void)
{
	FILE *f = fopen("../vectors/contact-scope.txt", "r");
	CHECK(f != NULL);
	if (f == NULL) {
		return;
	}
	fresh();
	char line[256];
	int reads = 0, writes = 0, at = 0;
	while (fgets(line, sizeof line, f) != NULL) {
		at++;
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '#' || line[0] == '\0') {
			continue;
		}
		char *w[10] = { 0 };
		int n = 0, was = failures;
		char *rest = NULL;
		for (char *p = strtok_r(line, " ", &rest); p != NULL && n < 10; p = strtok_r(NULL, " ", &rest)) {
			w[n++] = p;
		}
		contact_t c;
		if (strcmp(w[0], "systems") == 0 && n == 2) {
			set_systems(w[1]);
		} else if (strcmp(w[0], "read") == 0 && n == 3) {
			// Another slot than the writes'; the contact itself is there whatever its scope
			record_at(9, w[1]);
			CHECK(codeplug_contact(9, &c) && c.scope == strtoul(w[2], NULL, 16));
			reads++;
		} else if (strcmp(w[0], "write") == 0 && n == 9) {
			unsigned long v[7];
			for (int i = 0; i < 7; i++) {
				v[i] = strtoul(w[i + 2], NULL, 16);
			}
			record_at(3, w[1]);
			memset(&c, 0, sizeof c);
			strcpy(c.name, "New name");
			c.id = (uint32_t)v[0];
			c.type = (uint8_t)v[1];
			c.timeslot = (uint8_t)v[2];
			c.scope = (uint8_t)v[3];
			CHECK(codeplug_set_contact(3, &c));
			CHECK(CONTACT(3)[0x15] == v[4] && CONTACT(3)[0x16] == v[5]);
			CHECK(codeplug_contact(3, &c) && c.timeslot == v[6] && c.id == v[0] && strcmp(c.name, "New name") == 0);
			writes++;
		} else {
			CHECK(!"a vector this test knows");
		}
		if (failures != was) {
			printf("     at contact-scope.txt:%d\n", at);
		}
	}
	fclose(f);
	CHECK(reads > 700 && writes > 80);
	CHECK(sim_flash_violations() == 0);
}

static void put(uint16_t slot, const char *name, uint32_t id, uint8_t type, uint8_t ts, uint8_t scope)
{
	contact_t c;
	memset(&c, 0, sizeof c);
	strcpy(c.name, name);
	c.id = id;
	c.type = type;
	c.timeslot = ts;
	c.scope = scope;
	CHECK(codeplug_set_contact(slot, &c));
}

static const char *name_of(uint32_t id, bool group, uint8_t mode, uint8_t system)
{
	static contact_t c;
	return codeplug_contact_find_name(id, group, mode, system, &c) ? c.name : "-";
}

#if CONFIG_CONTACT_SCOPE
// The same number as a contact of this system, of this mode, of every mode and of another mode, in all 24 slot orders
static void test_lookup_order(void)
{
	static const char *const names[4] = { "System", "Mode", "Every", "Other" };
	static const uint8_t scopes[4] = { CONTACT_SCOPE_SYSTEM + 5, CONTACT_SCOPE_P25 | CONTACT_SCOPE_DMR, 0, CONTACT_SCOPE_NXDN };
	static const uint16_t slots[4] = { 2, 32, 33, 1024 };	// across the scan's blocks
	int orders = 0;
	fresh();
	char list[] = "5:3,6:3";
	set_systems(list);
	for (int o = 0; o < 256; o++) {
		int at[4] = { o & 3, (o >> 2) & 3, (o >> 4) & 3, (o >> 6) & 3 };
		if (((1 << at[0]) | (1 << at[1]) | (1 << at[2]) | (1 << at[3])) != 15) {
			continue;
		}
		orders++;
		for (int i = 0; i < 4; i++) {
			put(slots[at[i]], names[i], 77, CONTACT_GROUP, 0, scopes[i]);
		}
		CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, 5), "System") == 0);
		CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, 6), "Mode") == 0);
		CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, CODEPLUG_SYSTEM_NONE), "Mode") == 0);
		CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_NXDN, CODEPLUG_SYSTEM_NONE), "Other") == 0);
		CHECK(strcmp(name_of(77, false, CONTACT_SCOPE_P25, 5), "-") == 0);	// a private call: none
		CHECK(codeplug_delete_contact(slots[at[0]]) && codeplug_delete_contact(slots[at[1]]));
		CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, 5), "Every") == 0);
		CHECK(codeplug_delete_contact(slots[at[2]]));
		CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, 5), "-") == 0);	// another mode's never matches
	}
	CHECK(orders == 24);
	// The lowest slot of equal ones; a contact without a name leaves the rest their turn
	put(2, "Low", 77, CONTACT_GROUP, 0, CONTACT_SCOPE_P25);
	put(33, "High", 77, CONTACT_GROUP, 0, CONTACT_SCOPE_P25);
	put(1024, "Every", 77, CONTACT_GROUP, 0, 0);
	CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, CODEPLUG_SYSTEM_NONE), "Low") == 0);
	CONTACT(2)[0] = 0;
	CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, CODEPLUG_SYSTEM_NONE), "High") == 0);
	CHECK(strcmp(name_of(0, true, CONTACT_SCOPE_P25, CODEPLUG_SYSTEM_NONE), "-") == 0);
}

#else
// Without the switch the first contact with the number names it, whatever its scope
static void test_lookup_order(void)
{
	fresh();
	put(2, "Low", 77, CONTACT_GROUP, 0, CONTACT_SCOPE_NXDN);
	put(33, "High", 77, CONTACT_GROUP, 0, CONTACT_SCOPE_P25);
	CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, 5), "Low") == 0);
	CHECK(strcmp(name_of(77, false, CONTACT_SCOPE_P25, 5), "-") == 0);
}
#endif

// A system deleted: its contacts read as every mode's, with their bytes kept through an edit of the name; the system
// back, so is the scope. A system scope is its mode's for the timeslot and the lists
static void test_system_gone(void)
{
	contact_t c;
	fresh();
	char list[] = "0:3,1:1", none[] = "-", back[] = "0:3";
	set_systems(list);
	put(1, "Net", 77, CONTACT_GROUP, 2, CONTACT_SCOPE_SYSTEM);
	put(2, "Site", 78, CONTACT_GROUP, 2, CONTACT_SCOPE_SYSTEM + 1);
	CHECK(codeplug_contact(1, &c) && c.scope == CONTACT_SCOPE_SYSTEM && c.timeslot == 0);	// P25: no timeslot
	CHECK(codeplug_contact(2, &c) && c.scope == CONTACT_SCOPE_SYSTEM + 1 && c.timeslot == 2);
	CHECK(codeplug_scope_modes(CONTACT_SCOPE_SYSTEM) == CONTACT_SCOPE_P25);
	CHECK(codeplug_scope_modes(CONTACT_SCOPE_SYSTEM + 1) == CONTACT_SCOPE_DMR);
	CHECK(codeplug_scope_modes(CONTACT_SCOPE_SYSTEM + 2) == CONTACT_SCOPE_ALL && codeplug_scope_modes(0) == CONTACT_SCOPE_ALL);
	CHECK(codeplug_scope_modes(CONTACT_SCOPE_P25) == CONTACT_SCOPE_P25);
	// A record shorter than a system's header is no system
	static const uint8_t head[CODEPLUG_SYS_HDR] = { CODEPLUG_SYSTYPE_P25_TRUNK };
	codeplug_kv_op_t op = { .key = CODEPLUG_KEY_SYSTEM, .value = head, .len = CODEPLUG_SYS_HDR - 1u };
	CHECK(codeplug_kv_write(&op, 1) && codeplug_contact(1, &c) && c.scope == 0);
	op.len = CODEPLUG_SYS_HDR;
	CHECK(codeplug_kv_write(&op, 1) && codeplug_contact(1, &c) && c.scope == CONTACT_SCOPE_SYSTEM);
	set_systems(none);
	CHECK(codeplug_contact(1, &c) && c.scope == 0);
	strcpy(c.name, "Net 2");
	CHECK(codeplug_set_contact(1, &c) && CONTACT(1)[0x15] == CONTACT_SCOPE_SYSTEM);
	set_systems(back);
	CHECK(codeplug_contact(1, &c) && c.scope == CONTACT_SCOPE_SYSTEM && strcmp(c.name, "Net 2") == 0);
}

// Each way of reading contacts sees a change of the systems by itself, with no other read before it
static bool each_scope(uint16_t index, const contact_t *c, void *ctx)
{
	if (index == 1 && c != NULL) {
		*(int *)ctx = c->scope;
	}
	return index < 1;
}

static void test_systems_changed(void)
{
	contact_t c;
	char on[] = "0:3", off[] = "-";
	fresh();
	set_systems(on);
	put(1, "Net", 77, CONTACT_GROUP, 0, CONTACT_SCOPE_SYSTEM);
	put(2, "Mode", 77, CONTACT_GROUP, 0, CONTACT_SCOPE_P25);
	for (int i = 0; i < 2; i++) {
		int scope = -1;
		set_systems(off);
		CHECK(codeplug_contacts_each(each_scope, &scope) && scope == 0);
		set_systems(on);
		CHECK(codeplug_contacts_each(each_scope, &scope) && scope == CONTACT_SCOPE_SYSTEM);
#if CONFIG_CONTACT_SCOPE
		set_systems(off);
		CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, 0), "Mode") == 0);
		set_systems(on);
		CHECK(strcmp(name_of(77, true, CONTACT_SCOPE_P25, 0), "Net") == 0);
#endif
		set_systems(off);
		CHECK(codeplug_contact(1, &c) && c.scope == 0);
		set_systems(on);
		CHECK(codeplug_contact(1, &c) && c.scope == CONTACT_SCOPE_SYSTEM);
	}
}

// The searches for a call or a channel, with a wrong scope on every contact: by number and call type alone
static void test_call_side(void)
{
	contact_t c;
	fresh();
	for (int wrong = 0; wrong < 2; wrong++) {
		uint8_t s = wrong ? CONTACT_SCOPE_NXDN : 0;
		put(1, "First", 91, CONTACT_GROUP, 0, s);
		put(2, "Override", 91, CONTACT_GROUP, 2, s);
		put(3, "Second", 91, CONTACT_GROUP, 1, s);
		put(4, "Unit", 91, CONTACT_PRIVATE, 1, s);
		if (wrong) {	// the writer stores no timeslot without DMR: put there by another tool
			CONTACT(2)[0x17] = 2;
			CONTACT(3)[0x17] = CONTACT(4)[0x17] = 0;
			CHECK(codeplug_contact(2, &c) && c.scope == CONTACT_SCOPE_NXDN && c.timeslot == 2);
		}
		CHECK(codeplug_contact_find_index(91, true, NULL) == 1);
		CHECK(codeplug_contact_find(91, true, &c) && strcmp(c.name, "First") == 0);
		CHECK(codeplug_contact_find_target(91, true, &c) == 2 && c.timeslot == 2);
		CHECK(codeplug_contact_find_target(91, false, NULL) == 4);
		CHECK(codeplug_contact_find_target(92, true, &c) == 0 && codeplug_contact_find_target(0, true, &c) == 0);
		CHECK(codeplug_delete_contact(2) && codeplug_delete_contact(3));
		CHECK(codeplug_contact_find_target(91, true, &c) == 1 && c.timeslot == 0);
	}
}

// A search for a call's target that can't read every record it needs has no answer: the first match alone may not be the one
static void test_target_unread(void)
{
	contact_t c;
	fresh();
	put(1, "First", 91, CONTACT_GROUP, 0, 0);
	put(900, "Override", 91, CONTACT_GROUP, 2, 0);
	put(901, "Other", 92, CONTACT_GROUP, 1, 0);
	sim_flash_bad_read(FL + 0x87620u + 24u * 499u, 24);
	CHECK(codeplug_contact_find_target(91, true, &c) == 0 && codeplug_contact_find_target(91, true, NULL) == 0);
	sim_flash_bad_read(FL + 0x87620u + 24u * 999u, 24);
	CHECK(codeplug_contact_find_target(91, true, &c) == 900 && c.timeslot == 2);	// found before the bad one: enough
	sim_flash_bad_read(0, 0);
	CHECK(codeplug_contact_find_target(91, true, &c) == 900);
}

// The mode a channel's contacts are for, and its system
static void test_channel(void)
{
	channel_t ch;
	memset(&ch, 0, sizeof ch);
	CHECK(codeplug_kind_modes(CODEPLUG_KIND_NONE, true) == CONTACT_SCOPE_DMR);
	CHECK(codeplug_kind_modes(CODEPLUG_KIND_NONE, false) == CONTACT_SCOPE_ALL);
	CHECK(codeplug_kind_modes(CODEPLUG_KIND_DMR_TRUNK, true) == CONTACT_SCOPE_DMR);
	CHECK(codeplug_kind_modes(CODEPLUG_KIND_P25, true) == CONTACT_SCOPE_P25);
	CHECK(codeplug_kind_modes(CODEPLUG_KIND_P25_TRUNK, true) == CONTACT_SCOPE_P25);
	CHECK(codeplug_kind_modes(CODEPLUG_KIND_NXDN, true) == CONTACT_SCOPE_NXDN);
	CHECK(codeplug_kind_modes(CODEPLUG_KIND_YSF, true) == CONTACT_SCOPE_ALL);
	CHECK(codeplug_channel_system(&ch) == CODEPLUG_SYSTEM_NONE);	// a plain channel's 0 is no system
	ch.kind = CODEPLUG_KIND_P25_TRUNK;
	CHECK(codeplug_channel_system(&ch) == 0);
}

int main(void)
{
	test_vectors();
	test_lookup_order();
	test_system_gone();
	test_systems_changed();
	test_call_side();
	test_target_unread();
	test_channel();
	sim_flash_free();
	printf("# contactScopeTest %s (%d checks, %d failures)\n", failures ? "FAILED" : "PASSED", checks, failures);
	return failures ? 1 : 0;
}

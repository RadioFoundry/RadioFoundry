// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 contacts in the contact table (docs/spec/m17-codeplug.md 5)
#include <string.h>
#include "config.h"

#if CONFIG_M17_CONTACTS
#include "m17/m17_contact.h"
#include "m17/m17.h"
#include "m17/m17_codeplug.h"

static bool addr_ok(uint64_t addr)
{
	// The first character is the least significant base-40 digit: 0 is a space, and a callsign can't start with one.
	// From M17_CP_ADDR_RESERVED on are the `#` addresses, and all ones is the broadcast address
	return addr != 0 && addr < M17_CP_ADDR_RESERVED && addr % M17_ADDR_BASE != 0;
}

bool m17_contact_addr(const contact_t *c, uint64_t *addr)
{
	uint64_t a = (uint64_t)c->id << 16 | c->id_lo;

	if (c->type != M17_CONTACT_TYPE || !addr_ok(a))
		return false;
	*addr = a;
	return true;
}

bool m17_contact_make(contact_t *c, const char *name, uint64_t addr)
{
	if (name == NULL || name[0] == '\0' || !addr_ok(addr))
		return false;
	memset(c, 0, sizeof(*c));
	strncpy(c->name, name, CODEPLUG_NAME_LEN);
	c->type = M17_CONTACT_TYPE;
	c->id = (uint32_t)(addr >> 16);
	c->id_lo = (uint16_t)addr;
	return true;
}

typedef struct {
	uint64_t addr;
	char *name;
	uint16_t index;
} find_t;

static bool find_one(uint16_t index, const contact_t *c, void *ctx)
{
	find_t *f = ctx;
	uint64_t a;

	if (c == NULL || !m17_contact_addr(c, &a) || a != f->addr)
		return true;
	if (f->name != NULL)
		memcpy(f->name, c->name, CODEPLUG_NAME_LEN + 1);
	f->index = index;
	return false;
}

uint16_t m17_contact_find(uint64_t addr, char name[CODEPLUG_NAME_LEN + 1])
{
	find_t f = { .addr = addr, .name = name };

	if (name != NULL)
		name[0] = '\0';
	if (!addr_ok(addr))
		return 0;
	codeplug_contacts_each(find_one, &f);
	return f.index;
}
#endif

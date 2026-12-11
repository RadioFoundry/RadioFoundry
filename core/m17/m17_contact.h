// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 contacts (CONFIG_M17_CONTACTS, docs/spec/m17-codeplug.md 5): a record of the contact table whose type is
// CONTACT_OF_KIND | 6, the six octets of the address split around the type byte. core/codeplug stores the six octets and
// never decodes them; this module does.
#ifndef RFOUNDRY_M17_CONTACT_H
#define RFOUNDRY_M17_CONTACT_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "codeplug/codeplug.h"

#if CONFIG_M17_CONTACTS

#define M17_CONTACT_KIND	6u
#define M17_CONTACT_TYPE	(CONTACT_OF_KIND | M17_CONTACT_KIND)

// A contact's address, when it is a valid M17 contact: kind 6, 1 to 0xEE6B27FFFFFF, the callsign not starting with a
// space. false for anything else (a kind-6 record this rejects stays in the codeplug, unlisted and never reused)
bool m17_contact_addr(const contact_t *c, uint64_t *addr);
// Fill c for codeplug_set_contact. false for an empty name, 0, the broadcast address, the reserved range and a callsign
// that starts with a space
bool m17_contact_make(contact_t *c, const char *name, uint64_t addr);
// The first slot whose M17 contact has this address, with its name in name; 0 for none. One pass of block reads (24 KB
// of flash): the caller caches the answer. name may be NULL
uint16_t m17_contact_find(uint64_t addr, char name[CODEPLUG_NAME_LEN + 1]);

#endif
#endif

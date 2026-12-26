// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A contact's scope (contact_t.scope, docs/spec/codeplug-native.md 2.1): the modes it is for, or one system. It chooses
// the name shown for an ID and filters lists. It never changes who a call goes to, its timeslot or what the radio opens
// for: a call or a channel takes its contact by index, codeplug_contact_find_index or codeplug_contact_find_target.
// The record's two bytes are read, checked and written in codeplug.c only, in every build with DMR
#ifndef RFOUNDRY_CONTACT_SCOPE_H
#define RFOUNDRY_CONTACT_SCOPE_H

#include <stdbool.h>
#include <stdint.h>
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "codeplug/codeplug_tag.h"

#if CONFIG_DMR
#define CONTACT_SCOPE_DMR	0x01u
#define CONTACT_SCOPE_P25	0x02u
#define CONTACT_SCOPE_NXDN	0x04u
#define CONTACT_SCOPE_ALL	0x07u	// every mode: means the same as 0, which is what a writer stores
#define CONTACT_SCOPE_SYSTEM	0x40u	// + n: system n
#define CONTACT_SCOPE_SYSTEMS	184u	// systems 0-183 can have contacts of their own

// A contact's name for the screens: the contact for this system (CODEPLUG_SYSTEM_NONE: none), else for this mode (one
// CONTACT_SCOPE_* bit), else for every mode; the lowest slot of equal ones. Reads up to every contact record: cache the
// answer. out is written only when one is found
// Without CONFIG_CONTACT_SCOPE the first contact with the number, whatever its scope
#if CONFIG_CONTACT_SCOPE
bool codeplug_contact_find_name(uint32_t id, bool group, uint8_t mode, uint8_t system, contact_t *out);
#else
static inline bool codeplug_contact_find_name(uint32_t id, bool group, uint8_t mode, uint8_t system, contact_t *out)
{
	(void)mode;
	(void)system;
	return codeplug_contact_find(id, group, out);
}
#endif

// The modes a scope is for, a system scope its system's: CONTACT_SCOPE_ALL without a scope that counts
uint8_t codeplug_scope_modes(uint8_t scope);

// How well a contact's scope fits a system and modes (all the bits given): 3 the system, 2 the modes, 1 every mode, 0
// not at all
static inline uint8_t codeplug_scope_rank(uint8_t scope, uint8_t modes, uint8_t system)
{
	if (scope == 0 || scope == CONTACT_SCOPE_ALL) {
		return 1;
	}
	if (scope < CONTACT_SCOPE_ALL) {
		return (scope & modes) == modes ? 2 : 0;
	}
	return system < CONTACT_SCOPE_SYSTEMS && scope == CONTACT_SCOPE_SYSTEM + system ? 3 : 0;
}

// The mode whose contacts a channel of this kind uses (dmr: its record is a DMR one): CONTACT_SCOPE_ALL for a channel of
// a mode contacts have no scope for
static inline uint8_t codeplug_kind_modes(uint8_t kind, bool dmr)
{
	switch (kind) {
	case CODEPLUG_KIND_P25:
	case CODEPLUG_KIND_P25_TRUNK:
		return CONTACT_SCOPE_P25;
	case CODEPLUG_KIND_NXDN:
		return CONTACT_SCOPE_NXDN;
	case CODEPLUG_KIND_NONE:
	case CODEPLUG_KIND_DMR_TRUNK:
	case CODEPLUG_KIND_DMR_AES:
		return dmr ? CONTACT_SCOPE_DMR : CONTACT_SCOPE_ALL;
	default:
		return CONTACT_SCOPE_ALL;
	}
}
#endif	// CONFIG_DMR

// The system a channel is on, CODEPLUG_SYSTEM_NONE for none
static inline uint8_t codeplug_channel_system(const channel_t *ch)
{
	return ch->kind != CODEPLUG_KIND_NONE ? ch->system : CODEPLUG_SYSTEM_NONE;
}

#endif

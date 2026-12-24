// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR's UR as typed (radio_dstar.h, docs/spec/dstar.md 6): the link command from a reflector and its module, and
// the text of a UR request in the request's two words. No state and nothing of the engine, so every task and the
// UI's host simulator run the one rule: what the D-STAR page asks before it announces a link is what the radio task
// answers
#include "config.h"
#if CONFIG_DSTAR	// the whole file
#include <stddef.h>
#include <string.h>
#include "radio/radio_dstar.h"
#include "dstar/dstar_codeplug.h"

// Three letters and one to three digits: how reflectors are named
static bool reflector(const char *name, size_t len)
{
	if (len < 4 || len > 6)
		return false;
	for (size_t i = 0; i < len; i++) {
		if (i < 3 ? name[i] < 'A' || name[i] > 'Z' : name[i] < '0' || name[i] > '9')
			return false;
	}
	return true;
}

// The link command for a reflector and module as typed: the name padded to six, its module letter in the seventh place,
// 'L' in the eighth ("REF030CL"), the eight bytes a gateway compares. Typed with the L already on ("REF030CL", as the
// command is usually written down), in lower case, or with a space before the module ("Q1RP C") all mean the same.
// A reflector's number is three digits (REF001, XRF757, DCS933), so a short one ("REF1C") is filled out with zeros:
// left as typed, "REF1  CL" names a reflector called REF1, which no gateway knows. Only three letters and one or two
// digits are filled out; anything else (a repeater's callsign) goes as typed. False when text isn't a name and a module
bool radio_dstar_link_ur(char out[RADIO_DSTAR_CALL], const char *in)
{
	char s[RADIO_DSTAR_CALL + 1];
	size_t n = RADIO_DSTAR_CALL, lead = 0, end, len;
	const char *name;
	char module;

	dstar_field_set(s, RADIO_DSTAR_CALL, in != NULL ? in : "");
	s[RADIO_DSTAR_CALL] = '\0';
	while (n > 0 && s[n - 1] == ' ')
		n--;
	while (lead < n && s[lead] == ' ')
		lead++;
	if (n == RADIO_DSTAR_CALL && s[n - 1] == 'L' && s[n - 2] != ' ') {
		n--;		// the closing L typed: the module is the letter before it
	} else if (n >= lead + 6u && s[n - 1] == 'L' && s[n - 2] >= 'A' && s[n - 2] <= 'Z') {
		// a short one with its L ("REF1CL", "REF1 CL"): a reflector's name, its module, L
		size_t e = n - 2u;

		while (e > lead && s[e - 1] == ' ')
			e--;
		if (reflector(&s[lead], e - lead))
			n--;
	}
	if (n < lead + 2u || s[n - 1] < 'A' || s[n - 1] > 'Z')
		return false;
	module = s[n - 1];
	end = n - 1;
	while (end > lead && s[end - 1] == ' ')
		end--;
	len = end - lead;
	if (len == 0 || len > 6)
		return false;
	name = &s[lead];
	memset(out, ' ', RADIO_DSTAR_CALL);
	if (len < 6 && reflector(name, len)) {
		memcpy(out, name, 3);
		memset(&out[3], '0', 3);
		memcpy(&out[6 - (len - 3)], &name[3], len - 3);
	} else {
		memcpy(out, name, len);
	}
	out[6] = module;
	out[7] = 'L';
	return true;
}

uint64_t radio_dstar_ur_pack(uint8_t mode, const char *text)
{
	uint64_t bits = 0;
	size_t len = text != NULL ? strlen(text) : 0;
	unsigned n = 0, max = mode >= RDSTAR_RPT1 ? 8u : 7u;

	if (mode == RDSTAR_UR_LINK && len == 8u && (text[7] == 'L' || text[7] == 'l') && text[6] != ' ')
		len = 7u;
	for (size_t i = 0; i < len && n < max; i++) {
		if (text[i] != ' ' || mode >= RDSTAR_RPT1)
			bits |= (uint64_t)((uint8_t)text[i] & 0x7Fu) << (7u * n++);
	}
	return bits;
}

void radio_dstar_ur_unpack(uint64_t bits, char text[RADIO_DSTAR_CALL + 1])
{
	for (unsigned i = 0; i < RADIO_DSTAR_CALL; i++)
		text[i] = (char)(bits >> (7u * i) & 0x7Fu);
	text[RADIO_DSTAR_CALL] = '\0';
}

bool radio_dstar_link_ok(const char *text)
{
	char ref[RADIO_DSTAR_CALL + 1], out[RADIO_DSTAR_CALL];

	radio_dstar_ur_unpack(radio_dstar_ur_pack(RDSTAR_UR_LINK, text), ref);
	return radio_dstar_link_ur(out, ref);
}

#endif	// CONFIG_DSTAR

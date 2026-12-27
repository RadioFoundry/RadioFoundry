// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// How the radio reads a name: Latin-1, with three-byte UTF-8 for Chinese. The web status always reads names this way,
// the screen in a build with CONFIG_LANG_ZH (any other build has no Chinese font and draws Latin-1).
#pragma once
#include <stdint.h>

// The code point at s and its length in bytes. Only a three-byte sequence is UTF-8: a Latin-1 name can hold a pair
// that looks like two-byte UTF-8 (0xC2 0xA9 is two letters), so any other byte is a character of its own
static inline uint32_t name_utf8_next(const char *s, int *len)
{
	const uint8_t *b = (const uint8_t *)s;
	if ((b[0] & 0xF0) == 0xE0 && (b[1] & 0xC0) == 0x80 && (b[2] & 0xC0) == 0x80) {
		uint32_t cp = ((uint32_t)(b[0] & 0x0Fu) << 12) | ((uint32_t)(b[1] & 0x3Fu) << 6) | (uint32_t)(b[2] & 0x3Fu);
		if (cp >= 0x800 && (cp < 0xD800 || cp > 0xDFFF)) {	// not an overlong form or half of a surrogate pair
			*len = 3;
			return cp;
		}
	}
	*len = 1;
	return b[0];
}

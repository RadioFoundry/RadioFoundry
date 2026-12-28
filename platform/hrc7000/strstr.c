// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A small strstr in place of newlib's two-way search, 1.6 KB, for the few short strings searched here. The linker
// takes it before newlib's.
#include <stddef.h>
#include <stdint.h>

__attribute__((used)) char *strstr(const char *s, const char *find)
{
	for (;; s++) {
		size_t i = 0;
		while (find[i] != '\0' && s[i] == find[i])
			i++;
		if (find[i] == '\0')
			return (char *)(uintptr_t)s;
		if (s[i] == '\0')
			return NULL;	// the text ended inside the match: no later start is longer
	}
}

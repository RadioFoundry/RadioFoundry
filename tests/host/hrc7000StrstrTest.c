// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 build's strstr (platform/hrc7000/strstr.c) against this computer's own
#include <stdio.h>
#include <string.h>

// Its own name here, so that the test doesn't replace the C library's under the sanitizers
#define strstr	small_strstr
#include "../../platform/hrc7000/strstr.c"
#undef strstr

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static void search(const char *s, const char *find)
{
	CHECK(small_strstr(s, find) == strstr(s, find));
}

int main(void)
{
	search("", "");
	search("", "a");
	search("abc", "");
	search("abc", "abc");
	search("abc", "abcd");	// the text ends inside the match
	search("aab", "ab");	// a match that starts inside a failed one
	search("aaaab", "aab");
	search("ababac", "abac");
	search("pos=1&section=2", "section=");
	search("section", "section=");
	search("left  mid  end", "  ");
	search("caf\xC3\xA9", "\xC3\xA9");
	// Every text of up to 6 letters against every one of up to 3, over two letters
	for (unsigned a = 0; a < 127; a++) {
		for (unsigned b = 0; b < 15; b++) {
			char s[8], f[8];
			unsigned len = 0;
			for (unsigned v = a + 1u; v > 1u; v >>= 1)
				s[len++] = (v & 1u) ? 'a' : 'b';
			s[len] = '\0';
			len = 0;
			for (unsigned v = b + 1u; v > 1u; v >>= 1)
				f[len++] = (v & 1u) ? 'a' : 'b';
			f[len] = '\0';
			search(s, f);
		}
	}

	if (failures == 0)
		printf("hrc7000Strstr: all passed\n");
	return failures != 0;
}

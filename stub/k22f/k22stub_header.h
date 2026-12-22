// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The K22F flash stub's image header (docs/spec/stub-k22f.md 3): the one definition shared by the stub
// (k22stub_main.c), RadioFoundry (platform/k22f/stub_entry.c) and the host tests. The layout is the other stubs'
// (stub/stm32f4/f4stub_header.h) with this target's own magic, so a host or a RadioFoundry can't take one target's
// image for the other's. Little endian, as the image.
#ifndef K22STUB_HEADER_H
#define K22STUB_HEADER_H

#include <stdbool.h>
#include <stdint.h>

#define K22STUB_HDR_OFFSET	0x10u		// k22stub.ld places .stub_header here
#define K22STUB_HDR_MAGIC	0x4853324Bu	// "K2SH" in image byte order
#define K22STUB_HDR_LAYOUT	1u
#define K22STUB_HDR_SIZE	16u

#define K22STUB_VERSION		1u		// the stub's version, in the header and in HELLO
// This chip's watchdog can be stopped, and RadioFoundry stops it before the jump, so an image needs no feed. The flag
// says the image is safe with that rule, as the host tools read it for every target
#define K22STUB_FLAG_FEEDS_WDOG	0x00000001u

typedef struct {
	uint32_t magic;		// K22STUB_HDR_MAGIC
	uint16_t layout;	// K22STUB_HDR_LAYOUT
	uint16_t size;		// K22STUB_HDR_SIZE
	uint32_t version;	// K22STUB_VERSION
	uint32_t flags;		// K22STUB_FLAG_*
} k22stub_header_t;

static inline uint32_t k22stub_hdr_le(const uint8_t *p, unsigned n)
{
	uint32_t v = 0;
	while (n-- > 0) {
		v = (v << 8) | p[n];
	}
	return v;
}

// The image may run here: it has this target's header. RadioFoundry copies it to the run address before the jump, and
// only an image built for that address and this chip may go there
static inline bool k22stub_image_ok(const uint8_t *img, uint32_t len)
{
	if (img == 0 || len < K22STUB_HDR_OFFSET + K22STUB_HDR_SIZE) {
		return false;
	}
	const uint8_t *h = img + K22STUB_HDR_OFFSET;
	return k22stub_hdr_le(h, 4) == K22STUB_HDR_MAGIC && k22stub_hdr_le(h + 4, 2) >= K22STUB_HDR_LAYOUT &&
	       k22stub_hdr_le(h + 6, 2) >= K22STUB_HDR_SIZE && k22stub_hdr_le(h + 8, 4) >= 1u;
}

#endif

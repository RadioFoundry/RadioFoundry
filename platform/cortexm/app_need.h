// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the first stage (boot/stage.c) reads from the application's vector table before it starts the application:
// entries 7 and 8, which the Cortex-M reserves, hold a mark and the SRAM and flash the image needs, in KB, as one word
// (SRAM << 16 | flash; the platform's common.ld __mem_need). The mark tells RadioFoundry's image from an older one
// without the word. A part of the same family with less memory would fault on the application's first stack push or in
// its upper flash, so the stage shows why and runs the loader instead
#ifndef APP_NEED_H
#define APP_NEED_H

#include <stdbool.h>
#include <stdint.h>

#define APP_VEC_MARK	7u
#define APP_VEC_NEED	8u
#define APP_MARK	0x50414652u	// "RFAP"

// True when the chip's memory (have, the same format; the platform's stage_mem_have) is less than the image needs. A
// field of 0 or 0xFFFF in either word is unknown and passes: the stage refuses only a chip it can show is short
static inline bool app_mem_short(uint32_t have, uint32_t need)
{
	for (uint32_t s = 0; s < 32u; s += 16u) {
		const uint32_t h = have >> s & 0xFFFFu, n = need >> s & 0xFFFFu;
		if (h != 0u && h != 0xFFFFu && n != 0u && n != 0xFFFFu && h < n) {
			return true;
		}
	}
	return false;
}

#endif

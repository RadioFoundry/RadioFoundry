/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* AnyTone AT-D578UV, Artery builds: AT32F435 (more than 1 MB of flash), application behind the vendor bootloader at
 * 0x08006000 as on the GD32 builds. The flash layout is boards/d578uv/memory.ld's: the image may run to 0x08100000.
 * The layout is the platform's (platform/at32f43x/common.ld). */

/* SRAM: the part's option byte EOPB0 splits its 512 KB between SRAM and the flash's zero-wait area, leaving at least
 * 128 KB of SRAM in every setting. The setting on a radio is unknown: the image takes the 128 KB every setting
 * has */
MEMORY
{
	FLASH  (rx)  : ORIGIN = __app_start, LENGTH = 0x08100000 - __app_start
	RAM    (xrw) : ORIGIN = 0x20000000, LENGTH = 128K - 272
	/* The crash record and the restart cause's words, kept across a reset (platform/at32f43x/common.ld) */
	KEPT   (rw)  : ORIGIN = 0x20000000 + 128K - 272, LENGTH = 272
}

INCLUDE common.ld

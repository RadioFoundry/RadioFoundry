/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* AnyTone AT-D168UV, AT32F403A (1 MB flash in 2 KB sectors), application behind the radio's bootloader. The bootloader
 * holds 0x08000000..0x08003FFF and starts the image at 0x08004000 (board.mk APP_BASE). The part's SRAM is 224 KB on these
 * radios: the user system data's EOPB0 reads 0xFE (bit 0 clear, the 224 KB setting) on a radio.
 * The layout is the platform's (platform/gd32f30x/common.ld). */

MEMORY
{
	FLASH  (rx)  : ORIGIN = __app_start, LENGTH = 0x08100000 - __app_start
	RAM    (xrw) : ORIGIN = 0x20000000, LENGTH = 224K - 272
	/* The crash record and the restart cause's words, kept across a reset (platform/gd32f30x/common.ld) */
	KEPT   (rw)  : ORIGIN = 0x20000000 + 224K - 272, LENGTH = 272
}

/* The SRAM setting above leaves 128 KB of flash without wait states (reference manual 2.3), 112 KB of it the app's */
__zw_flash_end = 0x08020000;

INCLUDE common.ld

/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* AnyTone AT-D578UV, GD32F303VK (3 MB flash, 96 KB SRAM), application behind the vendor bootloader.
 * The bootloader holds 0x08000000..0x08005FFF and starts the image at 0x08006000
 * (board.mk APP_BASE). The image may run to 0x08100000, the end of the flash the tools' sector map covers.
 * The layout is the platform's (platform/gd32f30x/common.ld). */

MEMORY
{
	FLASH  (rx)  : ORIGIN = __app_start, LENGTH = 0x08100000 - __app_start
	RAM    (xrw) : ORIGIN = 0x20000000, LENGTH = 96K - 272
	/* The crash record and the restart cause's words, kept across a reset (platform/gd32f30x/common.ld) */
	KEPT   (rw)  : ORIGIN = 0x20000000 + 96K - 272, LENGTH = 272
}

INCLUDE common.ld

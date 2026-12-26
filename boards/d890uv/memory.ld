/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* AnyTone AT-D890UV, STM32U575VI (2 MB flash in 8 KB pages, 768 KB SRAM), application behind the radio's bootloader.
 * The bootloader holds 0x08000000..0x0800BFFF (a per-radio record at 0x0800A000 among it) and starts the image at
 * 0x0800C000 (board.mk APP_BASE). The image stays below 0x081E4000: the pages from there are the radio's own data.
 * The layout is the platform's (platform/stm32u5/common.ld). */

MEMORY
{
	FLASH  (rx)  : ORIGIN = __app_start, LENGTH = 0x081E4000 - __app_start
	RAM    (xrw) : ORIGIN = 0x20000000, LENGTH = 768K - 272
	/* The crash record and the restart cause's words, kept across a reset (platform/stm32u5/common.ld) */
	KEPT   (rw)  : ORIGIN = 0x20000000 + 768K - 272, LENGTH = 272
}

INCLUDE common.ld

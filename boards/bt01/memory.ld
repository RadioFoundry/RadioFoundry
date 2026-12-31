/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* AnyTone BT01, AT32F403A (1 MB flash, 96 KB SRAM), application behind the bootloader and the BL2.
 * The bootloader holds 0x08000000..0x08003FFF and starts the image at 0x08004000 (board.mk APP_BASE). The application
 * keeps to the first bank: the second holds the staging area, the menu cache and the settings (flash_bt01.h), and is
 * erased while the program runs. The layout is the platform's (platform/gd32f30x/common.ld). */

/* The flash that runs without wait states with 96 KB of SRAM is the whole first 256 KB (common.ld's default) */
MEMORY
{
	FLASH  (rx)  : ORIGIN = __app_start, LENGTH = 0x08080000 - __app_start
	RAM    (xrw) : ORIGIN = 0x20000000, LENGTH = 96K - 272
	/* The crash record and the restart cause's words, kept across a reset (platform/gd32f30x/common.ld) */
	KEPT   (rw)  : ORIGIN = 0x20000000 + 96K - 272, LENGTH = 272
}

INCLUDE common.ld

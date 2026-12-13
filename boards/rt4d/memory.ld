/* SPDX-License-Identifier: MIT */
/* RT-4D memory layout: AT32F423, 256 KB flash at 0x08000000, 48 KB SRAM.
 * The factory loader holds 0x08000000-0x080027FF (10 KB, five 2 KB sectors); the application is
 * linked at 0x08002800 and is at most 0x3D800 bytes (246 KB), filling flash to 0x08040000. */
MEMORY
{
	FLASH (rx)  : ORIGIN = __app_start, LENGTH = 0x08040000 - __app_start
	RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 48K - 272
	KEPT  (rw)  : ORIGIN = 0x20000000 + 48K - 272, LENGTH = 272
}

INCLUDE common.ld

/* SPDX-License-Identifier: MIT */
/* RT-4D memory layout: AT32F423, 256 KB flash at 0x08000000, 48 KB SRAM.
 * The factory loader holds 0x08000000-0x080027FF (10 KB, five 2 KB sectors); the application is
 * linked at 0x08002800. The top 8 KB (0x0803E000-0x0803FFFF) is the resident K1 updater region:
 * normal app code lives below it, and the K1 self-updater rewrites only 0x08002800..0x0803DFFF.
 * With K1_UPDATE=n the top 8 KB stays reserved (unused) so the host tool addresses stay stable. */
__app_limit = 0x0803E000;
__updater_base = 0x0803E000;
__updater_size = 0x00002000;
MEMORY
{
	FLASH   (rx)  : ORIGIN = __app_start, LENGTH = __app_limit - __app_start
	UPDATER (rx)  : ORIGIN = __updater_base, LENGTH = 0x08040000 - __updater_base
	RAM     (xrw) : ORIGIN = 0x20000000, LENGTH = 48K - 272
	KEPT    (rw)  : ORIGIN = 0x20000000 + 48K - 272, LENGTH = 272
}

INCLUDE common.ld

SECTIONS
{
	.updater :
	{
		. = ALIGN(4);
		KEEP(*(.updater.entry))
		KEEP(*(.updater))
		KEEP(*(.updater*))
		. = ALIGN(4);
		__updater_end = .;
	} >UPDATER
	ASSERT(__updater_end <= 0x08040000, "updater region exceeds the top 8 KB of flash")
}

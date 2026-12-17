/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* The Cortex-M first stage (stage.S, stage.c, boot/<platform>/boot.c): runs in place from its pages at the image
 * address (board.mk APP_BASE), where the radio's loader starts the image. Its stack and its data in the first BOOT_RAM bytes
 * of SRAM (boot/stage.mk), the loader's buffer for the stub right after them; boot_main copies the initialized data in
 * (shared code such as the stub's USB device has a little). The screen's table (boot/boot_gfx.h) follows the vector
 * table; _boot_end, the image's end, bounds the span its CRC covers. */
ENTRY(boot_reset)
MEMORY
{
	FLASH (rx)  : ORIGIN = __app_base, LENGTH = __boot_size
	RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = __boot_ram
}
_boot_sp = ORIGIN(RAM) + LENGTH(RAM);
SECTIONS
{
	.text : { KEEP(*(.vectors)) KEEP(*(.boot_gfx)) KEEP(*(.boot_gfx.entry)) *(.text*) *(.rodata*) } > FLASH
	.data : { . = ALIGN(4); _sdata = .; *(.data*) . = ALIGN(4); _edata = .; } > RAM AT > FLASH
	_sidata = LOADADDR(.data);
	_boot_end = LOADADDR(.data) + SIZEOF(.data);
	.bss (NOLOAD) : { _sbss = .; *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; } > RAM
	/DISCARD/ : { *(.comment) *(.ARM.attributes) }
}
/* The screen's table and entry where a flash stub looks for them (boot/boot_gfx.h BOOT_GFX_OFFSET, BOOT_GFX_ENTRY) */
ASSERT(!DEFINED(boot_gfx) || boot_gfx == __app_base + 0x40, "first stage: boot_gfx is not at offset 0x40")
ASSERT(!DEFINED(boot_gfx) || boot_gfx_entry == __app_base + 0x50, "first stage: boot_gfx_entry is not at offset 0x50")
ASSERT(SIZEOF(.data) + SIZEOF(.bss) < __boot_ram - 0x4000, "first stage: its data leaves no room for the stack")

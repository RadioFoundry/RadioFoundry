/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* RadioFoundry BT01 mic test firmware. Flash from 0x08004000 (the first 16 KB is the mic's startup program, never
   written). RAM: the first 48 KB only, so the first word (the stack top) is 0x2000C000, below stock's 0x2000CDD8:
   a startup program that checks that word with a mask such as 0x2FFF0000 refuses 0x20010000 */
MEMORY
{
	FLASH (rx)  : ORIGIN = 0x08004000, LENGTH = 1008K
	RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 48K
	NOINIT (rw) : ORIGIN = 0x2000C000, LENGTH = 256	/* survives a reset: the console's record of the last run */
}
_estack = ORIGIN(RAM) + LENGTH(RAM);
PROVIDE(end = _ebss);	/* the heap, if the C library asks for one: after .bss */
ENTRY(Reset_Handler)

SECTIONS
{
	.text : {
		KEEP(*(.isr_vector))
		*(.text*)
		*(.rodata*)
		. = ALIGN(4);
	} > FLASH
	.ARM.exidx : { *(.ARM.exidx*) } > FLASH
	_sidata = LOADADDR(.data);
	.data : {
		_sdata = .;
		*(.data*)
		*(.ramfunc*)	/* code run from RAM: selfupd.c copy_ram */
		. = ALIGN(4);
		_edata = .;
	} > RAM AT > FLASH
	.bss (NOLOAD) : {
		_sbss = .;
		*(.bss*)
		*(COMMON)
		. = ALIGN(4);
		_ebss = .;
	} > RAM
	.noinit (NOLOAD) : { *(.noinit*) } > NOINIT
	/DISCARD/ : { *(.ARM.attributes) *(.comment) }
}

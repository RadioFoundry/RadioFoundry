/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* STM32U5 application layout, INCLUDEd by each board's memory.ld after its MEMORY (FLASH, RAM, KEPT). The image
 * starts with the vector table at ORIGIN(FLASH) (board.mk APP_BASE, where the radio's bootloader starts the
 * application). No codec in flash on these radios: the vocoder is in the DMR baseband. The flashing tools read the
 * region from memory.ld (tools/boards.py). KEPT is the 272 bytes at the top of SRAM, right after RAM, that a reset
 * keeps (.kept below). */

ENTRY(u5_entry)

/* The end of the board's RAM region, where KEPT starts: the debug link's readable SRAM (../cortexm/sys_windows.h) */
__ram_end = ORIGIN(RAM) + LENGTH(RAM);
_Min_Heap_Size = 0;	/* no C heap: _sbrk refuses (syscalls.c); FreeRTOS has its own */
_Min_Stack_Size = 0x800;	/* main stack: start-up and interrupts */

SECTIONS
{
	.isr_vector : { . = ALIGN(4); KEEP(*(.isr_vector)) . = ALIGN(4); INCLUDE fota_app_hdr.ld } >FLASH

	.text :
	{
		. = ALIGN(4);
		*(.text) *(.text*) *(.glue_7) *(.glue_7t) *(.eh_frame)
		KEEP(*(.init)) KEEP(*(.fini))
		. = ALIGN(4);
		_etext = .;
	} >FLASH

	.rodata : { . = ALIGN(4); *(.rodata) *(.rodata*) . = ALIGN(4); } >FLASH

	.ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >FLASH
	.ARM : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } >FLASH

	.preinit_array : { PROVIDE_HIDDEN(__preinit_array_start = .); KEEP(*(.preinit_array*)) PROVIDE_HIDDEN(__preinit_array_end = .); } >FLASH
	.init_array : { PROVIDE_HIDDEN(__init_array_start = .); KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array*)) PROVIDE_HIDDEN(__init_array_end = .); } >FLASH
	.fini_array : { PROVIDE_HIDDEN(__fini_array_start = .); KEEP(*(SORT(.fini_array.*))) KEEP(*(.fini_array*)) PROVIDE_HIDDEN(__fini_array_end = .); } >FLASH

	/* The main stack (start-up and interrupts) at the bottom of SRAM. The vector table's stack pointer must be low (a
	 * bootloader may refuse a higher one: SP & 0x2FFE0000 == 0x20000000), and FreeRTOS reloads the MSP from the
	 * table when the scheduler starts, so the table's value has to be the real stack's top. An overflow runs below
	 * SRAM into read-only memory and faults, rather than overwriting .bss */
	.msp_stack (NOLOAD) :
	{
		. = ALIGN(8);
		PROVIDE(end = .);
		PROVIDE(_end = .);
		. = . + _Min_Stack_Size;
		. = ALIGN(8);
		_estack = .;
	} >RAM
	_boot_sp = _estack;
	ASSERT(_estack == ORIGIN(RAM) + _Min_Stack_Size, "the main stack must be the first thing in RAM")
	ASSERT((_boot_sp & 0x2FFE0000) == 0x20000000, "the vector table's stack pointer is too high for the bootloader")

	_sidata = LOADADDR(.data);
	.data :
	{
		. = ALIGN(4);
		_sdata = .;
		*(SORT_BY_ALIGNMENT(.data*))
		. = ALIGN(4);
		_edata = .;
	} >RAM AT> FLASH
	/* the end of the .bin (the last section copied into it): the support info's image hash runs __app_base .. here */
	__image_end = _sidata + SIZEOF(.data);
	/* What the image needs, for the first stage (platform/cortexm/app_need.h, vector table entry 8): SRAM up to KEPT's
	 * end, flash up to the image's end or a board's __flash_need_end */
	__ram_need_kb = (ORIGIN(KEPT) + LENGTH(KEPT) - ORIGIN(RAM) + 1023) / 1024;
	__flash_need_kb = ((DEFINED(__flash_need_end) ? __flash_need_end : __image_end) - 0x08000000 + 1023) / 1024;
	__mem_need = (__ram_need_kb << 16) | __flash_need_kb;

	.bss :
	{
		. = ALIGN(4);
		_sbss = .;
		__bss_start__ = _sbss;
		*(SORT_BY_ALIGNMENT(.bss*)) *(COMMON)
		. = ALIGN(4);
	} >RAM

	/* The task stacks and kernel objects (platform.mk RFOUNDRY_RTOS_RAM_SECTION), zeroed with .bss: last, clear of the
	 * bytes the stub entry copies the flash stub over */
	.rtos_ram (NOLOAD) :
	{
		. = ALIGN(8);
		__rtos_ram_start = .;
		*(SORT_BY_ALIGNMENT(.rtos_ram*))
		. = ALIGN(4);
		_ebss = .;
		__bss_end__ = _ebss;
	} >RAM

	/* Memory a reset keeps: the crash record and the restart cause's words (platform/cortexm/crash_cm.c). KEPT is
	 * the top 272 bytes of SRAM; the start-up neither copies nor clears it (NOLOAD) */
	.kept (NOLOAD) : { KEEP(*(.kept)) } >KEPT

	/DISCARD/ : { libc.a(*) libm.a(*) libgcc.a(*) }
	.ARM.attributes 0 : { *(.ARM.attributes) }

	/* stub_entry.c refuses to enter the stub from a stack inside the copy, and such a radio can't be updated from the
	 * running firmware: the largest image (the stub header's IMAGE_MAX, 8 KB) and its STACK_MARGIN */
	ASSERT(__rtos_ram_start >= ORIGIN(RAM) + 8K + 256, "a task stack is where the flash stub is copied (stub_entry.c)")
	ASSERT(ORIGIN(KEPT) == ORIGIN(RAM) + LENGTH(RAM), "KEPT must follow RAM")
	INCLUDE fota_checks.ld
	ASSERT(_sidata + SIZEOF(.data) <= ORIGIN(FLASH) + LENGTH(FLASH), "the image is larger than the board's FLASH region")
}

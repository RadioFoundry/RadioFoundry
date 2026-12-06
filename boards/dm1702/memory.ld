/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* Baofeng DM-1702 / DM-X, STM32F405VG, application behind the vendor bootloader (docs/spec/hardware-dm1702.md 1.1, 1.3).
 *
 * Sectors 0 (0x08000000, the vendor bootloader) and 1 (0x08004000, the configuration block with the anti-cloning value)
 * are never part of the image: FLASH starts at __app_start (board.mk APP_BASE, 0x08008000, sector 2), where the vendor
 * update writes the image and the bootloader starts it (hardware-dm1702.md 1.3, 10.2).
 *
 * Codec (hardware-dm1702.md 8.2, 15.16; docs/spec/codec-placement.md): the vendor update pads every image with 0xFF to
 * at least 0x9EF00 bytes, over the stock table window, and takes at most 0xF7000 (10.2, 10.3), so the codec can't be
 * kept across an update: the flashing tools merge it into every image (stockfw.py, the DM-1702 profile). The table
 * window, moved as one block, goes to the start of sector 10 (0x080C0000 plus its stock address modulo 16), the code to
 * 0x080E6000 in sector 11 and the descriptor behind it at 0x080F6000 (board.mk CODEC_DESC_ADDR), all below the update's
 * limit. The application gets sectors 2-9: 736 KB. The layout is the platform's (platform/stm32f4/common.ld). */

MEMORY
{
	FLASH   (rx)  : ORIGIN = __app_start, LENGTH = 0x080C0000 - __app_start	/* sectors 2-9 */
	/* The vendor update refuses an image whose initial stack pointer is 0x20020000 or above (hardware-dm1702.md 10.3:
	 * byte 2 of the first word must be 0x00 or 0x01), so the top of RAM is one word lower */
	RAM     (xrw) : ORIGIN = 0x20000000, LENGTH = 128K - 4
	CCMRAM  (rw)  : ORIGIN = 0x10000000, LENGTH = 64K
}

/* RAM is the limit on this board: the main stack, which holds only the interrupt handlers' frames once the scheduler runs,
 * used about 300 bytes on the radio (the debug link's tasks.irq_free, 6.8 KB of its 7.1 KB never touched), so it keeps
 * _Min_Stack_Size and 1 KB of the 4 KB the platform reserves on top; the 3 KB is the satellite store's statics */
_Min_Heap_Size = 0x400;
INCLUDE common.ld

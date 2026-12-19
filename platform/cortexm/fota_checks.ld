/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* The FOTA checks every Cortex-M platform's common.ld includes after KEPT and __image_end: the image stays below the
 * staging area (board.mk BOARD_FOTA_AREA), and the first stage reads the restart word where KEPT is (BOOT_KEPT) */
PROVIDE(__fota_area = 0xFFFFFFFF);
ASSERT(__image_end <= __fota_area, "the image reaches into the FOTA staging area")
PROVIDE(__boot_kept = ORIGIN(KEPT));
ASSERT(__boot_kept == ORIGIN(KEPT), "board.mk BOOT_KEPT is not KEPT's origin in memory.ld")

/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* The application's FOTA header (fota_app_hdr.c) at FOTA_APP_HDR_OFFSET from the image's first byte, INCLUDEd by each
 * platform's common.ld right after what must come first (the vector table, the entry code). The Makefile defines
 * __fota_app_hdr as the offset with CONFIG_FOTA, as 0 without it: then nothing moves */
ASSERT(__fota_app_hdr == 0 || . <= ORIGIN(FLASH) + __fota_app_hdr, "the image's start runs over the FOTA app header");
. = MAX(., ORIGIN(FLASH) + __fota_app_hdr);
__fota_app_hdr_placed = .;
KEEP(*(.app_header))

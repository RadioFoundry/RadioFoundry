/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* Linked with CONFIG_FOTA: a platform script without INCLUDE fota_app_hdr.ld drops the app header (gc-sections) and
 * every update tool refuses the image */
PROVIDE(__fota_app_hdr_placed = 0);
ASSERT(__fota_app_hdr_placed != 0, "CONFIG_FOTA: the platform's linker script doesn't INCLUDE fota_app_hdr.ld")

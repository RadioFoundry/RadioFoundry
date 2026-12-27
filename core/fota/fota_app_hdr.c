// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The application's FOTA header (fota_format.h): at FOTA_APP_HDR_OFFSET from the image's first byte, after the vector
// table (the platform's linker script places .app_header). The BL2 and the transfer engine read it to know a
// staged image is for this radio and how long it is; tools/fota reads it to order builds.
#include <stdint.h>
#include "config.h"
#include "fota/fota_format.h"

extern const uint8_t __app_start[], __image_end[];

__attribute__((section(".app_header"), used)) const fota_app_hdr_t fota_app_hdr = {
	.magic = FOTA_APP_MAGIC,
	.version = FOTA_APP_HDR_VERSION,
	.size = sizeof(fota_app_hdr_t),
	.app_start = (uint32_t)(uintptr_t)__app_start,
	.app_end = (uint32_t)(uintptr_t)__image_end,
	.build_seq = RFOUNDRY_GIT_TIME,
	.stage_abi = FOTA_STAGE_ABI,
	// What the next update can arrive by, for tools/fota/fota_push.py to refuse an image that would lose a way
	.flags = FOTA_APP_CONFIRMS | (CONFIG_FOTA_UNSIGNED ? FOTA_APP_UNSIGNED : 0u) |
		 (CONFIG_BT_HOSTLINK ? FOTA_APP_BT_LINK : 0u),
	.board = RFOUNDRY_BOARD_ID,
};

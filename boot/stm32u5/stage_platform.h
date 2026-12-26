// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 first stage's device header, reset clock and flash stub (boot/stage_port.h)
#ifndef STAGE_PLATFORM_H
#define STAGE_PLATFORM_H

#include "stm32u5.h"
#include "u5stub_header.h"

#define STAGE_RESET_HZ	4000000u	// MSIS after a reset, when the board sets no clock up
// The loader takes a stub bigger than the application stages, into the SRAM above the stage's 64 KB
#define STAGE_STUB_RUN	U5STUB_RUN_ADDR
#define STAGE_STUB_MAX	U5STUB_LOADER_MAX

static inline bool stage_stub_ok(const uint8_t *img, uint32_t len)
{
	return u5stub_image_fits(img, len, true, U5STUB_LOADER_MAX);
}

#endif

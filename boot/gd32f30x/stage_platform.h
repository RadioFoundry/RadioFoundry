// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD32F30x / AT32F403A first stage's device header, reset clock and flash stub (boot/stage_port.h)
#ifndef STAGE_PLATFORM_H
#define STAGE_PLATFORM_H

#include "gd32f30x.h"
#include "gd32stub_header.h"

#define STAGE_RESET_HZ	8000000u	// IRC8M after a reset, when the board sets no clock up
#define STAGE_STUB_RUN	GD32STUB_RUN_ADDR
#define STAGE_STUB_MAX	GD32STUB_IMAGE_MAX

// The free watchdog may run (an application started it): only a stub that feeds it
static inline bool stage_stub_ok(const uint8_t *img, uint32_t len)
{
	return gd32stub_image_ok(img, len, true);
}

#endif

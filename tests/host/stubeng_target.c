// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The stub engine's target addresses on the host (stub/common/stubeng.c, STUBENG_HOST): inside the flash a sim
// registers, a pointer into its copy; the first stage's draw entry (boot/boot_gfx.h), a host function that logs the
// request and answers OK; anything else, a word that reads 0
#include <stdio.h>
#include "stubeng_target.h"
#include "../../boot/boot_gfx.h"

uint8_t *stubeng_host_mem;
uint32_t stubeng_host_base, stubeng_host_size, stubeng_host_draws;

static uint8_t host_draw(const uint8_t *req, uint32_t n)
{
	stubeng_host_draws++;
	fprintf(stderr, "draw %u", (unsigned)n);
	for (uint32_t i = 0; i < n && i < 4; i++) {
		fprintf(stderr, " %02x", req[i]);
	}
	fprintf(stderr, "\n");
	return BOOT_GFX_OK;
}

void *stubeng_host_target(uint32_t a, uint32_t app_base)
{
	static const uint32_t zero;
	if (app_base != 0 && a == app_base + BOOT_GFX_ENTRY) {
		return (void *)host_draw;
	}
	if (stubeng_host_mem != NULL && a >= stubeng_host_base && a - stubeng_host_base + 4u <= stubeng_host_size) {
		return stubeng_host_mem + (a - stubeng_host_base);
	}
	return (void *)&zero;
}

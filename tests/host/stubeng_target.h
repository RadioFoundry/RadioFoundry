// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The stub engine's target addresses on the host (stubeng_target.c)
#ifndef STUBENG_TARGET_H
#define STUBENG_TARGET_H

#include <stdint.h>

extern uint8_t *stubeng_host_mem;	// the sim's flash, from stubeng_host_base, stubeng_host_size bytes
extern uint32_t stubeng_host_base, stubeng_host_size;
extern uint32_t stubeng_host_draws;	// draw entry calls
void *stubeng_host_target(uint32_t a, uint32_t app_base);

#endif

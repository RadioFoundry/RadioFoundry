// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A task's saved pc at a kernel wait, from the two halfwords of the instruction before it (crash_cm.c)
#ifndef CM_YIELD_H
#define CM_YIELD_H
#include <stdbool.h>
#include <stdint.h>

// The instruction before a waiting task's pc: the yield's ISB (portmacro.h) on the M3/M4, the yield's DSB on the M33
// (which takes the pended PendSV with pc at the ISB), or the MSR BASEPRI of a critical section's exit, where a yield
// the section held back is taken
static inline bool cm_yield_before(uint16_t h0, uint16_t h1)
{
	return (h0 == 0xF3BFu && (h1 == 0x8F6Fu || h1 == 0x8F4Fu)) || ((h0 & 0xFFF0u) == 0xF380u && h1 == 0x8811u);
}

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// cm_yield_before: which instruction ahead of a task's saved pc marks a kernel wait (platform/cortexm/cm_yield.h)
#include <stdio.h>
#include "cm_yield.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
	CHECK(cm_yield_before(0xF3BFu, 0x8F6Fu));	// isb sy: the M4's yield, pc after it
	CHECK(cm_yield_before(0xF3BFu, 0x8F4Fu));	// dsb sy: the M33's yield, pc at the isb
	CHECK(cm_yield_before(0xF380u, 0x8811u));	// msr basepri, r0: a critical section's exit
	CHECK(cm_yield_before(0xF381u, 0x8811u));	// msr basepri, r1
	CHECK(!cm_yield_before(0xF3BFu, 0x8F5Fu));	// dmb sy: no wait
	CHECK(!cm_yield_before(0xF8C3u, 0x2D04u));	// str.w: the PENDSVSET store
	CHECK(!cm_yield_before(0xF380u, 0x8810u));	// msr primask
	printf("cmYieldTest: %s\n", fails ? "FAILED" : "PASSED");
	return fails != 0;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The device layer's lock between tasks (bt_dev.c lock): the key scan, the host link and the start-up task share the
// parser, the stream and the requests, and the port's lock only keeps out its interrupt. The kernel's interrupts are
// masked, so no task switch comes: every section under the lock is short and never waits. Inline, as a mutex's take
// or the port's critical section call is too deep for the key scan's stack. Before the scheduler runs there is one
// task and the lock is a no-op
#include "bt_dev.h"
#include "FreeRTOS.h"
#include "task.h"

static UBaseType_t saved;	// the mask before the outermost lock (only the holder touches it, masked)
static uint8_t depth;

void bt_dev_task_lock(void)
{
	if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		UBaseType_t m = portSET_INTERRUPT_MASK_FROM_ISR();
		if (depth++ == 0u) {
			saved = m;
		}
	}
}

void bt_dev_task_unlock(void)
{
	if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && depth != 0u && --depth == 0u) {
		portCLEAR_INTERRUPT_MASK_FROM_ISR(saved);
	}
}

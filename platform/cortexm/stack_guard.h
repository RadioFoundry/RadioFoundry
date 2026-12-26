// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Stack guards (docs/dev/stack-check.md): the MPU makes 32 bytes near the bottom of the main stack and of the running
// task's stack read-only, so a stack that runs into its margin faults at the first push there (the crash log keeps it,
// docs/spec/crash-log.md) instead of going on to write over the RAM below. The guard is the first 32-byte block of
// the stack's own margin, which no measured call chain reaches (docs/dev/stack-check.md): no RAM of its own. Reads
// stay allowed, so FreeRTOS' overflow check and the free-stack readouts work as before.
//
// Region 7 is the running task's, moved at every switch (FreeRTOSConfig.h traceTASK_SWITCHED_IN, interrupts masked);
// region 6 the main stack's, set once. Everything else keeps the default memory map (PRIVDEFENA): every task runs
// privileged. A part without the MPU runs without guards. Included from FreeRTOSConfig.h: no CMSIS, no FreeRTOS type.
#ifndef CORTEXM_STACK_GUARD_H
#define CORTEXM_STACK_GUARD_H

#include <stdbool.h>
#include <stdint.h>

#define SG_MPU_TYPE	(*(volatile uint32_t *)0xE000ED90u)
#define SG_MPU_CTRL	(*(volatile uint32_t *)0xE000ED94u)
#define SG_MPU_RNR	(*(volatile uint32_t *)0xE000ED98u)
#define SG_MPU_RBAR	(*(volatile uint32_t *)0xE000ED9Cu)
#define SG_MPU_RASR	(*(volatile uint32_t *)0xE000EDA0u)
#define SG_BYTES	32u
#define SG_REGION_MSP	6u
#define SG_REGION_TASK	7u
#define SG_RBAR_VALID	0x10u
// Never executed (XN), read-only (AP 0b101: privileged read, unprivileged none), normal write-back memory as the
// default map's SRAM (TEX 1, C, B), 32 bytes (SIZE log2(32) - 1), on
#define SG_RASR		((1u << 28) | (5u << 24) | (1u << 19) | (1u << 17) | (1u << 16) | (4u << 1) | 1u)

// The guard: the first 32-byte block at or above the stack's lowest address, within its lowest 56 bytes
static inline uint32_t stack_guard_at(const void *lowest)
{
	return ((uint32_t)(uintptr_t)lowest + SG_BYTES - 1u) & ~(SG_BYTES - 1u);
}

// Before the scheduler starts: the main stack's guard (msp_lowest: the linker's _end), the MPU on
static inline void stack_guard_init(const void *msp_lowest)
{
	if (((SG_MPU_TYPE >> 8) & 0xFFu) <= SG_REGION_TASK) {
		return;		// no MPU, or too few regions
	}
	SG_MPU_CTRL = 0;
	SG_MPU_RNR = SG_REGION_TASK;
	SG_MPU_RASR = 0;	// set at the first task's start (vTaskStartScheduler's traceTASK_SWITCHED_IN)
	SG_MPU_RNR = SG_REGION_MSP;
	SG_MPU_RBAR = stack_guard_at(msp_lowest);
	SG_MPU_RASR = SG_RASR;
	SG_MPU_CTRL = 5u;	// PRIVDEFENA, ENABLE
	__asm__ volatile ("dsb\n\tisb" ::: "memory");
}

// The kernel's switch to a task (pxStack: its stack's lowest address). RBAR's VALID bit selects the region in the
// same write. The barriers make the next instruction see the new region
static inline void stack_guard_switch(const void *task_lowest)
{
	if (SG_MPU_CTRL & 1u) {
		SG_MPU_RBAR = stack_guard_at(task_lowest) | SG_RBAR_VALID | SG_REGION_TASK;
		SG_MPU_RASR = SG_RASR;
		__asm__ volatile ("dsb\n\tisb" ::: "memory");
	}
}

// The guards are on: the MPU is there and stack_guard_init turned it on
static inline bool stack_guard_on(void)
{
	return (SG_MPU_CTRL & 1u) != 0;
}

// The debug link's stack test (hal_crash_stack_probe): a write at the running task's guard, where region 7 points
static inline void stack_guard_probe(void)
{
	if (SG_MPU_CTRL & 1u) {
		SG_MPU_RNR = SG_REGION_TASK;
		*(volatile uint32_t *)(uintptr_t)(SG_MPU_RBAR & ~(SG_BYTES - 1u)) = 0;
	}
}

#endif

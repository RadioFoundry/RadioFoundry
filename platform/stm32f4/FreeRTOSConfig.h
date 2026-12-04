// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS for the STM32F4 radios (docs/spec/hardware-dm1701.md 3.1, hardware-md380.md 3: kernel at the lowest
// priority, max syscall 4)
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>
extern uint32_t SystemCoreClock;
#ifndef __ASSEMBLER__
#include "app/rtos_heap.h"	// the heap's least size
#endif

#define configUSE_PREEMPTION			1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION	1
#define configCPU_CLOCK_HZ			(SystemCoreClock)
#define configTICK_RATE_HZ			1000
#define configMAX_PRIORITIES			7
#if CONFIG_CRASH_LOG
#define configMINIMAL_STACK_SIZE		144	// the idle task: a configASSERT in the kernel captures on it (make stack-check)
#else
#define configMINIMAL_STACK_SIZE		128
#endif
// Task stacks and kernel objects are statics in the CCM (app/rtos_static.h, platform.mk RFOUNDRY_RTOS_RAM_SECTION).
// The heap (heap_5) is the rest of the CCM, from the linker (ccm.c, common.ld): this is the least it may be, the
// core's buffers made on demand and the DMR soft combiner (hrc/dmr_glue.c) while DMR runs
#define RTOS_HEAP_PLATFORM			(CONFIG_DMR ? RTOS_HEAP_BLOCK(RTOS_HEAP_DMR_SOFT) : 0u)
#define RTOS_HEAP_NEED_COUNT			(RTOS_HEAP_CORE_COUNT + (CONFIG_DMR ? 1u : 0u))
#define configTOTAL_HEAP_SIZE			RTOS_HEAP_SIZE(RTOS_HEAP_CORE + RTOS_HEAP_PLATFORM,	\
							       RTOS_HEAP_MAX(RTOS_HEAP_CORE_LARGEST, RTOS_HEAP_PLATFORM),	\
							       RTOS_HEAP_NEED_COUNT)
#define configMAX_TASK_NAME_LEN			12
#define configUSE_16_BIT_TICKS			0
#define configIDLE_SHOULD_YIELD			1
#define configUSE_MUTEXES			1
#define configUSE_RECURSIVE_MUTEXES		1
#define configUSE_COUNTING_SEMAPHORES		1
#define configQUEUE_REGISTRY_SIZE		0
#define configUSE_TASK_NOTIFICATIONS		1
#define configSUPPORT_STATIC_ALLOCATION		1
// Every task, queue, lock and timer has memory of its own (app/rtos_static.h): without dynamic allocation FreeRTOS
// declares no dynamic create function, so a call to one fails to compile. The heap's own file is built with
// RFOUNDRY_RTOS_HEAP (the Makefile): pvPortMalloc stays for the buffers in app/rtos_heap.h. No other file's types
// depend on the switch there
#ifdef RFOUNDRY_RTOS_HEAP
#define configSUPPORT_DYNAMIC_ALLOCATION	1
#else
#define configSUPPORT_DYNAMIC_ALLOCATION	0
#endif
#define configUSE_IDLE_HOOK			1	// the watchdog feed (core/app/watchdog.c)
#define configUSE_TICK_HOOK			1
#define configCHECK_FOR_STACK_OVERFLOW		2
#define configUSE_MALLOC_FAILED_HOOK		1
#define configUSE_TIMERS			1
#define configTIMER_TASK_PRIORITY		(configMAX_PRIORITIES - 1)
#define configTIMER_QUEUE_LENGTH		8
#define configTIMER_TASK_STACK_DEPTH		256
#if __has_include("stack_sizes.h")
#include "stack_sizes.h"	// this build's own task stacks with STACK_SIZES=1 (docs/dev/stack-check.md)
#endif
#ifdef STACK_WORDS_PRVIDLETASK
#undef configMINIMAL_STACK_SIZE
#define configMINIMAL_STACK_SIZE	STACK_WORDS_PRVIDLETASK
#endif
#ifdef STACK_WORDS_PRVTIMERTASK
#undef configTIMER_TASK_STACK_DEPTH
#define configTIMER_TASK_STACK_DEPTH	STACK_WORDS_PRVTIMERTASK
#endif
#define configUSE_TRACE_FACILITY		0
#define configUSE_STATS_FORMATTING_FUNCTIONS	0

// Every task's handle for the debug link's tasks view, its least free stack (core/app/task_stack.c)
#if CONFIG_TASK_STACKS && !defined(__ASSEMBLER__)
#include "app/task_stack.h"
#define traceTASK_CREATE(tcb)			task_stack_created(tcb)
#define traceTASK_DELETE(tcb)			task_stack_deleted(tcb)
#endif
// The MPU's guard follows the running task's stack (../cortexm/stack_guard.h), in every build
#ifndef __ASSEMBLER__
#include "../cortexm/stack_guard.h"
#define traceTASK_SWITCHED_IN()			stack_guard_switch(pxCurrentTCB->pxStack)
#endif

#define INCLUDE_vTaskPrioritySet		1
#define INCLUDE_uxTaskPriorityGet		1
#define INCLUDE_vTaskDelete			1
#define INCLUDE_vTaskSuspend			1
#define INCLUDE_vTaskDelayUntil			1
#define INCLUDE_vTaskDelay			1
#define INCLUDE_xTaskGetSchedulerState		1
#define INCLUDE_xTaskGetCurrentTaskHandle	1
#define INCLUDE_uxTaskGetStackHighWaterMark	1

#define configPRIO_BITS				4
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY		15
// Even, so it survives a part with 3 priority bits: the APM32F405/407 clones keep only the top 3 bits of each priority,
// and the kernel's start-up check fails on a level they can't hold (an odd one), every boot (gotchas.md 13.11). Only
// the HR_C5000's voice port read is at 4 (platform/cortexm/hrc/dmr_glue.c), and every bus transfer must mask it
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY	4
#define configKERNEL_INTERRUPT_PRIORITY		(configLIBRARY_LOWEST_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
#define configMAX_SYSCALL_INTERRUPT_PRIORITY	(configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))

// A failed assertion: with the crash log, kept (the line, the caller) and the radio restarts (core/crash/crash.h)
#if CONFIG_CRASH_LOG && !defined(__ASSEMBLER__)
void crash_assert(unsigned line) __attribute__((noreturn));
#define configASSERT(x)				do { if (!(x)) { crash_assert(__LINE__); } } while (0)
#else
#define configASSERT(x)				do { if (!(x)) { __asm volatile ("cpsid i"); for (;;) {} } } while (0)
#endif

#define vPortSVCHandler				SVC_Handler
#define xPortPendSVHandler			PendSV_Handler
// SysTick_Handler is platform/stm32f4/time.c's: the hang check, then xPortSysTickHandler

#endif

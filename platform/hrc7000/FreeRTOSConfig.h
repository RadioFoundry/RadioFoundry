// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS for the HR_C7000 radios (CK803S; one interrupt level, no priorities: platform/hrc7000/freertos)
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>
#include "clock_hz.h"
#ifndef __ASSEMBLER__
#include "app/rtos_heap.h"	// the heap's size
#endif

#define configUSE_PREEMPTION			1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION	0
#define configCPU_CLOCK_HZ			HRC_CPU_HZ	// 168 MHz unless board.mk sets it (clock_hz.h)
#define configTICK_RATE_HZ			1000
#define configMAX_PRIORITIES			7
#if CONFIG_CRASH_LOG
#define configMINIMAL_STACK_SIZE		144	// the idle task: a configASSERT in the kernel captures on it (make stack-check)
#else
#define configMINIMAL_STACK_SIZE		128
#endif
// Task stacks and kernel objects are statics (app/rtos_static.h). The heap holds the buffers made on demand: the
// core's, the DMR soft combiner (dmr_glue.c) while DMR runs and the FM receive ring (fm_rx_audio.c) while APRS
// listens, which only the DMR glue's FM copy feeds (fm_rx_audio.c start)
#define HRC_HEAP_FM_RX				2048u	// fm_rx_audio.c: RING samples
#define RTOS_HEAP_PLATFORM_DMR			(CONFIG_DMR ? RTOS_HEAP_BLOCK(RTOS_HEAP_DMR_SOFT) : 0u)
#define RTOS_HEAP_PLATFORM_FM			(CONFIG_APRS_RX && CONFIG_DMR ? RTOS_HEAP_BLOCK(HRC_HEAP_FM_RX) : 0u)
#define RTOS_HEAP_NEED_COUNT			(RTOS_HEAP_CORE_COUNT + (RTOS_HEAP_PLATFORM_DMR ? 1u : 0u) +	\
						 (RTOS_HEAP_PLATFORM_FM ? 1u : 0u))
#define RTOS_HEAP_NEED				RTOS_HEAP_SIZE(RTOS_HEAP_CORE + RTOS_HEAP_PLATFORM_DMR + RTOS_HEAP_PLATFORM_FM,	\
							       RTOS_HEAP_MAX(RTOS_HEAP_CORE_LARGEST,				\
									     RTOS_HEAP_MAX(RTOS_HEAP_PLATFORM_DMR, RTOS_HEAP_PLATFORM_FM)),	\
							       RTOS_HEAP_NEED_COUNT)
// main() runs on the heap's top before the scheduler starts (common.ld _Min_Stack_Size, 2 KB, below heap_4's 8-byte
// end marker), so the heap is at least that and the marker, aligned: nothing is allocated before the scheduler runs
#define HRC_STARTUP_STACK			2048u
#ifndef configTOTAL_HEAP_SIZE
#define configTOTAL_HEAP_SIZE			RTOS_HEAP_MAX(RTOS_HEAP_NEED, HRC_STARTUP_STACK + 16u)
#endif
// ucHeap is ours (main.c), in a section the linker script puts last: main() runs on its top before the scheduler
// starts, and the heap gets that RAM afterwards (common.ld)
#define configAPPLICATION_ALLOCATED_HEAP	1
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

#define INCLUDE_vTaskPrioritySet		1
#define INCLUDE_uxTaskPriorityGet		1
#define INCLUDE_vTaskDelete			1
#define INCLUDE_vTaskSuspend			1
#define INCLUDE_vTaskDelayUntil			1
#define INCLUDE_vTaskDelay			1
#define INCLUDE_xTaskGetSchedulerState		1
#define INCLUDE_xTaskGetCurrentTaskHandle	1
#define INCLUDE_uxTaskGetStackHighWaterMark	1

// A failed assertion: with the crash log, kept (the line, the caller) and the radio restarts (core/crash/crash.h)
#if CONFIG_CRASH_LOG && !defined(__ASSEMBLER__)
void crash_assert(unsigned line) __attribute__((noreturn));
#define configASSERT(x)				do { if (!(x)) { crash_assert(__LINE__); } } while (0)
#else
#define configASSERT(x)				do { if (!(x)) { __asm__ volatile ("psrclr ie"); for (;;) {} } } while (0)
#endif

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS for the GD32F30x radios: kernel at the lowest priority, max syscall 4, as on the STM32F4 radios
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>
extern uint32_t SystemCoreClock;
#ifndef __ASSEMBLER__
#include "app/rtos_heap.h"	// the heap's size
#endif

#define configUSE_PREEMPTION			1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION	1
#define configCPU_CLOCK_HZ			(SystemCoreClock)
#define configTICK_RATE_HZ			1000
#define configMAX_PRIORITIES			7
#if CONFIG_CRASH_LOG
#define configMINIMAL_STACK_SIZE		144	// the idle task: a configASSERT in the kernel captures on it (make stack-check)
#else
#define configMINIMAL_STACK_SIZE		136	// the idle task (make stack-check)
#endif
// Task stacks and kernel objects are statics (app/rtos_static.h); the heap holds the core's buffers made on demand
#define RTOS_HEAP_NEED_COUNT			RTOS_HEAP_CORE_COUNT
#define configTOTAL_HEAP_SIZE			RTOS_HEAP_SIZE(RTOS_HEAP_CORE, RTOS_HEAP_CORE_LARGEST, RTOS_HEAP_NEED_COUNT)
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
// No software timers on these radios: no timer task, nor RAM for its stack and queue
#define configUSE_TIMERS			0
#if __has_include("stack_sizes.h")
#include "stack_sizes.h"	// this build's own task stacks with STACK_SIZES=1 (docs/dev/stack-check.md)
#endif
#ifdef STACK_WORDS_PRVIDLETASK
#undef configMINIMAL_STACK_SIZE
#define configMINIMAL_STACK_SIZE	STACK_WORDS_PRVIDLETASK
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
// SysTick_Handler is platform/gd32f30x/time.c's: the hang check, then xPortSysTickHandler

#endif

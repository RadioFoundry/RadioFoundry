// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RTOS objects with memory of their own (configSUPPORT_STATIC_ALLOCATION).
//
// Each macro below is one call to a FreeRTOS ...Static create function, with the storage it needs declared static at
// the call site: a task's control block, a queue's items, a lock's control block. A task's stack is a symbol named
// after its entry (RTOS_STACK), sized for the build at the link. The linker places them
// with the other statics (RFOUNDRY_RTOS_RAM, the platform's choice of RAM), so the map shows each one by object file
// and a build that doesn't fit fails to link instead of failing to create a task at start-up. Each call site holds one
// object: it runs once, or only while its handle is NULL (as the lazy ones do). A task that deletes itself keeps its
// stack, so its call site never creates it again. The arguments are those of the dynamic create functions; a task's
// entry is a plain function name (its storage is named after it), and no two call sites share one.
//
// The idle and timer tasks get theirs from the kernel's application callbacks (rtos_static.c). What still comes from
// the RTOS heap: app/rtos_heap.h. Only the heap's own file is built with dynamic allocation (the platform's
// FreeRTOSConfig.h), so xTaskCreate, xQueueCreate, xSemaphoreCreateMutex and the other dynamic creates fail to compile.
#ifndef RTOS_STATIC_H
#define RTOS_STATIC_H

#include <stdint.h>
#include "config.h"
#include "FreeRTOS.h"
#include "task.h"

// The section the platform keeps task stacks and kernel objects in (RFOUNDRY_RTOS_RAM_SECTION, zeroed at start-up
// like .bss), else ordinary .bss. Nothing on a stack may be a DMA buffer where that RAM is CPU only
#ifdef RFOUNDRY_RTOS_RAM_SECTION
#define RFOUNDRY_RTOS_RAM	__attribute__((section(RFOUNDRY_RTOS_RAM_SECTION)))
#else
#define RFOUNDRY_RTOS_RAM
#endif

// The stack of the task whose entry is fn, fn_stack, and its size in words, the value of the symbol fn_stack_words
// (RTOS_STACK_WORDS): core/app/task_stacks.c defines both at the size the stack check gave the task in this build
// (docs/dev/stack-check.md). The code holds neither, so a new size changes only the link. `words` is the task's fixed
// size, which the check starts from. A host build has a plain array of that size
#ifdef RFOUNDRY_SIZED_STACKS
#define RTOS_STACK(fn, words)	extern StackType_t fn##_stack[]; extern const char fn##_stack_words[]
#define RTOS_STACK_WORDS(fn)	((configSTACK_DEPTH_TYPE)(uintptr_t)fn##_stack_words)
#else
#define RTOS_STACK(fn, words)	static StackType_t fn##_stack[(words)] RFOUNDRY_RTOS_RAM __attribute__((aligned(8)))
#define RTOS_STACK_WORDS(fn)	((configSTACK_DEPTH_TYPE)(sizeof(fn##_stack) / sizeof(StackType_t)))
#endif

// xTaskCreate's arguments, handle (NULL or where the task's handle goes) last; it never fails
#define RTOS_TASK(fn, name, words, arg, prio, handle) do {							\
	RTOS_STACK(fn, (words));										\
	static StaticTask_t fn##_tcb RFOUNDRY_RTOS_RAM;								\
	rtos_task_create((fn), (name), RTOS_STACK_WORDS(fn), (arg), (prio), fn##_stack, &fn##_tcb, (handle));	\
} while (0)

// RTOS_TASK's call: xTaskCreateStatic, *handle set before the task can run (as xTaskCreate sets it), so a task of
// higher priority, or an interrupt it enables, never finds its handle NULL
void rtos_task_create(TaskFunction_t fn, const char *name, configSTACK_DEPTH_TYPE words, void *arg, UBaseType_t prio,
		      StackType_t *stack, StaticTask_t *tcb, TaskHandle_t *handle);

// xQueueCreateStatic: len items of size bytes
#define RTOS_QUEUE(len, size) __extension__ ({									\
	static uint8_t rtos_queue_items[(len) * (size)] RFOUNDRY_RTOS_RAM __attribute__((aligned(4)));		\
	static StaticQueue_t rtos_queue RFOUNDRY_RTOS_RAM;							\
	xQueueCreateStatic((len), (size), rtos_queue_items, &rtos_queue);					\
})

#define RTOS_MUTEX() __extension__ ({										\
	static StaticSemaphore_t rtos_mutex RFOUNDRY_RTOS_RAM;							\
	xSemaphoreCreateMutexStatic(&rtos_mutex);								\
})

#define RTOS_RECURSIVE_MUTEX() __extension__ ({									\
	static StaticSemaphore_t rtos_rmutex RFOUNDRY_RTOS_RAM;							\
	xSemaphoreCreateRecursiveMutexStatic(&rtos_rmutex);							\
})

#define RTOS_BINARY() __extension__ ({										\
	static StaticSemaphore_t rtos_binary RFOUNDRY_RTOS_RAM;							\
	xSemaphoreCreateBinaryStatic(&rtos_binary);								\
})

#define RTOS_TIMER(name, period, reload, id, cb) __extension__ ({						\
	static StaticTimer_t rtos_timer RFOUNDRY_RTOS_RAM;							\
	xTimerCreateStatic((name), (period), (reload), (id), (cb), &rtos_timer);				\
})

#endif

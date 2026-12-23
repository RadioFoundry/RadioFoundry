// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RTOS_TASK's create, and the kernel's own tasks' memory (configSUPPORT_STATIC_ALLOCATION): the idle task's and the
// timer task's stacks and control blocks, with the other tasks' (rtos_static.h). The kernel asks for them when the
// scheduler starts
#include <stdbool.h>
#include "app/rtos_static.h"
#include "FreeRTOS.h"
#include "task.h"
#include "timers.h"

_Static_assert(RTOS_HEAP_NEED_COUNT <= RTOS_HEAP_COUNT_MAX, "RTOS_HEAP_SIZE is checked for fewer blocks");

void rtos_task_create(TaskFunction_t fn, const char *name, configSTACK_DEPTH_TYPE words, void *arg, UBaseType_t prio,
		      StackType_t *stack, StaticTask_t *tcb, TaskHandle_t *handle)
{
	// Once the scheduler runs, the new task could run, and its interrupts fire, between the create and the store
	bool running = xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED;
	if (running) {
		vTaskSuspendAll();
	}
	TaskHandle_t h = xTaskCreateStatic(fn, name, words, arg, prio, stack, tcb);
	if (handle != NULL) {
		*handle = h;
	}
	if (running) {
		(void)xTaskResumeAll();
	}
}

void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack, configSTACK_DEPTH_TYPE *words)
{
	static StackType_t idle_stack[configMINIMAL_STACK_SIZE] RFOUNDRY_RTOS_RAM __attribute__((aligned(8)));
	static StaticTask_t idle_tcb RFOUNDRY_RTOS_RAM;

	*tcb = &idle_tcb;
	*stack = idle_stack;
	*words = configMINIMAL_STACK_SIZE;
}

#if configUSE_TIMERS
void vApplicationGetTimerTaskMemory(StaticTask_t **tcb, StackType_t **stack, configSTACK_DEPTH_TYPE *words)
{
	static StackType_t timer_stack[configTIMER_TASK_STACK_DEPTH] RFOUNDRY_RTOS_RAM __attribute__((aligned(8)));
	static StaticTask_t timer_tcb RFOUNDRY_RTOS_RAM;

	*tcb = &timer_tcb;
	*stack = timer_stack;
	*words = configTIMER_TASK_STACK_DEPTH;
}
#endif

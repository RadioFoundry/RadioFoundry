// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 modem glue (platform/hrc7000/dmr_glue.c, included below) on plain memory, for the tests of what happens
// when one task preempts another inside it. The test sets at_point, which is called wherever the simulated CPU could
// switch tasks: each restore of the interrupt state that leaves interrupts on, and any point the test adds. Not
// simulated: interrupt delivery, the PA timer and an air session (CONFIG_AIR is off)
#ifndef HRC7000_GLUE_HARNESS_H
#define HRC7000_GLUE_HARNESS_H

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "app/rtos_heap.h"
#include "modem/hrc7000/hrc7000.h"

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); putchar('\n'); } } while (0)

// --- FreeRTOS and platform.h, as far as the glue uses them ---

#define pdFALSE 0
#define pdTRUE 1
#define configMAX_PRIORITIES 7
#define configSTACK_DEPTH_TYPE unsigned
#define pdMS_TO_TICKS(x) (x)
#define portYIELD_FROM_ISR(x) ((void)(x))
typedef void *TaskHandle_t;
typedef unsigned StackType_t;
typedef struct { int x; } StaticTask_t;
typedef void (*TaskFunction_t)(void *);
typedef unsigned UBaseType_t;
typedef int BaseType_t;

#define PLATFORM_HRC7000_H
#define HRC_FLASHFUNC
#define TIMER_PA 3
enum { IRQ_TIMER3 = 3, IRQ_MODEM_SYS = 29, IRQ_MODEM_TS_TX = 30, IRQ_MODEM_TS_RX = 31, IRQ_MODEM_RF_TX = 32 };

// The interrupt controller, as platform/hrc7000/irq.c drives it. A set bit masks a source
#define MODEM_0		0xE0000000u	// PIC_MASK: sources 29, 30, 31
#define MODEM_1		0x1u		// PIC_MASK_1: source 32
#define MODEM_ALL	(MODEM_0 | MODEM_1)

static uint32_t PIC_MASK, PIC_MASK_1, PIC_INT_ST, PIC_INT_ST_1;
static uint32_t irq_off;	// interrupts off in the CPU: no task switch either
static uint32_t now = 1000000u;	// µs

static void task_point(void);

static uint32_t hrc_irq_save(void)
{
	uint32_t was = irq_off;
	irq_off = 1;
	return was;
}

static void hrc_irq_restore(uint32_t s)
{
	irq_off = s;
	task_point();
}

static void hrc_irq_enable(uint8_t source, bool on)
{
	uint32_t s = hrc_irq_save();
	uint32_t *mask = source < 32 ? &PIC_MASK : &PIC_MASK_1;
	uint32_t bit = 1u << (source & 31u);
	*mask = on ? *mask & ~bit : *mask | bit;
	hrc_irq_restore(s);
}

static uint32_t modem_masked(void)
{
	return (PIC_MASK & MODEM_0) | (PIC_MASK_1 & MODEM_1);
}

static uint32_t hrc_modem_irqs_mask(void)
{
	uint32_t s = hrc_irq_save();
	uint32_t saved = modem_masked();
	PIC_MASK |= MODEM_0;
	PIC_MASK_1 |= MODEM_1;
	hrc_irq_restore(s);
	return saved;
}

static void hrc_modem_irqs_restore(uint32_t saved)
{
	uint32_t s = hrc_irq_save();
	PIC_MASK = (PIC_MASK & ~MODEM_0) | (saved & MODEM_0);
	PIC_MASK_1 = (PIC_MASK_1 & ~MODEM_1) | (saved & MODEM_1);
	hrc_irq_restore(s);
}

static void hrc_irq_register(uint8_t source, void (*fn)(void)) { (void)fn; hrc_irq_enable(source, false); }
static void hrc_timer_oneshot(uint8_t n, uint32_t us) { (void)n; (void)us; }
static void hrc_timer_ack(uint8_t n) { (void)n; }
static void hrc_timer_stop(uint8_t n) { (void)n; }
static void hrc_barrier(void) { }
static bool hrc_in_isr(void) { return false; }
static uint32_t hrc_micros(void) { return now; }
uint32_t hal_millis(void) { return now / 1000u; }
static void xTaskNotifyGive(TaskHandle_t t) { (void)t; }
static void vTaskNotifyGiveFromISR(TaskHandle_t t, BaseType_t *w) { (void)t; (void)w; }
static void *pvPortMalloc(size_t n) { return malloc(n); }
static void vPortFree(void *p) { free(p); }

static jmp_buf pass_done;
static unsigned takes;

static unsigned ulTaskNotifyTake(int clear, unsigned timeout)
{
	(void)clear;
	(void)timeout;
	if (takes++ != 0) {
		longjmp(pass_done, 1);
	}
	return 0;
}

static TaskFunction_t modem_task;

void rtos_task_create(TaskFunction_t f, const char *n, unsigned z, void *a, UBaseType_t p, StackType_t *s,
		      StaticTask_t *t, TaskHandle_t *h)
{
	(void)n; (void)z; (void)a; (void)p; (void)s; (void)t;
	modem_task = f;
	*h = (void *)1;
}

#include "../../platform/hrc7000/dmr_glue.c"

void hrc_rfburst_init(hrc7000_t *m, const hrc_rfburst_board_t *b) { (void)m; (void)b; }
void hrc_rfburst_switch(bool tx, bool continuous, uint32_t tick) { (void)tx; (void)continuous; (void)tick; }
void hrc_audio_pcm_tx_gate(void) { }
void hrc_audio_pcm_gate_reset(void) { }
void hrc_audio_pcm_gate_stats(uint32_t *a, uint32_t *b, uint32_t *c) { *a = *b = *c = 0; }
void hrc_audio_pcm_stats(uint32_t *a, uint32_t *b, uint32_t *c) { *a = *b = *c = 0; }

// --- For the tests ---

static void (*at_point)(void);
static bool in_point;		// the preempting task runs to its end: nothing preempts it here

// Whatever preempts whom, the modem sources stay masked while a task is inside the lock
static void task_point(void)
{
	if (irq_off) {
		return;
	}
	CHECK(lock_depth == 0 || modem_masked() == MODEM_ALL, "inside the lock: masked %08X", (unsigned)modem_masked());
	if (at_point != NULL && !in_point) {
		in_point = true;
		at_point();
		in_point = false;
	}
}

// One pass of the modem task's loop
static inline void modem_task_pass(void)
{
	takes = 0;
	if (setjmp(pass_done) == 0) {
		modem_task(NULL);
	}
}

static uint32_t regs[0x4000];
static uint8_t buf[0x8000];
static hrc7000_t modem;
static const hrc_dmr_board_t board;

// As after a start: no mode, the modem sources masked
static inline void glue_reset(void)
{
	at_point = NULL;
	memset(regs, 0, sizeof regs);
	PIC_MASK = PIC_MASK_1 = 0xFFFFFFFFu;
	active = false;
	hrc7000_attach(&modem, regs, buf);
	hrc_dmr_board_init(&modem, &board);
	hrc_dmr_stats_reset();
}

#endif

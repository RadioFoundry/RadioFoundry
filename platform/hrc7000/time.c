// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Open25-DM32 Authors
// Time base (docs/spec/hardware-dm32.md 3.4): timer 2 runs free at APB 84 MHz with its interrupt masked and is read as
// a cycle counter, so the millisecond clock works before the scheduler and inside critical sections. Its 32-bit count
// wraps every 51 s; every read folds the cycles since the last one into microsecond and millisecond counts (32 bits,
// the remainders carried: no 64-bit division) and the RTOS tick hook reads it every millisecond.
// Timer 1 is the RTOS tick, timer 3 the DMR PA one-shot (hrc_timer_oneshot), timer 4 the AFSK FIFO top-up,
// timer 5 a board's burst waits and timer 6 the PCM FIFO's space checks / deferred writes.
#include "config.h"
#include "platform.h"
#include "hal_time.h"
#include "hal_watchdog.h"
#include "FreeRTOS.h"
#include "task.h"

#define CYCLES_PER_US	(HRC_APB_HZ / 1000000u)

extern void vPortTickHandler(void);

static uint32_t last;		// the cycle count at the last read
static uint32_t now_us, us_cycles;	// microseconds, and the cycles past the last one
static uint32_t now_ms, ms_us;	// milliseconds, and the microseconds past the last one

// Folds the cycles since the last call in (interrupts off: any task or interrupt may read the clock)
static void fold(void)
{
	uint32_t psr = hrc_irq_save();
	uint32_t now = hrc_cycles();
	uint32_t d = now - last;
	last = now;
	uint32_t q = d / CYCLES_PER_US;
	uint32_t r = d % CYCLES_PER_US + us_cycles;
	if (r >= CYCLES_PER_US) {
		r -= CYCLES_PER_US;
		q++;
	}
	now_us += q;
	us_cycles = r;
	uint32_t t = ms_us + q;
	now_ms += t / 1000u;
	ms_us = t % 1000u;
	hrc_irq_restore(psr);
}

void hrc_time_init(void)
{
	TMR_CTRL(TIMER_CLOCK) = TMR_CTRL_INT_MASK;	// stopped, free-running mode (counts down from 0xFFFFFFFF, wraps)
	TMR_LOAD(TIMER_CLOCK) = 0xFFFFFFFFu;
	TMR_CTRL(TIMER_CLOCK) = TMR_CTRL_INT_MASK | TMR_CTRL_EN;
	last = hrc_cycles();
	now_us = us_cycles = now_ms = ms_us = 0;
}

uint32_t hrc_micros(void)
{
	fold();
	return now_us;
}

uint32_t hal_millis(void)
{
	fold();
	return now_ms;
}

uint32_t hal_micros(void)
{
	fold();
	return now_us;
}

// The 84 MHz timer, half the 168 MHz CPU clock: not CPU cycles (docs/spec/m17.md 10.1)
uint32_t hal_cycles(void)
{
	return hrc_cycles();
}

void hal_delay_us(uint32_t n)
{
	// Under a millisecond the cycle counter alone: fold() divides twice with interrupts masked, about as long as the
	// 1 us a bit-banged bus asks for between edges, and the tick folds the clock often enough that a wait this short
	// misses no wrap. Measured on a radio with an FD6818: its 24-bit frames ran at 9 us a bit with the fold, 4.5 without
	if (n < 1000u) {
		uint32_t start = hrc_cycles();	// the cycle counter itself: hal_micros() counts whole microseconds, a 1 us delay could end at once
		while (hrc_cycles() - start < n * CYCLES_PER_US) {
		}
		return;
	}
	while (n > 0) {
		uint32_t step = n < 1000u ? n : 1000u;	// in steps: the count can't overflow, and the fold sees every wrap
		uint32_t start = hrc_cycles();
		while (hrc_cycles() - start < step * CYCLES_PER_US) {
		}
		n -= step;
		fold();
	}
}

void hal_delay_ms(uint32_t ms)
{
	if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && !hrc_in_isr()) {
		vTaskDelay(pdMS_TO_TICKS(ms));
	} else if (xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) {
		for (uint32_t i = 0; i < ms; i++) {	// start-up: no idle task yet, so the waits feed the watchdog
			hal_delay_us(1000u);
			hal_watchdog_feed();
		}
	} else {
		hal_delay_us(ms * 1000u);
	}
}

void hrc_tick_start(uint32_t hz)
{
	TMR_CTRL(TIMER_TICK) = TMR_CTRL_INT_MASK;
	TMR_LOAD(TIMER_TICK) = HRC_APB_HZ / hz;
	TMR_CTRL(TIMER_TICK) = TMR_CTRL_PERIODIC;
	hrc_timer_ack(TIMER_TICK);
	TMR_CTRL(TIMER_TICK) = TMR_CTRL_PERIODIC | TMR_CTRL_EN;
	hrc_irq_register(IRQ_TIMER1, vPortTickHandler);
	hrc_irq_enable(IRQ_TIMER1, true);
}

void hrc_timer_oneshot(uint8_t n, uint32_t us)
{
	// The timers have no one-shot mode: free-running mode with the handler stopping it at the first expiry
	TMR_CTRL(n) = TMR_CTRL_INT_MASK;
	TMR_LOAD(n) = us * CYCLES_PER_US;
	hrc_timer_ack(n);
	TMR_CTRL(n) = TMR_CTRL_EN;
}

void hrc_timer_periodic(uint8_t n, uint32_t us)
{
	TMR_CTRL(n) = TMR_CTRL_INT_MASK;
	TMR_LOAD(n) = us * CYCLES_PER_US;
	TMR_CTRL(n) = TMR_CTRL_PERIODIC;
	hrc_timer_ack(n);
	TMR_CTRL(n) = TMR_CTRL_PERIODIC | TMR_CTRL_EN;
}

void hrc_timer_stop(uint8_t n)
{
	TMR_CTRL(n) = TMR_CTRL_INT_MASK;
	hrc_timer_ack(n);
}

static void (*volatile symbol_fn)(void);

static void symbol_isr(void)
{
	hrc_timer_ack(TIMER_AFSK);
	if (symbol_fn != NULL) {	// set before the interrupt is enabled and never cleared
		symbol_fn();
	}
}

void hrc_symbol_timer_start(uint32_t us, void (*fn)(void))
{
	symbol_fn = fn;
	hrc_irq_register(IRQ_TIMER4, symbol_isr);
	hrc_irq_enable(IRQ_TIMER4, true);
	hrc_timer_periodic(TIMER_AFSK, us);
}

void hrc_symbol_timer_stop(void)
{
	hrc_timer_stop(TIMER_AFSK);
	hrc_irq_enable(IRQ_TIMER4, false);
}

void vApplicationTickHook(void)
{
#if CONFIG_TASK_CPU
	(void)task_cpu_clock();
#endif
	fold();
	hrc_irq_stack_check();
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Time: a millisecond clock that works before and after the RTOS starts
#ifndef HAL_TIME_H
#define HAL_TIME_H

#include <stdint.h>

uint32_t hal_millis(void);
// Microseconds, wraps every 71 minutes: for timing inside a millisecond
uint32_t hal_micros(void);
// Platform cycle counter: CPU cycles, or a fixed-rate timer on a platform without a cycle counter (its time.c says
// which). Use an unsigned difference to measure across a wrap.
uint32_t hal_cycles(void);
// Sleeps the calling task once the RTOS runs; busy-waits before that
void hal_delay_ms(uint32_t ms);
// Always a busy wait
void hal_delay_us(uint32_t us);
// The idle task's wait for the next interrupt with the core stopped, where the platform's clock keeps time through it;
// elsewhere it returns at once (core/app/watchdog.c)
void hal_idle_wait(void);

#endif

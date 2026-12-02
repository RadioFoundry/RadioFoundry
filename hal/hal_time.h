// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Time: a millisecond clock that works before and after the RTOS starts, and the radio's own clock (UTC)
#ifndef HAL_TIME_H
#define HAL_TIME_H

#include <stdint.h>
#include <stdbool.h>

uint32_t hal_millis(void);
// Microseconds, wraps every 71 minutes: for timing inside a millisecond
uint32_t hal_micros(void);
// Sleeps the calling task once the RTOS runs; busy-waits before that
void hal_delay_ms(uint32_t ms);
// Always a busy wait
void hal_delay_us(uint32_t us);

// The radio's own clock: UTC seconds since 1970-01-01, kept by an RTC in the backup domain, so it goes on while the
// radio is off where the board keeps that domain supplied. valid() is false when this radio has no clock at all and when
// it has not been set since the domain lost its content (a board without such a supply, a battery taken out): the time
// is unknown then, not 1970. A GPS fix sets it (position.c)
bool hal_time_valid(void);
uint32_t hal_time_utc(void);
// Set it, Unix seconds UTC. false when this radio has no clock
bool hal_time_set(uint32_t unix_utc);

#endif

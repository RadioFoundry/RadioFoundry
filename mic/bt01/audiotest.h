// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: bench controls for the microphone path (audiotest.c)
#ifndef BT01_AUDIOTEST_H
#define BT01_AUDIOTEST_H

#include <stdint.h>
#include <stdbool.h>

bool at_present(void);		// PC8: the audio chip's presence line
bool at_pa13(void);
void at_set_pa13(bool hi);
void at_tone(uint8_t level);
unsigned at_i2c_write(const uint8_t *p, unsigned n);
void at_i2c_speed(unsigned half_us);
unsigned at_i2c_scan(uint8_t *out, unsigned max, uint8_t *lines);
void at_i2c_idle_low(unsigned ms);

#endif

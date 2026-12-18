// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the battery log (batlog.c)
#ifndef BATLOG_H
#define BATLOG_H
#include <stdint.h>
void batlog_poll(void);
uint16_t batlog_last(unsigned which);	// the newest average: 0 PA1, 1 PC4 (0: none yet)
#endif

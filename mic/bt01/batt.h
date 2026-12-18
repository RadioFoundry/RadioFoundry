// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the battery meter (batt.c)
#ifndef BATT_H
#define BATT_H
#include <stdint.h>
#include <stdbool.h>
void batt_poll(void);
uint16_t batt_cv(void);		// the battery in 0.01 V as the stock firmware counts it; 0: no reading yet
uint8_t batt_bars(void);	// 0 (nearly empty) to 3
bool batt_low(void);		// at the stock firmware's low battery level
#endif

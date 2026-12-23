// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for platform/k22f/platform.h, for gd77RadioTest: pins, DAC and ADC that the test records
#ifndef FAKE_K22F_PLATFORM_H
#define FAKE_K22F_PLATFORM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "k22f_pin.h"
#include "hal_system.h"

typedef enum { K22F_OK = 0, K22F_ERR_TIMEOUT } k22f_status_t;

#define SIM_SCGC6_DAC0		(1u << 31)
extern uint32_t SIM_SCGC6;
#define __DMB()			((void)0)

void k22f_pin_write(uint8_t pin, bool level);
bool k22f_pin_read(uint8_t pin);
void k22f_dac_init(void);
void k22f_dac_write(uint16_t value);
k22f_status_t k22f_adc_init(uint8_t inst);
uint16_t k22f_adc_read(uint8_t inst, uint8_t channel);
uint16_t k22f_reset_cause(void);
void k22f_reset(void);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for platform.h, for db25dPowerTest only: the pins and the ADC power_db25d.c uses, and the restart
// cause's words in the test's own memory
#ifndef PLATFORM_HRC7000_H
#define PLATFORM_HRC7000_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_crash.h"

extern crash_boot_t fake_kept;
#define HRC_CRASH_BOOT		((uintptr_t)&fake_kept)

void hrc_pin_out(uint8_t pin, bool level);
void hrc_pin_in(uint8_t pin);
void hrc_pin_write(uint8_t pin, bool level);
bool hrc_pin_read(uint8_t pin);
void hrc_adc_init(void);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A host test's stand-in for the platform's mcu_io.h: the pin and PWM calls the shared drivers make, recorded by the
// test (lineTapTest.c)
#ifndef FAKE_MCU_IO_H
#define FAKE_MCU_IO_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	uint32_t moder;
} mcu_gpio_t;

extern uint32_t SystemCoreClock;
void mcu_pin_analog(mcu_gpio_t *p, uint16_t pins);
void mcu_pin_af(mcu_gpio_t *p, uint16_t pins, uint8_t af, bool od);
bool mcu_pwm_init(uint8_t tim, uint8_t ch, uint32_t hz, uint16_t steps);
void mcu_pwm_set(uint8_t tim, uint8_t ch, uint16_t duty);

#endif

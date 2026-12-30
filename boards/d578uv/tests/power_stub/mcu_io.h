// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for mcu_io.h, for d578uvPowerTest only: the pins and the ADC power_d578uv.c uses, and the reset
#ifndef MCU_IO_H
#define MCU_IO_H

#include <stdbool.h>
#include <stdint.h>

typedef int mcu_gpio_t;
typedef enum { MCU_PULL_NONE, MCU_PULL_UP, MCU_PULL_DOWN } mcu_pull_t;
extern mcu_gpio_t fake_port[5];
#define GPIOA			(&fake_port[0])
#define GPIOB			(&fake_port[1])
#define GPIOC			(&fake_port[2])
#define GPIOD			(&fake_port[3])
#define GPIOE			(&fake_port[4])
#define MCU_PIN(n)		((uint16_t)(1u << (n)))

void mcu_pin_out(mcu_gpio_t *p, uint16_t pins, bool level, bool od);
void mcu_pin_in(mcu_gpio_t *p, uint16_t pins, mcu_pull_t pull);
void mcu_pin_analog(mcu_gpio_t *p, uint16_t pins);
void mcu_pin_write(mcu_gpio_t *p, uint16_t pins, bool level);
bool mcu_pin_read(mcu_gpio_t *p, uint16_t pin);
void mcu_adc_init(void);
uint16_t mcu_adc_read(uint8_t ch);
void NVIC_SystemReset(void);

bool mcu_off_kept(void);
void mcu_off_keep(bool off);

#endif

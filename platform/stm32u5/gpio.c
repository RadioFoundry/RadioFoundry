// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32U5 pin set-up: two bits a pin for the mode, the speed and the pull, one for the output type, four for the
// alternate function (RM0456, GPIO chapter)
#include "platform.h"

#define MODE_IN		0u
#define MODE_OUT	1u
#define MODE_AF		2u
#define MODE_ANALOG	3u
#define SPEED_LOW	0u
#define SPEED_HIGH	2u

void u5_gpio_clock(GPIO_TypeDef *port)
{
	RCC->AHB2ENR1 |= RCC_AHB2ENR1_GPIOAEN << U5_GPIO_INDEX(port);
	(void)RCC->AHB2ENR1;
}

// Each pin's two-bit field in a register that has one a pin (MODER, OSPEEDR, PUPDR)
static uint32_t put2(uint32_t reg, uint16_t pins, uint32_t v)
{
	for (uint32_t n = 0; n < 16u; n++) {
		if (pins & (1u << n)) {
			reg = (reg & ~(3u << (2u * n))) | (v << (2u * n));
		}
	}
	return reg;
}

// The pins a board runs at low speed (u5_pin_drive_normal), per port A-I
static uint16_t low_speed[9];

static uint32_t speed(GPIO_TypeDef *port, uint16_t pins)
{
	const uint16_t low = pins & low_speed[U5_GPIO_INDEX(port) % 9u];
	return put2(put2(port->OSPEEDR, pins & ~low, SPEED_HIGH), low, SPEED_LOW);
}

// Read-modify-writes of the port's words: interrupts masked, so a task or handler that changes another pin of the port
// in between isn't undone
static void pin_cfg(GPIO_TypeDef *port, uint16_t pins, uint32_t mode, bool open_drain, u5_pull_t pull)
{
	uint32_t primask = __get_PRIMASK();
	__disable_irq();
	port->OTYPER = open_drain ? (port->OTYPER | pins) : (port->OTYPER & ~(uint32_t)pins);
	port->OSPEEDR = speed(port, pins);
	port->PUPDR = put2(port->PUPDR, pins, pull == U5_PULL_UP ? 1u : pull == U5_PULL_DOWN ? 2u : 0u);
	port->MODER = put2(port->MODER, pins, mode);
	__set_PRIMASK(primask);
}

void u5_pin_drive_normal(GPIO_TypeDef *port, uint16_t pins)
{
	u5_gpio_clock(port);
	uint32_t primask = __get_PRIMASK();
	__disable_irq();
	low_speed[U5_GPIO_INDEX(port) % 9u] |= pins;
	port->OSPEEDR = speed(port, pins);
	__set_PRIMASK(primask);
}

void u5_pin_force(GPIO_TypeDef *port, uint16_t pins, bool level)
{
	u5_gpio_clock(port);
	u5_pin_write(port, pins, level);	// level first, so the pin never glitches
	pin_cfg(port, pins, MODE_OUT, false, U5_PULL_NONE);
}

void u5_pin_out(GPIO_TypeDef *port, uint16_t pins, bool level, bool open_drain)
{
	u5_gpio_clock(port);
	u5_pin_write(port, pins, level);
	pin_cfg(port, pins, MODE_OUT, open_drain, U5_PULL_NONE);
}

void u5_pin_in(GPIO_TypeDef *port, uint16_t pins, u5_pull_t pull)
{
	u5_gpio_clock(port);
	pin_cfg(port, pins, MODE_IN, false, pull);
}

static void pin_alt(GPIO_TypeDef *port, uint16_t pins, uint8_t af, bool open_drain, u5_pull_t pull)
{
	u5_gpio_clock(port);
	uint32_t primask = __get_PRIMASK();
	__disable_irq();
	uint32_t lo = port->AFR[0];
	uint32_t hi = port->AFR[1];
	for (uint32_t n = 0; n < 16u; n++) {
		if ((pins & (1u << n)) == 0) {
			continue;
		}
		if (n < 8u) {
			lo = (lo & ~(0xFu << (4u * n))) | ((uint32_t)(af & 0xFu) << (4u * n));
		} else {
			hi = (hi & ~(0xFu << (4u * (n - 8u)))) | ((uint32_t)(af & 0xFu) << (4u * (n - 8u)));
		}
	}
	port->AFR[0] = lo;
	port->AFR[1] = hi;
	__set_PRIMASK(primask);
	pin_cfg(port, pins, MODE_AF, open_drain, pull);
}

void u5_pin_af(GPIO_TypeDef *port, uint16_t pins, uint8_t af, bool open_drain)
{
	pin_alt(port, pins, af, open_drain, U5_PULL_NONE);
}

// A USART's receive pin: only a pin in alternate function mode reaches the peripheral, and the input register still
// reads the pin's level
void u5_pin_rx(GPIO_TypeDef *port, uint16_t pins, uint8_t af, u5_pull_t pull)
{
	pin_alt(port, pins, af, false, pull);
}

void u5_pin_analog(GPIO_TypeDef *port, uint16_t pins)
{
	u5_gpio_clock(port);
	pin_cfg(port, pins, MODE_ANALOG, false, U5_PULL_NONE);
}

// EXTICR: four lines a register, eight bits a line (RM0456, EXTI chapter). The EXTI needs no clock of its own
void u5_exti_route(GPIO_TypeDef *port, uint8_t line)
{
	uint32_t shift = 8u * (line & 3u);
	EXTI->EXTICR[line >> 2] = (EXTI->EXTICR[line >> 2] & ~(0xFFu << shift)) | (U5_GPIO_INDEX(port) << shift);
}

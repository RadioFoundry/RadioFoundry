// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 stub's SPI NAND pins (docs/spec/stub-stm32u5.md 5): any four GPIO pins the board record names, for the
// shared reader (stub/common/stubnand.h).
#include "stm32u5xx.h"
#include "u5stub.h"

#define GPIO_PORT(port)		((GPIO_TypeDef *)(GPIOA_BASE_NS + 0x400u * (port)))
#define MODE_IN			0x0u
#define MODE_OUT		0x1u
#define PULL_UP			0x1u

typedef struct {
	GPIO_TypeDef *gpio;
	unsigned n;
} pin_t;

static pin_t pins[4];		// CS, CLK, IO0, IO1 (the record's order)

static void mode(const pin_t *p, uint32_t m)
{
	p->gpio->MODER = (p->gpio->MODER & ~(3u << (2u * p->n))) | (m << (2u * p->n));
}

void stubnand_hi(unsigned pin)
{
	pins[pin].gpio->BSRR = 1u << pins[pin].n;
}

void stubnand_lo(unsigned pin)
{
	pins[pin].gpio->BSRR = 1u << (pins[pin].n + 16u);
}

bool stubnand_rd(unsigned pin)
{
	return (pins[pin].gpio->IDR >> pins[pin].n) & 1u;
}

void stubnand_io0_input(bool input)
{
	mode(&pins[STUBNAND_IO0], input ? MODE_IN : MODE_OUT);
}

bool u5nand_init(const u5_board_t *b, uint8_t id[3])
{
	// CS idles high, CLK low, IO0 an output, IO1 an input; IO0 and IO1 pulled up (an input IO0 in dual reads)
	for (unsigned i = 0; i < 4u; i++) {
		unsigned port = b->nand_cfg.pin[i] >> 4;
		pins[i].gpio = GPIO_PORT(port);
		pins[i].n = b->nand_cfg.pin[i] & 0x0Fu;
		RCC->AHB2ENR1 |= 1u << port;	// GPIOAEN is bit 0, up to GPIOIEN at 8
		(void)RCC->AHB2ENR1;
		if (i == STUBNAND_CLK) {
			stubnand_lo(i);
		} else {
			stubnand_hi(i);
		}
		pin_t *p = &pins[i];
		p->gpio->OSPEEDR |= 3u << (2u * p->n);
		p->gpio->OTYPER &= ~(1u << p->n);
		if (i >= STUBNAND_IO0) {
			p->gpio->PUPDR = (p->gpio->PUPDR & ~(3u << (2u * p->n))) | (PULL_UP << (2u * p->n));
		}
		mode(p, i == STUBNAND_IO1 ? MODE_IN : MODE_OUT);
	}
	return stubnand_init(&b->nand_cfg, id);
}

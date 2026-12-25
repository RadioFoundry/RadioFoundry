// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
//
// The AT32F43x stub's SPI NAND pins (docs/spec/stub-at32f43x.md): any four GPIO pins the board record names, for the
// shared reader (stub/common/stubnand.h). The STM32F4's GPIO layout (at32f43x.h): CFGR two bits a pin (0 input,
// 1 output), OMODE 0 push-pull, PULL two bits a pin (1 up), SCR sets the low half and clears the high half, IDT the
// levels. The debug pins (PA15 is JTDI after reset) become GPIO when their mode is set.

#include "at32stub.h"
#include "at32f43x.h"

typedef struct {
	at32_gpio_t *port;
	uint32_t mask;
	uint32_t two;		// 0b11 at the pin's two-bit field
	uint32_t one;		// 0b01 there
} pin_t;

static pin_t pins[4];		// CS, CLK, IO0, IO1 (the record's order)

static void out(const pin_t *p)
{
	p->port->OMODE &= ~p->mask;
	p->port->PULL &= ~p->two;
	p->port->CFGR = (p->port->CFGR & ~p->two) | p->one;
}

static void in_pullup(const pin_t *p)
{
	p->port->PULL = (p->port->PULL & ~p->two) | p->one;
	p->port->CFGR &= ~p->two;
}

void stubnand_hi(unsigned pin)
{
	pins[pin].port->SCR = pins[pin].mask;
}

void stubnand_lo(unsigned pin)
{
	pins[pin].port->SCR = pins[pin].mask << 16;
}

bool stubnand_rd(unsigned pin)
{
	return (pins[pin].port->IDT & pins[pin].mask) != 0;
}

void stubnand_io0_input(bool input)
{
	if (input) {
		in_pullup(&pins[STUBNAND_IO0]);
	} else {
		out(&pins[STUBNAND_IO0]);
	}
}

bool at32nand_init(const at32_board_t *b, uint8_t id[3])
{
	// CS idles high, CLK low, IO0 an output, IO1 an input with its pull up
	for (unsigned i = 0; i < 4u; i++) {
		unsigned port = b->nand_cfg.pin[i] >> 4, n = b->nand_cfg.pin[i] & 0x0Fu;
		pin_t *p = &pins[i];
		p->port = (at32_gpio_t *)(uintptr_t)(0x40020000u + 0x400u * port);
		p->mask = 1u << n;
		p->two = 3u << (2u * n);
		p->one = 1u << (2u * n);
		CRM_AHBEN1 |= CRM_AHBEN1_GPIOAEN << port;
		(void)CRM_AHBEN1;
		if (i == STUBNAND_IO1) {
			in_pullup(p);
			continue;
		}
		if (i == STUBNAND_CLK) {
			stubnand_lo(i);
		} else {
			stubnand_hi(i);
		}
		out(p);
	}
	return stubnand_init(&b->nand_cfg, id);
}

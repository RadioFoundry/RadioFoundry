// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT32F43x pins of the shared SPI NAND reader (stub/common/stubnand.c): the STM32F4's GPIO layout (at32f43x.h).
// CFGR two bits a pin (0 input, 1 output), OMODE 0 push-pull, PULL two bits a pin (1 up), SCR sets the low half and
// clears the high half, IDT the levels. The debug pins (PA15 is JTDI after reset) become GPIO when their mode is set
#ifndef STUBNAND_PORT_H
#define STUBNAND_PORT_H

#include <stdint.h>
#include "at32f43x.h"

typedef struct {
	at32_gpio_t *port;
	uint32_t mask;
	uint32_t two;		// 0b11 at the pin's two-bit field
	uint32_t one;		// 0b01 there
} snpin_t;

static inline void snpin_setup(snpin_t *p, uint8_t b)
{
	unsigned n = b & 0x0Fu;
	p->port = (at32_gpio_t *)(uintptr_t)(0x40020000u + 0x400u * (b >> 4));
	p->mask = 1u << n;
	p->two = 3u << (2u * n);
	p->one = 1u << (2u * n);
	CRM_AHBEN1 |= CRM_AHBEN1_GPIOAEN << (b >> 4);
	(void)CRM_AHBEN1;
}

static inline void snpin_hi(const snpin_t *p) { p->port->SCR = p->mask; }
static inline void snpin_lo(const snpin_t *p) { p->port->SCR = p->mask << 16; }
static inline uint32_t snpin_rd(const snpin_t *p) { return p->port->IDT & p->mask; }

static inline void snpin_out(const snpin_t *p)
{
	p->port->OMODE &= ~p->mask;
	p->port->PULL &= ~p->two;
	p->port->CFGR = (p->port->CFGR & ~p->two) | p->one;
}

static inline void snpin_in_pullup(const snpin_t *p)
{
	p->port->PULL = (p->port->PULL & ~p->two) | p->one;
	p->port->CFGR &= ~p->two;
}

#endif

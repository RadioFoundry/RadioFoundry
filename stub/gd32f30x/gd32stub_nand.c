// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD32F30x stub's SPI NAND pins (docs/spec/stub-gd32f30x.md 5): any four GPIO pins the board record names, for the
// shared reader (stub/common/stubnand.h).
#include "gd32stub.h"

#define GPIO_BASE(port)		(0x40010800u + 0x400u * (port))
#define CTL0			0u	// register word offsets
#define ISTAT			2u
#define BOP			4u
#define RCU_APB2EN		(*(volatile uint32_t *)(uintptr_t)0x40021018u)
#define MODE_OUT		0x3u	// push-pull, 50 MHz
#define MODE_IN_PULL		0x8u

typedef struct {
	volatile uint32_t *gpio;
	uint32_t mask;
} pin_t;

// At GD32STUB_BAD_PAGES by the linker script: the host reads it with PEEK
__attribute__((section(".stub_bad_pages"), used)) volatile uint32_t stubnand_bad_pages = 0;

static pin_t pins[4];		// CS, CLK, IO0, IO1 (the record's order)

static void mode(const pin_t *p, uint32_t m)
{
	unsigned n = 31u - (unsigned)__builtin_clz(p->mask);
	volatile uint32_t *ctl = p->gpio + CTL0 + (n >> 3);
	unsigned sh = (n & 7u) * 4u;
	*ctl = (*ctl & ~(0xFu << sh)) | (m << sh);
}

void stubnand_hi(unsigned pin)
{
	pins[pin].gpio[BOP] = pins[pin].mask;
}

void stubnand_lo(unsigned pin)
{
	pins[pin].gpio[BOP] = pins[pin].mask << 16;
}

bool stubnand_rd(unsigned pin)
{
	return (pins[pin].gpio[ISTAT] & pins[pin].mask) != 0;
}

// An input's pull follows its output latch: OCTL 1 pulls up
void stubnand_io0_input(bool input)
{
	if (input) {
		mode(&pins[STUBNAND_IO0], MODE_IN_PULL);
		stubnand_hi(STUBNAND_IO0);
	} else {
		mode(&pins[STUBNAND_IO0], MODE_OUT);
	}
}

bool gd32nand_init(const gd32_board_t *b, uint8_t id[3])
{
	// CS idles high, CLK low, IO0 an output, IO1 an input with its pull up (OCTL 1)
	for (unsigned i = 0; i < 4u; i++) {
		unsigned port = b->nand_cfg.pin[i] >> 4;
		pins[i].gpio = (volatile uint32_t *)(uintptr_t)GPIO_BASE(port);
		pins[i].mask = 1u << (b->nand_cfg.pin[i] & 0x0Fu);
		RCU_APB2EN |= 1u << (2u + port);
		if (i == STUBNAND_CLK) {
			stubnand_lo(i);
		} else {
			stubnand_hi(i);
		}
		mode(&pins[i], i == STUBNAND_IO1 ? MODE_IN_PULL : MODE_OUT);
	}
	return stubnand_init(&b->nand_cfg, id);
}

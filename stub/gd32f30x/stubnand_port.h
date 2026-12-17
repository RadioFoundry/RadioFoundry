// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD32F30x pins of the shared SPI NAND reader (stub/common/stubnand.c): CTL0 / CTL1 four bits a pin, BOP sets the
// low half and clears the high half, ISTAT the levels. An input's pull is up while its OCTL bit is 1
#ifndef STUBNAND_PORT_H
#define STUBNAND_PORT_H

#include <stdint.h>

#define SNP_BASE(port)		(0x40010800u + 0x400u * (port))
#define SNP_REG(port, off)	(*(volatile uint32_t *)(uintptr_t)(SNP_BASE(port) + (off)))
#define SNP_CTL0		0x00u
#define SNP_ISTAT		0x08u
#define SNP_BOP			0x10u
#define SNP_RCU_APB2EN		(*(volatile uint32_t *)(uintptr_t)0x40021018u)
#define SNP_MODE_OUT		0x3u	// push-pull, 50 MHz
#define SNP_MODE_IN_PULL	0x8u

typedef struct {
	uint8_t port;
	uint32_t mask;
} snpin_t;

static inline void snpin_setup(snpin_t *p, uint8_t b)
{
	p->port = b >> 4;
	p->mask = 1u << (b & 0x0Fu);
	SNP_RCU_APB2EN |= 1u << (2u + p->port);
}

static inline void snpin_hi(const snpin_t *p) { SNP_REG(p->port, SNP_BOP) = p->mask; }
static inline void snpin_lo(const snpin_t *p) { SNP_REG(p->port, SNP_BOP) = p->mask << 16; }
static inline uint32_t snpin_rd(const snpin_t *p) { return SNP_REG(p->port, SNP_ISTAT) & p->mask; }

static inline void snpin_mode(const snpin_t *p, uint32_t m)
{
	unsigned n = 31u - (unsigned)__builtin_clz(p->mask);
	volatile uint32_t *ctl = &SNP_REG(p->port, SNP_CTL0) + (n >> 3);
	unsigned sh = (n & 7u) * 4u;
	*ctl = (*ctl & ~(0xFu << sh)) | (m << sh);
}

static inline void snpin_out(const snpin_t *p) { snpin_mode(p, SNP_MODE_OUT); }

static inline void snpin_in_pullup(const snpin_t *p)
{
	snpin_mode(p, SNP_MODE_IN_PULL);
	snpin_hi(p);	// OCTL 1: the pull is up
}

#endif

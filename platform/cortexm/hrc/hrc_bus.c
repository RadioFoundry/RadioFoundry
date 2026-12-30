// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C6000 configuration and voice ports over the platform's GPIO and SPI (hrc_bus.h; docs/spec/hardware-dm1701.md
// 4.2, 4.3, hardware-md9600.md 4.1)
#include <stddef.h>
#include "hrc_bus.h"
#include "hal_time.h"
#include "FreeRTOS.h"

// Half a clock period: the short default, or the board's own where its wiring needs a slower clock (a busy wait on the
// CMSIS cycle counter, safe with interrupts masked)
static inline void half_period(const hrc_ports_cfg_t *c)
{
	if (c->clk_half_ns != 0) {
		uint32_t cycles = (uint32_t)c->clk_half_ns * (SystemCoreClock / 1000000u) / 1000u;
		uint32_t t0 = DWT->CYCCNT;
		while (DWT->CYCCNT - t0 < cycles) {
		}
	} else {
		hrc_port_bus_delay();
	}
}

// Clock idles high; MOSI set, clock low, sample MISO, clock high (the chip latches on the rising edge)
static uint8_t cfg_byte(const hrc_ports_cfg_t *c, uint8_t out)
{
	uint8_t in = 0;
	for (int i = 0; i < 8; i++) {
		hrc_port_pin_set(c->port, c->mosi, (out & 0x80u) != 0);
		out = (uint8_t)(out << 1);
		hrc_port_pin_set(c->port, c->clk, false);
		half_period(c);
		in = (uint8_t)((in << 1) | (hrc_port_pin_get(c->port, c->miso) ? 1u : 0u));
		hrc_port_pin_set(c->port, c->clk, true);
		half_period(c);
	}
	return in;
}

// One transaction with interrupts up to the RTOS syscall priority masked (the HR_C6000 interrupts run at that level),
// so a modem ISR never lands inside it. Safe from tasks and from those ISRs; never blocks
static bool cfg_transfer(void *ctx, const uint8_t *hdr, uint8_t hdr_len, const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	const hrc_ports_cfg_t *c = ctx;
	UBaseType_t mask = portSET_INTERRUPT_MASK_FROM_ISR();
	hrc_port_pin_set(c->port, c->clk, true);
	hrc_port_pin_set(c->port, c->cs, false);
	half_period(c);
	for (uint8_t i = 0; i < hdr_len; i++) {
		cfg_byte(c, hdr[i]);
	}
	for (uint16_t i = 0; i < len; i++) {
		uint8_t in = cfg_byte(c, tx != NULL ? tx[i] : 0xFF);
		if (rx != NULL) {
			rx[i] = in;
		}
	}
	half_period(c);
	hrc_port_pin_set(c->port, c->cs, true);
	half_period(c);	// chip select high time: without it a fast core starts the next frame within a few bus cycles
	portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
	return true;
}

// One page 3 frame on the voice port: 0x03 / 0x83, 0x00, then the data. Atomic with respect to the modem ISRs
static bool voice_xfer(void *ctx, bool write, uint8_t *buf, uint8_t len)
{
	const hrc_ports_cfg_t *c = ctx;
	const uint8_t hdr[2] = { write ? 0x03 : 0x83, 0x00 };
	UBaseType_t mask = portSET_INTERRUPT_MASK_FROM_ISR();
	hrc_port_pin_set(c->voice_cs_port, c->voice_cs, false);
	hrc_port_bus_delay();	// select setup and hold: a fast core clocks within a few ns of the edge
	bool ok = hrc_port_voice_xfer(c->voice_spi, hdr, NULL, sizeof hdr);
	if (ok) {
		ok = write ? hrc_port_voice_xfer(c->voice_spi, buf, NULL, len) :
			     hrc_port_voice_xfer(c->voice_spi, NULL, buf, len);
	}
	hrc_port_bus_delay();
	hrc_port_pin_set(c->voice_cs_port, c->voice_cs, true);
	portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
	return ok;
}

void hrc_ports_init(const hrc_ports_cfg_t *cfg, hrc_bus_t *bus)
{
	hrc_port_bus_init(cfg);
	bus->transfer = cfg_transfer;
	bus->delay_ms = hal_delay_ms;
	bus->delay_us = hal_delay_us;
	bus->ctx = (void *)cfg;
	bus->voice = voice_xfer;
}

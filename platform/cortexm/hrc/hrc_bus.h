// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C6000's two MCU ports on the Cortex-M radios with one: the configuration port bit-banged on four GPIO lines of
// one port, and the voice port on an SPI peripheral with its own chip select (docs/spec/modem-hrc6000.md 1, 1.1).
// hrc_bus.c gives the hrc_bus_t the chip driver runs on, over the platform's lines and SPI (hrc_port.h). Both transfers
// mask interrupts up to the RTOS syscall level, where the chip's own interrupts run, so a modem ISR never lands inside
// one: safe from tasks and those ISRs.
#ifndef HRC_BUS_H
#define HRC_BUS_H

#include <stdint.h>
#include <stdbool.h>
#include "hrc_port.h"
#include "modem/hrc_common/hrc.h"

typedef struct hrc_ports_cfg {
	hrc_gpio_t *port;	// the configuration port's four lines
	uint16_t cs, clk, mosi, miso;	// pin masks on port (MOSI: MCU to chip)
	uint16_t clk_half_ns;	// the configuration clock's half period; 0 for the short default (a few MHz on a fast MCU)
	hrc_spi_t *voice_spi;	// voice port: SPI master, clock idle high, data on the first edge
	uint8_t voice_br;	// its clock: the SPI's kernel clock / 2^(br + 1)
	hrc_gpio_t *voice_cs_port;
	uint16_t voice_cs;
} hrc_ports_cfg_t;

// Set the lines up (chip selects high, the clock at its idle level, the voice SPI on) and fill bus for hrc6000_attach.
// The voice SPI's pins must already be on their alternate function. cfg and bus stay valid for the bus's life
void hrc_ports_init(const hrc_ports_cfg_t *cfg, hrc_bus_t *bus);

#endif

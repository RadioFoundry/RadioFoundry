// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: bench controls for the microphone path (the debug link's 0x43). The mic's
// optional audio chip sits on a bit-banged I2C bus (PC6 clock, PC7 data, address 0x78, write 0xF0, read 0xF1) with its
// presence on PC8; PA13 is the audio enable. Stock sends the chip single-byte commands: 0x51 wake, 0x10|n level,
// receive 0x23/0x24/0x27, transmit 0x25/0x26 (only when the chip is there).
#include <stdint.h>
#include <stdbool.h>
#include "hw.h"
#include "audiotest.h"

#define SCL 6u
#define SDA 7u

static unsigned hp = 20u;	// the half clock period, us (bench: at_i2c_speed)

static void half(void)
{
	delay_us(hp);
}

static void sda(bool hi)
{
	if (hi) {
		GPIOC->BSRR = 1u << SDA;
		pin_mode(GPIOC, SDA, PM_PULL);	// released: pulled up, the chip may hold it low
	} else {
		GPIOC->BRR = 1u << SDA;
		pin_mode(GPIOC, SDA, PM_OUT);
	}
}

static void scl(bool hi)
{
	if (hi) {
		pin_hi(GPIOC, SCL);
	} else {
		pin_lo(GPIOC, SCL);
	}
	half();
}

static void start(void)
{
	sda(true);
	scl(true);
	sda(false);
	half();
	scl(false);
}

static void stop(void)
{
	sda(false);
	scl(true);
	sda(true);
	half();
}

static bool put(uint8_t b)	// true: acknowledged
{
	for (int i = 7; i >= 0; i--) {
		sda(((b >> i) & 1u) != 0u);
		scl(true);
		scl(false);
	}
	sda(true);
	scl(true);
	bool ack = false;
	for (unsigned t = 0; t < 200u && !ack; t++) {	// as stock: wait for the chip, clock high
		ack = !pin_get(GPIOC, SDA);
		if (!ack) {
			delay_us(10);
		}
	}
	scl(false);
	return ack;
}

bool at_present(void)
{
	return pin_get(GPIOC, 8);
}

bool at_pa13(void)
{
	return pin_get(GPIOA, 13);
}

void at_set_pa13(bool hi)
{
	if (hi) {
		pin_hi(GPIOA, 13);
	} else {
		pin_lo(GPIOA, 13);
	}
}

extern volatile uint8_t test_tone;
#define DAC_CR	(*(volatile uint32_t *)0x40007400u)

// The bench tone: level 1..31 on DAC1 (PA4) at 500 Hz with the speaker amp on; 0 off
void at_tone(uint8_t level)
{
	if (level != 0u) {
		pin_mode(GPIOA, 4, PM_ANA);
		DAC_CR |= 1u;
		test_tone = level > 31u ? 31u : level;
		pin_lo(GPIOA, 8);
	} else {
		test_tone = 0;
		DAC_CR &= ~1u;
		pin_hi(GPIOA, 8);
	}
}

// Sends n bytes to the chip (address 0xF0 first); returns the acknowledged count (0: the address got no answer)
unsigned at_i2c_write(const uint8_t *p, unsigned n)
{
	unsigned k = 0;
	bool ok = false;
	for (unsigned t = 0; t < 100u && !ok; t++) {	// as stock: the address up to 100 times
		start();
		ok = put(0xF0);
		if (!ok) {
			stop();
		}
	}
	if (ok) {
		for (k = 1; k <= n && put(p[k - 1]); k++) {
		}
	}
	stop();
	return k;
}

void at_i2c_speed(unsigned half_us)
{
	hp = half_us != 0u ? half_us : 20u;
}

// Every 7-bit address: those that acknowledge a write (up to max) into out; their count. lines: SCL, SDA read idle
unsigned at_i2c_scan(uint8_t *out, unsigned max, uint8_t *lines)
{
	unsigned k = 0;
	pin_mode(GPIOC, SDA, PM_PULL);
	GPIOC->BSRR = 1u << SDA;
	lines[0] = pin_get(GPIOC, SCL);
	lines[1] = pin_get(GPIOC, SDA);
	for (unsigned a = 1; a < 128u; a++) {
		start();
		bool ack = put((uint8_t)(a << 1));
		stop();
		if (ack && k < max) {
			out[k++] = (uint8_t)a;
		}
	}
	return k;
}

// Both lines low for ms, then idle high (stock idles them low from boot)
void at_i2c_idle_low(unsigned ms)
{
	pin_lo(GPIOC, SCL);
	GPIOC->BRR = 1u << SDA;
	pin_mode(GPIOC, SDA, PM_OUT);
	delay_us(ms * 1000u);
	sda(true);
	pin_hi(GPIOC, SCL);
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 fast EEPROM bus (gd77.h): the start's EEPROM reads in a tight loop on the GPIO registers, timed for 400 kHz.
// The generic master (drivers/bus/i2c_gpio) makes a call through a pointer for every line change and ran at 100 kHz:
// 39 KB took 3.0 s of a 4.9 s start (bus.io_boot, 2026-12-09); this loop takes 1.8 s. Same START, repeated START and
// STOP as i2c_gpio. bus_gd77.c uses it only after reading the same bytes both ways. A loop like it for the data flash
// read wrong bits at every clock phase tried on the radio (2026-12-09) and was dropped: the flash stays on spi_gpio.
#include "gd77.h"
#include "pins.h"
#include "platform.h"

// --- EEPROM on bus A: 400 kHz timing (24C512: tLOW 1.3 us, tHIGH 0.6 us, tBUF 1.3 us; ours 1.5 and 1.0 us) ---

typedef struct {
	uint32_t lo, hi;	// core cycles of SCL low and high
} ee_timing_t;

static void spin(uint32_t cycles)
{
	uint32_t s = DWT->CYCCNT;
	while (DWT->CYCCNT - s < cycles) {
	}
}

static ee_timing_t timing(void)
{
	uint32_t per_us = (SystemCoreClock + 999999u) / 1000000u;
	ee_timing_t t = { .lo = per_us * 3u / 2u, .hi = per_us };
	return t;
}

static void scl(bool high) { k22f_pin_write(PIN_I2CA_SCL, high); }

static void sda(bool high)
{
	if (high) {
		k22f_pin_dir(PIN_I2CA_SDA, false);	// released: the pull-up raises it
	} else {
		k22f_pin_write(PIN_I2CA_SDA, false);
		k22f_pin_dir(PIN_I2CA_SDA, true);
	}
}

static bool sda_in(void) { return k22f_pin_read(PIN_I2CA_SDA); }

// From idle (both high) or with SCL low after a byte: SDA released, SCL up, SDA falls, SCL down
static void start(const ee_timing_t *t)
{
	sda(true);
	spin(t->lo);
	scl(true);
	spin(t->hi);
	sda(false);
	spin(t->hi);
	scl(false);
	spin(t->lo);
}

static void stop(const ee_timing_t *t)
{
	sda(false);
	spin(t->lo);
	scl(true);
	spin(t->hi);
	sda(true);
	spin(t->lo);		// bus free time before the next START
}

static bool put(const ee_timing_t *t, uint8_t v)
{
	for (uint8_t m = 0x80u; m != 0; m >>= 1) {
		sda((v & m) != 0);
		spin(t->lo);
		scl(true);
		spin(t->hi);
		scl(false);
	}
	sda(true);
	spin(t->lo);
	scl(true);
	spin(t->hi);
	bool ack = !sda_in();
	scl(false);
	return ack;
}

static uint8_t get(const ee_timing_t *t, bool ack)
{
	uint8_t v = 0;
	sda(true);
	for (uint8_t i = 0; i < 8u; i++) {
		spin(t->lo);
		scl(true);
		spin(t->hi);
		v = (uint8_t)((v << 1) | (sda_in() ? 1u : 0u));
		scl(false);
	}
	sda(!ack);
	spin(t->lo);
	scl(true);
	spin(t->hi);
	scl(false);
	sda(true);
	return v;
}

static bool ee_write(void *ctx, uint8_t addr7, const uint8_t *data, size_t n)
{
	(void)ctx;
	ee_timing_t t = timing();
	start(&t);
	bool ok = put(&t, (uint8_t)(addr7 << 1));
	for (size_t i = 0; ok && i < n; i++) {
		ok = put(&t, data[i]);
	}
	stop(&t);
	return ok;
}

static bool ee_write_read(void *ctx, uint8_t addr7, const uint8_t *w, size_t wn, uint8_t *r, size_t rn)
{
	(void)ctx;
	ee_timing_t t = timing();
	start(&t);
	bool ok = put(&t, (uint8_t)(addr7 << 1));
	for (size_t i = 0; ok && i < wn; i++) {
		ok = put(&t, w[i]);
	}
	if (ok) {
		start(&t);	// repeated START
		ok = put(&t, (uint8_t)((addr7 << 1) | 1u));
	}
	for (size_t i = 0; ok && i < rn; i++) {
		r[i] = get(&t, i + 1 < rn);
	}
	stop(&t);
	return ok;
}

const i2c_bus_t gd77_ee_fast_bus = { .write = ee_write, .write_read = ee_write_read, .ctx = NULL };

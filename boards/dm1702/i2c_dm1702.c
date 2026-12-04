// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 bench I2C: the bus on PB6 (SCL) and PB7 (SDA), both held high by pull-ups on the board, with one device found
// so far at 0x3D, probably an 8-bit I/O expander (hardware-dm1702.md 14.5, 12 item 18). Host scripts reach it through
// the debug link's CHIP_REG (docs/spec/debuglink.md 3.24) at full speed: a host bit-banging it over USB held SCL low
// for milliseconds per edge and read nonsense.
//
// chip_reg numbering (the board's own, hardware-dm1702.md 14.4): page is the 7-bit I2C address;
//   chip 0: 8-bit registers. reg 0xFF is the bare byte with no register (a pointerless part such as an I/O expander):
//           a read is address + R and one byte, a write is address + W and that byte. Any other reg is written first:
//           [reg] then a repeated START and one byte read, or [reg, val] for a write
//   chip 1: 16-bit registers, high byte first (the AT1846S's format): [reg] then two bytes read, or [reg, hi, lo]
//   chip 2: the AT1846S's own bus (hardware-dm1702.md 15): bit-banged I2C on PA8 (SCL) and PC9 (SDA), 16-bit
//           registers as chip 1; the stock firmware addresses it at 0x2E. The radio (radio_dm1702.c) drives the chip
//           through the same bus (dm1702_rf_write, dm1702_rf_read), one frame at a time under a lock.
//   chip 3: the HR_C6000 on its SPI (c6000_dm1702.c, 15.11): page = the chip's register page (4 the main one), 8-bit
//           registers Its first access drives PE6 low first, as the
//           stock firmware does right before the chip's init (15: likely its enable); PE6 stays low after
// On PB6/PB7 both lines are open drain: pulled low or let go, never driven high, so nothing fights the board's pull-ups
// or another device. PA8/PC9 may have no pull-ups (the stock firmware drives them push-pull): SCL is driven both ways
// (one master), SDA is pulled low or let go to the pin's own pull-up. Nothing here runs unless the host asks.
#include "dm1702.h"
#include "platform.h"
#include "hal_time.h"
#include "bus/i2c_gpio/i2c_gpio.h"
#include "FreeRTOS.h"
#include "semphr.h"

#define I2C_PORT	GPIOB
#define I2C_SCL		GPIO_PIN_6
#define I2C_SDA		GPIO_PIN_7
#define REG_BARE	0xFFu

static void line(uint16_t pin, bool high)
{
	if (high) {
		stm32_pin_in(I2C_PORT, pin, GPIO_NOPULL);	// let go: the board's pull-up takes it high
	} else {
		stm32_pin_out(I2C_PORT, pin, false, true);	// open drain, low
	}
}

static void scl(bool high)
{
	line(I2C_SCL, high);
}

static void sda(bool high)
{
	line(I2C_SDA, high);
}

static bool sda_in(void)
{
	return stm32_pin_read(I2C_PORT, I2C_SDA);
}

static const i2c_gpio_t bus = {
	.scl = scl,
	.sda = sda,
	.sda_in = sda_in,
	.delay_us = hal_delay_us,
	.half_us = 5,	// 100 kHz
};

// The AT1846S's bus: PA8 SCL, PC9 SDA
static void rf_scl(bool high)
{
	stm32_pin_out(GPIOA, GPIO_PIN_8, high, false);
}

static void rf_sda(bool high)
{
	if (high) {
		stm32_pin_in(GPIOC, GPIO_PIN_9, GPIO_PULLUP);
	} else {
		stm32_pin_out(GPIOC, GPIO_PIN_9, false, true);
	}
}

static bool rf_sda_in(void)
{
	return stm32_pin_read(GPIOC, GPIO_PIN_9);
}

static const i2c_gpio_t rf_bus = {
	.scl = rf_scl,
	.sda = rf_sda,
	.sda_in = rf_sda_in,
	.delay_us = hal_delay_us,
	.half_us = 20,	// 25 kHz: the internal pull-up (about 40 kOhm) lifts SDA slowly
};

static void rf_enable(void)
{
	static bool done;
	if (!done) {
		stm32_gpio_clock(GPIOA);
		stm32_gpio_clock(GPIOC);
		stm32_gpio_clock(GPIOE);
		rf_sda(true);
		rf_scl(true);
		stm32_pin_out(GPIOE, GPIO_PIN_6, false, false);	// PE6 low (15)
		hal_delay_ms(20);
		done = true;
	}
}

// The DMR burst switch writes the AT1846S from the modem interrupts (dm1702_rf_isr_write), at the stock firmware's
// clocking: SCL and SDA driven push-pull while the master owns SDA (15.3), so the pull-up doesn't limit the clock, SDA
// released for each ACK. Register access to GPIOA and GPIOC only, nothing that takes a lock. Writes only: a missing ACK
// may read as one at this speed
static void fast_scl(bool high)
{
	GPIOA->BSRR = high ? GPIO_PIN_8 : (uint32_t)GPIO_PIN_8 << 16;
}

static void fast_sda_drive(bool high)
{
	GPIOC->BSRR = high ? GPIO_PIN_9 : (uint32_t)GPIO_PIN_9 << 16;
	GPIOC->OTYPER &= ~(uint32_t)GPIO_PIN_9;
	GPIOC->MODER = (GPIOC->MODER & ~(3u << 18)) | (1u << 18);
}

static void fast_sda(bool high)
{
	if (high) {	// released: input with the pin's pull-up
		GPIOC->PUPDR = (GPIOC->PUPDR & ~(3u << 18)) | (1u << 18);
		GPIOC->MODER &= ~(3u << 18);
	} else {
		fast_sda_drive(false);
	}
}

static const i2c_gpio_t rf_fast = {
	.scl = fast_scl,
	.sda = fast_sda,
	.sda_in = rf_sda_in,
	.delay_us = hal_delay_us,
	.half_us = 2,	// about 150 kHz with the calls: one register write in about 0.15 ms
	.sda_drive = fast_sda_drive,
};

// The AT1846S's bus is shared by the radio (radio_dm1702.c) and the debug link's chip 2: one frame at a time. A no-op
// before dm1702_rf_bus_init creates the lock. A task-level frame holds rf_busy, so an interrupt write never lands in
// one (it is skipped instead); rf_page is the chip's register page (0x7F) as last written, 0xFF while unknown, since an
// interrupt write is to page 0
static SemaphoreHandle_t rf_lock;
static volatile bool rf_busy;
static volatile uint8_t rf_page = 0xFFu;

void dm1702_rf_bus_init(void)
{
	rf_lock = xSemaphoreCreateMutex();
}

static void rf_take(void)
{
	if (rf_lock != NULL) {
		xSemaphoreTake(rf_lock, portMAX_DELAY);
	}
	rf_busy = true;
	__DSB();
}

static void rf_give(void)
{
	__DSB();
	rf_busy = false;
	if (rf_lock != NULL) {
		xSemaphoreGive(rf_lock);
	}
}

static bool rf_write_at(uint8_t addr7, uint8_t reg, uint16_t val)
{
	rf_take();
	rf_enable();
	uint8_t w[3] = { reg, (uint8_t)(val >> 8), (uint8_t)val };
	bool page = addr7 == DM1702_RF_ADDR && reg == 0x7Fu;
	if (page) {
		rf_page = 0xFFu;
	}
	bool ok = i2c_gpio_write(&rf_bus, addr7, w, 3);
	if (ok && page) {
		rf_page = (uint8_t)(val & 1u);
	}
	rf_give();
	return ok;
}

bool dm1702_rf_isr_write(uint8_t reg, uint16_t val)
{
	if (rf_busy || rf_page != 0u) {
		return false;
	}
	uint8_t w[3] = { reg, (uint8_t)(val >> 8), (uint8_t)val };
	return i2c_gpio_write(&rf_fast, DM1702_RF_ADDR, w, 3);
}

static bool rf_read_at(uint8_t addr7, uint8_t reg, uint16_t *val)
{
	rf_take();
	rf_enable();
	uint8_t r[2] = { 0, 0 };
	bool ok = i2c_gpio_write_read(&rf_bus, addr7, &reg, 1, r, 2);
	rf_give();
	*val = (uint16_t)(r[0] << 8 | r[1]);
	return ok;
}

bool dm1702_rf_write(uint8_t reg, uint16_t val)
{
	return rf_write_at(DM1702_RF_ADDR, reg, val);
}

bool dm1702_rf_read(uint8_t reg, uint16_t *val)
{
	return rf_read_at(DM1702_RF_ADDR, reg, val);
}

bool dm1702_i2c_reg(uint8_t chip, uint8_t addr7, uint8_t reg, uint32_t *val, bool write)
{
	if (chip == 3) {
		return dm1702_c6000_reg(addr7, reg, val, write);
	}
	if (addr7 > 0x7F || chip > 2) {
		return false;
	}
	if (chip == 2) {
		if (write) {
			return rf_write_at(addr7, reg, (uint16_t)*val);
		}
		uint16_t v = 0;
		bool ok = rf_read_at(addr7, reg, &v);
		*val = v;
		return ok;
	}
	const i2c_gpio_t *b = &bus;
	stm32_gpio_clock(I2C_PORT);
	if (chip == 0 && reg == REG_BARE) {
		uint8_t byte = (uint8_t)*val;
		if (write) {
			return i2c_gpio_write(b, addr7, &byte, 1);
		}
		bool ok = i2c_gpio_write_read(b, addr7, NULL, 0, &byte, 1);
		*val = byte;
		return ok;
	}
	if (write) {
		uint8_t w[3] = { reg, 0, 0 };
		size_t n;
		if (chip == 0) {
			w[1] = (uint8_t)*val;
			n = 2;
		} else {
			w[1] = (uint8_t)(*val >> 8);
			w[2] = (uint8_t)*val;
			n = 3;
		}
		return i2c_gpio_write(b, addr7, w, n);
	}
	uint8_t r[2] = { 0, 0 };
	bool ok = i2c_gpio_write_read(b, addr7, &reg, 1, r, chip == 0 ? 1 : 2);
	*val = chip == 0 ? r[0] : (uint32_t)(r[0] << 8 | r[1]);
	return ok;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SoC's own I2C2 bus and the real-time clock on it (docs/spec/hardware-dm32.md 3.3): a 32.768 kHz crystal and a
// coin cell keep the time while the radio is off. The bus is the DesignWare master at 0x14080000, the chip answers at
// 0x70 with one byte of register address then the data. Every access sets the bus up again: nothing else uses it, and
// a transfer left half done would poison the next one.
#include <stdint.h>
#include <stdbool.h>
#include "config.h"

#if CONFIG_RTC

#include "platform.h"
#include "hal_time.h"

#define I2C_CON		0x00u
#define I2C_TAR		0x04u
#define I2C_DATA_CMD	0x10u
#define I2C_FS_SCL_HCNT	0x1Cu
#define I2C_FS_SCL_LCNT	0x20u
#define I2C_INTR_MASK	0x30u
#define I2C_RX_TL	0x38u
#define I2C_TX_TL	0x3Cu
#define I2C_CLR_INTR	0x40u
#define I2C_ENABLE	0x6Cu
#define I2C_STATUS	0x70u
#define I2C_ENABLE_STATUS	0x9Cu
#define I2C_START	0xA0u		// this SoC's own start bit, not the DesignWare one

#define I2C_STATUS_RFNE	0x08u
#define I2C_STATUS_TFE	0x04u
#define I2C_STATUS_ACTIVITY	0x01u

#define RTC_ADDR	0x70u
#define RTC_SEC		0x00u
#define RTC_MIN		0x01u
#define RTC_HOUR	0x02u
#define RTC_DAY_LO	0x03u
#define RTC_DAY_HI	0x04u
#define RTC_LOAD_SEC	0x0Cu
#define RTC_LOAD_MIN	0x0Du
#define RTC_LOAD_HOUR	0x0Eu
#define RTC_LOAD_DAY_LO	0x0Fu
#define RTC_LOAD_DAY_HI	0x10u
#define RTC_CCR		0x11u
#define RTC_CCR_IE	0x01u		// the chip's own interrupt line, left on with nothing listening to it
#define RTC_CCR_RUN	0x02u		// the counters tick
#define RTC_CCR_LOAD	0x04u		// copies the LOAD registers in and clears itself
#define RTC_VSTAT	0x12u
#define RTC_SOFT_RST	0x17u		// bit 0, active low: 0 holds the block in reset, 1 lets it count
#define RTC_VSTAT_VALID	0x01u

#define REG(off)	REG32(0x14080000u + (off))

// The bus back to idle: disabled, cleared, addressed to the RTC, the FIFO thresholds and timing the doc gives
static void bus_open(uint8_t addr)
{
	REG(I2C_ENABLE) = 0;
	while (REG(I2C_ENABLE_STATUS) & 1u)
		;
	REG(I2C_CON) = 0x65;
	REG(I2C_TAR) = addr;
	REG(I2C_INTR_MASK) = 0x40;
	REG(I2C_FS_SCL_HCNT) = 0x61;
	REG(I2C_FS_SCL_LCNT) = 0x68;
	REG(I2C_TX_TL) = 6;
	REG(I2C_RX_TL) = 6;
	REG(I2C_CLR_INTR);
	REG(I2C_ENABLE) = 1;
	// Bounded: a bus that never answers must not hang the radio
	for (int spin = 0; spin < 1000 && !(REG(I2C_ENABLE_STATUS) & 1u); spin++) {
		hal_delay_us(10);
	}
}

static void bus_close(void)
{
	REG(I2C_START) = 0;
	REG(I2C_ENABLE) = 0;
	for (int spin = 0; spin < 1000 && (REG(I2C_ENABLE_STATUS) & 1u); spin++) {
		hal_delay_us(10);
	}
}

static bool rtc_read(uint8_t off, uint8_t *value)
{
	bus_open(RTC_ADDR);
	REG(I2C_DATA_CMD) = off;
	REG(I2C_DATA_CMD) = 0x100;		// a read: no stop, so the register write is the address
	REG(I2C_START) = 1;			// this bus only moves when the start bit is set by hand
	bool ok = false;
	for (int spin = 0; spin < 2000; spin++) {
		if (REG(I2C_STATUS) & I2C_STATUS_RFNE) {
			*value = (uint8_t)(REG(I2C_DATA_CMD) & 0xFFu);
			ok = true;
			break;
		}
		hal_delay_us(10);
	}
	REG(I2C_CLR_INTR);
	bus_close();
	return ok;
}

static bool rtc_write(uint8_t off, uint8_t value)
{
	bus_open(RTC_ADDR);
	REG(I2C_DATA_CMD) = off;
	REG(I2C_DATA_CMD) = value;
	REG(I2C_START) = 1;			// this bus only moves when the start bit is set by hand
	bool ok = false;
	int idle = 0;
	for (int spin = 0; spin < 2000; spin++) {
		uint32_t st = REG(I2C_STATUS);
		// Empty and quiet is also true before the transfer starts, so it has to hold a few polls running.
		idle = ((st & I2C_STATUS_TFE) && !(st & I2C_STATUS_ACTIVITY)) ? idle + 1 : 0;
		if (idle >= 3) {
			ok = true;	// the FIFO is empty and the bus as well: the bytes went out
			break;
		}
		hal_delay_us(10);
	}
	REG(I2C_CLR_INTR);
	bus_close();
	return ok;
}

static bool hrc_rtc_valid(void)
{
	uint8_t v;
	return rtc_read(RTC_VSTAT, &v) && (v & RTC_VSTAT_VALID) != 0u;
}

static bool hrc_rtc_get(uint8_t *hour, uint8_t *minute, uint8_t *second, uint16_t *day)
{
	uint8_t s, m, h, lo = 0, hi = 0;
	if (!rtc_read(RTC_SEC, &s) || !rtc_read(RTC_MIN, &m) || !rtc_read(RTC_HOUR, &h)) {
		return false;
	}
	if (day != NULL && (!rtc_read(RTC_DAY_LO, &lo) || !rtc_read(RTC_DAY_HI, &hi))) {
		return false;
	}
	// The chip counts in binary, not BCD: a byte above its field is a bus or chip fault, not a time
	if (s > 59u || m > 59u || h > 23u) {
		return false;
	}
	*hour = h;
	*minute = m;
	*second = s;
	if (day != NULL) {
		*day = (uint16_t)(((uint16_t)hi << 8) | lo);
	}
	return true;
}

static bool hrc_rtc_set(uint8_t hour, uint8_t minute, uint8_t second, uint16_t day)
{
	if (hour > 23u || minute > 59u || second > 59u) {
		return false;
	}
	// The datasheet's first-power-up order: reset the block, let it settle, then load. A chip that was never set has
	// no valid time to lose, and one that was keeps counting from the same second until the load lands.
	if (!rtc_write(RTC_SOFT_RST, 0x00)) {
		return false;
	}
	hal_delay_us(25000);
	if (!rtc_write(RTC_SOFT_RST, 0x01)) {
		return false;
	}
	hal_delay_us(1000);
	// Then the doc's order (3.3): mark the time in progress, load it, run, then mark it valid
	if (!rtc_write(RTC_VSTAT, 0x00) || !rtc_write(RTC_LOAD_SEC, second) || !rtc_write(RTC_LOAD_MIN, minute) ||
	    !rtc_write(RTC_LOAD_HOUR, hour) || !rtc_write(RTC_LOAD_DAY_LO, (uint8_t)(day & 0xFFu)) ||
	    !rtc_write(RTC_LOAD_DAY_HI, (uint8_t)(day >> 8)) ||
	    !rtc_write(RTC_CCR, RTC_CCR_RUN | RTC_CCR_LOAD | RTC_CCR_IE)) {
		return false;
	}
	hal_delay_us(200);
	return rtc_write(RTC_VSTAT, RTC_VSTAT_VALID);
}

#if CONFIG_DIAG
// Bench probe (docs/spec/hardware-dm32.md 3.3): which addresses answer on I2C2 at all. A slave that is not there
// aborts the transfer, so its byte never reaches the receive FIFO; a slave that is there answers with data. Returns
// the count, fills found[] with the addresses, and reports whether the bus block itself came up.
uint8_t hrc_i2c2_scan(uint8_t *found, uint8_t max, bool *peripheral)
{
	uint8_t n = 0;
	*peripheral = false;
	for (uint16_t a = 0x08u; a <= 0x77u; a++) {
		bus_open((uint8_t)a);
		if (REG(I2C_ENABLE_STATUS) & 1u) {
			*peripheral = true;
		}
		REG(I2C_DATA_CMD) = 0x00u;
		REG(I2C_DATA_CMD) = 0x100u;
		REG(I2C_START) = 1;
		bool ack = false;
		for (int spin = 0; spin < 50; spin++) {
			if (REG(I2C_STATUS) & I2C_STATUS_RFNE) {
				(void)REG(I2C_DATA_CMD);
				ack = true;
				break;
			}
			hal_delay_us(20);
		}
		REG(I2C_CLR_INTR);
		bus_close();
		if (ack && n < max) {
			found[n++] = (uint8_t)a;
		}
	}
	return n;
}

// One raw read outside the RTC's own registers, for checking the bus against a known-good address
bool hrc_i2c2_peek(uint8_t addr, uint8_t off, uint8_t *value)
{
	bus_open(addr);
	REG(I2C_DATA_CMD) = off;
	REG(I2C_DATA_CMD) = 0x100u;
	REG(I2C_START) = 1;
	bool ok = false;
	for (int spin = 0; spin < 100; spin++) {
		if (REG(I2C_STATUS) & I2C_STATUS_RFNE) {
			*value = (uint8_t)(REG(I2C_DATA_CMD) & 0xFFu);
			ok = true;
			break;
		}
		hal_delay_us(20);
	}
	REG(I2C_CLR_INTR);
	bus_close();
	return ok;
}
#endif

const hal_rtc_t hrc_rtc = {
	.get = hrc_rtc_get,
	.set = hrc_rtc_set,
	.valid = hrc_rtc_valid,
	.reg = rtc_read,
};

#endif	// CONFIG_RTC

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 buses (docs/spec/hardware-gd77.md 4). Each is built from its entry in bus_cfg.h and handed to the chip glue as
// a generic interface: I2C bus A (AT1846S, EEPROM) and B as i2c_bus_t, the data flash, the display and the HR_C6000
// port as spi_bus_t. Software buses run on GPIO through bus/i2c_gpio and bus/spi_gpio. The hardware choices: I2C0 for
// either two-wire bus (platform/k22f/i2c.c), SPI0 for the HR_C6000 port with its chip select by GPIO or as SPI0's
// PCS0. A set of choices bus_cfg.h refuses leaves those buses refusing every transfer.
#include "gd77.h"
#include <string.h>
#include "storage_gd77.h"
#include "bus_cfg.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "bus/i2c_gpio/i2c_gpio.h"
#include "bus/spi_gpio/spi_gpio.h"
#include "FreeRTOS.h"
#include "semphr.h"
#if CONFIG_WATCHDOG
#include "app/watchdog.h"
#endif

static k22f_status_t status[GD77_BUS_COUNT];

// The software buses keep the CPU in busy waits: the start task's first storage reads over I2C bus A (the EEPROM at
// 100 kHz) and the data flash hold it for several seconds before the idle task runs once (8 s measured on a radio,
// 2026-12-08), past the watchdog's hang check. Each task-level transaction feeds it instead (watchdog.h
// watchdog_kick), as the NAND drivers' long loops do; a transaction itself is milliseconds at most
static void bus_busy(void)
{
#if CONFIG_WATCHDOG
	watchdog_kick(hal_millis());
#endif
}

// A set of choices the pins can't carry (bus_cfg.h) leaves every bus refusing
static bool cfg_valid(void)
{
	return gd77_bus_cfg_check(gd77_bus_cfg, GD77_BUS_COUNT) == 0;
}

// --- Open-drain lines for the software I2C buses: released = input (the pull-up takes it high), low = driven 0 ---

static void od_line(uint8_t pin, bool high)
{
	if (high) {
		k22f_pin_dir(pin, false);
	} else {
		k22f_pin_write(pin, false);
		k22f_pin_dir(pin, true);
	}
}

static void a_scl(bool high) { k22f_pin_write(PIN_I2CA_SCL, high); }
static void a_sda(bool high) { od_line(PIN_I2CA_SDA, high); }
static bool a_sda_in(void) { return k22f_pin_read(PIN_I2CA_SDA); }
static void b_scl(bool high) { k22f_pin_write(PIN_I2CB_SCL, high); }
static void b_sda(bool high) { od_line(PIN_I2CB_SDA, high); }
static bool b_sda_in(void) { return k22f_pin_read(PIN_I2CB_SDA); }

// 100 kHz standard mode on both
static const i2c_gpio_t soft_i2c_a = { .scl = a_scl, .sda = a_sda, .sda_in = a_sda_in, .delay_us = hal_delay_us,
				       .half_us = 5 };
static const i2c_gpio_t soft_i2c_b = { .scl = b_scl, .sda = b_sda, .sda_in = b_sda_in, .delay_us = hal_delay_us,
				       .half_us = 5 };
// The EEPROM's transactions while the radio is still down (gd77_i2c_a_boot_fast) go through the 400 kHz loop of
// fastbus_gd77.c: the start reads the settings ring and the codeplug index from it, seconds at 100 kHz. The 24C512 takes
// 400 kHz; the AT1846S's top rate is unconfirmed, so it only ever sees this before its soft reset (radio init), never
// once it is set up. GD77_EE_FAST=0 keeps 100 kHz throughout
#ifndef GD77_EE_FAST
#define GD77_EE_FAST		1
#endif

static bool refuse_write(void *ctx, uint8_t addr7, const uint8_t *data, size_t n)
{
	(void)ctx;
	(void)addr7;
	(void)data;
	(void)n;
	return false;
}

static bool refuse_write_read(void *ctx, uint8_t addr7, const uint8_t *w, size_t wn, uint8_t *r, size_t rn)
{
	(void)ctx;
	(void)addr7;
	(void)w;
	(void)wn;
	(void)r;
	(void)rn;
	return false;
}

// A bus whose configuration is refused refuses every transfer
static const i2c_bus_t i2c_refused = { .write = refuse_write, .write_read = refuse_write_read };
static const i2c_bus_t soft_bus_a = I2C_GPIO_BUS(&soft_i2c_a);
static const i2c_bus_t soft_bus_b = I2C_GPIO_BUS(&soft_i2c_b);

static const i2c_bus_t *i2c_a, *i2c_b;
static SemaphoreHandle_t i2c_a_lock;
static bool i2c_a_fast;		// gd77_i2c_a_boot_fast
static uint8_t ee_fast_check;	// gd77_bus_fast: 0 not tried, 1 passed (in use), 2 failed, 3 built off
// What the EEPROM and the data flash cost (gd77_bus_io): bytes and core cycles, since reset and up to radio init
typedef struct {
	uint32_t ee_bytes, nor_bytes;
	uint64_t ee_cycles, nor_cycles;
} bus_io_t;
static bus_io_t io_now, io_boot;
static uint32_t io_hz;		// SystemCoreClock when io_boot was taken
static volatile bool i2c_a_busy;	// a task-level transaction is on the wire (i2c_a_write_isr stays off)

#define I2C_HW_HZ	100000u		// the rate the software buses run at, until a radio shows the chips take more
// I2C on the pins: open drain with the pull-ups the software bus uses
#define I2C_PCR(mux)	(K22F_MUX(mux) | K22F_OPEN_DRAIN | K22F_PULLUP)

static const i2c_bus_t *i2c_setup(gd77_bus_id_t id, const i2c_bus_t *soft, const i2c_gpio_t *gpio)
{
	const gd77_bus_cfg_t *c = &gd77_bus_cfg[id];
	if (!cfg_valid()) {
		status[id] = K22F_ERR_ARG;
		return &i2c_refused;
	}
	// A hung slave holding SDA low is clocked free on the pins as GPIO first, whichever master runs the bus
	i2c_gpio_recover(gpio);
	if (!c->hw) {
		status[id] = K22F_OK;
		return soft;
	}
	for (uint32_t k = 0; k < GD77_BUS_PINS && c->pins[k].fn != K22F_FN_NONE; k++) {
		k22f_pin_config(c->pins[k].pin, I2C_PCR(c->mux));
	}
	status[id] = k22f_i2c0_init(I2C_HW_HZ);
	return status[id] == K22F_OK ? &k22f_i2c0_bus : &i2c_refused;
}

void gd77_i2c_init(void)
{
	if (i2c_a_lock == NULL) {
		i2c_a_lock = xSemaphoreCreateMutex();
	}
	i2c_a = i2c_setup(GD77_BUS_I2C_A, &soft_bus_a, &soft_i2c_a);
	i2c_b = i2c_setup(GD77_BUS_I2C_B, &soft_bus_b, &soft_i2c_b);
}

static bool lock(void);
static void unlock(void);

// The same 64 bytes from the EEPROM at 100 kHz and through the fast loop: the fast one is used only if they match
static bool ee_fast_ok(void)
{
	static const uint8_t at[2] = { 0, 0 };
	uint8_t slow[64], fast[64];
	if (i2c_a != &soft_bus_a || !soft_bus_a.write_read(soft_bus_a.ctx, GD77_EEPROM_ADDR7, at, 2, slow, sizeof(slow))) {
		return false;
	}
	memset(fast, 0, sizeof(fast));
	return gd77_ee_fast_bus.write_read(NULL, GD77_EEPROM_ADDR7, at, 2, fast, sizeof(fast)) &&
	       memcmp(slow, fast, sizeof(slow)) == 0;
}

void gd77_i2c_a_boot_fast(bool on)
{
	if (!on) {
		if (i2c_a_fast || ee_fast_check != 1) {
			io_boot = io_now;	// the start's reads end here (radio init)
			io_hz = SystemCoreClock;
		}
		i2c_a_fast = false;
		return;
	}
	if (!GD77_EE_FAST) {
		ee_fast_check = 3;
		return;
	}
	if (ee_fast_check == 0) {
		ee_fast_check = 2;
		if (lock()) {
			bus_busy();
			ee_fast_check = ee_fast_ok() ? 1 : 2;
			unlock();
		}
	}
	i2c_a_fast = ee_fast_check == 1;
}

uint8_t gd77_bus_fast(void)
{
	return ee_fast_check;
}

static uint32_t cyc_to_ms(uint64_t cycles, uint32_t hz)
{
	return hz >= 1000u ? (uint32_t)(cycles / (hz / 1000u)) : 0u;
}

static void io_out(const bus_io_t *in, uint32_t hz, gd77_bus_io_t *out)
{
	out->ee_bytes = in->ee_bytes;
	out->ee_ms = cyc_to_ms(in->ee_cycles, hz);
	out->nor_bytes = in->nor_bytes;
	out->nor_ms = cyc_to_ms(in->nor_cycles, hz);
}

void gd77_bus_io(gd77_bus_io_t *now, gd77_bus_io_t *boot)
{
	io_out(&io_now, SystemCoreClock, now);
	io_out(&io_boot, io_hz, boot);
}

// The bus for a transaction to addr7: the fast timing only for the EEPROM, only before the radio starts, only in software
static const i2c_bus_t *a_bus(uint8_t addr7)
{
	return (i2c_a_fast && addr7 == GD77_EEPROM_ADDR7 && i2c_a == &soft_bus_a) ? &gd77_ee_fast_bus : i2c_a;
}

static bool lock(void)
{
	return i2c_a_lock == NULL || xSemaphoreTake(i2c_a_lock, pdMS_TO_TICKS(100)) == pdTRUE;
}

static void unlock(void)
{
	if (i2c_a_lock != NULL) {
		xSemaphoreGive(i2c_a_lock);
	}
}

bool i2c_a_write(uint8_t addr7, const uint8_t *data, uint32_t n)
{
	if (i2c_a == NULL || !lock()) {
		return false;
	}
	bus_busy();
	i2c_a_busy = true;
	const i2c_bus_t *b = a_bus(addr7);
	uint32_t c0 = DWT->CYCCNT;
	bool ok = b->write(b->ctx, addr7, data, n);
	if (addr7 == GD77_EEPROM_ADDR7) {
		io_now.ee_bytes += n;
		io_now.ee_cycles += DWT->CYCCNT - c0;
	}
	i2c_a_busy = false;
	unlock();
	return ok;
}

bool i2c_a_write_read(uint8_t addr7, const uint8_t *w, uint32_t wn, uint8_t *r, uint32_t rn)
{
	if (i2c_a == NULL || !lock()) {
		return false;
	}
	bus_busy();
	i2c_a_busy = true;
	const i2c_bus_t *b = a_bus(addr7);
	uint32_t c0 = DWT->CYCCNT;
	bool ok = b->write_read(b->ctx, addr7, w, wn, r, rn);
	if (addr7 == GD77_EEPROM_ADDR7) {
		io_now.ee_bytes += wn + rn;
		io_now.ee_cycles += DWT->CYCCNT - c0;
	}
	i2c_a_busy = false;
	unlock();
	return ok;
}

// From the modem interrupts (the DMR per-burst RF switch): one write on bus A, refused at once when a task-level
// transaction is on the wire. The interrupt runs to its end before any task continues, so the two never interleave
bool i2c_a_write_isr(uint8_t addr7, const uint8_t *data, uint32_t n)
{
	if (i2c_a == NULL || i2c_a_busy) {
		return false;
	}
	return i2c_a->write(i2c_a->ctx, addr7, data, n);
}

// Bus B carries no radio function; it is set up (released lines) and offered for the diagnostics only
const i2c_bus_t *gd77_i2c_b(void)
{
	return i2c_b;
}

// --- SPI buses ---

static bool spi_refuse(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	(void)tx;
	(void)rx;
	(void)len;
	return false;
}

static void cs_none(bool active)
{
	(void)active;
}

// Data flash: software, mode 0. Selected = driven low; deselected = released to its pull-ups, the external one and the
// pin's own (pin_table.h; PTA19 is also XTAL0, so it is never driven high). The external one alone is slow: a command
// right after the release still found the chip selected on a radio (2026-12-06), so the next read went on from the
// last one, 6 bytes on (a 1-byte read, then the 5-byte fast read header). The release therefore waits until the line
// reads high, and then on: the MCU sees the rising line high before the chip does. A few port reads were too short for
// that, and which builds could write the chip hung on their timing (2026-12-10)
#define NOR_CS_RISE_POLLS	20000u	// about 1 ms at most: a line that never rises still lets the radio run
#define NOR_CS_HIGH_US		5u
static void nor_sck(bool high) { k22f_pin_write(PIN_NOR_SCK, high); }
static void nor_mosi(bool high) { k22f_pin_write(PIN_NOR_MOSI, high); }
static bool nor_miso(void) { return k22f_pin_read(PIN_NOR_MISO); }
static const spi_gpio_t soft_nor = { .sck = nor_sck, .mosi = nor_mosi, .miso = nor_miso, .cpol = false, .cpha = false };

static void nor_select(bool active)
{
	if (active) {
		k22f_pin_write(PIN_NOR_CS, false);
		k22f_pin_dir(PIN_NOR_CS, true);
	} else {
		k22f_pin_dir(PIN_NOR_CS, false);
		for (uint32_t i = 0; i < NOR_CS_RISE_POLLS && !k22f_pin_read(PIN_NOR_CS); i++) {
		}
		hal_delay_us(NOR_CS_HIGH_US);
	}
}

static bool nor_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	if (status[GD77_BUS_NOR] != K22F_OK) {
		return false;
	}
	bus_busy();
	uint32_t c0 = DWT->CYCCNT;
	spi_gpio_xfer(&soft_nor, tx, rx, len);
	io_now.nor_bytes += len;
	io_now.nor_cycles += DWT->CYCCNT - c0;
	return true;
}

const spi_bus_t gd77_nor_bus = { .select = nor_select, .xfer = nor_xfer };


// Display: software, write only, data set while the clock is low and taken on the rising edge (mode 3). The A0
// (command / data) line stays with the display code
static void lcd_sck(bool high) { k22f_pin_write(PIN_LCD_SCK, high); }
static void lcd_sda(bool high) { k22f_pin_write(PIN_LCD_SDA, high); }
static const spi_gpio_t soft_lcd = { .sck = lcd_sck, .mosi = lcd_sda, .cpol = true, .cpha = true };

static void lcd_select(bool active)
{
	k22f_pin_write(PIN_LCD_CS, !active);
}

static bool lcd_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	(void)rx;
	if (status[GD77_BUS_LCD] != K22F_OK) {
		return false;
	}
	spi_gpio_xfer(&soft_lcd, tx, NULL, len);
	return true;
}

const spi_bus_t gd77_lcd_bus = { .select = lcd_select, .xfer = lcd_xfer };

// HR_C6000 port: SPI0, mode 1, about 770 kHz at a 49 MHz bus (bus / 2 / 64 x 2, clock_math.h k22f_dspi_hz), the chip
// select by GPIO, or SPI0's PCS0 on the same pin with the GPIO version's 1 us setup and hold. Each transaction masks
// interrupts up to the RTOS syscall level, where the modem interrupts run (dmr_gd77.c), so they never land inside one
// (modem-hrc6000.md 1)
static const k22f_dspi_cfg_t c6k_spi = { .inst = 0, .cpol = false, .cpha = true, .pbr = 0, .br = 6, .dbr = true,
					 .cs_ns = 1000 };
#define C6K_PCS		0u	// PTD0 = SPI0_PCS0

static void c6k_select(bool active)
{
	if (active) {
		k22f_pin_write(PIN_C6K_CS, false);
		hal_delay_us(1);
	} else {
		hal_delay_us(1);
		k22f_pin_write(PIN_C6K_CS, true);
	}
}

static bool c6k_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return k22f_dspi_xfer(0, tx, rx, len);
}

static const spi_bus_t c6k_hw = { .select = c6k_select, .xfer = c6k_xfer };
static const spi_bus_t spi_missing = { .select = cs_none, .xfer = spi_refuse };
static const spi_bus_t *c6k_bus = &spi_missing;
static bool c6k_pcs;

// A software port on PTD0..3 isn't written (the pins carry SPI0, the faster choice)
void gd77_c6k_bus_init(void)
{
	const gd77_bus_cfg_t *c = &gd77_bus_cfg[GD77_BUS_C6K];
	c6k_bus = &spi_missing;
	c6k_pcs = false;
	if (!cfg_valid()) {
		status[GD77_BUS_C6K] = K22F_ERR_ARG;
		return;
	}
	if (!c->hw) {
		status[GD77_BUS_C6K] = K22F_ERR_NOT_IMPLEMENTED;
		return;
	}
	if (c->hw_cs) {
		// The pin goes from its idle GPIO high to PCS0, which the module holds high (PCSIS) while deselected
		k22f_dspi_init(&c6k_spi);
		k22f_pin_config(PIN_C6K_CS, K22F_MUX(c->mux) | K22F_DRIVE_HIGH);
		c6k_pcs = true;
	} else {
		k22f_dspi_init(&c6k_spi);
		c6k_bus = &c6k_hw;
	}
	status[GD77_BUS_C6K] = K22F_OK;
}

// One configuration port transaction with the chip select held: header, then data
bool gd77_c6k_transfer(void *ctx, const uint8_t *hdr, uint8_t hdr_len, const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	(void)ctx;
	UBaseType_t mask = portSET_INTERRUPT_MASK_FROM_ISR();
	if (c6k_pcs) {
		bool ok = k22f_dspi_xfer_pcs(0, C6K_PCS, hdr, NULL, hdr_len, len == 0u) &&
			  (len == 0u || k22f_dspi_xfer_pcs(0, C6K_PCS, tx, rx, len, true));
		portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
		return ok;
	}
	c6k_bus->select(true);
	bool ok = c6k_bus->xfer(hdr, NULL, hdr_len) && c6k_bus->xfer(tx, rx, len);
	c6k_bus->select(false);
	portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
	return ok;
}

// The software SPI buses need only their clock at its idle level
void gd77_bus_init(void)
{
	if (!cfg_valid()) {
		status[GD77_BUS_NOR] = K22F_ERR_ARG;
		status[GD77_BUS_LCD] = K22F_ERR_ARG;
		return;
	}
	spi_gpio_idle(&soft_nor);
	spi_gpio_idle(&soft_lcd);
	status[GD77_BUS_NOR] = K22F_OK;
	status[GD77_BUS_LCD] = K22F_OK;
}

k22f_status_t gd77_bus_status(uint8_t id)
{
	return id < GD77_BUS_COUNT ? status[id] : K22F_ERR_ARG;
}

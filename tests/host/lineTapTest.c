// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive tap's lending (drivers/audio/sample_tap/tap_lend.c) and the transmit line's air side and PA timing
// (drivers/audio/line_tap/line_tap.c), against a fake sample tap and clock: no PA without samples (a refused ring
// never keys a bare carrier), the PA only after the dark time, a cancel wins, and the memory is never in both
// directions at once
#include <stdio.h>
#include <string.h>
#include "audio/line_tap/line_tap.h"
#include "audio/sample_tap/sample_tap.h"
#include "../../drivers/audio/sample_tap/tap_lend.c"
#include "../../drivers/audio/line_tap/line_tap.c"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// --- Fakes: the platform, the clock and the sample tap ---
uint32_t SystemCoreClock = 160000000u;
static uint32_t now_us;
static bool rx_running, tx_running, ring_set;
static uint32_t put_n, pa_calls, locks;
static uint16_t pa_last;
static bool keyed;

uint32_t hal_micros(void) { return now_us; }
void mcu_pin_analog(mcu_gpio_t *p, uint16_t pins) {}
void mcu_pin_af(mcu_gpio_t *p, uint16_t pins, uint8_t af, bool od) {}
bool mcu_pwm_init(uint8_t tim, uint8_t ch, uint32_t hz, uint16_t steps) { return true; }
void mcu_pwm_set(uint8_t tim, uint8_t ch, uint16_t duty) {}
bool sample_tap_rx_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len)
{
	if (rx_running || tx_running) {
		return false;
	}
	rx_running = true;
	return true;
}
void sample_tap_rx_stop(void) { rx_running = false; }
bool sample_tap_rx_running(void) { return rx_running; }
uint16_t sample_tap_rx_read(int16_t *buf, uint16_t max) { return max; }
void sample_tap_rx_flush(void) {}
void sample_tap_tx_ring(const sample_tap_out_t *out, void *mem, uint16_t bytes) { ring_set = true; }
uint16_t sample_tap_tx_put(const int16_t *s, uint16_t n) { put_n += n; return n; }
bool sample_tap_tx_start(uint32_t hz) { tx_running = true; return true; }
void sample_tap_tx_stop(void) { tx_running = false; ring_set = false; }
bool sample_tap_tx_running(void) { return tx_running; }
bool sample_tap_tx_playing(void) { return tx_running; }
bool sample_tap_tones(const sample_tap_out_t *out, uint32_t hz, uint16_t f1, uint8_t a1, uint16_t f2, uint8_t a2) { return true; }
bool sample_tap_tones_playing(void) { return false; }
bool sample_tap_afsk(const sample_tap_out_t *out, uint32_t hz, const uint8_t *tones, uint16_t nbits, uint16_t baud,
		     uint16_t mark_hz, uint16_t space_hz, uint8_t amp) { return true; }

static bool air_keyed(void) { return keyed; }
static void pa_on(uint16_t level) { pa_calls++; pa_last = level; }
static uint32_t lock(void) { locks++; return 0; }
static void unlock(uint32_t m) {}
static bool afsk_line(bool on) { return true; }

static mcu_gpio_t port;
static volatile uint32_t ccr;
static uint16_t mem[64];
static const tap_lend_cfg_t lend_cfg = { .pin = { &port, 1u }, .adc_ch = 1, .ring = mem, .len = 64 };
static const line_tap_cfg_t line_cfg = {
	.pin = { &port, 2u }, .tim = 4, .ch = 4, .af = 2, .ccr = &ccr, .period = 1024, .hz = 24000,
	.duty = mem, .duty_bytes = sizeof mem, .air_keyed = air_keyed, .afsk_line = afsk_line, .afsk_amp = 76,
	.dark_ms = 170, .pa_on = pa_on, .lock = lock, .unlock = unlock,
};

static void key_up(uint16_t level)
{
	keyed = true;
	line_tap_pa_arm(level);
}

static void key_down(void)
{
	line_tap_pa_cancel();
	line_tap_tx_stop();
	keyed = false;
}

int main(void)
{
	static const int16_t s[48];

	tap_lend_setup(&lend_cfg);
	line_tap_setup(&line_cfg);

	// Not keyed for the air path: nothing goes out, the PA stays dark
	CHECK(line_tap_tx_write(s, 48) == 0);
	CHECK(!line_tap_tx_start());

	// The receive tap still holds the memory at the key-up: no samples, and the PA stays dark past the dark time
	CHECK(tap_lend_rx_start(16000));
	key_up(900);
	now_us += 500000u;
	CHECK(line_tap_tx_write(s, 48) == 0);
	CHECK(!line_tap_tx_start());
	CHECK(pa_calls == 0);
	CHECK(!ring_set);
	key_down();

	// The receive tap stopped: samples flow at once, the PA only once the dark time passed, then once
	tap_lend_rx_stop();
	key_up(900);
	CHECK(line_tap_tx_write(s, 48) == 48);
	CHECK(line_tap_tx_start());
	now_us += 169999u;
	CHECK(line_tap_tx_write(s, 48) == 48);
	CHECK(pa_calls == 0);
	now_us += 1u;
	CHECK(line_tap_tx_write(s, 48) == 48);
	CHECK(pa_calls == 1 && pa_last == 900);
	now_us += 1000000u;
	CHECK(line_tap_tx_write(s, 48) == 48);
	CHECK(pa_calls == 1);

	// Lent: the receive tap can't start on the transmit side's memory until the stop gives it back
	CHECK(!tap_lend_rx_start(16000));
	key_down();
	CHECK(tap_lend_rx_start(16000));
	// Running at one rate: another rate is refused, the same one is a no-op
	CHECK(!tap_lend_rx_start(9600));
	CHECK(tap_lend_rx_start(16000));
	tap_lend_rx_stop();

	// A cancel (rf_safe) before the dark time ends: the PA never turns on
	key_up(700);
	CHECK(line_tap_tx_write(s, 48) == 48);
	line_tap_pa_cancel();
	now_us += 200000u;
	CHECK(line_tap_tx_write(s, 48) == 48);
	CHECK(pa_calls == 1);
	key_down();

	// A new key-up's level pairs with its own time, never an older key-up's
	key_up(800);
	now_us += 100000u;
	CHECK(line_tap_tx_write(s, 48) == 48);
	CHECK(pa_calls == 1);
	now_us += 70000u;
	CHECK(line_tap_tx_write(s, 48) == 48);
	CHECK(pa_calls == 2 && pa_last == 800);
	key_down();
	CHECK(locks > 0);

	printf("lineTapTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}

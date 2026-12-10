// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the mic's optional noise-reduction chip, run as the stock mic runs it.
// Bus: bit-banged I2C on PC6 (clock) and PC7 (data), address 0x78 (write 0xF0), both lines low when idle; presence on
// PC8 (pulled down: high while the chip is awake). Single-byte commands: 0x51 wake (sent twice, 50 ms apart), 0x50 sleep,
// 0x10|n level, transmit 0x25 on / 0x26 off, receive 0x23 on / 0x24 off / 0x27; each mode command sent twice, 1 ms
// apart. A write goes ahead whether the chip acknowledges or not.
#include "hw.h"
#include "nr.h"

#define SCL 6u
#define SDA 7u
#define HALF_US 10u		// each edge waits 10 us
#define ADDR_TRIES 10u		// tries for the address (stock 100; kept short for the 2 s watchdog)
#define ACK_POLLS 2048u		// the acknowledge wait, clock high

nr_stat_t nr_stat = {.tx_mode = 0xFFu, .rx_mode = 0xFFu};
static uint8_t lvl_tx, lvl_rx;
static uint16_t idle;		// 10 ms ticks to sleep; 1 = due, 0 = off
static uint16_t holdoff;	// 10 ms ticks after a sleep before a wake
static uint32_t tick_ms;

static void edge(void)
{
	delay_us(HALF_US);
}

static void sda_out(void)
{
	pin_mode(GPIOC, SDA, PM_OUT);
}

static void sda_in(void)	// pulled up for the chip's answer
{
	GPIOC->BSRR = 1u << SDA;
	pin_mode(GPIOC, SDA, PM_PULL);
}

static void start(void)
{
	sda_out();
	edge();
	pin_hi(GPIOC, SDA);
	edge();
	pin_hi(GPIOC, SCL);
	edge();
	pin_hi(GPIOC, SDA);
	edge();
	pin_lo(GPIOC, SDA);
	edge();
	pin_lo(GPIOC, SCL);
	edge();
}

static void stop(void)		// ends with the clock low, as the bus idles
{
	pin_lo(GPIOC, SCL);
	edge();
	pin_lo(GPIOC, SDA);
	edge();
	pin_hi(GPIOC, SCL);
	edge();
	pin_hi(GPIOC, SDA);
	edge();
	pin_lo(GPIOC, SCL);
}

static void put(uint8_t b)
{
	sda_out();
	edge();
	for (unsigned i = 0; i < 8u; i++, b = (uint8_t)(b << 1)) {
		pin_lo(GPIOC, SCL);
		edge();
		if ((b & 0x80u) != 0u) {
			pin_hi(GPIOC, SDA);
		} else {
			pin_lo(GPIOC, SDA);
		}
		edge();
		pin_hi(GPIOC, SCL);
		edge();
	}
	pin_lo(GPIOC, SCL);
	edge();
}

static bool ack(void)
{
	pin_lo(GPIOC, SCL);
	sda_in();
	edge();
	bool ok = false;
	for (unsigned t = 0; t < ACK_POLLS && !ok; t++) {
		pin_hi(GPIOC, SCL);
		edge();
		ok = !pin_get(GPIOC, SDA);
	}
	pin_lo(GPIOC, SCL);
	edge();
	sda_out();
	return ok;
}

static void write1(uint8_t cmd)
{
	bool ok = false;
	for (unsigned t = 0; t < ADDR_TRIES && !ok; t++) {
		start();
		put(0xF0);
		ok = ack();
		wdg_kick();
	}
	put(cmd);
	(void)ack();
	stop();
	nr_stat.writes++;
	nr_stat.addr_acks += ok ? 1u : 0u;
	nr_stat.last_cmd = cmd;
}

static void wake(void)
{
	if (!nr_stat.asleep) {
		return;
	}
	for (unsigned t = 0; t < 40u && holdoff != 0u; t++) {
		delay_ms(5);
		wdg_kick();
		holdoff = holdoff > 1u ? (uint16_t)(holdoff - 1u) : 0u;
	}
	holdoff = 0;
	write1(0x51);
	delay_ms(50);
	wdg_kick();
	write1(0x51);
	delay_ms(1);
	nr_stat.asleep = false;
	idle = 0;
}

static void level(uint8_t n)
{
	wake();
	write1((uint8_t)(0x10u | (n & 0x0Fu)));
	idle = 100;
}

static void twice(uint8_t cmd)
{
	write1(cmd);
	delay_ms(1);
	write1(cmd);
}

void nr_pins(void)
{
	pin_lo(GPIOC, SCL);
	pin_lo(GPIOC, SDA);
	pin_mode(GPIOC, SCL, PM_OUT);
	pin_mode(GPIOC, SDA, PM_OUT);
	pin_lo(GPIOC, 8);		// ODR 0: pulled down
	pin_mode(GPIOC, 8, PM_PULL);
}

void nr_detect(void)
{
	// PC8 is high while the chip is awake. A chip left asleep (by an earlier run, then a reset) holds it low until woken,
	// so a low line gets a wake: an answer or the line going high means it is there
	nr_stat.present = false;
	if (pin_get(GPIOC, 8)) {
		delay_ms(5);
		nr_stat.present = pin_get(GPIOC, 8);
	}
	if (!nr_stat.present) {
		uint32_t acks = nr_stat.addr_acks;
		write1(0x51);
		delay_ms(50);
		wdg_kick();
		nr_stat.present = nr_stat.addr_acks != acks || pin_get(GPIOC, 8);
	}
	nr_stat.asleep = true;		// as at the stock mic's start: asleep, no mode set, sleep timer 1 s
	nr_stat.tx_mode = nr_stat.rx_mode = 0xFFu;
	idle = 100;
	holdoff = 0;
	tick_ms = ms_now;
}

void nr_levels(uint8_t tx, uint8_t rx)
{
	lvl_tx = tx;
	lvl_rx = rx;
}

void nr_poll(bool tx, bool rx)
{
	if (!nr_stat.present) {
		return;
	}
	// Transmit: 0 = on (0x25), 1 = off (0x26)
	uint8_t t = tx ? 0u : 1u;
	if (t != nr_stat.tx_mode) {
		nr_stat.tx_mode = t;
		if (nr_stat.asleep) {
			wake();
			level(lvl_tx);
		}
		twice(t == 0u ? 0x25u : 0x26u);
		if (t != 0u) {
			idle = 100;
		}
	}
	// Receive: 1 = on (0x23), 0 = off (0x24)
	uint8_t r = rx ? 1u : 0u;
	if (r != nr_stat.rx_mode) {
		nr_stat.rx_mode = r;
		if (nr_stat.asleep) {
			wake();
			level(lvl_rx);
		}
		twice(r == 1u ? 0x23u : 0x24u);
		if (r == 0u) {
			idle = 100;
		}
	}
	// 10 ms ticks: the sleep timer and the hold-off after a sleep
	while ((int32_t)(ms_now - tick_ms) >= 10) {
		tick_ms += 10u;
		if (idle > 1u) {
			idle--;
		}
		if (holdoff != 0u) {
			holdoff--;
		}
	}
	if (idle == 1u && !nr_stat.asleep && nr_stat.rx_mode != 1u && nr_stat.tx_mode != 0u) {
		write1(0x50);
		nr_stat.asleep = true;
		holdoff = 20;
		idle = 0;
	}
}

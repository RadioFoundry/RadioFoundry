// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <assert.h>
#include <stdio.h>
#include "platform.h"

static uint32_t diplex0;
static bool module_on, pending;
static uint8_t sample;
static unsigned bytes, errors;
static hrc_link_uart_stats_t stats;

static bool test_pin_read(uint8_t pin) { (void)pin; return false; }
#undef IO_DIPLEX0
#define IO_DIPLEX0 diplex0
#define hrc_pin_read test_pin_read
#include "../bt_dm36.c"

const bt_cmdset_t bt_cmdset_at_probe = { 0 };

uint32_t hal_millis(void) { return 0; }
bool board_radio_is_transmitting(void) { return false; }
void bt_dev_task_lock(void) {}
void bt_dev_task_unlock(void) {}
void bt_dev_error(void) { errors++; }
void bt_dev_byte(uint8_t c) { assert(c == '+'); bytes++; }
void hrc_irq_enable(uint8_t source, bool on) { (void)source; (void)on; }
void hrc_uart_rx_irq(uint32_t base, bool on) { (void)base; (void)on; }
void hrc_uart_rx_clear(uint32_t base) { assert(base == UART3_BASE); pending = false; }
void hrc_link_uart_init(uint32_t base, uint8_t irq, uint32_t baud)
{
	assert(base == UART3_BASE && irq == IRQ_UART3 && baud == BT_BAUD);
}
void hrc_pin_out(uint8_t pin, bool level)
{
	assert(pin == PIN_BT_ENABLE);
	module_on = level;
}
void hrc_link_uart_stats(hrc_link_uart_stats_t *out) { *out = stats; }
size_t hrc_link_uart_read(uint8_t *buf, size_t max)
{
	if (!pending || max == 0) {
		return 0;
	}
	pending = false;
	buf[0] = sample;
	return 1;
}
size_t hrc_link_uart_write(const uint8_t *buf, size_t len)
{
	assert(module_on && len == 9u && buf[0] == 'A');
	return len;
}

int main(void)
{
	const bt_part_t query = { "AT+VER?\r\n", 9u };
	assert(bt_port.supply(true) && module_on);

	// The module's TX pin can produce a framing error when it first turns on.
	stats.line_errors++;
	pending = true;
	bt_port.service();
	assert(module_on && !pending && errors == 0u && bytes == 0u);

	assert(bt_port.send(&query, 1));
	sample = '+';
	pending = true;
	bt_port.service();
	assert(module_on && errors == 0u && bytes == 1u);

	stats.line_errors++;
	pending = true;
	bt_port.service();
	assert(!module_on && errors == 1u && bytes == 1u);
	puts("btProbePortTest: startup noise ignored, reply faults stop the probe");
	return 0;
}

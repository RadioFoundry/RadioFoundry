// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "config.h"
#if CONFIG_BT
#include "bluetooth/bt_dev.h"
#include "bluetooth/cmd_at/bt_cmd_at_probe.h"
#include "dm32.h"
#include "hal_time.h"
#include "pins.h"
#include "platform.h"

#define BT_BAUD		115200u
#define BT_UART_MUX	(0xFu << 13)
#define BT_POWER_MAX_MS	2000u

static bool powered;
static bool query_sent;
static uint32_t power_ms;
static hrc_link_uart_stats_t uart_stats;

static bool quiet(void)
{
	return !board_radio_is_transmitting() && !hrc_pin_read(PIN_AMP_EN);
}

static bool supply(bool on)
{
	if (on && !quiet()) {
		return false;
	}
	if (on) {
		hrc_irq_enable(IRQ_UART3, false);
		IO_DIPLEX0 &= ~BT_UART_MUX;
		hrc_link_uart_init(UART3_BASE, IRQ_UART3, BT_BAUD);
		hrc_link_uart_stats(&uart_stats);
		hrc_pin_out(PIN_BT_ENABLE, true);
		power_ms = hal_millis();
		query_sent = false;
	} else {
		hrc_pin_out(PIN_BT_ENABLE, false);
		hrc_irq_enable(IRQ_UART3, false);
		hrc_uart_rx_irq(UART3_BASE, false);
		IO_DIPLEX0 |= BT_UART_MUX;
	}
	powered = on;
	return true;
}

static void service(void)
{
	if (!powered) {
		return;
	}
	// The shared session pauses while the radio is busy. The bench probe must still end.
	if (hal_millis() - power_ms >= BT_POWER_MAX_MS) {
		(void)supply(false);
		bt_dev_task_lock();
		bt_dev_error();
		bt_dev_task_unlock();
		return;
	}
	// Bound the work per key scan, even if the UART keeps receiving.
	uint8_t bytes[32];
	hrc_link_uart_stats_t stats;
	bt_dev_task_lock();
	hrc_link_uart_stats(&stats);
	size_t n = hrc_link_uart_read(bytes, sizeof(bytes));
	// Enabling the module can cause a framing error before its TX pin settles. Only faults after the query
	// may have damaged the version reply.
	bool fault = query_sent && (stats.line_errors != uart_stats.line_errors || stats.overruns != uart_stats.overruns);
	if (fault) {
		bt_dev_error();
	} else if (query_sent) {
		for (size_t i = 0; i < n; i++) {
			bt_dev_byte(bytes[i]);
		}
	}
	bt_dev_task_unlock();
	if (fault) {
		(void)supply(false);
	}
	uart_stats = stats;
}

static bool send(const bt_part_t *parts, uint8_t count)
{
	if (!powered || !quiet()) {
		return false;
	}
	// Drop any boot bytes still queued between the last poll and the query.
	uint8_t stale[32];
	bt_dev_task_lock();
	while (hrc_link_uart_read(stale, sizeof(stale)) == sizeof(stale)) {
	}
	hrc_uart_rx_clear(UART3_BASE);
	hrc_link_uart_stats(&uart_stats);
	bt_dev_task_unlock();
	for (uint8_t i = 0; i < count; i++) {
		if (hrc_link_uart_write(parts[i].p, parts[i].n) != parts[i].n) {
			(void)supply(false);
			bt_dev_task_lock();
			bt_dev_error();
			bt_dev_task_unlock();
			return false;
		}
	}
	query_sent = true;
	return true;
}

const bt_port_t bt_port = {
	.cmdset = &bt_cmdset_at_probe,
	.service = service,
	.send = send,
	.supply = supply,
	.quiet = quiet,
};
#endif

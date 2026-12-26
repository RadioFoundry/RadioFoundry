// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Bluetooth module's UART for the debug link's tunnel (hal_bt_uart_t, docs/spec/hardware-dm36.md 6): UART3 on PTA13
// (from the module) and PTA14 (to it), 115200 8N1, and the supply on PTB16. Nothing else uses the module: it is off, and
// the pins are inputs, whenever no tunnel runs
#include "config.h"
#if CONFIG_BT_TUNNEL
#include "platform.h"
#include "pins.h"
#include "dm36_bt_uart.h"

#define BT_BAUD			115200u
// IO_DIPLEX0's selectors of UART3's RXD and TXD pads (bits 14:13 and 16:15): 0 the UART, 3 a GPIO
#define DIPLEX0_UART3_GPIO	(0xFu << 13)

static void bt_supply(bool on)
{
	hrc_pin_out(PIN_BT_ENABLE, on);
}

static bool bt_open(void)
{
	IO_DIPLEX0 &= ~DIPLEX0_UART3_GPIO;
	hrc_link_uart_init(UART3_BASE, IRQ_UART3, BT_BAUD);
	bt_supply(true);	// after the UART: the module starts with its receive line idle
	return true;
}

static void bt_close(void)
{
	bt_supply(false);
	hrc_link_uart_stop();
	IO_DIPLEX0 |= DIPLEX0_UART3_GPIO;
}

const hal_bt_uart_t dm36_bt_uart = {
	.open = bt_open,
	.close = bt_close,
	.baud = hrc_link_uart_baud,
	.supply = bt_supply,
	.read = hrc_link_uart_read,
	.write = hrc_link_uart_write,
};
#endif

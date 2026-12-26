// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D168UV GPS: the module on USART2 (PA2 TX, PA3 RX), 9600 8N1, through the platform's GPS driver (gps_uart/).
// The module's supply is transceiver GPIO 6 (d168uv_gps_power). The module is MediaTek style ($PMTK); its default
// output is parsed as is
#include "config.h"
#include "d168uv.h"
#include "pins.h"
#include "gps_uart/gps_uart.h"

#if CONFIG_GPS	// off: the driver and its interrupt handler are left out, and the radio has no GPS

// pins.h gives a pin as "port, mask"
#define PORT_OF(p)		PORT_OF_(p)
#define PORT_OF_(port, mask)	port
#define MASK_OF(p)		MASK_OF_(p)
#define MASK_OF_(port, mask)	mask

static const mcu_gps_cfg_t gps = {
	.uart = MCU_USART2, .irq = MCU_USART2_IRQn,
	.rx_port = PORT_OF(PIN_GPS_RX), .rx_pin = MASK_OF(PIN_GPS_RX),
	.baud = 9600,
	// The module answers about 1 s after its supply comes on, and the supply waits for the radio's set-up of the
	// transceiver (a few hundred ms after board_init): 8 s leaves room for both
	.listen_ms = 8000,
	.power = d168uv_gps_power,
	.tx_port = PORT_OF(PIN_GPS_TX), .tx_pin = MASK_OF(PIN_GPS_TX),
};

void MCU_USART2_HANDLER(void)
{
	mcu_gps_irq();
}

void d168uv_gps_init(void)
{
	mcu_gps_init(&gps);
}
#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV GPS: the CASIC module on USART2 (PA2 TX, PA3 RX), 9600 8N1, through the platform's GPS driver
// (gps_uart/). Its supply switch is not known yet: the module is taken as powered with the radio. A CASIC module is
// known by its first $xxTXT sentence and gets the set-up below; any other module's output is parsed as is
#include "config.h"
#include "d890uv.h"
#include "pins.h"
#include "gps_uart/gps_uart.h"

#if CONFIG_GPS	// off: the driver and its interrupt handler are left out, and the radio has no GPS

// One fix a second, GGA and RMC (what the position source reads), GSA and GSV too for the GPS status screen, GPS alone
#if CONFIG_GPS_SKY
#define PCAS03	"PCAS03,1,0,1,1,1,0,0,0\n"
#else
#define PCAS03	"PCAS03,1,0,0,0,1,0,0,0\n"
#endif
static const gps_setup_t setup[] = {
	{ "$??TXT", "PCAS02,1000\n" PCAS03 "PCAS04,1\n" },
};

static const mcu_gps_cfg_t gps = {
	.uart = MCU_USART2, .irq = MCU_USART2_IRQn,
	.rx_port = PORT_OF(PIN_GPS_RX), .rx_pin = MASK_OF(PIN_GPS_RX),
	.baud = 9600,
	.listen_ms = 8000,
	.power = NULL,
	.tx_port = PORT_OF(PIN_GPS_TX), .tx_pin = MASK_OF(PIN_GPS_TX),
	.setup_n = sizeof setup / sizeof setup[0], .setup = setup,
};

void MCU_USART2_HANDLER(void)
{
	mcu_gps_irq();
}

void d890uv_gps_init(void)
{
	mcu_gps_init(&gps);
}
#endif

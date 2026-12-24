// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV GPS: the module on USART2 (PA2 TX, PA3 RX), 9600 8N1, through the platform's GPS driver
// (gps_uart/). The module's supply is RF chip 1's output 6 (d890uv_gps_power, radio_d890uv.c). A CASIC module is known
// by its first $xxTXT sentence, sent at power-on before any position. Any other module gets the Unicore set-up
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
#if CONFIG_GPS_SKY
	// Some units' Unicore module sends no satellites until asked: GSA and GSV on (message class 0, IDs 2 and 3)
	{ "$??GGA", "CFGMSG,0,2,1\nCFGMSG,0,3,1\n" },
#endif
};

static const mcu_gps_cfg_t gps = {
	.uart = MCU_USART2, .irq = MCU_USART2_IRQn,
	.rx_port = PORT_OF(PIN_GPS_RX), .rx_pin = MASK_OF(PIN_GPS_RX),
	.baud = 9600,
	// The supply waits for the radio's set-up of the RF chips, and the module answers a second or two after it
	.listen_ms = 8000,
	.power = d890uv_gps_power,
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

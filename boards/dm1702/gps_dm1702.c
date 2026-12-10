// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 GPS (the DM-X / DM-1702B case and the GPS variant of the board; hardware-dm1702.md 3, 15.19): an ATGM336H whose
// NMEA comes in on USART1 RX (PA10) at 9600 baud, its supply switched by PD9 (high = on), through the shared STM32 GPS
// receiver (platform/stm32f4/gps_uart). Radios with and without the module share an image, so the module is powered
// for the listen window only and switched off again when nothing is heard; a sentence keeps it on, every sentence goes
// to the position service, and PD9 follows Settings > Location > GPS from then on. The stock firmware's PCAS
// configuration (GGA, RMC and VTG; GPS plus BeiDou) is saved in the module, so nothing is sent to it
#include "config.h"
#include "dm1702.h"
#include "pins.h"
#include "platform.h"
#include "gps_uart/gps_uart.h"

#if CONFIG_GPS	// off: the driver and its interrupt handler are left out, and the radio has no GPS

static const uint32_t rates[] = { 9600 };

static void power(bool on)
{
	PIN_WRITE(PIN_GPS_POWER, on);
}

static void absent(void)
{
	power(false);
}

static const stm32_gps_cfg_t gps = {
	.uart = USART1, .irq = USART1_IRQn,
	.rx_port = PIN_PORT(PIN_GPS_RX), .rx_pin = PIN_MASK(PIN_GPS_RX), .rx_af = GPIO_AF7_USART1,
	.rates = rates, .n_rates = sizeof(rates) / sizeof(rates[0]), .listen_ms = 5000,
	.absent = absent, .power = power,
};

void USART1_IRQHandler(void)
{
	stm32_gps_irq();
}

void dm1702_gps_init(void)
{
	stm32_pin_out(PIN_PORT(PIN_GPS_POWER), PIN_MASK(PIN_GPS_POWER), true, false);	// on for the listen window
	stm32_gps_init(&gps);
}
#endif

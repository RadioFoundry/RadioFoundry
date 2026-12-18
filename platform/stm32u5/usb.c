// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// USB port glue for TinyUSB on the STM32U5's OTG_FS core (TinyUSB's dwc2 driver, OPT_MCU_STM32U5). Device only,
// PA11 (DM) / PA12 (DP) on alternate function 10, the core's own D+ pull-up, VBUS not sensed. The 48 MHz clock is
// PLL1's Q output (clock.c), from the crystal
#include "config.h"
#if CONFIG_USB	// the whole file
#include "platform.h"
#include "usb/usb_port.h"
#include "tusb.h"

#define OTG_FS_PRIORITY		6	// at or below the RTOS max syscall level 4
#define OTG_FS_AF		10u

void usb_port_init(void)
{
	u5_pin_af(GPIOA, U5_PIN(11) | U5_PIN(12), OTG_FS_AF, false);
	// VDDUSB valid (clock.c sets it too: the core stays isolated from its pins without it)
	RCC->AHB3ENR |= RCC_AHB3ENR_PWREN;
	(void)RCC->AHB3ENR;
	PWR->SVMCR |= PWR_SVMCR_USV;
	RCC->AHB2ENR1 |= RCC_AHB2ENR1_OTGEN;
	(void)RCC->AHB2ENR1;
	// The bootloader may have left the core running: start from reset values
	RCC->AHB2RSTR1 |= RCC_AHB2RSTR1_OTGRST;
	RCC->AHB2RSTR1 &= ~RCC_AHB2RSTR1_OTGRST;

	NVIC_SetPriority(OTG_FS_IRQn, OTG_FS_PRIORITY);
	// TinyUSB enables the interrupt itself (dcd_int_enable) once the core is set up, and its PHY set-up turns the
	// transceiver on with VBUS sensing off
}

void usb_port_soft_disconnect(bool disconnect)
{
	if (disconnect) {
		tud_disconnect();
	} else {
		tud_connect();
	}
}

void OTG_FS_IRQHandler(void)
{
	tud_int_handler(0);
}

void u5_usb_serial_number(char *buf, uint8_t len)
{
	static const char hex[] = "0123456789ABCDEF";
	const uint8_t *uid = (const uint8_t *)UID_BASE;
	uint8_t n = 0;

	for (uint8_t i = 0; (i < 12) && (n + 2 < len); i++) {
		buf[n++] = hex[uid[i] >> 4];
		buf[n++] = hex[uid[i] & 0x0F];
	}
	buf[n] = '\0';
}

#endif	// CONFIG_USB

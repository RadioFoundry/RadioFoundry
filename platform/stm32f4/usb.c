// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// USB port glue for TinyUSB on an STM32F4 USB core (Synopsys DWC2; docs/spec/stm32f4-startup.md 3): device only, full
// speed on a built-in PHY, VBUS sensing off, the core's interrupt at priority 6. The board picks the core
// (STM32_USB_CORE, platform.mk): the OTG_FS core on PA11 (DM) / PA12 (DP), the default, or the OTG_HS core with its
// built-in full speed PHY on PB14 (DM) / PB15 (DP). TinyUSB calls them root hub ports 0 and 1 (USB_PORT_RHPORT).
// The 48 MHz USB clock is PLL Q (e.g. 144 / 3), set up with the system clock; both cores take it in full speed mode.
#include "config.h"
#if CONFIG_USB	// the whole file
#include "platform.h"
#include "usb/usb_port.h"
#include "tusb.h"

#define USB_IRQ_PRIORITY	6	// at or below the RTOS max syscall level 4 (FreeRTOSConfig.h)

#if STM32_USB_OTG_HS
_Static_assert(USB_PORT_RHPORT == 1, "TinyUSB's DWC2 port 1 is the OTG_HS core");
#define USB_IRQn		OTG_HS_IRQn
#else
_Static_assert(USB_PORT_RHPORT == 0, "TinyUSB's DWC2 port 0 is the OTG_FS core");
#define USB_IRQn		OTG_FS_IRQn
#endif

void usb_port_init(void)
{
#if STM32_USB_OTG_HS
	// The built-in full speed PHY: AF12 on PB14 / PB15, the core's clock only. The ULPI clock stays off (it is for an
	// external high speed PHY; RM0090 35.2), in run and in sleep mode, or the core waits for a PHY that isn't there
	stm32_pin_af(GPIOB, GPIO_PIN_14 | GPIO_PIN_15, GPIO_AF12_OTG_HS_FS, false, GPIO_NOPULL);
	RCC->AHB1ENR &= ~RCC_AHB1ENR_OTGHSULPIEN;
	RCC->AHB1LPENR &= ~RCC_AHB1LPENR_OTGHSULPILPEN;
	__HAL_RCC_USB_OTG_HS_CLK_ENABLE();
	(void)RCC->AHB1ENR;

	// The bootloader may have left the core running: start from reset values
	__HAL_RCC_USB_OTG_HS_FORCE_RESET();
	__HAL_RCC_USB_OTG_HS_RELEASE_RESET();
#else
	stm32_pin_af(GPIOA, GPIO_PIN_11 | GPIO_PIN_12, GPIO_AF10_OTG_FS, false, GPIO_NOPULL);
	__HAL_RCC_USB_OTG_FS_CLK_ENABLE();
	(void)RCC->AHB2ENR;

	// The bootloader may have left the core running: start from reset values
	__HAL_RCC_USB_OTG_FS_FORCE_RESET();
	__HAL_RCC_USB_OTG_FS_RELEASE_RESET();
#endif

	HAL_NVIC_SetPriority(USB_IRQn, USB_IRQ_PRIORITY, 0);
	// TinyUSB enables the interrupt itself (dcd_int_enable) once the core is set up
}

void usb_port_soft_disconnect(bool disconnect)
{
	if (disconnect) {
		tud_disconnect();
	} else {
		tud_connect();
	}
}

#if STM32_USB_OTG_HS
void OTG_HS_IRQHandler(void)
#else
void OTG_FS_IRQHandler(void)
#endif
{
	tud_int_handler(USB_PORT_RHPORT);
}

void stm32_usb_serial_number(char *buf, uint8_t len)
{
	static const char hex[] = "0123456789ABCDEF";
	const uint8_t *uid = (const uint8_t *)UID_BASE;	// 96-bit unique device ID
	uint8_t n = 0;

	for (uint8_t i = 0; (i < 12) && (n + 2 < len); i++) {
		buf[n++] = hex[uid[i] >> 4];
		buf[n++] = hex[uid[i] & 0x0F];
	}
	buf[n] = '\0';
}

#endif	// CONFIG_USB

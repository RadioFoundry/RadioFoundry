// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 pieces the flash stub and BL2's loader share (u5stub_hw.h)
#include <stdbool.h>
#include <stdint.h>
#include "stm32u5xx.h"
#include "stubusb_dwc2.h"
#include "u5stub_header.h"
#include "u5stub_hw.h"

#define OTG_FS_AF		10u	// PA11 / PA12's alternate function for OTG_FS

// ---- the USB core (stubusb_dwc2.h): OTG_FS, as platform/stm32u5/usb.c sets it up

const uint32_t stubusb_base = USB_OTG_FS_BASE_NS;

// VDDUSB marked valid (the core is isolated from its pins without it), PA11 / PA12 on the core, its clock on. The
// 48 MHz clock is PLL1's Q output, which RadioFoundry and BL2 leave running (platform/stm32u5/clock.c)
void stubusb_hw_init(void)
{
	RCC->AHB3ENR |= RCC_AHB3ENR_PWREN;
	(void)RCC->AHB3ENR;
	PWR->SVMCR |= PWR_SVMCR_USV;
	RCC->AHB2ENR1 |= RCC_AHB2ENR1_GPIOAEN;
	(void)RCC->AHB2ENR1;
	GPIOA->AFR[1] = (GPIOA->AFR[1] & ~(0xFFu << 12)) | (OTG_FS_AF << 12) | (OTG_FS_AF << 16);
	GPIOA->OSPEEDR |= 0xFu << 22;
	GPIOA->MODER = (GPIOA->MODER & ~(0xFu << 22)) | (0xAu << 22);	// PA11, PA12 alternate function
	RCC->AHB2ENR1 |= RCC_AHB2ENR1_OTGEN;
	(void)RCC->AHB2ENR1;
}

// The transceiver on, VBUS sensing off and the B session forced valid (no VBUS pin)
void stubusb_phy_on(void)
{
	USB_OTG_FS_NS->GCCFG = (USB_OTG_FS_NS->GCCFG & ~USB_OTG_GCCFG_VBDEN) | USB_OTG_GCCFG_PWRDWN;
	USB_OTG_FS_NS->GOTGCTL |= USB_OTG_GOTGCTL_BVALOEN | USB_OTG_GOTGCTL_BVALOVAL;
}

void u5stub_serial(char out[25])
{
	static const char hex[] = "0123456789ABCDEF";
	const uint8_t *uid = (const uint8_t *)UID_BASE;
	for (unsigned i = 0; i < 12u; i++) {
		out[2u * i] = hex[uid[i] >> 4];
		out[2u * i + 1u] = hex[uid[i] & 0x0Fu];
	}
	out[24] = '\0';
}

// ---- the power switch (U5STUB_ENTRY_POWER)

static uint32_t power;		// the power word | 0x80000000, 0 for none
static uint32_t off_since;	// when the switch was first read off, 0 while on

static GPIO_TypeDef *power_port(uint32_t p)
{
	return (GPIO_TypeDef *)(uintptr_t)(GPIOA_BASE_NS + p * (GPIOB_BASE_NS - GPIOA_BASE_NS));
}

void u5stub_power_init(uint32_t flags, uint32_t word)
{
	uint32_t hp = word >> 12 & 0xFu, sp = word >> 4 & 0xFu;
	if (!(flags & U5STUB_ENTRY_POWER) || hp > 8u || sp > 8u) {
		return;
	}
	power = word | 0x80000000u;
	RCC->AHB2ENR1 |= (1u << hp) | (1u << sp);	// GPIOAEN .. GPIOIEN are bits 0-8
	(void)RCC->AHB2ENR1;
	GPIO_TypeDef *h = power_port(hp), *s = power_port(sp);
	uint32_t hn = word >> 8 & 0xFu, sn = word & 0xFu;
	h->BSRR = 1u << hn;
	h->MODER = (h->MODER & ~(3u << (2u * hn))) | (1u << (2u * hn));
	s->PUPDR = (s->PUPDR & ~(3u << (2u * sn))) | ((word & 0x20000u) ? 1u << (2u * sn) : 0u);
	s->MODER &= ~(3u << (2u * sn));
}

void u5stub_power_poll(void)
{
	if (power == 0) {
		return;
	}
	uint32_t sn = power & 0xFu, hn = power >> 8 & 0xFu;
	bool high = (power_port(power >> 4 & 0xFu)->IDR >> sn & 1u) != 0;
	GPIO_TypeDef *h = power_port(power >> 12 & 0xFu);
	if (high != ((power & 0x10000u) != 0)) {
		off_since = 0;
		h->BSRR = 1u << hn;
		return;
	}
	uint32_t now = stub_ms() | 1u;
	if (off_since == 0) {
		off_since = now;
	} else if (now - off_since >= U5STUB_POWER_OFF_MS) {
		h->BSRR = 1u << (hn + 16u);	// off, unless something else powers the radio
	}
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone BT01 pins, as RadioFoundry's mic firmware drives them on a mic (HARDWARE.md says how each was found).
// On top of these: PB0-7 is the panel's data bus, and PB4-7 are the key rows between panel accesses; PC0-3 are the key
// columns; PA2 / PA3 is USART2 to the Bluetooth module, PA9 / PA10 USART1 to the radio's cable
#ifndef PINS_H
#define PINS_H

#include "mcu_io.h"

#define BT01_CRYSTAL_HZ		12000000u
#define BT01_CORE_HZ		120000000u

#define PIN_POWER_KEY		GPIOA, MCU_PIN(0)	// high while pressed
#define PIN_BT_ENABLE		GPIOA, MCU_PIN(7)	// the Bluetooth module's supply
#define PIN_AMP_OFF		GPIOA, MCU_PIN(8)	// the speaker amplifier: low = on
#define PIN_AUDIO_ENABLE	GPIOA, MCU_PIN(13)	// SWDIO until mcu_swd_release
#define PIN_PTT2		GPIOA, MCU_PIN(14)	// SWCLK until mcu_swd_release; low = pressed
#define PIN_POWER_LATCH		GPIOA, MCU_PIN(15)	// high keeps the mic on (a JTAG pin out of reset)
#define PIN_LCD_RD		GPIOB, MCU_PIN(8)
#define PIN_FLASH_CS		GPIOB, MCU_PIN(9)	// an SPI flash's select, not used: held high
#define PIN_LCD_CS		GPIOB, MCU_PIN(12)
#define PIN_LCD_RESET		GPIOB, MCU_PIN(13)
#define PIN_LCD_DC		GPIOB, MCU_PIN(14)	// low: a command
#define PIN_LCD_WR		GPIOB, MCU_PIN(15)
#define PIN_PTT			GPIOC, MCU_PIN(5)	// low = pressed
#define PIN_NR_SCL		GPIOC, MCU_PIN(6)
#define PIN_NR_SDA		GPIOC, MCU_PIN(7)
#define PIN_NR_PRESENT		GPIOC, MCU_PIN(8)
#define PIN_LED			GPIOC, MCU_PIN(12)	// low green, high red, floating off

#define DAC_TONE		0u	// PA4, the beeps
#define DAC_BACKLIGHT		1u	// PA5
#define ADC_BATTERY		1u	// PA1, behind a divider by two
#define ADC_SIDE_KEYS		6u	// PA6, a resistor ladder
#define ADC_PC4			14u	// not identified

// The USBD core's own D+ pull-up: this bit takes it off (AT32F403A reference manual, USBD_CFG)
#define USB_CFG			(*(volatile uint32_t *)(USBD_BASE + 0x60u))
#define USB_CFG_PULLUP_OFF	(1u << 1)

#endif

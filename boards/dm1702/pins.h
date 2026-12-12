// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Baofeng DM-1702 / DM-X pin map. Few are known yet. Don't take another STM32 radio's map; this is a separate board
// design. Pins go here as they are traced, as port, mask. Nothing else is driven: PE2 and PE6 read held high from
// outside the MCU
#ifndef DM1702_PINS_H
#define DM1702_PINS_H

#include "platform.h"

// LCD and keypad backlight, active high (measured)
#define PIN_BACKLIGHT		GPIOD, GPIO_PIN_8

// The LCD, a Sitronix ST7735S (RDDID 7C 89 F0, measured) on FSMC bank 1, 8 bits: D0-D7 PD14, PD15, PD0, PD1, PE7-PE10
// (STM32_FSMC_D0_D3, STM32_FSMC_D4_D7), NOE PD4, NWE PD5, chip select PD6 as a GPIO (PD7 is the SPI flash's chip
// select, so NE1 on PD7 isn't used), RS on A17, and the
// reset on PD13 (active low). From a cold start the panel answers garbage (RDDID
// 54 5F 5F) and stays white whatever PD11 or the software reset do; one pulse of PD13 low and high made the next RDDID
// read 7C 89 F0 and the panel draw (measured: a cold start with a try per step). Nothing drives PD13 before this, so
// it floats and the panel sits half in reset. PD11 isn't the reset and is left alone
#define PIN_LCD_CS		GPIOD, GPIO_PIN_6
#define PIN_LCD_RS		GPIOD, GPIO_PIN_12	// FSMC A17
#define LCD_RS_LINE		17
#define PIN_LCD_RST		GPIOD, GPIO_PIN_13

// Keypad strobes, driven low one at a time, inputs with pull-ups between scans; the return lines are FSMC D0-D5,
// active low with pull-ups. Strobe A is PA6: with key 1 held, letting PA6 go (input, pull-up) released D0 and letting
// PE0 go didn't (measured, three rounds). The bootloader leaves it output low; init makes it a strobe like the others,
// so no strobe stays low while the LCD drives the data lines (a held key would short a driven-high line to it)
#define PIN_KEY_STROBE_A	GPIOA, GPIO_PIN_6	// 1, 4, 7, *, up, MENU
#define PIN_KEY_STROBE_B	GPIOD, GPIO_PIN_2	// 2, 5, 8, 0, down, BACK
#define PIN_KEY_STROBE_C	GPIOD, GPIO_PIN_3	// 3, 6, 9, #

// The SPI flash, a W25Q128JV (JEDEC ID EF 40 18 read on the radio): SCK PB3, MISO PB4, MOSI PB5, chip select PD7,
// active low. The select is held high from start-up so the panel's bus never selects it
#define PIN_FLASH_SCK		GPIOB, GPIO_PIN_3
#define PIN_FLASH_MISO		GPIOB, GPIO_PIN_4
#define PIN_FLASH_MOSI		GPIOB, GPIO_PIN_5
#define PIN_FLASH_CS		GPIOD, GPIO_PIN_7
// The GPS module: its NMEA on USART1 RX, its supply switched by PD9 (push-pull, high = on)
#define PIN_GPS_RX		GPIOA, GPIO_PIN_10
#define PIN_GPS_POWER		GPIOD, GPIO_PIN_9

// PTT, active low, two inputs, either one low being PTT, both with the internal
// pull-up. On the tested radio the side PTT pulls PE11 low (measured with PE11's pull-up on: low on every press, PE12
// unmoved); what drives PE12 isn't confirmed (possibly the speaker-mic jack)
#define PIN_PTT			GPIOE, GPIO_PIN_12
#define PIN_PTT2		GPIOE, GPIO_PIN_11

// The orange top key, active low (bench 2026-11-22: PB10 low for as long as the key is held, five presses; it reads
// high with either internal pull, so it has an external pull-up; the internal one is set as well). PB11 dips for about
// 0.35 s at most presses and is left alone: what it is isn't known
#define PIN_KEY_TOP		GPIOB, GPIO_PIN_10

// The top LED, two colors, each active high: green PE0, red PE1, both on show orange (measured). The bootloader leaves
// PE0 output low (green off); PE1 reads low through what is likely a driver's base resistor
#define PIN_LED_GREEN		GPIOE, GPIO_PIN_0
#define PIN_LED_RED		GPIOE, GPIO_PIN_1

// Battery divider tap candidate, ADC1 IN1: 2.65 V at rest, about a third of the pack (ratio unconfirmed). Analog mode
// only, never driven (power_dm1702.c)
#define PIN_BATTERY		GPIOA, GPIO_PIN_1
// The volume pot's wiper on PA0 (ADC1 IN0); PE13 high powers the pot (measured: PA0 sits at 3.3 V with PE13 low and
// follows the knob, about 32-1665 mV, with it high). PE13 goes high at boot and stays there
#define PIN_VOLUME		GPIOA, GPIO_PIN_0
#define PIN_VOX			GPIOA, GPIO_PIN_3	// ADC1 IN3: the VOX level detector, a smoothed microphone level
#define PIN_VOLUME_EN		GPIOE, GPIO_PIN_13

// The receive path, one enable per band, high after the AT1846S is tuned and the other band's low; both low at boot
// and in transmit
#define PIN_RX_UHF		GPIOA, GPIO_PIN_2
#define PIN_RX_VHF		GPIOA, GPIO_PIN_5
// The AT1846S squelch output, read as an input with a pull-up: high = carrier. Shown in the board view
#define PIN_RX_CARRIER		GPIOB, GPIO_PIN_1
// The speaker amplifier: PB9 its power, PB8 its mute (high = muted), and PE15 the FM audio route, high on an FM channel
#define PIN_AMP_POWER		GPIOB, GPIO_PIN_9
#define PIN_AMP_MUTE		GPIOB, GPIO_PIN_8
#define PIN_AUDIO_FM		GPIOE, GPIO_PIN_15
// The HR_C6000's bit-banged configuration port and its power-down line (c6000_dm1702.c)
#define PIN_C6000_CS		GPIOE, GPIO_PIN_2
#define PIN_C6000_SCK		GPIOE, GPIO_PIN_3
#define PIN_C6000_MOSI		GPIOE, GPIO_PIN_4
#define PIN_C6000_MISO		GPIOE, GPIO_PIN_5
#define PIN_C6000_PWD		GPIOE, GPIO_PIN_6
// Its voice port (V_SPI): SPI2, AF5, chip select on PB12
#define PIN_C6000_VSCK		GPIOB, GPIO_PIN_13
#define PIN_C6000_VMISO		GPIOB, GPIO_PIN_14
#define PIN_C6000_VMOSI		GPIOB, GPIO_PIN_15
#define PIN_C6000_VCS		GPIOB, GPIO_PIN_12
// Its interrupt lines: PC0 the timeslot, PC1 the system, PC2 the RF transmit request; inputs with pull-up,
// falling edge (the shared DMR glue owns them, platform/stm32f4/hrc/dmr_glue.c)
// Transmit lines: PC4 and PC5 high only in transmit (antenna switch or TX supply, PA enable), PC6 the TX
// band (high = UHF), PA4 (DAC1) the PA drive. Only an image built with TX=y drives them (radio_dm1702.c); the default
// image leaves them as the bootloader left them
#define PIN_TX_SWITCH		GPIOC, GPIO_PIN_4
#define PIN_TX_ENABLE		GPIOC, GPIO_PIN_5
#define PIN_TX_UHF		GPIOC, GPIO_PIN_6
#define PIN_PA_DRIVE		GPIOA, GPIO_PIN_4

// Helpers that take the two-argument pin macros above: PIN_WRITE(PIN_BACKLIGHT, true)
#define PIN_PORT(...)		PIN_PORT2_(__VA_ARGS__)
#define PIN_MASK(...)		PIN_MASK2_(__VA_ARGS__)
#define PIN_PORT2_(port, pin)	(port)
#define PIN_MASK2_(port, pin)	(pin)
#define PIN_WRITE(p, level)	stm32_pin_write(PIN_PORT(p), PIN_MASK(p), (level))
#define PIN_READ(p)		stm32_pin_read(PIN_PORT(p), PIN_MASK(p))

#endif

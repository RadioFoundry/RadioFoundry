// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV pin map (STM32U575). Each pin is a port and a bit mask. What a pin does is from the radio's wiring as
// far as it is known; the rows marked "unknown" are set to their reset-safe level and not used yet
#ifndef D890UV_PINS_H
#define D890UV_PINS_H

#include "mcu_io.h"

// The clock: the 12 MHz crystal to 120 MHz (board.c, and the FOTA first stage)
#define D890UV_CRYSTAL_HZ	12000000u
#define D890UV_CORE_HZ		120000000u

// pins.h gives a pin as "port, mask"
#define PORT_OF(p)		PORT_OF_(p)
#define PORT_OF_(port, mask)	port
#define MASK_OF(p)		MASK_OF_(p)
#define MASK_OF_(port, mask)	mask

// LCD, 8080 bus: data on PE7-PE14 (bit 0 on PE7), shared with the keypad's drive lines (input_d890uv.c)
#define LCD_DATA_PORT		GPIOE
#define LCD_DATA_SHIFT		7u
#define LCD_DATA_MASK		((uint16_t)(0xFFu << LCD_DATA_SHIFT))
#define LCD_WR_PORT		GPIOD
#define LCD_WR_BIT		MCU_PIN(15)
#define PIN_LCD_WR		LCD_WR_PORT, LCD_WR_BIT
#define PIN_LCD_RS		GPIOD, MCU_PIN(12)	// D/C: high = data
#define PIN_LCD_RESET		GPIOD, MCU_PIN(13)
#define PIN_LCD_CS		GPIOD, MCU_PIN(14)
// Backlight: TIM3 channel 3 PWM
#define PIN_BACKLIGHT		GPIOB, MCU_PIN(0)
#define BACKLIGHT_AF		2u

// Keypad: the drive lines are the LCD's data lines; the three sense lines read low on a pressed key
#define KEY_SENSES		3u
#define PIN_KEY_SENSE0		GPIOC, MCU_PIN(4)
#define PIN_KEY_SENSE1		GPIOB, MCU_PIN(1)
#define PIN_KEY_SENSE2		GPIOB, MCU_PIN(2)
#define KEY_DRIVES		8u
// Keys on lines of their own, low = pressed. PF2's line is the debug port's SWCLK: read in place, its mode untouched,
// so the debug port keeps working (an external pull-up holds it high)
#define PIN_PTT			GPIOA, MCU_PIN(10)
#define PIN_KEY_PF1		GPIOE, MCU_PIN(2)
#define PIN_KEY_PF2		GPIOA, MCU_PIN(14)
#define PIN_KEY_PF3		GPIOA, MCU_PIN(8)
#define PIN_ENC_A		GPIOC, MCU_PIN(9)	// the channel knob (EXTI 8 and 9): A leads B on a clockwise turn
#define PIN_ENC_B		GPIOC, MCU_PIN(8)

// Power: the hold output (high = stay on; the bootloader leaves it high) and the volume knob's power switch
#define PIN_POWER_HOLD		GPIOC, MCU_PIN(3)
#define PIN_POWER_SWITCH	GPIOA, MCU_PIN(0)	// high = off

// Analog inputs (ADC1 channels)
#define PIN_RX_AUDIO		GPIOC, MCU_PIN(0)
#define ADC_RX_AUDIO		1u
#define PIN_BATTERY		GPIOC, MCU_PIN(1)
#define ADC_BATTERY		2u
#define BATTERY_NUM		13200u	// mV per 4096 counts (the divider), before the factory calibration's offset
#define BATTERY_DEN		4096u
#define BATTERY_EMPTY_MV_D890	6010u	// 3.0 V a cell: the loads would pull the supply out below this
#define PIN_VOLUME		GPIOC, MCU_PIN(2)
#define ADC_VOLUME		3u
#define PIN_PA7_SENSE		GPIOA, MCU_PIN(7)	// unknown
#define ADC_PA7_SENSE		12u

// Transmit: the PA enable and the TX gate follow the TX-active line (EXTI 6, both edges); the PA level on DAC channel
// 0 (PA4), the UHF receive band-pass tuning voltage on DAC channel 1 (PA5)
#define PIN_PA_ENABLE		GPIOA, MCU_PIN(15)
#define PIN_TX_GATE		GPIOE, MCU_PIN(1)
#define PIN_TX_ACTIVE		GPIOD, MCU_PIN(6)
#define DAC_PA			0u
#define DAC_BPF			1u

// The analog path switches: five lines, six states (radio_d890uv.c)
#define PIN_MUX_A1		GPIOA, MCU_PIN(1)
#define PIN_MUX_E0		GPIOE, MCU_PIN(0)
#define PIN_MUX_D2		GPIOD, MCU_PIN(2)
#define PIN_MUX_D1		GPIOD, MCU_PIN(1)
#define PIN_MUX_D0		GPIOD, MCU_PIN(0)
// RF path selects: PC13 follows the main receiver (side A or B), PC7 is one of the RF path outputs
#define PIN_PATH_MAIN		GPIOC, MCU_PIN(13)
#define PIN_PATH_C7		GPIOC, MCU_PIN(7)
// The speaker amplifier's enable: high plays
#define PIN_SPK_AMP		GPIOC, MCU_PIN(12)
// Tone output (TIM4 channel 4), high impedance while idle
#define PIN_TONE		GPIOB, MCU_PIN(9)

// LEDs: PE5 red, PE3 blue, PE4 green
#define PIN_LED_RED		GPIOE, MCU_PIN(5)
#define PIN_LED_E3		GPIOE, MCU_PIN(3)
#define PIN_LED_E4		GPIOE, MCU_PIN(4)

// The two WX4818N transceivers' 3-wire bus: shared clock and data, one enable each (low = selected). Chip 0 receives
// the main channel and transmits, chip 1 is the second receiver
#define PIN_RF_SCLK		GPIOB, MCU_PIN(3)
#define PIN_RF_SDIO		GPIOB, MCU_PIN(4)
#define PIN_RF_CS0		GPIOB, MCU_PIN(5)
#define PIN_RF_CS1		GPIOD, MCU_PIN(3)

// The SCT3288 DMR baseband: SPI2 on PB12-PB15, its supply, reset, two control lines and the data-waiting lines
#define PIN_SCT_NSS		GPIOB, MCU_PIN(12)
#define PIN_SCT_SCK		GPIOB, MCU_PIN(13)
#define PIN_SCT_MISO		GPIOB, MCU_PIN(14)
#define PIN_SCT_MOSI		GPIOB, MCU_PIN(15)
#define SCT_SPI_AF		5u
#define PIN_SCT_POWER		GPIOC, MCU_PIN(6)	// high = on
#define PIN_SCT_RESET		GPIOD, MCU_PIN(8)	// low = in reset
#define PIN_SCT_CTL9		GPIOD, MCU_PIN(9)	// low while the chip is off
#define PIN_SCT_CTL10		GPIOD, MCU_PIN(10)	// low while the chip is off
#define PIN_SCT_HOBI		GPIOD, MCU_PIN(11)	// high = data waiting
#define PIN_SCT_READY2		GPIOD, MCU_PIN(7)

// SPI NAND (Kioxia TC58CVG2S0H, 4 Gbit), bit-banged
#define PIN_NAND_CS		GPIOC, MCU_PIN(5)
#define PIN_NAND_CLK		GPIOE, MCU_PIN(15)
#define PIN_NAND_MOSI		GPIOB, MCU_PIN(10)
#define PIN_NAND_MISO		GPIOB, MCU_PIN(8)
// Its geometry and setup, for the application and the FOTA first stage alike: 4 KB pages, 64 a block, 2048 blocks.
// The spare bytes readable with the chip's ECC on (its default) are taken as half the 256-byte spare area, as on the
// 2 Gbit part of this family. Feature 0xB0: ECC on, high speed read off (the internal data move needs it off); every
// block locked (0xA0 = 0x38) except during a program or erase
#define NAND_PAGE_SIZE		4096u
#define NAND_PAGES_PER_BLOCK	64u
#define NAND_SPARE_SIZE		128u
#define NAND_BLOCKS		2048u
#define NAND_CONFIG		0x10u
#define NAND_LOCK_ALL		0x38u

// The bit-banged I2C bus: the AM receiver (KTMicro, 7-bit 0x35) and the volume device (7-bit 0x2E)
#define PIN_I2C_SDA		GPIOB, MCU_PIN(6)
#define PIN_I2C_SCL		GPIOB, MCU_PIN(7)

// Serial ports: GPS (USART2, 9600), Bluetooth (UART4, 115200)
#define PIN_GPS_TX		GPIOA, MCU_PIN(2)
#define PIN_GPS_RX		GPIOA, MCU_PIN(3)
#define PIN_BT_TX		GPIOC, MCU_PIN(10)
#define PIN_BT_RX		GPIOC, MCU_PIN(11)

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D168UV pin map (AT32F403A). Each pin is a port and a bit mask. Pins marked "to be checked" have their role
// from the wiring as far as it is known, not from a test on the radio yet
#ifndef D168UV_PINS_H
#define D168UV_PINS_H

#include "mcu_io.h"

// The 12 MHz crystal to 192 MHz (board.c, the first stage): the fastest clock whose PLL still gives the USB its 48 MHz
// (/ 4), and the P25 voice encoder's headroom beside the rest of a transmission
#define D168UV_CRYSTAL_HZ	12000000u
#define D168UV_CORE_HZ		192000000u

// LCD, 8080 bus: data on PE7-PE14 (bit 0 on PE7), shared with the keypad's drive lines (input_d168uv.c)
#define LCD_DATA_PORT		GPIOE
#define LCD_DATA_SHIFT		7u
#define LCD_DATA_MASK		((uint16_t)(0xFFu << LCD_DATA_SHIFT))
#define LCD_WR_PORT		GPIOD
#define LCD_WR_BIT		MCU_PIN(15)
#define PIN_LCD_WR		LCD_WR_PORT, LCD_WR_BIT
#define PIN_LCD_RS		GPIOD, MCU_PIN(12)	// D/C: high = data
#define PIN_LCD_RESET		GPIOD, MCU_PIN(13)
#define PIN_LCD_CS		GPIOD, MCU_PIN(14)
// Backlight: on or off for now (high = on, to be checked); TMR8 channel 2N can dim it
#define PIN_BACKLIGHT		GPIOB, MCU_PIN(0)

// Keypad: six drive lines (PE7-PE12, the LCD's D0-D5) and three sense lines that read low on a pressed key
#define KEY_SENSES		3u
#define PIN_KEY_SENSE0		GPIOC, MCU_PIN(5)
#define PIN_KEY_SENSE1		GPIOB, MCU_PIN(1)
#define PIN_KEY_SENSE2		GPIOB, MCU_PIN(2)
#define KEY_DRIVES		6u
// Keys on lines of their own, low = pressed. PF1 and PF2 are on the debug port's SWDIO and SWCLK: read in place, their
// mode untouched, so the debug port keeps working. Which of the two is PF1 is to be checked
#define PIN_PTT			GPIOD, MCU_PIN(0)
#define PIN_KEY_PF1		GPIOA, MCU_PIN(13)
#define PIN_KEY_PF2		GPIOA, MCU_PIN(14)
#define PIN_ENC_A		GPIOC, MCU_PIN(9)	// the channel knob (EXTI 8 and 9)
#define PIN_ENC_B		GPIOC, MCU_PIN(8)

// Power: the hold output (high = stay on) and the volume knob's power switch (low = on). With the knob off the radio
// runs only on USB power
#define PIN_POWER_HOLD		GPIOC, MCU_PIN(3)
#define PIN_POWER_SWITCH	GPIOA, MCU_PIN(0)
#define POWER_SWITCH_ON		false
// The charger's status: low while charging; released (pulled up) once full or with no charger
#define PIN_CHARGER		GPIOC, MCU_PIN(13)

// Analog inputs (ADC1 channels)
#define PIN_RX_AUDIO		GPIOC, MCU_PIN(0)
#define ADC_RX_AUDIO		10u
#define PIN_BATTERY		GPIOC, MCU_PIN(1)
#define ADC_BATTERY		11u
#define BATTERY_NUM		13200u	// mV per 4096 counts (the divider), before the factory calibration's offset
#define BATTERY_DEN		4096u
#define BATTERY_EMPTY_MV	6400u
// The charge estimate's top, 4.1 V a cell (no discharge curve measured yet): the application's and the first stage's
#define BATTERY_FULL_MV		8200u
// PC2: moves with the received signal, not with the volume knob (the knob is analog, after the MCU)
#define PIN_VOLUME		GPIOC, MCU_PIN(2)
#define ADC_VOLUME		12u

// Transmit: the two TX path enables (PC4, PE6) and the PA level on DAC channel 0 (PA4); the receive filter tuning
// voltage on DAC channel 1 (PA5)
#define PIN_TX_EN_C4		GPIOC, MCU_PIN(4)
#define PIN_TX_EN_E6		GPIOE, MCU_PIN(6)
// The microphone's supply in transmit (high = on)
#define PIN_MIC_EN		GPIOD, MCU_PIN(1)
// The beep tone: TIM4 CH4's PWM on PB9, idle as an analog input
#define PIN_TONE		GPIOB, MCU_PIN(9)
#define PIN_PA_DAC		GPIOA, MCU_PIN(4)
// The speaker amplifier's source (PE0, PC12): high, low = the baseband's line out (FM receive audio); low, low = the
// PB9 tone; low, high = the RF chip's audio (transmit only). The amplifier's enable (PA7, high plays)
#define PIN_SPK_SEL_E0		GPIOE, MCU_PIN(0)
#define PIN_SPK_SEL_C12		GPIOC, MCU_PIN(12)
#define PIN_SPK_AMP		GPIOA, MCU_PIN(7)
// The two-wire bus of the broadcast FM receiver (an RDA5807-class chip, 7-bit address 0x10): PB6 is its data line, PB7
// its clock
#define PIN_I2C_SDA		GPIOB, MCU_PIN(6)
#define PIN_I2C_SCL		GPIOB, MCU_PIN(7)
// The Bluetooth module's supply (high = on)
#define PIN_BT_POWER		GPIOA, MCU_PIN(1)

// One RGB LED
#define PIN_LED_RED		GPIOE, MCU_PIN(3)
#define PIN_LED_GREEN		GPIOE, MCU_PIN(5)
#define PIN_LED_BLUE		GPIOE, MCU_PIN(4)

// SPI NAND (Kioxia TC58CVG1S3H, 2 Gbit), bit-banged in mode 0. PA15 is JTDI: free once JTAG is released
#define PIN_NAND_CS		GPIOE, MCU_PIN(2)
#define PIN_NAND_CLK		GPIOB, MCU_PIN(11)
#define PIN_NAND_MOSI		GPIOB, MCU_PIN(10)
#define PIN_NAND_MISO		GPIOA, MCU_PIN(15)
// Its geometry and setup, for the application and the FOTA first stage alike: 2 KB pages with 64 spare bytes (on-die
// ECC on, its default), 64 pages a block, 2048 blocks. Feature 0xB0: ECC on, high speed read off (the internal data
// move needs it off); every block locked (0xA0 = 0x38) except during a program or erase
#define NAND_PAGE_SIZE		2048u
#define NAND_PAGES_PER_BLOCK	64u
#define NAND_SPARE_SIZE		64u
#define NAND_BLOCKS		2048u
#define NAND_CONFIG		0x10u
#define NAND_LOCK_ALL		0x38u

// The WX4818N's 3-wire bus
#define PIN_RF_SCLK		GPIOB, MCU_PIN(3)
#define PIN_RF_SDIO		GPIOB, MCU_PIN(4)
#define PIN_RF_CS		GPIOB, MCU_PIN(5)

// The SCT3288 DMR baseband: SPI2 on PB12-PB15, its enable, reset, two control lines and the data-waiting lines
#define PIN_SCT_NSS		GPIOB, MCU_PIN(12)
#define PIN_SCT_SCK		GPIOB, MCU_PIN(13)
#define PIN_SCT_MISO		GPIOB, MCU_PIN(14)
#define PIN_SCT_MOSI		GPIOB, MCU_PIN(15)
#define PIN_SCT_POWER		GPIOD, MCU_PIN(7)	// high = on
#define PIN_SCT_RESET		GPIOD, MCU_PIN(8)	// low = in reset
#define PIN_SCT_CTL9		GPIOD, MCU_PIN(9)	// low while the chip is off
#define PIN_SCT_CTL10		GPIOD, MCU_PIN(10)	// low while the chip is off
#define PIN_SCT_HOBI		GPIOD, MCU_PIN(11)	// high = data waiting
#define PIN_SCT_READY2		GPIOD, MCU_PIN(6)
#define PIN_TX_ACTIVE		GPIOD, MCU_PIN(5)	// the baseband's TX-active strobe

// Serial ports: GPS (USART2, 9600), Bluetooth (UART4), the hand microphone (USART1)
#define PIN_GPS_TX		GPIOA, MCU_PIN(2)
#define PIN_GPS_RX		GPIOA, MCU_PIN(3)
#define PIN_BT_TX		GPIOC, MCU_PIN(10)
#define PIN_BT_RX		GPIOC, MCU_PIN(11)

#endif

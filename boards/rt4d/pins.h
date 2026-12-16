// SPDX-License-Identifier: MIT
// Draft RT-4D pin map. GPIO index: 0-31 A, 32-63 B, 64-95 C, 96-127 D, 128-159 E, 160-191 F.
// Facts only; derived from the public OpenRTX RT-4D pinmap and binary CLR/TOGR evidence.
#ifndef RT4D_PINS_H
#define RT4D_PINS_H

// LCD
#define PIN_LCD_CLK        35  // PB3
#define PIN_LCD_DAT        37  // PB5
#define PIN_LCD_RST       166  // PF6
#define PIN_LCD_CS         15  // PA15
#define PIN_LCD_CD         36  // PB4
#define PIN_LCD_BACKLIGHT   3  // PA3

// LEDs
#define PIN_LED_RED        13  // PA13
#define PIN_LED_GREEN      14  // PA14

// PTT and keypad
#define PIN_PTT            12  // PA12, shared with USART6 RX
#define PIN_KEY_ROW1      161  // PF1
#define PIN_KEY_ROW2        8  // PA8
#define PIN_KEY_ROW3        9  // PA9
#define PIN_KEY_ROW4       43  // PB11
#define PIN_KEY_COL1        0  // PA0
#define PIN_KEY_COL2        1  // PA1
#define PIN_KEY_COL3      160  // PF0
#define PIN_KEY_COL4       32  // PB0

// External SPI NOR (16 MB)
#define PIN_FLASH_SCK      45  // PB13
#define PIN_FLASH_MISO     46  // PB14
#define PIN_FLASH_MOSI     47  // PB15
#define PIN_FLASH_CS       44  // PB12

// BK1080 broadcast FM (I2C)
#define PIN_BCAST_SCL      77  // PC13
#define PIN_BCAST_SDA      78  // PC14

// BK4819 RF transceiver (bit-banged SPI)
#define PIN_BK4819_CLK     41  // PB9
#define PIN_BK4819_DAT     39  // PB7
#define PIN_BK4819_CS      40  // PB8

// RF/audio control
#define PIN_FM_PWR_EN      79  // PC15
#define PIN_AF_MUTE         2  // PA2
#define PIN_LOW_BATT       34  // PB2, LOWBATT-DET, 300k/47k divider from BATT1
#define PIN_TONE_AUDIO      4  // PA4
#define PIN_TX_DTFM         5  // PA5
#define PIN_DIG_RXD         6  // PA6
#define PIN_DIG_TXD         7  // PA7
#define PIN_DIG_PWR_EN     33  // PB1
#define PIN_DIG_ANA_SW     42  // PB10
#define PIN_DIG_ANA_AF_SW 168  // PF8
#define PIN_UV_APCOUT_SW   10  // PA10
#define PIN_DCS_DET        38  // PB6

// Programming UART
#define PIN_USART6_TX      11  // PA11
#define PIN_USART6_RX      12  // PA12 (shared with PTT)

#define KEY_ROWS 4
#define KEY_COLS 4

// Alternate functions (AT32F423 reference manual, table 5-7, port A)
#define RT4D_AF_USART3_TX 7  // PA7 = USART3_TX (baseband)
#define RT4D_AF_USART3_RX 8  // PA6 = USART3_RX (baseband; PA6 MUX7 is USART3_CTS)
#define RT4D_AF_USART6  8  // PA11 = USART6_TX, PA12 = USART6_RX (host link)

#endif

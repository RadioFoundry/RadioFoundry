// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the keys. A 4 x 4 matrix (rows PB4-7 driven low one at a time, columns PC0-3
// read with pull-ups), one key from PC0 straight to ground (code 18), the side keys on a resistor ladder (ADC channel
// 6, PA6), PTT (PC5 or PA14 low) and the power key (PA0 high). Codes are the mic's own numbering, so a bench report
// can name a key by its code
#include "pins.h"
#include "hw.h"
#include "keys.h"

static const uint8_t matrix[4][4] = {
	{2, 5, 8, 11},
	{3, 6, 9, 1},
	{4, 7, 10, 12},
	{K_MENU, K_UP, K_DOWN, K_EXIT},
};

static void rows(unsigned low_mask)	// rows PB4-7: low where the mask has a 1
{
	mcu_port_put(GPIOB, (uint16_t)((0xFu & ~low_mask) << 4), (uint16_t)((0xFu & low_mask) << 4));
}

static unsigned cols(void)		// PC0-3, 1 = pressed
{
	return ~(unsigned)mcu_port_read(GPIOC) & 0xFu;
}

static uint8_t scan(void)
{
	rows(0x0u);
	delay_us(10);
	if ((cols() & 1u) != 0u) {
		return K_CHUP;	// PC0 low with every row high: the key wired to ground
	}
	rows(0xFu);
	delay_us(10);
	if (cols() == 0u) {
		rows(0x0u);
	} else {
		for (unsigned r = 0; r < 4u; r++) {
			rows(1u << r);
			delay_us(10);
			unsigned c = cols();
			for (unsigned k = 0; k < 4u; k++) {
				if ((c & (1u << k)) != 0u) {
					rows(0x0u);
					return matrix[r][k];
				}
			}
		}
		rows(0x0u);
	}
	uint16_t a = adc_read(ADC_SIDE_KEYS);	// the side-key ladder: nothing pressed reads near full scale
	if (a <= 370u) {
		return K_P2;
	} else if (a <= 1142u) {
		return K_P1;
	} else if (a <= 1973u) {
		return K_CHDN;
	} else if (a <= 2803u) {
		return K_P3;
	}
	return 0;
}

bool key_ptt(void)
{
	return !mcu_pin_read(PIN_PTT) || (keys_late && !mcu_pin_read(PIN_PTT2));
}

bool key_power(void)
{
	return mcu_pin_read(PIN_POWER_KEY);
}

bool keys_late;
static uint8_t last, stable, count;
static uint32_t next_ms;

// Every 10 ms: a key counts once it reads the same three times running. The new key, or 0
uint8_t keys_poll(void)
{
	if ((int32_t)(ms_now - next_ms) < 0) {
		return 0;
	}
	next_ms = ms_now + 10u;
	uint8_t k = scan();
	if (k != last) {
		last = k;
		count = 0;
		return 0;
	}
	if (count < 3u) {
		count++;
		if (count == 3u && k != stable) {
			stable = k;
			return k;
		}
	}
	return 0;
}

uint8_t keys_held(void)
{
	return stable;
}

const char *key_name(uint8_t k)
{
	static const char *const n[] = {
		"", "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "*", "#", "PTT", "MENU", "EXIT",	// code 1 is 0
		"UP", "DOWN", "CH+", "CH-", "P1", "P2", "P3",
	};
	return k < sizeof n / sizeof n[0] ? n[k] : "?";
}

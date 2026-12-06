// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// LCD controller ID reads (drivers/display/lcd_id): the commands in order, the bytes kept with their dummies, the only
// writes in the wake sequence, the silent, uniform and equal checks and the view text
#include <stdio.h>
#include <string.h>
#include "display/lcd_id/lcd_id.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint8_t cmds[32];
static int n_cmds, n_reads;
static uint32_t slept;
static uint8_t next_byte;

static void f_cmd(uint8_t c) { if (n_cmds < 32) cmds[n_cmds++] = c; }
static uint8_t f_read(void) { n_reads++; return next_byte++; }
static void f_delay(uint32_t ms) { slept += ms; }

static const lcd_id_bus_t bus = { .cmd = f_cmd, .read = f_read, .delay_ms = f_delay };

int main(void)
{
	lcd_id_t id, other;
	char text[LCD_ID_TEXT];

	next_byte = 0;
	lcd_id_read(&bus, &id);
	static const uint8_t want_cmds[] = { 0x04, 0x09, 0xDA, 0xDB, 0xDC, 0xD3 };
	CHECK(n_cmds == 6 && memcmp(cmds, want_cmds, 6) == 0);
	CHECK(n_reads == LCD_ID_BYTES);
	CHECK(slept == 0);
	for (int i = 0; i < LCD_ID_BYTES; i++) {
		CHECK(id.raw[i] == i);
	}
	CHECK(lcd_id_fmt(&id, text, sizeof(text)) == LCD_ID_TEXT - 1);
	CHECK(strcmp(text, "04:00010203,09:0405060708,da:090a,db:0b0c,dc:0d0e,d3:0f101112") == 0);
	CHECK(lcd_id_fmt(&id, text, sizeof(text) - 1) == 0 && text[0] == '\0');
	CHECK(!lcd_id_silent(&id));
	char hex[LCD_ID_HEX];
	CHECK(lcd_id_hex(&id, hex, sizeof(hex)) == LCD_ID_HEX - 1);
	CHECK(strcmp(hex, "000102030405060708090a0b0c0d0e0f101112") == 0);
	CHECK(lcd_id_hex(&id, hex, sizeof(hex) - 1) == 0 && hex[0] == '\0');
	uint8_t v = 0x55;
	CHECK(!lcd_id_uniform(&id, &v) && v == 0x55);

	memset(&other, 0xFF, sizeof(other));
	CHECK(lcd_id_silent(&other));
	CHECK(lcd_id_uniform(&other, &v) && v == 0xFF);
	other.raw[0] = 0xBF;
	CHECK(!lcd_id_uniform(&other, &v) && !lcd_id_silent(&other));
	memset(&other, 0xFF, sizeof(other));
	CHECK(!lcd_id_equal(&id, &other));
	other = id;
	CHECK(lcd_id_equal(&id, &other));
	other.raw[LCD_ID_BYTES - 1] ^= 1;
	CHECK(!lcd_id_equal(&id, &other));

	n_cmds = 0;
	n_reads = 0;
	lcd_id_wake(&bus);
	CHECK(n_cmds == 2 && cmds[0] == 0x01 && cmds[1] == 0x11);
	CHECK(n_reads == 0 && slept >= 240);

	if (failures) {
		printf("lcdIdTest: %d failures\n", failures);
		return 1;
	}
	printf("lcdIdTest: ok\n");
	return 0;
}

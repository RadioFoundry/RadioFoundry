// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Identification reads of 8080-bus TFT controllers (lcd_id.h)
#include "lcd_id.h"

static const struct {
	uint8_t cmd;
	uint8_t bytes;	// the dummy and the answer
} regs[LCD_ID_REGS] = {
	{ 0x04, 4 },	// RDDID: manufacturer, version, driver ID
	{ 0x09, 5 },	// RDDST: four status bytes
	{ 0xDA, 2 },	// RDID1
	{ 0xDB, 2 },	// RDID2
	{ 0xDC, 2 },	// RDID3
	{ 0xD3, 4 },	// ILI-style ID4: version and the part number (93 41 on an ILI9341)
};

_Static_assert(4 + 5 + 2 + 2 + 2 + 4 == LCD_ID_BYTES, "LCD_ID_BYTES is the sum of regs[].bytes");

void lcd_id_read(const lcd_id_bus_t *bus, lcd_id_t *id)
{
	uint32_t k = 0;
	for (uint32_t r = 0; r < LCD_ID_REGS; r++) {
		bus->cmd(regs[r].cmd);
		for (uint32_t i = 0; i < regs[r].bytes; i++) {
			id->raw[k++] = bus->read();
		}
	}
}

void lcd_id_wake(const lcd_id_bus_t *bus)
{
	bus->cmd(0x01);
	bus->delay_ms(120);
	bus->cmd(0x11);
	bus->delay_ms(120);
}

bool lcd_id_silent(const lcd_id_t *id)
{
	for (uint32_t i = 0; i < LCD_ID_BYTES; i++) {
		if (id->raw[i] != 0xFF) {
			return false;
		}
	}
	return true;
}

bool lcd_id_equal(const lcd_id_t *a, const lcd_id_t *b)
{
	for (uint32_t i = 0; i < LCD_ID_BYTES; i++) {
		if (a->raw[i] != b->raw[i]) {
			return false;
		}
	}
	return true;
}

bool lcd_id_uniform(const lcd_id_t *id, uint8_t *v)
{
	for (uint32_t i = 1; i < LCD_ID_BYTES; i++) {
		if (id->raw[i] != id->raw[0]) {
			return false;
		}
	}
	*v = id->raw[0];
	return true;
}

static char *hex2(char *p, uint8_t v)
{
	static const char digits[] = "0123456789abcdef";
	*p++ = digits[v >> 4];
	*p++ = digits[v & 0xFu];
	return p;
}

size_t lcd_id_fmt(const lcd_id_t *id, char *buf, size_t cap)
{
	if (cap < LCD_ID_TEXT) {
		if (cap > 0) {
			buf[0] = '\0';
		}
		return 0;
	}
	char *p = buf;
	uint32_t k = 0;
	for (uint32_t r = 0; r < LCD_ID_REGS; r++) {
		if (r > 0) {
			*p++ = ',';
		}
		p = hex2(p, regs[r].cmd);
		*p++ = ':';
		for (uint32_t i = 0; i < regs[r].bytes; i++) {
			p = hex2(p, id->raw[k++]);
		}
	}
	*p = '\0';
	return (size_t)(p - buf);
}

size_t lcd_id_hex(const lcd_id_t *id, char *buf, size_t cap)
{
	if (cap < LCD_ID_HEX) {
		if (cap > 0) {
			buf[0] = '\0';
		}
		return 0;
	}
	char *p = buf;
	for (uint32_t i = 0; i < LCD_ID_BYTES; i++) {
		p = hex2(p, id->raw[i]);
	}
	*p = '\0';
	return (size_t)(p - buf);
}

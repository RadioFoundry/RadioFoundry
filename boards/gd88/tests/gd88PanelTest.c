// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD-88's panel choice (boards/gd88/panel_gd88.h), on the readings of the radios seen so far and the order between them
#include <stdio.h>
#include <string.h>
#include "panel_gd88.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static bool is(gd88_panel_t t, uint8_t variant, const char *source)
{
	bool id = strcmp(source, "read") == 0 || strcmp(source, "dcs") == 0;
	const char *support = id ? "id" : strcmp(source, "dflt") == 0 ? "default" : "factory";
	return t.variant == variant && strcmp(t.source, source) == 0 && strcmp(t.support, support) == 0;
}

int main(void)
{
	static const uint8_t full[3] = { 0x63, 0xE3, 0x00 }, small[3] = { 0x41, 0x00, 0x00 }, none[3] = { 0, 0, 0 };

	// The full panel: without a record, and with a type 0 record that belongs to the small one
	CHECK(is(gd88_panel_pick(0x1393, full, false, -1), ILI9341_VARIANT_3, "dcs"));
	CHECK(is(gd88_panel_pick(0x1393, full, false, 0), ILI9341_VARIANT_3, "dcs"));
	CHECK(is(gd88_panel_pick(0x1193, full, true, 0), ILI9341_VARIANT_3, "dcs"));
	// The small panel: by the build date without a record, by its record without the date
	CHECK(is(gd88_panel_pick(0x1393, small, true, -1), ILI9341_VARIANT_0, "boot"));
	CHECK(is(gd88_panel_pick(0x1393, small, false, 0), ILI9341_VARIANT_0, "rec"));
	// No ID read, or an unknown one: as without the ID
	CHECK(is(gd88_panel_pick(0x1393, NULL, false, 0), ILI9341_VARIANT_0, "rec"));
	CHECK(is(gd88_panel_pick(0, none, true, 2), ILI9341_VARIANT_0, "boot"));
	CHECK(is(gd88_panel_pick(0, none, false, '2'), ILI9341_VARIANT_2, "rec"));
	CHECK(is(gd88_panel_pick(0, none, false, 4), ILI9341_VARIANT_3, "dflt"));
	CHECK(is(gd88_panel_pick(0, none, false, 0xFF), ILI9341_VARIANT_3, "dflt"));
	CHECK(is(gd88_panel_pick(0, none, false, -1), ILI9341_VARIANT_3, "dflt"));
	// The register-style panel's ID comes first
	CHECK(is(gd88_panel_pick(ILI9341_ID_REG, full, true, 0), ILI9341_VARIANT_REG, "read"));
	if (failures) {
		printf("gd88PanelTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("gd88PanelTest: all passed\n");
	return 0;
}

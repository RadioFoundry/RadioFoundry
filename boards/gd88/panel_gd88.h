// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Which init set the fitted GD-88 panel takes, from what the start-up reads: no hardware access, so the host test runs it
#ifndef PANEL_GD88_H
#define PANEL_GD88_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "display/ili9341/ili9341.h"

// The full 320x240 panel's answer to read display ID (0x04), seen on two radios. A small 220x176 panel answered 41 00 00
#define GD88_ID_FULL		0x63E300u

typedef struct {
	uint8_t variant;	// ILI9341_VARIANT_*
	const char *source;	// what chose it, on the debug page (gd88.h)
	const char *support;	// the same in the support info's words (hal_display.h)
} gd88_panel_t;

// reg_id: the 0xD3 ID. dcs: the three 0x04 bytes, NULL when they weren't read. small_date: the build date is the
// small panel's. record: the panel record's type byte, -1 without a record.
// The full panel's ID comes before the date and the record, since a radio with this panel had a type 0 record. The 0xD3
// ID can't do this: it reads 0x1393 on both sizes
static inline gd88_panel_t gd88_panel_pick(uint16_t reg_id, const uint8_t *dcs, bool small_date, int record)
{
	if (reg_id == ILI9341_ID_REG) {
		return (gd88_panel_t){ ILI9341_VARIANT_REG, "read", "id" };
	}
	if (dcs != NULL && (((uint32_t)dcs[0] << 16) | ((uint32_t)dcs[1] << 8) | dcs[2]) == GD88_ID_FULL) {
		return (gd88_panel_t){ ILI9341_VARIANT_3, "dcs", "id" };
	}
	if (small_date) {
		return (gd88_panel_t){ ILI9341_VARIANT_0, "boot", "factory" };
	}
	if (record >= '0' && record <= '9') {
		record -= '0';
	}
	if (record < 0 || record >= ILI9341_VARIANTS) {
		return (gd88_panel_t){ ILI9341_VARIANT_3, "dflt", "default" };
	}
	return (gd88_panel_t){ (uint8_t)record, "rec", "factory" };
}

#endif

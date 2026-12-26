// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Bounding boxes for zone scanning (docs/spec/location-scan.md). Coordinates are degrees times 10^7.
#ifndef RFOUNDRY_SCAN_LOCATION_H
#define RFOUNDRY_SCAN_LOCATION_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "config.h"
#if CONFIG_SCAN_LOCATION
#include "codeplug/codeplug.h"

#define SCAN_LOCATION_RECORD 18u
#define SCAN_LOCATION_MARGIN 200000 // 0.02 degrees beyond each edge before leaving

typedef struct {
	bool selected[CODEPLUG_ZONES_MAX]; // indexed by the physical slot, not the displayed zone index
	bool fixed, active, waiting;
	uint16_t origin_zone;
	uint32_t checked_ms, codeplug_serial;
	uint8_t skip[(CODEPLUG_CHANNELS_MAX + 7) / 8];
} scan_location_t;

static inline int32_t scan_location_coord(const uint8_t *b)
{
	return (int32_t)((uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24);
}

static inline bool scan_location_contains(const uint8_t *r, int n, int32_t lat, int32_t lon, bool was)
{
	if (n != SCAN_LOCATION_RECORD || r[0] != 1 || lat < -900000000 || lat > 900000000 ||
	    lon < -1800000000 || lon > 1800000000)
		return false;
	if (r[1] == 1)
		return true;
	if (r[1] != 2)
		return false;
	int32_t south = scan_location_coord(r + 2), west = scan_location_coord(r + 6);
	int32_t north = scan_location_coord(r + 10), east = scan_location_coord(r + 14);
	if (south < -900000000 || north > 900000000 || south > north ||
	    west < -1800000000 || west > 1800000000 || east < -1800000000 || east > 1800000000)
		return false;
	int64_t margin = was ? SCAN_LOCATION_MARGIN : 0;
	if ((int64_t)lat < south - margin || (int64_t)lat > north + margin)
		return false;
	// An east edge west of the west edge crosses the date line. Use 64 bits for the full circle.
	int64_t width = (int64_t)east - west, offset = (int64_t)lon - west + margin;
	if (width < 0) width += 3600000000LL;
	if (offset < 0) offset += 3600000000LL;
	if (offset >= 3600000000LL) offset -= 3600000000LL;
	return offset <= width + 2 * margin;
}
#endif
#endif

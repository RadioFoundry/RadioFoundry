// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Digital APRS (docs/spec/aprs.md 8): our position over DMR to a location service, as a Motorola LRRP triggered
// report (UDP 4001, core/dmr/dmrLrrp.c), an ETSI UDT short NMEA location, or a Hytera Location Protocol triggered
// report (core/dmr/dmrData.c), through the DMR data service. Radio task only (the data service's own context).
#ifndef RFOUNDRY_APRS_DMR_H
#define RFOUNDRY_APRS_DMR_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
	APRS_DMR_LRRP = 0,	// Motorola LRRP triggered report (UDP 4001)
	APRS_DMR_UDT = 1,	// ETSI UDT short NMEA location
	APRS_DMR_HYTERA = 2,	// Hytera LP
	APRS_DMR_PROTO_COUNT,
} aprs_dmr_proto_t;

typedef struct {
	int32_t lat, lon;	// 1e-7 degree
	uint16_t speed_kn;	// 0xFFFF unknown
	uint16_t course;	// 0..359, 0xFFFF unknown
	uint32_t utc_hms;	// hhmmss, 0xFFFFFFFF unknown
	uint32_t date;		// ddmmyy, 0 unknown
} aprs_dmr_pos_t;

// Queue the report to dst (a private call) from own_id using proto (aprs_dmr_proto_t). False when the data service
// can't take it now (busy, not on a DMR channel). Built with CONFIG_APRS and CONFIG_DMR
bool aprs_dmr_send(uint8_t proto, uint32_t dst, uint32_t own_id, const aprs_dmr_pos_t *pos);

#endif

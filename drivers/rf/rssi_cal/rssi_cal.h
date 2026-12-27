// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A board's RSSI correction by frequency: what its RF chip's formula reads off from the signal at the antenna, by an
// amount that changes with frequency behind the radio's front end. Measured per radio model on the SDR bench.
#ifndef RSSI_CAL_H
#define RSSI_CAL_H
#include <stdint.h>

// Points by frequency, sorted, one band after the other
typedef struct {
	uint16_t mhz;
	int8_t db;	// added to the chip driver's dBm
} rssi_cal_t;

// The correction at hz: linear between the points of its band (a gap over 100 MHz between two points splits the
// bands), the nearest point's value outside them; 0 with no table
int8_t rssi_cal_db(const rssi_cal_t *t, uint8_t n, uint32_t hz);
#endif

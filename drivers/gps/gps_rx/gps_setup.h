// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Configuration sentences for a GPS module, sent once it has said what it is: the board lists the modules it may carry,
// each with a pattern for a sentence that module sends and the sentences that set it up (rate, output set, satellite
// systems). The driver passes every received sentence to gps_setup_find until one matches, sends that entry once and
// starts over when it powers the module off, since a module forgets an unsaved set-up with its supply. The sentences are
// stored as bodies, without "$" and "*hh", and framed when sent: shorter than the full sentences and no checksum to get
// wrong. Generic and pure: no UART, no RTOS; the board's list says which module protocol it speaks.
#ifndef GPS_SETUP_H
#define GPS_SETUP_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_gps.h"

typedef struct {
	const char *match;	// a prefix of a sentence this module sends; '?' matches any character ("$??TXT")
	const char *send;	// sentence bodies, each ended by '\n' ("PCAS02,1000\n...")
} gps_setup_t;

// The first of n entries whose match begins the sentence s (n characters), or NULL
const gps_setup_t *gps_setup_find(const gps_setup_t *list, uint8_t n, const char *s, uint32_t len);
// Each body of send as "$" body "*hh\r\n", one character at a time to put
void gps_setup_send(const char *send, void (*put)(uint8_t c));

// Settings > Location > Satellites (hal_gps_t.systems) on a module whose line rests until it is needed: what to do about
// the choice want (GPS_SYSTEMS_*) on a received sentence. list[want - 1] has the sentence to answer and the bodies to send.
// The first match drives the line, the next one sends: the module's input has to rest high for a while first. Each choice
// goes out once per power-on (zero the state when the module is powered off), GPS_SYSTEMS_DEFAULT never
typedef struct {
	bool line;		// our transmit line is driven
	uint8_t sent;		// the choice the module has
} gps_systems_t;
typedef enum { GPS_SYSTEMS_IDLE, GPS_SYSTEMS_LINE, GPS_SYSTEMS_SEND } gps_systems_do_t;
gps_systems_do_t gps_systems_step(gps_systems_t *g, const gps_setup_t *list, uint8_t want, const char *s, uint32_t len);

#endif

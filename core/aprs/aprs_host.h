// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS on the host port (docs/spec/aprs.md 9): a KISS TNC (port 0 data frames both ways; SetHardware 'G' carries
// APRS-IS lines to and from the host helper tools/aprs_gate.py, 'N' NMEA sentences from the host) and plain NMEA
// lines ('$...') for the position. Registered with the host link as its TNC protocol (hostlink_set_tnc), so it works
// on the USB serial port and, in the network personality, on the UDP serial port. Only while the KISS setting is on.
#ifndef RFOUNDRY_APRS_HOST_H
#define RFOUNDRY_APRS_HOST_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// From hostlink_start
void aprs_host_start(void);

// The protocol's parts (exposed for the host tests)
bool aprs_host_claims(uint8_t b);
void aprs_host_feed(const uint8_t *buf, size_t len, uint32_t now_ms);
bool aprs_host_in_frame(void);
// One decoded KISS frame (type byte first) from any transport: the serial / UDP port, or KISS over TCP (core/net)
void aprs_host_kiss_frame(const uint8_t *f, size_t n, uint32_t now_ms);

// KISS byte streams share one decoder (host task only). The source in the middle of a frame owns it; another
// source's bytes are dropped meanwhile, and a source that takes it over starts at its next FEND, so no frame is
// passed on in part. An owner silent for APRS_KISS_STALE_MS loses it
typedef enum { APRS_KISS_SERIAL, APRS_KISS_TCP } aprs_kiss_src_t;
#define APRS_KISS_STALE_MS	1000u
// Returns the frames passed on
size_t aprs_host_kiss_bytes(aprs_kiss_src_t src, const uint8_t *buf, size_t len, uint32_t now_ms);
// src's stream ended (a TCP client gone): a frame it left half done is dropped
void aprs_host_kiss_end(aprs_kiss_src_t src);
// Bytes dropped because the other source had the decoder
uint32_t aprs_host_kiss_contended(void);

#endif

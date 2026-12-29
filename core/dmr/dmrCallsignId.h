// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The callsign ID: the operator's callsign in one CSBK, for the transmissions that carry only a radio ID (data, Tier
// III signaling). docs/spec/dmr-callsign-id.md has the layout, which is published so that anyone can read it. The
// layout, the receivers' check and the schedule; the data service and the Tier III engine send it
#ifndef RFOUNDRY_DMR_CALLSIGN_ID_H
#define RFOUNDRY_DMR_CALLSIGN_ID_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define DMR_CSID_FID		0xCAu	// in the range TS 102 361-1 9.3.5 reserves: no manufacturer has it, nor do we
#define DMR_CSID_OPCODE		0x0Au	// one that neither TS 102 361-2 nor -4 defines, for a receiver that ignores the FID
#define DMR_CSID_CALLSIGN	0x01u	// octet 2, the content: a callsign, ASCII, zero filled
#define DMR_CSID_LEN		7	// its characters, octets 3-9
#define DMR_CSID_PERIOD_MS	600000u

// A CSBK (octets 0-9) in this format, whatever its content
static inline bool dmrCsidIs(const uint8_t *csbk)
{
	return csbk[0] == (0x80u | DMR_CSID_OPCODE) && csbk[1] == DMR_CSID_FID;
}

// The CSBK for a callsign that radio_cwid_callsign gave: upper-case letters and digits. False for one that is too
// long, empty, or a placeholder no one is licensed for
static inline bool dmrCsidBuild(const char *callsign, uint8_t csbk[10])
{
	size_t n = strlen(callsign);
	if (n == 0 || n > DMR_CSID_LEN || strcmp(callsign, "N0CALL") == 0 || strcmp(callsign, "NOCALL") == 0) {
		return false;
	}
	memset(csbk, 0, 10);
	csbk[0] = 0x80u | DMR_CSID_OPCODE;
	csbk[1] = DMR_CSID_FID;
	csbk[2] = DMR_CSID_CALLSIGN;
	memcpy(&csbk[3], callsign, n);
	return true;
}

// The callsign in a CSBK whose CRC is good; false when it holds none
static inline bool dmrCsidParse(const uint8_t *csbk, char callsign[DMR_CSID_LEN + 1])
{
	if (!dmrCsidIs(csbk) || csbk[2] != DMR_CSID_CALLSIGN || csbk[3] == 0) {
		return false;
	}
	for (int i = 0; i < DMR_CSID_LEN; i++) {
		uint8_t c = csbk[3 + i];
		if (c != 0 && !(c >= '0' && c <= '9') && !(c >= 'A' && c <= 'Z')) {
			return false;
		}
		callsign[i] = (char)c;
	}
	callsign[DMR_CSID_LEN] = '\0';
	return true;
}

// When an ID is owed: after a transmission, when none has gone out in the last DMR_CSID_PERIOD_MS on the channel. An
// idle radio owes nothing
typedef struct {
	bool ever;
	bool owed;
	uint32_t where;		// the channel the last ID went out on, as the owner numbers them
	uint32_t last_ms;
} dmrCsid_t;

static inline void dmrCsidTx(dmrCsid_t *s, uint32_t where, uint32_t now_ms)
{
	if (!s->ever || s->where != where || now_ms - s->last_ms >= DMR_CSID_PERIOD_MS) {
		s->owed = true;
	}
}

static inline void dmrCsidSent(dmrCsid_t *s, uint32_t where, uint32_t now_ms)
{
	s->ever = true;
	s->owed = false;
	s->where = where;
	s->last_ms = now_ms;
}

#endif

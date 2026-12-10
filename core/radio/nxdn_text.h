// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef RADIO_NXDN_TEXT_H
#define RADIO_NXDN_TEXT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define RADIO_NXDN_TEXT_MAX 100
#define RADIO_NXDN_TEXT_HEAD_DELAY 10u

typedef enum {
	RADIO_NXDN_TEXT_IDLE,
	RADIO_NXDN_TEXT_SENDING,
	RADIO_NXDN_TEXT_SENT,
	RADIO_NXDN_TEXT_FAILED,
	RADIO_NXDN_TEXT_QUEUED,
} radio_nxdn_text_status_t;
static const uint8_t nxdn_text_prefix[] = { 0x83, 0x00 };

static inline bool nxdn_text_valid(const uint8_t *text, uint16_t length)
{
	if (!text || !length || length > RADIO_NXDN_TEXT_MAX)
		return false;
	for (uint16_t i = 0; i < length; i++)
		if (text[i] < 0x20 || text[i] > 0x7E)
			return false;
	return true;
}

static inline bool nxdn_text_payload_valid(const uint8_t *bytes, uint16_t length)
{
	return bytes && length > sizeof nxdn_text_prefix &&
	       memcmp(bytes, nxdn_text_prefix, sizeof nxdn_text_prefix) == 0 &&
	       nxdn_text_valid(bytes + sizeof nxdn_text_prefix, length - sizeof nxdn_text_prefix);
}

#endif

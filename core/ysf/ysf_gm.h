// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// YSF Group Monitor (0x47) beacons, text messages and acknowledgments on DT 1 (docs/spec/ysf-app.md 4).
// Pure byte codec: no RTOS or board calls.
#ifndef RFOUNDRY_YSF_GM_H
#define RFOUNDRY_YSF_GM_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"

#if CONFIG_YSF_GM
#define YSF_DATA_MAX		140	// holds a 132-byte GM text message, a 28-byte ACK, or a 40-byte room command
#else
#define YSF_DATA_MAX		40	// holds a room command (YSF_WX_CMD_MAX)
#endif
#define YSF_GM_TEXT_LEN		80	// fixed ASCII text field in a 0x65 message
#define YSF_GM_MSG_ID_LEN	6	// five decimal counter digits + '0' (e.g. "000010")
#define YSF_GM_MODEL_DEFAULT	0x36	// measured GM transceiver model byte

enum {
	YSF_GM_NONE = 0,
	YSF_GM_BEACON,		// type 0x61..0x64
	YSF_GM_SMS,		// type 0x65 (132 bytes)
	YSF_GM_ACK,		// type 0x30 (28 bytes)
};

typedef struct {
	uint8_t kind;				// YSF_GM_*
	uint8_t seq;				// sender's message sequence byte
	uint8_t type;				// raw type byte (0x61..0x65, 0x30)
	uint8_t model;				// sender's model byte
	bool broadcast;				// SMS addressed to all ("**********")
	char msg_id[YSF_GM_MSG_ID_LEN + 1];	// 6-char message identifier echoed in ACK
	char dst_rid[6];			// 5-char target radio ID (case preserved), "" when blank/broadcast
	char dst_call[11];			// trimmed target callsign, "" when broadcast
	char text[YSF_GM_TEXT_LEN + 1];		// trimmed ASCII message body
} ysf_gm_t;

// Build an 8-byte GM presence beacon without position (type 0x63)
uint8_t ysf_gm_beacon(uint8_t seq, uint8_t out[YSF_DATA_MAX]);

// Build a 132-byte GM text message (type 0x65). Empty or '*' dst_call sends to all ("     " + "**********")
uint8_t ysf_gm_sms(uint8_t seq, uint32_t msg_num, const char *dst_rid, const char *dst_call, const char *text,
		   uint8_t out[YSF_DATA_MAX]);

// Build a 28-byte GM text message acknowledgment (type 0x30) echoing msg_id, sender RID and sender callsign
uint8_t ysf_gm_ack(uint8_t seq, const char *msg_id, const char *dst_rid, const char *dst_call,
		   uint8_t out[YSF_DATA_MAX]);

// Parse a validated DT 1 byte stream where end_plus1 is the index of 0x03 + 1 (ysf_wx_rx_t.end)
bool ysf_gm_parse(const uint8_t *raw, uint16_t end_plus1, ysf_gm_t *out);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// YSF Group Monitor (0x47) beacons, text messages and acknowledgments (ysf_gm.h, docs/spec/ysf-app.md 4).
#include "ysf/ysf_gm.h"
#if CONFIG_YSF_GM

#include <string.h>

#define GM_KIND		0x47u
#define GM_SEP		0x5Fu
#define GM_END		0x03u
#define GM_DEFAULT_TS	"000101000000"

static uint8_t sum8(const uint8_t *d, uint16_t n)
{
	uint8_t s = 0;

	while (n--)
		s = (uint8_t)(s + *d++);
	return s;
}

static void put_padded_upper(uint8_t *out, uint8_t len, const char *s)
{
	uint8_t i = 0;

	if (s != NULL) {
		for (; i < len && s[i] != '\0'; i++) {
			uint8_t c = (uint8_t)s[i];

			if (c >= 'a' && c <= 'z')
				c = (uint8_t)(c - 'a' + 'A');
			else if (c < 0x20u || c >= 0x7Fu)
				c = ' ';
			out[i] = c;
		}
	}
	for (; i < len; i++)
		out[i] = ' ';
}

static void put_padded_exact(uint8_t *out, uint8_t len, const char *s)
{
	uint8_t i = 0;

	if (s != NULL) {
		for (; i < len && s[i] != '\0'; i++) {
			uint8_t c = (uint8_t)s[i];

			out[i] = (c >= 0x20u && c < 0x7Fu) ? c : '?';
		}
	}
	for (; i < len; i++)
		out[i] = ' ';
}

static void get_trimmed(const uint8_t *src, uint8_t len, char *out)
{
	int16_t k = (int16_t)len;

	for (uint8_t i = 0; i < len; i++)
		out[i] = (src[i] >= 0x20u && src[i] < 0x7Fu) ? (char)src[i] : ' ';
	while (k > 0 && out[k - 1] == ' ')
		k--;
	out[k] = '\0';
}

static bool rid_valid(const uint8_t src[5])
{
	for (uint8_t i = 0; i < 5; i++) {
		uint8_t c = src[i];
		bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');

		if (!ok)
			return false;
	}
	return true;
}

uint8_t ysf_gm_beacon(uint8_t seq, uint8_t out[YSF_DATA_MAX])
{
	uint8_t n = 0;

	out[n++] = seq;
	out[n++] = GM_KIND;
	out[n++] = 0x63u;
	out[n++] = GM_SEP;
	out[n++] = YSF_GM_MODEL_DEFAULT;
	out[n++] = '0';
	out[n++] = GM_END;
	out[n] = sum8(out, n);
	return (uint8_t)(n + 1u);
}

uint8_t ysf_gm_sms(uint8_t seq, uint32_t msg_num, const char *dst_rid, const char *dst_call, const char *text,
		   uint8_t out[YSF_DATA_MAX])
{
	uint8_t n = 0;
	uint32_t id = (msg_num == 0 ? 1u : msg_num) % 100000u;
	bool bcast = dst_call == NULL || dst_call[0] == '\0' || dst_call[0] == '*';

	if (!bcast && id == 0)
		id = 1u;
	out[n++] = seq;
	out[n++] = GM_KIND;
	out[n++] = 0x65u;
	out[n++] = GM_SEP;
	out[n++] = YSF_GM_MODEL_DEFAULT;
	for (int i = 4; i >= 0; i--) {
		out[n + (uint8_t)i] = (uint8_t)('0' + (id % 10u));
		id /= 10u;
	}
	n += 5;
	out[n++] = '0';
	memcpy(out + n, GM_DEFAULT_TS, 12);
	n += 12;
	memcpy(out + n, GM_DEFAULT_TS, 12);
	n += 12;
	if (bcast) {
		memset(out + n, ' ', 5);
		n += 5;
		memset(out + n, '*', 10);
		n += 10;
	} else {
		put_padded_exact(out + n, 5, dst_rid);
		n += 5;
		put_padded_upper(out + n, 10, dst_call);
		n += 10;
	}
	put_padded_exact(out + n, YSF_GM_TEXT_LEN, text);
	n += YSF_GM_TEXT_LEN;
	out[n++] = GM_END;
	out[n] = sum8(out, n);
	return (uint8_t)(n + 1u);
}

uint8_t ysf_gm_ack(uint8_t seq, const char *msg_id, const char *dst_rid, const char *dst_call,
		   uint8_t out[YSF_DATA_MAX])
{
	uint8_t n = 0;

	out[n++] = seq;
	out[n++] = GM_KIND;
	out[n++] = 0x30u;
	out[n++] = GM_SEP;
	out[n++] = YSF_GM_MODEL_DEFAULT;
	if (msg_id != NULL && msg_id[0] != '\0')
		put_padded_exact(out + n, YSF_GM_MSG_ID_LEN, msg_id);
	else
		memcpy(out + n, "000010", YSF_GM_MSG_ID_LEN);
	n += YSF_GM_MSG_ID_LEN;
	put_padded_exact(out + n, 5, dst_rid);
	n += 5;
	put_padded_upper(out + n, 10, dst_call);
	n += 10;
	out[n++] = GM_END;
	out[n] = sum8(out, n);
	return (uint8_t)(n + 1u);
}

bool ysf_gm_parse(const uint8_t *raw, uint16_t end_plus1, ysf_gm_t *out)
{
	uint16_t end;

	if (raw == NULL || out == NULL || end_plus1 < 6u)
		return false;
	end = (uint16_t)(end_plus1 - 1u);	// index of 0x03
	if (raw[1] != GM_KIND || raw[3] != GM_SEP)
		return false;
	memset(out, 0, sizeof *out);
	out->seq = raw[0];
	out->type = raw[2];
	out->model = raw[4];
	switch (raw[2]) {
	case 0x61u:
	case 0x62u:
	case 0x63u:
	case 0x64u:
		out->kind = YSF_GM_BEACON;
		return true;
	case 0x30u:
		if (end < 26u)
			return false;
		out->kind = YSF_GM_ACK;
		get_trimmed(raw + 5, YSF_GM_MSG_ID_LEN, out->msg_id);
		if (rid_valid(raw + 11)) {
			memcpy(out->dst_rid, raw + 11, 5);
			out->dst_rid[5] = '\0';
		}
		get_trimmed(raw + 16, 10, out->dst_call);
		return true;
	case 0x65u:
		if (end < 130u)
			return false;
		out->kind = YSF_GM_SMS;
		get_trimmed(raw + 5, YSF_GM_MSG_ID_LEN, out->msg_id);
		out->broadcast = memcmp(raw + 40, "*****", 5) == 0;
		if (!out->broadcast) {
			if (rid_valid(raw + 35)) {
				memcpy(out->dst_rid, raw + 35, 5);
				out->dst_rid[5] = '\0';
			}
			get_trimmed(raw + 40, 10, out->dst_call);
		}
		get_trimmed(raw + 50, YSF_GM_TEXT_LEN, out->text);
		return true;
	default:
		return false;
	}
}
#endif	// CONFIG_YSF_GM

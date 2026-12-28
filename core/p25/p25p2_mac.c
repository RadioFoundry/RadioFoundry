// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 Phase 2 MAC PDUs (BBAC 8, p25p2.h, docs/spec/p25-phase2.md): the CRC, the fixed PDUs and the messages of the
// others.
#include "../config.h"
#if CONFIG_P25_PHASE2	// the whole file
#include "p25p2.h"

#include <string.h>

#include "../air/air_syms.h"

#define CRC12_POLY	0x897u	// x^12 + x^11 + x^7 + x^4 + x^2 + x + 1, the x^12 term left out

// Bits ahead of the CRC: 18 octets in the S-OEMI's PDU, 21 in the I-OEMI's
static uint16_t info_bits(bool facch)
{
	return facch ? P25P2_S_OEMI_BITS - 12 : P25P2_I_OEMI_BITS - 12;
}

uint16_t p25p2_crc12(const uint8_t *p, uint16_t bits)
{
	uint16_t r = 0;

	for (uint16_t i = 0; i < bits; i++) {
		uint16_t fb = (uint16_t)(((r >> 11) ^ air_bit_get(p, i)) & 1);

		r = (uint16_t)((r << 1) & 0xFFF);
		if (fb)
			r ^= CRC12_POLY;
	}
	return r ^ 0xFFF;
}

bool p25p2_pdu_crc_ok(const uint8_t *pdu, bool facch)
{
	uint16_t n = info_bits(facch), got = 0;

	for (uint16_t i = 0; i < 12; i++)
		got = (uint16_t)(got << 1 | air_bit_get(pdu, (uint16_t)(n + i)));
	return got == p25p2_crc12(pdu, n);
}

void p25p2_pdu_crc_set(uint8_t *pdu, bool facch)
{
	uint16_t n = info_bits(facch), crc = p25p2_crc12(pdu, n);

	for (uint16_t i = 0; i < 12; i++)
		air_bit_put(pdu, (uint16_t)(n + i), (uint8_t)((crc >> (11 - i)) & 1));
}

// Table 8-2 (and its BBAC-1 additions) for the messages an outbound PDU can carry, as B1 B2 MCO and the length in
// octets. Where an inbound request and an outbound grant share a code (UU voice), the outbound one
static const uint8_t msg_tab[][2] = {
	{ 0x01, 7 }, { 0x21, 14 }, { 0x02, 8 }, { 0x22, 15 }, { 0x03, 7 }, { 0x05, 16 }, { 0x25, 15 }, { 0x30, 5 },
	{ 0x31, 7 },
	{ 0x40, 9 }, { 0x41, 7 }, { 0x42, 9 }, { 0x44, 9 }, { 0x45, 8 }, { 0x46, 9 }, { 0x4A, 9 }, { 0x4C, 10 },
	{ 0x54, 9 }, { 0x55, 7 }, { 0x58, 10 }, { 0x5A, 7 }, { 0x5C, 10 }, { 0x5D, 8 }, { 0x5E, 14 }, { 0x5F, 7 },
	{ 0x60, 9 }, { 0x61, 9 }, { 0x64, 9 }, { 0x67, 9 }, { 0x6A, 7 }, { 0x6D, 7 }, { 0x73, 9 }, { 0x74, 9 },
	{ 0x75, 9 }, { 0x78, 9 }, { 0x79, 9 }, { 0x7A, 9 }, { 0x7B, 11 }, { 0x7C, 9 }, { 0x7D, 9 },
	{ 0xC0, 11 }, { 0xC3, 8 }, { 0xC4, 15 }, { 0xC5, 12 }, { 0xC6, 15 }, { 0xCC, 14 }, { 0xD6, 9 }, { 0xD8, 14 },
	{ 0xDA, 11 }, { 0xDC, 14 }, { 0xDF, 11 }, { 0xE4, 14 }, { 0xE9, 8 }, { 0xEA, 11 }, { 0xFA, 11 }, { 0xFB, 13 },
	{ 0xFC, 11 },
};

uint8_t p25p2_msg_len(const uint8_t *m, uint8_t avail)
{
	uint8_t op = m[0], len = 0;

	if (!avail)
		return 0;
	if (op == P25P2_MSG_NULL)
		return avail;
	// AABH 6.2.1 has no length octet. The extended form (6.2.2) has one.
	if (avail >= 2 && op == 0x80 && m[1] == 0x90)
		len = 8;
	else if (avail >= 2 && op == 0x83 && m[1] == 0x90)
		len = 7;	// 6.2.3 advertises another call, not this slot's user
	else if (avail >= 2 && op == 0xA0 && m[1] == 0x90)
		len = avail >= 3 && (m[2] & 0x3F) == 16 ? 16 : 0;
	else if ((op >> 6) == 2)		// manufacturer's: its length in the third octet (BBAC-1 8.3.1.37)
		len = avail >= 3 && (m[2] & 0x3F) >= 3 ? (uint8_t)(m[2] & 0x3F) : 0;
	else if (op == 0x12)		// individual paging: 1 to 4 units (tables 8-4, 8-5)
		len = avail >= 2 ? (uint8_t)(5 + 3 * (m[1] & 3)) : 0;
	else if (op == 0x11)
		len = avail >= 2 ? (uint8_t)(4 + 2 * (m[1] & 3)) : 0;
	else
		for (uint8_t i = 0; i < sizeof msg_tab / sizeof msg_tab[0]; i++)
			if (msg_tab[i][0] == op) {
				len = msg_tab[i][1];
				break;
			}
	return len && len <= avail ? len : 0;
}

static uint32_t get24(const uint8_t *p)
{
	return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] << 8 | p[1]);
}

static void msg_parse(const uint8_t *m, p25p2_pdu_info_t *in)
{
	switch (m[0]) {
	case 0x80:
	case 0xA0:
		if (m[1] != 0x90)
			break;
		// Skip the extended length byte. Only the protection bit is a service option.
		if (m[0] == 0xA0)
			m++;
		in->svc = m[2] & 0x40;
		in->dst = get16(m + 3);
		in->src = get24(m + 5);
		in->group = true;
		in->have_svc = in->have_dst = in->have_src = true;
		break;
	case P25P2_MSG_GRP_VCU:
	case P25P2_MSG_GRP_VCU_X:	// the source's full identity follows, not needed here
		in->svc = m[1];
		in->dst = get16(m + 2);
		in->src = get24(m + 4);
		in->group = true;
		in->have_svc = in->have_dst = in->have_src = true;
		break;
	case P25P2_MSG_UU_VCU:
	case P25P2_MSG_UU_VCU_X:
		in->svc = m[1];
		in->dst = get24(m + 2);
		in->src = get24(m + 5);
		in->group = false;
		in->have_svc = in->have_dst = in->have_src = true;
		break;
	case P25P2_MSG_TEL_VCU:		// the call timer at 2, then the one unit
		in->svc = m[1];
		in->src = get24(m + 4);
		in->have_svc = in->have_src = true;
		break;
	case P25P2_MSG_NET_STS:		// LRA, WACN 20 bits, system 12, channel 16, service class, color code
	case P25P2_MSG_NET_STS_X: {	// the same with two channels
		const uint8_t *cc = m + (m[0] == P25P2_MSG_NET_STS ? 9 : 11);

		in->wacn = (uint32_t)m[2] << 12 | (uint32_t)m[3] << 4 | m[4] >> 4;
		in->sysid = (uint16_t)((m[4] & 15) << 8 | m[5]);
		in->cc = (uint16_t)((cc[0] & 15) << 8 | cc[1]);
		in->have_sys = true;
		break;
	}
	default:
		break;
	}
}

void p25p2_pdu_parse(const uint8_t *pdu, bool facch, p25p2_pdu_info_t *info,
		     void (*each)(const uint8_t *m, uint8_t len, void *ctx), void *ctx)
{
	uint8_t end = (uint8_t)(info_bits(facch) / 8);

	memset(info, 0, sizeof *info);
	switch (P25P2_OPCODE(pdu)) {
	case P25P2_MAC_PTT:	// MI 1..9, ALGID, KID, source, group (figures 8-5, 8-6)
		info->algid = pdu[10];
		info->kid = get16(pdu + 11);
		info->src = get24(pdu + 13);
		info->dst = get16(pdu + 16);
		info->group = true;
		info->have_alg = info->have_src = true;
		info->have_dst = info->dst != 0;	// an individual call's PTT names no group
		break;
	case P25P2_MAC_END_PTT:	// the color code at 2..3, source and group as in the PTT (figures 8-8, 8-9)
		info->cc = (uint16_t)((pdu[2] & 15) << 8 | pdu[3]);
		info->src = get24(pdu + 13);
		info->dst = get16(pdu + 16);
		info->group = info->dst != 0;
		info->have_src = info->src != 0xFFFFFF;	// all ones: the end of the whole call, no one talker
		info->have_dst = info->dst != 0;
		break;
	case P25P2_MAC_IDLE:
	case P25P2_MAC_ACTIVE:
	case P25P2_MAC_HANGTIME:
		for (uint8_t at = 1; at < end;) {
			uint8_t len = p25p2_msg_len(pdu + at, (uint8_t)(end - at));

			if (!len || pdu[at] == P25P2_MSG_NULL)
				break;
			msg_parse(pdu + at, info);
			if (each)
				each(pdu + at, len, ctx);
			at = (uint8_t)(at + len);
		}
		break;
	default:
		break;
	}
}

#endif

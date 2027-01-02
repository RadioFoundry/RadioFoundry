// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * DMR packet data (ETSI TS 102 361-1 clause 8 / 9)
 */

#include <string.h>
#include "dmr/dmrData.h"
#include "../../hal/hal_traits.h"
#include "dmr/call/dmr_lc.h"

// CAI networks (TS 102 361-3 5.1.1): individual IDs are 12.x.y.z, groups 225.x.y.z; a radio's peripheral network
// (the host behind it) the next one, 13.x.y.z
#define CAI_NETWORK_INDIVIDUAL		0x0C
#define CAI_NETWORK_PERIPHERAL		0x0D
#define CAI_NETWORK_GROUP			0xE1

// Compressed UDP/IP (TS 102 361-3) port IDs
#define UDPC_PORT_ID_ETSI_TEXT		1
#define UDPC_PORT_ID_LIP			2
#define UDPC_PORT_ID_MOTOROLA_TMS	98
#define DMR_UDP_PORT_LIP			5017

DMR_DATA_BUFFER dmrDataPacket_t dmrDataRxPacket;

static uint16_t ipIdentification = 0;
// The packet being built, in the radio task: encodeUDP, dmrDataEncodeIP, dmrDataBuildTMS and dmrDataBuildEtsiText put the
// user data here, and the burst builders pad, encrypt and check it where it is, then copy it into the bursts
DMR_DATA_BUFFER static uint8_t txPacket[DMR_DATA_MAX_PACKET];

// RX reassembly state
static bool    rxCollecting = false;
static uint8_t rxBlocksReceived;
static uint16_t rxBytes;

// noinline: LTO would copy it into its callers, which costs flash
static __attribute__((noinline)) void putId(uint8_t *p, uint32_t id)
{
	p[0] = (id >> 16) & 0xFF;
	p[1] = (id >> 8) & 0xFF;
	p[2] = id & 0xFF;
}

static uint32_t getId(const uint8_t *p)
{
	return (p[0] << 16) | (p[1] << 8) | p[2];
}

static void putU16(uint8_t *p, uint16_t v)
{
	p[0] = v >> 8;
	p[1] = v & 0xFF;
}

static void putU32(uint8_t *p, uint32_t v)
{
	putU16(p, v >> 16);
	putU16(&p[2], v & 0xFFFF);
}

static uint32_t getU32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// noinline: LTO would copy it into its callers, which costs flash
__attribute__((noinline)) uint32_t dmrDataIdAddress(bool group, uint32_t id)
{
	return ((uint32_t)(group ? CAI_NETWORK_GROUP : CAI_NETWORK_INDIVIDUAL) << 24) | (id & 0xFFFFFF);
}

uint32_t dmrDataPeripheralAddress(uint32_t id)
{
	return ((uint32_t)CAI_NETWORK_PERIPHERAL << 24) | (id & 0xFFFFFF);
}

bool dmrDataIpIsId(uint32_t ip, bool group, uint32_t id)
{
	return ip == dmrDataIdAddress(group, id);
}

// Clause B.3.9: the octets are taken in pairs, least significant octet of each 16 bit word first,
// MSB first, generator 0x04C11DB7, initial remainder zero.
// A zero initial value makes the direct form equivalent to the spec's augmented form.
uint32_t dmrDataCRC32(const uint8_t *data, int length)
{
	uint32_t crc = 0;
	int paddedLength = (length + 1) & ~1;

	for (int i = 0; i < paddedLength; i++)
	{
		int idx = i ^ 1;// swap the octets of each 16 bit word
		crc ^= (uint32_t)((idx < length) ? data[idx] : 0) << 24;

		for (int b = 0; b < 8; b++)
		{
			crc = (crc & 0x80000000) ? ((crc << 1) ^ 0x04C11DB7) : (crc << 1);
		}
	}

	return crc;
}

static void setBurst(dmrBurst_t *burst, uint8_t dataType, const uint8_t *payload, uint8_t length)
{
	burst->dataType = dataType;
	burst->length = length;
	burst->flags = DMR_BURST_FLAG_MCU_CRC;
	memcpy(burst->payload, payload, length);
}

// --- Packet data privacy (dmrData.h) ---

#if CONFIG_DMR_PRIVACY
static dmrDataPrivacy_t privacy;		// the channel's (radio task)
#endif

static bool txEncrypts(void)
{
#if CONFIG_DMR_PRIVACY
	return (privacy.mode == DMR_DATA_PRIVACY_ENCRYPT) && (privacy.crypt != NULL);
#else
	return false;
#endif
}

void dmrDataSetPrivacy(const dmrDataPrivacy_t *p)
{
#if CONFIG_DMR_PRIVACY
	if (p != NULL)
	{
		privacy = *p;
	}
	else
	{
		memset(&privacy, 0, sizeof(privacy));
	}
#else
	(void)p;
#endif
}

int dmrDataPrivacyBursts(void)
{
	return txEncrypts() ? 1 : 0;
}

static bool isPrivacyHeader(const uint8_t *h)
{
	// An MFID 0x10 second header with SAP 1 is another kind (a network header), not a privacy header
	return ((h[0] & 0x0F) == DMR_DPF_PROPRIETARY) && (h[1] == DMR_DATA_PRIVACY_MFID) && ((h[0] >> 4) != 1);
}

// h NULL: none. Read without CONFIG_DMR_PRIVACY too: an encrypted packet is then marked so and dropped, never taken
// as clear
static void parsePrivacyHeader(const uint8_t *h, dmrDataPrivacyHeader_t *ph)
{
	memset(ph, 0, sizeof(*ph));
	if ((h == NULL) || !isPrivacyHeader(h))
	{
		return;
	}
	ph->present = true;
	ph->encrypted = (h[2] & 0x0F) == 1;
	ph->sap = h[0] >> 4;
	ph->alg = (h[2] >> 4) & 0x07;
	ph->keyId = h[3];
	ph->mi = ((uint32_t)h[6] << 24) | ((uint32_t)h[7] << 16) | ((uint32_t)h[8] << 8) | h[9];
}

bool dmrDataPrivacyEncrypted(const dmrBurst_t *bursts, int count)
{
	for (int i = 0; i < count; i++)
	{
		if ((bursts[i].dataType == DMR_TYPE_DATA_HEADER) && isPrivacyHeader(bursts[i].payload))
		{
			return true;
		}
	}
	return false;
}

bool dmrDataPrivacyAllows(const dmrBurst_t *bursts, int count)
{
#if CONFIG_DMR_PRIVACY
	if (privacy.mode == DMR_DATA_PRIVACY_CLEAR)
	{
		return true;
	}
	for (int i = 0; i < count; i++)
	{
		uint8_t dpf = bursts[i].payload[0] & 0x0F;

		if ((bursts[i].dataType != DMR_TYPE_DATA_HEADER) || (dpf == DMR_DPF_RESPONSE) || (dpf == DMR_DPF_PROPRIETARY))
		{
			continue;
		}
		// A data packet's first header: with a scheme that encrypts data, the privacy header must follow it
		if (!txEncrypts() || ((i + 1) >= count) || (bursts[i + 1].dataType != DMR_TYPE_DATA_HEADER) ||
				!isPrivacyHeader(bursts[i + 1].payload))
		{
			return false;
		}
	}
#else
	(void)bursts;
	(void)count;
#endif
	return true;
}

// Adds the privacy header after a first header with this SAP (out points past it) and encrypts the user data when the
// channel's privacy encrypts data; returns the bursts added. Static keystream schemes have no message indicator, and
// their key is set on each radio, not named on air: both 0
static int txPrivacy(uint8_t sap, dmrBurst_t *out, uint8_t *data, int length)
{
#if CONFIG_DMR_PRIVACY
	if (txEncrypts())
	{
		uint8_t buf[12];

		memset(buf, 0, sizeof(buf));
		buf[0] = (sap << 4) | DMR_DPF_PROPRIETARY;
		buf[1] = DMR_DATA_PRIVACY_MFID;
		buf[2] = ((privacy.alg & 0x07) << 4) | 0x01;// algorithm, encrypted
		dmr_crc16_append(buf, DMR_CRC_MASK_DATA_HDR);
		setBurst(out, DMR_TYPE_DATA_HEADER, buf, 12);
		privacy.crypt(privacy.ctx, privacy.alg, 0, data, length);
		return 1;
	}
#else
	(void)sap;
	(void)out;
	(void)data;
	(void)length;
#endif
	return 0;
}

// A received packet whose CRC-32 passed: its user data decrypted when the channel's scheme takes its algorithm
static void rxDecrypt(dmrDataPacket_t *p)
{
	p->decrypted = false;
#if CONFIG_DMR_PRIVACY
	if (p->privacy.encrypted && (privacy.crypt != NULL))
	{
		p->decrypted = privacy.crypt(privacy.ctx, p->privacy.alg, p->privacy.mi, p->data, p->length);
	}
#endif
}

int dmrDataBuildCSBK(const uint8_t csbk[10], dmrBurst_t *out)
{
	uint8_t buf[12];

	memcpy(buf, csbk, 10);
	dmr_crc16_append(buf, DMR_CRC_MASK_CSBK);
	setBurst(out, DMR_TYPE_CSBK, buf, 12);

	return 1;
}

uint8_t dmrDataRadioCheckKind(const uint8_t csbk[10], uint32_t own, uint32_t *peer)
{
	uint32_t first = getId(&csbk[4]);
	uint32_t second = getId(&csbk[7]);
	bool bit7 = (csbk[3] & 0x80) != 0;

	// Octet 3 other than bit 7 set: another service on the opcode, not a radio check (never echoed as an answer)
	if (((csbk[0] & 0x3F) != DMR_CSBKO_RADIO_CHECK) || ((csbk[3] & 0x7F) != 0) || (own == 0) || (first == second))
	{
		return 0;
	}
	if (csbk[1] == DMR_FID_MOTOROLA)
	{
		// Checker first in both: a request is to the second radio, an answer to the first
		if (!bit7 && (second == own))
		{
			*peer = first;
			return DMR_RC_REQUEST;
		}
		if (bit7 && (first == own))
		{
			*peer = second;
			return DMR_RC_ANSWER;
		}
	}
	else if (csbk[1] == DMR_FID_ETSI)
	{
		if (bit7 && (first == own))
		{
			*peer = second;
			return DMR_RC_REQUEST;
		}
		if (!bit7 && ((first == own) || (second == own)))
		{
			*peer = (first == own) ? second : first;// the request echoed, or the IDs swapped (to us from the checked radio)
			return DMR_RC_ANSWER;
		}
	}
	return 0;
}

void dmrDataBuildRadioCheck(uint32_t dst, uint32_t src, bool etsi, uint8_t out[10])
{
	memset(out, 0, 10);
	out[0] = 0x80 | DMR_CSBKO_RADIO_CHECK;// last block
	out[1] = etsi ? DMR_FID_ETSI : DMR_FID_MOTOROLA;
	out[3] = etsi ? 0x80 : 0x00;
	putId(&out[4], etsi ? dst : src);
	putId(&out[7], etsi ? src : dst);
}

uint32_t dmrDataRadioCheckDst(const uint8_t csbk[10])
{
	return getId((csbk[1] == DMR_FID_MOTOROLA) ? &csbk[7] : &csbk[4]);
}

// Call alert: target ID in octets 4-6, source in 7-9; the ack swaps them. A radio check answer is the request echoed
// with octet 3 bit 7 flipped, in both forms
int dmrDataBuildCSBKAnswer(const uint8_t *csbk, uint32_t src, dmrBurst_t *out)
{
	uint8_t opcode = csbk[0] & 0x3F;
	uint8_t buf[10];
	uint32_t peer;

	memcpy(buf, csbk, 10);
	buf[0] = 0x80;// Last Block, not protected

	if (opcode == DMR_CSBKO_RADIO_CHECK)
	{
		if (dmrDataRadioCheckKind(csbk, src, &peer) != DMR_RC_REQUEST)
		{
			return 0;
		}
		buf[0] |= DMR_CSBKO_RADIO_CHECK;
		buf[3] ^= 0x80;
	}
	else if ((opcode == DMR_CSBKO_CALL_ALERT) && ((csbk[1] == DMR_FID_ETSI) || (csbk[1] == DMR_FID_MOTOROLA)) &&
			(getId(&csbk[4]) == src) && (getId(&csbk[7]) != src))
	{
		buf[0] |= DMR_CSBKO_CALL_ALERT_ACK;
		memcpy(&buf[4], &csbk[7], 3);// to the caller
		putId(&buf[7], src);
	}
	else
	{
		return 0;
	}

	return dmrDataBuildCSBK(buf, out);
}

// User data octets in an unconfirmed block of the type, 0 if it isn't a data block type
int dmrDataBlockLength(uint8_t blockType)
{
	switch (blockType)
	{
		case DMR_TYPE_RATE_1_2:
			return 12;
		case DMR_TYPE_RATE_3_4:
			return 18;
		case DMR_TYPE_RATE_1:
			return 24;
		default:
			return 0;
	}
}

int dmrDataBuildPreambles(bool group, uint32_t dst, uint32_t src, int count, int follow, dmrBurst_t *out)
{
	uint8_t buf[10];

	for (int i = 0; i < count; i++)
	{
		int cbf = count - 1 - i + follow;

		buf[0] = 0x80 | DMR_CSBKO_PREAMBLE;// Last Block
		buf[1] = 0x00;// FID
		buf[2] = 0x80 | (group ? 0x40 : 0x00);// Data follows, G/I
		buf[3] = (uint8_t)((cbf > 255) ? 255 : cbf);// CSBK blocks to follow
		putId(&buf[4], dst);
		putId(&buf[7], src);
		dmrDataBuildCSBK(buf, out++);
	}
	return (count > 0) ? count : 0;
}

int dmrDataPacketBursts(int length, uint8_t blockType)
{
	int blockLen = dmrDataBlockLength(blockType);

	if ((blockLen == 0) || (length <= 0))
	{
		return 0;
	}
	int blocks = (length + 4 + blockLen - 1) / blockLen;

	int extra = dmrDataPrivacyBursts();

	if ((((blocks * blockLen) - 4 - length) > 31) || ((blocks + extra) > 127) || ((blocks * blockLen) > DMR_DATA_MAX_PACKET))
	{
		return 0;
	}
	return 1 + extra + blocks;
}

// Unconfirmed or raw short-data packet of Rate 1/2, Rate 3/4 or Rate 1 blocks, preceded by preamble CSBKs
int dmrDataBuildPacket(uint8_t dpf, uint8_t sap, bool group, uint32_t dst, uint32_t src,
						const uint8_t *data, int length, uint8_t blockType, int preambles, dmrBurst_t *out, int maxBursts)
{
	int blockLen = dmrDataBlockLength(blockType);

	if (blockLen == 0)
	{
		return 0;
	}

	int blocks = (length + 4 + blockLen - 1) / blockLen;
	int padOctets = (blocks * blockLen) - 4 - length;
	int extra = dmrDataPrivacyBursts();
	int bursts = preambles + 1 + extra + blocks;
	uint8_t buf[12];

	if ((length <= 0) || (padOctets > 31) || ((blocks + extra) > ((dpf == DMR_DPF_RAW_SHORT) ? 63 : 127)) ||
			(bursts > maxBursts) ||
			((blocks * blockLen) > DMR_DATA_MAX_PACKET))
	{
		return 0;
	}

	out += dmrDataBuildPreambles(group, dst, src, preambles, 1 + extra + blocks, out);

	if (dpf == DMR_DPF_RAW_SHORT)
	{
		buf[0] = (group ? 0x80 : 0x00) | ((((blocks + extra) >> 4) & 0x03) << 4) | DMR_DPF_RAW_SHORT;
		buf[1] = (sap << 4) | ((blocks + extra) & 0x0F);
	}
	else
	{
		// Figure 8.3, unconfirmed data header
		buf[0] = (group ? 0x80 : 0x00) | ((padOctets & 0x10) ? 0x10 : 0x00) | (dpf & 0x0F);
		buf[1] = (sap << 4) | (padOctets & 0x0F);
	}
	putId(&buf[2], dst);
	putId(&buf[5], src);
	buf[8] = (dpf == DMR_DPF_RAW_SHORT) ? 0x01 : (0x80 | (blocks + extra));
	buf[9] = (dpf == DMR_DPF_RAW_SHORT) ? (padOctets * 8) : 0x00;
	dmr_crc16_append(buf, DMR_CRC_MASK_DATA_HDR);
	setBurst(out++, DMR_TYPE_DATA_HEADER, buf, 12);

	memmove(txPacket, data, length);
	out += txPrivacy(sap, out, txPacket, length);// the CRC-32 below is over the encrypted octets
	memset(&txPacket[length], 0, padOctets);
	uint32_t crc = dmrDataCRC32(txPacket, length + padOctets);
	uint8_t *crcPos = &txPacket[length + padOctets];
	// Least significant CRC octet first (figure B.8C)
	crcPos[0] = crc & 0xFF;
	crcPos[1] = (crc >> 8) & 0xFF;
	crcPos[2] = (crc >> 16) & 0xFF;
	crcPos[3] = (crc >> 24) & 0xFF;

	for (int i = 0; i < blocks; i++)
	{
		setBurst(out++, blockType, &txPacket[i * blockLen], blockLen);
	}

	return bursts;
}

// Writes value's low bits (width of them) at bit position pos of buf, MSB first
static void putBits(uint8_t *buf, int pos, int width, uint32_t value)
{
	for (int i = width - 1; i >= 0; i--, pos++)
	{
		if (value & (1u << i))
		{
			buf[pos >> 3] |= (0x80 >> (pos & 7));
		}
	}
}

int dmrDataBuildUDTLocation(bool group, uint32_t dst, uint32_t src, const dmrDataLocation_t *location, int preambles,
							dmrBurst_t *out, int maxBursts)
{
	int bursts = preambles + 2;
	uint8_t buf[12];

	if (bursts > maxBursts)
	{
		return 0;
	}

	for (int i = 0; i < preambles; i++)
	{
		buf[0] = 0x80 | DMR_CSBKO_PREAMBLE;// Last Block
		buf[1] = 0x00;// FID
		buf[2] = 0x80 | (group ? 0x40 : 0x00);// Data follows, G/I
		buf[3] = bursts - 1 - i;// CSBK blocks to follow
		putId(&buf[4], dst);
		putId(&buf[7], src);
		dmrDataBuildCSBK(buf, out++);
	}

	// UDT header (TS 102 361-4): G/I, DPF 0, SAP 0, format, addresses, no pad nibbles, one appended block, opcode
	buf[0] = (group ? 0x80 : 0x00) | DMR_DPF_UDT;
	buf[1] = (DMR_SAP_UDT << 4) | DMR_UDT_FORMAT_NMEA;
	putId(&buf[2], dst);
	putId(&buf[5], src);
	buf[8] = 0x00;// pad nibbles 0, appended blocks - 1 = 0
	buf[9] = DMR_UDT_OPCODE;// SF 0, PF 0
	dmr_crc16_append(buf, DMR_CRC_MASK_DATA_HDR);
	setBurst(out++, DMR_TYPE_DATA_HEADER, buf, 12);

	// The appended block: short NMEA location, then the CRC of the 10 octets
	memset(buf, 0, sizeof(buf));
	putBits(buf, 0, 1, 0);// C: not encrypted
	putBits(buf, 1, 1, location->north ? 1 : 0);
	putBits(buf, 2, 1, location->east ? 1 : 0);
	putBits(buf, 3, 1, location->fixValid ? 1 : 0);
	putBits(buf, 4, 7, (location->speedKnots > DMR_LOCATION_SPEED_UNKNOWN) ? DMR_LOCATION_SPEED_UNKNOWN : location->speedKnots);
	putBits(buf, 11, 7, location->latDegrees);
	putBits(buf, 18, 6, location->latMinutes10000 / 10000);
	putBits(buf, 24, 14, location->latMinutes10000 % 10000);
	putBits(buf, 38, 8, location->lonDegrees);
	putBits(buf, 46, 6, location->lonMinutes10000 / 10000);
	putBits(buf, 52, 14, location->lonMinutes10000 % 10000);
	putBits(buf, 66, 5, location->utcHours);
	putBits(buf, 71, 6, location->utcMinutes);
	putBits(buf, 77, 3, location->utcSeconds / 10);
	dmr_crc16_append(buf, 0);
	setBurst(out++, DMR_TYPE_RATE_1_2, buf, 12);

	return bursts;
}

static void putDec(uint8_t *dst, unsigned val, int digits)
{
	for (int i = digits - 1; i >= 0; i--)
	{
		dst[i] = (uint8_t)('0' + (val % 10u));
		val /= 10u;
	}
}

int dmrDataBuildHyteraGPS(bool group, uint32_t dst, uint32_t src, const dmrDataLocation_t *location,
						  uint16_t utcYear, uint8_t utcMonth, uint8_t utcDay, uint16_t courseDeg, bool hasCourse,
						  int preambles, dmrBurst_t *out, int maxBursts)
{
	const int blockLen = 18;
	const int dataLen = 16;
	const int length = 57;
	const int blocks = 4;// (57 + 4 + 15) / 16
	const int padOctets = (blocks * dataLen) - 4 - length;// 3 octets (24 pad bits)
	int bursts = preambles + 1 + blocks;
	uint8_t buf[DMR_BURST_PAYLOAD_MAX];
	uint8_t txPacket[DMR_DATA_MAX_PACKET];

	if ((bursts > maxBursts) || ((blocks * dataLen) > DMR_DATA_MAX_PACKET))
	{
		return 0;
	}

	// 2-byte Hytera  HDAP LP (0x08) TriggeredReport (0xD003) 48-byte payload with checksum, then 0x03
	txPacket[0] = 0x00;
	txPacket[1] = 0x00;
	txPacket[2] = 0x08;
	txPacket[3] = 0xD0;
	txPacket[4] = 0x03;
	txPacket[5] = 0x00;
	txPacket[6] = 0x30;
	txPacket[7] = 0x00;
	txPacket[8] = 0x00;
	txPacket[9] = 0x00;
	txPacket[10] = 0x01;
	txPacket[11] = 0x0A;
	putId(&txPacket[12], src);

	txPacket[15] = location->fixValid ? 'A' : 'V';
	putDec(&txPacket[16], location->utcHours % 24u, 2);
	putDec(&txPacket[18], location->utcMinutes % 60u, 2);
	putDec(&txPacket[20], location->utcSeconds % 60u, 2);
	putDec(&txPacket[22], utcYear ? (utcDay % 32u) : 1u, 2);
	putDec(&txPacket[24], utcYear ? (utcMonth % 13u) : 1u, 2);
	putDec(&txPacket[26], utcYear ? (utcYear % 100u) : 26u, 2);
	txPacket[28] = location->north ? 'N' : 'S';
	putDec(&txPacket[29], location->latDegrees % 100u, 2);
	putDec(&txPacket[31], (location->latMinutes10000 / 10000u) % 60u, 2);
	txPacket[33] = '.';
	putDec(&txPacket[34], location->latMinutes10000 % 10000u, 4);
	txPacket[38] = location->east ? 'E' : 'W';
	putDec(&txPacket[39], location->lonDegrees % 1000u, 3);
	putDec(&txPacket[42], (location->lonMinutes10000 / 10000u) % 60u, 2);
	txPacket[44] = '.';
	putDec(&txPacket[45], location->lonMinutes10000 % 10000u, 4);
	unsigned spd = (location->speedKnots < DMR_LOCATION_SPEED_UNKNOWN) ? location->speedKnots : 0u;
	putDec(&txPacket[49], spd % 1000u, 3);
	putDec(&txPacket[52], hasCourse ? (courseDeg % 360u) : 0u, 3);

	uint8_t sum = 0;
	for (int i = 3; i <= 54; i++)
	{
		sum = (uint8_t)(sum + txPacket[i]);
	}
	txPacket[55] = (uint8_t)(((sum ^ 0xFFu) + 0x33u) & 0xFFu);
	txPacket[56] = 0x03;

	for (int i = 0; i < preambles; i++)
	{
		buf[0] = 0x80 | DMR_CSBKO_PREAMBLE;
		buf[1] = 0x00;
		buf[2] = 0x80 | (group ? 0x40 : 0x00);
		buf[3] = bursts - 1 - i;
		putId(&buf[4], dst);
		putId(&buf[7], src);
		dmrDataBuildCSBK(buf, out++);
	}

	// Defined short data header (DPF 13, SAP 10): response requested(havent confirmed any gateway actually replies) (confirmed Rate 3/4), binary format, S=1, F=1
	buf[0] = (group ? 0x80 : 0x00) | 0x40 | (((blocks >> 4) & 0x03) << 4) | DMR_DPF_DEFINED_SHORT;
	buf[1] = (DMR_SAP_SHORT_DATA << 4) | (blocks & 0x0F);
	putId(&buf[2], dst);
	putId(&buf[5], src);
	buf[8] = (DMR_DD_BINARY << 2) | 0x03;
	buf[9] = padOctets * 8;
	dmr_crc16_append(buf, DMR_CRC_MASK_DATA_HDR);
	setBurst(out++, DMR_TYPE_DATA_HEADER, buf, 12);

	memset(&txPacket[length], 0, padOctets);
	uint32_t crc = dmrDataCRC32(txPacket, length + padOctets);
	uint8_t *crcPos = &txPacket[length + padOctets];
	crcPos[0] = crc & 0xFF;
	crcPos[1] = (crc >> 8) & 0xFF;
	crcPos[2] = (crc >> 16) & 0xFF;
	crcPos[3] = (crc >> 24) & 0xFF;

	for (int k = 0; k < blocks; k++)
	{
		const uint8_t *d = &txPacket[k * dataLen];
		uint16_t crc9 = dmrDataCRC9(d, dataLen, k) ^ DMR_CRC9_MASK_RATE_34;
		buf[0] = (k << 1) | ((crc9 >> 8) & 1);
		buf[1] = crc9 & 0xFF;
		memcpy(&buf[2], d, dataLen);
		setBurst(out++, DMR_TYPE_RATE_3_4, buf, blockLen);
	}

	return bursts;
}

static uint16_t onesComplementSum(uint32_t sum, const uint8_t *data, int length)
{
	for (int i = 0; i < length; i += 2)
	{
		sum += (data[i] << 8) | (((i + 1) < length) ? data[i + 1] : 0);
	}

	while (sum >> 16)
	{
		sum = (sum & 0xFFFF) + (sum >> 16);
	}

	return sum;
}

#define IP_PDU_MAX		(DMR_DATA_MAX_PACKET - 16)	// user data that still fits the blocks with padding and the CRC-32
_Static_assert(DMR_DATA_IP_MTU <= IP_PDU_MAX, "the encoder takes every packet of the air MTU");
_Static_assert((DMR_DATA_IP_MTU + 4 + DMR_DATA_RATE12_OCTETS - 3) / (DMR_DATA_RATE12_OCTETS - 2) <= DMR_CONFIRMED_MAX_BLOCKS,
				"a packet of the air MTU goes confirmed");

static uint8_t udpCompression = DMR_UDPC_AUTO;
static dmrDataIpTxStats_t ipTxStats;

static uint16_t getU16(const uint8_t *p)
{
	return (uint16_t)((p[0] << 8) | p[1]);
}

// The TTL on the air: 1 to a talkgroup whatever was asked (the air is the group's one hop: a receiving gateway must not
// route it on), else the one given or the radio's own, 64
static uint8_t ipTtl(bool group, uint8_t ttl)
{
	return group ? 1 : (ttl != DMR_IP_TTL_DEFAULT) ? ttl : 64;
}

// The IPv4 header in front of the length bytes of layer 4 already at txPacket[20]. A UDP checksum covers the addresses,
// so it is worked out here over the ones in the header; ICMP and SCTP checksums don't, they are kept
static int ipHeader(uint32_t dstIp, uint32_t srcIp, uint8_t ttl, uint8_t protocol, int length, uint16_t ipId)
{
	int total = 20 + length;

	memset(txPacket, 0, 20);
	txPacket[0] = 0x45;// IPv4, 20 byte header
	putU16(&txPacket[2], total);
	putU16(&txPacket[4], ipId);
	txPacket[8] = ttl;
	txPacket[9] = protocol;
	putU32(&txPacket[12], srcIp);
	putU32(&txPacket[16], dstIp);
	putU16(&txPacket[10], ~onesComplementSum(0, txPacket, 20));

	if (protocol == DMR_IP_PROTO_UDP)
	{
		// Over the pseudo header (addresses, protocol, UDP length) and the datagram
		putU16(&txPacket[26], 0);
		uint16_t sum = onesComplementSum(DMR_IP_PROTO_UDP + length, &txPacket[12], 8);
		sum = ~onesComplementSum(sum, &txPacket[20], length);
		putU16(&txPacket[26], (sum == 0) ? 0xFFFF : sum);
	}

	return total;
}

// Compressed UDP/IPv4 port IDs (TS 102 361-3 Tables 7.17 / 7.18): the standard's two, and the manufacturer specific 98
// MOTOTRBO uses for TMS (seen in an over the air capture, dmrDataTest)
static const struct { uint8_t id; uint16_t port; } udpcPorts[] = {
	{ UDPC_PORT_ID_ETSI_TEXT, DMR_UDP_PORT_ETSI_TEXT },
	{ UDPC_PORT_ID_LIP, DMR_UDP_PORT_LIP },
	{ UDPC_PORT_ID_MOTOROLA_TMS, DMR_UDP_PORT_TMS },
};

static uint8_t udpcPortId(uint16_t port)
{
	for (unsigned i = 0; i < sizeof(udpcPorts) / sizeof(udpcPorts[0]); i++)
	{
		if (udpcPorts[i].port == port)
		{
			return udpcPorts[i].id;
		}
	}
	return 0;// in an extended header
}

static bool clearedBitsOn;
#define CLEARED_BITS	(RFOUNDRY_PACKET_MODEM && clearedBitsOn)	// none of its code on other boards

void dmrDataSetClearedBitsRepair(bool on)
{
	clearedBitsOn = on;
}

void dmrDataSetUdpCompression(uint8_t mode)
{
	udpCompression = (mode <= DMR_UDPC_ALL) ? mode : DMR_UDPC_AUTO;
}

uint8_t dmrDataGetUdpCompression(void)
{
	return CONFIG_DMR_UDP_COMPRESS ? udpCompression : DMR_UDPC_OFF;
}

static bool isAppPort(uint16_t port)
{
	return (port >= DMR_APP_PORT_FIRST) && (port <= DMR_APP_PORT_LAST);
}

bool dmrDataUdpCompress(uint16_t srcPort, uint16_t dstPort)
{
	switch (dmrDataGetUdpCompression())
	{
		case DMR_UDPC_ALL:
			return true;
		case DMR_UDPC_AUTO:
			return !isAppPort(srcPort) && !isAppPort(dstPort);
		default:
			return false;
	}
}

int dmrDataCompressUDPHeader(uint16_t ipId, uint8_t ids, uint16_t srcPort, uint16_t dstPort, uint8_t out[DMR_UDPC_HEADER_MAX])
{
	uint8_t spid = udpcPortId(srcPort);
	uint8_t dpid = udpcPortId(dstPort);
	int n = 5;

	putU16(&out[0], ipId);
	out[2] = ids;// SAID, DAID
	out[3] = spid;// opcode 00: its MSB here, its LSB in the next octet
	out[4] = dpid;
	// Extended header 1 holds the source port when it has no ID, else the destination port; extended header 2 the
	// destination port when neither has one (Tables 7.20 / 7.21)
	if (spid == 0)
	{
		putU16(&out[n], srcPort);
		n += 2;
	}
	if (dpid == 0)
	{
		putU16(&out[n], dstPort);
		n += 2;
	}
	return n;
}

uint16_t dmrDataNextIpId(void)
{
	return ipIdentification++;
}

// The compressed header has no addresses, the receiver rebuilds them from the IDs and the address IDs: the SAID and
// DAID octet when both addresses are ones it names (an ID's CAI address, or a radio's peripheral network address), else
// -1. Another address (an off-net destination behind a gateway radio) needs the full header, in every compression mode
static int addressIds(bool group, uint32_t dst, uint32_t src, uint32_t dstIp, uint32_t srcIp)
{
	int said = (srcIp == dmrDataIdAddress(false, src)) ? DMR_UDPC_ID_RADIO :
			((srcIp == dmrDataPeripheralAddress(src)) ? DMR_UDPC_ID_PERIPHERAL : -1);
	int daid = (dstIp == dmrDataIdAddress(group, dst)) ? (group ? DMR_UDPC_ID_GROUP : DMR_UDPC_ID_RADIO) :
			((!group && (dstIp == dmrDataPeripheralAddress(dst))) ? DMR_UDPC_ID_PERIPHERAL : -1);

	return ((said < 0) || (daid < 0)) ? -1 : DMR_UDPC_IDS(said, daid);
}

// UDP into txPacket: compressed header and payload, or the IPv4 and UDP headers and payload. payload may be in txPacket:
// it is moved to its place before any header is written. Returns the length, 0 when it doesn't fit
static int encodeUDP(bool group, uint32_t dst, uint32_t src, uint32_t dstIp, uint32_t srcIp, uint8_t ttl, uint16_t srcPort,
						uint16_t dstPort, const uint8_t *payload, int length, bool compress, uint16_t ipId, uint8_t *sap)
{
	int ids = addressIds(group, dst, src, dstIp, srcIp);

	if (CONFIG_DMR_UDP_COMPRESS && compress && (ids >= 0))
	{
		uint8_t h[DMR_UDPC_HEADER_MAX];
		int n = dmrDataCompressUDPHeader(ipId, (uint8_t)ids, srcPort, dstPort, h);

		if ((n + length) > IP_PDU_MAX)
		{
			return 0;
		}
		memmove(&txPacket[n], payload, length);
		memcpy(txPacket, h, n);
		*sap = DMR_SAP_UDPIP_COMPRESSION;
		return n + length;
	}

	if ((28 + length) > IP_PDU_MAX)
	{
		return 0;
	}
	memmove(&txPacket[28], payload, length);
	putU16(&txPacket[20], srcPort);
	putU16(&txPacket[22], dstPort);
	putU16(&txPacket[24], 8 + length);
	*sap = DMR_SAP_IP;
	return ipHeader(dstIp, srcIp, ipTtl(group, ttl), DMR_IP_PROTO_UDP, 8 + length, ipId);
}

int dmrDataEncodeIP(bool group, uint32_t dst, uint32_t src, uint32_t dstIp, uint32_t srcIp, uint8_t ttl, uint8_t protocol,
					const uint8_t *l4, int length, bool compress, uint16_t ipId, const uint8_t **pdu, uint8_t *sap)
{
	*pdu = txPacket;
	if (protocol == DMR_IP_PROTO_UDP)
	{
		if (length < 8)
		{
			return 0;
		}
		int udpLength = getU16(&l4[4]);

		// The compressed header has no length: the receiver takes it from the packet, so only a datagram whose UDP
		// length agrees with what we have goes compressed (octets past the UDP length are dropped, as padding)
		bool fits = CONFIG_DMR_UDP_COMPRESS && compress && (udpLength >= 8) && (udpLength <= length) &&
				(addressIds(group, dst, src, dstIp, srcIp) >= 0);

		return encodeUDP(group, dst, src, dstIp, srcIp, ttl, getU16(&l4[0]), getU16(&l4[2]), &l4[8],
							fits ? (udpLength - 8) : (length - 8), fits, ipId, sap);
	}

	if ((length < 1) || ((20 + length) > IP_PDU_MAX))
	{
		return 0;
	}
	memmove(&txPacket[20], l4, length);
	*sap = DMR_SAP_IP;
	return ipHeader(dstIp, srcIp, ipTtl(group, ttl), protocol, length, ipId);
}

static int blocksFor(int length, int perBlock)
{
	return (perBlock > 0) ? ((length + 4 + perBlock - 1) / perBlock) : 0;
}

// The user data with the full header is 28 octets longer than the compressed one's 5 + extended headers. A pdu
// that ends inside its own header saved nothing
static int fullUDPLength(const uint8_t *pdu, int length)
{
	int hdr = 5 + (((pdu[3] & 0x7F) == 0) ? 2 : 0) + (((pdu[4] & 0x7F) == 0) ? 2 : 0);

	return (length >= hdr) ? (length - hdr + 28) : length;
}

int dmrDataIpFullLength(uint8_t sap, const uint8_t *pdu, int length)
{
	// Shorter than a compressed header (5 octets): nothing to read, nothing saved
	return ((sap == DMR_SAP_UDPIP_COMPRESSION) && (pdu != NULL) && (length >= 5)) ? fullUDPLength(pdu, length) : length;
}

void dmrDataCountIpTx(uint8_t sap, int full, int length, uint8_t blockType, bool confirmed)
{
	if (sap != DMR_SAP_UDPIP_COMPRESSION)
	{
		ipTxStats.sap4++;
		return;
	}
	int per = confirmed ? dmrDataConfirmedBlockData(blockType) : dmrDataBlockLength(blockType);

	ipTxStats.sap3++;
	if ((length <= 0) || (full <= length))
	{
		return;// not a length dmrDataIpFullLength gave: nothing saved to count
	}
	ipTxStats.octetsSaved += full - length;
	ipTxStats.blocksSaved += blocksFor(full, per) - blocksFor(length, per);
}

void dmrDataGetIpTxStats(dmrDataIpTxStats_t *stats)
{
	*stats = ipTxStats;
}

void dmrDataResetIpTxStats(void)
{
	memset(&ipTxStats, 0, sizeof(ipTxStats));
}

int dmrDataBuildIP(bool group, uint32_t dst, uint32_t src, uint8_t protocol, const uint8_t *l4, int length,
					uint8_t blockType, int preambles, dmrBurst_t *out, int maxBursts)
{
	const uint8_t *pdu;
	uint8_t sap;
	bool compress = (protocol == DMR_IP_PROTO_UDP) && (length >= 8) && dmrDataUdpCompress(getU16(&l4[0]), getU16(&l4[2]));
	int n = dmrDataEncodeIP(group, dst, src, dmrDataIdAddress(group, dst), dmrDataIdAddress(false, src), DMR_IP_TTL_DEFAULT,
							protocol, l4, length, compress, dmrDataNextIpId(), &pdu, &sap);

	if (n <= 0)
	{
		return 0;
	}
	int full = dmrDataIpFullLength(sap, pdu, n);
	int bursts = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, group, dst, src, pdu, n, blockType, preambles, out, maxBursts);
	if (bursts > 0)
	{
		dmrDataCountIpTx(sap, full, n, blockType, false);
	}
	return bursts;
}

int dmrDataBuildUDP(bool group, uint32_t dst, uint32_t src, uint16_t srcPort, uint16_t dstPort,
						const uint8_t *payload, int length, uint8_t blockType, int preambles, dmrBurst_t *out, int maxBursts)
{
	uint8_t sap;

	if (length < 0)
	{
		return 0;
	}
	int n = encodeUDP(group, dst, src, dmrDataIdAddress(group, dst), dmrDataIdAddress(false, src), DMR_IP_TTL_DEFAULT,
						srcPort, dstPort, payload, length, CONFIG_DMR_UDP_COMPRESS && dmrDataUdpCompress(srcPort, dstPort),
						dmrDataNextIpId(), &sap);
	if (n <= 0)
	{
		return 0;
	}
	int full = dmrDataIpFullLength(sap, txPacket, n);
	int bursts = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, group, dst, src, txPacket, n, blockType, preambles, out, maxBursts);
	if (bursts > 0)
	{
		dmrDataCountIpTx(sap, full, n, blockType, false);
	}
	return bursts;
}

#if CONFIG_DMR_TMS
_Static_assert(20 + DMR_TMS_UDP_MAX <= IP_PDU_MAX, "the longest text's packet fits the packet buffer");

// Motorola TMS simple text message: length, header (0xA0, or 0xE0 to request an ACK), no address,
// sequence number, encoding, then the text as UTF-16LE
static int tmsText(const char *text, uint8_t seq, bool ackRequested, uint8_t *tms)
{
	int textLen = (int)dmrDataTextToUtf16(text, &tms[6], 140, true, NULL);
	int length = 6 + (2 * textLen);
	putU16(&tms[0], length - 2);
	tms[2] = ackRequested ? 0xE0 : 0xA0;
	tms[3] = 0x00;
	tms[4] = 0x80 | (seq & 0x1F);
	tms[5] = 0x04;
	return length;
}

// The UDP header ahead of a TMS payload already at l4 + 8: its datagram length
static int tmsUdp(uint8_t *l4, int length)
{
	putU16(&l4[0], DMR_UDP_PORT_TMS);
	putU16(&l4[2], DMR_UDP_PORT_TMS);
	putU16(&l4[4], 8 + length);
	putU16(&l4[6], 0);// computed with the IPv4 header
	return 8 + length;
}

int dmrDataBuildTMS(bool group, uint32_t dst, uint32_t src, const char *text, uint8_t seq, bool ackRequested,
						uint8_t blockType, int preambles, dmrBurst_t *out, int maxBursts)
{
	uint8_t *tms = &txPacket[20 + 8];// where encodeUDP puts it with the full header, or moves it down from
	int length = tmsText(text, seq, ackRequested, tms);

	return dmrDataBuildUDP(group, dst, src, DMR_UDP_PORT_TMS, DMR_UDP_PORT_TMS, tms, length, blockType, preambles, out, maxBursts);
}

int dmrDataTMSUDP(const char *text, uint8_t seq, bool ackRequested, uint8_t l4[DMR_TMS_UDP_MAX])
{
	return tmsUdp(l4, tmsText(text, seq, ackRequested, &l4[8]));
}
#endif

// Figure 8.5 response header (G/I and A clear, class / type / status in octet 9); a selective ACK appends one rate 1/2
// block: the 64 flags in octets 0-7 (Figure 8.17), the CRC-32 of those in octets 8-11 as a last block carries it
int dmrDataBuildResponse(uint8_t sap, uint32_t dst, uint32_t src, uint8_t response, const uint8_t flags[8], dmrBurst_t *out)
{
	uint8_t buf[12];

	buf[0] = DMR_DPF_RESPONSE;
	buf[1] = sap << 4;
	putId(&buf[2], dst);
	putId(&buf[5], src);
	buf[8] = (flags != NULL) ? 1 : 0;// blocks to follow
	buf[9] = response;
	dmr_crc16_append(buf, DMR_CRC_MASK_DATA_HDR);
	setBurst(out, DMR_TYPE_DATA_HEADER, buf, 12);
	if (flags == NULL)
	{
		return 1;
	}

	memcpy(buf, flags, 8);
	uint32_t crc = dmrDataCRC32(buf, 8);
	buf[8] = crc & 0xFF;
	buf[9] = (crc >> 8) & 0xFF;
	buf[10] = (crc >> 16) & 0xFF;
	buf[11] = (crc >> 24) & 0xFF;
	setBurst(out + 1, DMR_TYPE_RATE_1_2, buf, 12);
	return 2;
}

int dmrDataBuildResponseAck(uint8_t sap, uint32_t dst, uint32_t src, uint8_t sendSeq, dmrBurst_t *out)
{
	return dmrDataBuildResponse(sap, dst, src, DMR_RESPONSE_ACK(sendSeq), NULL, out);
}

// --- Confirmed data (TS 102 361-1 8.2.2.2, 9.2.1, B.3.10) ---

int dmrDataConfirmedBlockData(uint8_t blockType)
{
	int n = dmrDataBlockLength(blockType);

	return (n > 0) ? (n - 2) : 0;// the serial number and the CRC-9 take two octets
}

int dmrDataConfirmedBlocks(int length, uint8_t blockType)
{
	int blocks = blocksFor(length, dmrDataConfirmedBlockData(blockType));

	return (blocks <= DMR_CONFIRMED_MAX_BLOCKS) ? blocks : 0;
}

static uint16_t crc9Mask(uint8_t blockType)
{
	switch (blockType)
	{
		case DMR_TYPE_RATE_1_2:
			return DMR_CRC9_MASK_RATE_12;
		case DMR_TYPE_RATE_3_4:
			return DMR_CRC9_MASK_RATE_34;
		default:
			return DMR_CRC9_MASK_RATE_1;
	}
}

// x^9 M(x) mod G9(x), G9 = x^9 + x^6 + x^4 + x^3 + 1, M(x) the data bits MSB first then the 7 serial number bits, zero
// initial remainder; plus I9(x) = all ones (B.25)
uint16_t dmrDataCRC9(const uint8_t *data, int length, uint8_t serial)
{
	uint16_t crc = 0;

	for (int i = 0; i < (length * 8) + 7; i++)
	{
		int bit = (i < (length * 8)) ? ((data[i >> 3] >> (7 - (i & 7))) & 1) : ((serial >> (6 - (i - (length * 8)))) & 1);
		int feedback = ((crc >> 8) & 1) ^ bit;

		crc = (crc << 1) & 0x1FF;
		if (feedback)
		{
			crc ^= 0x059;
		}
	}

	return crc ^ 0x1FF;
}

int dmrDataBuildConfirmed(uint8_t sap, uint32_t dst, uint32_t src, const uint8_t *pdu, int length, uint8_t blockType,
						uint8_t ns, bool firstTry, uint64_t blocks, int preambles, dmrBurst_t *out, int maxBursts)
{
	int blockLen = dmrDataBlockLength(blockType);
	int dataLen = blockLen - 2;
	int total = dmrDataConfirmedBlocks(length, blockType);

	if ((blockLen == 0) || (length <= 0) || (total == 0) || ((total * dataLen) > DMR_DATA_MAX_PACKET))
	{
		return 0;
	}

	uint64_t all = (total >= 64) ? ~0ULL : ((1ULL << total) - 1);
	uint64_t send = firstTry ? all : (blocks & all);
	int count = 0;

	for (int k = 0; k < total; k++)
	{
		count += (send >> k) & 1;
	}

	int padOctets = (total * dataLen) - 4 - length;
	int extra = dmrDataPrivacyBursts();
	int bursts = preambles + 1 + extra + count;
	uint8_t buf[DMR_BURST_PAYLOAD_MAX];

	if ((count == 0) || (padOctets > 31) || ((count + extra) > 127) || (bursts > maxBursts))
	{
		return 0;
	}

	for (int i = 0; i < preambles; i++)
	{
		buf[0] = 0x80 | DMR_CSBKO_PREAMBLE;
		buf[1] = 0x00;
		buf[2] = 0x80;// data follows, individual
		buf[3] = bursts - 1 - i;
		putId(&buf[4], dst);
		putId(&buf[7], src);
		dmrDataBuildCSBK(buf, out++);
	}

	// C_HEAD (Table 9.10): individual, response requested, POC, DPF 3; SAP; addresses; F and the blocks in this
	// transmission (the POC stays the first try's, 9.3.22); S clear, N(S), FSN 1000 (a single fragment)
	buf[0] = 0x40 | ((padOctets & 0x10) ? 0x10 : 0x00) | DMR_DPF_CONFIRMED;
	buf[1] = (sap << 4) | (padOctets & 0x0F);
	putId(&buf[2], dst);
	putId(&buf[5], src);
	buf[8] = (firstTry ? 0x80 : 0x00) | (count + extra);// the privacy header (every try) is one of the blocks
	buf[9] = ((ns & 0x07) << 4) | 0x08;
	dmr_crc16_append(buf, DMR_CRC_MASK_DATA_HDR);
	setBurst(out++, DMR_TYPE_DATA_HEADER, buf, 12);

	memmove(txPacket, pdu, length);
	out += txPrivacy(sap, out, txPacket, length);// the CRC-32 and CRC-9s below are over the encrypted octets
	memset(&txPacket[length], 0, padOctets);
	uint32_t crc = dmrDataCRC32(txPacket, length + padOctets);
	uint8_t *crcPos = &txPacket[length + padOctets];
	crcPos[0] = crc & 0xFF;
	crcPos[1] = (crc >> 8) & 0xFF;
	crcPos[2] = (crc >> 16) & 0xFF;
	crcPos[3] = (crc >> 24) & 0xFF;

	uint16_t mask = crc9Mask(blockType);
	for (int k = 0; k < total; k++)
	{
		if (!((send >> k) & 1))
		{
			continue;
		}
		const uint8_t *d = &txPacket[k * dataLen];
		uint16_t crc9 = dmrDataCRC9(d, dataLen, k) ^ mask;

		buf[0] = (k << 1) | ((crc9 >> 8) & 1);// serial number, CRC-9 MSB
		buf[1] = crc9 & 0xFF;
		memcpy(&buf[2], d, dataLen);
		setBurst(out++, blockType, buf, blockLen);
	}

	return bursts;
}

#if CONFIG_DMR_TMS
// As a MOTOTRBO radio and BrandMeister send it (00 03 BF 00 0A for s/n 10): first header 0xBF (0x80 a sequence
// octet follows, 0x20 as in every TMS header, type 0x1F ACK), no address, then the sequence number: its low 5 bits,
// and only when it needs them bits 5-6 in a second octet (extension bit set in the first). Another capture had 0x9F
// (0x20 clear); the decoder takes both
static int tmsAck(uint8_t seq, uint8_t ack[6])
{
	ack[0] = 0x00;
	ack[1] = 0x03;
	ack[2] = 0xBF;
	ack[3] = 0x00;
	ack[4] = seq & 0x1F;
	seq &= 0x7F;
	if (seq > 0x1F)
	{
		ack[1] = 0x04;
		ack[4] |= 0x80;
		ack[5] = seq & 0x60;
		return 6;
	}
	return 5;
}

int dmrDataBuildTMSAck(uint32_t dst, uint32_t src, uint8_t seq, int preambles, dmrBurst_t *out, int maxBursts)
{
	uint8_t ack[6];
	int length = tmsAck(seq, ack);

	return dmrDataBuildUDP(false, dst, src, DMR_UDP_PORT_TMS, DMR_UDP_PORT_TMS, ack, length, DMR_TYPE_RATE_1_2, preambles, out, maxBursts);
}

int dmrDataTMSAckUDP(uint8_t seq, uint8_t l4[DMR_TMS_ACK_UDP_MAX])
{
	return tmsUdp(l4, tmsAck(seq, &l4[8]));
}
#endif

// Defined short data header (DD_HEAD, TS 102 361-1 9.2.12, DPF 13): G/I, A (response requested), the appended
// blocks' high bits and the DPF; SAP 10 (short data) and their low bits; the addresses; the DD format (0x03, ISO
// 8859-1), S (selective ACK, 0) and F (full message, 1); the bit padding of the last block. Then rate 1/2 blocks:
// the text, zero padding, the CRC-32 as in an unconfirmed packet
int dmrDataBuildEtsiText(bool group, uint32_t dst, uint32_t src, const char *text, bool responseRequested,
						int preambles, dmrBurst_t *out, int maxBursts)
{
	const int blockLen = 12;
	// Latin-1 when every character has a byte there, else UTF-16BE (the CJK catalog, an arrow)
	int units = (int)dmrDataTextToUtf16(text, txPacket, DMR_ETSI_TEXT_MAX, false, NULL);
	bool latin1 = true;
	for (int i = 0; i < units; i++)
	{
		latin1 = latin1 && txPacket[2 * i] == 0;
	}
	for (int i = 0; latin1 && i < units; i++)
	{
		txPacket[i] = txPacket[2 * i + 1];
	}
	int length = latin1 ? units : 2 * units;

	int blocks = (length + 4 + blockLen - 1) / blockLen;
	int padOctets = (blocks * blockLen) - 4 - length;
	int bursts = preambles + 1 + blocks;
	uint8_t buf[12];

	if ((length <= 0) || (blocks > 63) || (bursts > maxBursts) || ((blocks * blockLen) > DMR_DATA_MAX_PACKET))
	{
		return 0;
	}

	for (int i = 0; i < preambles; i++)
	{
		buf[0] = 0x80 | DMR_CSBKO_PREAMBLE;// Last Block
		buf[1] = 0x00;// FID
		buf[2] = 0x80 | (group ? 0x40 : 0x00);// Data follows, G/I
		buf[3] = bursts - 1 - i;// CSBK blocks to follow
		putId(&buf[4], dst);
		putId(&buf[7], src);
		dmrDataBuildCSBK(buf, out++);
	}

	buf[0] = (group ? 0x80 : 0x00) | ((responseRequested && !group) ? 0x40 : 0x00) | (((blocks >> 4) & 0x03) << 4) |
			 DMR_DPF_DEFINED_SHORT;
	buf[1] = (DMR_SAP_SHORT_DATA << 4) | (blocks & 0x0F);
	putId(&buf[2], dst);
	putId(&buf[5], src);
	buf[8] = ((latin1 ? DMR_DD_ISO8859_1 : DMR_DD_UTF16BE) << 2) | 0x01;// S 0, F 1
	buf[9] = padOctets * 8;
	dmr_crc16_append(buf, DMR_CRC_MASK_DATA_HDR);
	setBurst(out++, DMR_TYPE_DATA_HEADER, buf, 12);

	memset(&txPacket[length], 0, padOctets);
	uint32_t crc = dmrDataCRC32(txPacket, length + padOctets);
	uint8_t *crcPos = &txPacket[length + padOctets];
	crcPos[0] = crc & 0xFF;
	crcPos[1] = (crc >> 8) & 0xFF;
	crcPos[2] = (crc >> 16) & 0xFF;
	crcPos[3] = (crc >> 24) & 0xFF;

	for (int i = 0; i < blocks; i++)
	{
		setBurst(out++, DMR_TYPE_RATE_1_2, &txPacket[i * blockLen], blockLen);
	}

	return bursts;
}

// ETSI IP text (TS 102 361-3 V1.3.1 5.7.1): the text as UTF-16BE (plane 0, one code unit per character, no byte
// order mark, no terminator) in a UDP datagram from and to port 5016, with the full IPv4 / UDP
// header (SAP 4, as every receiver of the IP bearer reads it; the compressed header of 5.6 is optional)
// The radio's text is Latin-1, font.h's glyph bytes (0x80-0x88) and, with a CJK catalog, three-byte UTF-8 sequences
// (read as core/ui/gfx.c gfx_utf8_next draws them): one character as its UTF-16 code unit, *len the bytes it took
uint16_t dmrDataTextUnit(const char *text, size_t *len)
{
	static const uint16_t glyphs[] = { 0x2026, 0x00B7, 0x2192, 0x00B0, '?', '?', '?', 0x2191, 0x2193 };
	const uint8_t *b = (const uint8_t *)text;
	*len = 1;
	if (CONFIG_LANG_ZH && (b[0] & 0xF0) == 0xE0 && (b[1] & 0xC0) == 0x80 && (b[2] & 0xC0) == 0x80)
	{
		uint16_t cp = (uint16_t)(((b[0] & 0x0Fu) << 12) | ((b[1] & 0x3Fu) << 6) | (b[2] & 0x3Fu));
		if (cp >= 0x800)
		{
			*len = 3;
			return cp;
		}
	}
	if (b[0] >= 0x80 && b[0] < 0x80 + sizeof(glyphs) / sizeof(glyphs[0]))
	{
		return glyphs[b[0] - 0x80];
	}
	return (b[0] >= 0x80 && b[0] < 0xA0) ? '?' : b[0];
}

size_t dmrDataTextToUtf16(const char *text, uint8_t *out, size_t maxUnits, bool littleEndian, bool *whole)
{
	size_t n = 0;
	while (*text != '\0' && n < maxUnits)
	{
		size_t len;
		uint16_t u = dmrDataTextUnit(text, &len);
		out[2 * n + (littleEndian ? 1 : 0)] = (uint8_t)(u >> 8);
		out[2 * n + (littleEndian ? 0 : 1)] = (uint8_t)u;
		text += len;
		n++;
	}
	if (whole != NULL)
	{
		*whole = *text == '\0';
	}
	return n;
}

int dmrDataIPTextUDP(const char *text, uint8_t l4[DMR_ETSI_TEXT_UDP_MAX])
{
	int n = (int)dmrDataTextToUtf16(text, &l4[8], DMR_ETSI_TEXT_MAX, false, NULL);
	if (n == 0)
	{
		return 0;
	}
	putU16(&l4[0], DMR_UDP_PORT_ETSI_TEXT);
	putU16(&l4[2], DMR_UDP_PORT_ETSI_TEXT);
	putU16(&l4[4], 8 + (2 * n));
	putU16(&l4[6], 0);// computed with the IPv4 header
	return 8 + (2 * n);
}

int dmrDataBuildIPText(bool group, uint32_t dst, uint32_t src, const char *text, uint8_t blockType, int preambles,
						dmrBurst_t *out, int maxBursts)
{
	uint8_t l4[DMR_ETSI_TEXT_UDP_MAX];
	const uint8_t *pdu;
	uint8_t sap;
	int length = dmrDataIPTextUDP(text, l4);
	// Always the full header, whatever the compression setting (docs/spec/dmr-data.md 5.3)
	int n = (length > 0) ? dmrDataEncodeIP(group, dst, src, dmrDataIdAddress(group, dst), dmrDataIdAddress(false, src),
											DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, length, false, dmrDataNextIpId(),
											&pdu, &sap) : 0;

	if (n <= 0)
	{
		return 0;
	}
	int full = dmrDataIpFullLength(sap, pdu, n);
	int bursts = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, group, dst, src, pdu, n, blockType, preambles, out, maxBursts);
	if (bursts > 0)
	{
		dmrDataCountIpTx(sap, full, n, blockType, false);
	}
	return bursts;
}

// A Unicode code point as Latin-1, '?' outside it; control characters are dropped (0). The C1 controls and DEL
// (0x7F-0x9F) too: they are no letter, and in the UI's text the bytes 0x80-0x86 are its own glyphs and icons
// (core/ui/font.h), so a sender's U+0082 would have drawn an arrow
static char latin1(uint32_t cp)
{
	if ((cp < 0x20) || ((cp >= 0x7F) && (cp < 0xA0)))
	{
		return 0;
	}
	return (cp <= 0xFF) ? (char)cp : '?';
}

static void textPut(char *text, int textSize, int *n, char c)
{
	if ((c != 0) && (*n < (textSize - 1)))
	{
		text[(*n)++] = c;
	}
}

// UTF-16 code units from big or little endian octet pairs; a surrogate pair is one character
static void decodeUTF16(const uint8_t *d, int length, bool bigEndian, char *text, int textSize, int *n)
{
	for (int i = 0; (i + 1) < length; i += 2)
	{
		uint16_t u = bigEndian ? ((d[i] << 8) | d[i + 1]) : ((d[i + 1] << 8) | d[i]);

		if (u == 0)
		{
			break;// padding
		}
		if ((u >= 0xD800) && (u <= 0xDBFF))
		{
			i += 2;// the low surrogate follows
			textPut(text, textSize, n, '?');
			continue;
		}
		textPut(text, textSize, n, latin1(u));
	}
}

static void decodeUTF8(const uint8_t *d, int length, char *text, int textSize, int *n)
{
	for (int i = 0; i < length; i++)
	{
		uint8_t c = d[i];

		if (c == 0)
		{
			break;
		}
		if (c < 0x80)
		{
			textPut(text, textSize, n, latin1(c));
		}
		else if (((c & 0xE0) == 0xC0) && ((i + 1) < length))
		{
			textPut(text, textSize, n, latin1(((uint32_t)(c & 0x1F) << 6) | (d[i + 1] & 0x3F)));
			i++;
		}
		else if ((c & 0xC0) != 0x80)
		{
			textPut(text, textSize, n, '?');// three or four octets: outside Latin-1
			i += ((c & 0xF0) == 0xE0) ? 2 : 3;
		}
	}
}

// Characters of 7 bits packed MSB first, bits bits in all
static void decode7bit(const uint8_t *d, int bits, char *text, int textSize, int *n)
{
	for (int pos = 0; (pos + 7) <= bits; pos += 7)
	{
		uint8_t c = 0;

		for (int b = 0; b < 7; b++)
		{
			int bit = pos + b;

			c = (c << 1) | ((d[bit >> 3] >> (7 - (bit & 7))) & 1);
		}
		if (c == 0)
		{
			break;
		}
		textPut(text, textSize, n, latin1(c));
	}
}

bool dmrDataDecodeEtsiText(const dmrDataPacket_t *packet, char *text, int textSize)
{
	const uint8_t *d = packet->data;
	int length;
	int n = 0;
	uint8_t format = packet->ddFormat;

	if (textSize <= 0)
	{
		return false;
	}

	if (packet->dpf == DMR_DPF_DEFINED_SHORT)
	{
		length = packet->length;// the padding octets are gone already; bit padding below an octet only for 7-bit
		if (format == DMR_DD_7BIT)
		{
			decode7bit(d, (length * 8) - (packet->padBits & 7), text, textSize, &n);
		}
		else if ((format >= DMR_DD_ISO8859_1) && (format <= DMR_DD_ISO8859_LAST))
		{
			for (int i = 0; (i < length) && (d[i] != 0); i++)
			{
				// ISO 8859-1 is Latin-1 itself; the other parts share only ASCII with it
				textPut(text, textSize, &n, ((d[i] < 0x80) || (format == DMR_DD_ISO8859_1)) ? latin1(d[i]) : '?');
			}
		}
		else if (format == DMR_DD_UTF8)
		{
			decodeUTF8(d, length, text, textSize, &n);
		}
		else if ((format == DMR_DD_UTF16) || (format == DMR_DD_UTF16BE) || (format == DMR_DD_UTF16LE))
		{
			bool bigEndian = (format != DMR_DD_UTF16LE);

			if ((format == DMR_DD_UTF16) && (length >= 2) && (((d[0] == 0xFF) && (d[1] == 0xFE)) || ((d[0] == 0xFE) && (d[1] == 0xFF))))
			{
				bigEndian = (d[0] == 0xFE);
				d += 2;
				length -= 2;
			}
			decodeUTF16(d, length, bigEndian, text, textSize, &n);
		}
		else
		{
			return false;
		}
	}
	else if (packet->dpf == DMR_DPF_UDT)
	{
		// The appended blocks end with their CRC-CCITT; the pad nibbles come before it
		length = packet->length - 2;
		if ((length <= 0) || !fec_crc_ok(d, (uint16_t)length, 0))
		{
			return false;
		}
		return dmrDataDecodeUdtText(format, d, (length * 8) - packet->padBits, text, textSize);
	}
	else
	{
		return false;
	}

	text[n] = '\0';
	return true;
}

bool dmrDataDecodeUdtText(uint8_t format, const uint8_t *d, int bits, char *text, int textSize)
{
	int n = 0;

	if ((textSize <= 0) || (bits < 0))
	{
		return false;
	}
	if (format == DMR_UDT_FORMAT_ISO7)
	{
		decode7bit(d, bits, text, textSize, &n);
	}
	else if (format == DMR_UDT_FORMAT_ISO8)
	{
		for (int i = 0; (i < (bits / 8)) && (d[i] != 0); i++)
		{
			textPut(text, textSize, &n, latin1(d[i]));
		}
	}
	else if (format == DMR_UDT_FORMAT_UTF16BE)
	{
		decodeUTF16(d, bits / 8, true, text, textSize, &n);
	}
	else
	{
		return false;
	}
	text[n] = '\0';
	return true;
}

bool dmrDataDecodeIPText(const uint8_t *payload, int length, char *text, int textSize)
{
	int n = 0;
	bool bigEndian = true;

	if ((textSize <= 0) || (length < 2))
	{
		return false;
	}
	// UTF-16BE is the format; a byte order mark some senders put first is honored
	if (((payload[0] == 0xFE) && (payload[1] == 0xFF)) || ((payload[0] == 0xFF) && (payload[1] == 0xFE)))
	{
		bigEndian = (payload[0] == 0xFE);
		payload += 2;
		length -= 2;
	}
	decodeUTF16(payload, length, bigEndian, text, textSize, &n);
	text[n] = '\0';
	return n > 0;
}

void dmrDataRxReset(void)
{
	rxCollecting = false;
}

// A confirmed packet being received, or held for its selective retry (the blocks stay in dmrDataRxPacket.data, at
// their serial number's place). Another packet's header ends it
static struct
{
	bool held;
	bool retry;							// this transmission is a selective retry of the held packet
	bool unmatched;						// F clear but nothing held to match: a retry of a packet we lost
	uint32_t src, dst;
	uint8_t sap, ns, total, padOctets, dataType;
	uint8_t arrived;					// data blocks in this transmission so far
	bool arrivedGood;					// a good one among them
	bool ignored;						// and some at a rate that isn't the packet's
	uint8_t failures;					// CRC-32 failures of the held packet so far
	uint64_t good;						// blocks received good (CRC-9, or the flag of a modem that clears it)
	uint64_t filled;					// blocks with data in place (a bad CRC-9 on the first try is kept: the CRC-32 decides)
	dmrDataPrivacyHeader_t privacy;		// the first try's privacy header (a retry's says the same)
} cnf;
static uint32_t crc9Mismatches;

static uint64_t cnfAll(void)
{
	return (cnf.total >= 64) ? ~0ULL : ((1ULL << cnf.total) - 1);
}

static void confirmedHeader(const dmrDataPacket_t *p)
{
	bool match = !p->firstTry && cnf.held && (cnf.src == p->src) && (cnf.dst == p->dst) && (cnf.sap == p->sap) &&
					(cnf.ns == p->sendSeq) && (cnf.padOctets == p->padOctets);
	bool retry = match && (cnf.good != 0);// with no good block held every block is sent again: as a first try

	if (match && !retry && cnf.privacy.present && (p->blocksToFollow == (cnf.total + 1)))
	{
		cnf.filled = 0;// the first try's privacy header is kept: this transmission's may be lost
		cnf.failures = 0;
	}
	else if (!retry)
	{
		// A first try, or a whole packet sent again (F clear without one held): its blocks come in order
		cnf.src = p->src;
		cnf.dst = p->dst;
		cnf.sap = p->sap;
		cnf.ns = p->sendSeq;
		cnf.total = p->blocksToFollow;
		cnf.padOctets = p->padOctets;
		cnf.good = 0;
		cnf.filled = 0;
		cnf.failures = 0;
		memset(&cnf.privacy, 0, sizeof(cnf.privacy));
	}
	cnf.held = true;
	cnf.retry = retry;
	cnf.unmatched = !p->firstTry && !match;
	cnf.arrived = 0;
	cnf.arrivedGood = false;
	cnf.ignored = false;
}

// The blocks so far: the CRC-32 decides once every place holds a block (our CRC-9 isn't trusted over it); a failure
// with bad or missing blocks asks for those, with every block good it is a NACK
static dmrDataRxResult_t confirmedFinish(dmrDataPacket_t *p)
{
	int dataLen = dmrDataConfirmedBlockData(cnf.dataType);
	int bytes = cnf.total * dataLen;

	if ((cnf.filled == cnfAll()) && (bytes >= (4 + cnf.padOctets)))
	{
		const uint8_t *c = &p->data[bytes - 4];
		uint32_t rxCrc = c[0] | (c[1] << 8) | (c[2] << 16) | ((uint32_t)c[3] << 24);

		if (dmrDataCRC32(p->data, bytes - 4) == rxCrc)
		{
			if ((cnf.good != cnfAll()) && !CLEARED_BITS)
			{
				crc9Mismatches++;
			}
			cnf.held = false;
			p->length = bytes - 4 - cnf.padOctets;
			p->padOctets = cnf.padOctets;
			p->blocksToFollow = cnf.total;
			p->dataType = cnf.dataType;
			p->privacy = cnf.privacy;
			rxDecrypt(p);
			return DMR_DATA_RX_PACKET;
		}
		if (CLEARED_BITS && cnf.arrived && (++cnf.failures > 2))
		{
			cnf.held = false;// that modem flags good blocks: one it took for good may be the bad one
			return DMR_DATA_RX_NACK;
		}
	}
	if (cnf.good == cnfAll())
	{
		cnf.held = false;
		return DMR_DATA_RX_NACK;
	}
	if (cnf.ignored && ((cnf.good == 0) || !cnf.arrivedGood))
	{
		// Too long for us at its rate: no answer. Blocks at another rate and no good one at the held rate: a held one was
		// noise, or this is another packet, whose sender a selective ACK would mislead. A NACK has it sent whole
		cnf.held = false;
		return (cnf.good == 0) ? DMR_DATA_RX_ERROR : DMR_DATA_RX_NACK;
	}
	if (cnf.unmatched)
	{
		// Its serial numbers needn't be ours to place: a NACK has the sender send the whole packet again
		cnf.held = false;
		return DMR_DATA_RX_NACK;
	}
	if (!CLEARED_BITS)
	{
		cnf.filled = cnf.good;// the bad ones are replaced by the retry
	}
	return DMR_DATA_RX_RETRY;
}

static dmrDataRxResult_t confirmedBlock(dmrDataPacket_t *p, const dmrBurst_t *burst)
{
	int dataLen = burst->length - 2;

	if ((dataLen <= 0) || (dataLen != dmrDataConfirmedBlockData(burst->dataType)) || (cnf.total == 0) ||
			(cnf.total > DMR_CONFIRMED_MAX_BLOCKS))
	{
		rxCollecting = false;
		cnf.held = false;
		return DMR_DATA_RX_ERROR;
	}
	// Another rate than the good blocks', or one the packet can't have: noise read as a block. What is missing is
	// asked for
	if ((cnf.good && (burst->dataType != cnf.dataType)) || ((cnf.total * dataLen) > DMR_DATA_MAX_PACKET))
	{
		cnf.ignored = true;
		return DMR_DATA_RX_NONE;
	}
	if (burst->dataType != cnf.dataType)
	{
		rxBlocksReceived -= cnf.arrived;// only bad blocks, at another rate: noise
		cnf.arrived = 0;
		cnf.filled = 0;
	}
	cnf.dataType = burst->dataType;
	p->dataType = burst->dataType;

	uint8_t serial = burst->payload[0] >> 1;
	uint16_t rxCrc9 = ((burst->payload[0] & 1) << 8) | burst->payload[1];
	// A modem that clears the CRC-9 (clearedBitsOn) keeps the serial number and flags a block that failed its FEC
	bool ok = CLEARED_BITS ? ((burst->flags & DMR_BURST_FLAG_RX_CRC_ERROR) == 0) :
			((dmrDataCRC9(&burst->payload[2], dataLen, serial) ^ crc9Mask(burst->dataType)) == rxCrc9);
	if (CLEARED_BITS && cnf.retry && (serial >= cnf.total))
	{
		return DMR_DATA_RX_NONE;// noise at the packet's rate: the block asked for may still come
	}

	// A bad block can't be trusted for its serial number either: in a first try (blocks in order) it goes where it
	// arrived, in a selective retry it is dropped. That modem flags good blocks too, so a flagged one goes to its
	// serial number, where the next one for it replaces it, and the CRC-32 decides
	int place = (ok || CLEARED_BITS) ? serial : (cnf.retry ? -1 : cnf.arrived);

	cnf.arrived++;
	cnf.arrivedGood |= ok;
	if ((place >= 0) && (place < cnf.total) && !((cnf.good >> place) & 1))
	{
		memcpy(&p->data[place * dataLen], &burst->payload[2], dataLen);
		cnf.filled |= 1ULL << place;
		if (ok)
		{
			cnf.good |= 1ULL << place;
		}
	}

	if (++rxBlocksReceived < p->blocksToFollow)
	{
		return DMR_DATA_RX_NONE;
	}
	rxCollecting = false;
	return confirmedFinish(p);
}

void dmrDataRxRetryFlags(uint8_t flags[8])
{
	uint64_t f = cnf.good | ~cnfAll();

	for (int i = 0; i < 8; i++)
	{
		flags[i] = (f >> (8 * i)) & 0xFF;
	}
}

bool dmrDataRxConfirmedActive(void)
{
	return rxCollecting && (dmrDataRxPacket.dpf == DMR_DPF_CONFIRMED);
}

dmrDataRxResult_t dmrDataRxConfirmedEnd(void)
{
	if (!dmrDataRxConfirmedActive())
	{
		return DMR_DATA_RX_NONE;
	}
	rxCollecting = false;
	return ((cnf.dataType != 0) || cnf.ignored) ? confirmedFinish(&dmrDataRxPacket) : DMR_DATA_RX_RETRY;
}

uint32_t dmrDataRxCrc9Mismatches(void)
{
	return crc9Mismatches;
}

// A modem that takes every block after a header with A set (response requested) for a confirmed one clears the 9
// bits a confirmed block's CRC-9 sits in: octet 0 bit 0 and octet 1 (docs/spec/modem-sct.md 6). In an unconfirmed or
// short data packet those are user data, so its CRC-32 fails. The CRC-32 is affine in the data, so with at most 3 rate
// 1/2 blocks (27 unknown bits against its 32) the bits can be solved: Gaussian elimination over GF(2), one row a CRC
// bit, one column an unknown bit (bit 31 the syndrome). Kept only when the solution is unique, which also leaves 5
// equations as a check against a packet damaged some other way.
#define CLEARED_MAX_BLOCKS	3
// Not inlined: its rows stay off the receive path's stack, where it is a leaf called only on a CRC-32 failure
__attribute__((noinline)) static bool clearedBitsRepair(uint8_t *d, int blocks, int dataBytes, uint32_t rxCrc)
{
	int n = blocks * 9;

	if ((blocks > CLEARED_MAX_BLOCKS) || ((blocks * 12) < (dataBytes + 4)))
	{
		return false;
	}
	for (int b = 0; b < blocks; b++)
	{
		if (((d[b * 12] & 0x01) != 0) || (d[b * 12 + 1] != 0))
		{
			return false;// not cleared: something else broke the CRC-32
		}
	}

	uint32_t rows[32] = { 0 };
	uint32_t base = dmrDataCRC32(d, dataBytes);
	uint32_t syn = base ^ rxCrc;

	for (int k = 0; k < n; k++)
	{
		uint8_t *o = &d[(k / 9) * 12 + ((k % 9) ? 1 : 0)];
		uint8_t bit = (k % 9) ? (uint8_t)(1u << ((k % 9) - 1)) : 0x01;

		*o ^= bit;
		uint32_t col = dmrDataCRC32(d, dataBytes) ^ base;
		*o ^= bit;
		for (int r = 0; r < 32; r++)
		{
			rows[r] |= ((col >> r) & 1u) << k;
		}
	}
	for (int r = 0; r < 32; r++)
	{
		rows[r] |= ((syn >> r) & 1u) << 31;
	}

	// Reduced row echelon form: column k's pivot ends in row k
	for (int k = 0; k < n; k++)
	{
		int r = k;

		while ((r < 32) && !((rows[r] >> k) & 1u))
		{
			r++;
		}
		if (r == 32)
		{
			return false;// not unique
		}
		uint32_t t = rows[r];

		rows[r] = rows[k];
		rows[k] = t;
		for (int i = 0; i < 32; i++)
		{
			if ((i != k) && ((rows[i] >> k) & 1u))
			{
				rows[i] ^= t;
			}
		}
	}
	for (int r = n; r < 32; r++)
	{
		if (rows[r] != 0)
		{
			return false;// the spare equations disagree
		}
	}
	for (int k = 0; k < n; k++)
	{
		if (rows[k] >> 31)
		{
			d[(k / 9) * 12 + ((k % 9) ? 1 : 0)] ^= (k % 9) ? (uint8_t)(1u << ((k % 9) - 1)) : 0x01;
		}
	}
	return dmrDataCRC32(d, dataBytes) == rxCrc;
}

static bool parseHeader(const uint8_t *h, dmrDataPacket_t *p)
{
	p->dpf = h[0] & 0x0F;
	p->sap = h[1] >> 4;
	p->group = (h[0] & 0x80) != 0;
	p->responseRequested = (h[0] & 0x40) != 0;
	p->dst = getId(&h[2]);
	p->src = getId(&h[5]);
	p->length = 0;
	p->sendSeq = 0;
	p->ddFormat = 0;
	p->padBits = 0;
	p->response = 0;
	p->firstTry = false;
	p->dataType = 0;
	memset(&p->privacy, 0, sizeof(p->privacy));
	p->decrypted = false;

	switch (p->dpf)
	{
		case DMR_DPF_UNCONFIRMED:
		case DMR_DPF_CONFIRMED:
			p->blocksToFollow = h[8] & 0x7F;
			p->padOctets = ((h[0] & 0x10) ? 0x10 : 0x00) | (h[1] & 0x0F);
			p->sendSeq = (h[9] >> 4) & 0x07;
			p->firstTry = (h[8] & 0x80) != 0;
			break;
		case DMR_DPF_DEFINED_SHORT:
		case DMR_DPF_RAW_SHORT:
			// Appended blocks are split over octets 0 and 1, octet 9 holds the bit padding
			p->blocksToFollow = (((h[0] >> 4) & 0x03) << 4) | (h[1] & 0x0F);
			p->padOctets = h[9] / 8;
			p->padBits = h[9];
			p->ddFormat = (p->dpf == DMR_DPF_DEFINED_SHORT) ? (h[8] >> 2) : 0;
			break;
		case DMR_DPF_RESPONSE:
			p->blocksToFollow = h[8] & 0x7F;
			p->padOctets = 0;
			p->response = h[9];
			break;
		case DMR_DPF_UDT:
			p->blocksToFollow = (h[8] & 0x03) + 1;// appended blocks are stored minus one
			p->padOctets = 0;
			p->ddFormat = h[1] & 0x0F;// the UDT format
			p->padBits = (h[8] >> 3) * 4;// pad nibbles
			break;
		default:
			return false;
	}

	return true;
}

dmrDataRxResult_t dmrDataRxBurst(const dmrBurst_t *burst)
{
	dmrDataPacket_t *p = &dmrDataRxPacket;

	switch (burst->dataType)
	{
		case DMR_TYPE_CSBK:
			if (!dmr_crc16_ok(burst->payload, DMR_CRC_MASK_CSBK))
			{
				return DMR_DATA_RX_ERROR;
			}
			return ((burst->payload[0] & 0x3F) == DMR_CSBKO_PREAMBLE) ? DMR_DATA_RX_NONE : DMR_DATA_RX_CSBK;

		case DMR_TYPE_DATA_HEADER:
			// A proprietary second header (DPF 15) after the first: SAP 9 in the first header announces it, but a privacy
			// header may follow a first header with the user data's SAP. It counts as one of the blocks to follow
			if (rxCollecting && (rxBlocksReceived == 0) &&
					((p->sap == DMR_SAP_PROPRIETARY) || ((burst->payload[0] & 0x0F) == DMR_DPF_PROPRIETARY)))
			{
				bool crcOk = dmr_crc16_ok(burst->payload, DMR_CRC_MASK_DATA_HDR);
				dmrDataPrivacyHeader_t ph;
				bool known = cnf.retry || cnf.privacy.present;// a confirmed packet's, from an earlier try

				// A second header sent again says what the first try's did (kept): a bad CRC there costs nothing,
				// while dropping it would drop the blocks held from the first try
				if (!crcOk && !((p->dpf == DMR_DPF_CONFIRMED) && known))
				{
					rxCollecting = false;
					cnf.held = false;
					return DMR_DATA_RX_ERROR;
				}
				parsePrivacyHeader(crcOk ? burst->payload : NULL, &ph);
				if (ph.present && (p->sap == DMR_SAP_PROPRIETARY) && (ph.sap != DMR_SAP_PROPRIETARY))
				{
					p->sap = ph.sap;// the user data's SAP is in the second header
				}
				if (p->dpf == DMR_DPF_CONFIRMED)
				{
					if (!cnf.retry && crcOk)
					{
						cnf.privacy = ph;
					}
				}
				else
				{
					p->privacy = ph;
				}
				if ((p->dpf == DMR_DPF_CONFIRMED) && !known && (cnf.total > 0))
				{
					cnf.total--;// the second header is one of the blocks to follow
				}
				if (++rxBlocksReceived >= p->blocksToFollow)
				{
					rxCollecting = false;
				}
				return DMR_DATA_RX_NONE;
			}

			rxCollecting = false;
			if (!dmr_crc16_ok(burst->payload, DMR_CRC_MASK_DATA_HDR) || !parseHeader(burst->payload, p))
			{
				return DMR_DATA_RX_ERROR;
			}

			if (p->blocksToFollow == 0)
			{
				p->dataType = DMR_TYPE_DATA_HEADER;
				return DMR_DATA_RX_PACKET;
			}
			if (p->dpf == DMR_DPF_CONFIRMED)
			{
				confirmedHeader(p);
			}
			else
			{
				cnf.held = false;// its blocks overwrite the held ones
			}
			rxCollecting = true;
			rxBlocksReceived = 0;
			rxBytes = 0;
			return DMR_DATA_RX_NONE;

		case DMR_TYPE_RATE_1_2:
		case DMR_TYPE_RATE_3_4:
		case DMR_TYPE_RATE_1:
			{
				if (!rxCollecting)
				{
					return DMR_DATA_RX_NONE;
				}
				if (p->dpf == DMR_DPF_CONFIRMED)
				{
					return confirmedBlock(p, burst);
				}
				if ((p->dataType != 0) && (burst->dataType != p->dataType))
				{
					rxCollecting = false;
					return DMR_DATA_RX_ERROR;
				}
				p->dataType = burst->dataType;
				// C_RDATA uses the Rate 1/2 continuation data type (TS 102 361-1 8.2.2.3 and 9.2.5).
				if ((p->dpf == DMR_DPF_RESPONSE) && (burst->dataType != DMR_TYPE_RATE_1_2))
				{
					rxCollecting = false;
					return DMR_DATA_RX_ERROR;
				}

				int len = burst->length;

				if ((len <= 0) || ((rxBytes + len) > DMR_DATA_MAX_PACKET))
				{
					rxCollecting = false;
					return DMR_DATA_RX_ERROR;
				}

				memcpy(&p->data[rxBytes], burst->payload, len);
				rxBytes += len;
				p->dataType = burst->dataType;

				if (++rxBlocksReceived < p->blocksToFollow)
				{
					return DMR_DATA_RX_NONE;
				}

				rxCollecting = false;

				if (p->dpf == DMR_DPF_UDT)
				{
					// UDT blocks end with a CRC-CCITT, leave the decoding to the user
					p->length = rxBytes;
					return DMR_DATA_RX_PACKET;
				}

				if ((rxBytes < 4) || ((rxBytes - 4) < p->padOctets))
				{
					return DMR_DATA_RX_ERROR;
				}

				const uint8_t *c = &p->data[rxBytes - 4];
				uint32_t rxCrc = c[0] | (c[1] << 8) | (c[2] << 16) | ((uint32_t)c[3] << 24);

				if ((dmrDataCRC32(p->data, rxBytes - 4) != rxCrc) &&
						!(CLEARED_BITS && p->responseRequested && (p->dataType == DMR_TYPE_RATE_1_2) &&
						  ((rxBytes % 12) == 0) && clearedBitsRepair(p->data, rxBytes / 12, rxBytes - 4, rxCrc)))
				{
					return DMR_DATA_RX_ERROR;
				}

				p->length = rxBytes - 4 - p->padOctets;
				rxDecrypt(p);
				return DMR_DATA_RX_PACKET;
			}

		default:
			return DMR_DATA_RX_NONE;
	}
}

static uint16_t compressedPort(uint8_t portId, const uint8_t **ptr)
{
	if (portId == 0)
	{
		uint16_t port = getU16(*ptr);

		*ptr += 2;
		return port;
	}
	for (unsigned i = 0; i < sizeof(udpcPorts) / sizeof(udpcPorts[0]); i++)
	{
		if (udpcPorts[i].id == portId)
		{
			return udpcPorts[i].port;
		}
	}
	return 0x8000 | portId;// Unknown, but still reported to the caller
}

static bool isWellKnownPort(uint16_t port)
{
	return (port == DMR_UDP_PORT_LRRP) || (port == DMR_UDP_PORT_ARS) || (port == DMR_UDP_PORT_TMS);
}

// Layer 4 of an IP based (SAP 4) packet, not a fragment
bool dmrDataGetIP(const dmrDataPacket_t *packet, dmrDataIP_t *ip)
{
	const uint8_t *d = packet->data;
	int len = packet->length;

	if ((packet->sap != DMR_SAP_IP) || (len < 20) || ((d[0] >> 4) != 4))
	{
		return false;
	}

	int ihl = (d[0] & 0x0F) * 4;
	int total = (d[2] << 8) | d[3];

	if ((ihl < 20) || (total < ihl) || (len < ihl) || ((((d[6] << 8) | d[7]) & 0x3FFF) != 0))
	{
		return false;// bad header, or a fragment
	}

	ip->protocol = d[9];
	ip->srcIp = getU32(&d[12]);
	ip->dstIp = getU32(&d[16]);
	ip->ttl = d[8];
	ip->payload = &d[ihl];
	ip->length = ((total < len) ? total : len) - ihl;// the blocks may be padded
	return true;
}

// UDP datagram of an IP based (SAP 4) or compressed UDP/IP (SAP 3) packet
bool dmrDataGetUDP(const dmrDataPacket_t *packet, dmrDataUDP_t *udp)
{
	const uint8_t *d = packet->data;
	int len = packet->length;

	if (packet->sap == DMR_SAP_IP)
	{
		int ihl = (d[0] & 0x0F) * 4;

		// (an IHL under 5 isn't IPv4, and a fragment isn't the whole datagram: as dmrDataGetIP)
		if ((len < 28) || ((d[0] >> 4) != 4) || (ihl < 20) || (d[9] != 17) || (len < (ihl + 8)) ||
				((((d[6] << 8) | d[7]) & 0x3FFF) != 0))
		{
			return false;
		}

		int udpLen = (d[ihl + 4] << 8) | d[ihl + 5];

		udp->srcPort = (d[ihl] << 8) | d[ihl + 1];
		udp->dstPort = (d[ihl + 2] << 8) | d[ihl + 3];
		udp->srcIp = getU32(&d[12]);
		udp->dstIp = getU32(&d[16]);
		udp->ttl = d[8];
		udp->payload = &d[ihl + 8];
		udp->length = len - ihl - 8;
		if ((udpLen >= 8) && ((udpLen - 8) < udp->length))
		{
			udp->length = udpLen - 8;
		}
	}
	else if (packet->sap == DMR_SAP_UDPIP_COMPRESSION)
	{
		// Opcode 00 (the MSBs of octets 3 and 4) is the only format defined (Table 7.19)
		if ((len < 5) || ((d[3] | d[4]) & 0x80))
		{
			return false;
		}

		const uint8_t *ptr = &d[5];
		udp->srcPort = compressedPort(d[3] & 0x7F, &ptr);
		udp->dstPort = compressedPort(d[4] & 0x7F, &ptr);
		// No addresses in the header: the source and destination IDs' (TS 102 361-3 7.2), in the radio network
		// (SAID 0, DAID 0 or 2) or, ID 1, a radio's peripheral network (the host behind it). Other IDs are reserved
		udp->srcIp = ((d[2] >> 4) == DMR_UDPC_ID_PERIPHERAL) ? dmrDataPeripheralAddress(packet->src) :
						dmrDataIdAddress(false, packet->src);
		udp->dstIp = (((d[2] & 0x0F) == DMR_UDPC_ID_PERIPHERAL) && !packet->group) ?
						dmrDataPeripheralAddress(packet->dst) : dmrDataIdAddress(packet->group, packet->dst);
		udp->ttl = ipTtl(packet->group, DMR_IP_TTL_DEFAULT);
		udp->payload = ptr;
		udp->length = len - (ptr - d);
		if (udp->length < 0)
		{
			return false;
		}
	}
	else
	{
		return false;
	}

	udp->appPort = (!isWellKnownPort(udp->dstPort) && isWellKnownPort(udp->srcPort)) ? udp->srcPort : udp->dstPort;
	return true;
}

#if CONFIG_DMR_TMS
bool dmrDataDecodeTMS(const uint8_t *payload, int length, dmrDataTMS_t *tms)
{
	if (length < 4)
	{
		return false;
	}

	uint8_t h = payload[2];
	int end = ((payload[0] << 8) | payload[1]) + 2;
	int idx = 4 + payload[3];// skip the address

	if (end > length)
	{
		end = length;
	}

	tms->ackRequested = (h & 0x40) != 0;
	tms->isAck = (h & 0x1F) == 0x1F;
	tms->seq = 0;
	tms->text[0] = 0;

	// Sequence number: its low 5 bits, then (extension bit set) bits 5-6 in the octet that also has the encoding
	if ((h & 0x80) && (idx < end))
	{
		tms->seq = payload[idx] & 0x1F;
		if ((payload[idx] & 0x80) && ((idx + 1) < end))
		{
			tms->seq |= payload[idx + 1] & 0x60;
		}
	}

	if (tms->isAck)
	{
		return true;
	}

	if ((h & 0x10) || (h & 0x0F))
	{
		return false;// control PDU, not a simple text message
	}

	if (h & 0x80)
	{
		// skip the sequence number and encoding octets, each with an extension bit
		while (idx < end)
		{
			if ((payload[idx++] & 0x80) == 0)
			{
				break;
			}
		}
	}

	int n = 0;
	for (; ((idx + 1) < end) && (n < (int)(sizeof(tms->text) - 1)); idx += 2)
	{
		uint16_t c = payload[idx] | (payload[idx + 1] << 8);

		if (c == 0)
		{
			break;
		}

		if ((c == '\r') || (c == '\n'))
		{
			if (n == 0)
			{
				continue;// some radios start the text with CR LF
			}
			c = ' ';
		}

		// Drop the control characters (C0, DEL and the C1 range) the same way the ETSI and UTF-16 paths do: the UI
		// font takes 0x80-0x9F as its own glyphs, so a sender's U+0082 would otherwise draw an arrow. latin1() sits
		// outside this CONFIG_DMR_TMS block, maps a code point to Latin-1, and returns 0 for a control to be dropped.
		char ch = latin1(c);
		if (ch != 0)
		{
			tms->text[n++] = ch;
		}
	}
	tms->text[n] = 0;

	return true;
}
#endif

int dmrDataBuildARSRegistration(uint32_t radioId, uint8_t *out)
{
	char digits[8];
	int n = 0;

	radioId &= 0x00FFFFFF;
	do
	{
		digits[n++] = '0' + (radioId % 10);
		radioId /= 10;
	} while (radioId != 0);

	// Header: extension bit, ACK requested, priority, control, type 0. Then its extension: 0x20 as MOTOTRBO sends it
	out[2] = 0x80 | 0x40 | 0x20 | 0x10 | DMR_ARS_DEVICE_REGISTRATION;
	out[3] = 0x20;
	out[4] = n;
	for (int i = 0; i < n; i++)
	{
		out[5 + i] = digits[n - 1 - i];
	}
	out[5 + n] = 0;// user ID length
	out[6 + n] = 0;// password length

	int length = 7 + n;
	out[0] = (length - 2) >> 8;
	out[1] = (length - 2) & 0xFF;
	return length;
}

int dmrDataBuildARSDeregistration(uint8_t *out)
{
	out[0] = 0x00;
	out[1] = 0x01;
	out[2] = 0x20 | 0x10 | DMR_ARS_DEVICE_DEREGISTRATION;// priority, control
	return 3;
}

int dmrDataDecodeARS(const uint8_t *payload, int length)
{
	if (length < 3)
	{
		return -1;// too short (the length octets aren't read then)
	}

	int pduLength = (payload[0] << 8) | payload[1];

	if ((pduLength < 1) || ((pduLength + 2) > length) || ((payload[2] & 0x10) == 0))
	{
		return -1;// cut, or not a control PDU
	}

	return payload[2] & 0x0F;
}

bool dmrDataDecodeARSResponse(const uint8_t *payload, int length, bool *accepted, uint16_t *refreshMinutes)
{
	if (dmrDataDecodeARS(payload, length) != DMR_ARS_RESPONSE)
	{
		return false;
	}

	int pduLength = (payload[0] << 8) | payload[1];

	*accepted = ((payload[2] & 0x40) == 0);
	*refreshMinutes = (((payload[2] & 0x80) != 0) && (pduLength >= 2)) ? ((payload[3] & 0x7F) * DMR_ARS_REFRESH_UNIT_MINUTES) : DMR_ARS_REFRESH_NOT_GIVEN;

	return true;
}

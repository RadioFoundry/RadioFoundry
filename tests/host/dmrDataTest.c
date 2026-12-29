// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host unit test for the DMR packet data layer (functions/dmrData.c)
 *
 *   make -C tests/host
 *
 * Prints the generated bursts as "<dataType> <hex payload>" lines so that an external decoder
 * can verify them independently.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "dmr/dmrData.h"
#include "dmr/call/dmr_lc.h"
#include "hotspot/dmrDataFrame.h"
#include "fuzz.h"

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void dumpBursts(const char *name, const dmrBurst_t *bursts, int count)
{
	printf("# %s\n", name);
	for (int i = 0; i < count; i++)
	{
		printf("%d ", bursts[i].dataType);
		for (int j = 0; j < bursts[i].length; j++)
		{
			printf("%02x", bursts[i].payload[j]);
		}
		printf("\n");
	}
}

// CRC-CCITT of a 10 byte header into its last 2 bytes (ETSI TS 102 361-1 B.3.8, before the mask)
static void addHeaderCRC(uint8_t h[12])
{
	uint16_t crc = 0;

	for (int i = 0; i < 10; i++)
	{
		crc ^= h[i] << 8;
		for (int b = 0; b < 8; b++)
		{
			crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1);
		}
	}
	crc = ~crc;
	h[10] = crc >> 8;
	h[11] = crc & 0xFF;
}

static dmrDataRxResult_t feed(const dmrBurst_t *bursts, int count)
{
	dmrDataRxResult_t result = DMR_DATA_RX_NONE;

	dmrDataRxReset();
	for (int i = 0; i < count; i++)
	{
		result = dmrDataRxBurst(&bursts[i]);
		if ((result == DMR_DATA_RX_PACKET) || (result == DMR_DATA_RX_ERROR))
		{
			CHECK(i == (count - 1));
			break;
		}
	}
	return result;
}

static void testCRC32(void)
{
	// Packet from an independent test vector: the CRC value was checked against a Python
	// implementation; here only the self consistency is checked.
	uint8_t data[8] = { 0x45, 0x00, 0x00, 0x2A, 0x00, 0x01, 0x00, 0x00 };
	uint32_t a = dmrDataCRC32(data, 8);
	data[0] ^= 1;
	CHECK(a != dmrDataCRC32(data, 8));
}

static void testTMSRoundTrip(bool group, int preambles)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	const char *text = "Hello from TestText, this is a longer message to use a few blocks";
	int n = dmrDataBuildTMS(group, 235, 9997008, text, 5, false, DMR_TYPE_RATE_1_2, preambles, bursts, DMR_DATA_MAX_BURSTS);

	CHECK(n > (preambles + 1));
	CHECK(bursts[preambles].dataType == DMR_TYPE_DATA_HEADER);
	for (int i = 0; i < preambles; i++)
	{
		CHECK(bursts[i].dataType == DMR_TYPE_CSBK);
		CHECK(bursts[i].payload[3] == (n - 1 - i));
		CHECK(dmrDataRxBurst(&bursts[i]) == DMR_DATA_RX_NONE);// preambles are swallowed
	}

	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.src == 9997008);
	CHECK(dmrDataRxPacket.dst == 235);
	CHECK(dmrDataRxPacket.group == group);
	CHECK(dmrDataRxPacket.dpf == DMR_DPF_UNCONFIRMED);
	CHECK(dmrDataRxPacket.sap == DMR_SAP_IP);

	dmrDataUDP_t udp;
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp));
	CHECK(udp.appPort == DMR_UDP_PORT_TMS);
	CHECK(udp.length == (int)(6 + (2 * strlen(text))));

	dmrDataTMS_t tms;
	CHECK(dmrDataDecodeTMS(udp.payload, udp.length, &tms));
	CHECK(!tms.isAck);
	CHECK(tms.seq == 5);
	CHECK(strcmp(tms.text, text) == 0);

	// A corrupted block must fail the packet CRC
	bursts[n - 2].payload[3] ^= 0x10;
	CHECK(feed(bursts, n) == DMR_DATA_RX_ERROR);
	bursts[n - 2].payload[3] ^= 0x10;

	// A corrupted header must fail the header CRC
	bursts[preambles].payload[4] ^= 0x01;
	CHECK(dmrDataRxBurst(&bursts[preambles]) == DMR_DATA_RX_ERROR);
	bursts[preambles].payload[4] ^= 0x01;

	dumpBursts(group ? "tms-group" : "tms-private", bursts, n);
}

static void testPadding(uint8_t blockType)
{
	// Every user data length from 1 to a full packet must round trip, which exercises all the pad octet counts
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	uint8_t data[DMR_DATA_MAX_PACKET];
	int blockLen = dmrDataBlockLength(blockType);
	int longest = 0;

	for (int i = 0; i < (int)sizeof(data); i++)
	{
		data[i] = rand();
	}

	for (int len = 1; len <= (int)sizeof(data); len++)
	{
		int n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, 0x09, false, 1, 2, data, len, blockType, 0, bursts, DMR_DATA_MAX_BURSTS);
		int blocks = (len + 4 + blockLen - 1) / blockLen;

		if (n == 0)
		{
			CHECK(((blocks + 1) > DMR_DATA_MAX_BURSTS) || ((blocks * blockLen) > DMR_DATA_MAX_PACKET));
			break;
		}
		CHECK(n == (blocks + 1));
		CHECK(bursts[1].dataType == blockType && bursts[1].length == blockLen);
		CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
		CHECK(dmrDataRxPacket.length == len && dmrDataRxPacket.dataType == blockType);
		CHECK(memcmp(dmrDataRxPacket.data, data, len) == 0);
		longest = len;
	}
	CHECK(longest >= 400);
	CHECK(dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, 0x09, false, 1, 2, data, 10, DMR_TYPE_CSBK, 0, bursts, DMR_DATA_MAX_BURSTS) == 0);
}

// TMS with Rate 3/4 and Rate 1 blocks, printed for the external decoder
static void testTMSRates(void)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	const char *text = "Rate test from TestText, long enough for a few blocks of each size";

	for (int r = 0; r < 2; r++)
	{
		uint8_t blockType = r ? DMR_TYPE_RATE_1 : DMR_TYPE_RATE_3_4;
		int n = dmrDataBuildTMS(false, 235, 9997008, text, 3, false, blockType, 1, bursts, DMR_DATA_MAX_BURSTS);
		dmrDataUDP_t udp;
		dmrDataTMS_t tms;

		CHECK(n > 2);
		CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
		CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && dmrDataDecodeTMS(udp.payload, udp.length, &tms));
		CHECK(strcmp(tms.text, text) == 0);
		dumpBursts(r ? "tms-rate1" : "tms-rate34", bursts, n);
	}
}

// The text is encoded where the packet is built: the longest one arrives whole behind the full header, where it stays
// put, and behind the compressed one, where it moves down over itself
static void testTMSInPlace(void)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	char text[141];

	for (int i = 0; i < 140; i++) text[i] = (char)('!' + (i * 7) % 90);
	text[140] = 0;
	for (int c = 0; c < 2; c++)
	{
		dmrDataUDP_t udp;
		dmrDataTMS_t tms;

		dmrDataSetUdpCompression(c ? DMR_UDPC_ALL : DMR_UDPC_OFF);
		int n = dmrDataBuildTMS(false, 235, 9997008, text, 3, false, DMR_TYPE_RATE_3_4, 0, bursts, DMR_DATA_MAX_BURSTS);
		CHECK(n > 0 && feed(bursts, n) == DMR_DATA_RX_PACKET);
		CHECK(dmrDataRxPacket.sap == (c ? DMR_SAP_UDPIP_COMPRESSION : DMR_SAP_IP));
		CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.length == 6 + 2 * 140);
		CHECK(dmrDataDecodeTMS(udp.payload, udp.length, &tms) && strcmp(tms.text, text) == 0);
	}
	dmrDataSetUdpCompression(DMR_UDPC_AUTO);
}

// Any IP protocol: built from layer 4, received back unchanged; a UDP checksum is right for the CAI addresses
static void testIPPackets(void)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	uint8_t echo[24] = { 8, 0, 0x5A, 0x5A, 0x12, 0x34, 0, 7 };
	uint8_t sctp[28] = { 0x0B, 0xB8, 0x0B, 0xB9, 0xDE, 0xAD, 0xBE, 0xEF, 0x11, 0x22, 0x33, 0x44, 4, 0, 0, 16 };
	const uint8_t protocols[2] = { DMR_IP_PROTO_ICMP, DMR_IP_PROTO_SCTP };
	const uint8_t *messages[2] = { echo, sctp };
	const int lengths[2] = { sizeof(echo), sizeof(sctp) };
	dmrDataIP_t ip;
	dmrDataUDP_t udp;

	for (int i = 8; i < (int)sizeof(echo); i++) echo[i] = i;
	for (int i = 16; i < (int)sizeof(sctp); i++) sctp[i] = 0xA0 + i;

	for (int m = 0; m < 2; m++)
	{
		int n = dmrDataBuildIP(m == 1, 235, 9997008, protocols[m], messages[m], lengths[m], DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);

		CHECK(n > 2);
		CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
		CHECK(dmrDataRxPacket.sap == DMR_SAP_IP && dmrDataRxPacket.group == (m == 1));
		CHECK(dmrDataGetIP(&dmrDataRxPacket, &ip) && ip.protocol == protocols[m]);
		CHECK(ip.length == lengths[m] && memcmp(ip.payload, messages[m], lengths[m]) == 0);
		CHECK(!dmrDataGetUDP(&dmrDataRxPacket, &udp));
		dumpBursts(m ? "ip-sctp" : "ip-icmp", bursts, n);
	}

	// UDP from layer 4: the length and checksum are redone
	uint8_t datagram[14] = { 0x0F, 0xA1, 0x0F, 0xA7, 0xFF, 0xFF, 0x12, 0x34, 'h', 'e', 'l', 'l', 'o', '!' };
	int n = dmrDataBuildIP(false, 235, 9997008, DMR_IP_PROTO_UDP, datagram, sizeof(datagram), DMR_TYPE_RATE_3_4, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.srcPort == 4001 && udp.dstPort == 4007 && udp.length == 6);
	const uint8_t *d = dmrDataRxPacket.data;
	uint32_t sum = 17 + sizeof(datagram);
	for (int i = 12; i < 20; i += 2) sum += (d[i] << 8) | d[i + 1];
	for (int i = 20; i < 20 + (int)sizeof(datagram); i += 2) sum += (d[i] << 8) | d[i + 1];
	while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
	CHECK(sum == 0xFFFF && d[24] == 0 && d[25] == sizeof(datagram));

	// A fragment isn't taken
	dmrDataRxPacket.data[6] |= 0x20;// more fragments
	CHECK(!dmrDataGetIP(&dmrDataRxPacket, &ip));
	CHECK(dmrDataBuildIP(false, 235, 1, DMR_IP_PROTO_UDP, datagram, 4, DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS) == 0);// too short
}

// Raw data (the network adapter's IPGW_RAW_PORT): the user data of a SAP 10 packet, up to 608 bytes (51 blocks: all of
// DMR_DATA_MAX_PACKET) with 2 preambles
static void testRawPacket(void)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	uint8_t data[609];
	dmrDataUDP_t udp;
	dmrDataIP_t ip;

	for (int i = 0; i < (int)sizeof(data); i++) data[i] = i * 7;

	int n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_SHORT_DATA, false, 16776962, 9997008, data, 608, DMR_TYPE_RATE_1_2, 2, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(n == 2 + 1 + 51);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.length == 608 && memcmp(dmrDataRxPacket.data, data, 608) == 0);
	CHECK(dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_SHORT_DATA, false, 16776962, 9997008, data, 609, DMR_TYPE_RATE_1_2, 2, bursts, DMR_DATA_MAX_BURSTS) == 0);

	n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_SHORT_DATA, false, 16776962, 9997008, data, 2, DMR_TYPE_RATE_1_2, 2, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(n == 4);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.sap == DMR_SAP_SHORT_DATA && dmrDataRxPacket.dpf == DMR_DPF_UNCONFIRMED);
	CHECK(dmrDataRxPacket.dst == 16776962 && dmrDataRxPacket.src == 9997008 && !dmrDataRxPacket.group);
	CHECK(dmrDataRxPacket.length == 2 && memcmp(dmrDataRxPacket.data, data, 2) == 0);
	CHECK(!dmrDataGetUDP(&dmrDataRxPacket, &udp) && !dmrDataGetIP(&dmrDataRxPacket, &ip));
	dumpBursts("raw-short-data", bursts, n);
}

static void testTMSAck(void)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int n = dmrDataBuildTMSAck(9997008, 235, 5, 0, bursts, DMR_DATA_MAX_BURSTS);

	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);

	dmrDataUDP_t udp;
	dmrDataTMS_t tms;
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp));
	CHECK(dmrDataDecodeTMS(udp.payload, udp.length, &tms));
	CHECK(tms.isAck);
	CHECK(tms.seq == 5);
	CHECK((udp.length == 5) && (memcmp(udp.payload, "\x00\x03\xBF\x00\x05", 5) == 0));

	// A sequence number over 31 needs the second octet: the same bytes as a MOTOTRBO radio's ACK (s/n 126)
	n = dmrDataBuildTMSAck(9997008, 235, 126, 2, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp));
	CHECK((udp.length == 6) && (memcmp(udp.payload, "\x00\x04\xBF\x00\x9E\x60", 6) == 0));
	CHECK(dmrDataDecodeTMS(udp.payload, udp.length, &tms) && tms.isAck && (tms.seq == 126));
	dumpBursts("tms-ack", bursts, n);
}

static void testReferenceVectors(void)
{
	// TMS samples (ok-dmrlib over the air capture)
	const uint8_t ahoj[] = { 0x00, 0x0D, 0xE0, 0x01, 0x01, 0x95, 0x44, 0x61, 0x00, 0x68, 0x00, 0x6F, 0x00, 0x6A, 0x00 };
	const uint8_t ack[] = { 0x00, 0x04, 0x9F, 0x00, 0x95, 0x20 };
	dmrDataTMS_t tms;

	CHECK(dmrDataDecodeTMS(ahoj, sizeof(ahoj), &tms));
	CHECK(!tms.isAck && tms.ackRequested);
	CHECK(strcmp(tms.text, "ahoj") == 0);
	CHECK(tms.seq == 85);// 0x95 0x44: low bits 0x15, bits 5-6 0x40 (with the encoding)

	CHECK(dmrDataDecodeTMS(ack, sizeof(ack), &tms));
	CHECK(tms.isAck);
	CHECK(tms.seq == 53);

	// BrandMeister's TMS ACK (header 0xBF, s/n 10) and its text, as on air through a hotspot: the text starts with
	// CR LF, which is dropped
	const uint8_t bmAck[] = { 0x00, 0x03, 0xBF, 0x00, 0x0A };
	const uint8_t bmText[] = { 0x00, 0x0E, 0xE0, 0x00, 0x9E, 0x64, 0x0D, 0x00, 0x0A, 0x00, 0x57, 0x00, 0x58, 0x00, 0x20, 0x00 };
	CHECK(dmrDataDecodeTMS(bmAck, sizeof(bmAck), &tms) && tms.isAck && (tms.seq == 10));
	CHECK(dmrDataDecodeTMS(bmText, sizeof(bmText), &tms) && !tms.isAck && tms.ackRequested && (tms.seq == 126));
	CHECK(strcmp(tms.text, "WX ") == 0);

	// Compressed UDP/IP header, Motorola TMS port id 98
	static dmrDataPacket_t p;
	const uint8_t compressed[] = { 0x00, 0x01, 0x00, 98, 98 };
	p.sap = 0x03;
	memcpy(p.data, compressed, sizeof(compressed));
	memcpy(&p.data[sizeof(compressed)], ahoj, sizeof(ahoj));
	p.length = sizeof(compressed) + sizeof(ahoj);

	dmrDataUDP_t udp;
	CHECK(dmrDataGetUDP(&p, &udp));
	CHECK(udp.appPort == DMR_UDP_PORT_TMS);
	CHECK(udp.length == sizeof(ahoj));
}

static void testARS(void)
{
	uint8_t pdu[DMR_ARS_MAX_PDU];
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	dmrDataUDP_t udp;

	// An independent test vector (device ID "11"), and the 12 byte PDU hbnet recognizes a MOTOTRBO radio's by (000cf0)
	CHECK((dmrDataBuildARSRegistration(11, pdu) == 9) && (memcmp(pdu, "\x00\x07\xF0\x20\x02\x31\x31\x00\x00", 9) == 0));
	int length = dmrDataBuildARSRegistration(9996543, pdu);
	CHECK((length == 14) && (memcmp(pdu, "\x00\x0C\xF0\x20\x07" "9996543" "\x00\x00", 14) == 0));
	CHECK(dmrDataDecodeARS(pdu, length) == DMR_ARS_DEVICE_REGISTRATION);
	CHECK(dmrDataBuildARSRegistration(16776415, pdu) <= DMR_ARS_MAX_PDU);

	CHECK((dmrDataBuildARSDeregistration(pdu) == 3) && (memcmp(pdu, "\x00\x01\x31", 3) == 0));
	CHECK(dmrDataDecodeARS(pdu, 3) == DMR_ARS_DEVICE_DEREGISTRATION);

	// The server's acknowledgment (hbnet's data gateway sends 00 02 BF 01) and a query
	CHECK(dmrDataDecodeARS((const uint8_t *)"\x00\x02\xBF\x01", 4) == DMR_ARS_RESPONSE);
	CHECK(dmrDataDecodeARS((const uint8_t *)"\x00\x01\x34", 3) == DMR_ARS_QUERY);
	CHECK(dmrDataDecodeARS((const uint8_t *)"\x00\x05\xBF\x01", 4) == -1);// truncated
	CHECK(dmrDataDecodeARS((const uint8_t *)"\x00\x01\x0F", 3) == -1);// no control bit

	// As it goes on air: UDP 4005 both ways, to the server's individual ID
	length = dmrDataBuildARSRegistration(9996543, pdu);
	int n = dmrDataBuildUDP(false, 9998100, 9996543, DMR_UDP_PORT_ARS, DMR_UDP_PORT_ARS, pdu, length, DMR_TYPE_RATE_1_2, 2, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	CHECK(!dmrDataRxPacket.group && (dmrDataRxPacket.dst == 9998100) && (dmrDataRxPacket.src == 9996543));
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && (udp.appPort == DMR_UDP_PORT_ARS) && (udp.length == length));
	dumpBursts("ars-registration", bursts, n);
}

// UDT NMEA location report: the bytes that read as 33.76872 N,
// 84.38539 W, 22.2 km/h, 14:07:30 UTC, header and appended block CRCs good
static void testUDTLocation(void)
{
	static const char *GOLDEN[] = { "bd008003988f149888ffb60d", "bd008002988f149888ff0e6c", "0005988f149888ff001aa761", "51886e13495171349c3b76a0" };
	static const uint8_t TYPES[] = { DMR_TYPE_CSBK, DMR_TYPE_CSBK, DMR_TYPE_DATA_HEADER, DMR_TYPE_RATE_1_2 };
	dmrDataLocation_t loc = { .fixValid = true, .north = true, .east = false, .latDegrees = 33, .latMinutes10000 = 461234, .lonDegrees = 84,
								.lonMinutes10000 = 231234, .speedKnots = 12, .utcHours = 14, .utcMinutes = 7, .utcSeconds = 38 };
	dmrBurst_t b[8];
	int n = dmrDataBuildUDTLocation(false, 9998100, 9996543, &loc, 2, b, 8);

	CHECK(n == 4);
	for (int i = 0; i < n; i++)
	{
		char hex[64] = { 0 };

		for (int j = 0; j < b[i].length; j++)
		{
			sprintf(&hex[j * 2], "%02x", b[i].payload[j]);
		}
		CHECK((b[i].dataType == TYPES[i]) && (strcmp(hex, GOLDEN[i]) == 0));
	}

	// Straight after a call: no preambles; too small an output buffer: nothing
	CHECK(dmrDataBuildUDTLocation(true, 9, 9996543, &loc, 0, b, 8) == 2);
	CHECK(b[0].dataType == DMR_TYPE_DATA_HEADER);
	CHECK((b[0].payload[0] & 0x80) != 0);// group
	CHECK(dmrDataBuildUDTLocation(false, 9, 9996543, &loc, 2, b, 3) == 0);
}

static void testCSBK(void)
{
	dmrBurst_t burst;
	const uint8_t csbk[10] = { 0x9F, 0x00, 0x00, 0x00, 0x00, 0xEB, 0x00, 0x98, 0x8A, 0xD0 };// Call alert to 235 from 9997008

	CHECK(dmrDataBuildCSBK(csbk, &burst) == 1);
	CHECK(dmrDataRxBurst(&burst) == DMR_DATA_RX_CSBK);
	burst.payload[2] ^= 1;
	CHECK(dmrDataRxBurst(&burst) == DMR_DATA_RX_ERROR);
	burst.payload[2] ^= 1;
	dumpBursts("csbk", &burst, 1);
}

// Call alert and radio check to 235 from 9997008, and the answers from 235
static void testCSBKAnswers(void)
{
	dmrBurst_t burst;
	const uint8_t alert[10] = { 0x9F, 0x10, 0x00, 0x00, 0x00, 0x00, 0xEB, 0x98, 0x8A, 0xD0 };
	const uint8_t check[10] = { 0xA4, 0x10, 0x00, 0x00, 0x98, 0x8A, 0xD0, 0x00, 0x00, 0xEB };// FID 0x10 form
	const uint8_t ackExpected[10] = { 0xA0, 0x10, 0x00, 0x00, 0x98, 0x8A, 0xD0, 0x00, 0x00, 0xEB };
	const uint8_t checkExpected[10] = { 0xA4, 0x10, 0x00, 0x80, 0x98, 0x8A, 0xD0, 0x00, 0x00, 0xEB };
	uint8_t other[10];

	CHECK(dmrDataBuildCSBKAnswer(alert, 235, &burst) == 1);
	CHECK(burst.dataType == DMR_TYPE_CSBK);
	CHECK(memcmp(burst.payload, ackExpected, 10) == 0);
	CHECK(dmrDataRxBurst(&burst) == DMR_DATA_RX_CSBK);// valid CRC

	CHECK(dmrDataBuildCSBKAnswer(check, 235, &burst) == 1);
	CHECK(memcmp(burst.payload, checkExpected, 10) == 0);
	dumpBursts("radio check answer", &burst, 1);

	CHECK(dmrDataBuildCSBKAnswer(alert, 236, &burst) == 0);// someone else's
	CHECK(dmrDataBuildCSBKAnswer(alert, 9997008, &burst) == 0);// our own, from the repeater
	memcpy(other, check, 10);
	other[3] = 0x80;
	CHECK(dmrDataBuildCSBKAnswer(other, 235, &burst) == 0);// an answer isn't answered
	other[0] = 0xA0;
	CHECK(dmrDataBuildCSBKAnswer(other, 235, &burst) == 0);// nor an ack
	memcpy(other, alert, 10);
	other[1] = 0x68;
	CHECK(dmrDataBuildCSBKAnswer(other, 235, &burst) == 0);// unknown feature set
	other[1] = 0x00;
	CHECK(dmrDataBuildCSBKAnswer(other, 235, &burst) == 1);// ETSI
}

// Radio check CSBKs as heard on air (12 octets with the CRC) between radios 3229842 (0x314892) and 3229279 (0x31465F)
// FID 0x10 form, between two commercial portables: 3229842 checks 3229279, which answers
static const uint8_t rcMotoRequest[12] = { 0xA4, 0x10, 0x00, 0x00, 0x31, 0x48, 0x92, 0x31, 0x46, 0x5F, 0xD5, 0xD3 };
static const uint8_t rcMotoAnswer[12] = { 0xA4, 0x10, 0x00, 0x80, 0x31, 0x48, 0x92, 0x31, 0x46, 0x5F, 0x7E, 0x2A };
#define RC_CHECKER	3229842
#define RC_CHECKED	3229279

static uint32_t getId24(const uint8_t *p)
{
	return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

// The radio check forms (docs/spec/dmr-data.md 4): ours built byte for byte as the commercial portable sends it, the
// captured CSBKs classified and answered as the radio on the other end does
static void testRadioCheckForms(void)
{
	dmrBurst_t burst;
	uint8_t c[10];
	uint32_t peer = 0;

	// Our CRC on the captured octets is the one heard
	CHECK(dmrDataBuildCSBK(rcMotoRequest, &burst) == 1 && memcmp(burst.payload, rcMotoRequest, 12) == 0);
	CHECK(dmrDataBuildCSBK(rcMotoAnswer, &burst) == 1 && memcmp(burst.payload, rcMotoAnswer, 12) == 0);

	// Our request in the FID 0x10 form is the portable's
	dmrDataBuildRadioCheck(RC_CHECKED, RC_CHECKER, false, c);
	CHECK(memcmp(c, rcMotoRequest, 10) == 0);

	// The portable's request, to the checked radio, answered as the portable answers
	CHECK(dmrDataRadioCheckKind(rcMotoRequest, RC_CHECKED, &peer) == DMR_RC_REQUEST && peer == RC_CHECKER);
	CHECK(dmrDataBuildCSBKAnswer(rcMotoRequest, RC_CHECKED, &burst) == 1);
	CHECK(memcmp(burst.payload, rcMotoAnswer, 12) == 0);
	// ... not to the checker (our own request, repeated) nor anyone else
	CHECK(dmrDataRadioCheckKind(rcMotoRequest, RC_CHECKER, &peer) == 0);
	CHECK(dmrDataRadioCheckKind(rcMotoRequest, 235, &peer) == 0);
	CHECK(dmrDataBuildCSBKAnswer(rcMotoRequest, RC_CHECKER, &burst) == 0);

	// The portable's answer, to the checker: an answer only, never answered
	peer = 0;
	CHECK(dmrDataRadioCheckKind(rcMotoAnswer, RC_CHECKER, &peer) == DMR_RC_ANSWER && peer == RC_CHECKED);
	CHECK(dmrDataBuildCSBKAnswer(rcMotoAnswer, RC_CHECKER, &burst) == 0);
	CHECK(dmrDataRadioCheckKind(rcMotoAnswer, RC_CHECKED, &peer) == 0);// our own answer, repeated

	// The ETSI form (FID 0x00): request octet 3 0x80, the checked radio in octets 4-6
	dmrDataBuildRadioCheck(RC_CHECKED, RC_CHECKER, true, c);
	CHECK(c[0] == 0xA4 && c[1] == DMR_FID_ETSI && c[3] == 0x80 && getId24(&c[4]) == RC_CHECKED &&
		  getId24(&c[7]) == RC_CHECKER);
	CHECK(dmrDataRadioCheckKind(c, RC_CHECKED, &peer) == DMR_RC_REQUEST && peer == RC_CHECKER);
	CHECK(dmrDataRadioCheckKind(c, RC_CHECKER, &peer) == 0);// our own request, repeated
	CHECK(dmrDataBuildCSBKAnswer(c, RC_CHECKED, &burst) == 1);
	CHECK(burst.payload[1] == DMR_FID_ETSI && burst.payload[3] == 0x00 && memcmp(&burst.payload[4], &c[4], 6) == 0);
	c[3] = 0x00;// the answer, echoed ...
	CHECK(dmrDataRadioCheckKind(c, RC_CHECKER, &peer) == DMR_RC_ANSWER && peer == RC_CHECKED);
	CHECK(dmrDataRadioCheckKind(c, RC_CHECKED, &peer) == DMR_RC_ANSWER && peer == RC_CHECKER);// ... or IDs swapped
	CHECK(dmrDataBuildCSBKAnswer(c, RC_CHECKED, &burst) == 0);
	c[1] = 0x68;
	CHECK(dmrDataRadioCheckKind(c, RC_CHECKER, &peer) == 0);// unknown feature set

	// Another service on the opcode (octet 3 bits other than bit 7): neither a request nor answered
	memcpy(c, rcMotoRequest, 10);
	c[3] = 0x7E;
	CHECK(dmrDataRadioCheckKind(c, RC_CHECKED, &peer) == 0);
	CHECK(dmrDataBuildCSBKAnswer(c, RC_CHECKED, &burst) == 0);

	// The checked radio of our request, in either form
	dmrDataBuildRadioCheck(RC_CHECKED, RC_CHECKER, false, c);
	CHECK(dmrDataRadioCheckDst(c) == RC_CHECKED);
	dmrDataBuildRadioCheck(RC_CHECKED, RC_CHECKER, true, c);
	CHECK(dmrDataRadioCheckDst(c) == RC_CHECKED);
}

// Confirmed Rate 1/2 packet as another radio would send it: 10 data bytes per block after the DBSN / CRC-9
static void testConfirmedRx(void)
{
	uint8_t user[50];
	uint8_t packed[60];
	dmrBurst_t bursts[8];
	int blocks = 6;// 6 * 10 = 60 = 50 user + 6 pad + 4 CRC
	int pad = 6;

	for (int i = 0; i < (int)sizeof(user); i++)
	{
		user[i] = 0x30 + i;
	}
	memcpy(packed, user, sizeof(user));
	memset(&packed[50], 0, pad);
	uint32_t crc = dmrDataCRC32(packed, 56);
	packed[56] = crc; packed[57] = crc >> 8; packed[58] = crc >> 16; packed[59] = crc >> 24;

	uint8_t h[12] = { 0x40 | DMR_DPF_CONFIRMED, (DMR_SAP_IP << 4) | pad, 0x00, 0x00, 235, 0x98, 0x8A, 0xD0, 0x80 | blocks, (5 << 4) | 0x08, 0, 0 };
	addHeaderCRC(h);
	h[10] ^= 0xCC; h[11] ^= 0xCC;
	bursts[0].dataType = DMR_TYPE_DATA_HEADER; bursts[0].length = 12; memcpy(bursts[0].payload, h, 12);
	for (int i = 0; i < blocks; i++)
	{
		bursts[1 + i].dataType = DMR_TYPE_RATE_1_2;
		bursts[1 + i].length = 12;
		bursts[1 + i].payload[0] = i << 1;// DBSN, CRC-9 not checked (the CRC-32 covers the data)
		bursts[1 + i].payload[1] = 0;
		memcpy(&bursts[1 + i].payload[2], &packed[i * 10], 10);
	}

	CHECK(feed(bursts, 1 + blocks) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.dpf == DMR_DPF_CONFIRMED);
	CHECK(dmrDataRxPacket.responseRequested);
	CHECK(dmrDataRxPacket.sendSeq == 5);
	CHECK(dmrDataRxPacket.length == sizeof(user));
	CHECK(memcmp(dmrDataRxPacket.data, user, sizeof(user)) == 0);

	dmrBurst_t ack;
	CHECK(dmrDataBuildResponseAck(DMR_SAP_IP, 9997008, 235, 5, &ack) == 1);
	CHECK(feed(&ack, 1) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.dpf == DMR_DPF_RESPONSE);
	dumpBursts("response-ack", &ack, 1);
}


static void hex(const char *h, uint8_t *out)
{
	for (int i = 0; h[2 * i]; i++)
	{
		unsigned v;
		sscanf(&h[2 * i], "%2x", &v);
		out[i] = (uint8_t)v;
	}
}

static void testResponseRate34Rejected(void)
{
	dmrBurst_t bursts[2] = {
		{ .dataType = DMR_TYPE_DATA_HEADER, .length = 12 },
		{ .dataType = DMR_TYPE_RATE_3_4, .length = 18 }
	};

	hex("01400102030405060180cf25", bursts[0].payload);
	hex("ffffffffffffffffffffffffffff4354ba48", bursts[1].payload);
	CHECK(feed(bursts, 2) == DMR_DATA_RX_ERROR);
}

static void testMixedBlockRates(void)
{
	uint8_t data[20] = { 0 };
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_IP, false, 1, 2, data, sizeof(data),
								DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);

	bursts[n - 1].dataType = DMR_TYPE_RATE_3_4;
	CHECK(feed(bursts, n) == DMR_DATA_RX_ERROR);

	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, data, sizeof(data), DMR_TYPE_RATE_1_2, 0, true, 0, 0, bursts,
								DMR_DATA_MAX_BURSTS);
	// Confirmed: a block of another rate is noise. The packet goes on without it, and a block it stood for is asked for
	dmrBurst_t noise = { .dataType = DMR_TYPE_RATE_3_4, .length = 18, .flags = DMR_BURST_FLAG_RX_CRC_ERROR,
							.payload = { 0x00, 0x12, 0x34 } };
	uint8_t flags[8];
	CHECK(n == 4 && feed(bursts, 2) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise) == DMR_DATA_RX_NONE);
	CHECK(dmrDataRxBurst(&bursts[2]) == DMR_DATA_RX_NONE && dmrDataRxBurst(&bursts[3]) == DMR_DATA_RX_PACKET);
	CHECK(feed(bursts, 2) == DMR_DATA_RX_NONE && dmrDataRxBurst(&bursts[3]) == DMR_DATA_RX_NONE);
	CHECK(dmrDataRxBurst(&noise) == DMR_DATA_RX_NONE && dmrDataRxConfirmedActive());
	CHECK(dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
	dmrDataRxRetryFlags(flags);
	CHECK((flags[0] & 0x07) == 0x05);
	// Noise between the retry's header and its block: the held blocks stay
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, data, sizeof(data), DMR_TYPE_RATE_1_2, 0, false, 1ULL << 1, 0, bursts,
								DMR_DATA_MAX_BURSTS);
	CHECK(n == 2 && dmrDataRxBurst(&bursts[0]) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise) == DMR_DATA_RX_NONE);
	CHECK(dmrDataRxBurst(&bursts[1]) == DMR_DATA_RX_PACKET && dmrDataRxPacket.dataType == DMR_TYPE_RATE_1_2);
	// Noise in place of the first block, with either CRC-9 handling: the good blocks set the rate
	for (int cleared = 0; cleared < 2; cleared++)
	{
		dmrDataSetClearedBitsRepair(cleared != 0);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, data, sizeof(data), DMR_TYPE_RATE_1_2, 1 + cleared, true, 0, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(feed(bursts, 1) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise) == DMR_DATA_RX_NONE);
		CHECK(dmrDataRxBurst(&bursts[2]) == DMR_DATA_RX_NONE && dmrDataRxBurst(&bursts[3]) == DMR_DATA_RX_NONE);
		CHECK(dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
		dmrDataRxRetryFlags(flags);
		CHECK((flags[0] & 0x07) == 0x06);
	}
	// Noise first, at a rate the packet is too long for: the packet still completes once its last block is in
	uint8_t longer[500];
	dmrBurst_t big1 = { .dataType = DMR_TYPE_RATE_1, .length = 24, .flags = DMR_BURST_FLAG_RX_CRC_ERROR, .payload = { 0, 1 } };
	for (unsigned i = 0; i < sizeof(longer); i++) { longer[i] = (uint8_t)(i * 7); }
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, sizeof(longer), DMR_TYPE_RATE_3_4, 3, true, 0, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, 1) == DMR_DATA_RX_NONE && dmrDataRxBurst(&big1) == DMR_DATA_RX_NONE);
	for (int i = 1; i < n; i++) { CHECK(dmrDataRxBurst(&bursts[i]) == ((i == n - 1) ? DMR_DATA_RX_PACKET : DMR_DATA_RX_NONE)); }
	// Noise taken for good: the packet's own blocks are ignored, then a NACK, and the whole packet again completes
	big1.flags = 0;
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, data, sizeof(data), DMR_TYPE_RATE_1_2, 4, true, 0, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, 1) == DMR_DATA_RX_NONE && dmrDataRxBurst(&big1) == DMR_DATA_RX_NONE);
	for (int i = 1; i < n; i++) { CHECK(dmrDataRxBurst(&bursts[i]) == DMR_DATA_RX_NONE); }
	CHECK(dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, data, sizeof(data), DMR_TYPE_RATE_1_2, 4, false, 7, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_NACK);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	// Flagged noise first, then a one-block packet whose good block is flagged too: the retry completes
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, data, 4, DMR_TYPE_RATE_1_2, 5, true, 0, 0, bursts, DMR_DATA_MAX_BURSTS);
	bursts[1].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
	CHECK(n == 2 && feed(bursts, 1) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise) == DMR_DATA_RX_RETRY);
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, data, 4, DMR_TYPE_RATE_1_2, 5, false, 1, 0, bursts, DMR_DATA_MAX_BURSTS);
	bursts[1].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	// Two blocks bad, and one of the two lost in the retry: that one alone is asked for, not the whole packet
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_1_2, 6, true, 0, 0, bursts, DMR_DATA_MAX_BURSTS);
	bursts[3].payload[7] ^= 0x40;
	bursts[6].payload[7] ^= 0x40;
	bursts[3].flags = bursts[6].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
	CHECK(feed(bursts, n) == DMR_DATA_RX_RETRY);
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_1_2, 6, false, (1ULL << 2) | (1ULL << 5), 0, bursts,
								DMR_DATA_MAX_BURSTS);
	CHECK(n == 3 && feed(bursts, 2) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
	dmrDataRxRetryFlags(flags);
	CHECK(flags[0] == 0xDF);
	// Noise ahead of a whole packet: nothing is asked for
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_1_2, 7, true, 0, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, 1) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise) == DMR_DATA_RX_NONE);
	for (int i = 1; i < n; i++) { CHECK(dmrDataRxBurst(&bursts[i]) == ((i == n - 1) ? DMR_DATA_RX_PACKET : DMR_DATA_RX_NONE)); }
	// A short packet's only block replaced by noise taken for good, too small for the header's pad: a NACK, not an ACK
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 5, DMR_TYPE_RATE_3_4, 0, true, 0, 0, bursts, DMR_DATA_MAX_BURSTS);
	dmrBurst_t small = { .dataType = DMR_TYPE_RATE_1_2, .length = 12, .payload = { 0, 0, 0x12 } };
	CHECK(n == 2 && feed(bursts, 1) == DMR_DATA_RX_NONE && dmrDataRxBurst(&small) == DMR_DATA_RX_NACK);
	// Too long for us at its rate: dropped without an answer, noise at a rate that would fit or not
	dmrBurst_t noise12 = small;
	noise12.flags = DMR_BURST_FLAG_RX_CRC_ERROR;
	bursts[0].payload[8] = (bursts[0].payload[8] & 0x80) | 45;
	for (unsigned crc = 0; crc <= 0xFFFF; crc++)
	{
		bursts[0].payload[10] = crc >> 8;
		bursts[0].payload[11] = crc & 0xFF;
		if (dmr_crc16_ok(bursts[0].payload, DMR_CRC_MASK_DATA_HDR)) { break; }
	}
	bursts[1].flags = 0;
	CHECK(feed(bursts, n) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_ERROR);
	CHECK(feed(bursts, n) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise12) == DMR_DATA_RX_NONE);
	CHECK(dmrDataRxConfirmedEnd() == DMR_DATA_RX_ERROR);
	// Lost twice, then bad the first time it comes: that block alone is asked for again
	for (int t = 0; t < 3; t++)
	{
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_1_2, 2, t == 0, (t == 0) ? 0 : 1ULL << 2, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		if (t == 0) { memmove(&bursts[3], &bursts[4], (size_t)(--n - 3) * sizeof(bursts[0])); }
		bursts[1].payload[7] ^= (t == 2) ? 0x40 : 0;
		bursts[1].flags = (t == 2) ? DMR_BURST_FLAG_RX_CRC_ERROR : 0;
		dmrDataRxResult_t r = feed(bursts, (t == 1) ? 1 : n);
		CHECK(((t == 2) ? r : dmrDataRxConfirmedEnd()) == DMR_DATA_RX_RETRY);
		dmrDataRxRetryFlags(flags);
		CHECK(flags[0] == 0xFB);
	}
	// Bad, then lost twice: the same bad data doesn't count again
	for (int t = 0; t < 3; t++)
	{
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_1_2, 3, t == 0, (t == 0) ? 0 : 1ULL << 2, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		if (t == 0) { bursts[3].payload[7] ^= 0x40; bursts[3].flags = DMR_BURST_FLAG_RX_CRC_ERROR; }
		dmrDataRxResult_t r = feed(bursts, (t == 0) ? n : 1);
		CHECK(((t == 0) ? r : dmrDataRxConfirmedEnd()) == DMR_DATA_RX_RETRY);
	}
	// Noise at the packet's rate ahead of the retry's block, its serial number out of range: the block still counts
	CHECK(feed(bursts, 1) == DMR_DATA_RX_NONE);
	noise12.payload[0] = 120 << 1;
	CHECK(dmrDataRxBurst(&noise12) == DMR_DATA_RX_NONE && dmrDataRxBurst(&bursts[1]) == DMR_DATA_RX_PACKET);
	// The retry's only block lost, then noise at another rate: a NACK, the packet is sent whole again
	for (int cleared = 0; cleared < 2; cleared++)
	{
		dmrDataSetClearedBitsRepair(cleared != 0);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 12, DMR_TYPE_RATE_1_2, 4 + cleared, true, 0, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(n == 3 && feed(bursts, 2) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 12, DMR_TYPE_RATE_1_2, 4 + cleared, false, 1ULL << 1, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(feed(bursts, 1) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise) == DMR_DATA_RX_NONE);
		CHECK(dmrDataRxConfirmedEnd() == DMR_DATA_RX_NACK);
		// Another packet with the held one's N(S) and pad, at another rate, its first header lost: a NACK, never a selective
		// ACK made from the held one's blocks, and the new one completes when it is sent again
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_3_4, 6 + cleared, true, 0, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(feed(bursts, n - 1) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 66, DMR_TYPE_RATE_1_2, 6 + cleared, false, ~0ULL, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(feed(bursts, n) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_NACK);
		CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
		// The same with one block, flagged or not
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_3_4, 6 + cleared, true, 0, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(feed(bursts, n - 1) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 6, DMR_TYPE_RATE_1_2, 6 + cleared, false, 1, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		bursts[1].flags = cleared ? DMR_BURST_FLAG_RX_CRC_ERROR : 0;
		CHECK(n == 2 && feed(bursts, n) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_NACK);
		CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
		// And with bad noise at the held packet's rate after it
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_3_4, 6 + cleared, true, 0, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(feed(bursts, n - 1) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 6, DMR_TYPE_RATE_1_2, 6 + cleared, false, 1, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(feed(bursts, n) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise) != DMR_DATA_RX_PACKET);
		CHECK(!dmrDataRxConfirmedActive() || dmrDataRxConfirmedEnd() == DMR_DATA_RX_NACK);
		CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	}
	dmrDataSetClearedBitsRepair(false);
	// A sender whose CRC-9 isn't ours, and noise in the first try: the CRC-32 passes the whole packet sent again
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_1_2, 5, true, 0, 0, bursts, DMR_DATA_MAX_BURSTS);
	for (int i = 1; i < n; i++) { bursts[i].payload[1] ^= 0xFF; }
	CHECK(feed(bursts, 2) == DMR_DATA_RX_NONE && dmrDataRxBurst(&noise) == DMR_DATA_RX_NONE);
	dmrDataRxResult_t r = DMR_DATA_RX_NONE;
	for (int i = 2; i < n; i++) { r = dmrDataRxBurst(&bursts[i]); }
	CHECK(((r == DMR_DATA_RX_NONE) ? dmrDataRxConfirmedEnd() : r) == DMR_DATA_RX_RETRY);
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 60, DMR_TYPE_RATE_1_2, 5, false, ~0ULL, 0, bursts, DMR_DATA_MAX_BURSTS);
	for (int i = 1; i < n; i++) { bursts[i].payload[1] ^= 0xFF; }
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	// Another packet with a held one's N(S), as many blocks and another pad: its own length
	for (int cleared = 0; cleared < 2; cleared++)
	{
		dmrDataSetClearedBitsRepair(cleared != 0);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, longer, 20, DMR_TYPE_RATE_1_2, cleared, true, 0, 0, bursts, DMR_DATA_MAX_BURSTS);
		CHECK(n == 4 && feed(bursts, 2) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 1, 2, &longer[40], 25, DMR_TYPE_RATE_1_2, cleared, false, ~0ULL, 0, bursts,
									DMR_DATA_MAX_BURSTS);
		CHECK(n == 4 && feed(bursts, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.length == 25 &&
			  memcmp(dmrDataRxPacket.data, &longer[40], 25) == 0);
	}
	dmrDataSetClearedBitsRepair(false);
}

// Compressed UDP/IPv4 headers (SAP 3) on transmit, read back by the receive decoder. The vectors here and in
// testCRC9 / testConfirmedTx come from tests/host/dmr_ip_vectors.py, written from TS 102 361-1 B.3.8-B.3.10, 9.2.1
// and TS 102 361-3 7.2 apart from this code (polynomial division, not the shift register used here)
static void testSap3(void)
{
	uint8_t h[DMR_UDPC_HEADER_MAX], want[16];
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	dmrDataUDP_t udp;
	dmrDataIP_t ip;

	// SNMP GET from an ephemeral port: no IDs, both ports in the extended headers (9 octets)
	CHECK(dmrDataCompressUDPHeader(0x1234, DMR_UDPC_IDS(DMR_UDPC_ID_RADIO, DMR_UDPC_ID_RADIO), 50000, 161, h) == 9);
	hex("1234000000c35000a1", want);
	CHECK(memcmp(h, want, 9) == 0);
	// ETSI text both ways to a group: IDs 1, DAID 2 (5 octets)
	CHECK(dmrDataCompressUDPHeader(7, DMR_UDPC_IDS(DMR_UDPC_ID_RADIO, DMR_UDPC_ID_GROUP), 5016, 5016, h) == 5);
	hex("0007020101", want);
	CHECK(memcmp(h, want, 5) == 0);
	// LIP source (ID 2), destination without an ID: in extended header 1 (7 octets)
	CHECK(dmrDataCompressUDPHeader(7, DMR_UDPC_IDS(DMR_UDPC_ID_RADIO, DMR_UDPC_ID_RADIO), 5017, 6000, h) == 7);
	hex("00070002001770", want);
	CHECK(memcmp(h, want, 7) == 0);

	// A datagram from the host (layer 4) in auto mode: SAP 3, back to the same ports and payload
	uint8_t l4[8 + 60];
	l4[0] = 50000 >> 8; l4[1] = 50000 & 0xFF; l4[2] = 0; l4[3] = 161; l4[4] = 0; l4[5] = sizeof(l4); l4[6] = 0xAB; l4[7] = 0xCD;
	for (int i = 8; i < (int)sizeof(l4); i++) l4[i] = (uint8_t)(0x30 + i);
	dmrDataSetUdpCompression(DMR_UDPC_AUTO);
	dmrDataResetIpTxStats();
	int n = dmrDataBuildIP(false, 100, 10005, DMR_IP_PROTO_UDP, l4, sizeof(l4), DMR_TYPE_RATE_1_2, 2, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(n == 2 + 1 + 7);// 9 + 60 + 4 = 73 octets: 7 blocks; with the full header 28 + 60 + 4 = 92: 8
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.sap == DMR_SAP_UDPIP_COMPRESSION && dmrDataRxPacket.dst == 100 && dmrDataRxPacket.src == 10005);
	CHECK(dmrDataRxPacket.length == 9 + 60 && (dmrDataRxPacket.data[2] == 0x00));
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.srcPort == 50000 && udp.dstPort == 161 && udp.length == 60 &&
	      memcmp(udp.payload, &l4[8], 60) == 0);
	CHECK(!dmrDataGetIP(&dmrDataRxPacket, &ip));
	dumpBursts("udp-sap3-snmp", bursts, n);
	dmrDataIpTxStats_t st;
	dmrDataGetIpTxStats(&st);
	CHECK(st.sap3 == 1 && st.sap4 == 0 && st.octetsSaved == 19 && st.blocksSaved == 1);

	// A DMR application port keeps the full header in auto mode, goes compressed (ID 98 for TMS) in all
	uint8_t tms[8 + 6] = { 0x0F, 0xA7, 0x0F, 0xA7, 0, 14, 0, 0, 0x00, 0x04, 0x9F, 0x00, 0x95, 0x20 };
	n = dmrDataBuildIP(false, 100, 10005, DMR_IP_PROTO_UDP, tms, sizeof(tms), DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_IP);
	dmrDataSetUdpCompression(DMR_UDPC_ALL);
	n = dmrDataBuildIP(false, 100, 10005, DMR_IP_PROTO_UDP, tms, sizeof(tms), DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_UDPIP_COMPRESSION);
	CHECK(dmrDataRxPacket.length == 5 + 6 && dmrDataRxPacket.data[3] == 98 && dmrDataRxPacket.data[4] == 98);
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.appPort == DMR_UDP_PORT_TMS && udp.length == 6);
	// The service's own UDP builder follows the same setting
	n = dmrDataBuildUDP(true, 9, 10005, 5016, 5016, (const uint8_t *)"hi", 2, DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_UDPIP_COMPRESSION &&
	      dmrDataRxPacket.group && dmrDataRxPacket.length == 7 && dmrDataRxPacket.data[2] == 0x02);
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.srcPort == 5016 && udp.length == 2 && memcmp(udp.payload, "hi", 2) == 0);
	// Off: the full header
	dmrDataSetUdpCompression(DMR_UDPC_OFF);
	n = dmrDataBuildIP(false, 100, 10005, DMR_IP_PROTO_UDP, l4, sizeof(l4), DMR_TYPE_RATE_1_2, 2, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(n == 2 + 1 + 8 && feed(bursts, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_IP);
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.srcPort == 50000 && udp.length == 60);
	// A UDP length that disagrees with the datagram can't be compressed (the receiver would take the wrong length)
	dmrDataSetUdpCompression(DMR_UDPC_AUTO);
	l4[5] = sizeof(l4) + 2;
	n = dmrDataBuildIP(false, 100, 10005, DMR_IP_PROTO_UDP, l4, sizeof(l4), DMR_TYPE_RATE_1_2, 2, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_IP);
	// ... octets past a shorter UDP length are padding: dropped, the rest compressed
	l4[5] = 8 + 20;
	n = dmrDataBuildIP(false, 100, 10005, DMR_IP_PROTO_UDP, l4, sizeof(l4), DMR_TYPE_RATE_1_2, 2, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_UDPIP_COMPRESSION);
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.length == 20);
	l4[5] = sizeof(l4);

	static dmrDataPacket_t p;

	// The peripheral network (13.x.y.z, the host behind a radio, TS 102 361-3 5.1.1): address ID 1 in the compressed
	// header, SAID and DAID, and read back as those addresses. A group destination has none: the source alone
	static const struct
	{
		bool group;
		bool srcPc, dstPc;
		int ids;					// the SAID and DAID octet, -1: the full header
	} pcs[] = {
		{ false, true, false, 0x10 }, { false, false, true, 0x01 }, { false, true, true, 0x11 }, { true, true, false, 0x12 },
		{ true, true, true, -1 },
	};
	for (unsigned i = 0; i < sizeof(pcs) / sizeof(pcs[0]); i++)
	{
		const uint8_t *pdu;
		uint8_t sap;
		uint32_t srcIp = pcs[i].srcPc ? dmrDataPeripheralAddress(10005) : dmrDataIdAddress(false, 10005);
		uint32_t dstIp = pcs[i].dstPc ? dmrDataPeripheralAddress(100) : dmrDataIdAddress(pcs[i].group, 100);
		int len = dmrDataEncodeIP(pcs[i].group, 100, 10005, dstIp, srcIp, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4,
									sizeof(l4), true, 9, &pdu, &sap);

		CHECK((len > 0) && (sap == ((pcs[i].ids < 0) ? DMR_SAP_IP : DMR_SAP_UDPIP_COMPRESSION)));
		p.sap = sap;
		p.group = pcs[i].group;
		p.dst = 100;
		p.src = 10005;
		memcpy(p.data, pdu, len);
		p.length = len;
		CHECK((pcs[i].ids < 0) || (p.data[2] == pcs[i].ids));
		CHECK(dmrDataGetUDP(&p, &udp) && (udp.srcIp == srcIp) && (udp.dstIp == dstIp) && (udp.length == 60));
	}
	CHECK(dmrDataPeripheralAddress(0x01002715) == 0x0D002715u);

	// A reserved opcode isn't read
	p.sap = DMR_SAP_UDPIP_COMPRESSION;
	hex("0001000101", p.data);
	p.data[3] |= 0x80;
	p.length = 8;
	CHECK(!dmrDataGetUDP(&p, &udp));
}

// Ones' complement sum of 16-bit words from start (for the IPv4 and UDP checksum checks: a valid one sums to 0xFFFF)
static uint16_t onesSum(uint32_t start, const uint8_t *p, int length)
{
	uint32_t sum = start;
	for (int i = 0; i + 1 < length; i += 2) sum += (uint32_t)((p[i] << 8) | p[i + 1]);
	if (length & 1) sum += (uint32_t)(p[length - 1] << 8);
	while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
	return (uint16_t)sum;
}

static uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// A full header PDU (SAP 4) with a valid IPv4 header and, for UDP, a valid UDP checksum over its addresses
static bool validIp(const uint8_t *pdu, int n)
{
	if ((n < 20) || (pdu[0] != 0x45) || (onesSum(0, pdu, 20) != 0xFFFF) || (((pdu[2] << 8) | pdu[3]) != n))
	{
		return false;
	}
	if (pdu[9] != DMR_IP_PROTO_UDP)
	{
		return true;
	}
	return onesSum(onesSum(DMR_IP_PROTO_UDP + (n - 20), &pdu[12], 8), &pdu[20], n - 20) == 0xFFFF;
}

// Real IPv4 addresses (docs/spec/dmr-data.md 11.1): the compressed header only when both are the IDs' CAI addresses
static void testIpAddresses(void)
{
	const uint8_t *pdu;
	uint8_t sap, keep[200];
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	dmrDataUDP_t udp;
	dmrDataIP_t ip;
	const uint32_t CAI_SRC = 0x0C002715u;		// 12.0.39.21: ID 10005
	const uint32_t CAI_DST = 0x0C000064u;		// 12.0.0.100: ID 100
	const uint32_t OFF_NET = 0xC0A80A05u;		// 192.168.10.5

	CHECK(dmrDataIdAddress(false, 10005) == CAI_SRC && dmrDataIdAddress(true, 9) == 0xE1000009u);
	CHECK(dmrDataIdAddress(false, 0x1FFFFFF) == 0x0CFFFFFFu);// the ID's 24 bits
	CHECK(dmrDataIpIsId(CAI_SRC, false, 10005) && !dmrDataIpIsId(CAI_SRC, false, 10006));
	CHECK(dmrDataIpIsId(0xE1000009u, true, 9) && !dmrDataIpIsId(0x0C000009u, true, 9) && !dmrDataIpIsId(0xE1000009u, false, 9));
	// Exact: an off-net address with an ID's 24 bits under another first octet (10.0.39.21, 13.0.39.21) is not the ID's
	CHECK(!dmrDataIpIsId(0x0A002715u, false, 10005) && !dmrDataIpIsId(0x0D002715u, false, 10005));
	CHECK(!dmrDataIpIsId(OFF_NET, false, 100));

	uint8_t l4[8 + 20];
	l4[0] = 50000 >> 8; l4[1] = 50000 & 0xFF; l4[2] = 0; l4[3] = 161; l4[4] = 0; l4[5] = sizeof(l4); l4[6] = 0; l4[7] = 0;
	for (int i = 8; i < (int)sizeof(l4); i++) l4[i] = (uint8_t)(0x40 + i);

	// The IDs' addresses: SAP 3, the same bytes as the builder that derives them
	dmrDataSetUdpCompression(DMR_UDPC_AUTO);
	int n = dmrDataEncodeIP(false, 100, 10005, CAI_DST, CAI_SRC, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4), true,
							0x1234, &pdu, &sap);
	CHECK(n == 9 + 20 && sap == DMR_SAP_UDPIP_COMPRESSION);
	memcpy(keep, pdu, n);
	int m = dmrDataEncodeIP(false, 100, 10005, dmrDataIdAddress(false, 100), dmrDataIdAddress(false, 10005),
							DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4), true, 0x1234, &pdu, &sap);
	CHECK(m == n && memcmp(keep, pdu, n) == 0);
	// ... and with compression off the full header carries them, TTL 64
	n = dmrDataEncodeIP(false, 100, 10005, CAI_DST, CAI_SRC, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4), false,
						0x1234, &pdu, &sap);
	CHECK(n == 28 + 20 && sap == DMR_SAP_IP && validIp(pdu, n) && pdu[8] == 64);
	CHECK(be32(&pdu[12]) == CAI_SRC && be32(&pdu[16]) == CAI_DST);

	// Another destination address: the full header whatever the mode (all included), both checksums valid
	static const uint8_t modes[] = { DMR_UDPC_OFF, DMR_UDPC_AUTO, DMR_UDPC_ALL };
	for (unsigned i = 0; i < sizeof(modes); i++)
	{
		dmrDataSetUdpCompression(modes[i]);
		n = dmrDataEncodeIP(false, 100, 10005, OFF_NET, CAI_SRC, 37, DMR_IP_PROTO_UDP, l4, sizeof(l4),
							dmrDataUdpCompress(50000, 161), 0x0102, &pdu, &sap);
		CHECK(n == 28 + 20 && sap == DMR_SAP_IP && validIp(pdu, n));
		CHECK(be32(&pdu[12]) == CAI_SRC && be32(&pdu[16]) == OFF_NET && pdu[8] == 37);
	}
	// The fallback's UDP checksum over the off-net address: an odd payload length, and a host's UDP length past the
	// data (the length on the air is what was there)
	uint8_t odd[8 + 7];
	memcpy(odd, l4, sizeof(odd));
	odd[5] = sizeof(odd);
	odd[6] = 0x12; odd[7] = 0x34;// the host's checksum, over its own addresses: redone
	n = dmrDataEncodeIP(false, 100, 10005, OFF_NET, CAI_SRC, 64, DMR_IP_PROTO_UDP, odd, sizeof(odd), true, 3, &pdu, &sap);
	CHECK(n == 20 + sizeof(odd) && sap == DMR_SAP_IP && validIp(pdu, n) && pdu[27] != 0x34);
	odd[5] = sizeof(odd) + 4;
	n = dmrDataEncodeIP(false, 100, 10005, OFF_NET, CAI_SRC, 64, DMR_IP_PROTO_UDP, odd, sizeof(odd), true, 3, &pdu, &sap);
	CHECK(n == 20 + sizeof(odd) && sap == DMR_SAP_IP && validIp(pdu, n) && pdu[25] == sizeof(odd));
	// ... or another source address, also compressed as asked
	dmrDataSetUdpCompression(DMR_UDPC_ALL);
	n = dmrDataEncodeIP(false, 100, 10005, CAI_DST, OFF_NET, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4), true,
						1, &pdu, &sap);
	CHECK(sap == DMR_SAP_IP && validIp(pdu, n) && be32(&pdu[12]) == OFF_NET);
	// ... or the ID's 24 bits under another first octet (not 12 or 13, the radio and peripheral networks): not what a
	// receiver of SAP 3 rebuilds
	n = dmrDataEncodeIP(false, 100, 10005, 0x0E000064u, CAI_SRC, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4),
						true, 1, &pdu, &sap);
	CHECK(sap == DMR_SAP_IP);

	// A talkgroup: 225.x.y.z compresses, TTL 1; a multicast group of the host's keeps the full header
	n = dmrDataEncodeIP(true, 9, 10005, 0xE1000009u, CAI_SRC, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4), true,
						1, &pdu, &sap);
	CHECK(sap == DMR_SAP_UDPIP_COMPRESSION && pdu[2] == 0x02);
	n = dmrDataEncodeIP(true, 9, 10005, 0xEFFF0001u, CAI_SRC, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4), true,
						1, &pdu, &sap);
	CHECK(sap == DMR_SAP_IP && validIp(pdu, n) && pdu[8] == 1 && be32(&pdu[16]) == 0xEFFF0001u);
	// A host's TTL to a talkgroup is not kept: 1, so no gateway that hears it routes it on
	n = dmrDataEncodeIP(true, 9, 10005, 0xE1000009u, CAI_SRC, 5, DMR_IP_PROTO_UDP, l4, sizeof(l4), false, 1, &pdu, &sap);
	CHECK(sap == DMR_SAP_IP && pdu[8] == 1 && validIp(pdu, n));
	// ... to a radio it is
	n = dmrDataEncodeIP(false, 100, 10005, CAI_DST, CAI_SRC, 5, DMR_IP_PROTO_UDP, l4, sizeof(l4), false, 1, &pdu, &sap);
	CHECK(sap == DMR_SAP_IP && pdu[8] == 5 && validIp(pdu, n));

	// Over the air: SAP 4 carries both addresses back; another protocol too
	n = dmrDataEncodeIP(false, 100, 10005, OFF_NET, CAI_SRC, 64, DMR_IP_PROTO_UDP, l4, sizeof(l4), true, 9, &pdu, &sap);
	m = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, false, 100, 10005, pdu, n, DMR_TYPE_RATE_1_2, 0, bursts,
						   DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, m) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_IP);
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.srcIp == CAI_SRC && udp.dstIp == OFF_NET && udp.dstPort == 161 &&
		  udp.ttl == 64);
	const uint8_t echo[8] = { 8, 0, 0xF7, 0xFE, 0, 1, 0, 0 };
	n = dmrDataEncodeIP(false, 100, 10005, OFF_NET, 0x0A000001u, 64, DMR_IP_PROTO_ICMP, echo, sizeof(echo), false, 9,
						&pdu, &sap);
	m = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, false, 100, 10005, pdu, n, DMR_TYPE_RATE_1_2, 0, bursts,
						   DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, m) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataGetIP(&dmrDataRxPacket, &ip) && ip.srcIp == 0x0A000001u && ip.dstIp == OFF_NET && ip.protocol == 1 &&
		  ip.ttl == 64);
	// SAP 3 has no addresses: rebuilt from the IDs (a talkgroup's 225.x.y.z)
	dmrDataSetUdpCompression(DMR_UDPC_AUTO);
	m = dmrDataBuildUDP(true, 9, 10005, 5016, 5016, (const uint8_t *)"hi", 2, DMR_TYPE_RATE_1_2, 0, bursts,
						DMR_DATA_MAX_BURSTS);
	CHECK(feed(bursts, m) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_UDPIP_COMPRESSION);
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.srcIp == CAI_SRC && udp.dstIp == 0xE1000009u && udp.ttl == 1);
}

// The CRC-9 (B.3.10), vectors from a polynomial division of the clause's M(x) apart from this code
static void testCRC9(void)
{
	uint8_t d[22];

	memset(d, 0, sizeof(d));
	CHECK(dmrDataCRC9(d, 10, 0) == 0x1FF);
	for (int i = 0; i < 22; i++) d[i] = i;
	CHECK(dmrDataCRC9(d, 10, 0) == 0x0FC);
	CHECK(dmrDataCRC9(d, 10, 5) == 0x1C1);
	CHECK(dmrDataCRC9(d, 22, 3) == 0x142);
	memset(d, 0xFF, 16);
	CHECK(dmrDataCRC9(d, 16, 127) == 0x1D8);
}

static int dropBurst(dmrBurst_t *b, int n, int i)
{
	memmove(&b[i], &b[i + 1], (size_t)(n - i - 1) * sizeof(dmrBurst_t));
	return n - 1;
}

// Our confirmed packets (TS 102 361-1 9.2.1, 8.2.2.2) byte for byte against the vectors, and the selective retry
// round trip through the receiver: a bad block, a lost block, a CRC-32 failure with good blocks
static void testConfirmedTx(void)
{
	dmrBurst_t b[DMR_DATA_MAX_BURSTS], r[2];
	uint8_t pdu[8], want[12], flags[8];

	hex("0001000101", pdu);
	memcpy(&pdu[5], "\x4F\x44\x52", 3);
	CHECK(dmrDataConfirmedBlocks(8, DMR_TYPE_RATE_1_2) == 2 && dmrDataConfirmedBlockData(DMR_TYPE_RATE_3_4) == 16);
	int n = dmrDataBuildConfirmed(DMR_SAP_UDPIP_COMPRESSION, 100, 10005, pdu, 8, DMR_TYPE_RATE_1_2, 5, true, 0, 1, b, DMR_DATA_MAX_BURSTS);
	CHECK(n == 4 && b[0].dataType == DMR_TYPE_CSBK && b[0].payload[3] == 3);
	hex("433800006400271582581c55", want);
	CHECK(b[1].dataType == DMR_TYPE_DATA_HEADER && memcmp(b[1].payload, want, 12) == 0);
	hex("01ef00010001014f44520000", want);
	CHECK(b[2].dataType == DMR_TYPE_RATE_1_2 && b[2].length == 12 && memcmp(b[2].payload, want, 12) == 0);
	hex("03fb000000000000a4625e72", want);
	CHECK(memcmp(b[3].payload, want, 12) == 0);
	dumpBursts("confirmed-sap3", b, n);

	CHECK(feed(b, n) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.dpf == DMR_DPF_CONFIRMED && dmrDataRxPacket.firstTry && dmrDataRxPacket.sendSeq == 5 &&
	      dmrDataRxPacket.responseRequested && dmrDataRxPacket.length == 8 && memcmp(dmrDataRxPacket.data, pdu, 8) == 0);
	uint32_t mism = dmrDataRxCrc9Mismatches();

	// A longer one at rate 3/4: block 2 arrives with a bit error, so the receiver asks for it alone
	uint8_t big[100];
	for (int i = 0; i < (int)sizeof(big); i++) big[i] = (uint8_t)(i * 13);
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 2, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(n == 1 + 7);// 104 octets in 16: 7 blocks
	b[3].payload[9] ^= 0x10;
	CHECK(feed(b, n) == DMR_DATA_RX_RETRY);
	dmrDataRxRetryFlags(flags);
	CHECK(flags[0] == 0xFB && flags[1] == 0xFF && flags[7] == 0xFF);
	// The retry has only the asked for blocks, F clear, the same N(S)
	uint64_t missing = 0;
	for (int k = 0; k < 64; k++) if (!((flags[k / 8] >> (k % 8)) & 1)) missing |= 1ULL << k;
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 2, false, missing, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(n == 2 && (b[0].payload[8] == 0x01) && ((b[1].payload[0] >> 1) == 2));
	dmrDataRxReset();
	CHECK(dmrDataRxBurst(&b[0]) == DMR_DATA_RX_NONE);
	CHECK(dmrDataRxBurst(&b[1]) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.length == sizeof(big) && memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0 &&
	      !dmrDataRxPacket.firstTry);
	CHECK(dmrDataRxCrc9Mismatches() == mism);
	// The selective ACK itself (header and flags block against the vector), read back by the sender
	CHECK(dmrDataBuildResponse(DMR_SAP_IP, 10005, 100, DMR_RESPONSE_SACK(2), flags, r) == 2);
	CHECK(feed(r, 2) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.dpf == DMR_DPF_RESPONSE && dmrDataRxPacket.length == 8 &&
	      DMR_RESPONSE_CLASS(dmrDataRxPacket.response) == 2 && (dmrDataRxPacket.response & 7) == 2 &&
	      memcmp(dmrDataRxPacket.data, flags, 8) == 0);
	CHECK(dmrDataBuildResponse(DMR_SAP_UDPIP_COMPRESSION, 10005, 100, DMR_RESPONSE_SACK(5), (const uint8_t *)"\xfd\xff\xff\xff\xff\xff\xff\xff", r) == 2);
	hex("0130002715000064018533f4", want);
	CHECK(memcmp(r[0].payload, want, 12) == 0);
	hex("fdffffffffffffff00b6ae30", want);
	CHECK(r[1].dataType == DMR_TYPE_RATE_1_2 && memcmp(r[1].payload, want, 12) == 0);

	// A lost block (no burst at all): the reassembly is ended from outside, and the same retry completes it
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 3, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
	n = dropBurst(b, n, 5);// block 4
	CHECK(feed(b, n) == DMR_DATA_RX_NONE && dmrDataRxConfirmedActive());
	CHECK(dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY && !dmrDataRxConfirmedActive());
	dmrDataRxRetryFlags(flags);
	CHECK(flags[0] == 0xEF);
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 3, false, 1ULL << 4, 1, b, DMR_DATA_MAX_BURSTS);
	CHECK(feed(b, n) == DMR_DATA_RX_PACKET && memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);

	// Every CRC-9 good but the CRC-32 wrong (the sender's data changed between blocks): a NACK
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 4, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
	b[2].payload[5] ^= 1;
	uint16_t c9 = dmrDataCRC9(&b[2].payload[2], 16, 1) ^ DMR_CRC9_MASK_RATE_34;
	b[2].payload[0] = (1 << 1) | (c9 >> 8);
	b[2].payload[1] = c9 & 0xFF;
	CHECK(feed(b, n) == DMR_DATA_RX_NACK);

	// A modem that clears every block's CRC-9 (hal_dmr_modem_t.clears_crc9): blocks go by their serial numbers, a
	// lost one alone is asked for and its retry completes the packet; every block in with the CRC-32 wrong, a NACK
	{
		dmrDataSetClearedBitsRepair(true);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 7, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		n = dropBurst(b, n, 3);// block 2
		CHECK(feed(b, n) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
		dmrDataRxRetryFlags(flags);
		CHECK(flags[0] == 0xFB && flags[1] == 0xFF);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 7, false, 1ULL << 2, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		CHECK(feed(b, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.length == sizeof(big) &&
		      memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 0, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		b[4].payload[7] ^= 0x40;
		CHECK(feed(b, n) == DMR_DATA_RX_NACK);
		// A block the modem reports as failed, its serial number (another block's) and data wrong: it takes no good
		// block's place, and it alone is asked for
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 1, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		b[4].payload[0] = 1 << 1;// block 3 as block 1
		b[4].payload[7] ^= 0x40;
		b[4].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
		CHECK(feed(b, n) == DMR_DATA_RX_RETRY);
		dmrDataRxRetryFlags(flags);
		CHECK(flags[0] == 0xF7 && flags[1] == 0xFF);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 1, false, 1ULL << 3, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		CHECK(feed(b, n) == DMR_DATA_RX_PACKET && memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
		// The damaged serial number names a later block: the good one takes its place back
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 3, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		b[2].payload[0] = 4 << 1;// block 1 as block 4
		b[2].payload[7] ^= 0x40;
		b[2].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
		CHECK(feed(b, n) == DMR_DATA_RX_RETRY);
		dmrDataRxRetryFlags(flags);
		CHECK(flags[0] == 0xFD && flags[1] == 0xFF);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 3, false, 1ULL << 1, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		CHECK(feed(b, n) == DMR_DATA_RX_PACKET && memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
		// Every block in, one flagged and damaged: it alone is asked for, and a good one replaces it
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 4, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		b[3].payload[7] ^= 0x40;
		b[3].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
		CHECK(feed(b, n) == DMR_DATA_RX_RETRY);
		dmrDataRxRetryFlags(flags);
		CHECK(flags[0] == 0xFB && flags[1] == 0xFF);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 4, false, 1ULL << 2, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		CHECK(feed(b, n) == DMR_DATA_RX_PACKET && memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
		// Good blocks flagged: a whole packet completes, and one with a block lost does with that block alone sent again
		for (int lost = -1; lost <= 2; lost += 3) {
			n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 5, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
			for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
			b[1].flags = b[5].flags = b[n - 1].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
			if (lost >= 0) {
				n = dropBurst(b, n, 1 + lost);
				CHECK(feed(b, n) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
				n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 5, false, 1ULL << lost,
							  0, b, DMR_DATA_MAX_BURSTS);
				for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
				b[1].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
			}
			CHECK(feed(b, n) == DMR_DATA_RX_PACKET && memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
		}
		// A bad block taken for good while a good one is flagged each time: retries that don't help end in a NACK
		for (int t = 0; t < 3; t++) {
			bool first = t == 0;
			n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 6, first,
						  first ? 0 : 1ULL << 4, 0, b, DMR_DATA_MAX_BURSTS);
			for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
			b[first ? 5 : 1].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
			b[2].payload[7] ^= first ? 0x40 : 0;
			CHECK(feed(b, n) == ((t < 2) ? DMR_DATA_RX_RETRY : DMR_DATA_RX_NACK));
		}
		// Some chips report a good last block as failed, in the retry too: the CRC-32 decides
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 2, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		b[n - 1].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
		int blocks = n - 1;
		n = dropBurst(b, n, 3);
		CHECK(feed(b, n) == DMR_DATA_RX_NONE && dmrDataRxConfirmedEnd() == DMR_DATA_RX_RETRY);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 2, false,
					  (1ULL << 2) | (1ULL << (blocks - 1)), 0, b, DMR_DATA_MAX_BURSTS);
		for (int i = 1; i < n; i++) { b[i].payload[0] &= 0xFE; b[i].payload[1] = 0; }
		b[n - 1].flags = DMR_BURST_FLAG_RX_CRC_ERROR;
		CHECK(feed(b, n) == DMR_DATA_RX_PACKET && memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
		dmrDataSetClearedBitsRepair(false);
		dmrDataRxReset();
	}

	// A selective retry for a packet we don't hold (another packet came between): a NACK asks for the whole packet
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 6, false, 1ULL << 5, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(feed(b, n) == DMR_DATA_RX_NACK);

	// Too big for the packet buffer (606 octets fit: 61 blocks of 10), or for one selective ACK block (64 blocks)
	static uint8_t huge[DMR_DATA_MAX_PACKET];
	CHECK(dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, huge, 606, DMR_TYPE_RATE_1_2, 0, true, 0, 0, b, DMR_DATA_MAX_BURSTS) == 62);
	CHECK(dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, huge, 607, DMR_TYPE_RATE_1_2, 0, true, 0, 0, b, DMR_DATA_MAX_BURSTS) == 0);
	CHECK(dmrDataConfirmedBlocks(700, DMR_TYPE_RATE_1_2) == 0);
}

// Air time of typical packets, unconfirmed rate 1/2 with 2 preamble CSBKs (docs/spec/dmr-data.md 11.3): the bursts
// with the full and the compressed header. Printed for the spec, and checked
static int burstsFor(int userData, int perBlock)
{
	return 2 + 1 + ((userData + 4 + perBlock - 1) / perBlock);
}

static void testAirtime(void)
{
	uint8_t ars[DMR_ARS_MAX_PDU];
	int arsLen = dmrDataBuildARSRegistration(9991234, ars);
	struct { const char *what; int payload; int header3; } t[] = {
		{ "ARS registration (7 digit ID)", arsLen, 9 },
		{ "TMS, 16 characters", 6 + 32, 5 },		// ID 98 both ways
		{ "TMS ACK", 5, 5 },
		{ "LRRP immediate answer with a position", 26, 9 },
		{ "SNMP GET, 60 octets", 60, 9 },
		{ "SNMP response, 120 octets", 120, 9 },
		{ "ETSI LIP short report, 9 octets", 9, 5 },
	};

	printf("# airtime: packet, user octets, bursts SAP 4 / SAP 3 at rate 1/2 (2 preambles), confirmed rate 1/2\n");
	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
	{
		int full = 28 + t[i].payload, comp = t[i].header3 + t[i].payload;
		printf("# airtime %s: %d / %d bursts, confirmed %d / %d\n", t[i].what, burstsFor(full, 12), burstsFor(comp, 12),
		       burstsFor(full, 10), burstsFor(comp, 10));
	}
	CHECK(arsLen == 14);
	CHECK(burstsFor(28 + 60, 12) == 11 && burstsFor(9 + 60, 12) == 10);
}

// Bursts to 33 byte MMDVM frames and back, the frames are printed for the external decoder
static void testFrames(void)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int n = dmrDataBuildTMS(false, 235, 9997008, "frame test", 1, true, DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);
	uint8_t frame[33];
	dmrBurst_t back;

	printf("# frames cc=7\n");
	for (int i = 0; i < n; i++)
	{
		CHECK(dmrDataBurstToFrame(&bursts[i], 7, frame));
		CHECK(dmrDataFrameToBurst(bursts[i].dataType, frame, &back));
		CHECK(memcmp(back.payload, bursts[i].payload, 12) == 0);
		printf("F %d ", bursts[i].dataType);
		for (int j = 0; j < 33; j++)
		{
			printf("%02x", frame[j]);
		}
		printf("\n");
	}
}

// Rate 3/4 (Trellis) and Rate 1 frames: round trips, the Trellis code corrects errors, and the frames are printed
// ("C dt payload frame") for an independent decoder
static void testCodedFrames(void)
{
	uint32_t seed = 12345;
	int pairsCorrected = 0;

	printf("# coded frames cc=2\n");
	for (int n = 0; n < 40; n++)
	{
		dmrBurst_t burst = { .dataType = (n & 1) ? DMR_TYPE_RATE_1 : DMR_TYPE_RATE_3_4, .flags = DMR_BURST_FLAG_MCU_CRC };
		dmrBurst_t back;
		uint8_t frame[33];

		burst.length = (burst.dataType == DMR_TYPE_RATE_1) ? 24 : 18;
		for (int i = 0; i < burst.length; i++)
		{
			seed = (seed * 1103515245u) + 12345u;
			burst.payload[i] = (n == 0) ? 0 : ((n == 2) ? 0xFF : (seed >> 16));
		}

		CHECK(dmrDataBurstToFrame(&burst, 2, frame));
		CHECK(dmrDataFrameToBurst(burst.dataType, frame, &back));
		CHECK(back.length == burst.length && memcmp(back.payload, burst.payload, burst.length) == 0);

		printf("C %d ", burst.dataType);
		for (int i = 0; i < burst.length; i++)
		{
			printf("%02x", burst.payload[i]);
		}
		printf(" ");
		for (int i = 0; i < 33; i++)
		{
			printf("%02x", frame[i]);
		}
		printf("\n");

		if (burst.dataType == DMR_TYPE_RATE_3_4)
		{
			// Any one bit error in the info bits is corrected. Of two, hard decision decoding corrects most (a reference
			// decoder corrects exactly the same pairs: 421 of these 560)
			for (int e = 0; e < 196; e += 7)
			{
				uint8_t bad[33];
				int p1 = (e < 98) ? e : (e + 68);
				int p2 = ((e + 101) % 196 < 98) ? ((e + 101) % 196) : (((e + 101) % 196) + 68);

				memcpy(bad, frame, 33);
				bad[p1 >> 3] ^= 0x80 >> (p1 & 7);
				CHECK(dmrDataFrameToBurst(DMR_TYPE_RATE_3_4, bad, &back) && memcmp(back.payload, burst.payload, 18) == 0);
				bad[p2 >> 3] ^= 0x80 >> (p2 & 7);
				dmrDataFrameToBurst(DMR_TYPE_RATE_3_4, bad, &back);
				pairsCorrected += (memcmp(back.payload, burst.payload, 18) == 0);
			}
		}
	}

	printf("# Trellis: %d of 560 two bit errors corrected\n", pairsCorrected);
	CHECK(pairsCorrected == 421);

	dmrBurst_t wrong = { .dataType = DMR_TYPE_RATE_3_4, .length = 12 };
	uint8_t frame[33];
	CHECK(!dmrDataBurstToFrame(&wrong, 2, frame));
}

// Received payloads too short for their own headers: the ARS PDU's length octets read only when they are there
// (exact-size heap copies: ASan sees a read past the end), an IPv4 header length under 20 octets isn't UDP
static void testShortPayloads(void)
{
	uint8_t *one = fuzz_exact((const uint8_t *)"\x00", 1);
	uint8_t *none = fuzz_exact(NULL, 0);
	bool accepted;
	uint16_t refresh;
	CHECK(dmrDataDecodeARS(one, 1) == -1);
	CHECK(dmrDataDecodeARS(none, 0) == -1);
	CHECK(!dmrDataDecodeARSResponse(one, 1, &accepted, &refresh));
	free(one);
	free(none);
	uint8_t *two = fuzz_exact((const uint8_t *)"\x00\x02\xBF", 3);	// says 2 octets, has 1
	CHECK(dmrDataDecodeARS(two, 3) == -1);
	free(two);

	// SAP 4 with IHL 0 or 4 (0, 16 octets): not a UDP datagram, whatever follows
	dmrDataPacket_t p;
	dmrDataUDP_t udp;
	memset(&p, 0, sizeof(p));
	p.sap = DMR_SAP_IP;
	p.length = 40;
	p.data[9] = 17;
	for (int ihl = 0; ihl < 5; ihl++)
	{
		p.data[0] = 0x40 | ihl;
		CHECK(!dmrDataGetUDP(&p, &udp));
	}
	p.data[0] = 0x45;
	p.data[3] = 40;
	CHECK(dmrDataGetUDP(&p, &udp) && (udp.length == 12));
	p.data[6] = 0x20;// MF: the first fragment is not the datagram
	CHECK(!dmrDataGetUDP(&p, &udp));
}

// The decoders of what arrives over the air, on mutated payloads: text in every DD / UDT format into small text
// buffers (always terminated within them), IP / UDP layer 4 always inside the packet, TMS, ARS and IP text from
// exact-size heap copies (RFOUNDRY_FUZZ_ITERS)
static void fuzzDecoders(fuzz_t *f, long iters, long *bad)
{
	static dmrDataPacket_t p;
	uint8_t seed[64] = { 0x45, 0x00, 0x00, 0x30, 0x12, 0x34, 0x40, 0x00, 0x40, 0x11, 0x00, 0x00, 0x0C, 0x00, 0x27, 0x15,
			     0x0E, 0x00, 0x00, 0x5B, 0x0F, 0xA7, 0x0F, 0xA7, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x16, 0xE0, 0x00,
			     0x80, 0x04, 'h', 0, 'i', 0, 0xD8, 0x3D, 0xDE, 0x00, 0xC3, 0xA9, 0xE2, 0x82, 0xAC, 0x00 };
	static const uint8_t formats[] = { DMR_DD_7BIT, DMR_DD_ISO8859_1, 0x05, DMR_DD_UTF8, DMR_DD_UTF16, DMR_DD_UTF16BE,
					   DMR_DD_UTF16LE, DMR_UDT_FORMAT_ISO7, DMR_UDT_FORMAT_ISO8, DMR_UDT_FORMAT_UTF16BE, 0x3F };
	uint8_t buf[DMR_DATA_MAX_PACKET];

	for (long i = 0; i < iters; i++)
	{
		memcpy(buf, seed, sizeof(seed));
		int n = fuzz_mutate(f, buf, 48, sizeof(buf));
		memset(&p, 0, sizeof(p));
		memcpy(p.data, buf, n);
		p.length = n;
		p.sap = (fuzz_below(f, 2) == 0) ? DMR_SAP_IP : DMR_SAP_UDPIP_COMPRESSION;
		p.dpf = (fuzz_below(f, 2) == 0) ? DMR_DPF_DEFINED_SHORT : DMR_DPF_UDT;
		p.ddFormat = formats[fuzz_below(f, sizeof(formats))];
		p.padBits = (uint8_t)fuzz_below(f, 128);

		char text[17];
		int size = 1 + (int)fuzz_below(f, sizeof(text) - 1);
		memset(text, 0x7E, sizeof(text));
		if (dmrDataDecodeEtsiText(&p, text, size) && (memchr(text, 0, size) == NULL))
		{
			(*bad)++;
		}
		if (text[size] != 0x7E && size < (int)sizeof(text))
		{
			(*bad)++;// written past the size given
		}
		dmrDataIP_t ip;
		if (dmrDataGetIP(&p, &ip) && ((ip.payload < p.data) || (ip.length < 0) || (ip.payload + ip.length > p.data + p.length)))
		{
			(*bad)++;
		}
		dmrDataUDP_t udp;
		if (dmrDataGetUDP(&p, &udp) && ((udp.payload < p.data) || (udp.length < 0) || (udp.payload + udp.length > p.data + p.length)))
		{
			(*bad)++;
		}
		uint8_t *q = fuzz_exact(buf, n);
		dmrDataTMS_t tms;
		if (dmrDataDecodeTMS(q, n, &tms) && (memchr(tms.text, 0, sizeof(tms.text)) == NULL))
		{
			(*bad)++;
		}
		int ars = dmrDataDecodeARS(q, n);
		bool accepted;
		uint16_t refresh;
		dmrDataDecodeARSResponse(q, n, &accepted, &refresh);
		if (dmrDataDecodeIPText(q, n, text, size) && (memchr(text, 0, size) == NULL))
		{
			(*bad)++;
		}
		(*bad) += (ars < -1) || (ars > 15);
		free(q);
	}
}

// Whole packets on air with bursts mutated, dropped, repeated or retyped, headers' CRC made good again half the time,
// into the receive state machine: a finished packet's length is within DMR_DATA_MAX_PACKET and the decoders take it
static void fuzzBursts(fuzz_t *f, long iters, long *bad, long *packets)
{
	static dmrBurst_t seeds[6][DMR_DATA_MAX_BURSTS], b[DMR_DATA_MAX_BURSTS * 2];
	int count[6];
	uint8_t pdu[60];
	for (int i = 0; i < (int)sizeof(pdu); i++) pdu[i] = (uint8_t)(i * 7);
	count[0] = dmrDataBuildUDP(false, 9998100, 9996543, 4001, 4001, pdu, 30, DMR_TYPE_RATE_1_2, 0, seeds[0], DMR_DATA_MAX_BURSTS);
	count[1] = dmrDataBuildTMS(false, 9996543, 9998100, "fuzz text", 3, true, DMR_TYPE_RATE_3_4, 0, seeds[1], DMR_DATA_MAX_BURSTS);
	count[2] = dmrDataBuildEtsiText(true, 91, 9996543, "short data", false, 0, seeds[2], DMR_DATA_MAX_BURSTS);
	dmrDataLocation_t loc = { .fixValid = true, .north = true, .latDegrees = 33, .latMinutes10000 = 461230, .lonDegrees = 84,
				  .lonMinutes10000 = 231234, .speedKnots = 12 };
	count[3] = dmrDataBuildUDTLocation(false, 9998100, 9996543, &loc, 0, seeds[3], DMR_DATA_MAX_BURSTS);
	count[4] = dmrDataBuildIPText(false, 9998100, 9996543, "ip text", DMR_TYPE_RATE_1, 0, seeds[4], DMR_DATA_MAX_BURSTS);
	count[5] = dmrDataBuildConfirmed(DMR_SAP_IP, 9998100, 9996543, pdu, 40, DMR_TYPE_RATE_1_2, 1, true, ~0ull, 0, seeds[5], DMR_DATA_MAX_BURSTS);

	for (long i = 0; i < iters; i++)
	{
		int s = (int)fuzz_below(f, 6), n = 0;
		for (int k = 0; k < count[s] && n < (int)(sizeof(b) / sizeof(b[0])); k++)
		{
			uint32_t op = fuzz_below(f, 12);
			if (op == 0)
			{
				continue;// dropped
			}
			b[n] = seeds[s][k];
			if (op == 1 && n + 1 < (int)(sizeof(b) / sizeof(b[0])))
			{
				b[n + 1] = b[n];// repeated
				n++;
			}
			else if (op == 2)
			{
				b[n].dataType = (uint8_t)fuzz_below(f, 12);
			}
			else if (op <= 5)
			{
				int len = fuzz_mutate(f, b[n].payload, b[n].length, DMR_BURST_PAYLOAD_MAX);
				b[n].length = (uint8_t)len;
				if ((b[n].dataType == DMR_TYPE_DATA_HEADER) && (len >= 12) && (fuzz_below(f, 2) == 0))
				{
					addHeaderCRC(b[n].payload);
					b[n].payload[10] ^= 0xCC;
					b[n].payload[11] ^= 0xCC;
				}
			}
			n++;
		}
		dmrDataRxReset();
		for (int k = 0; k < n; k++)
		{
			dmrDataRxResult_t r = dmrDataRxBurst(&b[k]);
			if (r == DMR_DATA_RX_PACKET)
			{
				(*packets)++;
				if (dmrDataRxPacket.length > DMR_DATA_MAX_PACKET)
				{
					(*bad)++;
				}
				char text[40];
				dmrDataUDP_t udp;
				dmrDataIP_t ip;
				dmrDataDecodeEtsiText(&dmrDataRxPacket, text, sizeof(text));
				if (dmrDataGetUDP(&dmrDataRxPacket, &udp) &&
						(udp.payload + udp.length > dmrDataRxPacket.data + dmrDataRxPacket.length))
				{
					(*bad)++;
				}
				if (dmrDataGetIP(&dmrDataRxPacket, &ip) && (ip.payload + ip.length > dmrDataRxPacket.data + dmrDataRxPacket.length))
				{
					(*bad)++;
				}
			}
		}
		dmrDataRxConfirmedEnd();
	}
}

static void testFuzz(void)
{
	fuzz_t f;
	long bad = 0, packets = 0;
	fuzz_init(&f, 0x444D5244u);
	fuzzDecoders(&f, fuzz_iters(30000), &bad);
	CHECK(bad == 0);
	bad = 0;
	fuzzBursts(&f, fuzz_iters(10000), &bad, &packets);
	CHECK(bad == 0 && packets > 0);
	printf("# dmr data fuzz: %ld packets reassembled from mutated bursts\n", packets);
}

// ETSI text with a response requested through a modem that cleared each block's CRC-9 bits (octet 0 bit 0, octet 1):
// the receiver solves them from the CRC-32 up to 3 blocks; 4 blocks, or a bit broken elsewhere, stay a CRC error
static void testClearedBits(void)
{
	dmrBurst_t b[DMR_DATA_MAX_BURSTS];
	const char *texts[] = { "Hi", "RadioFoundry ET", "RadioFoundry ETSI 1234" };	// 1, 2, 3 blocks

	// Only for a modem that clears them (hal_dmr_modem_t.clears_crc9)
	int n = dmrDataBuildEtsiText(false, 100, 10005, texts[1], true, 0, b, DMR_DATA_MAX_BURSTS);
	for (int i = 1; i < n; i++)
	{
		b[i].payload[0] &= 0xFE;
		b[i].payload[1] = 0;
	}
	CHECK(feed(b, n) == DMR_DATA_RX_ERROR);
	dmrDataSetClearedBitsRepair(true);

	for (unsigned t = 0; t < 3; t++)
	{
		int n = dmrDataBuildEtsiText(false, 100, 10005, texts[t], true, 0, b, DMR_DATA_MAX_BURSTS);
		CHECK(n == 2 + (int)t);
		for (int i = 1; i < n; i++)
		{
			b[i].payload[0] &= 0xFE;
			b[i].payload[1] = 0;
		}
		CHECK(feed(b, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.length == (int)strlen(texts[t]) &&
		      memcmp(dmrDataRxPacket.data, texts[t], strlen(texts[t])) == 0);
	}

	// More blocks: 9 unknowns each, more than the 32 equations
	const char *longer = "RadioFoundry ETSI text that needs four blocks";
	n = dmrDataBuildEtsiText(false, 100, 10005, longer, true, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(n >= 5);
	for (int i = 1; i < n; i++)
	{
		b[i].payload[0] &= 0xFE;
		b[i].payload[1] = 0;
	}
	CHECK(feed(b, n) == DMR_DATA_RX_ERROR);

	// The bits cleared and one more broken elsewhere: the spare equations catch it
	n = dmrDataBuildEtsiText(false, 100, 10005, texts[1], true, 0, b, DMR_DATA_MAX_BURSTS);
	for (int i = 1; i < n; i++)
	{
		b[i].payload[0] &= 0xFE;
		b[i].payload[1] = 0;
	}
	b[2].payload[5] ^= 0x04;
	CHECK(feed(b, n) == DMR_DATA_RX_ERROR);

	// Without A the repair isn't tried
	n = dmrDataBuildEtsiText(false, 100, 10005, texts[1], false, 0, b, DMR_DATA_MAX_BURSTS);
	for (int i = 1; i < n; i++)
	{
		b[i].payload[1] = 0;
	}
	CHECK(feed(b, n) == DMR_DATA_RX_ERROR);
	dmrDataSetClearedBitsRepair(false);
}

// Data privacy (dmr-data.md 13): a two-octet repeating keystream as the static schemes use, so the layer is tested
// without a scheme's code
static int cryptCalls;

static bool testCrypt(const void *ctx, uint8_t alg, uint32_t mi, uint8_t *data, int length)
{
	uint16_t k = *(const uint16_t *)ctx;

	cryptCalls++;
	if ((alg != DMR_DATA_ALG_BASIC) || (mi != 0))
	{
		return false;
	}
	for (int i = 0; i < length; i++)
	{
		data[i] ^= (i & 1) ? (k & 0xFF) : (k >> 8);
	}
	return true;
}

static void testPrivacy(void)
{
	static const uint16_t key = 0x2503, otherKey = 0x1F00;
	dmrDataPrivacy_t on = { DMR_DATA_PRIVACY_ENCRYPT, DMR_DATA_ALG_BASIC, testCrypt, &key };
	dmrDataPrivacy_t block = { DMR_DATA_PRIVACY_BLOCK, 0, NULL, NULL };
	dmrDataPrivacy_t other = { DMR_DATA_PRIVACY_ENCRYPT, DMR_DATA_ALG_BASIC, testCrypt, &otherKey };
	dmrBurst_t b[DMR_DATA_MAX_BURSTS], plain[DMR_DATA_MAX_BURSTS];
	uint8_t pdu[40], want[12];

	for (int i = 0; i < (int)sizeof(pdu); i++) pdu[i] = (uint8_t)(0x45 + i * 7);

	// Unconfirmed: the privacy header after the first, counted in its blocks to follow; the blocks encrypted
	dmrDataSetPrivacy(NULL);
	int np = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_IP, false, 100, 10005, pdu, sizeof(pdu), DMR_TYPE_RATE_1_2, 1,
								plain, DMR_DATA_MAX_BURSTS);
	CHECK(dmrDataPrivacyBursts() == 0 && dmrDataPacketBursts(sizeof(pdu), DMR_TYPE_RATE_1_2) == np - 1);
	dmrDataSetPrivacy(&on);
	CHECK(dmrDataPrivacyBursts() == 1 && dmrDataPacketBursts(sizeof(pdu), DMR_TYPE_RATE_1_2) == np);
	int n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_IP, false, 100, 10005, pdu, sizeof(pdu), DMR_TYPE_RATE_1_2, 1,
								b, DMR_DATA_MAX_BURSTS);
	CHECK(n == np + 1);
	CHECK(b[0].dataType == DMR_TYPE_CSBK && b[0].payload[3] == n - 1);
	CHECK(b[1].dataType == DMR_TYPE_DATA_HEADER && (b[1].payload[8] & 0x7F) == (plain[1].payload[8] & 0x7F) + 1);
	CHECK((b[1].payload[1] >> 4) == DMR_SAP_IP);// the first header keeps the user data's SAP
	// SAP 4 | DPF 15, MFID 0x10, algorithm 0 encrypted, key ID 0, no message indicator
	hex("4f1001000000000000000000", want);
	addHeaderCRC(want);
	want[10] ^= 0xCC;
	want[11] ^= 0xCC;
	CHECK(b[2].dataType == DMR_TYPE_DATA_HEADER && memcmp(b[2].payload, want, 12) == 0);
	CHECK(dmr_crc16_ok(b[2].payload, DMR_CRC_MASK_DATA_HDR));
	// The user data XORed from its first octet (0x45 ^ 0x25, 0x4C ^ 0x03), the pad octets clear, the CRC-32 over the
	// encrypted octets
	CHECK(b[3].payload[0] == (0x45 ^ 0x25) && b[3].payload[1] == (0x4C ^ 0x03));
	uint8_t all[DMR_DATA_MAX_PACKET];
	int len = 0;
	for (int i = 3; i < n; i++) { memcpy(&all[len], b[i].payload, 12); len += 12; }
	CHECK(len == 48 && all[40] == 0 && all[41] == 0 && all[42] == 0 && all[43] == 0);// 4 pad octets
	uint32_t crc = dmrDataCRC32(all, 44);
	CHECK(all[44] == (crc & 0xFF) && all[47] == (crc >> 24));
	dumpBursts("privacy-unconfirmed", b, n);
	CHECK(dmrDataPrivacyAllows(b, n));
	CHECK(!dmrDataPrivacyAllows(plain, np));// the same packet without the header is held back
	CHECK(dmrDataPrivacyEncrypted(b, n) && !dmrDataPrivacyEncrypted(plain, np));

	// Received with the key: decrypted, the SAP the first header's
	cryptCalls = 0;
	CHECK(feed(b, n) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.privacy.present && dmrDataRxPacket.privacy.encrypted && dmrDataRxPacket.privacy.alg == 0 &&
	      dmrDataRxPacket.privacy.sap == DMR_SAP_IP && dmrDataRxPacket.decrypted && cryptCalls == 1);
	CHECK(dmrDataRxPacket.sap == DMR_SAP_IP && dmrDataRxPacket.length == sizeof(pdu) &&
	      memcmp(dmrDataRxPacket.data, pdu, sizeof(pdu)) == 0);
	// Without a key, or with no privacy: the CRC-32 still passes, the data stays encrypted
	dmrDataSetPrivacy(NULL);
	CHECK(feed(b, n) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.privacy.encrypted && !dmrDataRxPacket.decrypted && dmrDataRxPacket.data[0] == (0x45 ^ 0x25));
	// A clear packet after it carries no privacy
	CHECK(feed(plain, np) == DMR_DATA_RX_PACKET);
	CHECK(!dmrDataRxPacket.privacy.present && !dmrDataRxPacket.decrypted && memcmp(dmrDataRxPacket.data, pdu, 40) == 0);
	// Another key of the same scheme decrypts to the wrong octets (the receiver's IP checks drop it)
	dmrDataSetPrivacy(&other);
	CHECK(feed(b, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.decrypted && memcmp(dmrDataRxPacket.data, pdu, 40) != 0);

	// SAP 9 in the first header: the user data's SAP is the second header's
	dmrDataSetPrivacy(&on);
	dmrBurst_t s9[DMR_DATA_MAX_BURSTS];
	memcpy(s9, b, sizeof(dmrBurst_t) * n);
	s9[1].payload[1] = (uint8_t)((DMR_SAP_PROPRIETARY << 4) | (s9[1].payload[1] & 0x0F));
	memcpy(want, s9[1].payload, 10);
	addHeaderCRC(want);
	s9[1].payload[10] = want[10] ^ 0xCC;
	s9[1].payload[11] = want[11] ^ 0xCC;
	CHECK(feed(s9, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.sap == DMR_SAP_IP && dmrDataRxPacket.decrypted &&
	      memcmp(dmrDataRxPacket.data, pdu, sizeof(pdu)) == 0);
	// A second header with a bad CRC ends the packet
	memcpy(s9, b, sizeof(dmrBurst_t) * n);
	s9[2].payload[5] ^= 1;
	CHECK(feed(s9, 3) == DMR_DATA_RX_ERROR);
	// An MFID 0x10 second header with SAP 1 is not a privacy header
	memcpy(s9, b, sizeof(dmrBurst_t) * n);
	hex("1f1002000000000000000000", want);
	addHeaderCRC(want);
	want[10] ^= 0xCC;
	want[11] ^= 0xCC;
	memcpy(s9[2].payload, want, 12);
	CHECK(feed(s9, n) == DMR_DATA_RX_PACKET && !dmrDataRxPacket.privacy.present && !dmrDataRxPacket.decrypted);

	// Confirmed, with a selective retry: the privacy header in every transmission, blocks to follow count it
	uint8_t big[100], flags[8];
	for (int i = 0; i < (int)sizeof(big); i++) big[i] = (uint8_t)(i * 13 + 1);
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 2, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(n == 1 + 1 + 7 && (b[0].payload[8] & 0x7F) == 8);
	CHECK(b[1].dataType == DMR_TYPE_DATA_HEADER && b[1].payload[0] == 0x4F && b[1].payload[2] == 0x01);
	CHECK(memcmp(&b[2].payload[2], big, 16) != 0);
	CHECK(dmrDataPrivacyAllows(b, n));
	b[4].payload[9] ^= 0x10;// block 2
	CHECK(feed(b, n) == DMR_DATA_RX_RETRY);
	dmrDataRxRetryFlags(flags);
	CHECK(flags[0] == 0xFB);
	dmrBurst_t retry[3];
	n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 2, false, 1ULL << 2, 0, retry,
								3);
	CHECK(n == 3 && (retry[0].payload[8] & 0x7F) == 2 && retry[1].payload[0] == 0x4F && ((retry[2].payload[0] >> 1) == 2));
	dmrDataRxReset();
	CHECK(dmrDataRxBurst(&retry[0]) == DMR_DATA_RX_NONE && dmrDataRxBurst(&retry[1]) == DMR_DATA_RX_NONE);
	CHECK(dmrDataRxBurst(&retry[2]) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.length == sizeof(big) && dmrDataRxPacket.decrypted &&
	      memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
	// A retry's second header with a bad CRC: the blocks held from the first try are kept, the packet completes
	CHECK(feed(b, 9) == DMR_DATA_RX_RETRY);
	retry[1].payload[5] ^= 1;
	dmrDataRxReset();
	CHECK(dmrDataRxBurst(&retry[0]) == DMR_DATA_RX_NONE && dmrDataRxBurst(&retry[1]) == DMR_DATA_RX_NONE);
	CHECK(dmrDataRxBurst(&retry[2]) == DMR_DATA_RX_PACKET);
	CHECK(dmrDataRxPacket.decrypted && memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
	// Every block of the first try lost, then the whole packet again with its privacy header lost, bad or good: the
	// first try's counts
	for (int second = 0; second < 3; second++)
	{
		n = dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 2, true, 0, 0, b,
									DMR_DATA_MAX_BURSTS);
		CHECK(feed(b, 2) == DMR_DATA_RX_NONE);
		CHECK(dmrDataRxConfirmedEnd() != DMR_DATA_RX_PACKET);
		dmrDataRxReset();
		CHECK(dmrDataBuildConfirmed(DMR_SAP_IP, 100, 10005, big, sizeof(big), DMR_TYPE_RATE_3_4, 2, false, 0x7F, 0, b,
									DMR_DATA_MAX_BURSTS) == n);
		b[1].payload[5] ^= (second == 1) ? 1 : 0;
		dmrDataRxResult_t last = DMR_DATA_RX_NONE;
		for (int i = 0; i < n; i++)
		{
			if ((i != 1) || (second != 0)) last = dmrDataRxBurst(&b[i]);
		}
		if (last == DMR_DATA_RX_NONE) last = dmrDataRxConfirmedEnd();
		CHECK(last == DMR_DATA_RX_PACKET && dmrDataRxPacket.length == sizeof(big) && dmrDataRxPacket.decrypted &&
		      memcmp(dmrDataRxPacket.data, big, sizeof(big)) == 0);
	}

	// What may go out: responses and CSBKs always; UDT can't carry the header; nothing with data under a blocking scheme
	dmrBurst_t r[2], u[8];
	CHECK(dmrDataBuildResponse(DMR_SAP_IP, 10005, 100, DMR_RESPONSE_ACK(2), NULL, r) >= 1);
	CHECK(!dmrDataPrivacyEncrypted(r, 1));
	dmrDataLocation_t loc;
	memset(&loc, 0, sizeof(loc));
	int nu = dmrDataBuildUDTLocation(false, 100, 10005, &loc, 1, u, 8);
	CHECK(nu > 0 && !dmrDataPrivacyAllows(u, nu));
	CHECK(dmrDataPrivacyAllows(r, 1) && dmrDataPrivacyAllows(u, 1));// the preamble CSBK alone
	dmrDataSetPrivacy(&block);
	CHECK(dmrDataPrivacyBursts() == 0);
	n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_IP, false, 100, 10005, pdu, sizeof(pdu), DMR_TYPE_RATE_1_2, 1,
							b, DMR_DATA_MAX_BURSTS);
	CHECK(n == np && memcmp(b[2].payload, plain[2].payload, 12) == 0);// built clear: the service holds it back
	CHECK(!dmrDataPrivacyAllows(b, n) && !dmrDataPrivacyAllows(u, nu));
	CHECK(dmrDataPrivacyAllows(r, 1) && dmrDataPrivacyAllows(u, 1));
	dmrDataSetPrivacy(NULL);
	CHECK(dmrDataPrivacyAllows(b, n) && dmrDataPrivacyAllows(u, nu));
}

// The encoder and the burst builders work in one buffer: an encrypted packet is counted by the lengths it had before,
// and a build that refuses leaves the packet for the next (ipTransmit falls back from confirmed to unconfirmed)
static void testOneBuffer(void)
{
	static const uint16_t key = 0x2503;
	dmrDataPrivacy_t on = { DMR_DATA_PRIVACY_ENCRYPT, DMR_DATA_ALG_BASIC, testCrypt, &key };
	dmrBurst_t b[DMR_DATA_MAX_BURSTS], want[DMR_DATA_MAX_BURSTS];
	dmrDataIpTxStats_t clear, st;
	uint8_t l4[8 + 60] = { 50000 >> 8, 50000 & 0xFF, 0, 161, 0, sizeof(l4) };
	const uint8_t *pdu;
	uint8_t sap;

	for (int i = 8; i < (int)sizeof(l4); i++) l4[i] = (uint8_t)(0x30 + i);
	memset(b, 0, sizeof(b));
	memset(want, 0, sizeof(want));
	dmrDataSetUdpCompression(DMR_UDPC_AUTO);
	dmrDataSetPrivacy(NULL);
	dmrDataResetIpTxStats();
	CHECK(dmrDataBuildIP(false, 100, 10005, DMR_IP_PROTO_UDP, l4, sizeof(l4), DMR_TYPE_RATE_1_2, 0, b, DMR_DATA_MAX_BURSTS) > 0);
	dmrDataGetIpTxStats(&clear);
	dmrDataSetPrivacy(&on);
	dmrDataResetIpTxStats();
	CHECK(dmrDataBuildIP(false, 100, 10005, DMR_IP_PROTO_UDP, l4, sizeof(l4), DMR_TYPE_RATE_1_2, 0, b, DMR_DATA_MAX_BURSTS) > 0);
	dmrDataGetIpTxStats(&st);
	CHECK(st.sap3 == 1 && st.octetsSaved == 19 && memcmp(&st, &clear, sizeof(st)) == 0);

	int n = dmrDataEncodeIP(false, 100, 10005, dmrDataIdAddress(false, 100), dmrDataIdAddress(false, 10005),
							DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4), true, 7, &pdu, &sap);
	int nw = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, false, 100, 10005, pdu, n, DMR_TYPE_RATE_1_2, 0, want, DMR_DATA_MAX_BURSTS);
	n = dmrDataEncodeIP(false, 100, 10005, dmrDataIdAddress(false, 100), dmrDataIdAddress(false, 10005),
						DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, l4, sizeof(l4), true, 7, &pdu, &sap);
	CHECK(dmrDataBuildConfirmed(sap, 100, 10005, pdu, n, DMR_TYPE_RATE_1_2, 0, true, ~0ULL, 0, b, 3) == 0);
	CHECK(dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, false, 100, 10005, pdu, n, DMR_TYPE_RATE_1_2, 0, b, 3) == 0);
	int nb = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, false, 100, 10005, pdu, n, DMR_TYPE_RATE_1_2, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(nw > 0 && nb == nw && memcmp(b, want, (size_t)nw * sizeof(b[0])) == 0);

	// The same for a datagram built from its payload: encrypted, it counts what it counts in the clear
	dmrDataSetPrivacy(NULL);
	dmrDataResetIpTxStats();
	CHECK(dmrDataBuildUDP(false, 100, 10005, 50000, 161, &l4[8], sizeof(l4) - 8, DMR_TYPE_RATE_1_2, 0, b, DMR_DATA_MAX_BURSTS) > 0);
	dmrDataGetIpTxStats(&clear);
	dmrDataSetPrivacy(&on);
	dmrDataResetIpTxStats();
	CHECK(dmrDataBuildUDP(false, 100, 10005, 50000, 161, &l4[8], sizeof(l4) - 8, DMR_TYPE_RATE_1_2, 0, b, DMR_DATA_MAX_BURSTS) > 0);
	dmrDataGetIpTxStats(&st);
	CHECK(st.sap3 == 1 && st.octetsSaved == 19 && memcmp(&st, &clear, sizeof(st)) == 0);
	dmrDataSetPrivacy(NULL);

	// Nothing read beyond a pdu too short for a compressed header, and no saving counted from a length that isn't longer
	CHECK(dmrDataIpFullLength(DMR_SAP_UDPIP_COMPRESSION, NULL, 9) == 9);
	CHECK(dmrDataIpFullLength(DMR_SAP_UDPIP_COMPRESSION, l4, 4) == 4);
	CHECK(dmrDataIpFullLength(DMR_SAP_IP, l4, 30) == 30);
	// The shortest compressed header, 5 octets with both ports as IDs, is all header: 28 octets in full. One that
	// says an extended port header follows, but ends before it, is taken as it is
	static const uint8_t h5[5] = { 0, 1, 0, 98, 98 }, h5x[5] = { 0, 1, 0, 0, 98 };
	CHECK(dmrDataIpFullLength(DMR_SAP_UDPIP_COMPRESSION, h5, 5) == 28);
	CHECK(dmrDataIpFullLength(DMR_SAP_UDPIP_COMPRESSION, h5x, 5) == 5);
	CHECK(dmrDataIpFullLength(DMR_SAP_UDPIP_COMPRESSION, h5x, 7) == 28);
	dmrDataResetIpTxStats();
	dmrDataCountIpTx(DMR_SAP_UDPIP_COMPRESSION, 10, 20, DMR_TYPE_RATE_1_2, false);
	dmrDataCountIpTx(DMR_SAP_UDPIP_COMPRESSION, 28, -1, DMR_TYPE_RATE_1_2, false);
	dmrDataGetIpTxStats(&st);
	CHECK(st.sap3 == 2 && st.octetsSaved == 0 && st.blocksSaved == 0);
}

// The radio's text as it is sent: Latin-1, the font's glyph bytes and, with a CJK catalog, its UTF-8 (a translated
// canned reply) become their characters, not one character a byte
static void testTextEncodings(void)
{
	uint8_t u[16];
	bool whole;
	dmrBurst_t b[DMR_DATA_MAX_BURSTS];
	int n;
#if CONFIG_LANG_ZH
	const char *text = "A\xe9\x80\xe4\xbd\xa0";	// A, e acute, the ellipsis glyph, U+4F60
	CHECK(dmrDataTextToUtf16(text, u, 8, false, &whole) == 4 && whole);
	static const uint8_t be[] = { 0x00, 0x41, 0x00, 0xE9, 0x20, 0x26, 0x4F, 0x60 };
	CHECK(memcmp(u, be, sizeof be) == 0);
	CHECK(dmrDataTextToUtf16(text, u, 3, true, &whole) == 3 && !whole);
	CHECK(u[4] == 0x26 && u[5] == 0x20);	// little endian

	uint8_t l4[DMR_ETSI_TEXT_UDP_MAX];
	CHECK(dmrDataIPTextUDP("\xe4\xbd\xa0\xe5\xa5\xbd", l4) == 8 + 4);
	CHECK(l4[8] == 0x4F && l4[9] == 0x60 && l4[10] == 0x59 && l4[11] == 0x7D);

	n = dmrDataBuildTMS(false, 235, 9997008, "\xe4\xbd\xa0!", 1, false, DMR_TYPE_RATE_1_2, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(feed(b, n) == DMR_DATA_RX_PACKET);
	dmrDataUDP_t udp;
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && udp.length == 6 + 4);
	CHECK(udp.payload[6] == 0x60 && udp.payload[7] == 0x4F && udp.payload[8] == '!' && udp.payload[9] == 0);

	n = dmrDataBuildEtsiText(false, 100, 10005, "OK \xe4\xbd\xa0", false, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(feed(b, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.ddFormat == DMR_DD_UTF16BE);
	static const uint8_t ok[] = { 0x00, 'O', 0x00, 'K', 0x00, ' ', 0x4F, 0x60 };
	CHECK(dmrDataRxPacket.length == 8 && memcmp(dmrDataRxPacket.data, ok, 8) == 0);
#else
	// Without one, the same bytes are Latin-1 characters, as the UI draws them
	CHECK(dmrDataTextToUtf16("\xe4\xbd\xa0", u, 8, false, &whole) == 3 && whole);
	static const uint8_t l1[] = { 0x00, 0xE4, 0x00, 0xBD, 0x00, 0xA0 };
	CHECK(memcmp(u, l1, sizeof l1) == 0);
	CHECK(dmrDataTextToUtf16("\x80\x82", u, 8, true, &whole) == 2 && u[0] == 0x26 && u[1] == 0x20 &&
	      u[2] == 0x92 && u[3] == 0x21);
#endif

	// Short data: Latin-1 while every character has a byte there (the degree glyph is U+00B0), else UTF-16BE
	n = dmrDataBuildEtsiText(false, 100, 10005, "25\x83 \xe9", false, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(feed(b, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.ddFormat == DMR_DD_ISO8859_1);
	CHECK(dmrDataRxPacket.length == 5 && memcmp(dmrDataRxPacket.data, "25\xb0 \xe9", 5) == 0);
	n = dmrDataBuildEtsiText(false, 100, 10005, "to \x82", false, 0, b, DMR_DATA_MAX_BURSTS);
	CHECK(feed(b, n) == DMR_DATA_RX_PACKET && dmrDataRxPacket.ddFormat == DMR_DD_UTF16BE);
	CHECK(dmrDataRxPacket.length == 8 && dmrDataRxPacket.data[6] == 0x21 && dmrDataRxPacket.data[7] == 0x92);
}

static void testHyteraGPS(void)
{
	const uint32_t radioId = 0x123456u; // 1193046 -> 10.18.52.86
	dmrDataLocation_t loc;
	memset(&loc, 0, sizeof loc);
	loc.fixValid = true;
	loc.north = true;
	loc.east = true;

	dmrBurst_t b[DMR_DATA_MAX_BURSTS];
	int n = dmrDataBuildHyteraGPS(false, 9057, radioId, &loc, 0, 0, 0, 0, false, 16, b, DMR_DATA_MAX_BURSTS);
	CHECK(n == 16 + 1 + 4);

	// Preamble CSBKs (16 total, countdown 20 down to 5)
	for (int i = 0; i < 16; i++)
	{
		CHECK(b[i].dataType == DMR_TYPE_CSBK && b[i].payload[3] == 20 - i);
	}

	// Defined short data header: individual, response requested (A=1), DPF 13, SAP 10, 4 blocks, DD_BINARY, S=1, F=1, 24 pad bits
	const uint8_t *hdr = b[16].payload;
	CHECK(b[16].dataType == DMR_TYPE_DATA_HEADER && b[16].length == 12);
	CHECK(hdr[0] == (0x40 | DMR_DPF_DEFINED_SHORT));
	CHECK(hdr[1] == ((DMR_SAP_SHORT_DATA << 4) | 4));
	CHECK(((hdr[2] << 16) | (hdr[3] << 8) | hdr[4]) == 9057);
	CHECK(((hdr[5] << 16) | (hdr[6] << 8) | hdr[7]) == radioId);
	CHECK(hdr[8] == ((DMR_DD_BINARY << 2) | 0x03));
	CHECK(hdr[9] == 24);

	// 4 confirmed Rate 3/4 blocks (DBSN 0..3, CRC-9 with Rate 3/4 mask)
	uint8_t pkt[64];
	for (int k = 0; k < 4; k++)
	{
		CHECK(b[17 + k].dataType == DMR_TYPE_RATE_3_4 && b[17 + k].length == 18);
		const uint8_t *p = b[17 + k].payload;
		uint8_t dbsn = p[0] >> 1;
		uint16_t gotCrc9 = (uint16_t)(((p[0] & 1) << 8) | p[1]);
		uint16_t wantCrc9 = dmrDataCRC9(&p[2], 16, k) ^ DMR_CRC9_MASK_RATE_34;
		CHECK(dbsn == k);
		CHECK(gotCrc9 == wantCrc9);
		memcpy(&pkt[k * 16], &p[2], 16);
	}

	// CRC-32 over 57 payload bytes + 3 zero pad bytes
	uint32_t wantCrc32 = dmrDataCRC32(pkt, 60);
	uint32_t gotCrc32 = (uint32_t)pkt[60] | ((uint32_t)pkt[61] << 8) | ((uint32_t)pkt[62] << 16) | ((uint32_t)pkt[63] << 24);
	CHECK(gotCrc32 == wantCrc32);
	CHECK(pkt[57] == 0 && pkt[58] == 0 && pkt[59] == 0);

	// HDAP LP (0x08) TriggeredReport (0xD003) header + RadioIP (10.18.52.86 for 0x123456)
	static const uint8_t wantHead[] = { 0x00, 0x00, 0x08, 0xD0, 0x03, 0x00, 0x30, 0x00, 0x00, 0x00, 0x01, 0x0A, 0x12, 0x34, 0x56 };
	CHECK(memcmp(pkt, wantHead, sizeof wantHead) == 0);

	// 40-byte ASCII GPSData
	static const char wantGps[] = "A000000010126N0000.0000E00000.0000000000";
	CHECK(memcmp(&pkt[15], wantGps, 40) == 0);

	// HDAP checksum over bytes 3..54 and ETX 0x03
	uint8_t sum = 0;
	for (int i = 3; i <= 54; i++)
	{
		sum = (uint8_t)(sum + pkt[i]);
	}
	CHECK(pkt[55] == (uint8_t)(((sum ^ 0xFFu) + 0x33u) & 0xFFu));
	CHECK(pkt[56] == 0x03);

	// Buffer too small must fail cleanly
	CHECK(dmrDataBuildHyteraGPS(false, 9057, radioId, &loc, 0, 0, 0, 0, false, 16, b, 20) == 0);
}

int main(void)
{
	testCRC32();
	testTMSRoundTrip(false, 0);
	testTMSRoundTrip(true, 3);
	testPadding(DMR_TYPE_RATE_1_2);
	testPadding(DMR_TYPE_RATE_3_4);
	testPadding(DMR_TYPE_RATE_1);
	testTMSRates();
	testTMSInPlace();
	testIPPackets();
	testRawPacket();
	testTMSAck();
	testReferenceVectors();
	testARS();
	testCSBK();
	testUDTLocation();
	testHyteraGPS();
	testCSBKAnswers();
	testRadioCheckForms();
	testConfirmedRx();
	testResponseRate34Rejected();
	testMixedBlockRates();
	testSap3();
	testIpAddresses();
	testCRC9();
	testConfirmedTx();
	testAirtime();
	testFrames();
	testCodedFrames();
	testShortPayloads();
	testPrivacy();
	testOneBuffer();
	testFuzz();
	testClearedBits();
	testTextEncodings();

	printf("# %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
	return failures ? 1 : 0;
}

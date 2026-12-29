// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host unit test for the DMR data service (core/dmr/dmrDataService.c): the reply queue and retried message handling,
 * CSBK signaling both ways, our SMS with its ACK, ARS registration, LRRP answers with and without a position, the
 * 400 ms block window, and the dmr_data_api.h mailbox; ETSI IP text, the control station passthrough. Built with the
 * firmware defaults, CONFIG_DMR_TMS=0, and CONFIG_DMR_EMERGENCY=0.
 *
 *   make -C tests/host
 *
 * The service is included as source, so that its static state can be looked at, on a fake host (dmrDataEnv_t).
 * Transmissions are decoded again with core/dmr/dmrData.c
 */

#include <stdio.h>
#include <string.h>
#define DMR_DATA_SERVICE_TEST
#include "../../core/dmr/dmrDataService.c"
#include "../../core/position/nmea.h"

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#define OUR_ID		1000
#define RADIO_A		2001
#define RADIO_B		2002
#define RADIO_C		2003

static uint32_t millis = 100000;
static dmrDataChannel_t ch = { .ownId = OUR_ID, .talkGroup = 9, .rmo = false, .canTransmit = true, .channelKey = 1 };
static bool channelClear = true;
static bool txAccept = true;
static bool txAutoDone = true;		// the fake stack finishes each list at once
static int events[32];

// Zone sharing's receive hook (zoneShareSvc.c in the firmware): what the service handed it
static int zsRxCalls;
static uint32_t zsRxSrc;
static bool zsRxGroup;
static int zsRxLength;
static uint8_t zsRxFirst;
void dmrDataServiceZoneShareRx(uint32_t src, bool group, const uint8_t *payload, int length)
{
	zsRxCalls++;
	zsRxSrc = src;
	zsRxGroup = group;
	zsRxLength = length;
	zsRxFirst = (length > 0) ? payload[0] : 0;
}

static bool haveLocation = false;
static int positionLatMinutes = 0;// the test moves the radio north by this many 1/10000 minutes
static bool fakeOwnPosition(lrrpPosition_t *position, uint32_t nowMs, void *ctx)
{
	(void)nowMs;
	(void)ctx;
	if (!haveLocation)
	{
		return false;
	}
	position->location.fixValid = true;
	position->location.north = true;
	position->location.latDegrees = 33;
	position->location.lonDegrees = 84;
	position->location.speedKnots = DMR_LOCATION_SPEED_UNKNOWN;
	position->location.latMinutes10000 = positionLatMinutes;
	position->utcYear = 2026;
	position->utcMonth = 10;
	position->utcDay = 8;
	return true;
}

// What went on air, decoded: 'R' ETSI response, 'T' TMS ACK, 'S' TMS message, 'L' LRRP, 'A' ARS, 'C' CSBK (seq: the
// opcode), 'I' ETSI IP text (text), 'D' ETSI defined short data text, '?' anything else
#define MAX_SENT	16
static struct { char kind; uint32_t dst; uint8_t seq; uint8_t extra; bool group; uint8_t dpf; char text[64]; } sent[MAX_SENT];
static char sentText[64];
static int sentCount = 0;
static bool txOpen = false;
// The last list as given (the IP tests look at it themselves: decoding here would share the receiver's state)
static dmrBurst_t lastTx[DMR_DATA_MAX_BURSTS];
static int lastTxCount, txLists;
static bool decodeTx = true;

static bool fakeTxStart(const dmrBurst_t *bursts, int count, void *ctx)
{
	char kind = '?';
	uint32_t dst = 0;
	uint8_t seq = 0, extra = 0;

	if (!txAccept)
	{
		return false;
	}
	memcpy(lastTx, bursts, (size_t)count * sizeof(dmrBurst_t));
	lastTxCount = count;
	txLists++;
	if (!decodeTx)
	{
		txOpen = true;
		return true;
	}
	if ((count == 1) && (bursts[0].dataType == DMR_TYPE_CSBK))
	{
		kind = 'C';
		seq = bursts[0].payload[0] & 0x3F;
		extra = bursts[0].payload[3];
		dst = (bursts[0].payload[4] << 16) | (bursts[0].payload[5] << 8) | bursts[0].payload[6];
	}

	dmrDataRxReset();
	sentText[0] = '\0';
	bool group = false;
	uint8_t dpf = 0xFF;
	for (int i = 0; (i < count) && (kind == '?'); i++)
	{
		if (dmrDataRxBurst(&bursts[i]) == DMR_DATA_RX_PACKET)
		{
			dmrDataUDP_t udp;
#if CONFIG_DMR_TMS
			dmrDataTMS_t tms;
#endif

			dst = dmrDataRxPacket.dst;
			group = dmrDataRxPacket.group;
			dpf = dmrDataRxPacket.dpf;
			if (dmrDataRxPacket.dpf == DMR_DPF_RESPONSE)
			{
				kind = 'R';
			}
			else if (dmrDataRxPacket.dpf == DMR_DPF_DEFINED_SHORT)
			{
				kind = 'D';
				dmrDataDecodeEtsiText(&dmrDataRxPacket, sentText, sizeof(sentText));
			}
			else if (dmrDataGetUDP(&dmrDataRxPacket, &udp) && (udp.dstPort == DMR_UDP_PORT_ETSI_TEXT))
			{
				kind = 'I';
				extra = (udp.srcPort == DMR_UDP_PORT_ETSI_TEXT);
				dmrDataDecodeIPText(udp.payload, udp.length, sentText, sizeof(sentText));
			}
#if CONFIG_DMR_TMS
			else if (dmrDataGetUDP(&dmrDataRxPacket, &udp) && (udp.appPort == DMR_UDP_PORT_TMS) &&
						dmrDataDecodeTMS(udp.payload, udp.length, &tms))
			{
				kind = tms.isAck ? 'T' : 'S';
				seq = tms.seq;
			}
#endif
			else if (dmrDataGetUDP(&dmrDataRxPacket, &udp) && (udp.appPort == DMR_UDP_PORT_LRRP))
			{
				kind = 'L';// seq: the LRRP document ID, extra: the result token when there is one
				seq = udp.payload[0];
				for (int k = 2; k + 1 < udp.length; k++)
				{
					if (udp.payload[k] == 0x37)
					{
						extra = udp.payload[k + 1];
					}
				}
			}
			else if (dmrDataGetUDP(&dmrDataRxPacket, &udp) && (udp.appPort == DMR_UDP_PORT_ARS))
			{
				kind = 'A';// seq: the ARS PDU type
				seq = dmrDataDecodeARS(udp.payload, udp.length) & 0xFF;
			}
		}
	}
	dmrDataRxReset();

	if (sentCount < MAX_SENT)
	{
		sent[sentCount].kind = kind;
		sent[sentCount].dst = dst;
		sent[sentCount].seq = seq;
		sent[sentCount].extra = extra;
		sent[sentCount].group = group;
		sent[sentCount].dpf = dpf;
		snprintf(sent[sentCount].text, sizeof(sent[sentCount].text), "%s", sentText);
		sentCount++;
	}
	txOpen = true;
	return true;
}

static bool fakeClear(uint32_t nowMs, void *ctx) { return channelClear; }
static bool fakeInRxGroup(uint32_t tg, void *ctx) { return tg == 91; }
static void fakeNotify(const dmrDataEvent_t *e, void *ctx) { if (e->kind < 32) events[e->kind]++; }

static int packetsHeard;
static dmrDataPacket_t lastPacketHeard;
static void fakePacket(const dmrDataPacket_t *p, void *ctx)
{
	packetsHeard++;
	lastPacketHeard = *p;
}

static int positionsHeard;
static uint32_t positionSrc;
static uint8_t positionText[96];
static int positionLength;
static nmea_fix_t positionFix;
static bool positionParsed;
static void fakePosition(uint32_t src, const uint8_t *nmea, int length, uint32_t nowMs, void *ctx)
{
	positionsHeard++;
	positionSrc = src;
	positionParsed = nmea_parse_unchecked(nmea, length, &positionFix);// as radio_sm's hook parses it
	positionLength = (length < (int)sizeof(positionText)) ? length : (int)sizeof(positionText);
	memcpy(positionText, nmea, positionLength);
}

static const dmrDataEnv_t fakeEnv = { .txStart = fakeTxStart, .channelClear = fakeClear, .inRxGroup = fakeInRxGroup,
									  .notify = fakeNotify, .packet = fakePacket, .position = fakePosition,
									  .ownPosition = fakeOwnPosition };

// The radio task: ticks every 10 ms for a while, everything queued goes out
static void runMainTask(int ms)
{
	for (int t = 0; t < ms; t += 10)
	{
		millis += 10;
		dmrDataServiceTick(millis, &ch);
		if (txOpen && txAutoDone)
		{
			txOpen = false;
			dmrDataServiceTxDone(0);
		}
	}
}

static void rxBursts(const dmrBurst_t *bursts, int count)
{
	for (int i = 0; i < count; i++)
	{
		millis += 60;
		dmrDataServiceRxBurst(&bursts[i], millis);
	}
}

#if CONFIG_DMR_TMS
// A TMS message from src to us, burst by burst (seq: dmrDataBuildTMS sends 5 bits)
static void receiveTMS(uint32_t src, const char *text, uint8_t seq)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int count = dmrDataBuildTMS(false, OUR_ID, src, text, seq, true, DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);

	CHECK(count > 0);
	rxBursts(bursts, count);
}

// The same, as confirmed data with a response requested: an ETSI response, then the TMS ACK
static dmrDataPacket_t confirmedTms;

static void receiveConfirmedTMS(uint32_t src, const char *text, uint8_t seq, uint8_t sendSeq)
{
	dmrDataPacket_t packet;
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int count = dmrDataBuildTMS(false, OUR_ID, src, text, seq, true, DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	dmrDataRxResult_t result = DMR_DATA_RX_NONE;

	dmrDataRxReset();
	for (int i = 0; (i < count) && (result != DMR_DATA_RX_PACKET); i++)
	{
		result = dmrDataRxBurst(&bursts[i]);
	}
	CHECK(result == DMR_DATA_RX_PACKET);
	packet = dmrDataRxPacket;
	packet.dpf = DMR_DPF_CONFIRMED;
	packet.responseRequested = true;
	packet.sendSeq = sendSeq;
	millis += 60;
	now = millis;
	confirmedTms = packet;
	handlePacket(&packet);
	dmrDataRxReset();
}
#endif

static void receiveCSBK(uint8_t opcode, uint8_t fid, uint8_t octet3, uint32_t target, uint32_t source)
{
	uint8_t c[10] = { (uint8_t)(0x80 | opcode), fid, 0, octet3, (uint8_t)(target >> 16), (uint8_t)(target >> 8),
					  (uint8_t)target, (uint8_t)(source >> 16), (uint8_t)(source >> 8), (uint8_t)source };
	dmrBurst_t b;

	dmrDataBuildCSBK(c, &b);
	b.flags = 0;
	millis += 60;
	dmrDataServiceRxBurst(&b, millis);
}

static void reset(void)
{
	runMainTask(6000);// anything left over goes, or ages out
	sentCount = 0;
	memset(events, 0, sizeof(events));
}

static void testDataAllCall(void)
{
	static const uint8_t data[] = { 0xAA, 0xBB, 0xCC };
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	dmrDataStats_t before, after;

	reset();
	decodeTx = false;
	int n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_SHORT_DATA, true, DMR_ID_ALL_CALL, RADIO_A, data,
								   sizeof(data), DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(n > 0);
	dmrDataServiceGetStats(&before);
	rxBursts(bursts, n);
	dmrDataServiceGetStats(&after);
	CHECK(after.rxForUs == before.rxForUs + 1);

	n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_SHORT_DATA, false, DMR_ID_ALL_CALL, RADIO_A, data,
						   sizeof(data), DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(n > 0);
	before = after;
	rxBursts(bursts, n);
	dmrDataServiceGetStats(&after);
	CHECK(after.rxForUs == before.rxForUs);
	decodeTx = true;
}

static const dmrDataPacket_t *txPacket(void);

static void testRawShortTx(void)
{
	static const uint8_t data[] = { 0xAA, 0xBB, 0xCC };
	dmrBurst_t oldBursts[DMR_DATA_MAX_BURSTS];

	reset();
	decodeTx = false;
	CHECK(dmrDataServiceSendShortData(false, RADIO_A, OUR_ID, data, sizeof(data), 2) == 1);
	runMainTask(10);
	CHECK(lastTxCount == 4);
	const dmrDataPacket_t *packet = txPacket();
	CHECK((packet != NULL) && (packet->dpf == DMR_DPF_RAW_SHORT) && (packet->sap == DMR_SAP_SHORT_DATA) &&
			(packet->blocksToFollow == 1) && (packet->padBits == 40));

	int heard = packetsHeard;
	rxBursts(lastTx, lastTxCount);
	CHECK((packetsHeard == heard + 1) && (lastPacketHeard.dpf == DMR_DPF_RAW_SHORT) &&
			(lastPacketHeard.sap == DMR_SAP_SHORT_DATA) && (lastPacketHeard.length == (int)sizeof(data)) &&
			(memcmp(lastPacketHeard.data, data, sizeof(data)) == 0));

	// Older RadioFoundry sends raw SAP 10 data under U_HEAD; keep accepting it through the same packet hook.
	int n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_SHORT_DATA, false, OUR_ID, RADIO_A, data, sizeof(data),
							   DMR_TYPE_RATE_1_2, 0, oldBursts, DMR_DATA_MAX_BURSTS);
	CHECK(n > 0);
	heard = packetsHeard;
	rxBursts(oldBursts, n);
	CHECK((packetsHeard == heard + 1) && (lastPacketHeard.dpf == DMR_DPF_UNCONFIRMED) &&
			(lastPacketHeard.sap == DMR_SAP_SHORT_DATA) && (lastPacketHeard.length == (int)sizeof(data)) &&
			(memcmp(lastPacketHeard.data, data, sizeof(data)) == 0));
	decodeTx = true;
}

#define ARS_SERVER	9998100

// The server's ARS PDU to us, over the air
static void receiveARS(const uint8_t *pdu, int length)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int count = dmrDataBuildUDP(false, OUR_ID, ARS_SERVER, DMR_UDP_PORT_ARS, DMR_UDP_PORT_ARS, pdu, length, DMR_TYPE_RATE_1_2, 1,
								bursts, DMR_DATA_MAX_BURSTS);

	CHECK(count > 0);
	rxBursts(bursts, count);
}

static int countSent(char kind, uint8_t seq)
{
	int n = 0;

	for (int i = 0; i < sentCount; i++)
	{
		n += ((sent[i].kind == kind) && (sent[i].seq == seq) && (sent[i].dst == ARS_SERVER));
	}
	return n;
}

static void testARS(void)
{
	static const uint8_t ACK_REFRESH_1[] = { 0x00, 0x02, 0xBF, 0x01 };// hbnet's: accepted, refresh 1 (30 min)
	static const uint8_t ACK_PLAIN[] = { 0x00, 0x01, 0x3F };// accepted, no refresh given
	static const uint8_t ACK_REFRESH_0[] = { 0x00, 0x02, 0xBF, 0x00 };// accepted, refresh not expected
	static const uint8_t ACK_REFRESH_3[] = { 0x00, 0x02, 0xBF, 0x03 };// accepted, refresh 3 (90 min)
	static const uint8_t NAK[] = { 0x00, 0x01, 0x7F };// the ACK/NAK bit: refused
	static const uint8_t QUERY[] = { 0x00, 0x01, 0x34 };
	bool accepted;
	uint16_t refresh;

	CHECK(dmrDataDecodeARSResponse(ACK_REFRESH_1, sizeof(ACK_REFRESH_1), &accepted, &refresh) && accepted && (refresh == 30));
	CHECK(dmrDataDecodeARSResponse(ACK_PLAIN, sizeof(ACK_PLAIN), &accepted, &refresh) && accepted && (refresh == DMR_ARS_REFRESH_NOT_GIVEN));
	CHECK(dmrDataDecodeARSResponse(ACK_REFRESH_0, sizeof(ACK_REFRESH_0), &accepted, &refresh) && accepted && (refresh == 0));
	CHECK(dmrDataDecodeARSResponse(ACK_REFRESH_3, sizeof(ACK_REFRESH_3), &accepted, &refresh) && accepted && (refresh == 90));
	CHECK(dmrDataDecodeARSResponse(NAK, sizeof(NAK), &accepted, &refresh) && !accepted);
	CHECK(!dmrDataDecodeARSResponse(QUERY, sizeof(QUERY), &accepted, &refresh));

	reset();
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_OFF);

	// Switched on: registers 5-15 s later
	settings.arsServer = ARS_SERVER;
	runMainTask(4000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 0);
	runMainTask(20000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 1);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REGISTERING);

	// Accepted with a 30 min refresh: registered, again after 30 min
	receiveARS(ACK_REFRESH_1, sizeof(ACK_REFRESH_1));
	runMainTask(1000);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REGISTERED);
	sentCount = 0;
	millis += (29 * 60000);
	runMainTask(1000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 0);
	millis += 60000;
	runMainTask(1000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 1);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REGISTERING);

	// The refresh on air is in the stats as ARS, with its time and the retry due; a counter reset keeps them
	{
		dmrDataStats_t st;
		dmrDataServiceGetStats(&st);
		CHECK((st.txLastMs != 0) && (st.arsLastMs == st.txLastMs) && (strcmp(dmrDataServiceTxKindName(st.txLastKind), "ars") == 0));
		CHECK((st.arsAttempts == 1) && ((int32_t)(st.arsNextMs - st.arsLastMs) > 0));
		dmrDataServiceResetStats();
		dmrDataStats_t kept;
		dmrDataServiceGetStats(&kept);
		CHECK((kept.txLists == 0) && (kept.arsLastMs == st.arsLastMs) && (kept.txLastMs == st.txLastMs) && (kept.txLastKind == st.txLastKind));
	}

	// Refused: shown so, and tried again on the retry schedule (30 s)
	receiveARS(NAK, sizeof(NAK));
	runMainTask(1000);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REFUSED);
	sentCount = 0;
	runMainTask(31000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 1);

	// Accepted without a refresh time: the 30 min default
	receiveARS(ACK_PLAIN, sizeof(ACK_PLAIN));
	runMainTask(1000);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REGISTERED);
	CHECK(ars.refreshMs == ARS_REFRESH_DEFAULT_MS);

	// Accepted with refresh 0: not expected, so no re-registration however long it stays registered
	receiveARS(ACK_REFRESH_0, sizeof(ACK_REFRESH_0));
	runMainTask(1000);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REGISTERED);
	sentCount = 0;
	millis += (5 * 60 * 60000);
	runMainTask(1000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 0);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REGISTERED);

	// The server asks: registers again straight away
	sentCount = 0;
	receiveARS(QUERY, sizeof(QUERY));
	runMainTask(2000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 1);

	// Switched off: deregisters from the server
	receiveARS(ACK_PLAIN, sizeof(ACK_PLAIN));
	runMainTask(1000);
	sentCount = 0;
	settings.arsServer = 0;
	runMainTask(8000);
	CHECK(countSent('A', DMR_ARS_DEVICE_DEREGISTRATION) == 1);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_OFF);
}


// Registered and acknowledged, the counters cleared
static void registerArs(void)
{
	static const uint8_t ACK_PLAIN[] = { 0x00, 0x01, 0x3F };

	settings.arsServer = ARS_SERVER;
	runMainTask(20000);
	receiveARS(ACK_PLAIN, sizeof(ACK_PLAIN));
	runMainTask(1000);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REGISTERED);
	sentCount = 0;
}

// Calls dmrDataServicePowerOff() every 10 ms tick, as the radio core does, until it says done; how long that took
static int powerOffMs(int limitMs)
{
	int t = 0;

	while (dmrDataServicePowerOff() && (t < limitMs))
	{
		runMainTask(10);
		t += 10;
	}
	return t;
}

// Switching off (gotcha 7.4): the deregistration goes out before the supply drops, and the radio core is told when
// it's on air. Radios with a latched supply switch off this way from the volume knob
static void testArsPowerOff(void)
{
	// ARS off: nothing to send, done at once
	reset();
	settings.arsServer = 0;
	runMainTask(1000);
	CHECK(!dmrDataServicePowerOff());
	CHECK(sentCount == 0);
	dmrDataServicePowerOffCanceled();

	// Registered: one deregistration, and busy until the stack has sent it
	registerArs();
	txAutoDone = false;
	CHECK(dmrDataServicePowerOff());
	runMainTask(500);
	CHECK(countSent('A', DMR_ARS_DEVICE_DEREGISTRATION) == 1);
	CHECK(dmrDataServicePowerOff());	// still on air
	txOpen = false;
	dmrDataServiceTxDone(0);
	runMainTask(10);
	CHECK(!dmrDataServicePowerOff());
	CHECK(!dmrDataServicePowerOff());	// asked again: not sent twice
	txAutoDone = true;
	runMainTask(60000);			// and no registration while switching off
	CHECK(sentCount == 1);

	// Still on after all (auto power off with the knob on): the server heard us leave, so register again
	dmrDataServicePowerOffCanceled();
	runMainTask(20000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 1);

	// Sent but never acknowledged: deregistered all the same, the server may have heard the registration
	reset();
	settings.arsServer = 0;
	runMainTask(8000);
	dmrDataServicePowerOffCanceled();
	settings.arsServer = ARS_SERVER;
	runMainTask(20000);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_REGISTERING);
	sentCount = 0;
	CHECK(powerOffMs(3000) < 3000);
	CHECK(countSent('A', DMR_ARS_DEVICE_DEREGISTRATION) == 1);
	dmrDataServicePowerOffCanceled();

	// Something else on its way first (a call alert): it finishes, then the deregistration, within the 3 s the app allows
	reset();
	settings.arsServer = 0;
	runMainTask(8000);
	dmrDataServicePowerOffCanceled();
	registerArs();
	txAutoDone = false;
	CHECK(dmrDataServiceCallAlert(RADIO_A));
	runMainTask(100);
	CHECK((sentCount == 1) && (sent[0].kind == 'C'));
	CHECK(dmrDataServicePowerOff());	// waits for the call alert
	runMainTask(200);
	CHECK(sentCount == 1);
	txOpen = false;
	dmrDataServiceTxDone(0);
	txAutoDone = true;
	CHECK(powerOffMs(3000) < 3000);
	CHECK(countSent('A', DMR_ARS_DEVICE_DEREGISTRATION) == 1);

	// The channel can't transmit (receive only, no ID): nothing to try, done at once
	dmrDataServicePowerOffCanceled();
	reset();
	registerArs();
	ch.canTransmit = false;
	runMainTask(10);
	CHECK(!dmrDataServicePowerOff());
	CHECK(sentCount == 0);
	ch.canTransmit = true;
	dmrDataServicePowerOffCanceled();

	// Leave ARS off for what follows
	reset();
	settings.arsServer = 0;
	runMainTask(8000);
	reset();
}

#define LRRP_SERVER	9998300

static void receiveLrrp(const char *hex)
{
	uint8_t doc[64];
	int n = strlen(hex) / 2;
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];

	for (int i = 0; i < n; i++)
	{
		sscanf(&hex[i * 2], "%2hhx", &doc[i]);
	}

	int count = dmrDataBuildUDP(false, OUR_ID, LRRP_SERVER, DMR_UDP_PORT_LRRP, DMR_UDP_PORT_LRRP, doc, n, DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);

	rxBursts(bursts, count);
}

static int countLrrp(uint8_t docId)
{
	int n = 0;

	for (int i = 0; i < sentCount; i++)
	{
		n += ((sent[i].kind == 'L') && (sent[i].seq == docId) && (sent[i].dst == LRRP_SERVER));
	}
	return n;
}

// LRRP requests from a bench encoder
static void testLrrp(void)
{
	reset();
	settings.hasGps = true;
	haveLocation = true;
	positionLatMinutes = 0;

	// Immediate request: one immediate response
	receiveLrrp("050922040a0b0c0d516257");
	runMainTask(3000);
	CHECK(countLrrp(0x07) == 1);

	// Periodic, every 60 s: the start response, a first report after 5 s, then one every 60 s
	sentCount = 0;
	receiveLrrp("090922041122334434313c");
	runMainTask(8000);
	CHECK(countLrrp(0x0B) == 1);
	CHECK(countLrrp(0x0D) == 1);
	runMainTask(121000);
	CHECK(countLrrp(0x0D) == 3);
	CHECK(dmrDataServiceLrrpTriggerCount() == 1);

	// Stopped: a stop response, no more reports
	sentCount = 0;
	receiveLrrp("0f06220411223344");
	runMainTask(130000);
	CHECK(countLrrp(0x11) == 1);
	CHECK(countLrrp(0x0D) == 0);
	CHECK(dmrDataServiceLrrpTriggerCount() == 0);

	// A period under 30 s (1 s asked): reports 30 s apart, the first after 5 s
	sentCount = 0;
	receiveLrrp("0909220411223344343101");
	runMainTask(8000);
	CHECK(countLrrp(0x0B) == 1);
	CHECK(countLrrp(0x0D) == 1);
	runMainTask(25000);
	CHECK(countLrrp(0x0D) == 1);
	runMainTask(5000);
	CHECK(countLrrp(0x0D) == 2);
	receiveLrrp("0f06220411223344");
	runMainTask(3000);
	CHECK(dmrDataServiceLrrpTriggerCount() == 0);

	// A period past what milliseconds hold in 32 bits (4294968 s): capped at a day, not a period of a few hundred ms
	sentCount = 0;
	receiveLrrp("090c220411223344343182869238");
	runMainTask(8000);
	CHECK(countLrrp(0x0B) == 1);
	CHECK(countLrrp(0x0D) == 1);
	runMainTask(120000);
	CHECK(countLrrp(0x0D) == 1);
	receiveLrrp("0f06220411223344");
	runMainTask(3000);
	CHECK(dmrDataServiceLrrpTriggerCount() == 0);

	// Distance 500 m checked every 30 s: the first report, then only once it has moved 500 m
	sentCount = 0;
	receiveLrrp("090922015534311e788374");
	runMainTask(8000);
	CHECK(countLrrp(0x0D) == 1);
	runMainTask(95000);
	CHECK(countLrrp(0x0D) == 1);// not moved
	positionLatMinutes = 2000;// about 370 m
	runMainTask(31000);
	CHECK(countLrrp(0x0D) == 1);
	positionLatMinutes = 3000;// about 556 m from the last report
	runMainTask(31000);
	CHECK(countLrrp(0x0D) == 2);
	CHECK(dmrDataServiceLocationNeededInMs() <= 30000);

	// An emergency trigger: refused (no emergency on this radio), nothing more running
	sentCount = 0;
	receiveLrrp("0906220166344a02");
	runMainTask(3000);
	CHECK(countLrrp(0x0B) == 1);
	CHECK(dmrDataServiceLrrpTriggerCount() == 1);// the distance one

	receiveLrrp("0f06220155");
	runMainTask(3000);
	CHECK(dmrDataServiceLrrpTriggerCount() == 0);
	CHECK(dmrDataServiceLocationNeededInMs() == UINT32_MAX);
	haveLocation = false;

	// No position source (a radio without GPS): an immediate request says "no fix", a triggered start is refused with it
	settings.hasGps = false;
	sentCount = 0;
	receiveLrrp("050922040a0b0c0d516257");
	runMainTask(3000);
	CHECK(countLrrp(0x07) == 1);
	CHECK(sent[0].extra == LRRP_RESULT_NO_FIX);
	receiveLrrp("090922041122334434313c");
	runMainTask(8000);
	CHECK(countLrrp(0x0B) == 1);
	CHECK(sent[1].extra == LRRP_RESULT_NO_FIX);
	CHECK(dmrDataServiceLrrpTriggerCount() == 0);
	CHECK(stats.lrrpNoFix == 2);

	// LRRP answers switched off: nothing
	settings.lrrpReply = false;
	sentCount = 0;
	receiveLrrp("050922040a0b0c0d516257");
	runMainTask(3000);
	CHECK(sentCount == 0);
	settings.lrrpReply = true;
}


static int countCsbk(uint8_t opcode, uint32_t dst)
{
	int n = 0;

	for (int i = 0; i < sentCount; i++)
	{
		n += ((sent[i].kind == 'C') && (sent[i].seq == opcode) && (sent[i].dst == dst));
	}
	return n;
}

static void testBusyCsbkReplies(void)
{
	reset();
	settings.callAlertAck = true;
	settings.radioCheckReply = true;
	uint32_t alertsBefore = stats.callAlertsReceived;
	uint32_t checksBefore = stats.radioChecksReceived;

	// A's reply is staged while the channel stays busy. B and C arrive before any reply can go out.
	channelClear = false;
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0, RADIO_B, RADIO_A);
	runMainTask(10);
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	runMainTask(10);
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0, RADIO_B, OUR_ID);
	runMainTask(10);
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_C);
	runMainTask(10);
	CHECK(sentCount == 0);

	channelClear = true;
	runMainTask(500);
	unsigned addressed = (stats.callAlertsReceived - alertsBefore) + (stats.radioChecksReceived - checksBefore);
	int a = countCsbk(DMR_CSBKO_CALL_ALERT_ACK, RADIO_A);
	int b = countCsbk(DMR_CSBKO_RADIO_CHECK, RADIO_B);
	int c = countCsbk(DMR_CSBKO_CALL_ALERT_ACK, RADIO_C);

	printf("SuppSvc reply: addressed RX=%u A ACKs=%d B check replies=%d C ACKs=%d total TX=%d\n",
			addressed, a, b, c, sentCount);
	CHECK(addressed == 3);
	CHECK(a == 1 && sent[0].dst == RADIO_A);
	CHECK(b == 1 && sent[1].dst == RADIO_B && sent[1].extra == 0x80);
	CHECK(c == 1 && sentCount == 3 && sent[2].dst == RADIO_C);
}

// One answer to a request sent several times, and none once the caller has given up
static void testRepeatedAndOldRequests(void)
{
	reset();
	settings.callAlertAck = true;
	settings.radioCheckReply = true;
	channelClear = false;
	for (int i = 0; i < 3; i++)
	{
		receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
		runMainTask(10);
	}
	for (int i = 0; i < 2; i++)
	{
		receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_C);
	}
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0, RADIO_B, OUR_ID);
	channelClear = true;
	runMainTask(500);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT_ACK, RADIO_A) == 1);
	CHECK(countCsbk(DMR_CSBKO_RADIO_CHECK, RADIO_B) == 1);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT_ACK, RADIO_C) == 1);
	CHECK(sentCount == 3);

	// TX off (a receive-only channel) until long after the request
	reset();
	ch.canTransmit = false;
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	runMainTask(66000);
	ch.canTransmit = true;
	runMainTask(500);
	CHECK(sentCount == 0);

	// A busy channel: the caller's repeat keeps its answer alive, staged or waiting
	reset();
	channelClear = false;
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	runMainTask(10);
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_C);
	runMainTask(REPLY_TIMEOUT_MS - 500);
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_C);
	runMainTask(1000);
	channelClear = true;
	runMainTask(500);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT_ACK, RADIO_A) == 1 && countCsbk(DMR_CSBKO_CALL_ALERT_ACK, RADIO_C) == 1);

	// A busy channel: the second answer's time runs from its request, not from its turn
	reset();
	channelClear = false;
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	runMainTask(10);
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_C);
	uint32_t gaveUp = stats.txGaveUp;
	runMainTask(REPLY_TIMEOUT_MS + 200);
	channelClear = true;
	runMainTask(500);
	CHECK(sentCount == 0);
	stats.txGaveUp = gaveUp;
}

// Call alert and radio check, received and sent
static void testSignaling(void)
{
	reset();
	settings.callAlertAck = true;
	settings.radioCheckReply = false;

	// A call alert to us: rings (event) and is acked to the caller; the caller's retry rings no more
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	runMainTask(500);
	CHECK(events[DMR_DATA_EV_CALL_ALERT] == 1);
	CHECK(sentCount == 1);
	CHECK((sent[0].kind == 'C') && (sent[0].seq == DMR_CSBKO_CALL_ALERT_ACK) && (sent[0].dst == RADIO_A));
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	runMainTask(500);
	CHECK(events[DMR_DATA_EV_CALL_ALERT] == 1);
	CHECK(sentCount == 2);
	CHECK(stats.callAlertsReceived == 2);

	// To someone else: nothing
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, RADIO_B, RADIO_A);
	runMainTask(500);
	CHECK(sentCount == 2);

	// A radio check in the FID 0x10 form (octet 3 0x00, the checker in octets 4-6, us in 7-9) with the reply off:
	// counted, not answered; on: answered (the request echoed, octet 3 0x80)
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0x00, RADIO_B, OUR_ID);
	runMainTask(500);
	CHECK(sentCount == 2);
	CHECK(stats.radioChecksReceived == 1);
	settings.radioCheckReply = true;
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0x00, RADIO_B, OUR_ID);
	runMainTask(500);
	CHECK(sentCount == 3);
	CHECK((sent[2].kind == 'C') && (sent[2].seq == DMR_CSBKO_RADIO_CHECK) && (sent[2].extra == 0x80) &&
		  (sent[2].dst == RADIO_B));
	CHECK(events[DMR_DATA_EV_RADIO_CHECK_ANSWERED] == 1);
	// A bad CRC: dropped
	{
		uint8_t c[10] = { 0x80 | DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0, 0x00, 0, 0x07, 0xD2, 0, 0x03, 0xE8 };
		dmrBurst_t b;
		uint32_t errors = stats.rxCrcErrors;

		dmrDataBuildCSBK(c, &b);
		b.payload[11] ^= 1;
		dmrDataServiceRxBurst(&b, millis);
		runMainTask(500);
		CHECK(sentCount == 3);
		CHECK(stats.rxCrcErrors == errors + 1);
		CHECK(stats.rxCrcFlagMismatch >= 1);// the modem said it was fine
	}

	// Our radio check: one CSBK in the FID 0x10 form (octet 3 0x00, us in octets 4-6, the radio checked in 7-9),
	// answered by the radio checked (octet 3 0x80, same IDs)
	reset();
	CHECK(dmr_signal_radio_check(RADIO_A));
	CHECK(!dmr_signal_call_alert(RADIO_B));// one at a time
	runMainTask(100);
	CHECK(countCsbk(DMR_CSBKO_RADIO_CHECK, OUR_ID) == 1);
	CHECK(sent[0].extra == 0x00 && lastTx[0].payload[1] == DMR_FID_MOTOROLA && getId(&lastTx[0].payload[7]) == RADIO_A);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_SENDING);
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0x80, OUR_ID, RADIO_A);
	runMainTask(100);
	uint8_t kind;
	uint32_t dst;
	CHECK(dmr_signal_state(&kind, &dst) == DMR_REQ_OK);
	CHECK((kind == DMR_DATA_EV_RADIO_CHECK_OK) && (dst == RADIO_A));
	CHECK(events[DMR_DATA_EV_RADIO_CHECK_OK] == 1);
	CHECK(dmr_data_last_event().kind == DMR_DATA_EV_RADIO_CHECK_OK);
	CHECK(sentCount == 1);// the answer isn't answered

	// Our call alert with no answer: three tries, then failed
	reset();
	CHECK(dmr_signal_call_alert(RADIO_B));
	runMainTask(10000);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT, RADIO_B) == SIGNAL_TRIES);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_FAILED);
	CHECK(events[DMR_DATA_EV_CALL_ALERT_FAILED] == 1);

	// ... and acked on the second try (the ack: to us from the radio alerted)
	reset();
	CHECK(dmr_signal_call_alert(RADIO_B));
	runMainTask(SIGNAL_ANSWER_MS + 200);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT, RADIO_B) == 2);
	receiveCSBK(DMR_CSBKO_CALL_ALERT_ACK, DMR_FID_ETSI, 0, OUR_ID, RADIO_B);
	runMainTask(5000);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT, RADIO_B) == 2);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_OK);
	CHECK(events[DMR_DATA_EV_CALL_ALERT_ACKED] == 1);
}

static void testSignalRxOnly(void)
{
	reset();
	CHECK(dmr_signal_call_alert(RADIO_B));
	runMainTask(10);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT, RADIO_B) == 1);
	ch.canTransmit = false;

	// RX-only can still hear an answer until the first try's deadline.
	runMainTask(1490);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_SENDING);
	// The retry waits for TX, 10 s at most
	runMainTask(START_TIMEOUT_MS);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_QUEUED);
	runMainTask(20);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_FAILED);
	CHECK(events[DMR_DATA_EV_CALL_ALERT_FAILED] == 1);
	CHECK(dmr_data_last_event().id == RADIO_B);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT, RADIO_B) == 1);
	ch.canTransmit = true;
	CHECK(dmr_signal_radio_check(RADIO_A));

	// TX off for a moment only (a site search, a trunked voice call): the retries still go
	reset();
	CHECK(dmr_signal_call_alert(RADIO_B));
	runMainTask(10);
	ch.canTransmit = false;
	runMainTask(SIGNAL_ANSWER_MS + 1000);
	ch.canTransmit = true;
	runMainTask(10000);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT, RADIO_B) == SIGNAL_TRIES);
	CHECK(events[DMR_DATA_EV_CALL_ALERT_FAILED] == 1);
}

static void testStaleSignalAnswer(bool check)
{
	bool (*request)(uint32_t) = check ? dmr_signal_radio_check : dmr_signal_call_alert;
	uint8_t opcode = check ? DMR_CSBKO_RADIO_CHECK : DMR_CSBKO_CALL_ALERT_ACK;
	uint8_t fid = check ? DMR_FID_MOTOROLA : DMR_FID_ETSI;
	uint8_t answer = check ? 0x80 : 0;
	uint8_t event = check ? DMR_DATA_EV_RADIO_CHECK_OK : DMR_DATA_EV_CALL_ALERT_ACKED;

	reset();
	CHECK(request(RADIO_A));
	runMainTask(SIGNAL_ANSWER_MS + 200);
	int first = sentCount;
	CHECK(first == 2);
	receiveCSBK(opcode, fid, answer, OUR_ID, RADIO_A);
	CHECK(events[event] == 1);

	// A different peer can answer a check without making the first peer's old answer safe to accept.
	if (check)
	{
		CHECK(request(RADIO_B));
		runMainTask(100);
		CHECK(sentCount == first + 1);
		receiveCSBK(opcode, fid, answer, OUR_ID, RADIO_B);
		CHECK(events[event] == 2);
	}

	int before = sentCount;
	int answered = events[event];
	CHECK(request(RADIO_A));
	runMainTask(100);
	receiveCSBK(opcode, fid, answer, OUR_ID, RADIO_A);// the other answer to the first request
	CHECK(events[event] == answered);
	runMainTask(3000);// past the first try's holdoff, but not the retry's
	CHECK(sentCount == before);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_QUEUED);

	runMainTask(1200);
	CHECK(sentCount == before + 1);
	receiveCSBK(opcode, fid, answer, OUR_ID, RADIO_A);// the new request's answer
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_OK);
	CHECK(events[event] == answered + 1);
}

#if CONFIG_DMR_EMERGENCY
static void testEmergencyAlarmResult(void)
{
	const dmr_emergency_settings_t emSettings = { .mode = DMR_EMERGENCY_MODE_ALARM, .alarm_tries = 3 };
	const dmr_emergency_channel_t emChannel = { .can_transmit = true, .talk_id = 91 };

	reset();
	dmr_emergency_init(&emSettings);
	CHECK(dmr_emergency_start());
	dmr_emergency_tick(millis, &emChannel);
	// The first alarm times out waiting for a clear channel. The remaining two go out.
	channelClear = false;
	runMainTask(START_TIMEOUT_MS + 20);
	CHECK(sentCount == 0 && dmrDataServiceEmergencyAlarmBusy());
	CHECK(events[DMR_DATA_EV_EMERGENCY_SENT] == 0 && events[DMR_DATA_EV_EMERGENCY_FAILED] == 0);
	channelClear = true;
	runMainTask(2 * DMR_DATA_EMERGENCY_GAP_MS + 100);
	dmr_emergency_tick(millis, &emChannel);
	int alarms = countCsbk(DMR_CSBKO_EMERGENCY_ALARM, emChannel.talk_id);
	bool active = dmr_emergency_state() == DMR_EMERGENCY_ACTIVE;
	if (alarms != 2 || !active || events[DMR_DATA_EV_EMERGENCY_SENT] != 0 || events[DMR_DATA_EV_EMERGENCY_FAILED] != 1)
	{
		printf("SuppSvc emergency: TX=%d/3 SENT=%d FAILED=%d active=%d\n", alarms,
			   events[DMR_DATA_EV_EMERGENCY_SENT], events[DMR_DATA_EV_EMERGENCY_FAILED], active);
	}
	CHECK(alarms == 2 && active);
	CHECK(events[DMR_DATA_EV_EMERGENCY_SENT] == 0 && events[DMR_DATA_EV_EMERGENCY_FAILED] == 1);

	// A new alarm starts with a clean result.
	dmr_emergency_cancel();
	dmr_emergency_tick(millis, &emChannel);
	reset();
	CHECK(dmr_emergency_start());
	dmr_emergency_tick(millis, &emChannel);
	runMainTask(2 * DMR_DATA_EMERGENCY_GAP_MS + 100);
	CHECK(countCsbk(DMR_CSBKO_EMERGENCY_ALARM, emChannel.talk_id) == 3);
	CHECK(events[DMR_DATA_EV_EMERGENCY_SENT] == 1 && events[DMR_DATA_EV_EMERGENCY_FAILED] == 0);
	dmr_emergency_cancel();
	dmr_emergency_tick(millis, &emChannel);
}
#endif

// Radio check CSBKs as heard on air (12 octets with the CRC) between radios 3229842 and 3229279. FID 0x10 form,
// between two commercial portables: 3229842 checks 3229279, which answers
static const uint8_t rcMotoRequest[12] = { 0xA4, 0x10, 0x00, 0x00, 0x31, 0x48, 0x92, 0x31, 0x46, 0x5F, 0xD5, 0xD3 };
static const uint8_t rcMotoAnswer[12] = { 0xA4, 0x10, 0x00, 0x80, 0x31, 0x48, 0x92, 0x31, 0x46, 0x5F, 0x7E, 0x2A };
#define RC_CHECKER	3229842
#define RC_CHECKED	3229279

static void receiveRaw(const uint8_t csbk12[12])
{
	dmrBurst_t b;

	dmrDataBuildCSBK(csbk12, &b);
	memcpy(b.payload, csbk12, 12);// the CRC as heard
	b.flags = 0;
	millis += 60;
	dmrDataServiceRxBurst(&b, millis);
}

// The one CSBK sent since reset() is these 12 octets
static bool sentExactly(const uint8_t csbk12[12])
{
	return (sentCount == 1) && (lastTxCount == 1) && (memcmp(lastTx[0].payload, csbk12, 12) == 0);
}

// Radio check with a commercial portable, from the CSBKs heard on air: the check and the answer both ways, our own
// CSBKs repeated back, and late answers (docs/spec/dmr-data.md 4)
static void testRadioCheckForms(void)
{
	uint32_t answered;

	reset();
	settings.radioCheckReply = true;
	settings.radioCheckEtsi = false;

	// The portable checks us: answered as the portable answers, and its retry too
	ch.ownId = RC_CHECKED;
	reset();
	receiveRaw(rcMotoRequest);
	runMainTask(500);
	CHECK(sentExactly(rcMotoAnswer));
	CHECK(events[DMR_DATA_EV_RADIO_CHECK_ANSWERED] == 1 && dmr_data_last_event().id == RC_CHECKER);
	runMainTask(4000);
	receiveRaw(rcMotoRequest);
	runMainTask(500);
	CHECK(sentCount == 2 && memcmp(lastTx[0].payload, rcMotoAnswer, 12) == 0);
	// Our answer repeated back (a repeater): nothing
	receiveRaw(rcMotoAnswer);
	runMainTask(500);
	CHECK(sentCount == 2 && events[DMR_DATA_EV_RADIO_CHECK_ANSWERED] == 2);

	// We check the portable: the portable's request on air; its answer finishes the check
	ch.ownId = RC_CHECKER;
	reset();
	answered = stats.radioChecksAnswered;
	CHECK(dmr_signal_radio_check(RC_CHECKED));
	runMainTask(100);
	CHECK(sentExactly(rcMotoRequest));
	// Our own request repeated back (a repeater): neither the answer nor a request to us
	receiveRaw(rcMotoRequest);
	runMainTask(100);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_SENDING && sentCount == 1);
	receiveRaw(rcMotoAnswer);
	runMainTask(100);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_OK && events[DMR_DATA_EV_RADIO_CHECK_OK] == 1);
	CHECK(stats.radioChecksAnswered == answered + 1);
	// A second answer (to a try the first answer crossed), and one long after: dropped, never answered
	runMainTask(1500);
	receiveRaw(rcMotoAnswer);
	runMainTask(10000);
	receiveRaw(rcMotoAnswer);
	runMainTask(500);
	CHECK(sentCount == 1 && events[DMR_DATA_EV_RADIO_CHECK_ANSWERED] == 0);
	CHECK(stats.radioChecksAnswered == answered + 1);

	// A reply to another radio holds the TX queue on a busy channel. The answer to our first try still finishes it.
	reset();
	CHECK(dmr_signal_radio_check(RC_CHECKED));
	runMainTask(100);
	CHECK(sentCount == 1);
	channelClear = false;
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0, RADIO_C, RC_CHECKER);
	runMainTask(2000);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_QUEUED);
	receiveRaw(rcMotoAnswer);
	channelClear = true;
	runMainTask(2000);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_OK && events[DMR_DATA_EV_RADIO_CHECK_OK] == 1);
	CHECK(countCsbk(DMR_CSBKO_RADIO_CHECK, RC_CHECKER) == 1);

	// The ETSI form: our request (octet 3 0x80, the checked radio in octets 4-6), our own request repeated back, then
	// the answer with the IDs swapped
	settings.radioCheckEtsi = true;
	reset();
	CHECK(dmr_signal_radio_check(RC_CHECKED));
	runMainTask(100);
	CHECK(sentCount == 1 && lastTx[0].payload[1] == DMR_FID_ETSI && lastTx[0].payload[3] == 0x80 &&
		  getId(&lastTx[0].payload[4]) == RC_CHECKED && getId(&lastTx[0].payload[7]) == RC_CHECKER);
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_ETSI, 0x80, RC_CHECKED, RC_CHECKER);
	runMainTask(100);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_SENDING && sentCount == 1);
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_ETSI, 0x00, RC_CHECKER, RC_CHECKED);
	runMainTask(100);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_OK && events[DMR_DATA_EV_RADIO_CHECK_OK] == 1 && sentCount == 1);
	settings.radioCheckEtsi = false;

	ch.ownId = OUR_ID;
	reset();
}

// A asks us while our request to A is waiting. Repeat the real reply we sent, with no reply from A.
static void testSignalingEcho(void)
{
	settings.radioCheckEtsi = true;
	for (int check = 0; check <= 1; check++)
	{
		uint8_t request = check ? DMR_CSBKO_RADIO_CHECK : DMR_CSBKO_CALL_ALERT;
		uint8_t reply = check ? DMR_CSBKO_RADIO_CHECK : DMR_CSBKO_CALL_ALERT_ACK;
		uint8_t event = check ? DMR_DATA_EV_RADIO_CHECK_OK : DMR_DATA_EV_CALL_ALERT_ACKED;
		uint32_t first = check ? OUR_ID : RADIO_A;
		uint32_t second = check ? RADIO_A : OUR_ID;
		bool (*start)(uint32_t) = check ? dmr_signal_radio_check : dmr_signal_call_alert;

		reset();
		CHECK(start(RADIO_A));
		runMainTask(100);
		CHECK(countCsbk(request, RADIO_A) == 1 && dmr_signal_state(NULL, NULL) == DMR_REQ_SENDING);
		receiveCSBK(request, DMR_FID_ETSI, check ? 0x80 : 0, OUR_ID, RADIO_A);
		runMainTask(500);
		CHECK(sentCount == 2 && lastTxCount == 1 && lastTx[0].dataType == DMR_TYPE_CSBK);
		CHECK(sent[1].seq == reply && lastTx[0].payload[1] == DMR_FID_ETSI && sent[1].extra == 0 &&
			  sent[1].dst == first && getId(&lastTx[0].payload[7]) == second);
		receiveRaw(lastTx[0].payload);
		receiveRaw(lastTx[0].payload);
		if (events[event] != 0)
		{
			printf("SuppSvc echo: own %s, peer replies=0, %s=%d\n", check ? "FID-0 reply" : "call-alert ACK",
				   check ? "RADIO_CHECK_OK" : "CALL_ALERT_ACKED", events[event]);
		}
		CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_SENDING && events[event] == 0);
		receiveCSBK(reply, DMR_FID_ETSI, 0, second, first);
		CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_OK && events[event] == 1);

		// A's swapped reply still counts when we have not sent a matching reply in this exchange.
		reset();
		CHECK(start(RADIO_A));
		runMainTask(100);
		receiveCSBK(request, DMR_FID_ETSI, check ? 0x80 : 0, OUR_ID, RADIO_B);
		runMainTask(500);
		CHECK(sentCount == 2);
		receiveCSBK(reply, DMR_FID_ETSI, 0, first, second);
		CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_OK && events[event] == 1);
	}

	// A reply sent just before our request can still come back after it starts.
	reset();
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	runMainTask(500);
	CHECK(lastTxCount == 1 && (lastTx[0].payload[0] & 0x3F) == DMR_CSBKO_CALL_ALERT_ACK);
	dmrBurst_t earlierReply = lastTx[0];
	CHECK(dmr_signal_call_alert(RADIO_A));
	runMainTask(100);
	receiveRaw(earlierReply.payload);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_SENDING && events[DMR_DATA_EV_CALL_ALERT_ACKED] == 0);
	receiveCSBK(DMR_CSBKO_CALL_ALERT_ACK, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_OK && events[DMR_DATA_EV_CALL_ALERT_ACKED] == 1);
	settings.radioCheckEtsi = false;
}

#if CONFIG_DMR_EMERGENCY
static void testEmergencyHeard(void)
{
	dmr_emergency_alert_t alert;
	const dmr_emergency_channel_t emergencyChannel = { 0 };

	reset();
	dmr_emergency_init(NULL);
	int txBefore = txLists;
	receiveCSBK(DMR_CSBKO_EMERGENCY_ALARM, DMR_FID_MOTOROLA, 0, ch.talkGroup, RADIO_A);
	CHECK(dmr_emergency_alert(&alert) && alert.src == RADIO_A && alert.pending == 1);
	CHECK(dmr_emergency_take_tone());
	runMainTask(1000);
	// The radio core reports a played emergency call at its start time.
	dmr_emergency_heard(DMR_EMERGENCY_ALERT_CALL, RADIO_B, ch.talkGroup, true, millis);
	CHECK(dmr_emergency_alert(&alert) && alert.src == RADIO_B && alert.pending == 2);
	CHECK(dmr_emergency_take_tone());
	runMainTask(1000);
	receiveCSBK(DMR_CSBKO_EMERGENCY_ALARM, DMR_FID_MOTOROLA, 0, ch.talkGroup, RADIO_A);
	runMainTask(500);
	bool active = dmr_emergency_alert(&alert);
	bool toneAgain = dmr_emergency_take_tone();
	if (alert.pending != 2 || toneAgain || txLists != txBefore)
	{
		printf("SuppSvc heard: A alarm, B voice, A repeat, pending=%u A tone again=%d TX=%d\n",
			   (unsigned)alert.pending, toneAgain, txLists - txBefore);
	}
	CHECK(active && alert.src == RADIO_B && alert.pending == 2);
	CHECK(!toneAgain && txLists == txBefore);

	// The suppressed repeat extended A's window, even after the user dismisses the banner.
	dmr_emergency_dismiss();
	dmr_emergency_tick(millis, &emergencyChannel);
	runMainTask(28500);
	receiveCSBK(DMR_CSBKO_EMERGENCY_ALARM, DMR_FID_MOTOROLA, 0, ch.talkGroup, RADIO_A);
	CHECK(!dmr_emergency_alert(&alert) && !dmr_emergency_take_tone());
	runMainTask(29940);
	receiveCSBK(DMR_CSBKO_EMERGENCY_ALARM, DMR_FID_MOTOROLA, 0, ch.talkGroup, RADIO_A);
	CHECK(dmr_emergency_alert(&alert) && alert.src == RADIO_A && alert.pending == 1);
	CHECK(dmr_emergency_take_tone());
}
#endif

static void ipSettings(uint8_t compress, uint8_t mode, uint8_t tries, uint32_t rule0, uint32_t rule1);
static void respond(uint32_t from, uint8_t sap, uint8_t response, const uint8_t *flags);
static const dmrBurst_t *txHeader(void);

#if CONFIG_DMR_TMS
// Our text messages: to a radio with an ACK, to a group, and unanswered
static void testOurSms(void)
{
	reset();
	CHECK(sms_send(RADIO_A, false, "hello A", true, DMR_SMS_FORMAT_TMS));
	CHECK(!sms_send(RADIO_B, false, "busy", true, DMR_SMS_FORMAT_TMS));
	runMainTask(200);
	CHECK((sentCount == 1) && (sent[0].kind == 'S') && (sent[0].dst == RADIO_A));
	CHECK(sms_send_state() == DMR_REQ_SENDING);
	// DMR_DATA_TX_PREAMBLES preambles, each counting the bursts after it: BrandMeister ignores a text with 2 (5.1.1)
	CHECK(txHeader() == &lastTx[DMR_DATA_TX_PREAMBLES]);
	for (int i = 0; i < DMR_DATA_TX_PREAMBLES; i++)
	{
		CHECK(lastTx[i].dataType == DMR_TYPE_CSBK && (lastTx[i].payload[0] & 0x3F) == DMR_CSBKO_PREAMBLE &&
		      lastTx[i].payload[3] == lastTxCount - 1 - i);
	}
	uint8_t seq = sent[0].seq;
	// The ACK from A, as A's radio sends it
	{
		dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
		int count = dmrDataBuildTMSAck(OUR_ID, RADIO_A, seq, 1, bursts, DMR_DATA_MAX_BURSTS);

		rxBursts(bursts, count);
	}
	runMainTask(200);
	CHECK(sms_send_state() == DMR_REQ_OK);
	CHECK(events[DMR_DATA_EV_SMS_SENT] == 1);
	CHECK(stats.smsAcked == 1);

	// To a group: sent, no ACK expected
	reset();
	CHECK(sms_send(91, true, "to the group", true, DMR_SMS_FORMAT_TMS));
	runMainTask(200);
	CHECK((sentCount == 1) && (sent[0].kind == 'S') && (sent[0].dst == 91));
	CHECK(sms_send_state() == DMR_REQ_OK);

	// No ACK: sent SMS_TRIES times with the same sequence number, then failed
	reset();
	CHECK(sms_send(RADIO_B, false, "anyone?", true, DMR_SMS_FORMAT_TMS));
	runMainTask(SMS_TRIES * SMS_ACK_MS + 1000);
	CHECK(sentCount == SMS_TRIES);
	CHECK((sent[0].seq == sent[1].seq) && (sent[1].kind == 'S'));
	CHECK(sms_send_state() == DMR_REQ_FAILED);
	CHECK(events[DMR_DATA_EV_SMS_FAILED] == 1);

	// The channel never clears: given up after START_TIMEOUT_MS each try, then failed
	reset();
	channelClear = false;
	CHECK(sms_send(RADIO_B, false, "busy channel", false, DMR_SMS_FORMAT_TMS));
	runMainTask(START_TIMEOUT_MS + 2000);
	CHECK(sentCount == 0);
	CHECK(sms_send_state() == DMR_REQ_FAILED);
	CHECK(stats.txGaveUp == 1);
	channelClear = true;

	// The stack drops the list (no repeater): an unacknowledged message fails
	reset();
	txAutoDone = false;
	CHECK(sms_send(RADIO_B, false, "dropped", false, DMR_SMS_FORMAT_TMS));
	runMainTask(100);
	CHECK(dmrDataServiceIsBusy());
	dmrDataServiceTxDone(2);
	txOpen = false;
	runMainTask(100);
	CHECK(!dmrDataServiceIsBusy());
	CHECK(sms_send_state() == DMR_REQ_FAILED);
	CHECK(stats.txFailed == 1);
	txAutoDone = true;

	// The inbox through the API
	reset();
	receiveTMS(RADIO_A, "inbox one", 30);
	runMainTask(500);
	dmrDataMessage_t m;
	CHECK(sms_inbox_get(0, &m) && (strcmp(m.text, "inbox one") == 0) && m.unread && (m.src == RADIO_A));
	int unread = sms_inbox_unread();
	uint32_t serial = dmr_data_serial();
	sms_inbox_mark_read(0);
	CHECK(sms_inbox_unread() == unread - 1);
	CHECK(dmr_data_serial() != serial);
	CHECK(!sms_inbox_get(DMR_DATA_INBOX_SIZE, &m));

	// Delete (the UI's message actions): from the middle of a full, wrapped ring, then the newest; a new message
	// goes in front of the rest
	reset();
	static const char *const texts[] = { "m0", "m1", "m2", "m3", "m4" };
	for (int i = 0; i < 5; i++)
	{
		receiveTMS(RADIO_A, texts[i], (uint8_t)(40 + i));
		runMainTask(500);
	}
	CHECK(sms_inbox_count() == DMR_DATA_INBOX_SIZE);	// m4 m3 m2 m1 (m0 dropped)
	serial = dmr_data_serial();
	CHECK(sms_inbox_delete(1));				// m3
	CHECK(dmr_data_serial() != serial);
	CHECK(sms_inbox_count() == 3);
	const char *const after[] = { "m4", "m2", "m1" };
	for (int i = 0; i < 3; i++)
	{
		CHECK(sms_inbox_get(i, &m) && (strcmp(m.text, after[i]) == 0));
	}
	CHECK(sms_inbox_delete(0));				// m4
	CHECK(!sms_inbox_delete(2) && !sms_inbox_delete(-1));
	receiveTMS(RADIO_A, "m5", 50);
	runMainTask(500);
	const char *const now3[] = { "m5", "m2", "m1" };
	CHECK(sms_inbox_count() == 3);
	for (int i = 0; i < 3; i++)
	{
		CHECK(sms_inbox_get(i, &m) && (strcmp(m.text, now3[i]) == 0));
	}
	while (sms_inbox_count() > 0)
	{
		CHECK(sms_inbox_delete(0));
	}
	CHECK(!sms_inbox_get(0, &m) && sms_inbox_unread() == 0);
	receiveTMS(RADIO_A, "m6", 51);
	runMainTask(500);
	CHECK(sms_inbox_count() == 1 && sms_inbox_get(0, &m) && (strcmp(m.text, "m6") == 0));

	// Open a message by its ID, receive two more, then read and delete it by the same ID
	reset();
	while (sms_inbox_count() > 0)
	{
		CHECK(sms_inbox_delete(0));
	}
	receiveTMS(RADIO_A, "open me", 60);
	runMainTask(500);
	CHECK(sms_inbox_get(0, &m) && (m.inboxId != 0));
	uint16_t openId = m.inboxId;
	CHECK(sms_inbox_find(openId, &m, true) == 0);
	receiveTMS(RADIO_A, "later 1", 61);
	runMainTask(500);
	receiveTMS(RADIO_A, "later 2", 62);
	runMainTask(500);
	CHECK(sms_inbox_count() == 3);
	memset(&m, 0, sizeof(m));
	CHECK(sms_inbox_find(openId, &m, true) == 2);		// two newer ones moved it back
	CHECK((strcmp(m.text, "open me") == 0) && (m.inboxId == openId));
	CHECK(sms_inbox_find(openId, NULL, false) == 2);
	CHECK(sms_inbox_find(0, &m, false) == -1);		// 0 is never an ID
	CHECK(sms_inbox_delete_id(openId));
	CHECK(sms_inbox_count() == 2);
	CHECK(sms_inbox_find(openId, &m, false) == -1);
	CHECK(!sms_inbox_delete_id(openId));
	CHECK(sms_inbox_get(0, &m) && (strcmp(m.text, "later 2") == 0));
	CHECK(sms_inbox_get(1, &m) && (strcmp(m.text, "later 1") == 0));
}

// Data blocks long after their header are noise (gotcha 5.4); group data to the listen list is ours
static void testBlockWindow(void)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int count = dmrDataBuildTMS(false, OUR_ID, RADIO_A, "late blocks", 31, true, DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	int before = dmrDataServiceMessageCount() < DMR_DATA_INBOX_SIZE ? dmrDataServiceMessageCount() : 0;
	uint32_t received = stats.smsReceived;

	reset();
	millis += 60;
	dmrDataServiceRxBurst(&bursts[0], millis);
	millis += 500;
	for (int i = 1; i < count; i++)
	{
		dmrDataServiceRxBurst(&bursts[i], millis);
		millis += 60;
	}
	runMainTask(500);
	CHECK(stats.smsReceived == received);
	CHECK(stats.rxBlocksStale >= 1);
	(void)before;

	// Group 91 is in the listen list: kept, not ACKed (group)
	count = dmrDataBuildTMS(true, 91, RADIO_A, "to 91", 32, false, DMR_TYPE_RATE_3_4, 1, bursts, DMR_DATA_MAX_BURSTS);
	rxBursts(bursts, count);
	runMainTask(500);
	CHECK(stats.smsReceived == received + 1);
	CHECK(sentCount == 0);
	// Group 92 isn't
	count = dmrDataBuildTMS(true, 92, RADIO_A, "to 92", 33, false, DMR_TYPE_RATE_1, 1, bursts, DMR_DATA_MAX_BURSTS);
	rxBursts(bursts, count);
	runMainTask(500);
	CHECK(stats.smsReceived == received + 1);
}

// Not a channel we may send on (FM, RX only, hotspot): requests fail at once, replies aren't sent
static void testNotOnChannel(void)
{
	reset();
	ch.canTransmit = false;
	CHECK(dmr_signal_radio_check(RADIO_A));// queued in the mailbox ...
	runMainTask(100);
	CHECK(dmr_signal_state(NULL, NULL) == DMR_REQ_FAILED);// ... and failed at the next tick
	receiveTMS(RADIO_B, "no reply here", 3);
	runMainTask(6000);
	CHECK(sentCount == 0);
	ch.canTransmit = true;
}

// The reply queue and duplicate handling, with TMS messages
static void testTmsReplies(void)
{
	// Two messages from different radios before the main task runs: each gets its ACK, in order
	reset();
	receiveTMS(RADIO_A, "hello from A", 3);
	receiveTMS(RADIO_B, "hello from B", 7);
	CHECK(dmrDataServiceMessageCount() == 2);
	runMainTask(2000);
	CHECK(sentCount == 2);
	CHECK((sent[0].kind == 'T') && (sent[0].dst == RADIO_A) && (sent[0].seq == 3));
	CHECK((sent[1].kind == 'T') && (sent[1].dst == RADIO_B) && (sent[1].seq == 7));
	CHECK(events[DMR_DATA_EV_SMS_RECEIVED] == 2);
	CHECK(replyReadIdx == replyWriteIdx);

	// The same message again (the sender missed our ACK): ACKed again, kept once, rung once
	int before = dmrDataServiceMessageCount();
	reset();
	receiveTMS(RADIO_A, "retried", 9);
	runMainTask(2000);
	receiveTMS(RADIO_A, "retried", 9);
	runMainTask(2000);
	CHECK(dmrDataServiceMessageCount() == before + 1);
	CHECK(strcmp(dmrDataServiceMessage(0)->text, "retried") == 0);
	CHECK(sentCount == 2);
	CHECK((sent[0].kind == 'T') && (sent[0].dst == RADIO_A) && (sent[0].seq == 9));
	CHECK((sent[1].kind == 'T') && (sent[1].dst == RADIO_A) && (sent[1].seq == 9));
	CHECK(events[DMR_DATA_EV_SMS_RECEIVED] == 1);

	// The retry arriving before the first ACK has even gone: two ACKs, one message
	before = dmrDataServiceMessageCount();
	reset();
	receiveTMS(RADIO_B, "quick retry", 11);
	receiveTMS(RADIO_B, "quick retry", 11);
	runMainTask(2000);
	CHECK(dmrDataServiceMessageCount() == before + 1);
	CHECK(sentCount == 2);
	CHECK((sent[0].kind == 'T') && (sent[0].dst == RADIO_B) && (sent[1].kind == 'T') && (sent[1].dst == RADIO_B));

	// Same sequence number, other text, or other sender, or after DUPLICATE_MESSAGE_MS: a new message
	before = dmrDataServiceMessageCount();
	reset();
	receiveTMS(RADIO_A, "seq 20 first", 20);
	receiveTMS(RADIO_A, "seq 20 second", 20);
	receiveTMS(RADIO_B, "seq 20 first", 20);
	runMainTask(2000);
	millis += DUPLICATE_MESSAGE_MS;
	receiveTMS(RADIO_A, "seq 20 first", 20);
	runMainTask(2000);
	CHECK(dmrDataServiceMessageCount() == DMR_DATA_INBOX_SIZE);
	CHECK(before + 4 >= DMR_DATA_INBOX_SIZE);
	CHECK(sentCount == 4);
	CHECK(events[DMR_DATA_EV_SMS_RECEIVED] == 4);

	// Confirmed data from two radios: response then TMS ACK for the first, then the same for the second
	reset();
	receiveConfirmedTMS(RADIO_A, "confirmed A", 21, 2);
	receiveConfirmedTMS(RADIO_B, "confirmed B", 22, 5);
	runMainTask(5000);
	CHECK(sentCount == 4);
	CHECK((sent[0].kind == 'R') && (sent[0].dst == RADIO_A));
	CHECK((sent[1].kind == 'T') && (sent[1].dst == RADIO_A) && (sent[1].seq == 21));
	CHECK((sent[2].kind == 'R') && (sent[2].dst == RADIO_B));
	CHECK((sent[3].kind == 'T') && (sent[3].dst == RADIO_B) && (sent[3].seq == 22));

	// The TMS ACK after our link ACK waits TMS_ACK_GAP_MS and has a text's preambles, as MOTOTRBO radios
	// send it (dmr-data.md 5.1.1)
	reset();
	receiveConfirmedTMS(RADIO_A, "gap", 23, 3);
	runMainTask(1000);
	CHECK((sentCount == 1) && (sent[0].kind == 'R'));
	runMainTask(1000);
	CHECK((sentCount == 2) && (sent[1].kind == 'T') && (sent[1].seq == 23));
	CHECK(txHeader() == &lastTx[DMR_DATA_TX_PREAMBLES]);

	// A sender that never steps N(S) (BrandMeister sends 0 every time): other data with the same N(S) within
	// CNF_RX_DUPLICATE_MS is a new packet, passed on; the same data again is the retry, ACKed only
	reset();
	uint32_t dups = stats.rxConfirmedDuplicates;
	receiveConfirmedTMS(RADIO_C, "first from C", 1, 0);
	runMainTask(3000);
	receiveConfirmedTMS(RADIO_C, "second from C", 2, 0);
	runMainTask(3000);
	millis += 6000;
	now = millis;
	handlePacket(&confirmedTms);// the sender's retry: the same packet
	runMainTask(3000);
	CHECK(events[DMR_DATA_EV_SMS_RECEIVED] == 2);
	CHECK(strcmp(dmrDataServiceMessage(0)->text, "second from C") == 0);
	CHECK(stats.rxConfirmedDuplicates == dups + 1);
	CHECK(sentCount == 5);// R T, R T, then R only for the retry
	CHECK((sent[3].kind == 'T') && (sent[3].seq == 2) && (sent[4].kind == 'R') && (sent[4].dst == RADIO_C));

	// The same text resent with a new sequence number (BrandMeister after its TMS ACK wait): ACKed with the new
	// number, kept once
	reset();
	receiveTMS(RADIO_A, "resent text", 30);
	runMainTask(2000);
	millis += 28000;
	receiveTMS(RADIO_A, "resent text", 3);
	runMainTask(2000);
	CHECK((sentCount == 2) && (sent[0].seq == 30) && (sent[1].kind == 'T') && (sent[1].seq == 3));
	CHECK(events[DMR_DATA_EV_SMS_RECEIVED] == 1);

	// More than the queue holds before the main task runs: REPLY_QUEUE_SIZE - 1 are ACKed, the rest retry
	reset();
	for (int i = 0; i < REPLY_QUEUE_SIZE + 1; i++)
	{
		char text[16];

		snprintf(text, sizeof(text), "burst %d", i);
		receiveTMS(RADIO_A + i, text, 10 + i);
	}
	runMainTask(3000);
	CHECK(sentCount == REPLY_QUEUE_SIZE - 1);
	for (int i = 0; (i < sentCount) && (i < REPLY_QUEUE_SIZE - 1); i++)
	{
		CHECK((sent[i].kind == 'T') && (sent[i].dst == (uint32_t)(RADIO_A + i)) && (sent[i].seq == 10 + i));
	}

	// A reply the main task couldn't send for REPLY_QUEUE_MAX_AGE_MS is dropped, the next one still goes
	reset();
	receiveTMS(RADIO_A, "stale", 24);
	millis += REPLY_QUEUE_MAX_AGE_MS + 100;
	receiveTMS(RADIO_B, "fresh", 25);
	runMainTask(2000);
	CHECK(sentCount == 1);
	CHECK((sent[0].kind == 'T') && (sent[0].dst == RADIO_B) && (sent[0].seq == 25));

	// Across the 32 bit millisecond wraparound: still a duplicate, and the ACK isn't taken for stale
	reset();
	millis = 0xFFFFFF00u;
	receiveTMS(RADIO_B, "wrap", 26);
	runMainTask(2000);
	receiveTMS(RADIO_B, "wrap", 26);
	runMainTask(2000);
	CHECK(millis < 0x10000000u);
	CHECK(sentCount == 2);
	CHECK(events[DMR_DATA_EV_SMS_RECEIVED] == 1);
}
#endif	// CONFIG_DMR_TMS

// --- IP packets (dmrDataServiceSendIP): compression and confirmed delivery (docs/spec/dmr-data.md 11, 12) ---

static uint8_t ipL4[8 + 60];

static void udpDatagram(uint16_t srcPort, uint16_t dstPort, int payload)
{
	ipL4[0] = srcPort >> 8; ipL4[1] = srcPort & 0xFF; ipL4[2] = dstPort >> 8; ipL4[3] = dstPort & 0xFF;
	ipL4[4] = 0; ipL4[5] = (uint8_t)(8 + payload); ipL4[6] = 0; ipL4[7] = 0;
	for (int i = 0; i < payload; i++) ipL4[8 + i] = (uint8_t)(i * 3);
}

static const dmrBurst_t *txHeader(void)
{
	for (int i = 0; i < lastTxCount; i++)
	{
		if (lastTx[i].dataType == DMR_TYPE_DATA_HEADER)
		{
			return &lastTx[i];
		}
	}
	return NULL;
}

static void respond(uint32_t from, uint8_t sap, uint8_t response, const uint8_t *flags)
{
	dmrBurst_t r[2];
	int n = dmrDataBuildResponse(sap, OUR_ID, from, response, flags, r);

	r[0].flags = 0;
	rxBursts(r, n);
}

static void ipSettings(uint8_t compress, uint8_t mode, uint8_t tries, uint32_t rule0, uint32_t rule1)
{
	dmrDataSettings_t set;

	dmrDataServiceGetSettings(&set);
	set.udpCompress = compress;
	set.ipConfirmed = mode;
	set.ipConfirmedTries = tries;
	set.ipConfirmedRule[0] = rule0;
	set.ipConfirmedRule[1] = rule1;
	dmrDataServiceSetSettings(&set);
}

// Long enough for a list of ours to go, though our previous one ended just before (the post-TX guard)
#define SEND_MS		(DMR_DATA_TX_GUARD_MS + 100)

static void testIpQueueDeadline(void)
{
	reset();
	channelClear = false;
	udpDatagram(50000, 161, 60);
	int lists = txLists;

	CHECK(dmrDataServiceSendUDP(false, RADIO_B, 50000, 161, ipL4 + 8, sizeof(ipL4) - 8));
	runMainTask(2000);
	CHECK(dmrDataServiceSendIPDelivery(false, RADIO_A, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4), DMR_IPS_UNCONFIRMED));
	runMainTask(8020);// the older list expires and the IP request takes its place
	CHECK(dmrDataServiceIsBusy() && dmrDataServiceIpBusy() && txLists == lists);
	runMainTask(1970);
	CHECK(dmrDataServiceIpBusy() && txLists == lists);
	runMainTask(10);// 10 s since the IP request, not since it took the list
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_FAILED);
	CHECK(!dmrDataServiceIsBusy() && txLists == lists);

	runMainTask(1990);
	channelClear = true;
	runMainTask(10);// clearing at 12 s must not send the expired list
	CHECK(txLists == lists && dmrDataServiceIpResult() == DMR_REQ_FAILED);
}

static void testIpTx(void)
{
	dmrDataStats_t st0, st;
	reset();
	decodeTx = false;
	dmrDataServiceGetStats(&st0);

	// Unconfirmed, compressed: the SAP 3 packet on air, done as soon as it has gone
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	udpDatagram(50000, 161, 60);
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	CHECK(!dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));// one at a time
	CHECK(dmrDataServiceIpBusy());
	runMainTask(SEND_MS);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);
	CHECK(lastTxCount == DMR_DATA_TX_PREAMBLES + 1 + 7 && txHeader() != NULL && (txHeader()->payload[0] & 0x0F) == DMR_DPF_UNCONFIRMED &&
	      (txHeader()->payload[1] >> 4) == DMR_SAP_UDPIP_COMPRESSION && lastTx[lastTxCount - 1].dataType == DMR_TYPE_RATE_1_2);

	// Confirmed for UDP port 161 (at rate 3/4: a MOTOTRBO radio refuses rate 1/2 confirmed, docs/spec/dmr-data.md 12.9): C_HEAD with F and N(S), the blocks, the data terminator (direct mode); the ACK ends it
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, DMR_IPC_PORT | 161, RADIO_B);
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(SEND_MS);
	const dmrBurst_t *h = txHeader();
	CHECK(h != NULL && (h->payload[0] & 0x4F) == (0x40 | DMR_DPF_CONFIRMED) && (h->payload[8] & 0x80) &&
	      (h->payload[8] & 0x7F) == 5 && (h->payload[9] & 0x0F) == 0x08);// rate 3/4: 73 octets in 16: 5 blocks
	uint8_t ns = (h->payload[9] >> 4) & 7;
	CHECK(lastTx[lastTxCount - 1].dataType == DMR_TYPE_TERMINATOR_LC && (lastTx[lastTxCount - 1].payload[8] & 0x67) == (0x60 | ns));
	CHECK(lastTxCount == DMR_DATA_TX_PREAMBLES + 1 + 5 + 1 && h[1].dataType == DMR_TYPE_RATE_3_4);
	CHECK(dmrDataServiceIpBusy());
	dmrDataServiceGetStats(&st);
	uint32_t other = st.ipCnfOther;
	respond(RADIO_B, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);// another radio's: not ours
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK((ns + 1) & 7), NULL);// another packet's
	CHECK(dmrDataServiceIpBusy());
	// Both kept for the debug link: the last is A's (source ours), the other N(S), while we wait, confirmed
	dmrDataServiceGetStats(&st);
	CHECK(st.ipCnfOther == other + 2 &&
	      st.ipCnfOtherLast == (DMR_RESPONSE_ACK((ns + 1) & 7) | (DMR_SAP_UDPIP_COMPRESSION << 8) |
	                            (DMR_SAP_UDPIP_COMPRESSION << 12) | ((uint32_t)ns << 16) | (1UL << 19) | (3UL << 20) |
	                            (1UL << 22)));
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);

	// The bench's rate override: the same packet confirmed at rate 1/2 (10 octets a block: 8), then back to 3/4
	CHECK(dmrDataServiceIpConfirmedRate() == DMR_TYPE_RATE_3_4);
	dmrDataServiceSetIpConfirmedRate(DMR_TYPE_RATE_1_2);
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(SEND_MS);
	h = txHeader();
	CHECK(h != NULL && (h->payload[0] & 0x4F) == (0x40 | DMR_DPF_CONFIRMED) && (h->payload[8] & 0x7F) == 8 &&
	      lastTxCount == DMR_DATA_TX_PREAMBLES + 1 + 8 + 1 && h[1].dataType == DMR_TYPE_RATE_1_2 &&
	      h[8].dataType == DMR_TYPE_RATE_1_2);
	ns = (h->payload[9] >> 4) & 7;
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);
	dmrDataServiceSetIpConfirmedRate(DMR_TYPE_RATE_3_4);

	// The ACK before the stack reports our list done (BrandMeister answers that fast): taken, the late report ignored
	txAutoDone = false;
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(SEND_MS);
	ns = (ns + 1) & 7;
	CHECK(txOpen && dmrDataServiceIpBusy() && ((txHeader()->payload[9] >> 4) & 7) == ns);
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);
	txOpen = false;
	dmrDataServiceTxDone(0);
	txAutoDone = true;
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);

	// The ACK after our wait, while the next try waits for the channel (the hotspot sending that ACK): taken, the
	// retry dropped
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(SEND_MS);
	ns = (ns + 1) & 7;
	int listsBefore = txLists;
	ch.canTransmit = false;
	runMainTask(DMR_IPC_RESPONSE_MS + 100);
	CHECK(dmrDataServiceIpBusy() && txLists == listsBefore);
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);
	ch.canTransmit = true;
	runMainTask(1000);
	CHECK(txLists == listsBefore);

	// The next one to the same radio takes the next N(S); a selective ACK has blocks 1 and 3 sent again (F clear)
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(SEND_MS);
	CHECK(((txHeader()->payload[9] >> 4) & 7) == ((ns + 1) & 7));
	ns = (ns + 1) & 7;
	uint8_t flags[8] = { 0xF5, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_SACK(ns), flags);
	runMainTask(SEND_MS);
	h = txHeader();
	CHECK(h != NULL && !(h->payload[8] & 0x80) && (h->payload[8] & 0x7F) == 2 && ((h->payload[9] >> 4) & 7) == ns);
	CHECK(h != NULL && h[1].dataType == DMR_TYPE_RATE_3_4 && (h[1].payload[0] >> 1) == 1 && (h[2].payload[0] >> 1) == 3);
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);

	// N(S) out of sequence (the receiver last had VI 3): the packet again as number 4, a first try
	CHECK(dmrDataServiceSendIP(false, RADIO_B, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_ICMP, ipL4, 24));// the rule for RADIO_B
	runMainTask(SEND_MS);
	ns = (txHeader()->payload[9] >> 4) & 7;
	CHECK((txHeader()->payload[1] >> 4) == DMR_SAP_IP);
	respond(RADIO_B, DMR_SAP_IP, 0x40 | (DMR_RESPONSE_NACK_SEQUENCE << 3) | 3, NULL);
	runMainTask(SEND_MS);
	CHECK(((txHeader()->payload[9] >> 4) & 7) == 4 && (txHeader()->payload[8] & 0x80));
	respond(RADIO_B, DMR_SAP_IP, DMR_RESPONSE_ACK(4), NULL);
	CHECK(dmrDataServiceIpResult() == DMR_REQ_OK);

	// No answer: DMR_IPC_TRIES_DEFAULT transmissions DMR_IPC_RESPONSE_MS apart (the retries whole, F clear), then failed
	int lists = txLists;
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(SEND_MS);
	CHECK(txHeader()->payload[8] & 0x80);
	ns = (txHeader()->payload[9] >> 4) & 7;
	runMainTask(DMR_IPC_RESPONSE_MS);
	CHECK(!(txHeader()->payload[8] & 0x80) && (txHeader()->payload[8] & 0x7F) == 5);
	CHECK(((txHeader()->payload[9] >> 4) & 7) == ns);
	runMainTask(DMR_IPC_TRIES_DEFAULT * DMR_IPC_RESPONSE_MS);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_FAILED && txLists - lists == DMR_IPC_TRIES_DEFAULT);

	// The next packet to the same radio takes the next N(S), even after failure. Two tries, no data terminator.
	ipSettings(DMR_UDPC_OFF, DMR_IPC_ALL, 2, 0, 0);
	ch.rmo = true;
	lists = txLists;
	ipL4[8]++;
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(SEND_MS);
	CHECK(lastTx[lastTxCount - 1].dataType == DMR_TYPE_RATE_3_4 && (txHeader()->payload[1] >> 4) == DMR_SAP_IP);
	CHECK(((txHeader()->payload[9] >> 4) & 7) == ((ns + 1) & 7));
	runMainTask(3 * DMR_IPC_RESPONSE_MS);
	CHECK(dmrDataServiceIpResult() == DMR_REQ_FAILED && txLists - lists == 2);
	ch.rmo = false;

	// Never confirmed to a group (a packet of the air MTU does go confirmed: testIpAirMtu)
	CHECK(dmrDataServiceSendIP(true, 9, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(SEND_MS);
	CHECK((txHeader()->payload[0] & 0x0F) == DMR_DPF_UNCONFIRMED && dmrDataServiceIpResult() == DMR_REQ_OK);

	// Not a channel we may send on: refused; a channel that stops being one: given up after IP_QUEUE_TIMEOUT_MS
	ch.canTransmit = false;
	runMainTask(20);
	CHECK(!dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	ch.canTransmit = true;
	runMainTask(20);
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	ch.canTransmit = false;
	runMainTask(IP_QUEUE_TIMEOUT_MS + 100);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_FAILED);
	ch.canTransmit = true;

	dmrDataServiceGetStats(&st);
	CHECK(st.ipPackets - st0.ipPackets == 11 && st.ipSent - st0.ipSent == 8 && st.ipFailed - st0.ipFailed == 3);
	CHECK(st.ipConfirmed - st0.ipConfirmed == 8 && st.ipCnfAcks - st0.ipCnfAcks == 6 && st.ipCnfSacks - st0.ipCnfSacks == 1);
	CHECK(st.ipCnfNacks - st0.ipCnfNacks == 1 && st.ipCnfResyncs - st0.ipCnfResyncs == 1 && st.ipCnfTooLong - st0.ipCnfTooLong == 0);
	CHECK(st.ipCnfTimeouts - st0.ipCnfTimeouts == DMR_IPC_TRIES_DEFAULT + 3 && st.ipCnfFailed - st0.ipCnfFailed == 3);
	CHECK(st.ipCnfRetries - st0.ipCnfRetries == 2 + (DMR_IPC_TRIES_DEFAULT - 1) + 1);
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	decodeTx = true;
}

static void testIpNsWrap(void)
{
	reset();
	decodeTx = false;
	dmrDataServiceSetTxSpacing(0, true);
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_ALL, 1, 0, 0);
	udpDatagram(50000, 161, 60);

	// Message 1 is received, but its ACK is delayed until the same N(S) is used again.
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
			DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(20);
	uint8_t firstNs = (txHeader()->payload[9] >> 4) & 7;
	runMainTask(DMR_IPC_RESPONSE_MS + 20);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_FAILED);
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_ALL, 2, 0, 0);

	// Move through the other seven sequence values. Message 2 has the next N(S) already; the out-of-sequence NACK that
	// asks for the same number sends it again at once.
	for (int message = 2; message <= 8; message++)
	{
		ipL4[8] = (uint8_t)message;
		CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
				DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
		runMainTask(20);
		if (message == 2)
		{
			if (ipx.state == IPX_QUEUED)
			{
				runMainTask(DMR_IPC_RESPONSE_MS + 20);
			}
			respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION,
					0x40 | (DMR_RESPONSE_NACK_SEQUENCE << 3) | firstNs, NULL);
			runMainTask(20);
		}
		uint8_t ns = (uint8_t)((firstNs + message - 1) & 7);
		CHECK(((txHeader()->payload[9] >> 4) & 7) == ns);
		respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);
		CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);
	}

	// Message 9 wraps to message 1's N(S). Its stale ACK must arrive before the new attempt can be outstanding.
	int lists = txLists;
	ipL4[8] = 9;
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
			DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(20);
	CHECK(txLists == lists && ipx.state == IPX_QUEUED && ipx.tries == 0);
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(firstNs), NULL);
	CHECK(dmrDataServiceIpBusy() && ipx.state == IPX_QUEUED && ipx.tries == 0);
	runMainTask(DMR_IPC_RESPONSE_MS + 20);
	CHECK(txLists == lists + 1 && ((txHeader()->payload[9] >> 4) & 7) == firstNs && dmrDataServiceIpBusy());
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(firstNs), NULL);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);

	dmrDataServiceSetTxSpacing(DMR_DATA_TX_GUARD_MS, true);
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	decodeTx = true;
}

static void testIpNsPeerEviction(void)
{
	const uint32_t dst = RADIO_A;

	reset();
	memset(peers, 0, sizeof(peers));
	peerNext = 0;
	decodeTx = false;
	dmrDataServiceSetTxSpacing(0, true);
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_ALL, 1, 0, 0);
	udpDatagram(50000, 161, 60);

	CHECK(dmrDataServiceSendIP(false, dst, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
			DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(20);
	uint8_t retiredNs = (txHeader()->payload[9] >> 4) & 7;
	respond(dst, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(retiredNs), NULL);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);
	uint32_t reuseAt = nsReuseAt(dst, retiredNs);
	CHECK((reuseAt != 0) && ((int32_t)(now - reuseAt) < 0));
	// 25 days later the N(S) is free, not held again
	uint32_t retiredAt = now;
	now = reuseAt + 0x80000010u;
	CHECK(nsReuseAt(dst, retiredNs) == 0);
	now = retiredAt;

	// Fill every other peer slot; A's retired N(S) must keep its entry from being reused.
	for (uint32_t id = dst + 1; id <= dst + CNF_PEERS; id++)
	{
		(void)nsFor(id);
	}
	while ((((now ^ dst ^ (now >> 7)) & 7) != retiredNs) && ((int32_t)(now - reuseAt) < 0))
	{
		runMainTask(10);
	}
	CHECK((((now ^ dst ^ (now >> 7)) & 7) == retiredNs) && ((int32_t)(now - reuseAt) < 0));

	int lists = txLists;
	CHECK(dmrDataServiceSendIP(false, dst, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
			DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(20);
	uint8_t nextNs = (txHeader()->payload[9] >> 4) & 7;
	CHECK(txLists == lists + 1 && nextNs != retiredNs);
	respond(dst, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(nextNs), NULL);

	dmrDataServiceSetTxSpacing(DMR_DATA_TX_GUARD_MS, true);
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	decodeTx = true;
}

// N(S) bookkeeping of a confirmed packet around a resynchronization, a full peer table and a packet never sent
static void testIpNsHeld(void)
{
	reset();
	memset(peers, 0, sizeof(peers));
	peerNext = 0;
	decodeTx = false;
	dmrDataServiceSetTxSpacing(0, true);
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_ALL, 3, 0, 0);
	udpDatagram(50000, 161, 60);

	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
			DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(20);
	uint8_t ns = (txHeader()->payload[9] >> 4) & 7;
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);

	// The next packet's NACK asks for the N(S) just retired: held, and the first packet's second ACK doesn't end it
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
			DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(20);
	int lists = txLists;
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, 0x40 | (DMR_RESPONSE_NACK_SEQUENCE << 3) | ((ns - 1) & 7), NULL);
	runMainTask(20);
	CHECK(txLists == lists);
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);
	CHECK(dmrDataServiceIpBusy());
	runMainTask(DMR_IPC_RESPONSE_MS + 20);
	CHECK((txLists == lists + 1) && (((txHeader()->payload[9] >> 4) & 7) == ns));

	// The table is full of radios heard lately: the one we wait for keeps its entry, so its N(S) is held after the ACK
	for (uint32_t id = RADIO_A + 1; id <= RADIO_A + CNF_PEERS + 2; id++)
	{
		int i = peerFind(id);

		peers[i].rxUsed = true;
		peers[i].rxAt = now;
	}
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK(ns), NULL);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);
	CHECK((nsReuseAt(RADIO_A, ns) != 0) && (nsFor(RADIO_A) == ((ns + 1) & 7)));

	// A packet given up on a busy channel never used its N(S): the next one goes at once
	channelClear = false;
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
			DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(START_TIMEOUT_MS + 20);
	CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_FAILED);
	channelClear = true;
	lists = txLists;
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
			DMR_IP_PROTO_UDP, ipL4, sizeof(ipL4)));
	runMainTask(20);
	CHECK((txLists == lists + 1) && (((txHeader()->payload[9] >> 4) & 7) == ((ns + 1) & 7)));
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK((ns + 1) & 7), NULL);

	dmrDataServiceSetTxSpacing(DMR_DATA_TX_GUARD_MS, true);
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	decodeTx = true;
}

// The packet in lastTx, decoded by the codec's receiver; NULL if none
static const dmrDataPacket_t *txPacket(void)
{
	const dmrDataPacket_t *got = NULL;

	dmrDataRxReset();
	for (int i = 0; i < lastTxCount; i++)
	{
		if (dmrDataRxBurst(&lastTx[i]) == DMR_DATA_RX_PACKET)
		{
			got = &dmrDataRxPacket;
		}
	}
	return got;
}

#if CONFIG_DMR_TMS
// With confirmed IP data on, TMS goes as a MOTOTRBO radio sends it to BrandMeister (dmr-data.md 5.1.1): our text and
// our TMS ACK as confirmed data, uncompressed (UDP 4007 is an application port) unless compression covers every port
static void testTmsConfirmed(void)
{
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);

	// Our text: confirmed, SAP 4; the link ACK alone doesn't end it, the TMS ACK does; no retry after the link ACK
	reset();
	CHECK(sms_send(RADIO_A, false, "hello A", true, DMR_SMS_FORMAT_TMS));
	runMainTask(SEND_MS);
	const dmrBurst_t *h = txHeader();
	CHECK((sentCount == 1) && (sent[0].kind == 'S') && h != NULL && (h->payload[0] & 0x0F) == DMR_DPF_CONFIRMED &&
		  (h->payload[1] >> 4) == DMR_SAP_IP && h == &lastTx[DMR_DATA_TX_PREAMBLES]);
	uint8_t ns = (h->payload[9] >> 4) & 7;
	uint8_t seq = sent[0].seq;
	respond(RADIO_A, DMR_SAP_IP, DMR_RESPONSE_ACK(ns), NULL);
	runMainTask(3000);
	CHECK((sentCount == 1) && (sms_send_state() == DMR_REQ_SENDING));
	{
		dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
		rxBursts(bursts, dmrDataBuildTMSAck(OUR_ID, RADIO_A, seq, 1, bursts, DMR_DATA_MAX_BURSTS));
	}
	runMainTask(200);
	CHECK((sms_send_state() == DMR_REQ_OK) && (stats.smsAcked >= 1));

	// The link ACK lost, the TMS ACK heard: done, and the retries stop
	reset();
	CHECK(sms_send(RADIO_A, false, "lost link ACK", true, DMR_SMS_FORMAT_TMS));
	runMainTask(SEND_MS);
	seq = sent[0].seq;
	{
		dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
		rxBursts(bursts, dmrDataBuildTMSAck(OUR_ID, RADIO_A, seq, 1, bursts, DMR_DATA_MAX_BURSTS));
	}
	runMainTask(200);
	CHECK(sms_send_state() == DMR_REQ_OK);
	runMainTask(5 * DMR_IPC_RESPONSE_MS);
	CHECK((sentCount == 1) && !dmrDataServiceIpBusy());

	// No answer at all: the confirmed tries with the same sequence number, then failed (no link ACK: not delivered)
	reset();
	CHECK(sms_send(RADIO_B, false, "anyone?", true, DMR_SMS_FORMAT_TMS));
	runMainTask(DMR_IPC_TRIES_DEFAULT * (DMR_IPC_RESPONSE_MS + 500) + SMS_ACK_MS);
	CHECK((sentCount == DMR_IPC_TRIES_DEFAULT) && (sent[0].seq == sent[sentCount - 1].seq));
	CHECK(sms_send_state() == DMR_REQ_FAILED);

	// A text from A: our link ACK, then our TMS ACK confirmed after TMS_ACK_GAP_MS; A's link ACK ends it
	reset();
	receiveConfirmedTMS(RADIO_A, "to us", 24, 4);
	runMainTask(2000 + SEND_MS);
	h = txHeader();
	CHECK((sentCount == 2) && (sent[0].kind == 'R') && (sent[1].kind == 'T') && (sent[1].seq == 24));
	CHECK(h != NULL && (h->payload[0] & 0x0F) == DMR_DPF_CONFIRMED && (h->payload[1] >> 4) == DMR_SAP_IP);
	respond(RADIO_A, DMR_SAP_IP, DMR_RESPONSE_ACK((h->payload[9] >> 4) & 7), NULL);
	CHECK(!dmrDataServiceIpBusy());
	runMainTask(10000);
	CHECK(sentCount == 2);

	// Without A's link ACK: sent DMR_IPC_TRIES_DEFAULT times, then dropped
	reset();
	receiveConfirmedTMS(RADIO_A, "to us again", 25, 5);
	runMainTask(2000 + DMR_IPC_TRIES_DEFAULT * (DMR_IPC_RESPONSE_MS + 500));
	CHECK((sentCount == 1 + DMR_IPC_TRIES_DEFAULT) && !dmrDataServiceIpBusy());
	CHECK((sent[1].kind == 'T') && (sent[1].seq == 25) && (sent[DMR_IPC_TRIES_DEFAULT].kind == 'T') &&
		  (sent[DMR_IPC_TRIES_DEFAULT].seq == 25));

	// Compression for every port: the TMS ACK's UDP header compressed (SAP 3)
	ipSettings(DMR_UDPC_ALL, DMR_IPC_RULES, 0, 0, 0);
	reset();
	receiveConfirmedTMS(RADIO_A, "compressed", 26, 6);
	runMainTask(2000 + SEND_MS);
	h = txHeader();
	CHECK((sentCount == 2) && (sent[1].kind == 'T') && (sent[1].seq == 26) && h != NULL &&
		  (h->payload[1] >> 4) == DMR_SAP_UDPIP_COMPRESSION);
	respond(RADIO_A, DMR_SAP_UDPIP_COMPRESSION, DMR_RESPONSE_ACK((h->payload[9] >> 4) & 7), NULL);
	CHECK(!dmrDataServiceIpBusy());
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
}
#endif

// The air MTU (dmrData.h, docs/spec/dmr-data.md 12.8): a UDP datagram whose user data on the air is exactly
// DMR_DATA_IP_MTU octets goes in one transmission (the preambles, the header, 50 blocks), with either header; one octet
// more doesn't go at all. It is not below the USB link's MTU, and it goes confirmed too: 38 rate 3/4 blocks and the
// terminator
static void testIpAirMtu(void)
{
	static uint8_t l4[8 + DMR_DATA_IP_MTU];
	static const struct { uint8_t compress; uint8_t sap; int header; } cases[] = {
		{ DMR_UDPC_OFF, DMR_SAP_IP, 28 },// the full IPv4 / UDP header
		{ DMR_UDPC_AUTO, DMR_SAP_UDPIP_COMPRESSION, 9 },// 50000 to 161: both ports in extended headers
	};
	const int blocks = 50, cnfBlocks = 38;
	dmrDataStats_t st0, st;

	reset();
	decodeTx = false;
	CHECK(DMR_DATA_IP_MTU == 596 && DMR_DATA_IP_MTU >= 586);// as the spec gives it; IPGW_LINK_MTU
	CHECK(dmrDataPacketBursts(DMR_DATA_IP_MTU, DMR_TYPE_RATE_1_2) == 1 + blocks);
	CHECK(dmrDataConfirmedBlocks(DMR_DATA_IP_MTU, DMR_TYPE_RATE_3_4) == cnfBlocks);
	CHECK(DMR_DATA_TX_PREAMBLES + 1 + cnfBlocks + 1 <= DMR_DATA_MAX_BURSTS);
	for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
	{
		for (int extra = 0; extra <= 1; extra++)
		{
			for (int cnf = 0; cnf <= 1; cnf++)
			{
				int payload = DMR_DATA_IP_MTU - cases[c].header + extra;
				int lists = txLists;

				ipSettings(cases[c].compress, cnf ? DMR_IPC_ALL : DMR_IPC_OFF, 1, 0, 0);
				l4[0] = 50000 >> 8; l4[1] = 50000 & 0xFF; l4[2] = 0; l4[3] = 161;
				l4[4] = (uint8_t)((8 + payload) >> 8); l4[5] = (uint8_t)(8 + payload); l4[6] = 0; l4[7] = 0;
				for (int i = 0; i < payload; i++) l4[8 + i] = (uint8_t)(i * 7 + c);
				dmrDataServiceGetStats(&st0);
				CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
											DMR_IP_PROTO_UDP, l4, 8 + payload));
				runMainTask(SEND_MS);
				if (extra != 0)
				{
					dmrDataServiceGetStats(&st);
					CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_FAILED);
					CHECK(st.ipFailed - st0.ipFailed == 1 && txLists == lists);// nothing of it on air
					continue;
				}
				CHECK(txLists - lists == 1);
				const dmrBurst_t *h = txHeader();
				CHECK(h != NULL && (h->payload[1] >> 4) == cases[c].sap);
				if (cnf)
				{
					// Unanswered: one try, then given up
					CHECK(h != NULL && (h->payload[0] & 0x0F) == DMR_DPF_CONFIRMED && (h->payload[8] & 0x7F) == cnfBlocks);
					CHECK(lastTxCount == DMR_DATA_TX_PREAMBLES + 1 + cnfBlocks + 1 && lastTx[lastTxCount - 1].dataType == DMR_TYPE_TERMINATOR_LC);
					runMainTask(2 * DMR_IPC_RESPONSE_MS);
					dmrDataServiceGetStats(&st);
					CHECK(!dmrDataServiceIpBusy() && st.ipConfirmed - st0.ipConfirmed == 1);
					CHECK(st.ipCnfTooLong == st0.ipCnfTooLong);
					continue;
				}
				dmrDataServiceGetStats(&st);
				CHECK(!dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK && st.ipSent - st0.ipSent == 1);
				CHECK(h != NULL && (h->payload[0] & 0x0F) == DMR_DPF_UNCONFIRMED && (h->payload[8] & 0x7F) == blocks);
				// As many preambles as fit: fewer than DMR_DATA_TX_PREAMBLES at the MTU
				CHECK(lastTxCount == ((DMR_DATA_TX_PREAMBLES + 1 + blocks < DMR_DATA_MAX_BURSTS) ?
				      (DMR_DATA_TX_PREAMBLES + 1 + blocks) : DMR_DATA_MAX_BURSTS));
				const dmrDataPacket_t *p = txPacket();
				CHECK(p != NULL && p->length == DMR_DATA_IP_MTU && p->sap == cases[c].sap);
				CHECK(p != NULL && memcmp(&p->data[cases[c].header], &l4[8], payload) == 0);
			}
		}
	}
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	decodeTx = true;
}

// Real IP addresses (docs/spec/dmr-data.md 11.1): an IP destination other than the ID's goes with the full header in
// every compression mode, with the TTL given; to us, a packet for another address is passed on, not answered
static void testIpAddresses(void)
{
	const uint32_t OFF_NET = 0xC0A80A05u;		// 192.168.10.5
	dmrDataUDP_t udp;
	reset();
	decodeTx = false;

	ipSettings(DMR_UDPC_ALL, DMR_IPC_OFF, 0, 0, 0);
	udpDatagram(50000, 161, 20);
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, OFF_NET, 30, DMR_IP_PROTO_UDP, ipL4, 8 + 20));
	runMainTask(SEND_MS);
	const dmrDataPacket_t *p = txPacket();
	CHECK(p != NULL && p->sap == DMR_SAP_IP && p->dst == RADIO_A && p->src == OUR_ID && p->data[8] == 30);
	CHECK(p != NULL && dmrDataGetUDP(p, &udp) && udp.dstIp == OFF_NET && udp.srcIp == dmrDataIdAddress(false, OUR_ID));
	// The IDs' addresses, as the service's own packets have: compressed, the TTL not on the air
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP,
							   ipL4, 8 + 20));
	runMainTask(SEND_MS);
	p = txPacket();
	CHECK(p != NULL && p->sap == DMR_SAP_UDPIP_COMPRESSION);
	CHECK(p != NULL && dmrDataGetUDP(p, &udp) && udp.dstIp == dmrDataIdAddress(false, RADIO_A));
	// From the host behind us (usb-network.md 3.1): our peripheral network address, SAID 1, under the ID the packet
	// goes from, also when the channel's ID changed after it was queued
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OUR_PERIPHERAL, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT,
							   DMR_IP_PROTO_UDP, ipL4, 8 + 20));
	ch.ownId = OUR_ID + 1;
	runMainTask(SEND_MS);
	p = txPacket();
	CHECK(p != NULL && p->sap == DMR_SAP_UDPIP_COMPRESSION && p->src == OUR_ID + 1 && p->data[2] == 0x10);
	CHECK(p != NULL && dmrDataGetUDP(p, &udp) && udp.srcIp == dmrDataPeripheralAddress(OUR_ID + 1));
	ch.ownId = OUR_ID;
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	decodeTx = true;

	// An LRRP request to our ID: answered when its IP destination is our ID's address, only passed on when it is
	// another's (we route it, the host answers), also one with our ID's 24 bits under another first octet
	settings.hasGps = true;
	haveLocation = true;
	static const uint8_t request[] = { 0x05, 0x09, 0x22, 0x04, 0x0a, 0x0b, 0x0c, 0x0d, 0x51, 0x62, 0x57 };
	uint8_t l4[8 + sizeof(request)] = { DMR_UDP_PORT_LRRP >> 8, DMR_UDP_PORT_LRRP & 0xFF, DMR_UDP_PORT_LRRP >> 8,
										DMR_UDP_PORT_LRRP & 0xFF, 0, sizeof(l4), 0, 0 };
	memcpy(&l4[8], request, sizeof(request));
	static const uint32_t to[3] = { OFF_NET, 0x0A0003E8u, 0 };// 10.0.3.232: an off-net host, ID 1000's 24 bits
	static const int answers[3] = { 0, 0, 1 };
	for (int i = 0; i < 3; i++)
	{
		const uint8_t *pdu;
		uint8_t sap;
		dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
		uint32_t dstIp = to[i] ? to[i] : dmrDataIdAddress(false, OUR_ID);
		int n = dmrDataEncodeIP(false, OUR_ID, LRRP_SERVER, dstIp, dmrDataIdAddress(false, LRRP_SERVER), DMR_IP_TTL_DEFAULT,
								DMR_IP_PROTO_UDP, l4, sizeof(l4), false, 1, &pdu, &sap);
		int count = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, false, OUR_ID, LRRP_SERVER, pdu, n, DMR_TYPE_RATE_1_2, 1,
									   bursts, DMR_DATA_MAX_BURSTS);
		int heard = packetsHeard;

		sentCount = 0;
		rxBursts(bursts, count);
		runMainTask(3000);
		CHECK(packetsHeard == heard + 1);
		CHECK(countLrrp(0x07) == answers[i]);
	}
	reset();
}

// Confirmed data to us: a bad block asked for again with a selective ACK, the retry completes the packet (passed on
// once), the same packet again is ACKed but not passed on; lost bursts asked for after CNF_RX_STALL_MS; a CRC-32
// failure with good blocks NACKed
static void testConfirmedRx(void)
{
	dmrBurst_t b[DMR_DATA_MAX_BURSTS];
	uint8_t pdu[60];
	dmrDataStats_t st0, st;

	reset();
	decodeTx = false;
	dmrDataServiceGetStats(&st0);
	for (int i = 0; i < (int)sizeof(pdu); i++) pdu[i] = (uint8_t)(i + 1);
	int n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_A, pdu, sizeof(pdu), DMR_TYPE_RATE_1_2, 6, true, 0, 1, b, DMR_DATA_MAX_BURSTS);
	CHECK(n == 1 + 1 + 7);
	b[4].payload[7] ^= 0x04;// block 2
	int heard = packetsHeard;
	rxBursts(b, n);
	runMainTask(200);
	CHECK(packetsHeard == heard && lastTxCount == 2);
	CHECK((lastTx[0].payload[0] & 0x0F) == DMR_DPF_RESPONSE && lastTx[0].payload[9] == DMR_RESPONSE_SACK(6) &&
	      lastTx[1].payload[0] == 0xFB && lastTx[1].payload[1] == 0xFF);
	n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_A, pdu, sizeof(pdu), DMR_TYPE_RATE_1_2, 6, false, 1ULL << 2, 0, b, DMR_DATA_MAX_BURSTS);
	rxBursts(b, n);
	runMainTask(200);
	CHECK(packetsHeard == heard + 1 && lastTxCount == 1 && lastTx[0].payload[9] == DMR_RESPONSE_ACK(6));

	// Our ACK lost: the sender sends it all again (F clear), the same N(S): ACKed, not passed on
	n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_A, pdu, sizeof(pdu), DMR_TYPE_RATE_1_2, 6, false, ~0ULL, 0, b, DMR_DATA_MAX_BURSTS);
	rxBursts(b, n);
	runMainTask(200);
	CHECK(packetsHeard == heard + 1 && lastTx[0].payload[9] == DMR_RESPONSE_ACK(6));

	// The next packet, its last two bursts lost: after the stall the selective ACK asks for blocks 5 and 6
	n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_A, pdu, sizeof(pdu), DMR_TYPE_RATE_1_2, 7, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
	rxBursts(b, n - 2);
	runMainTask(CNF_RX_STALL_MS + 200);
	CHECK(lastTx[0].payload[9] == DMR_RESPONSE_SACK(7) && lastTx[1].payload[0] == 0x9F);
	CHECK(packetsHeard == heard + 1);

	// BrandMeister's case: rate 3/4, N(S) 0, one middle block lost on the way: selective ACK, then that block alone
	{
		uint8_t big[150];
		for (int i = 0; i < (int)sizeof(big); i++) big[i] = (uint8_t)(i * 7 + 3);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_C, big, sizeof(big), DMR_TYPE_RATE_3_4, 0, true, 0, 1, b, DMR_DATA_MAX_BURSTS);
		dmrBurst_t lost[DMR_DATA_MAX_BURSTS];
		int m = 0;
		for (int i = 0; i < n; i++) if (i != 5) lost[m++] = b[i];
		heard = packetsHeard;
		rxBursts(lost, m);
		runMainTask(CNF_RX_STALL_MS + 200);
		CHECK(lastTxCount == 2 && lastTx[0].payload[9] == DMR_RESPONSE_SACK(0) && lastTx[1].payload[0] == 0xF7);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_C, big, sizeof(big), DMR_TYPE_RATE_3_4, 0, false, 1ULL << 3, 1, b, DMR_DATA_MAX_BURSTS);
		rxBursts(b, n);
		runMainTask(200);
		CHECK(packetsHeard == heard + 1 && lastTx[0].payload[9] == DMR_RESPONSE_ACK(0));
	}

	// The same with the last block lost (all pad and the CRC-32, as BrandMeister's 128 octet reply): after the stall
	{
		uint8_t big[128];
		for (int i = 0; i < (int)sizeof(big); i++) big[i] = (uint8_t)(i * 5 + 1);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_C, big, sizeof(big), DMR_TYPE_RATE_3_4, 0, true, 0, 1, b, DMR_DATA_MAX_BURSTS);
		heard = packetsHeard;
		rxBursts(b, n - 1);
		runMainTask(CNF_RX_STALL_MS + 200);
		CHECK(lastTxCount == 2 && lastTx[0].payload[9] == DMR_RESPONSE_SACK(0) && lastTx[1].payload[0] == 0xFF && lastTx[1].payload[1] == 0xFE);
		n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_C, big, sizeof(big), DMR_TYPE_RATE_3_4, 0, false, 1ULL << 8, 1, b, DMR_DATA_MAX_BURSTS);
		rxBursts(b, n);
		runMainTask(200);
		CHECK(packetsHeard == heard + 1 && lastTx[0].payload[9] == DMR_RESPONSE_ACK(0));
	}

	// Every block good, the CRC-32 not: NACK
	n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_B, pdu, sizeof(pdu), DMR_TYPE_RATE_1_2, 0, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
	b[3].payload[4] ^= 0x80;
	uint16_t c9 = dmrDataCRC9(&b[3].payload[2], 10, 2) ^ DMR_CRC9_MASK_RATE_12;
	b[3].payload[0] = (2 << 1) | (c9 >> 8);
	b[3].payload[1] = c9 & 0xFF;
	rxBursts(b, n);
	runMainTask(200);
	CHECK(lastTxCount == 1 && lastTx[0].payload[9] == DMR_RESPONSE_NACK_CRC(0));

	// Too long for us (45 blocks at rate 3/4): one receive error after the stall, no answer
	n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, RADIO_B, pdu, sizeof(pdu), DMR_TYPE_RATE_3_4, 1, true, 0, 0, b, DMR_DATA_MAX_BURSTS);
	b[0].payload[8] = (b[0].payload[8] & 0x80) | 45;
	for (unsigned crc = 0; crc <= 0xFFFF; crc++)
	{
		b[0].payload[10] = crc >> 8;
		b[0].payload[11] = crc & 0xFF;
		if (dmr_crc16_ok(b[0].payload, DMR_CRC_MASK_DATA_HDR)) break;
	}
	dmrDataServiceGetStats(&st);
	uint32_t errors = st.rxCrcErrors;
	lastTxCount = 0;
	rxBursts(b, n);
	runMainTask(CNF_RX_STALL_MS + 200);
	dmrDataServiceGetStats(&st);
	CHECK(lastTxCount == 0 && st.rxCrcErrors == errors + 1);

	CHECK(st.rxSacksSent - st0.rxSacksSent == 4 && st.rxNacksSent - st0.rxNacksSent == 1 &&
	      st.rxConfirmedDuplicates - st0.rxConfirmedDuplicates == 1);
	decodeTx = true;
}

static void testConfirmedRxPeerEviction(void)
{
	const uint32_t first = 3001;
	const uint8_t pdu[20] = { 0x45 };
	dmrBurst_t b[3];
	uint32_t firstAt = 0;

	reset();
	decodeTx = false;
	int heard = packetsHeard;
	for (uint32_t src = first; src < first + 5; src++)
	{
		int n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, src, pdu, sizeof(pdu), DMR_TYPE_RATE_3_4, 0, true, 0, 0, b, 3);
		CHECK(n == 3);
		rxBursts(b, n);
		if (src == first)
		{
			firstAt = millis;
		}
		runMainTask(200);
	}
	CHECK(packetsHeard == heard + 5);

	// The first sender missed our ACK and retries after four other senders were served.
	runMainTask((int)(firstAt + DMR_IPC_RESPONSE_MS - millis));
	int n = dmrDataBuildConfirmed(DMR_SAP_IP, OUR_ID, first, pdu, sizeof(pdu), DMR_TYPE_RATE_3_4, 0, false, ~0ULL, 0, b, 3);
	CHECK(n == 3);
	int lists = txLists;
	rxBursts(b, n);
	runMainTask(200);
	CHECK(txLists == lists + 1 && lastTxCount == 1 && lastTx[0].payload[9] == DMR_RESPONSE_ACK(0));
	CHECK(packetsHeard == heard + 5);
	decodeTx = true;
}

// A built packet handed to the service whole (as the reassembly gives it), optionally as confirmed data
static void receiveBuilt(const dmrBurst_t *bursts, int count, bool confirmed, uint8_t sendSeq)
{
	static dmrDataPacket_t packet;
	dmrDataRxResult_t result = DMR_DATA_RX_NONE;

	dmrDataRxReset();
	for (int i = 0; (i < count) && (result != DMR_DATA_RX_PACKET); i++)
	{
		result = dmrDataRxBurst(&bursts[i]);
	}
	CHECK(result == DMR_DATA_RX_PACKET);
	packet = dmrDataRxPacket;
	if (confirmed)
	{
		packet.dpf = DMR_DPF_CONFIRMED;
		packet.responseRequested = true;
		packet.sendSeq = sendSeq;
	}
	millis += 60;
	now = millis;
	handlePacket(&packet);
	dmrDataRxReset();
}

static void receiveIPText(bool group, uint32_t dst, uint32_t src, const char *text, bool confirmed)
{
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int count = dmrDataBuildIPText(group, dst, src, text, DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);

	CHECK(count > 0);
	receiveBuilt(bursts, count, confirmed, 3);
}

// ETSI IP text (TS 102 361-3 5.7.1): the default format, sent and received
static void testIpText(void)
{
	dmrDataMessage_t m;
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	dmrDataUDP_t udp;

	// The default (docs/spec/dmr-data.md 8)
	CHECK(settings.smsFormat == DMR_SMS_FORMAT_DEFAULT);

	// The builder: UTF-16BE, UDP 5016 to 5016, full IPv4 header (SAP 4), unconfirmed
	int count = dmrDataBuildIPText(false, RADIO_A, OUR_ID, "Hi\xE9", DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	dmrDataRxResult_t r = DMR_DATA_RX_NONE;

	dmrDataRxReset();
	for (int i = 0; (i < count) && (r != DMR_DATA_RX_PACKET); i++)
	{
		r = dmrDataRxBurst(&bursts[i]);
	}
	CHECK((r == DMR_DATA_RX_PACKET) && (dmrDataRxPacket.sap == DMR_SAP_IP) && (dmrDataRxPacket.dpf == DMR_DPF_UNCONFIRMED));
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && (udp.srcPort == 5016) && (udp.dstPort == 5016) && (udp.length == 6));
	CHECK((udp.payload[0] == 0x00) && (udp.payload[1] == 'H') && (udp.payload[4] == 0x00) && (udp.payload[5] == 0xE9));
	dmrDataRxReset();
	CHECK(dmrDataBuildIPText(false, RADIO_A, OUR_ID, "", DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS) == 0);

	// The decoder: big endian, a byte order mark either way, characters outside Latin-1
	char text[32];
	static const uint8_t be[] = { 0x00, 'O', 0x00, 'K' };
	static const uint8_t bomLe[] = { 0xFF, 0xFE, 'l', 0x00, 'e', 0x00 };
	static const uint8_t bomBe[] = { 0xFE, 0xFF, 0x00, 'b', 0x04, 0x10 };
	CHECK(dmrDataDecodeIPText(be, sizeof(be), text, sizeof(text)) && (strcmp(text, "OK") == 0));
	CHECK(dmrDataDecodeIPText(bomLe, sizeof(bomLe), text, sizeof(text)) && (strcmp(text, "le") == 0));
	CHECK(dmrDataDecodeIPText(bomBe, sizeof(bomBe), text, sizeof(text)) && (strcmp(text, "b?") == 0));
	CHECK(!dmrDataDecodeIPText(be, 1, text, sizeof(text)));
	// Control characters are dropped, the C1 ones and DEL too: the UI's text takes 0x80-0x86 as its own glyphs and
	// icons (core/ui/font.h), so a sender's U+0082 would have drawn an arrow. Latin-1 letters stay
	static const uint8_t c1[] = { 0x00, 'a', 0x00, 0x82, 0x00, 0x85, 0x00, 0x7F, 0x00, 0x9F, 0x00, 0x0A, 0x00, 0xE9, 0x00, 0xA0 };
	CHECK(dmrDataDecodeIPText(c1, sizeof(c1), text, sizeof(text)) && (strcmp(text, "a\xE9\xA0") == 0));
	// Defined short data from our sender: the arrow glyph goes as U+2192 (so UTF-16BE) and a C1 byte as '?', and
	// the decoder shows what Latin-1 lacks as '?' (dmrDataTest testTextEncodings has the sender's side)
	count = dmrDataBuildEtsiText(false, OUR_ID, RADIO_A, "x\x82y\x9Fz\xF1", false, 0, bursts, DMR_DATA_MAX_BURSTS);
	r = DMR_DATA_RX_NONE;
	dmrDataRxReset();
	for (int i = 0; (i < count) && (r != DMR_DATA_RX_PACKET); i++)
	{
		r = dmrDataRxBurst(&bursts[i]);
	}
	CHECK((count > 0) && (r == DMR_DATA_RX_PACKET));
	CHECK(dmrDataDecodeEtsiText(&dmrDataRxPacket, text, sizeof(text)) && (strcmp(text, "x?y?z\xF1") == 0));
	dmrDataRxReset();

#if CONFIG_DMR_TMS
	// The same in a Motorola-format TMS message (UTF-16), decoded by dmrDataDecodeTMS: DEL drops, the glyphs and the
	// C1 byte read '?', the Latin-1 letters stay. The string literals are kept separate so a \xNN escape never swallows the next letter.
	// TMS-only: dmrDataBuildTMS/dmrDataDecodeTMS are compiled out of a CONFIG_DMR_TMS=0 firmware (dmrDataServiceTestNoTms).
	dmrDataTMS_t tms;
	count = dmrDataBuildTMS(false, OUR_ID, RADIO_A, "a" "\x82" "\x85" "\x7F" "\x9F" "\xE9" "z", 1, false,
						   DMR_TYPE_RATE_1_2, 0, bursts, DMR_DATA_MAX_BURSTS);
	r = DMR_DATA_RX_NONE;
	dmrDataRxReset();
	for (int i = 0; (i < count) && (r != DMR_DATA_RX_PACKET); i++)
	{
		r = dmrDataRxBurst(&bursts[i]);
	}
	CHECK((count > 0) && (r == DMR_DATA_RX_PACKET));
	CHECK(dmrDataGetUDP(&dmrDataRxPacket, &udp) && dmrDataDecodeTMS(udp.payload, udp.length, &tms) &&
		  (strcmp(tms.text, "a???" "\xE9" "z") == 0));
	dmrDataRxReset();
#endif	// CONFIG_DMR_TMS

	// Ours, individual, in the default format: confirmed data (no ACK of its own), done when the ETSI response ACKs it
	reset();
	CHECK(sms_send(RADIO_A, false, "hello ETSI", true, DMR_SMS_FORMAT_DEFAULT));
	runMainTask(300);
	CHECK((sentCount == 1) && (sent[0].kind == 'I') && (sent[0].dst == RADIO_A) && sent[0].extra &&
		  (strcmp(sent[0].text, "hello ETSI") == 0));
	CHECK(sent[0].dpf == DMR_DPF_CONFIRMED);
	CHECK(sms_send_confirmed());
	CHECK((sms_send_state() == DMR_REQ_SENDING) && (events[DMR_DATA_EV_SMS_SENT] == 0));
	const dmrBurst_t *th = txHeader();
	CHECK((th != NULL) && ((th->payload[1] >> 4) == DMR_SAP_IP));// the full header, not compressed
	uint8_t tns = (th != NULL) ? ((th->payload[9] >> 4) & 7) : 0;
	respond(RADIO_A, DMR_SAP_IP, DMR_RESPONSE_ACK((tns + 1) & 7), NULL);// another packet's
	CHECK(sms_send_state() == DMR_REQ_SENDING);
	respond(RADIO_A, DMR_SAP_IP, DMR_RESPONSE_ACK(tns), NULL);
	CHECK(sms_send_state() == DMR_REQ_OK);
	CHECK((events[DMR_DATA_EV_SMS_SENT] == 1) && (stats.ipTextSent >= 1));
	runMainTask(SMS_ACK_MS + 1000);
	CHECK(sentCount == 1);// never sent again
	// No response: the IP packet tries, then failed; the gateway's own packets wait meanwhile
	reset();
	uint32_t failed = stats.smsFailed;
	CHECK(sms_send(RADIO_A, false, "nobody home", true, DMR_SMS_FORMAT_ETSI_IP));
	runMainTask(300);
	CHECK(dmrDataServiceIpBusy());
	runMainTask((DMR_IPC_TRIES_DEFAULT + 1) * DMR_IPC_RESPONSE_MS);
	CHECK((sms_send_state() == DMR_REQ_FAILED) && (stats.smsFailed == failed + 1) && !dmrDataServiceIpBusy());
	CHECK((sentCount == DMR_IPC_TRIES_DEFAULT) && (events[DMR_DATA_EV_SMS_FAILED] == 1));

	// Confirmed IP data off: unconfirmed, done once on air ("Sent to")
	reset();
	settings.ipConfirmed = DMR_IPC_OFF;
	CHECK(sms_send(RADIO_A, false, "plain", true, DMR_SMS_FORMAT_ETSI_IP));
	runMainTask(300);
	CHECK((sentCount == 1) && (sent[0].dpf == DMR_DPF_UNCONFIRMED) && !sms_send_confirmed() &&
		  (sms_send_state() == DMR_REQ_OK));
	settings.ipConfirmed = DMR_IPC_RULES;

	// To a group: unconfirmed ("Sent to")
	reset();
	CHECK(sms_send(91, true, "group ETSI", false, DMR_SMS_FORMAT_ETSI_IP));
	runMainTask(300);
	CHECK((sentCount == 1) && (sent[0].kind == 'I') && (sent[0].dst == 91) && sent[0].group);
	CHECK((sent[0].dpf == DMR_DPF_UNCONFIRMED) && !sms_send_confirmed());

	// Received: into the inbox in its format, nothing sent back
	reset();
	uint32_t received = stats.ipTextReceived;
	receiveIPText(false, OUR_ID, RADIO_B, "from B", false);
	runMainTask(2000);
	CHECK(sms_inbox_get(0, &m) && (strcmp(m.text, "from B") == 0) && (m.format == DMR_SMS_FORMAT_ETSI_IP) &&
		  (m.src == RADIO_B) && m.unread);
	CHECK((sentCount == 0) && (stats.ipTextReceived == received + 1) && (events[DMR_DATA_EV_SMS_RECEIVED] == 1));

	// The same again within the duplicate window: kept once
	receiveIPText(false, OUR_ID, RADIO_B, "from B", false);
	runMainTask(500);
	CHECK(stats.ipTextReceived == received + 1);

	// Confirmed: the ETSI response, and kept
	reset();
	receiveIPText(false, OUR_ID, RADIO_A, "confirmed IP text", true);
	runMainTask(2000);
	CHECK((sentCount == 1) && (sent[0].kind == 'R') && (sent[0].dst == RADIO_A));
	CHECK(sms_inbox_get(0, &m) && (strcmp(m.text, "confirmed IP text") == 0));

	// To a group we listen to: kept; to one we don't: not
	reset();
	receiveIPText(true, 91, RADIO_A, "to 91 in IP", false);
	receiveIPText(true, 92, RADIO_A, "to 92 in IP", false);
	runMainTask(500);
	CHECK(sms_inbox_get(0, &m) && (strcmp(m.text, "to 91 in IP") == 0) && m.group && (sentCount == 0));

	// A stored TMS default: sent as TMS where it's built, else as ETSI IP text; an explicit TMS refused without it
	reset();
	settings.smsFormat = DMR_SMS_FORMAT_TMS;
	CHECK(sms_send(RADIO_A, false, "stored default", false, DMR_SMS_FORMAT_DEFAULT));
	runMainTask(300);
	CHECK((sentCount == 1) && (sent[0].kind == (CONFIG_DMR_TMS ? 'S' : 'I')));
	CHECK(sms_send(RADIO_A, false, "explicit", false, DMR_SMS_FORMAT_TMS) == (bool)CONFIG_DMR_TMS);
	settings.smsFormat = DMR_SMS_FORMAT_ETSI_IP;
	runMainTask(2000);
}

#if DMR_DATA_UDP_API
// One UDP datagram from another task (dmr_data_send_udp, the crash report): queued, sent once, OK when the list is out;
// refused while one is pending; failed when no channel lets it go for UDP_WAIT_MS, or when the stack gives it up
static void testUdpSend(void)
{
	uint8_t data[DMR_DATA_UDP_MAX + 1];
	for (int k = 0; k < (int)sizeof(data); k++)
	{
		data[k] = (uint8_t)(k * 7);
	}
	reset();
	CHECK(!dmr_data_send_udp(0, false, 4090, 4090, data, 10));// no destination
	CHECK(!dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, 0));
	CHECK(!dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, DMR_DATA_UDP_MAX + 1));
	CHECK(!dmr_data_send_udp(RADIO_A, false, 4090, 4090, NULL, 10));

	CHECK(dmr_data_send_udp(91, true, 4090, 4090, data, 80));
	CHECK(dmr_data_udp_state() == DMR_REQ_QUEUED);
	CHECK(!dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, 10));// one at a time
	runMainTask(SEND_MS);
	CHECK(dmr_data_udp_state() == DMR_REQ_OK && sentCount == 1);
	CHECK(sent[0].dst == 91 && sent[0].group && sent[0].dpf == DMR_DPF_UNCONFIRMED);
	// What went out is the datagram as given
	dmrDataRxReset();
	bool got = false;
	for (int i = 0; i < lastTxCount; i++)
	{
		if (dmrDataRxBurst(&lastTx[i]) == DMR_DATA_RX_PACKET)
		{
			dmrDataUDP_t udp;
			got = dmrDataGetUDP(&dmrDataRxPacket, &udp) && (udp.srcPort == 4090) && (udp.dstPort == 4090) &&
				  (udp.length == 80) && (memcmp(udp.payload, data, 80) == 0);
		}
	}
	dmrDataRxReset();
	CHECK(got);

	// A private one, after the last finished
	sentCount = 0;
	CHECK(dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, DMR_DATA_UDP_MAX));
	runMainTask(SEND_MS);
	CHECK(dmr_data_udp_state() == DMR_REQ_OK && sentCount == 1 && sent[0].dst == RADIO_A && !sent[0].group);

	// Busy channel: in the transmit queue, which waits for it to clear
	sentCount = 0;
	channelClear = false;
	CHECK(dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, 20));
	runMainTask(3000);
	CHECK(dmr_data_udp_state() == DMR_REQ_SENDING && sentCount == 0);
	channelClear = true;
	runMainTask(SEND_MS);
	CHECK(dmr_data_udp_state() == DMR_REQ_OK && sentCount == 1);

	// A channel that stays busy: the transmit queue gives it up
	sentCount = 0;
	channelClear = false;
	CHECK(dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, 20));
	runMainTask(60000);
	CHECK(dmr_data_udp_state() == DMR_REQ_FAILED && sentCount == 0);
	channelClear = true;

	// Never a channel it may go on: failed after UDP_WAIT_MS, nothing sent
	sentCount = 0;
	ch.canTransmit = false;
	CHECK(dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, 20));
	runMainTask(UDP_WAIT_MS - 1000);
	CHECK(dmr_data_udp_state() == DMR_REQ_QUEUED);
	runMainTask(2000);
	CHECK(dmr_data_udp_state() == DMR_REQ_FAILED && sentCount == 0);
	ch.canTransmit = true;

	// The stack ends the list with an error
	sentCount = 0;
	txAutoDone = false;
	CHECK(dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, 20));
	runMainTask(SEND_MS);
	CHECK(dmr_data_udp_state() == DMR_REQ_SENDING && txOpen);
	txOpen = false;
	dmrDataServiceTxDone(1);
	CHECK(dmr_data_udp_state() == DMR_REQ_FAILED);
	txAutoDone = true;
	// A failed one can be sent again
	CHECK(dmr_data_send_udp(RADIO_A, false, 4090, 4090, data, 20));
	runMainTask(SEND_MS);
	CHECK(dmr_data_udp_state() == DMR_REQ_OK);
	reset();
}
#endif

// DMR APRS as a stock radio sends it (#401, heard on air): 4 preambles, an unconfirmed SAP 3 header, 7 rate 1/2
// blocks, pad 5. User data: the compressed UDP/IP header (UDP 10110 to 10110) and an NMEA RMC sentence. Built here
// with placeholder IDs; the blocks and their CRC-32 match the ones heard (the IDs are only in the header)
static const char nmeaSentence[] = "$GPRMC,062544.000,A,3000.0000,N,8700.0000\0,W,0.00,0.00,051126,,,A\0";

// The compressed UDP/IP header (IPID 1, SPID / DPID 0: both ports follow) and the first length octets of the sentence
static int nmeaPacket(uint8_t *data, uint16_t srcPort, uint16_t dstPort, int length)
{
	static const uint8_t head[5] = { 0x00, 0x01, 0x00, 0x00, 0x00 };

	memcpy(data, head, 5);
	data[5] = srcPort >> 8;
	data[6] = srcPort & 0xFF;
	data[7] = dstPort >> 8;
	data[8] = dstPort & 0xFF;
	memcpy(&data[9], nmeaSentence, length);
	return 9 + length;
}

static void testNmeaPosition(void)
{
	static const uint8_t heardCrc[4] = { 0x05, 0x8a, 0x05, 0xd6 };
	const int full = (int)sizeof(nmeaSentence) - 1;
	uint8_t data[9 + sizeof(nmeaSentence)];
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];

	// Report 4 as heard (bytes in the comment above): the same header fields, blocks and CRC-32
	int n = nmeaPacket(data, 10110, 10110, full);
	CHECK((n == 75) && (data[5] == 0x27) && (data[6] == 0x7e));
	int count = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_UDPIP_COMPRESSION, false, OUR_ID, RADIO_A, data, n,
								   DMR_TYPE_RATE_1_2, 4, bursts, DMR_DATA_MAX_BURSTS);
	const uint8_t *h = bursts[4].payload;
	CHECK((count == 4 + 1 + 7) && (bursts[4].dataType == DMR_TYPE_DATA_HEADER));
	CHECK((h[0] == 0x02) && (h[1] == 0x35) && (h[8] == 0x87) && (h[9] == 0x00));// as heard: pad 5, FMF, 7 blocks
	CHECK(memcmp(&bursts[count - 1].payload[8], heardCrc, 4) == 0);
	positionsHeard = 0;
	rxBursts(bursts, count);
	CHECK((positionsHeard == 1) && (positionSrc == RADIO_A) && (positionLength == full) &&
		  (memcmp(positionText, nmeaSentence, positionLength) == 0));
	CHECK(positionParsed && positionFix.fix && (positionFix.lat == 300000000) && (positionFix.lon == -870000000));

	// EP: who it is for, passthrough, the ports. BVA: the ports either side of 10110
	enum { U = DMR_DPF_UNCONFIRMED, C = DMR_DPF_CONFIRMED, PT = !CONFIG_DMR_CONTROL_STATION };
	static const struct
	{
		bool group;
		uint32_t dst;
		uint16_t srcPort, dstPort;
		bool passthrough;
		bool heard;
		uint32_t src;
		uint8_t dpf;
	} ep[] = {
		{ false, OUR_ID, 10110, 10110, false, true, RADIO_A, U },	// to us
		{ true, 91, 10110, 10110, false, true, RADIO_A, U },		// to a talkgroup we listen to
		{ true, 9, 10110, 10110, false, true, RADIO_A, U },			// to the channel's talkgroup
		// Whoever it is addressed to, as FM APRS hears every station: the stock setting sends it to the APRS gateway
		{ false, 310999, 10110, 10110, false, true, RADIO_A, U },	// BrandMeister's APRS gateway (<MCC>999)
		{ true, 92, 10110, 10110, false, true, RADIO_A, U },		// a talkgroup we don't listen to
		{ false, RADIO_B, 10110, 10110, false, true, RADIO_A, U },	// another radio
		{ false, RADIO_B, 10110, 10110, false, true, RADIO_A, C },	// confirmed, not ours: no ACK
		{ false, OUR_ID, 10110, 10110, false, true, RADIO_A, C },	// confirmed to us: ACKed (below)
		{ false, 310999, 10110, 10110, false, false, OUR_ID, U },	// our own, repeated back
		{ false, OUR_ID, 10110, 10110, true, PT, RADIO_A, U },		// passthrough: the PC's
		{ false, 310999, 10110, 10110, true, PT, RADIO_A, U },
		{ false, OUR_ID, 10110, 5016, false, false, RADIO_A, U },	// another service's port
		{ false, OUR_ID, 10110, 10109, false, false, RADIO_A, U },
		{ false, OUR_ID, 10110, 10111, false, false, RADIO_A, U },
		{ false, OUR_ID, 10109, 10110, false, false, RADIO_A, U },
		{ false, OUR_ID, 10111, 10110, false, false, RADIO_A, U },
		{ false, 310999, 10110, 4001, false, false, RADIO_A, U },	// LRRP to the gateway: not ours to answer
	};
	reset();
	for (unsigned i = 0; i < sizeof(ep) / sizeof(ep[0]); i++)
	{
		bool forUs = !ep[i].group ? (ep[i].dst == OUR_ID) : ((ep[i].dst == 91) || (ep[i].dst == 9));
		dmrDataStats_t st0, st1;

		n = nmeaPacket(data, ep[i].srcPort, ep[i].dstPort, full);
		count = (ep[i].dpf == DMR_DPF_CONFIRMED) ?
				dmrDataBuildConfirmed(DMR_SAP_UDPIP_COMPRESSION, ep[i].dst, ep[i].src, data, n, DMR_TYPE_RATE_1_2, 3, true,
									  0, 1, bursts, DMR_DATA_MAX_BURSTS) :
				dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_UDPIP_COMPRESSION, ep[i].group, ep[i].dst, ep[i].src,
								   data, n, DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);
		CHECK(count > 0);
		dmrDataServiceSetPassthrough(ep[i].passthrough);
		dmrDataServiceGetStats(&st0);
		int inbox = dmrDataServiceMessageCount(), heardBefore = packetsHeard, sentBefore = sentCount;
		positionsHeard = 0;
		rxBursts(bursts, count);
		runMainTask(3000);// a reply, if one were queued, goes out here
		dmrDataServiceGetStats(&st1);
		dmrDataServiceSetPassthrough(false);
		if (positionsHeard != (ep[i].heard ? 1 : 0))
		{
			printf("FAIL %s:%d: packet class %u: heard %d\n", __FILE__, __LINE__, i, positionsHeard);
			failures++;
		}
		// The IP gateway hook gets every packet, as before; a packet not for us gets nothing else: not counted for us,
		// no reply or ACK, no message, no LRRP request
		CHECK(packetsHeard == heardBefore + 1);
		CHECK(!forUs || (ep[i].dpf != C) || (sentCount > sentBefore));// ours confirmed: still ACKed
		if (!forUs && ((st1.rxForUs != st0.rxForUs) || (sentCount != sentBefore) || (st1.txLists != st0.txLists) ||
				(dmrDataServiceMessageCount() != inbox) || (st1.lrrpRequests != st0.lrrpRequests)))
		{
			printf("FAIL %s:%d: packet class %u not for us got a reaction\n", __FILE__, __LINE__, i);
			failures++;
		}
	}

	// EP: the compressed header's destination network (DAID, TS 102 361-3 7.2.4.2). The stock radio sends 0 (its
	// octet 3 is 00: SAID 0, DAID 0); 2 is a group's; 1 (USB network) is a host behind the radio, not a position for us
	static const struct
	{
		uint8_t daid;
		bool group;
		uint32_t dst;
		bool heard;
	} daids[] = {
		{ 0, false, OUR_ID, true }, { 0, false, 310999, true }, { 2, true, 91, true }, { 2, true, 92, true },
		{ 1, false, OUR_ID, false }, { 1, false, 310999, false }, { 1, true, 91, false },
	};
	for (unsigned i = 0; i < sizeof(daids) / sizeof(daids[0]); i++)
	{
		n = nmeaPacket(data, 10110, 10110, full);
		data[2] = daids[i].daid;
		count = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_UDPIP_COMPRESSION, daids[i].group, daids[i].dst,
								   RADIO_A, data, n, DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);
		positionsHeard = 0;
		rxBursts(bursts, count);
		if (positionsHeard != (daids[i].heard ? 1 : 0))
		{
			printf("FAIL %s:%d: DAID class %u: heard %d\n", __FILE__, __LINE__, i, positionsHeard);
			failures++;
		}
	}

	// BVA: the UDP payload length. Every one is handed on; the hook's parse decides (the RMC's last field, the mode,
	// may be cut: 1 short still gives the position)
	static const struct
	{
		int length;
		bool parsed;
	} bva[] = { { 0, false }, { 1, false }, { 64, true }, { 65, true }, { 66, true } };
	for (unsigned i = 0; i < sizeof(bva) / sizeof(bva[0]); i++)
	{
		n = nmeaPacket(data, 10110, 10110, bva[i].length);
		count = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_UDPIP_COMPRESSION, false, OUR_ID, RADIO_A, data, n,
								   DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);
		positionsHeard = 0;
		rxBursts(bursts, count);
		if ((positionsHeard != 1) || (positionLength != bva[i].length) || (positionParsed != bva[i].parsed) ||
				(bva[i].parsed && (positionFix.lat != 300000000)))
		{
			printf("FAIL %s:%d: payload %d: heard %d length %d parsed %d\n", __FILE__, __LINE__, bva[i].length,
				   positionsHeard, positionLength, positionParsed);
			failures++;
		}
	}
}

// A packet heard but not for us (what the position hook lets through) gets nothing else (#401): no selective ACK for a
// damaged block or missing blocks, no NACK for a CRC-32 failure, no ACK when whole; no LRRP answer, no ARS, no zone
static void testNotForUsIsolation(void)
{
	static const uint32_t dsts[] = { RADIO_B, 310999 };
	uint8_t data[9 + sizeof(nmeaSentence)];
	dmrBurst_t b[DMR_DATA_MAX_BURSTS];
	dmrDataStats_t st0, st;
	int n = nmeaPacket(data, 10110, 10110, (int)sizeof(nmeaSentence) - 1);
	int c;

	(void)n;			// only the confirmed cases use it
	reset();
	decodeTx = false;
	for (unsigned d = 0; d < sizeof(dsts) / sizeof(dsts[0]); d++)
	{
		dmrDataServiceGetStats(&st0);
		int sent = sentCount;
		positionsHeard = 0;
#if CONFIG_DMR_CONFIRMED
		// A damaged block
		c = dmrDataBuildConfirmed(DMR_SAP_UDPIP_COMPRESSION, dsts[d], RADIO_A, data, n, DMR_TYPE_RATE_1_2, 6, true, 0,
									  1, b, DMR_DATA_MAX_BURSTS);
		b[4].payload[7] ^= 0x04;
		rxBursts(b, c);
		runMainTask(200);
		// The last two blocks lost: the stall
		c = dmrDataBuildConfirmed(DMR_SAP_UDPIP_COMPRESSION, dsts[d], RADIO_A, data, n, DMR_TYPE_RATE_1_2, 7, true, 0, 0, b,
								  DMR_DATA_MAX_BURSTS);
		rxBursts(b, c - 2);
		runMainTask(CNF_RX_STALL_MS + 200);
		// Every block good, the CRC-32 not
		c = dmrDataBuildConfirmed(DMR_SAP_UDPIP_COMPRESSION, dsts[d], RADIO_A, data, n, DMR_TYPE_RATE_1_2, 0, true, 0, 0, b,
								  DMR_DATA_MAX_BURSTS);
		b[3].payload[4] ^= 0x80;
		uint16_t c9 = dmrDataCRC9(&b[3].payload[2], 10, 2) ^ DMR_CRC9_MASK_RATE_12;
		b[3].payload[0] = (2 << 1) | (c9 >> 8);
		b[3].payload[1] = c9 & 0xFF;
		rxBursts(b, c);
		runMainTask(200);
		dmrDataServiceGetStats(&st);
		CHECK((positionsHeard == 0) && (st.rxCrcErrors > st0.rxCrcErrors));// none of the three passed on
		// Whole: the position, still no ACK
		c = dmrDataBuildConfirmed(DMR_SAP_UDPIP_COMPRESSION, dsts[d], RADIO_A, data, n, DMR_TYPE_RATE_1_2, 1, true, 0, 1, b,
								  DMR_DATA_MAX_BURSTS);
		rxBursts(b, c);
		runMainTask(3000);
		CHECK(positionsHeard == 1);
#endif
		dmrDataServiceGetStats(&st);
		CHECK((sentCount == sent) && (st.txLists == st0.txLists) && (st.rxSacksSent == st0.rxSacksSent) &&
			  (st.rxNacksSent == st0.rxNacksSent) && (st.rxForUs == st0.rxForUs) && (replyReadIdx == replyWriteIdx));

		// A real LRRP request (immediate, as testLrrp's) to that ID: not ours to answer
		static const uint8_t lrrp[] = { 0x05, 0x09, 0x22, 0x04, 0x0a, 0x0b, 0x0c, 0x0d, 0x51, 0x62, 0x57 };
		lrrpPendingRequest_t probe;
		CHECK(lrrpDecodeRequest(lrrp, sizeof(lrrp), &probe.request));
		c = dmrDataBuildUDP(false, dsts[d], LRRP_SERVER, DMR_UDP_PORT_LRRP, DMR_UDP_PORT_LRRP, lrrp, sizeof(lrrp),
							DMR_TYPE_RATE_1_2, 1, b, DMR_DATA_MAX_BURSTS);
		rxBursts(b, c);
		runMainTask(3000);
		dmrDataServiceGetStats(&st);
		CHECK((st.lrrpRequests == st0.lrrpRequests) && (sentCount == sent) && (lrrpWriteIdx == lrrpReadIdx));

		// ARS from our server to that ID: neither its ACK nor its query is ours
		static const uint8_t arsAck[] = { 0x00, 0x01, 0x3F }, arsQuery[] = { 0x00, 0x01, 0x34 };
		uint32_t server = ars.server;
		ars.server = ARS_SERVER;
		c = dmrDataBuildUDP(false, dsts[d], ARS_SERVER, DMR_UDP_PORT_ARS, DMR_UDP_PORT_ARS, arsAck, sizeof(arsAck),
							DMR_TYPE_RATE_1_2, 1, b, DMR_DATA_MAX_BURSTS);
		rxBursts(b, c);
		c = dmrDataBuildUDP(false, dsts[d], ARS_SERVER, DMR_UDP_PORT_ARS, DMR_UDP_PORT_ARS, arsQuery, sizeof(arsQuery),
							DMR_TYPE_RATE_1_2, 1, b, DMR_DATA_MAX_BURSTS);
		rxBursts(b, c);
		dmrDataServiceGetStats(&st);
		CHECK(!arsAckReceived && !arsNakReceived && !arsQueryReceived && (st.arsAcks == st0.arsAcks));
		// ... the same query to us is (the check above can fail)
		c = dmrDataBuildUDP(false, OUR_ID, ARS_SERVER, DMR_UDP_PORT_ARS, DMR_UDP_PORT_ARS, arsQuery, sizeof(arsQuery),
							DMR_TYPE_RATE_1_2, 1, b, DMR_DATA_MAX_BURSTS);
		rxBursts(b, c);
		CHECK(arsQueryReceived);
		arsQueryReceived = false;
		ars.server = server;
#if CONFIG_ZONE_SHARE
		static const uint8_t zs[] = { 1, 2, 7, 1, 0 };
		int calls = zsRxCalls;
		c = dmrDataBuildUDP(false, dsts[d], RADIO_A, ZS_PORT, ZS_PORT, zs, sizeof(zs), DMR_TYPE_RATE_1_2, 1, b,
							DMR_DATA_MAX_BURSTS);
		rxBursts(b, c);
		CHECK(zsRxCalls == calls);
#endif
		runMainTask(3000);
		dmrDataServiceGetStats(&st);
		CHECK((sentCount == sent) && (st.txLists == st0.txLists) && (st.rxForUs == st0.rxForUs + 1));// the query
	}
	decodeTx = true;
	reset();
}

// Control station passthrough (docs/spec/usb-network.md 5): IP based packets to us are the PC's; the link layer stays
static void testPassthrough(void)
{
	dmrDataMessage_t m;

	// A running trigger and a queued request are dropped when the PC takes over
	reset();
	settings.hasGps = true;
	haveLocation = true;
	receiveLrrp("090922041122334434313c");
	runMainTask(8000);
	CHECK(dmrDataServiceLrrpTriggerCount() == 1);
	dmrDataServiceSetPassthrough(true);
	CHECK(dmrDataServicePassthrough() == (bool)CONFIG_DMR_CONTROL_STATION);
	CHECK(dmrDataServiceLrrpTriggerCount() == 0);

	// LRRP requests: not answered
	sentCount = 0;
	uint32_t yielded = stats.ptYielded;
	receiveLrrp("050922040a0b0c0d516257");
	runMainTask(70000);
	CHECK(countLrrp(0x07) == 0);
	CHECK(countLrrp(0x0D) == 0);
	CHECK(stats.ptYielded == yielded + 1);

	// IP text to us: not kept, nothing sent; confirmed: the ETSI response still goes (the PC can't send it)
	int count = sms_inbox_count();
	uint32_t received = stats.smsReceived;
	reset();
	receiveIPText(false, OUR_ID, RADIO_A, "for the PC", false);
	receiveIPText(false, OUR_ID, RADIO_B, "for the PC, confirmed", true);
	runMainTask(3000);
	CHECK((stats.smsReceived == received) && (sms_inbox_count() == count));
	CHECK((sentCount == 1) && (sent[0].kind == 'R') && (sent[0].dst == RADIO_B));

	// ETSI defined short data text has no IP header: still the radio's (kept, response sent)
	reset();
	{
		dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
		int n = dmrDataBuildEtsiText(false, OUR_ID, RADIO_A, "short data", true, 1, bursts, DMR_DATA_MAX_BURSTS);

		receiveBuilt(bursts, n, false, 0);
	}
	runMainTask(2000);
	CHECK(sms_inbox_get(0, &m) && (strcmp(m.text, "short data") == 0) && (m.format == DMR_SMS_FORMAT_ETSI));
	CHECK((sentCount == 1) && (sent[0].kind == 'R'));

	// CSBK signaling stays: a call alert is acknowledged
	reset();
	receiveCSBK(DMR_CSBKO_CALL_ALERT, DMR_FID_ETSI, 0, OUR_ID, RADIO_A);
	runMainTask(500);
	CHECK((sentCount == 1) && (sent[0].kind == 'C') && (sent[0].seq == DMR_CSBKO_CALL_ALERT_ACK));

	// Our own ARS registration: suppressed, shown as off
	reset();
	settings.arsServer = ARS_SERVER;
	runMainTask(30000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 0);
	CHECK(dmrDataServiceArsState() == DMR_ARS_STATE_OFF);
	CHECK(!dmrDataServicePowerOff());

#if CONFIG_DMR_TMS
	// TMS to us: neither kept nor ACKed
	reset();
	{
		dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
		int n = dmrDataBuildTMS(false, OUR_ID, RADIO_A, "TMS for the PC", 12, true, DMR_TYPE_RATE_1_2, 1, bursts,
								DMR_DATA_MAX_BURSTS);

		rxBursts(bursts, n);
	}
	runMainTask(3000);
	CHECK((sentCount == 0) && (stats.smsReceived == received + 1));

	// Our own message's ACK is still noted (it sends nothing)
	reset();
	CHECK(sms_send(RADIO_A, false, "ours", true, DMR_SMS_FORMAT_TMS));
	runMainTask(300);
	CHECK((sentCount == 1) && (sent[0].kind == 'S'));
	{
		dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
		int n = dmrDataBuildTMSAck(OUR_ID, RADIO_A, sent[0].seq, 1, bursts, DMR_DATA_MAX_BURSTS);

		rxBursts(bursts, n);
	}
	runMainTask(300);
	CHECK(sms_send_state() == DMR_REQ_OK);
#endif

	// Off again: the radio's services are back (the registration after the settle time)
	dmrDataServiceSetPassthrough(false);
	sentCount = 0;
	runMainTask(10000);
	CHECK(countSent('A', DMR_ARS_DEVICE_REGISTRATION) == 1);
	reset();
	receiveIPText(false, OUR_ID, RADIO_A, "back to the radio", false);
	runMainTask(500);
	CHECK(sms_inbox_get(0, &m) && (strcmp(m.text, "back to the radio") == 0));
	settings.arsServer = 0;
	settings.hasGps = false;
	haveLocation = false;
	runMainTask(10000);
}

// Unconfirmed IP packets to one destination in one transmission (docs/spec/dmr-data.md 12.6)
static uint8_t chainL4[8][8 + 60];
static dmrDataChainPacket_t chainPk[8];

static void chainMake(int n, int payload, uint8_t delivery)
{
	for (int k = 0; k < n; k++)
	{
		uint8_t *u = chainL4[k];

		u[0] = 50000 >> 8; u[1] = 50000 & 0xFF; u[2] = 0x13; u[3] = 0x88;		// 50000 -> 5000
		u[4] = 0; u[5] = (uint8_t)(8 + payload); u[6] = 0; u[7] = 0;
		for (int i = 0; i < payload; i++) u[8 + i] = (uint8_t)(k * 16 + i);
		chainPk[k] = (dmrDataChainPacket_t){ .protocol = DMR_IP_PROTO_UDP, .delivery = delivery, .l4 = u, .length = 8 + payload };
	}
}

// The last list read back burst by burst as a receiver would: the packets in it (first payload octet of each, the
// destination), and the preamble CSBKs' blocks to follow, which must reach the end of the list
static int chainRead(uint8_t *first, bool *group, uint32_t *dst, bool *cbfOk)
{
	int packets = 0;

	*cbfOk = true;
	dmrDataRxReset();
	for (int i = 0; i < lastTxCount; i++)
	{
		if (lastTx[i].dataType == DMR_TYPE_CSBK)
		{
			*cbfOk = *cbfOk && ((lastTx[i].payload[0] & 0x3F) == DMR_CSBKO_PREAMBLE) && (lastTx[i].payload[3] == lastTxCount - 1 - i);
		}
		if (dmrDataRxBurst(&lastTx[i]) == DMR_DATA_RX_PACKET)
		{
			dmrDataUDP_t u;

			if (dmrDataGetUDP(&dmrDataRxPacket, &u) && (u.length > 0))
			{
				first[packets] = u.payload[0];
			}
			*group = dmrDataRxPacket.group;
			*dst = dmrDataRxPacket.dst;
			packets++;
		}
	}
	dmrDataRxReset();
	return packets;
}

#if CONFIG_DMR_PRIVACY
// A 16-bit XOR keystream over the user data, as a static key scheme gives (core/dmr/dmrPrivacy.c has the real ones)
static bool serviceCrypt(const void *ctx, uint8_t alg, uint32_t mi, uint8_t *data, int length)
{
	uint16_t k = *(const uint16_t *)ctx;

	if (alg != DMR_DATA_ALG_BASIC)
	{
		return false;
	}
	for (int i = 0; i < length; i++)
	{
		data[i] ^= (i & 1) ? (k & 0xFF) : (k >> 8);
	}
	return true;
}
#endif

static uint32_t expChains, expChained;
static int chainSend(bool group, uint32_t dst, const dmrDataChainPacket_t *p, int n)
{
	int taken = dmrDataServiceSendIPChain(group, dst, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, p, n);

	expChains += (taken > 1) ? 1u : 0u;
	expChained += (taken > 1) ? (uint32_t)(taken - 1) : 0u;
	return taken;
}

static void testChain(void)
{
	uint8_t first[16];
	bool group, cbfOk;
	uint32_t dst;

	reset();
	decodeTx = false;
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, DMR_IPC_PORT | 161, RADIO_B);
	dmrDataStats_t st0, st;
	dmrDataServiceGetStats(&st0);

	// Three to a radio: one list, preambles once, each packet's header and blocks, decoded back as three
	chainMake(3, 20, DMR_IPS_SETTINGS);
	int lists = txLists;
	CHECK(chainSend(false, RADIO_A, chainPk, 3) == 3);
	CHECK(dmrDataServiceIpBusy());
	runMainTask(SEND_MS);
	CHECK(txLists == lists + 1 && !dmrDataServiceIpBusy() && dmrDataServiceIpResult() == DMR_REQ_OK);
	CHECK(lastTx[0].dataType == DMR_TYPE_CSBK && lastTx[DMR_DATA_TX_PREAMBLES - 1].dataType == DMR_TYPE_CSBK &&
	      lastTx[DMR_DATA_TX_PREAMBLES].dataType == DMR_TYPE_DATA_HEADER);
	CHECK(lastTx[lastTxCount - 1].dataType == DMR_TYPE_RATE_1_2);		// unconfirmed: no terminator
	CHECK(chainRead(first, &group, &dst, &cbfOk) == 3 && cbfOk && !group && dst == RADIO_A);
	CHECK(first[0] == 0 && first[1] == 16 && first[2] == 32);

	// The same to a talkgroup
	chainMake(2, 40, DMR_IPS_UNCONFIRMED);
	CHECK(chainSend(true, 9, chainPk, 2) == 2);
	runMainTask(SEND_MS);
	CHECK(chainRead(first, &group, &dst, &cbfOk) == 2 && cbfOk && group && dst == 9 && first[1] == 16);

	// More than the list holds: as many as fit (each 60-octet datagram: header + 6 blocks, SAP 3), the rest later
	chainMake(8, 60, DMR_IPS_SETTINGS);
	int taken = chainSend(false, RADIO_A, chainPk, 8);
	runMainTask(SEND_MS);
	CHECK(taken >= 2 && taken < 8 && lastTxCount <= DMR_DATA_MAX_BURSTS);
	CHECK(lastTxCount + (lastTxCount - 2) / taken > DMR_DATA_MAX_BURSTS);	// one more wouldn't have fit
	CHECK(chainRead(first, &group, &dst, &cbfOk) == taken && cbfOk);
	CHECK(chainSend(false, RADIO_A, &chainPk[taken], 8 - taken) >= 1);
	runMainTask(SEND_MS);

	// Confirmed packets go alone: the first (port 161 by the rules), or one after it (the chain stops there)
	chainMake(3, 20, DMR_IPS_SETTINGS);
	chainL4[0][3] = 161;
	chainL4[0][2] = 0;
	CHECK(chainSend(false, RADIO_A, chainPk, 3) == 1);
	runMainTask(SEND_MS);
	runMainTask(DMR_IPC_TRIES_DEFAULT * DMR_IPC_RESPONSE_MS + 500);	// no ACK: tried and failed
	CHECK(!dmrDataServiceIpBusy());
	chainMake(3, 20, DMR_IPS_SETTINGS);
	chainPk[1].delivery = DMR_IPS_CONFIRMED;
	CHECK(chainSend(false, RADIO_A, chainPk, 3) == 1);
	runMainTask(SEND_MS);
	chainPk[0].delivery = DMR_IPS_UNCONFIRMED;
	CHECK(chainSend(true, 9, chainPk, 3) == 3);		// a group never goes confirmed
	runMainTask(SEND_MS);

	// Chaining off (the bench's comparison): one at a time
	dmrDataServiceSetTxSpacing(DMR_DATA_TX_GUARD_MS, false);
	CHECK(!dmrDataServiceTxChain() && dmrDataServiceTxGuardMs() == DMR_DATA_TX_GUARD_MS);
	chainMake(3, 20, DMR_IPS_SETTINGS);
	CHECK(chainSend(false, RADIO_A, chainPk, 3) == 1);
	runMainTask(SEND_MS);
	dmrDataServiceSetTxSpacing(DMR_DATA_TX_GUARD_MS, true);

	// The gateway's off-net route: a chain with an IP destination of its own and a TTL. Each packet in it has the full
	// header with them, and the list is counted with that longer header: of eight 60-octet datagrams fewer fit than
	// with the compressed one, and one more wouldn't have fit
	chainMake(8, 60, DMR_IPS_UNCONFIRMED);
	int ours = chainSend(false, RADIO_A, chainPk, 8);
	runMainTask(SEND_MS);
	chainMake(8, 60, DMR_IPS_UNCONFIRMED);
	int offNet = dmrDataServiceSendIPChain(false, RADIO_A, DMR_DATA_IP_OURS, 0xC0A80A05u, 30, chainPk, 8);
	expChains += (offNet > 1) ? 1u : 0u;
	expChained += (offNet > 1) ? (uint32_t)(offNet - 1) : 0u;
	runMainTask(SEND_MS);
	CHECK(offNet >= 2 && offNet < ours && lastTxCount <= DMR_DATA_MAX_BURSTS);
	CHECK(lastTxCount + (lastTxCount - 2) / offNet > DMR_DATA_MAX_BURSTS);
	int heard = 0, full = 0;
	dmrDataRxReset();
	for (int i = 0; i < lastTxCount; i++)
	{
		dmrDataUDP_t u;

		if ((dmrDataRxBurst(&lastTx[i]) == DMR_DATA_RX_PACKET) && dmrDataGetUDP(&dmrDataRxPacket, &u))
		{
			heard++;
			full += (dmrDataRxPacket.sap == DMR_SAP_IP) && (u.dstIp == 0xC0A80A05u) && (u.ttl == 30) &&
					(u.srcIp == dmrDataIdAddress(false, OUR_ID));
		}
	}
	CHECK(heard == offNet && full == offNet);

	dmrDataServiceGetStats(&st);
	CHECK(st.ipChains - st0.ipChains == expChains && st.ipChained - st0.ipChained == expChained);

	// What the compressed headers saved counts each packet of a chain by its own header: the first's ports go in
	// extended headers (19 octets saved), the second's are TMS, sent as IDs (23). The packets after the first are
	// encoded where the first was, so its count is taken before
	ipSettings(DMR_UDPC_ALL, DMR_IPC_RULES, 0, 0, 0);
	chainMake(2, 20, DMR_IPS_UNCONFIRMED);
	chainL4[1][0] = chainL4[1][2] = DMR_UDP_PORT_TMS >> 8;
	chainL4[1][1] = chainL4[1][3] = DMR_UDP_PORT_TMS & 0xFF;
	dmrDataResetIpTxStats();
	CHECK(chainSend(false, RADIO_A, chainPk, 2) == 2);
	runMainTask(SEND_MS);
	int compressed = 0, saved = 0;
	dmrDataRxReset();
	for (int i = 0; i < lastTxCount; i++)
	{
		dmrDataUDP_t u;

		if ((dmrDataRxBurst(&lastTx[i]) == DMR_DATA_RX_PACKET) && (dmrDataRxPacket.sap == DMR_SAP_UDPIP_COMPRESSION) &&
			dmrDataGetUDP(&dmrDataRxPacket, &u))
		{
			compressed++;
			saved += 28 + u.length - dmrDataRxPacket.length;
		}
	}
	dmrDataIpTxStats_t ipSt;
	dmrDataGetIpTxStats(&ipSt);
	CHECK(compressed == 2 && saved == 19 + 23 && ipSt.sap3 == 2 && ipSt.octetsSaved == (uint32_t)saved);
#if CONFIG_DMR_PRIVACY
	// Encrypted, each packet is counted before it is encrypted where it was built. Both have extended port headers here,
	// whose zero port IDs the key changes: counted after, they would seem to save more
	static const uint16_t key = 0x2503;
	const dmrDataPrivacy_t encrypt = { DMR_DATA_PRIVACY_ENCRYPT, DMR_DATA_ALG_BASIC, serviceCrypt, &key };
	dmrDataStats_t pst0, pst;
	dmrDataServiceGetStats(&pst0);
	ch.privacy = encrypt;
	chainMake(2, 20, DMR_IPS_UNCONFIRMED);
	dmrDataResetIpTxStats();
	CHECK(chainSend(false, RADIO_A, chainPk, 2) == 2);
	runMainTask(SEND_MS);
	dmrDataServiceGetStats(&pst);
	dmrDataGetIpTxStats(&ipSt);
	CHECK(pst.txPrivacy - pst0.txPrivacy >= 1 && ipSt.sap3 == 2 && ipSt.octetsSaved == 19 + 19);
	ch.privacy = (dmrDataPrivacy_t){ DMR_DATA_PRIVACY_CLEAR, 0, NULL, NULL };
	dmrDataSetPrivacy(NULL);// the service sets the channel's at its next run; the tests after it decode before that
#endif

	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	decodeTx = true;
}

#if CONFIG_ZONE_SHARE
// A chained transmission heard: a header right after the last block of the packet before it starts the next packet
static void testChainRx(void)
{
	dmrBurst_t b[DMR_DATA_MAX_BURSTS];
	uint8_t msg[3][30];

	for (int g = 0; g < 2; g++)
	{
		bool group = (g == 1);
		uint32_t dst = group ? 91 : OUR_ID;
		int at = 2;

		for (int k = 0; k < 3; k++)
		{
			memset(msg[k], (int)(k + 1), sizeof(msg[k]));
			int n = dmrDataBuildUDP(group, dst, RADIO_A, ZS_PORT, ZS_PORT, msg[k], sizeof(msg[k]), DMR_TYPE_RATE_1_2, 0,
									&b[at], DMR_DATA_MAX_BURSTS - at);

			CHECK(n > 0);
			at += n;
		}
		dmrDataBuildPreambles(group, dst, RADIO_A, 2, at - 2, b);
		for (int i = 0; i < at; i++)
		{
			b[i].flags = 0;
		}
		reset();
		zsRxCalls = 0;
		rxBursts(b, at);
		CHECK(zsRxCalls == 3 && zsRxGroup == group && zsRxFirst == 3 && zsRxSrc == RADIO_A);
	}
}
#endif

// The post-TX guard (#154): a list of ours starts no sooner than DMR_DATA_TX_GUARD_MS after our last one ended, so a
// receiver that has just heard a packet is ready for the next; replies are not held (the sender waits for them)
static void testTxGuard(void)
{
	reset();
	decodeTx = false;
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	udpDatagram(50000, 161, 20);
	uint32_t guarded = stats.txGuarded;
	int lists = txLists;

	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, 8 + 20));
	runMainTask(20);
	CHECK(txLists == lists + 1 && !dmrDataServiceIpBusy());
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, 8 + 20));
	runMainTask(DMR_DATA_TX_GUARD_MS - 30);
	CHECK(txLists == lists + 1 && dmrDataServiceIpBusy());
	CHECK(stats.txGuarded == guarded + 1);		// counted once per list held, not once per tick
	runMainTask(50);
	CHECK(txLists == lists + 2 && !dmrDataServiceIpBusy());
	decodeTx = true;

	// Right after it, a confirmed packet to us: the response goes at once
	sentCount = 0;
	receiveIPText(false, OUR_ID, RADIO_B, "reply now", true);
	runMainTask(30);
	CHECK(sentCount == 1 && sent[0].kind == 'R' && sent[0].dst == RADIO_B);
	CHECK(stats.txGuarded == guarded + 1);

	// After the guard time: no wait
	runMainTask(DMR_DATA_TX_GUARD_MS + 10);
	lists = txLists;
	CHECK(dmrDataServiceSendIP(false, RADIO_A, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, DMR_IP_PROTO_UDP, ipL4, 8 + 20));
	runMainTask(20);
	CHECK(txLists == lists + 1 && stats.txGuarded == guarded + 1);
}

#if CONFIG_ZONE_SHARE
// UDP to the zone share port goes to zone sharing's hook: ours and a talkgroup we listen to; not in passthrough
static void testZoneShareHook(void)
{
	static const uint8_t msg[] = { 1, 2, 7, 1, 0 };
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int n = dmrDataBuildUDP(false, OUR_ID, RADIO_A, ZS_PORT, ZS_PORT, msg, sizeof(msg), DMR_TYPE_RATE_1_2, 1, bursts,
							DMR_DATA_MAX_BURSTS);

	reset();
	zsRxCalls = 0;
	receiveBuilt(bursts, n, false, 0);
	CHECK(zsRxCalls == 1 && zsRxSrc == RADIO_A && !zsRxGroup && zsRxLength == (int)sizeof(msg) && zsRxFirst == 1);

	n = dmrDataBuildUDP(true, 91, RADIO_B, ZS_PORT, ZS_PORT, msg, sizeof(msg), DMR_TYPE_RATE_1_2, 1, bursts,
						DMR_DATA_MAX_BURSTS);
	receiveBuilt(bursts, n, false, 0);
	CHECK(zsRxCalls == 2 && zsRxSrc == RADIO_B && zsRxGroup);

	// Another port: not zone sharing's
	n = dmrDataBuildUDP(false, OUR_ID, RADIO_A, ZS_PORT, ZS_PORT + 1, msg, sizeof(msg), DMR_TYPE_RATE_1_2, 1, bursts,
						DMR_DATA_MAX_BURSTS);
	receiveBuilt(bursts, n, false, 0);
	CHECK(zsRxCalls == 2);

#if CONFIG_DMR_CONTROL_STATION
	dmrDataServiceSetPassthrough(true);
	n = dmrDataBuildUDP(false, OUR_ID, RADIO_A, ZS_PORT, ZS_PORT, msg, sizeof(msg), DMR_TYPE_RATE_1_2, 1, bursts,
						DMR_DATA_MAX_BURSTS);
	receiveBuilt(bursts, n, false, 0);
	CHECK(zsRxCalls == 2);			// the PC's
	dmrDataServiceSetPassthrough(false);
	runMainTask(10000);
#endif
}
#endif

#if !CONFIG_DMR_TMS
// Motorola TMS left out (CONFIG_DMR_TMS=0): a TMS heard is neither decoded, kept nor ACKed; confirmed data still gets
// its ETSI response (docs/spec/dmr-data.md 5.1)
static void testTmsOff(void)
{
	static const uint8_t tms[] = { 0x00, 0x08, 0xE0, 0x00, 0x85, 0x04, 'h', 0x00, 'i', 0x00 };
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int n = dmrDataBuildUDP(false, OUR_ID, RADIO_A, DMR_UDP_PORT_TMS, DMR_UDP_PORT_TMS, tms, sizeof(tms), DMR_TYPE_RATE_1_2,
							1, bursts, DMR_DATA_MAX_BURSTS);
	uint32_t received = stats.smsReceived;

	reset();
	rxBursts(bursts, n);
	runMainTask(3000);
	CHECK((sentCount == 0) && (stats.smsReceived == received) && (stats.tmsAcksSent == 0));
	receiveBuilt(bursts, n, true, 6);
	runMainTask(3000);
	CHECK((sentCount == 1) && (sent[0].kind == 'R') && (stats.smsReceived == received));
	CHECK(!sms_send(RADIO_A, false, "no TMS here", true, DMR_SMS_FORMAT_TMS));
}
#endif

// A modem whose rate 3/4 blocks receivers can't decode: confirmed IP at rate 1/2 from the start; others at rate 3/4
static void testNoRate34(void)
{
	dmrDataEnv_t e = fakeEnv;
	e.noRate34 = true;
	dmrDataServiceInit(&e);
	CHECK(dmrDataServiceIpConfirmedRate() == DMR_TYPE_RATE_1_2);
	dmrDataServiceInit(&fakeEnv);
	CHECK(dmrDataServiceIpConfirmedRate() == DMR_TYPE_RATE_3_4);
}

static int udtSends;

static bool fakeSmsUdt(uint32_t dst, bool group, const char *text, uint32_t nowMs, void *ctx)
{
	(void)dst; (void)group; (void)text; (void)nowMs; (void)ctx;
	udtSends++;
	return false;		// refused: the message ends there
}

// On a trunked channel a text of up to 23 characters goes as short data (docs/spec/dmr-trunking.md 7.6), whatever its
// bytes: a CJK character is three. A longer one goes as IP text
static void testUdtLength(void)
{
	static const char *const chr[] = { "a", "\xE9", "\xE4\xBD\xA0" };	// Latin-1; UTF-8 in a CJK build only
	dmrDataEnv_t e = fakeEnv;
	e.txSmsUdt = fakeSmsUdt;
	reset();
	dmrDataServiceInit(&e);
	ch.trunked = true;
	runMainTask(100);
	for (unsigned c = 0; c < (CONFIG_LANG_ZH ? 3u : 2u); c++)
	{
		for (int len = 22; len <= 24; len++)
		{
			char text[24 * 3 + 1] = "";
			for (int i = 0; i < len; i++)
			{
				strcat(text, chr[c]);
			}
			udtSends = 0;
			CHECK(dmrDataServiceSendSMSFormat(false, RADIO_A, text, false, DMR_SMS_FORMAT_T3_UDT));
			runMainTask(6000);
			CHECK(udtSends == (len <= 23 ? 1 : 0));
		}
	}
	ch.trunked = false;
	dmrDataServiceInit(&fakeEnv);
}

#if CONFIG_DMR_TMS && CONFIG_DMR_PRIVACY
// The channel's privacy reaches every data list (docs/spec/dmr-data.md 13)
static void testPrivacy(void)
{
	static const uint16_t key = 0x2503;
	static const dmrDataPrivacy_t clear = { DMR_DATA_PRIVACY_CLEAR, 0, NULL, NULL };
	const dmrDataPrivacy_t encrypt = { DMR_DATA_PRIVACY_ENCRYPT, DMR_DATA_ALG_BASIC, serviceCrypt, &key };
	const dmrDataPrivacy_t block = { DMR_DATA_PRIVACY_BLOCK, 0, NULL, NULL };
	dmrBurst_t bursts[DMR_DATA_MAX_BURSTS];
	int count, heard;

	// A scheme with no data form: the text never goes out, and fails as blocked, not as unanswered
	reset();
	ch.privacy = block;
	CHECK(sms_send(RADIO_A, false, "secret", true, DMR_SMS_FORMAT_TMS));
	runMainTask(SMS_TRIES * SMS_ACK_MS + 1000);
	CHECK(sentCount == 0);
	CHECK(stats.txPrivacyBlocked >= 1);
	CHECK(sms_send_state() == DMR_REQ_FAILED);
	CHECK((events[DMR_DATA_EV_SMS_BLOCKED] == 1) && (events[DMR_DATA_EV_SMS_FAILED] == 0));

	// ... but signaling carries no content: radio check and call alert still go (#1109)
	reset();
	ch.privacy = block;
	CHECK(dmr_signal_radio_check(RADIO_A));
	runMainTask(100);
	CHECK(countCsbk(DMR_CSBKO_RADIO_CHECK, OUR_ID) == 1);
	receiveCSBK(DMR_CSBKO_RADIO_CHECK, DMR_FID_MOTOROLA, 0x80, OUR_ID, RADIO_A);
	runMainTask(100);
	CHECK(events[DMR_DATA_EV_RADIO_CHECK_OK] == 1);
	reset();
	ch.privacy = block;
	uint32_t blocked = stats.txPrivacyBlocked;
	CHECK(dmr_signal_call_alert(RADIO_B));
	runMainTask(100);
	CHECK(countCsbk(DMR_CSBKO_CALL_ALERT, RADIO_B) == 1);
	CHECK(stats.txPrivacyBlocked == blocked);

	// ARS has nothing to register there: no registration is built and refused every tick
	reset();
	ch.privacy = block;
	settings.arsServer = ARS_SERVER;
	blocked = stats.txPrivacyBlocked;
	uint32_t arsSent = stats.arsSent;
	runMainTask(20000);
	CHECK((stats.txPrivacyBlocked == blocked) && (stats.arsSent == arsSent));
	settings.arsServer = 0;

	// Encrypted: the privacy header follows the data header, and the receiver with the key reads the text
	reset();
	ch.privacy = encrypt;
	uint32_t before = stats.txPrivacy;
	CHECK(sms_send(RADIO_A, false, "secret", false, DMR_SMS_FORMAT_TMS));
	runMainTask(200);
	CHECK((sentCount == 1) && (sent[0].kind == 'S') && (sent[0].dst == RADIO_A));
	CHECK(stats.txPrivacy == before + 1);
	const dmrBurst_t *h = txHeader();
	CHECK((h != NULL) && (h < &lastTx[lastTxCount - 1]) && (h[1].dataType == DMR_TYPE_DATA_HEADER) &&
		  ((h[1].payload[0] & 0x0F) == 15) && (h[1].payload[1] == DMR_DATA_PRIVACY_MFID));
	CHECK(dmrDataPrivacyAllows(lastTx, lastTxCount));

	// Received encrypted, with the key: passed on
	heard = packetsHeard;
	before = stats.rxPrivacy;
	dmrDataSetPrivacy(&encrypt);
	count = dmrDataBuildTMS(false, OUR_ID, RADIO_B, "for us", 1, true, DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);
	CHECK(count > 0);
	rxBursts(bursts, count);
	CHECK(packetsHeard == heard + 1);
	CHECK(stats.rxPrivacy == before + 1);

	// Received encrypted, without a key: dropped, nothing of it passed on
	heard = packetsHeard;
	uint32_t dropped = stats.rxPrivacyDropped;
	ch.privacy = clear;
	runMainTask(100);
	dmrDataSetPrivacy(&encrypt);
	count = dmrDataBuildTMS(false, OUR_ID, RADIO_B, "not for you", 2, true, DMR_TYPE_RATE_1_2, 1, bursts, DMR_DATA_MAX_BURSTS);
	dmrDataSetPrivacy(&clear);
	rxBursts(bursts, count);
	CHECK(packetsHeard == heard);
	CHECK(stats.rxPrivacyDropped == dropped + 1);

	ch.privacy = clear;
	reset();
}
#endif

int main(void)
{
	testNoRate34();
	testUdtLength();
	dmrDataServiceInit(&fakeEnv);
	testDataAllCall();
	testRawShortTx();

#if CONFIG_DMR_TMS
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_OFF, 0, 0, 0);// TMS texts and ACKs unconfirmed: testTmsConfirmed has them confirmed
	testTmsReplies();
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
#endif
	testARS();
	testArsPowerOff();
	testLrrp();
	testSignaling();
	testBusyCsbkReplies();
	testRepeatedAndOldRequests();
	testStaleSignalAnswer(false);
	testStaleSignalAnswer(true);
	testRadioCheckForms();
	testSignalingEcho();
#if CONFIG_DMR_EMERGENCY
	testEmergencyHeard();
#endif
#if CONFIG_DMR_TMS
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_OFF, 0, 0, 0);
	testOurSms();
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
	testBlockWindow();
	testNotOnChannel();
#endif
	testIpQueueDeadline();
	testIpTx();
	testIpNsWrap();
	testIpNsPeerEviction();
	testIpNsHeld();
#if CONFIG_DMR_TMS
	testTmsConfirmed();
#endif
	testIpAirMtu();
	testIpAddresses();
	testConfirmedRx();
	testConfirmedRxPeerEviction();
	testIpText();
	testNmeaPosition();
	testNotForUsIsolation();
	testPassthrough();
	testTxGuard();
	testChain();
#if CONFIG_ZONE_SHARE
	testZoneShareHook();
	testChainRx();
#endif
#if DMR_DATA_UDP_API
	testUdpSend();
#endif
#if CONFIG_DMR_TMS && CONFIG_DMR_PRIVACY
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_OFF, 0, 0, 0);
	testPrivacy();
	ipSettings(DMR_UDPC_AUTO, DMR_IPC_RULES, 0, 0, 0);
#endif
#if !CONFIG_DMR_TMS
	testTmsOff();
#endif
	testSignalRxOnly();
#if CONFIG_DMR_EMERGENCY
	testEmergencyAlarmResult();
#endif

	printf(failures ? "# FAILED (%d failures)\n" : "# PASSED (%d failures)\n", failures);
	return failures ? 1 : 0;
}

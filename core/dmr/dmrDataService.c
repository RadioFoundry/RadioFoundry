// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * DMR data service, see dmrDataService.h. Single task (the host's, the radio task in the firmware), except the
 * dmr_data_api.h calls at the end, which only touch the mailbox and copies under the lock.
 */

#include <string.h>
#include "config.h"
#include "dmr/dmrDataService.h"
#include "dmr/trunk/t3_pdu.h"
#include "dmr/dmr_data_api.h"
#if CONFIG_DMR_EMERGENCY
#include "dmr/dmr_emergency.h"
#endif
#include "dmr/call/dmr_lc.h"
#if CONFIG_ZONE_SHARE
#include "dmr/zoneShare.h"
#endif

#if CONFIG_DMR_DATA_CORE

#define START_TIMEOUT_MS		10000	// a transmission still waiting for a clear channel after this is dropped
#define REPLY_TIMEOUT_MS		3000	// the same for an ACK or CSBK answer: later than this the sender has given up
#define BLOCK_WINDOW_MS			400		// data blocks count only this soon after a header / CSBK / block (gotcha 5.4)
#define CALL_ALERT_REPEAT_MS	10000	// the caller retries until it hears the ack: ring once
#define DUPLICATE_MESSAGE_MS	60000	// the same message again from the same radio this soon is a retry: ACKed, not kept
// Our own call alert / radio check: the answer is a CSBK in the next frames; tried this many times (docs/ux task flow 8)
#define SIGNAL_TRIES			3
#define SIGNAL_ANSWER_MS		1500	// after our CSBK has gone
#define SIGNAL_HOLDOFF_MS		4500	// assumed response lifetime, not an air-interface limit (dmr-data.md 4)
// Our SMS with an ACK requested: the TMS ACK comes as a data call of its own after the ETSI part
#define SMS_TRIES				2
#define SMS_ACK_MS				8000
#define SMS_ETSI_ACK_MS			4000	// the ETSI response comes straight after the message
#define SMS_BLOCK_TYPE			DMR_TYPE_RATE_1_2	// rate 1/2 by default: rate 1 fails on one bit error (gotcha 5.3)
// IP packets: the rates a MOTOTRBO radio sends, and the only ones it took on simplex at every try: rate 3/4 confirmed,
// rate 1/2 unconfirmed. It refused rate 1/2 confirmed and dropped rate 3/4 unconfirmed (docs/spec/dmr-data.md 12.9)
#define IP_CONFIRMED_RATE		DMR_TYPE_RATE_3_4
#define IP_UNCONFIRMED_RATE		DMR_TYPE_RATE_1_2
// Motorola ARS (gotchas 7.1-7.4): registration 5-15 s after power on (spread by radio ID, so that radios switched on
// together don't collide), and again once the channel, our ID or the server has been unchanged for ARS_SETTLE_MS. A
// registration the server doesn't acknowledge is retried ARS_RETRIES times, ARS_RETRY_FIRST_MS apart and doubling
// (30 s to 8 min), then left until something changes: with no server on the channel, MOTOTRBO radios retry for ever
#define ARS_POWER_ON_MIN_MS		5000
#define ARS_POWER_ON_SPREAD_MS	10000
#define ARS_SETTLE_MS			5000
#define ARS_RETRY_FIRST_MS		30000
#define ARS_RETRIES				5
// Registered: again after the refresh time the server's answer gives (never when it gives 0, refresh not expected), or
// this when its answer has no refresh time, so that a server that was restarted, or ages radios out, learns we're still here
#define ARS_REFRESH_DEFAULT_MS	(30U * 60U * 1000U)
// IP packets (dmrDataServiceSendIP): one taken but never on air within this is given up (the gateway's mailbox waits)
#define IP_QUEUE_TIMEOUT_MS		START_TIMEOUT_MS
#define IP_PREAMBLES			DMR_DATA_IP_PREAMBLES	// what the air MTU (dmrData.h) counts on
_Static_assert(DMR_DATA_IP_PREAMBLES == DMR_DATA_SMS_PREAMBLES, "IP packets keep the preambles of an SMS");
// The preambles, the header, the blocks of a confirmed packet of the air MTU (10 octets each) and the terminator
_Static_assert(IP_PREAMBLES + 1 + ((DMR_DATA_IP_MTU + 4 + 9) / 10) + 1 <= DMR_DATA_MAX_BURSTS,
				"a confirmed packet of the air MTU goes in one transmission");
// With data privacy its header takes the place of one of those preambles (ipCnfPreambles)
_Static_assert(IP_PREAMBLES >= 2, "a preamble to spare for the privacy header");
// DMR_DATA_TX_PREAMBLES preamble CSBKs ahead of a text or IP packet where the buffer has room (fewer, down to
// IP_PREAMBLES, for the longest). BrandMeister's data services ignore packets with 1 or 2 and answer the same packet
// with 15 or 16, as MOTOTRBO radios send them (docs/spec/dmr-data.md 5.1.1). About 0.8 s more on air per try; the ACK
// waits start when it has gone
_Static_assert(DMR_DATA_TX_PREAMBLES >= IP_PREAMBLES, "more preambles where they fit, never fewer");
// Confirmed data to us whose blocks stopped coming before the count in its header: lost bursts, asked for again
#define CNF_RX_STALL_MS			300
// A confirmed packet again from the same radio with the N(S) and the data we last ACKed this soon is a retry (our ACK
// was lost). The data counts too: some senders (BrandMeister's services) send N(S) 0 on every packet (gotcha 5.6)
#define CNF_RX_DUPLICATE_MS		20000
#define CNF_TX_REUSE_MS			DMR_IPC_RESPONSE_MS	// a late response must expire before its N(S) is reused
#define CNF_PEERS				8		// let several senders use the channel while one waits to retry

static dmrDataEnv_t env;
static dmrDataSettings_t settings = { .radioCheckReply = true, .callAlertAck = true, .lrrpReply = true,
										.smsFormat = DMR_SMS_FORMAT_DEFAULT, .udpCompress = DMR_UDPC_AUTO,
										.ipConfirmed = DMR_IPC_RULES, .ipConfirmedTries = DMR_IPC_TRIES_DEFAULT };
static bool passthrough;				// control station: IP based packets to us belong to the PC
static dmrDataChannel_t channel;
static uint32_t now;
static dmrDataStats_t stats;
static void (*lockFn)(void);
static void (*unlockFn)(void);

static void lock(void)
{
	if (lockFn)
	{
		lockFn();
	}
}

static void unlock(void)
{
	if (unlockFn)
	{
		unlockFn();
	}
}

// --- The burst list being sent ---

// What the list on air is for, so that its end reaches the right owner
enum { TXK_OTHER, TXK_SMS, TXK_SIGNAL, TXK_ARS, TXK_REPLY, TXK_EMERGENCY, TXK_IP, TXK_UDP, TXK_COUNT };
static const char *const txKindNames[TXK_COUNT] = { "other", "sms", "signal", "ars", "reply", "emergency", "ip", "udp" };

DMR_DATA_BUFFER static dmrBurst_t txBursts[DMR_DATA_MAX_BURSTS];
static int txBurstCount = 0;
static bool txPending = false;			// waiting for a clear channel
static bool txRunning = false;			// given to the host, waiting for dmrDataServiceTxDone
static uint32_t txPendingSince;
static bool txIsReply;
static uint8_t txKind;
static uint16_t txGuardMs = DMR_DATA_TX_GUARD_MS;
static bool txChain = true;
static uint8_t ipConfirmedRate = IP_CONFIRMED_RATE;	// RAM override for the bench (dmrDataServiceSetIpConfirmedRate)
static bool txEnded;					// txEndedAt holds when our last list ended (the guard)
static bool txEndStamp;					// a list just ended: stamped at the next tick, never before the real end
static bool txGuardCounted;
static uint32_t txEndedAt;

static uint8_t smsSeq = 0;

// Replies to a received message: the ETSI response for confirmed data, then the TMS ACK in a transmission of its own,
// as MOTOTRBO radios send it (a repeater or hotspot takes one transmission for one data call). A queue, so messages
// arriving back to back each get theirs (gotcha 5.7)
#define REPLY_QUEUE_SIZE		5		// one slot is kept free: 4 replies
#define REPLY_QUEUE_MAX_AGE_MS	5000	// a reply still queued after this is dropped: the sender has given up
// Our TMS ACK waits this long after the link ACK we sent before it (confirmed data), as MOTOTRBO radios leave about
// 1.4 s. Two link ACKs of ours with the TMS ACK 0.3 s behind got no reaction from BrandMeister, three with nothing
// behind did (few samples, a lost packet on the hotspot's path not ruled out: docs/spec/dmr-data.md 5.1.1)
#define TMS_ACK_GAP_MS			1500
typedef struct
{
	uint32_t queuedAt;
	uint32_t dst;
	uint8_t response;					// ETSI response (class / type / status octet; 0: none): ACK, NACK, selective ACK
	uint8_t sap;
	bool tms;							// Motorola TMS ACK
	uint8_t tmsSeq;
	bool sack;							// a selective ACK: flags follow
	uint8_t flags[8];
} pendingReply_t;
static pendingReply_t replyQueue[REPLY_QUEUE_SIZE];
static uint8_t replyWriteIdx = 0;
static uint8_t replyReadIdx = 0;
static bool tmsAckPending = false;
#if CONFIG_DMR_TMS
static bool tmsAckAfterResponse;			// our link ACK goes first: TMS_ACK_GAP_MS between them
static uint32_t tmsAckDst;
static uint8_t tmsAckSeq;
#endif

// Two call alert or radio check replies can wait behind the one staged for TX.
// Kept as the CSBK's 10 octets: the burst is rebuilt at TX (RAM is tight)
static uint8_t csbkAnswerCount;
static uint8_t csbkAnswers[2][10];
static uint32_t csbkAnswerAt[2];			// when each request was last heard
static uint32_t lastCallAlertSrc = 0;
static uint32_t lastCallAlertTime;
static uint32_t lastBlockWindow;		// last header / CSBK / block (gotcha 5.4)
static bool blockWindowValid;

// Our own call alert / radio check
static struct
{
	uint8_t kind;						// 0 none, DMR_DATA_EV_CALL_ALERT_ACKED (alert), DMR_DATA_EV_RADIO_CHECK_OK (check)
	uint8_t state;						// dmr_req_state_t
	uint8_t tries;
	bool waiting;						// sent, waiting for the answer until due
	bool replySent;						// we sent the peer a reply that could look like its swapped reply
	uint8_t lastReplyKind;				// the octets together, ahead of the words (RAM is tight)
	uint32_t dst;
	uint32_t lastReplyDst;
	uint32_t lastReplyAt;
	uint32_t due;
	uint32_t startedAt;
} sig;

typedef struct
{
	uint32_t dst;
	uint32_t lastTx;
} signalHold_t;
#define SIGNAL_HOLDS			4
#define SIGNAL_NO_HOLD			0xFF
// Each hold's kind beside it, not in it, and the hold on air as an index: no padding (RAM is tight)
static signalHold_t signalHolds[SIGNAL_HOLDS];
static uint8_t signalHoldKinds[SIGNAL_HOLDS];
static uint8_t signalTxHold = SIGNAL_NO_HOLD;

// Our own SMS
static struct
{
	uint32_t dst;
	bool group;
	bool ack;
	uint8_t format;						// dmr_sms_format_t
	uint8_t state;						// dmr_req_state_t
	uint8_t tries;
	uint8_t seq;
	bool waiting;
	uint32_t due;
	char text[sizeof(((dmrDataTMS_t *)0)->text)];
} sms;
#if CONFIG_DMR_TMS && (DMR_TMS_UDP_MAX > DMR_ETSI_TEXT_UDP_MAX)
#define SMS_L4_MAX				DMR_TMS_UDP_MAX
#else
#define SMS_L4_MAX				DMR_ETSI_TEXT_UDP_MAX
#endif
RFOUNDRY_CPU_RAM static uint8_t smsL4[SMS_L4_MAX];	// a confirmed text's datagram (ETSI IP or TMS), for its retries
#if CONFIG_DMR_TMS
static uint8_t tmsAckL4[DMR_TMS_ACK_UDP_MAX];		// a confirmed TMS ACK's datagram
#endif

// Our emergency alarm (CONFIG_DMR_EMERGENCY)
static struct
{
	bool active;
	bool failed;
	uint32_t dst;
	bool group;
	uint8_t fid;
	uint8_t tries;						// still to send
	bool waiting;						// one has gone: the next after the gap
	uint32_t due;
} emg;

// Requests from other tasks (dmr_data_api.h), taken at the next tick
static struct
{
	bool smsPending;
	uint32_t smsDst;
	bool smsGroup;
	bool smsAck;
	uint8_t smsFormat;
	char smsText[sizeof(((dmrDataTMS_t *)0)->text)];
	bool sigPending;
	uint8_t sigKind;
	uint32_t sigDst;
	bool settingsPending;
	dmrDataSettings_t settings;
} mailbox;

static dmrDataEvent_t lastEvent;
static uint32_t dataSerial;

static struct
{
	uint32_t seen;							// what to register (arsContext()) as last seen, and since when
	uint32_t seenSince;
	uint32_t settleMs;						// how long it must stay unchanged: the power on delay at first
	uint32_t context;						// what was registered, or is being: 0 nothing
	uint32_t server;						// the server registered with, deregistered when ARS is switched off
	uint32_t due;							// the next attempt
	uint8_t attempts;
	bool registered;						// the server acknowledged
	bool refused;							// the server's last answer refused the registration
	uint32_t registeredAt;
	uint32_t refreshMs;						// re-register after this, 0: never
	bool deregister;						// a deregistration to the old server is waiting to go
	uint8_t powerOff;						// ARS_POWER_OFF_xxx: deregistering because the radio is being switched off
	uint8_t shownState;						// the dmrArsState_t last posted as an event
} ars;
enum { ARS_POWER_OFF_NONE = 0, ARS_POWER_OFF_SENDING, ARS_POWER_OFF_DONE };
static bool arsAckReceived = false;
static bool arsNakReceived = false;
static uint16_t arsAckRefreshMinutes = DMR_ARS_REFRESH_NOT_GIVEN;
static bool arsQueryReceived = false;

DMR_DATA_BUFFER static dmrDataMessage_t inbox[DMR_DATA_INBOX_SIZE];
static uint16_t lastInboxId;
static uint8_t inboxNewest = 0;
static uint8_t inboxUsed = 0;

static void post(uint8_t kind, uint32_t id)
{
	lock();
	lastEvent.serial++;
	lastEvent.kind = kind;
	lastEvent.id = id;
	lastEvent.atMs = now;
	dataSerial++;
	dmrDataEvent_t copy = lastEvent;
	unlock();
	if (env.notify)
	{
		env.notify(&copy, env.ctx);
	}
}

static bool canTransmit(void)
{
	return channel.canTransmit && (channel.ownId != 0);
}

bool dmrDataServiceIsBusy(void)
{
	return txPending || txRunning;
}

static bool queueTx(int count, uint8_t kind)
{
	if (count <= 0)
	{
		return false;
	}
	// The one place every list passes: data the channel's privacy can't protect isn't sent (dmrData.h)
	if (!dmrDataPrivacyAllows(txBursts, count))
	{
		stats.txPrivacyBlocked++;
		return false;
	}
	stats.txPrivacy += dmrDataPrivacyEncrypted(txBursts, count) ? 1 : 0;// not CSBKs and responses: never encrypted

	txBurstCount = count;
	txPendingSince = now;
	txIsReply = false;
	txKind = kind;
	txPending = true;
	txGuardCounted = false;
	return true;
}

// txBursts holds count bursts, the first `have` of them preambles: moves the rest up for more preambles
// (DMR_DATA_TX_PREAMBLES, or what room leaves) and returns the new count. Blocks to Follow count the bursts after them
static int widenPreambles(bool group, uint32_t dst, int count, int have, int room)
{
	int add = DMR_DATA_TX_PREAMBLES - have;

	if (add > room - count)
	{
		add = room - count;
	}
	if ((count <= have) || (add <= 0))
	{
		return count;
	}
	memmove(&txBursts[have + add], &txBursts[have], (size_t)(count - have) * sizeof(dmrBurst_t));
	dmrDataBuildPreambles(group, dst, channel.ownId, have + add, count - have, txBursts);
	return count + add;
}

// ACKs and CSBK answers: only worth sending for REPLY_TIMEOUT_MS
static void queueReply(int count)
{
	if (queueTx(count, TXK_REPLY))
	{
		txIsReply = true;
	}
}

// The preamble CSBKs of a confirmed IP packet: one fewer with the privacy header, so the air MTU still fits
static int ipCnfPreambles(void)
{
	return IP_PREAMBLES - dmrDataPrivacyBursts();
}

static bool sendUDP(bool group, uint32_t dst, uint16_t srcPort, uint16_t dstPort, const uint8_t *payload, int length, uint8_t blockType,
					uint8_t kind)
{
	if (dmrDataServiceIsBusy() || !canTransmit())
	{
		return false;
	}

	return queueTx(dmrDataBuildUDP(group, dst, channel.ownId, srcPort, dstPort, payload, length, blockType, DMR_DATA_SMS_PREAMBLES,
									txBursts, DMR_DATA_MAX_BURSTS), kind);
}

bool dmrDataServiceSendUDP(bool group, uint32_t dst, uint16_t srcPort, uint16_t dstPort, const uint8_t *payload, int length)
{
	return sendUDP(group, dst, srcPort, dstPort, payload, length, DMR_TYPE_RATE_1_2, TXK_OTHER);
}

#if DMR_DATA_UDP_API
// --- One UDP datagram from another task (dmr_data_send_udp): sent once the channel lets us, given up after
// UDP_WAIT_MS ---

static struct
{
	volatile uint8_t state;				// dmr_req_state_t
	bool stamped;						// since holds the first tick that saw it queued
	bool group;
	uint8_t length;
	uint16_t srcPort;
	uint16_t dstPort;
	uint32_t dst;
	uint32_t since;
	uint8_t data[DMR_DATA_UDP_MAX];
} udpReq;

static void udpTick(void)
{
	if (udpReq.state != DMR_REQ_QUEUED)
	{
		return;
	}
	__atomic_signal_fence(__ATOMIC_ACQUIRE);// the fields after the state, as dmr_data_send_udp wrote them before it
	if (!udpReq.stamped)
	{
		udpReq.stamped = true;
		udpReq.since = now;
	}
	if (sendUDP(udpReq.group, udpReq.dst, udpReq.srcPort, udpReq.dstPort, udpReq.data, udpReq.length, DMR_TYPE_RATE_1_2, TXK_UDP))
	{
		udpReq.state = DMR_REQ_SENDING;
	}
	else if ((now - udpReq.since) >= UDP_WAIT_MS)
	{
		udpReq.state = DMR_REQ_FAILED;// no DMR channel we may transmit on, or always busy
	}
}

static void udpTxDone(bool ok)
{
	if (udpReq.state == DMR_REQ_SENDING)
	{
		udpReq.state = ok ? DMR_REQ_OK : DMR_REQ_FAILED;
	}
}
#endif

bool dmrDataServiceSendBursts(const dmrBurst_t *bursts, int count)
{
	if (dmrDataServiceIsBusy() || !canTransmit() || (count > DMR_DATA_MAX_BURSTS))
	{
		return false;
	}

	memmove(txBursts, bursts, count * sizeof(dmrBurst_t));
	return queueTx(count, TXK_OTHER);
}

int dmrDataServiceSendShortData(bool group, uint32_t dst, uint32_t src, const uint8_t *data, int length, int preambles)
{
	if (dmrDataServiceIsBusy() || !canTransmit())
	{
		return 0;
	}

	int count = dmrDataBuildPacket(DMR_DPF_RAW_SHORT, DMR_SAP_SHORT_DATA, group, dst, src, data, length, DMR_TYPE_RATE_1_2,
									preambles, txBursts, DMR_DATA_MAX_BURSTS);

	return (count <= 0) ? -1 : (queueTx(count, TXK_OTHER) ? 1 : 0);
}

// --- IP packets (dmrDataServiceSendIP): compressed headers, confirmed delivery ---

static void rxResult(dmrDataRxResult_t result);

enum { IPX_IDLE, IPX_QUEUED, IPX_SENDING, IPX_WAITING };

static struct
{
	uint8_t state;
	uint8_t result;						// dmr_req_state_t of the last one
	bool group;
	bool compress;
	bool confirmed;
	bool sms;							// our own text, ETSI IP or TMS (smsFinish at the end), not the gateway's
	bool tmsAck;						// our TMS ACK: nothing to report at the end
	bool firstTry;						// the next transmission is the packet's first (F set, every block)
	uint8_t protocol;
	uint8_t sap;
	uint8_t ns;
	uint8_t tries;
	uint8_t ttl;						// DMR_IP_TTL_DEFAULT: ours
	uint16_t ipId;
	uint32_t dst;
	uint32_t srcIp;						// DMR_DATA_IP_OURS: the IDs' CAI addresses
	uint32_t dstIp;
	const uint8_t *l4;
	int length;
	uint64_t blocks;					// a selective retry's blocks (0: all of them)
	uint32_t since;						// taken / due
	uint32_t due;
	bool aired;							// N(S) went on air: retired when the packet ends
	uint32_t notBefore;					// a reused N(S) waits out the prior response's lifetime
	// Unconfirmed packets to the same destination after this one, in the same transmission (SendIPChain)
	uint8_t more;
	struct
	{
		const uint8_t *l4;
		uint16_t length;
		uint16_t ipId;
		uint8_t protocol;
		bool compress;
	} chain[DMR_DATA_CHAIN_MAX - 1];
} ipx;

static uint16_t udpPort(const uint8_t *l4, int length, int at)
{
	return (length >= 8) ? (uint16_t)((l4[at] << 8) | l4[at + 1]) : 0;
}

bool dmrDataServiceIpWantConfirmed(const dmrDataSettings_t *s, bool group, uint32_t dst, uint8_t protocol, uint16_t srcPort,
									uint16_t dstPort)
{
	if (group || (s->ipConfirmed == DMR_IPC_OFF))
	{
		return false;
	}
	if (s->ipConfirmed == DMR_IPC_ALL)
	{
		return true;
	}
	for (int i = 0; i < DMR_IPC_RULES_MAX; i++)
	{
		uint32_t r = s->ipConfirmedRule[i];

		if ((r & DMR_IPC_PORT) ? ((protocol == DMR_IP_PROTO_UDP) && (((r & 0xFFFF) == srcPort) || ((r & 0xFFFF) == dstPort)))
								: ((r != 0) && (r == dst)))
		{
			return true;
		}
	}
	return false;
}

static struct
{
	uint32_t id;
	uint8_t ns : 3;
	uint8_t txUsed : 1;					// ns: our next N(S) to it
	uint8_t rxUsed : 1;					// rxNs, rxSum: the N(S) and data we last ACKed from it, at rxAt
	uint8_t rxNs : 3;
	uint16_t rxSum;						// the data's CRC-32 folded
	uint32_t rxAt;
	uint32_t txReuseAt[8];				// when each 3-bit N(S) may identify a new packet again
} peers[CNF_PEERS];
static uint8_t peerNext;

// A time already passed is a large unsigned distance, so it can't read as due again when the clock's sign turns
static bool nsHeld(uint32_t reuseAt)
{
	return (reuseAt != 0) && ((uint32_t)(reuseAt - now - 1u) <= CNF_TX_REUSE_MS);
}

// The peer of our confirmed packet under way: its entry stays, or the packet's ACK would retire N(S) in a new one
static bool peerInUse(int i)
{
	return (ipx.state != IPX_IDLE) && ipx.confirmed && peers[i].txUsed && (peers[i].id == ipx.dst);
}

static int peerFind(uint32_t id)
{
	int reusable = -1;
	for (int offset = 0; offset < CNF_PEERS; offset++)
	{
		int i = (peerNext + offset) % CNF_PEERS;
		bool txHeld = false;

		if ((peers[i].txUsed || peers[i].rxUsed) && (peers[i].id == id))
		{
			return i;
		}
		// Keep retired N(S) history until a late response can no longer match it.
		for (int k = 0; !txHeld && (k < 8); k++)
		{
			txHeld = nsHeld(peers[i].txReuseAt[k]);
		}
		if ((reusable < 0) && !txHeld && !peerInUse(i) && (!peers[i].rxUsed || (now - peers[i].rxAt >= CNF_RX_DUPLICATE_MS)))
		{
			reusable = i;
		}
	}
	int i = (reusable >= 0) ? reusable : peerInUse(peerNext) ? (peerNext + 1) % CNF_PEERS : peerNext;
	peerNext = (i + 1) % CNF_PEERS;
	memset(&peers[i], 0, sizeof(peers[i]));
	peers[i].id = id;
	return i;
}

// Our N(S) to a radio: from a table of the last few; a new one starts at a number from the clock, so that a receiver
// still holding our number from before a restart doesn't take the first packet as a duplicate
static uint8_t nsFor(uint32_t dst)
{
	int i = peerFind(dst);

	if (!peers[i].txUsed)
	{
		peers[i].txUsed = true;
		peers[i].ns = (uint8_t)((now ^ dst ^ (now >> 7)) & 0x07);
	}
	return peers[i].ns;
}

static void nsSet(uint32_t dst, uint8_t ns)
{
	int i = peerFind(dst);

	peers[i].txUsed = true;
	peers[i].ns = ns & 0x07;
}

static uint32_t nsReuseAt(uint32_t dst, uint8_t ns)
{
	uint32_t at = peers[peerFind(dst)].txReuseAt[ns & 0x07];

	return nsHeld(at) ? at : 0;
}

static void nsRetire(uint32_t dst, uint8_t ns)
{
	int i = peerFind(dst);
	uint32_t due = now + CNF_TX_REUSE_MS;

	peers[i].txReuseAt[ns & 0x07] = (due != 0) ? due : 1;
}

// Confirmed packet p to us: true when it is the one we ACKed last from its sender (TS 102 361-1 9.3.24 b). The
// standard keys on N(S) alone; the data (its CRC-32, folded) is compared too, as a sender that never steps N(S) would
// otherwise lose every packet within CNF_RX_DUPLICATE_MS of the one before. A retry restarts the time: a long retry
// chain stays one packet
static bool rxDuplicate(const dmrDataPacket_t *p)
{
	int i = peerFind(p->src);
	uint32_t crc = dmrDataCRC32(p->data, p->length);
	uint16_t sum = (uint16_t)(crc ^ (crc >> 16));
	bool dup = peers[i].rxUsed && (peers[i].rxNs == (p->sendSeq & 0x07)) && (peers[i].rxSum == sum) &&
			((now - peers[i].rxAt) < CNF_RX_DUPLICATE_MS);

	peers[i].rxUsed = true;
	peers[i].rxNs = p->sendSeq & 0x07;
	peers[i].rxSum = sum;
	peers[i].rxAt = now;
	return dup;
}

// The Data Terminator LC after a confirmed packet in direct mode (TS 102 361-3 5.4.1, TS 102 361-1 Figure 8.18): it
// opens the receiver's response window
static void terminatorLC(uint32_t dst, uint32_t src, bool firstTry, uint8_t ns, dmrBurst_t *out)
{
	uint8_t lc[DMR_LC_BYTES];

	lc[0] = 0x30;// PF 0, R 0, FLCO 110000
	lc[1] = 0x00;// FID
	lc[2] = (dst >> 16) & 0xFF;
	lc[3] = (dst >> 8) & 0xFF;
	lc[4] = dst & 0xFF;
	lc[5] = (src >> 16) & 0xFF;
	lc[6] = (src >> 8) & 0xFF;
	lc[7] = src & 0xFF;
	lc[8] = 0x40 | (firstTry ? 0x20 : 0x00) | (ns & 0x07);// individual, A, F, S clear, N(S)
	out->dataType = DMR_TYPE_TERMINATOR_LC;
	out->length = DMR_LC_FULL_BYTES;
	out->flags = DMR_BURST_FLAG_MCU_CRC;
	dmr_lc_encode_full(lc, DMR_RS_MASK_TERMINATOR, out->payload);
}

static void smsFinish(uint8_t state);

static void ipFinish(uint8_t result)
{
	if (ipx.confirmed && ipx.aired)
	{
		nsRetire(ipx.dst, ipx.ns);
	}
	if (result != DMR_REQ_OK)
	{
		stats.ipCnfFailed += ipx.confirmed ? 1 : 0;
	}
	ipx.state = IPX_IDLE;
	if (ipx.tmsAck)
	{
		ipx.tmsAck = false;
		return;
	}
	if (ipx.sms)
	{
		ipx.sms = false;
		if ((result == DMR_REQ_OK) && (sms.format == DMR_SMS_FORMAT_TMS))
		{
			// Delivered to the gateway (the link ACK): the TMS ACK from its far end confirms the message
			sms.waiting = true;
			sms.due = now + SMS_ACK_MS;
			return;
		}
		smsFinish(result == DMR_REQ_OK ? DMR_REQ_OK : DMR_REQ_FAILED);// the ETSI response confirmed it, or never came
		return;
	}
	// A chain went as one transmission: one result for all of its packets
	if (result == DMR_REQ_OK)
	{
		stats.ipSent += 1u + ipx.more;
	}
	else
	{
		stats.ipFailed += 1u + ipx.more;
	}
	ipx.result = result;
}

// The source address: ours (DMR_DATA_IP_OURS) and our peripheral's (DMR_DATA_IP_OUR_PERIPHERAL) follow the channel's ID,
// the one the packet goes from, whenever it was queued
static uint32_t ipSource(uint32_t srcIp)
{
	return (srcIp == DMR_DATA_IP_OURS) ? dmrDataIdAddress(false, channel.ownId) :
		   (srcIp == DMR_DATA_IP_OUR_PERIPHERAL) ? dmrDataPeripheralAddress(channel.ownId) : srcIp;
}

static void ipTransmit(void)
{
	if ((ipx.notBefore != 0) && ((int32_t)(now - ipx.notBefore) < 0))
	{
		return;
	}
	const uint8_t *pdu;
	uint32_t srcIp = ipSource(ipx.srcIp);
	uint32_t dstIp = (ipx.dstIp != DMR_DATA_IP_OURS) ? ipx.dstIp : dmrDataIdAddress(ipx.group, ipx.dst);
	int n = dmrDataEncodeIP(ipx.group, ipx.dst, channel.ownId, dstIp, srcIp, ipx.ttl, ipx.protocol, ipx.l4, ipx.length,
							ipx.compress, ipx.ipId, &pdu, &ipx.sap);
	int count = 0;

	if (n <= 0)
	{
		ipFinish(DMR_REQ_FAILED);
		return;
	}
	if (ipx.confirmed)
	{
		// One burst kept for the terminator
		count = dmrDataBuildConfirmed(ipx.sap, ipx.dst, channel.ownId, pdu, n, ipConfirmedRate, ipx.ns, ipx.firstTry,
										(ipx.blocks != 0) ? ipx.blocks : ~0ULL, ipCnfPreambles(), txBursts, DMR_DATA_MAX_BURSTS - 1);
		if ((count == 0) && (ipx.tries == 0))
		{
			stats.ipCnfTooLong++;// longer than one confirmed packet can carry: as it would go without the setting
			ipx.confirmed = false;
		}
		count = widenPreambles(false, ipx.dst, count, ipCnfPreambles(), DMR_DATA_MAX_BURSTS - 1);
		if ((count > 0) && !channel.rmo)
		{
			terminatorLC(ipx.dst, channel.ownId, ipx.firstTry, ipx.ns, &txBursts[count++]);
		}
	}
	if (!ipx.confirmed)
	{
		// The packets after the preambles, then the preambles counting all of them (docs/spec/dmr-data.md 12.6)
		count = IP_PREAMBLES;
		int c = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, ipx.sap, ipx.group, ipx.dst, channel.ownId, pdu, n, IP_UNCONFIRMED_RATE,
									0, &txBursts[count], DMR_DATA_MAX_BURSTS - count);

		count = (c > 0) ? (count + c) : 0;
		for (int i = 0; (count > 0) && (i < ipx.more); i++)
		{
			uint8_t sap;
			int m = dmrDataEncodeIP(ipx.group, ipx.dst, channel.ownId, dstIp, srcIp, ipx.ttl, ipx.chain[i].protocol,
									ipx.chain[i].l4, ipx.chain[i].length, ipx.chain[i].compress, ipx.chain[i].ipId, &pdu,
									&sap);

			c = (m > 0) ? dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, sap, ipx.group, ipx.dst, channel.ownId, pdu, m,
											IP_UNCONFIRMED_RATE, 0, &txBursts[count], DMR_DATA_MAX_BURSTS - count) : 0;
			if (c <= 0)
			{
				count = 0;// checked when it was taken: can't happen
				break;
			}
			count += c;
			if (ipx.tries == 0)
			{
				dmrDataCountIpTx(sap, pdu, m, IP_UNCONFIRMED_RATE, false);
			}
		}
		if (count > 0)
		{
			dmrDataBuildPreambles(ipx.group, ipx.dst, channel.ownId, IP_PREAMBLES, count - IP_PREAMBLES, txBursts);
			count = widenPreambles(ipx.group, ipx.dst, count, IP_PREAMBLES, DMR_DATA_MAX_BURSTS);
			if ((ipx.more > 0) && (ipx.tries == 0))
			{
				stats.ipChains++;
				stats.ipChained += ipx.more;
			}
			// The first packet's octets again for its own count below (the encoder's buffer now holds the last)
			n = dmrDataEncodeIP(ipx.group, ipx.dst, channel.ownId, dstIp, srcIp, ipx.ttl, ipx.protocol, ipx.l4, ipx.length,
								ipx.compress, ipx.ipId, &pdu, &ipx.sap);
		}
	}
	if (!queueTx(count, TXK_IP))
	{
		ipFinish(DMR_REQ_FAILED);
		return;
	}
	if (ipx.tries == 0)
	{
		dmrDataCountIpTx(ipx.sap, pdu, n, ipx.confirmed ? ipConfirmedRate : IP_UNCONFIRMED_RATE, ipx.confirmed);
		stats.ipConfirmed += ipx.confirmed ? 1 : 0;
	}
	else
	{
		stats.ipCnfRetries++;
	}
	stats.ipCnfTransmissions += ipx.confirmed ? 1 : 0;
	ipx.tries++;
	ipx.state = IPX_SENDING;
}

// The one IP packet in the service (ipx): queued, sent from the tick
static void ipStart(bool group, uint32_t dst, uint8_t protocol, const uint8_t *l4, int length, bool compress, bool confirmed)
{
	memset(&ipx, 0, sizeof(ipx));
	ipx.group = group;
	ipx.dst = dst;
	ipx.protocol = protocol;
	ipx.l4 = l4;
	ipx.length = length;
	ipx.compress = compress;
	ipx.ipId = dmrDataNextIpId();
	ipx.firstTry = true;
	ipx.since = now;
	ipx.state = IPX_QUEUED;
	ipx.confirmed = confirmed;
	if (ipx.confirmed)
	{
		ipx.ns = nsFor(dst);
		ipx.notBefore = nsReuseAt(dst, ipx.ns);
	}
}

// Our confirmed text known delivered without its link ACK (the TMS ACK came): no more tries
static void ipDelivered(void)
{
	if (txPending && !txRunning && (txKind == TXK_IP))
	{
		txPending = false;
	}
	if (ipx.aired)
	{
		nsRetire(ipx.dst, ipx.ns);
	}
	ipx.sms = false;// the caller ends the message
	ipx.state = IPX_IDLE;
}

// Our own confirmed UDP datagram (a text, a TMS ACK); the gateway's last result stays for it to read
static void ipStartOwn(uint32_t dst, const uint8_t *l4, int length, bool compress)
{
	uint8_t result = ipx.result;

	ipStart(false, dst, DMR_IP_PROTO_UDP, l4, length, compress, true);
	ipx.result = result;
}

static bool ipSend(bool group, uint32_t dst, uint32_t srcIp, uint32_t dstIp, uint8_t ttl, uint8_t protocol, const uint8_t *l4,
					int length, uint8_t delivery)
{
	if ((ipx.state != IPX_IDLE) || !canTransmit() || (l4 == NULL) || (length <= 0) || (dst == 0))
	{
		return false;
	}
	uint16_t srcPort = (protocol == DMR_IP_PROTO_UDP) ? udpPort(l4, length, 0) : 0;
	uint16_t dstPort = (protocol == DMR_IP_PROTO_UDP) ? udpPort(l4, length, 2) : 0;
	bool confirmed = (delivery == DMR_IPS_SETTINGS) ? dmrDataServiceIpWantConfirmed(&settings, group, dst, protocol, srcPort, dstPort) :
			(!group && (delivery == DMR_IPS_CONFIRMED));

	ipStart(group, dst, protocol, l4, length, (protocol == DMR_IP_PROTO_UDP) && dmrDataUdpCompress(srcPort, dstPort), confirmed);
	ipx.srcIp = srcIp;
	ipx.dstIp = dstIp;
	ipx.ttl = ttl;
	stats.ipPackets++;
	return true;
}

bool dmrDataServiceSendIPDelivery(bool group, uint32_t dst, uint8_t protocol, const uint8_t *l4, int length, uint8_t delivery)
{
	return ipSend(group, dst, DMR_DATA_IP_OURS, DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT, protocol, l4, length, delivery);
}

// The bursts an unconfirmed IP packet takes (header and blocks), 0 when it can't go. srcIp, dstIp, ttl as
// dmrDataServiceSendIP's: the full header (SAP 4) is longer than the compressed one
static int ipPacketBursts(bool group, uint32_t dst, uint32_t srcIp, uint32_t dstIp, uint8_t ttl, uint8_t protocol,
							const uint8_t *l4, int length, bool compress, uint16_t ipId)
{
	const uint8_t *pdu;
	uint8_t sap;
	int n = dmrDataEncodeIP(group, dst, channel.ownId,
							(dstIp != DMR_DATA_IP_OURS) ? dstIp : dmrDataIdAddress(group, dst),
							ipSource(srcIp), ttl, protocol, l4,
							length, compress, ipId, &pdu, &sap);

	return (n > 0) ? dmrDataPacketBursts(n, IP_UNCONFIRMED_RATE) : 0;
}

int dmrDataServiceSendIPChain(bool group, uint32_t dst, uint32_t srcIp, uint32_t dstIp, uint8_t ttl,
								const dmrDataChainPacket_t *p, int count)
{
	if ((p == NULL) || (count <= 0) ||
			!ipSend(group, dst, srcIp, dstIp, ttl, p[0].protocol, p[0].l4, p[0].length, p[0].delivery))
	{
		return 0;
	}
	if (ipx.confirmed || !txChain)
	{
		return 1;// a confirmed packet waits for its response alone
	}
	int bursts = IP_PREAMBLES + ipPacketBursts(group, dst, srcIp, dstIp, ttl, ipx.protocol, ipx.l4, ipx.length,
												ipx.compress, ipx.ipId);
	int taken = 1;

	for (int i = 1; (i < count) && (taken < DMR_DATA_CHAIN_MAX); i++)
	{
		const dmrDataChainPacket_t *q = &p[i];
		uint16_t srcPort = (q->protocol == DMR_IP_PROTO_UDP) ? udpPort(q->l4, q->length, 0) : 0;
		uint16_t dstPort = (q->protocol == DMR_IP_PROTO_UDP) ? udpPort(q->l4, q->length, 2) : 0;
		bool confirmed = (q->delivery == DMR_IPS_SETTINGS) ?
				dmrDataServiceIpWantConfirmed(&settings, group, dst, q->protocol, srcPort, dstPort) :
				(!group && (q->delivery == DMR_IPS_CONFIRMED));

		if (confirmed || (q->l4 == NULL) || (q->length <= 0))
		{
			break;// it goes on its own, after these
		}
		bool compress = (q->protocol == DMR_IP_PROTO_UDP) && dmrDataUdpCompress(srcPort, dstPort);
		uint16_t ipId = dmrDataNextIpId();
		int b = ipPacketBursts(group, dst, srcIp, dstIp, ttl, q->protocol, q->l4, q->length, compress, ipId);

		if ((b <= 0) || (bursts + b > DMR_DATA_MAX_BURSTS))
		{
			break;// the next transmission's
		}
		bursts += b;
		ipx.chain[ipx.more].l4 = q->l4;
		ipx.chain[ipx.more].length = (uint16_t)q->length;
		ipx.chain[ipx.more].ipId = ipId;
		ipx.chain[ipx.more].protocol = q->protocol;
		ipx.chain[ipx.more].compress = compress;
		ipx.more++;
		taken++;
		stats.ipPackets++;
	}
	return taken;
}

void dmrDataServiceSetTxSpacing(uint16_t guardMs, bool chain)
{
	txGuardMs = guardMs;
	txChain = chain;
}

uint16_t dmrDataServiceTxGuardMs(void)
{
	return txGuardMs;
}

void dmrDataServiceSetIpConfirmedRate(uint8_t dataType)
{
	ipConfirmedRate = dataType;
}

uint8_t dmrDataServiceIpConfirmedRate(void)
{
	return ipConfirmedRate;
}

bool dmrDataServiceTxChain(void)
{
	return txChain;
}

bool dmrDataServiceSendIP(bool group, uint32_t dst, uint32_t srcIp, uint32_t dstIp, uint8_t ttl, uint8_t protocol,
							const uint8_t *l4, int length)
{
	return ipSend(group, dst, srcIp, dstIp, ttl, protocol, l4, length, DMR_IPS_SETTINGS);
}

uint32_t dmrDataServiceTxIpDst(void)
{
	return ((txKind == TXK_IP) && (ipx.state == IPX_SENDING)) ? ipx.dstIp : 0u;
}

bool dmrDataServiceIpBusy(void)
{
	return ipx.state != IPX_IDLE;
}

uint8_t dmrDataServiceIpResult(void)
{
	return ipx.result;
}

uint32_t dmrDataServiceIpFailures(void)
{
	return stats.ipFailed;
}

static uint8_t ipTries(void)
{
	uint8_t t = settings.ipConfirmedTries;

	return ((t == 0) || (t > DMR_IPC_TRIES_MAX)) ? DMR_IPC_TRIES_DEFAULT : t;
}

// Another transmission of the packet (blocks: those of a selective ACK, 0 the whole packet), or the end when the tries
// are used up
static void ipRetry(uint64_t blocks)
{
	if (ipx.tries >= ipTries())
	{
		ipFinish(DMR_REQ_FAILED);
		return;
	}
	ipx.blocks = blocks;
	ipx.state = IPX_QUEUED;
	ipx.since = now;
	if (!dmrDataServiceIsBusy() && canTransmit())
	{
		ipTransmit();// at once when the service is free, else from the tick
	}
}

static void ipTick(void)
{
	if ((ipx.state == IPX_QUEUED) && ((now - ipx.since) >= IP_QUEUE_TIMEOUT_MS))
	{
		ipFinish(DMR_REQ_FAILED);// never a clear DMR channel we may send on
	}
	else if ((ipx.state == IPX_QUEUED) && !dmrDataServiceIsBusy() && canTransmit())
	{
		ipTransmit();
	}
	else if ((ipx.state == IPX_WAITING) && ((int32_t)(now - ipx.due) >= 0))
	{
		// No response (TS 102 361-3 5.4.3.1.3: as a NACK): the whole packet again, F clear
		stats.ipCnfTimeouts++;
		ipx.firstTry = false;
		ipRetry(0);
	}
}

static void ipTxDone(bool ok)
{
	if (ipx.state != IPX_SENDING)
	{
		return;
	}
	if (!ipx.confirmed)
	{
		ipFinish(ok ? DMR_REQ_OK : DMR_REQ_FAILED);
		return;
	}
	ipx.state = IPX_WAITING;// a list that didn't go out counts as a try: waited out like one without a response
	ipx.due = now + (ok ? DMR_IPC_RESPONSE_MS : 500);
}

// A response packet to us: true when it answers our confirmed packet (TS 102 361-1 Table 8.3, -3 Table 5.7)
static bool ipResponse(const dmrDataPacket_t *packet)
{
	// Also while our next try is queued: a late answer to the try before (through a hotspot and a network it can come
	// after the wait, while the hotspot's transmission of it holds our retry back), or the stack hasn't reported our
	// list done yet (we hear nothing while transmitting). The retry not started yet is dropped (dmr-data.md 12.4)
	// Not after a resynchronization (F set again) until the new N(S) went out: its ACK can only be an older packet's
	bool late = ((ipx.state == IPX_QUEUED) && (ipx.tries > 0) && !ipx.firstTry) ||
				((ipx.state == IPX_SENDING) && (txKind == TXK_IP) &&
				 (txRunning || (txPending && (ipx.tries > 1) && !ipx.firstTry)));

	if (((ipx.state != IPX_WAITING) && !late) || !ipx.confirmed || (packet->src != ipx.dst) || (packet->sap != ipx.sap))
	{
		return false;
	}
	uint8_t r = packet->response;
	uint8_t status = r & 0x07;

	if (late && (DMR_RESPONSE_CLASS(r) != 0))
	{
		return false;// a selective ACK or NACK goes with the try it answered: the one under way covers it
	}
	switch (DMR_RESPONSE_CLASS(r))
	{
		case 0:
			if ((DMR_RESPONSE_TYPE(r) != 1) || (status != ipx.ns))
			{
				return false;// not the ACK of this packet
			}
			stats.ipCnfAcks++;
			if (late && (ipx.state == IPX_SENDING) && !txRunning)
			{
				txPending = false;// the retry it made needless
			}
			ipFinish(DMR_REQ_OK);
			return true;
		case 2:
		{
			if ((DMR_RESPONSE_TYPE(r) != 0) || (packet->length < 8))
			{
				return false;
			}
			uint64_t again = 0;
			for (int k = 0; k < DMR_CONFIRMED_MAX_BLOCKS; k++)
			{
				if (!((packet->data[k / 8] >> (k % 8)) & 1))
				{
					again |= 1ULL << k;
				}
			}
			stats.ipCnfSacks++;
			ipx.firstTry = false;
			if (again == 0)
			{
				stats.ipCnfAcks++;// nothing to send again: as an ACK
				ipFinish(DMR_REQ_OK);
			}
			else
			{
				ipRetry(again);
			}
			return true;
		}
		case 1:
			stats.ipCnfNacks++;
			switch (DMR_RESPONSE_TYPE(r))
			{
				case DMR_RESPONSE_NACK_SEQUENCE:
					// The receiver expects VI + 1 (9.3.24): that number, as a new packet, held while a late ACK of an
					// older one could carry it
					stats.ipCnfResyncs++;
					ipx.notBefore = nsReuseAt(ipx.dst, (status + 1) & 0x07);
					nsRetire(ipx.dst, ipx.ns);
					ipx.ns = (status + 1) & 0x07;
					nsSet(ipx.dst, ipx.ns);
					ipx.aired = false;
					ipx.firstTry = true;
					ipRetry(0);
					break;
				case 4:// undeliverable
				case 6:// not allowed by the system
					ipFinish(DMR_REQ_FAILED);
					break;
				default:// format, CRC, memory full: the whole packet again
					ipx.firstTry = false;
					ipRetry(0);
					break;
			}
			return true;
		default:
			return false;
	}
}

// --- Our SMS ---

// event: what the UI is told (DMR_DATA_EV_SMS_*)
static void smsEnd(uint8_t state, uint8_t event)
{
	sms.state = state;
	sms.waiting = false;
	if (state != DMR_REQ_OK)
	{
		stats.smsFailed++;
	}
	post(event, sms.dst);
}

static void smsFinish(uint8_t state)
{
	smsEnd(state, (state == DMR_REQ_OK) ? DMR_DATA_EV_SMS_SENT : DMR_DATA_EV_SMS_FAILED);
}

// Our text as confirmed data: an individual ETSI IP text that wants delivery confirmed (sms.ack has the setting), and
// an individual TMS message that asks for its TMS ACK while confirmed IP data is on
static bool smsConfirmed(void)
{
	return sms.ack && !sms.group && ((sms.format == DMR_SMS_FORMAT_ETSI_IP) ||
			(CONFIG_DMR_TMS && (sms.format == DMR_SMS_FORMAT_TMS) && (settings.ipConfirmed != DMR_IPC_OFF)));
}

static bool smsTransmit(void)
{
	if (dmrDataServiceIsBusy() || !canTransmit())
	{
		return false;
	}

	if (sms.format == DMR_SMS_FORMAT_T3_UDT)
	{
		if (!channel.trunked || channel.privacy.mode != DMR_DATA_PRIVACY_CLEAR || env.txSmsUdt == NULL ||
			!env.txSmsUdt(sms.dst, sms.group, sms.text, now, env.ctx))
		{
			smsFinish(DMR_REQ_FAILED);
			return false;
		}
		sms.state = DMR_REQ_SENDING;
		txKind = TXK_SMS;
		txRunning = true;
		stats.smsSent++;
		return true;
	}
	if (sms.tries == 0)
	{
		smsSeq = (smsSeq + 1) & 0x1F;
		sms.seq = smsSeq;
	}
	int count = 0;
	if (smsConfirmed())
	{
		// Confirmed data: the IP packet machinery sends it, retries it and ends it on the ETSI response (ipFinish); a
		// TMS message then waits for its TMS ACK, as a MOTOTRBO radio sends it (dmr-data.md 5.1)
		int n;
		bool compress = false;// ETSI IP text: the full header, as unconfirmed (5.3)
#if CONFIG_DMR_TMS
		if (sms.format == DMR_SMS_FORMAT_TMS)
		{
			n = dmrDataTMSUDP(sms.text, sms.seq, true, smsL4);
			compress = dmrDataUdpCompress(DMR_UDP_PORT_TMS, DMR_UDP_PORT_TMS);
		}
		else
#endif
		{
			n = dmrDataIPTextUDP(sms.text, smsL4);
		}

		if ((ipx.state != IPX_IDLE) || (n <= 0))
		{
			if (n <= 0)
			{
				smsFinish(DMR_REQ_FAILED);
			}
			return false;// after the gateway's packet
		}
		ipStartOwn(sms.dst, smsL4, n, compress);
		ipx.sms = true;
		ipTransmit();
		if ((ipx.state != IPX_SENDING) && (ipx.state != IPX_QUEUED))
		{
			return false;// failed at once: ipFinish ended the message
		}
		sms.tries++;
		sms.state = DMR_REQ_SENDING;
		stats.smsSent++;
		stats.ipTextSent += (sms.format == DMR_SMS_FORMAT_ETSI_IP) ? 1 : 0;
		return true;
	}

	switch (sms.format)
	{
		case DMR_SMS_FORMAT_ETSI:
			count = dmrDataBuildEtsiText(sms.group, sms.dst, channel.ownId, sms.text, sms.ack, DMR_DATA_SMS_PREAMBLES,
										 txBursts, DMR_DATA_MAX_BURSTS);
			break;
		case DMR_SMS_FORMAT_ETSI_IP:
			count = dmrDataBuildIPText(sms.group, sms.dst, channel.ownId, sms.text, SMS_BLOCK_TYPE, DMR_DATA_SMS_PREAMBLES,
									   txBursts, DMR_DATA_MAX_BURSTS);
			break;
#if CONFIG_DMR_TMS
		case DMR_SMS_FORMAT_TMS:
			count = dmrDataBuildTMS(sms.group, sms.dst, channel.ownId, sms.text, sms.seq, sms.ack, SMS_BLOCK_TYPE,
									DMR_DATA_SMS_PREAMBLES, txBursts, DMR_DATA_MAX_BURSTS);
			break;
#endif
		default:
			break;
	}
	count = widenPreambles(sms.group, sms.dst, count, DMR_DATA_SMS_PREAMBLES, DMR_DATA_MAX_BURSTS);
	if (!queueTx(count, TXK_SMS))
	{
		if (count > 0)
		{
			// Built, but the channel's privacy can't protect it: no try will go, and the UI says why
			smsEnd(DMR_REQ_FAILED, DMR_DATA_EV_SMS_BLOCKED);
		}
		return false;
	}
	sms.tries++;
	sms.state = DMR_REQ_SENDING;
	stats.smsSent++;
	stats.etsiSmsSent += (sms.format == DMR_SMS_FORMAT_ETSI) ? 1 : 0;
	stats.ipTextSent += (sms.format == DMR_SMS_FORMAT_ETSI_IP) ? 1 : 0;
	return true;
}

bool dmrDataServiceSendSMS(bool group, uint32_t dst, const char *text, bool ackRequested)
{
	return dmrDataServiceSendSMSFormat(group, dst, text, ackRequested, DMR_SMS_FORMAT_DEFAULT);
}

// A format the build can send (TMS only with CONFIG_DMR_TMS)
static bool smsFormatBuilt(uint8_t format)
{
	return (format == DMR_SMS_FORMAT_ETSI) || (format == DMR_SMS_FORMAT_ETSI_IP) ||
			(CONFIG_DMR_TMS && (format == DMR_SMS_FORMAT_TMS));
}

// Whether the text fits a Tier III short data message: counted in its UTF-16 characters, not its bytes
static bool textFitsUdt(const char *text)
{
	size_t len;
	unsigned n = 0;
	for (; *text != '\0' && n <= T3_UDT_MAX / 2u; text += len, n++)
	{
		(void)dmrDataTextUnit(text, &len);
	}
	return n <= T3_UDT_MAX / 2u;
}

bool dmrDataServiceSendSMSFormat(bool group, uint32_t dst, const char *text, bool ackRequested, uint8_t format)
{
	if (!CONFIG_DMR_SMS || (sms.state == DMR_REQ_QUEUED) || (sms.state == DMR_REQ_SENDING) || (text == NULL) ||
			(text[0] == '\0') || (dst == 0))
	{
		return false;
	}

	if (format == DMR_SMS_FORMAT_DEFAULT)
	{
		format = settings.smsFormat;
		if (format == DMR_SMS_FORMAT_DEFAULT)
		{
			format = channel.trunked && channel.privacy.mode == DMR_DATA_PRIVACY_CLEAR && env.txSmsUdt != NULL ?
					DMR_SMS_FORMAT_T3_UDT : DMR_SMS_FORMAT_ETSI_IP;
		}
		else if (!smsFormatBuilt(format))
		{
			// A format stored by another build (such as TMS): use IP text.
			format = DMR_SMS_FORMAT_ETSI_IP;
		}
	}
	if (format == DMR_SMS_FORMAT_T3_UDT && (!channel.trunked || !textFitsUdt(text)))
	{
		format = DMR_SMS_FORMAT_ETSI_IP;
	}
	if (format != DMR_SMS_FORMAT_T3_UDT && !smsFormatBuilt(format))
	{
		return false;
	}

	sms.dst = dst;
	sms.group = group;
	// ETSI IP text has no acknowledgment of its own: an individual one goes as confirmed data, so the ETSI response
	// confirms delivery, unless confirmed IP data is off; a group one is done once on air
	sms.ack = ackRequested && !group &&
			((format != DMR_SMS_FORMAT_ETSI_IP) || (settings.ipConfirmed != DMR_IPC_OFF));
	sms.format = format;
	sms.tries = 0;
	sms.waiting = false;
	strncpy(sms.text, text, sizeof(sms.text) - 1u);	// no snprintf: it would bring the C library's printf in
	sms.text[sizeof(sms.text) - 1u] = '\0';
	sms.state = DMR_REQ_QUEUED;
	if (!canTransmit())
	{
		smsFinish(DMR_REQ_FAILED);
		return false;
	}
	return true;
}

static void smsTick(void)
{
	if (sms.state == DMR_REQ_QUEUED)
	{
		smsTransmit();// sent when the service is free
	}
	else if ((sms.state == DMR_REQ_SENDING) && sms.waiting && ((int32_t)(now - sms.due) >= 0))
	{
		sms.waiting = false;
		if (sms.tries < SMS_TRIES)
		{
			sms.state = DMR_REQ_QUEUED;
			smsTransmit();
		}
		else
		{
			smsFinish(DMR_REQ_FAILED);
		}
	}
}

static void smsTxDone(bool ok)
{
	if (sms.state != DMR_REQ_SENDING)
	{
		return;
	}
	if (sms.format == DMR_SMS_FORMAT_T3_UDT || !sms.ack)
	{
		smsFinish(ok ? DMR_REQ_OK : DMR_REQ_FAILED);
		return;
	}
	sms.waiting = true;// a list that didn't go out counts as a try: waited out like one without an ACK
	sms.due = now + (ok ? ((sms.format == DMR_SMS_FORMAT_ETSI) ? SMS_ETSI_ACK_MS : SMS_ACK_MS) : 1000);
}

// --- Our call alert / radio check ---

static uint32_t getId(const uint8_t *p)
{
	return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

// A reply we send in a crossed exchange has the same ID order as the peer's swapped reply.
static uint8_t signalReplyKind(const uint8_t *csbk, uint32_t *dst)
{
	uint8_t opcode = csbk[0] & 0x3F;
	uint32_t first = getId(&csbk[4]);
	uint32_t second = getId(&csbk[7]);

	if (opcode == DMR_CSBKO_CALL_ALERT_ACK && second == channel.ownId)
	{
		*dst = first;
		return DMR_DATA_EV_CALL_ALERT_ACKED;
	}
	if (opcode == DMR_CSBKO_RADIO_CHECK && csbk[1] == DMR_FID_ETSI && csbk[3] == 0 && first == channel.ownId)
	{
		*dst = second;
		return DMR_DATA_EV_RADIO_CHECK_OK;
	}
	return 0;
}

static bool signalReplyCanEcho(const uint8_t *csbk)
{
	uint32_t dst;

	return signalReplyKind(csbk, &dst) == sig.kind && dst == sig.dst;
}

static bool signalTransmit(void)
{
	uint8_t buf[10];
	uint8_t hold = SIGNAL_NO_HOLD;

	if (dmrDataServiceIsBusy() || !canTransmit())
	{
		return false;
	}

	if (!channel.trunked)
	{
		// A reply has no request ID. Don't reuse its key or evict a live entry to make room.
		for (uint8_t i = 0; i < SIGNAL_HOLDS; i++)
		{
			const signalHold_t *entry = &signalHolds[i];

			if ((entry->dst == 0) || ((now - entry->lastTx) >= SIGNAL_HOLDOFF_MS))
			{
				if (hold == SIGNAL_NO_HOLD)
				{
					hold = i;
				}
			}
			else if ((entry->dst == sig.dst) && (signalHoldKinds[i] == sig.kind))
			{
				if (sig.tries == 0)
				{
					return false;
				}
				hold = i;
				break;
			}
		}
		if (hold == SIGNAL_NO_HOLD)
		{
			return false;
		}
	}

	memset(buf, 0, sizeof(buf));
	if (sig.kind == DMR_DATA_EV_CALL_ALERT_ACKED)
	{
		buf[0] = 0x80 | DMR_CSBKO_CALL_ALERT;// last block; ETSI call alert (TS 102 361-2), FID 0
		buf[1] = DMR_FID_ETSI;
		buf[4] = (sig.dst >> 16) & 0xFF;
		buf[5] = (sig.dst >> 8) & 0xFF;
		buf[6] = sig.dst & 0xFF;
		buf[7] = (channel.ownId >> 16) & 0xFF;
		buf[8] = (channel.ownId >> 8) & 0xFF;
		buf[9] = channel.ownId & 0xFF;
		stats.callAlertsSent++;
	}
	else
	{
		dmrDataBuildRadioCheck(sig.dst, channel.ownId, settings.radioCheckEtsi, buf);// form per the setting
		stats.radioChecksSent++;
	}
	if (queueTx(dmrDataBuildCSBK(buf, txBursts), TXK_SIGNAL) && (hold != SIGNAL_NO_HOLD))
	{
		signalHolds[hold] = (signalHold_t){ .dst = sig.dst, .lastTx = now };
		signalHoldKinds[hold] = sig.kind;
		signalTxHold = hold;
	}
	sig.tries++;
	sig.state = DMR_REQ_SENDING;
	return true;
}

static void signalFinish(bool ok)
{
	sig.state = ok ? DMR_REQ_OK : DMR_REQ_FAILED;
	sig.waiting = false;
	if (sig.kind == DMR_DATA_EV_CALL_ALERT_ACKED)
	{
		post(ok ? DMR_DATA_EV_CALL_ALERT_ACKED : DMR_DATA_EV_CALL_ALERT_FAILED, sig.dst);
	}
	else
	{
		post(ok ? DMR_DATA_EV_RADIO_CHECK_OK : DMR_DATA_EV_RADIO_CHECK_FAILED, sig.dst);
	}
}

static bool signalStart(uint8_t kind, uint32_t dst)
{
	if (!CONFIG_DMR_SIGNALING || (sig.state == DMR_REQ_QUEUED) || (sig.state == DMR_REQ_SENDING) || (dst == 0))
	{
		return false;
	}

	sig.kind = kind;
	sig.dst = dst;
	sig.tries = 0;
	sig.waiting = false;
	sig.replySent = sig.lastReplyKind == kind && sig.lastReplyDst == dst && (now - sig.lastReplyAt) <= REPLY_TIMEOUT_MS;
	sig.startedAt = now;
	sig.due = now;
	sig.state = DMR_REQ_QUEUED;
	if (!canTransmit())
	{
		signalFinish(false);
		return false;
	}
	return true;
}

bool dmrDataServiceCallAlert(uint32_t dst)
{
	return signalStart(DMR_DATA_EV_CALL_ALERT_ACKED, dst);
}

bool dmrDataServiceRadioCheck(uint32_t dst)
{
	return signalStart(DMR_DATA_EV_RADIO_CHECK_OK, dst);
}

void dmrDataServiceSignalResult(uint32_t dst, bool ok)
{
	if (!CONFIG_DMR_SIGNALING || (sig.state != DMR_REQ_SENDING) || (dst != sig.dst))
	{
		return;
	}
	if (ok && (sig.kind == DMR_DATA_EV_CALL_ALERT_ACKED))
	{
		stats.callAlertsAcked++;
	}
	else if (ok)
	{
		stats.radioChecksAnswered++;
	}
	signalFinish(ok);
}

static void signalTick(void)
{
	if ((sig.state == DMR_REQ_SENDING) && sig.waiting && ((int32_t)(now - sig.due) >= 0))
	{
		sig.waiting = false;
		if (sig.tries < SIGNAL_TRIES)
		{
			sig.state = DMR_REQ_QUEUED;
		}
		else
		{
			signalFinish(false);
		}
	}
	// TX can be off for a moment (a site search, a trunked voice call): queued since sig.due, it waits that out
	if ((sig.state == DMR_REQ_QUEUED) && !signalTransmit() && !canTransmit() && ((now - sig.due) >= START_TIMEOUT_MS))
	{
		signalFinish(false);
	}
}

static void signalTxDone(bool ok)
{
	if (sig.state == DMR_REQ_SENDING)
	{
		sig.waiting = true;
		sig.due = now + (ok ? SIGNAL_ANSWER_MS : 500);
	}
}

// --- Our emergency alarm (docs/spec/dmr-emergency.md 2) ---

void dmrDataBuildEmergencyAlarm(uint32_t dst, uint32_t src, bool group, uint8_t fid, uint8_t out[10])
{
	memset(out, 0, 10);
	out[0] = 0x80 | DMR_CSBKO_EMERGENCY_ALARM;// last block
	out[1] = fid;
	out[2] = group ? 0x00 : 0x80;// individual: bit 7 of octet 2 (ours; group is the usual case)
	out[4] = (dst >> 16) & 0xFF;
	out[5] = (dst >> 8) & 0xFF;
	out[6] = dst & 0xFF;
	out[7] = (src >> 16) & 0xFF;
	out[8] = (src >> 8) & 0xFF;
	out[9] = src & 0xFF;
}

static void emergencyFinish(bool ok)
{
	if (!emg.active)
	{
		return;
	}
	emg.active = false;
	emg.waiting = false;
	post(ok ? DMR_DATA_EV_EMERGENCY_SENT : DMR_DATA_EV_EMERGENCY_FAILED, emg.dst);
}

bool dmrDataServiceEmergencyAlarm(uint32_t dst, bool group, uint8_t fid, uint8_t tries)
{
	if (!CONFIG_DMR_EMERGENCY || emg.active || (dst == 0) || (dst > 0xFFFFFFu) || (tries == 0))
	{
		return false;
	}
	emg.dst = dst;
	emg.group = group;
	emg.fid = fid;
	emg.tries = tries;
	emg.waiting = false;
	emg.due = now;
	emg.failed = false;
	emg.active = true;
	if (!canTransmit())
	{
		emergencyFinish(false);
		return false;
	}
	return true;
}

void dmrDataServiceEmergencyAlarmCancel(void)
{
	emg.active = false;// a CSBK already on its way still goes
	emg.waiting = false;
}

bool dmrDataServiceEmergencyAlarmBusy(void)
{
	return emg.active;
}

static void emergencyTick(void)
{
	if (!CONFIG_DMR_EMERGENCY || !emg.active || emg.waiting || dmrDataServiceIsBusy() || ((int32_t)(now - emg.due) < 0))
	{
		return;
	}
	if (!canTransmit())
	{
		emergencyFinish(false);
		return;
	}
	uint8_t buf[10];

	dmrDataBuildEmergencyAlarm(emg.dst, channel.ownId, emg.group, emg.fid, buf);
	if (queueTx(dmrDataBuildCSBK(buf, txBursts), TXK_EMERGENCY))
	{
		emg.waiting = true;
		stats.emergencyAlarmsSent++;
	}
}

static void emergencyTxDone(bool ok)
{
	if (!emg.active || !emg.waiting)
	{
		return;
	}
	emg.waiting = false;
	emg.failed |= !ok;
	if (emg.tries > 0)
	{
		emg.tries--;
	}
	if (emg.tries == 0)
	{
		emergencyFinish(!emg.failed);
		return;
	}
	emg.due = now + DMR_DATA_EMERGENCY_GAP_MS;
}

// --- ARS ---

// What a registration is for: the server, our ID and the channel. 0 when there is nothing to register (ARS off, a
// channel we can't send data on, or one whose privacy holds packets back: each try there would be refused)
static uint32_t arsContext(uint32_t server)
{
	if ((server == 0) || !canTransmit() || (channel.privacy.mode == DMR_DATA_PRIVACY_BLOCK))
	{
		return 0;
	}

	uint32_t h = 2166136261u;// FNV-1a
	uint32_t values[] = { server, channel.ownId, channel.channelKey };

	for (unsigned int i = 0; i < (sizeof(values) / sizeof(values[0])); i++)
	{
		h = (h ^ values[i]) * 16777619u;
	}

	return (h != 0) ? h : 1;
}

static bool arsSend(uint32_t server, bool registration)
{
	uint8_t pdu[DMR_ARS_MAX_PDU];
	int length = registration ? dmrDataBuildARSRegistration(channel.ownId, pdu) : dmrDataBuildARSDeregistration(pdu);

	if (!queueTx(dmrDataBuildUDP(false, server, channel.ownId, DMR_UDP_PORT_ARS, DMR_UDP_PORT_ARS, pdu, length,
								 DMR_TYPE_RATE_1_2, DMR_DATA_SMS_PREAMBLES, txBursts, DMR_DATA_MAX_BURSTS), TXK_ARS))
	{
		return false;
	}
	stats.arsSent++;
	return true;
}

static void arsTick(void)
{
	if (!CONFIG_DMR_ARS || (ars.powerOff != ARS_POWER_OFF_NONE) || passthrough)
	{
		return;// passthrough: the dispatch PC registers on the radio's behalf; our state is kept for afterwards
	}

	uint32_t server = settings.arsServer;
	uint32_t context = arsContext(server);

	if (ars.settleMs == 0)
	{
		ars.settleMs = ARS_POWER_ON_MIN_MS + (((channel.ownId * 2654435761u) ^ now) % ARS_POWER_ON_SPREAD_MS);
		ars.seen = context;
		ars.seenSince = now;
	}

	if (arsAckReceived)
	{
		arsAckReceived = false;
		ars.registered = (ars.context != 0);
		ars.refused = false;
		ars.registeredAt = now;
		ars.refreshMs = (arsAckRefreshMinutes != DMR_ARS_REFRESH_NOT_GIVEN) ? (arsAckRefreshMinutes * 60000U) : ARS_REFRESH_DEFAULT_MS;
	}

	if (arsNakReceived)
	{
		arsNakReceived = false;// refused: tried again on the retry schedule, as if it hadn't answered
		ars.registered = false;
		ars.refused = true;
	}

	if (ars.registered && (ars.refreshMs != 0) && ((now - ars.registeredAt) >= ars.refreshMs))
	{
		ars.registered = false;// refresh
		ars.attempts = 0;
		ars.due = now;
	}

	if (arsQueryReceived)
	{
		arsQueryReceived = false;// the server asks us to register again
		ars.registered = false;
		ars.attempts = 0;
		ars.due = now;
	}

	if (context != ars.seen)
	{
		ars.seen = context;
		ars.seenSince = now;
	}

	if ((now - ars.seenSince) >= ars.settleMs)
	{
		ars.settleMs = ARS_SETTLE_MS;

		if (context != ars.context)
		{
			// Switched off, or to another server: say goodbye to the one we registered with (or tried to: a server
			// that doesn't acknowledge may still be listening). A channel we can't send on (analog, RX only, hotspot)
			// isn't a reason to, the registration still holds when we come back
			if ((ars.context != 0) && (server != ars.server) && (ars.registered || (ars.attempts > 0)))
			{
				ars.deregister = true;
			}

			if ((context != 0) || (server != ars.server))
			{
				ars.context = context;
				ars.registered = false;
				ars.refused = false;
				ars.attempts = 0;
				ars.due = now;
			}
		}
	}

	uint8_t state = dmrDataServiceArsState();

	if (state != ars.shownState)
	{
		ars.shownState = state;
		post(DMR_DATA_EV_ARS_CHANGED, state);
	}

	stats.arsAttempts = ars.attempts;
	stats.arsNextMs = ((ars.context != 0) && !ars.registered && (ars.attempts <= ARS_RETRIES)) ? ((ars.due != 0) ? ars.due : 1)
				: (ars.registered && (ars.refreshMs != 0)) ? ars.registeredAt + ars.refreshMs : 0;

	if (dmrDataServiceIsBusy() || !canTransmit())
	{
		return;
	}

	if (ars.deregister)
	{
		ars.deregister = false;
		arsSend(ars.server, false);
		return;
	}

	if ((ars.context != 0) && (ars.context == context) && !ars.registered && (ars.attempts <= ARS_RETRIES) &&
			((int32_t)(now - ars.due) >= 0) && arsSend(server, true))
	{
		ars.server = server;
		ars.due = now + (ARS_RETRY_FIRST_MS << ars.attempts);
		ars.attempts++;
	}
}

dmrArsState_t dmrDataServiceArsState(void)
{
	if (!CONFIG_DMR_ARS || (settings.arsServer == 0) || passthrough)
	{
		return DMR_ARS_STATE_OFF;
	}
	if (ars.registered)
	{
		return DMR_ARS_STATE_REGISTERED;
	}
	if (ars.refused)
	{
		return DMR_ARS_STATE_REFUSED;
	}
	return (ars.attempts > ARS_RETRIES) ? DMR_ARS_STATE_NO_ANSWER : DMR_ARS_STATE_REGISTERING;
}

// --- LRRP ---

// Motorola LRRP (UDP 4001): a location server (TRBOnet, SmartPTT, ...) asks for a position now, or starts reports
// every n seconds or every n meters (checked every interval, 30 s when it gives none), and stops them. Without a
// position source (settings.hasGps false: a radio without GPS) every answer says "no fix" and no trigger is started
#define LRRP_QUEUE_SIZE				3		// one slot kept free
#define LRRP_TRIGGERS_MAX			2
#define LRRP_MIN_INTERVAL_S			30		// each report is a transmission: a shorter period is stretched
#define LRRP_MAX_INTERVAL_S			86400	// one day: a longer period is capped (its milliseconds fit 32 bits)
#define LRRP_DISTANCE_CHECK_S		30
#define LRRP_FIRST_REPORT_MS		5000	// a new trigger's first report, after its start response

typedef struct
{
	uint32_t src;
	lrrpRequest_t request;
} lrrpPendingRequest_t;
static lrrpPendingRequest_t lrrpQueue[LRRP_QUEUE_SIZE];
static uint8_t lrrpWriteIdx = 0;
static uint8_t lrrpReadIdx = 0;

typedef struct
{
	bool active;
	uint32_t requester;
	uint8_t requestId[LRRP_REQUEST_ID_MAX];
	uint8_t requestIdLength;
	uint8_t wanted;
	uint32_t intervalMs;
	uint32_t distanceMeters;					// 0: periodic only
	uint32_t due;
	uint32_t startedAt;
	bool haveLast;
	dmrDataLocation_t last;					// where the last report was sent from (distance trigger)
} lrrpTrigger_t;
static lrrpTrigger_t lrrpTriggers[LRRP_TRIGGERS_MAX];

static bool havePosition(lrrpPosition_t *position)
{
	memset(position, 0, sizeof(*position));
	return settings.hasGps && (env.ownPosition != NULL) && env.ownPosition(position, now, env.ctx);
}

bool dmrDataServiceOwnPosition(lrrpPosition_t *position)
{
	return havePosition(position);
}

static void lrrpReceived(uint32_t src, const uint8_t *payload, int length)
{
	uint8_t next = (lrrpWriteIdx + 1) % LRRP_QUEUE_SIZE;
	lrrpPendingRequest_t *pending = &lrrpQueue[lrrpWriteIdx];

	if (!CONFIG_DMR_LRRP || !settings.lrrpReply || (next == lrrpReadIdx) || !lrrpDecodeRequest(payload, length, &pending->request))
	{
		return;// off, full (the server asks again), or not a request
	}

	stats.lrrpRequests++;
	pending->src = src;
	lrrpWriteIdx = next;
}

static bool lrrpSend(uint32_t dst, const uint8_t *doc, int length, int preambles, bool noFix)
{
	if (length <= 0)
	{
		return false;
	}

	if (!queueTx(dmrDataBuildUDP(false, dst, channel.ownId, DMR_UDP_PORT_LRRP, DMR_UDP_PORT_LRRP, doc, length,
								 DMR_TYPE_RATE_1_2, preambles, txBursts, DMR_DATA_MAX_BURSTS), TXK_OTHER))
	{
		return false;
	}
	stats.lrrpAnswers++;
	stats.lrrpNoFix += noFix ? 1 : 0;
	return true;
}

static lrrpTrigger_t *lrrpFindTrigger(uint32_t requester, const uint8_t *requestId, uint8_t requestIdLength)
{
	for (int i = 0; i < LRRP_TRIGGERS_MAX; i++)
	{
		lrrpTrigger_t *t = &lrrpTriggers[i];

		if (t->active && (t->requester == requester) && (t->requestIdLength == requestIdLength) &&
				(memcmp(t->requestId, requestId, requestIdLength) == 0))
		{
			return t;
		}
	}

	return NULL;
}

// A request from the queue; false while the service can't send its answer yet
static bool lrrpHandleRequest(const lrrpPendingRequest_t *pending)
{
	const lrrpRequest_t *request = &pending->request;
	uint8_t doc[LRRP_MAX_DOCUMENT];
	lrrpPosition_t position;

	if (dmrDataServiceIsBusy() || !canTransmit())
	{
		return false;
	}

	switch (request->type)
	{
		case LRRP_REQUEST_IMMEDIATE:
			{
				bool have = havePosition(&position);
				bool fix = have && position.location.fixValid;

				lrrpSend(pending->src, doc, lrrpBuildImmediateResponse(request, (have ? &position : NULL), doc),
						 DMR_DATA_SMS_PREAMBLES, !fix);
			}
			break;

		case LRRP_REQUEST_TRIGGERED_START:
			{
				bool usable = (request->triggers & (LRRP_TRIGGER_PERIODIC | LRRP_TRIGGER_DISTANCE)) &&
						((request->intervalSeconds != 0) || (request->distanceMeters != 0));

				if (!settings.hasGps)
				{
					// No position source at all: reports would never come
					lrrpSend(pending->src, doc, lrrpBuildTriggeredStartResponse(request->requestId, request->requestIdLength,
								LRRP_RESULT_NO_FIX, doc), DMR_DATA_SMS_PREAMBLES, true);
					break;
				}
				if (!usable)
				{
					// Emergency or one shot triggers: this radio has no emergency, so they'd never fire
					lrrpSend(pending->src, doc, lrrpBuildTriggeredStartResponse(request->requestId, request->requestIdLength,
								LRRP_RESULT_NOT_UNDERSTOOD, doc), DMR_DATA_SMS_PREAMBLES, false);
					break;
				}

				lrrpTrigger_t *t = lrrpFindTrigger(pending->src, request->requestId, request->requestIdLength);

				if (t == NULL)
				{
					t = &lrrpTriggers[0];// a free slot, else the oldest
					for (int i = 0; i < LRRP_TRIGGERS_MAX; i++)
					{
						if (!lrrpTriggers[i].active)
						{
							t = &lrrpTriggers[i];
							break;
						}
						if ((int32_t)(lrrpTriggers[i].startedAt - t->startedAt) < 0)
						{
							t = &lrrpTriggers[i];
						}
					}
				}

				uint32_t interval = request->intervalSeconds;

				if (interval == 0)
				{
					interval = LRRP_DISTANCE_CHECK_S;
				}
				if (interval < LRRP_MIN_INTERVAL_S)
				{
					interval = LRRP_MIN_INTERVAL_S;
				}
				// The requester picks the period; ours runs in milliseconds
				if (interval > LRRP_MAX_INTERVAL_S)
				{
					interval = LRRP_MAX_INTERVAL_S;
				}

				memset(t, 0, sizeof(*t));
				t->active = true;
				t->requester = pending->src;
				memcpy(t->requestId, request->requestId, request->requestIdLength);
				t->requestIdLength = request->requestIdLength;
				t->wanted = request->wanted;
				t->intervalMs = interval * 1000U;
				t->distanceMeters = (request->triggers & LRRP_TRIGGER_DISTANCE) ? request->distanceMeters : 0;
				t->startedAt = now;
				t->due = now + LRRP_FIRST_REPORT_MS;

				lrrpSend(pending->src, doc, lrrpBuildTriggeredStartResponse(request->requestId, request->requestIdLength, LRRP_RESULT_SUCCESS, doc),
						 DMR_DATA_SMS_PREAMBLES, false);
			}
			break;

		case LRRP_REQUEST_TRIGGERED_STOP:
			{
				lrrpTrigger_t *t = lrrpFindTrigger(pending->src, request->requestId, request->requestIdLength);

				if (t != NULL)
				{
					t->active = false;
				}
				lrrpSend(pending->src, doc, lrrpBuildTriggeredStopResponse(request->requestId, request->requestIdLength, doc),
						 DMR_DATA_SMS_PREAMBLES, false);
			}
			break;

		default:
			break;// protocol requests: not answered
	}

	return true;
}

// noinline: inlined into the service's tick it puts the position and the report document in the radio task's own
// frame, under everything that task calls (the stack check's deepest path)
__attribute__((noinline)) static void lrrpTick(void)
{
	if (!CONFIG_DMR_LRRP || passthrough)
	{
		return;
	}
	if (lrrpReadIdx != lrrpWriteIdx)
	{
		if (lrrpHandleRequest(&lrrpQueue[lrrpReadIdx]))
		{
			lrrpReadIdx = (lrrpReadIdx + 1) % LRRP_QUEUE_SIZE;
		}
		return;// one transmission at a time
	}

	for (int i = 0; i < LRRP_TRIGGERS_MAX; i++)
	{
		lrrpTrigger_t *t = &lrrpTriggers[i];
		lrrpPosition_t position;

		if (!t->active || ((int32_t)(now - t->due) < 0))
		{
			continue;
		}

		if (dmrDataServiceIsBusy() || !canTransmit())
		{
			return;// when the channel is free again
		}

		t->due = now + t->intervalMs;

		if (!havePosition(&position))
		{
			continue;// no position at all: nothing to report
		}

		if ((t->distanceMeters != 0) && t->haveLast && position.location.fixValid &&
				(lrrpDistanceMeters(&t->last, &position.location) < t->distanceMeters))
		{
			continue;// hasn't moved far enough
		}

		uint8_t doc[LRRP_MAX_DOCUMENT];

		if (lrrpSend(t->requester, doc, lrrpBuildTriggeredReport(t->requestId, t->requestIdLength, t->wanted, &position, doc),
					 DMR_DATA_SMS_PREAMBLES, !position.location.fixValid))
		{
			if (position.location.fixValid)
			{
				t->last = position.location;
				t->haveLast = true;
			}
		}
		return;
	}
}

int dmrDataServiceLrrpTriggerCount(void)
{
	int n = 0;

	for (int i = 0; i < LRRP_TRIGGERS_MAX; i++)
	{
		n += lrrpTriggers[i].active ? 1 : 0;
	}
	return n;
}

uint32_t dmrDataServiceLocationNeededInMs(void)
{
	uint32_t soonest = UINT32_MAX;

	if (lrrpReadIdx != lrrpWriteIdx)
	{
		return 0;
	}
	for (int i = 0; i < LRRP_TRIGGERS_MAX; i++)
	{
		if (lrrpTriggers[i].active)
		{
			int32_t in = (int32_t)(lrrpTriggers[i].due - now);
			uint32_t ms = (in <= 0) ? 0 : (uint32_t)in;

			if (ms < soonest)
			{
				soonest = ms;
			}
		}
	}
	return soonest;
}

// --- Power off ---

// The radio is being switched off: deregister from the ARS server if registered, or tried to. True while the
// deregistration still has to go out; the caller gives up on it after a while (3 s, gotcha 7.4)
bool dmrDataServicePowerOff(void)
{
	if (!CONFIG_DMR_ARS || passthrough)
	{
		return false;// passthrough: the PC owns the registration
	}
	if (ars.powerOff == ARS_POWER_OFF_NONE)
	{
		if (!(ars.deregister || ((ars.context != 0) && (ars.registered || (ars.attempts > 0)))) || !canTransmit())
		{
			ars.powerOff = ARS_POWER_OFF_DONE;
			return false;
		}

		if (dmrDataServiceIsBusy())
		{
			return true;// after what's already on its way
		}

		ars.deregister = false;
		ars.powerOff = arsSend(ars.server, false) ? ARS_POWER_OFF_SENDING : ARS_POWER_OFF_DONE;
	}

	return (ars.powerOff == ARS_POWER_OFF_SENDING) && dmrDataServiceIsBusy();
}

// Switched back on before the power off finished: register again if we deregistered
void dmrDataServicePowerOffCanceled(void)
{
	if (ars.powerOff == ARS_POWER_OFF_SENDING)
	{
		ars.context = 0;
	}
	ars.powerOff = ARS_POWER_OFF_NONE;
}

// --- Tick ---

static void takeMailbox(void)
{
	bool smsReq = false, sigReq = false, setReq = false;
	uint32_t smsDst = 0, sigDst = 0;
	bool smsGroup = false, smsAck = false;
	uint8_t smsFormat = DMR_SMS_FORMAT_DEFAULT;
	uint8_t sigKind = 0;
	static char text[sizeof(mailbox.smsText)];
	dmrDataSettings_t newSettings;

	lock();
	if (mailbox.smsPending)
	{
		smsReq = true;
		smsDst = mailbox.smsDst;
		smsGroup = mailbox.smsGroup;
		smsAck = mailbox.smsAck;
		smsFormat = mailbox.smsFormat;
		memcpy(text, mailbox.smsText, sizeof(text));
		mailbox.smsPending = false;
	}
	if (mailbox.sigPending)
	{
		sigReq = true;
		sigKind = mailbox.sigKind;
		sigDst = mailbox.sigDst;
		mailbox.sigPending = false;
	}
	if (mailbox.settingsPending)
	{
		setReq = true;
		newSettings = mailbox.settings;
		mailbox.settingsPending = false;
	}
	unlock();

	if (setReq)
	{
		dmrDataServiceSetSettings(&newSettings);
	}
	if (smsReq && !dmrDataServiceSendSMSFormat(smsGroup, smsDst, text, smsAck, smsFormat) && (sms.state != DMR_REQ_FAILED))
	{
		post(DMR_DATA_EV_SMS_FAILED, smsDst);// another one still running
	}
	if (sigReq && !signalStart(sigKind, sigDst) && (sig.state != DMR_REQ_FAILED))
	{
		post((sigKind == DMR_DATA_EV_CALL_ALERT_ACKED) ? DMR_DATA_EV_CALL_ALERT_FAILED : DMR_DATA_EV_RADIO_CHECK_FAILED, sigDst);
	}
}

static void txGiveUp(void)
{
	stats.txGaveUp++;
	switch (txKind)
	{
		case TXK_SMS:
			smsTxDone(false);
			break;
		case TXK_SIGNAL:
			signalTxHold = SIGNAL_NO_HOLD;
			signalTxDone(false);
			break;
		case TXK_EMERGENCY:
			emergencyTxDone(false);
			break;
		case TXK_IP:
			ipFinish(DMR_REQ_FAILED);
			break;
#if DMR_DATA_UDP_API
		case TXK_UDP:
			udpTxDone(false);
			break;
#endif
		default:
			break;
	}
}

void dmrDataServiceTick(uint32_t nowMs, const dmrDataChannel_t *ch)
{
	now = nowMs;
	if (txEndStamp)
	{
		txEndStamp = false;
		txEnded = true;
		txEndedAt = now;
		if (CONFIG_DMR_SIGNALING && (signalTxHold != SIGNAL_NO_HOLD))
		{
			signalHolds[signalTxHold].lastTx = now;
			if (!txPending || (txKind != TXK_SIGNAL))
			{
				signalTxHold = SIGNAL_NO_HOLD;
			}
		}
	}
	if (ch != NULL)
	{
		channel = *ch;
	}
	dmrDataSetPrivacy(&channel.privacy);

	takeMailbox();

	while (csbkAnswerCount != 0)
	{
		uint32_t age = now - csbkAnswerAt[0];
		bool expired = age > REPLY_TIMEOUT_MS;// the caller has given up

		if (!expired)
		{
			if (dmrDataServiceIsBusy() || !canTransmit())
			{
				break;
			}
			dmrDataBuildCSBK(csbkAnswers[0], &txBursts[0]);
			queueReply(1);
			txPendingSince = now - age;
			stats.csbkAnswersSent++;
		}
		if (--csbkAnswerCount != 0)
		{
			memcpy(csbkAnswers[0], csbkAnswers[1], sizeof(csbkAnswers[0]));
			csbkAnswerAt[0] = csbkAnswerAt[1];
		}
	}

	// The next queued reply, once the last one's TMS ACK has gone
	while (!tmsAckPending && (replyReadIdx != replyWriteIdx) && !dmrDataServiceIsBusy() && canTransmit())
	{
		pendingReply_t reply = replyQueue[replyReadIdx];

		replyReadIdx = (replyReadIdx + 1) % REPLY_QUEUE_SIZE;

		if ((now - reply.queuedAt) > REPLY_QUEUE_MAX_AGE_MS)
		{
			continue;
		}

		if (reply.tms)
		{
			tmsAckPending = true;
#if CONFIG_DMR_TMS
			tmsAckDst = reply.dst;
			tmsAckSeq = reply.tmsSeq;
			tmsAckAfterResponse = (reply.response != 0);
#endif
		}
		if (reply.response != 0)
		{
			queueReply(dmrDataBuildResponse(reply.sap, reply.dst, channel.ownId, reply.response, reply.sack ? reply.flags : NULL,
											txBursts));
			stats.responsesSent++;
		}
		break;
	}

#if CONFIG_DMR_TMS
	// After the response has gone (the service is busy until then) and TMS_ACK_GAP_MS more, with the preambles of a
	// text (BrandMeister didn't react to one with 2)
	if (tmsAckPending && !dmrDataServiceIsBusy() && canTransmit() &&
			(!tmsAckAfterResponse || !txEnded || ((now - txEndedAt) >= TMS_ACK_GAP_MS)))
	{
		tmsAckPending = false;
		stats.tmsAcksSent++;
		// As confirmed data, as a MOTOTRBO radio sends it (BrandMeister didn't react to the unconfirmed one); the
		// header compressed only when the UDP compression setting covers TMS's port
		if ((settings.ipConfirmed != DMR_IPC_OFF) && (ipx.state == IPX_IDLE))
		{
			ipStartOwn(tmsAckDst, tmsAckL4, dmrDataTMSAckUDP(tmsAckSeq, tmsAckL4),
					   dmrDataUdpCompress(DMR_UDP_PORT_TMS, DMR_UDP_PORT_TMS));
			ipx.tmsAck = true;
			ipTransmit();
		}
		else
		{
			queueReply(dmrDataBuildTMSAck(tmsAckDst, channel.ownId, tmsAckSeq, DMR_DATA_TX_PREAMBLES, txBursts,
										  DMR_DATA_MAX_BURSTS));
		}
	}
#endif

	emergencyTick();// ahead of the user's other requests and the automatic traffic
	signalTick();
	smsTick();
	ipTick();
#if DMR_DATA_UDP_API
	udpTick();// after the replies and the user's own requests: nothing about it is urgent
#endif
	arsTick();
	lrrpTick();
	// Confirmed data to us whose last blocks never came (lost bursts): what is missing is asked for
	if (dmrDataRxConfirmedActive() && ((now - lastBlockWindow) > CNF_RX_STALL_MS))
	{
		rxResult(dmrDataRxConfirmedEnd());
	}

	if (txPending && !txRunning)
	{
		// Building the IP list does not restart the channel access timer.
		bool ipExpired = (txKind == TXK_IP) && ((now - ipx.since) >= IP_QUEUE_TIMEOUT_MS);
		// Replies go at once: the sender waits for them, and they follow its packet, not ours
		bool guarded = !txIsReply && txEnded && ((now - txEndedAt) < txGuardMs);
		bool clear = !ipExpired && !guarded && canTransmit() && (env.channelClear == NULL || env.channelClear(now, env.ctx));

		if (guarded && !txGuardCounted)
		{
			txGuardCounted = true;
			stats.txGuarded++;
		}

		bool started = false;
		if (clear && (env.txStart != NULL))
		{
			// The modem may complete a refused start synchronously through TxDone.
			txRunning = true;
			started = env.txStart(txBursts, txBurstCount, env.ctx);
			if (!started)
			{
				txRunning = false;
			}
		}
		if (started)
		{
			txPending = false;
			if ((txKind == TXK_IP) && ipx.confirmed)
			{
				// Reserve the next N(S) even if the ACK is lost. Retries keep ipx.ns.
				nsSet(ipx.dst, ipx.ns + 1);
				ipx.aired = true;
			}
			if (CONFIG_DMR_SIGNALING && txIsReply && txBurstCount == 1 && txBursts[0].dataType == DMR_TYPE_CSBK)
			{
				uint32_t dst;
				uint8_t kind = signalReplyKind(txBursts[0].payload, &dst);

				if (kind != 0)
				{
					sig.lastReplyKind = kind;
					sig.lastReplyDst = dst;
					sig.lastReplyAt = now;
					sig.replySent |= ((sig.state == DMR_REQ_QUEUED) || (sig.state == DMR_REQ_SENDING)) &&
								 kind == sig.kind && dst == sig.dst;
				}
			}
			stats.txLists++;
			stats.txLastKind = txKind;
			stats.txLastMs = (now != 0) ? now : 1;
			if (txKind == TXK_ARS)
			{
				stats.arsLastMs = stats.txLastMs;
			}
		}
		else if (ipExpired || ((now - txPendingSince) > (txIsReply ? REPLY_TIMEOUT_MS : START_TIMEOUT_MS)))
		{
			txPending = false;
			txGiveUp();
		}
	}
}

void dmrDataServiceTxDone(uint8_t err)
{
	if (!txRunning)
	{
		return;
	}
	txRunning = false;
	txEndStamp = true;
	stats.txLastError = err;
	if (err == 0)
	{
		stats.txOk++;
	}
	else
	{
		stats.txFailed++;
	}
	switch (txKind)
	{
		case TXK_SMS:
			smsTxDone(err == 0);
			break;
		case TXK_SIGNAL:
			signalTxDone(err == 0);
			break;
		case TXK_EMERGENCY:
			emergencyTxDone(err == 0);
			break;
		case TXK_IP:
			ipTxDone(err == 0);
			break;
#if DMR_DATA_UDP_API
		case TXK_UDP:
			udpTxDone(err == 0);
			break;
#endif
		default:
			break;
	}
}

// --- RX ---

static bool isForUs(const dmrDataPacket_t *packet)
{
	if (packet->src == channel.ownId)
	{
		return false;// our own transmission, repeated back
	}

	if (!packet->group)
	{
		return (packet->dst == channel.ownId);
	}

	if ((packet->dst == DMR_ID_ALL_CALL) || ((channel.talkGroup != 0) && (packet->dst == channel.talkGroup)))
	{
		return true;
	}

	return (env.inRxGroup != NULL) && env.inRxGroup(packet->dst, env.ctx);
}

static void queueReplyEntry(const pendingReply_t *reply)
{
	uint8_t next = (replyWriteIdx + 1) % REPLY_QUEUE_SIZE;

	if (next != replyReadIdx)// full: the sender will retry
	{
		replyQueue[replyWriteIdx] = *reply;
		replyWriteIdx = next;
	}
}

static void handlePacket(const dmrDataPacket_t *packet);

// What the receiver made of a confirmed packet: a selective ACK for bad or lost blocks, a NACK for a CRC-32 failure
// with good blocks (TS 102 361-3 5.4.2.2), when it is to us and asks for a response
static void rxResult(dmrDataRxResult_t result)
{
	const dmrDataPacket_t *p = &dmrDataRxPacket;

	if (result == DMR_DATA_RX_PACKET)
	{
		handlePacket(p);
		return;
	}
	if ((result != DMR_DATA_RX_RETRY) && (result != DMR_DATA_RX_NACK))
	{
		stats.rxCrcErrors += (result == DMR_DATA_RX_ERROR) ? 1 : 0;
		return;
	}
	stats.rxCrcErrors++;
	if (!isForUs(p) || p->group || !p->responseRequested)
	{
		return;
	}
	pendingReply_t reply = { .queuedAt = now, .dst = p->src, .sap = p->sap };

	if (result == DMR_DATA_RX_RETRY)
	{
		reply.response = DMR_RESPONSE_SACK(p->sendSeq);
		reply.sack = true;
		dmrDataRxRetryFlags(reply.flags);
		stats.rxSacksSent++;
	}
	else
	{
		reply.response = DMR_RESPONSE_NACK_CRC(p->sendSeq);
		stats.rxNacksSent++;
	}
	queueReplyEntry(&reply);
}

// A received message into the inbox (replacing the oldest when full), announced
static void inboxStore(uint32_t src, uint32_t dst, bool group, uint8_t seq, uint8_t format, const char *text)
{
	lock();
	uint8_t next = (inboxUsed == 0) ? 0 : ((inboxNewest + 1) % DMR_DATA_INBOX_SIZE);
	dmrDataMessage_t *message = &inbox[next];
	if (++lastInboxId > DMR_DATA_INBOX_ID_MAX)
		lastInboxId = 1;
	message->inboxId = lastInboxId;
	message->src = src;
	message->dst = dst;
	message->group = group;
	message->seq = seq;
	message->receivedAt = now;
	message->unread = true;
	message->format = format;
	strncpy(message->text, text, sizeof(message->text) - 1);
	message->text[sizeof(message->text) - 1] = '\0';
	inboxNewest = next;
	if (inboxUsed < DMR_DATA_INBOX_SIZE)
	{
		inboxUsed++;
	}
	unlock();
	stats.smsReceived++;
	post(DMR_DATA_EV_SMS_RECEIVED, src);
}

static void handlePacket(const dmrDataPacket_t *packet)
{
	dmrDataUDP_t udp;
	dmrDataTMS_t tms;
	bool isUDP = dmrDataGetUDP(packet, &udp);
	bool forUs = isForUs(packet);
	bool confirmed = (packet->dpf == DMR_DPF_CONFIRMED) && !packet->group;

	stats.rxPackets++;
	// Confirmed data to us must be acknowledged, whatever it carries, or the sender keeps retrying
	pendingReply_t reply = {
			.queuedAt = now,
			.dst = packet->src,
			.response = (confirmed && packet->responseRequested) ? DMR_RESPONSE_ACK(packet->sendSeq) : 0,
			.sap = packet->sap };

	// The same packet again (our ACK was lost): ACKed again, not passed on twice
	if (forUs && confirmed && rxDuplicate(packet))
	{
		stats.rxConfirmedDuplicates++;
		queueReplyEntry(&reply);
		return;
	}
	// Encrypted with a scheme or key we don't have: nothing in it can be read. Confirmed data is still acknowledged
	// (its CRCs passed, the sender would retry), as a radio without the key does
	if (packet->privacy.encrypted && !packet->decrypted)
	{
		stats.rxPrivacyDropped++;
		if (forUs && (reply.response != 0))
		{
			queueReplyEntry(&reply);
		}
		return;
	}
	stats.rxPrivacy += packet->decrypted ? 1 : 0;
	if (env.packet)
	{
		env.packet(packet, env.ctx);
	}

	// A position as an NMEA sentence (DMR APRS from other makes' radios) for the station list, whoever it is addressed
	// to: usually the APRS gateway's ID, as FM APRS hears every station. Only this hook sees a packet not for us.
	// Both ports, not appPort: 10110 isn't one of the well known ports appPort picks, and the radios send from it too.
	// A compressed header names its destination network: only DAID 0 (radio) or 2 (group) is the ID's own, 1 (USB
	// network, TS 102 361-3 7.2.4.2) a host behind it (dmrDataGetUDP gives a radio's 13.x.y.z then, but a talkgroup's
	// 225.x.y.z whatever the DAID)
	uint8_t daid = (isUDP && (packet->sap == DMR_SAP_UDPIP_COMPRESSION)) ? (packet->data[2] & 0x0F) : 0;
	if (isUDP && (udp.dstPort == DMR_UDP_PORT_NMEA) && (udp.srcPort == DMR_UDP_PORT_NMEA) &&
			((daid == 0) || (daid == 2)) && dmrDataIpIsId(udp.dstIp, packet->group, packet->dst) &&
			(packet->src != channel.ownId) &&
			!(CONFIG_DMR_CONTROL_STATION && passthrough) && (env.position != NULL))
	{
		env.position(packet->src, udp.payload, udp.length, now, env.ctx);
	}

	if (!forUs)
	{
		return;
	}
	stats.rxForUs++;

	if (packet->dpf == DMR_DPF_CONFIRMED)
	{
		stats.rxConfirmed++;
	}
	// The answer to our confirmed IP packet
	if ((packet->dpf == DMR_DPF_RESPONSE) && !packet->group)
	{
		if (ipResponse(packet))
		{
			return;
		}
		// Kept for the debug link: a response we didn't take shows why (an ACK on air that never ended a try)
		stats.ipCnfOther++;
		stats.ipCnfOtherLast = packet->response | ((uint32_t)(packet->sap & 0x0F) << 8) | ((uint32_t)(ipx.sap & 0x0F) << 12) |
								((uint32_t)(ipx.ns & 0x07) << 16) | ((packet->src == ipx.dst) ? (1UL << 19) : 0) |
								((uint32_t)(ipx.state & 0x03) << 20) | (ipx.confirmed ? (1UL << 22) : 0);
	}

	// Control station passthrough: what has an IP header belongs to the PC, which got it through env.packet; only the
	// link layer (the response above) and the ACK of our own message, which sends nothing, are looked at here
	bool toPc = CONFIG_DMR_CONTROL_STATION && passthrough &&
			((packet->sap == DMR_SAP_IP) || (packet->sap == DMR_SAP_UDPIP_COMPRESSION));

	stats.ptYielded += toPc ? 1 : 0;

	// UDP whose IP destination isn't the address of the ID it came to (we are the DMR destination of a packet for an
	// off-net host: the gateway) is the PC's, through env.packet, never the radio's own TMS, ARS, LRRP or text
	if (isUDP && !dmrDataIpIsId(udp.dstIp, packet->group, packet->dst))
	{
		isUDP = false;
	}

#if CONFIG_ZONE_SHARE
	// A zone offered to us, or our directory request's answer (docs/spec/zone-share.md)
	if (!toPc && isUDP && (udp.dstPort == ZS_PORT))
	{
		dmrDataServiceZoneShareRx(packet->src, packet->group, udp.payload, udp.length);
	}
#endif

	// The presence server's answer to our registration, or its request for one
	if (CONFIG_DMR_ARS && !toPc && isUDP && (udp.appPort == DMR_UDP_PORT_ARS) && !packet->group && (packet->src == ars.server) && (ars.server != 0))
	{
		switch (dmrDataDecodeARS(udp.payload, udp.length))
		{
			case DMR_ARS_RESPONSE:
				{
					bool accepted;
					uint16_t refreshMinutes;

					if (dmrDataDecodeARSResponse(udp.payload, udp.length, &accepted, &refreshMinutes))
					{
						stats.arsAcks++;
						if (accepted)
						{
							arsAckRefreshMinutes = refreshMinutes;
							arsAckReceived = true;
						}
						else
						{
							arsNakReceived = true;
						}
					}
				}
				break;
			case DMR_ARS_QUERY:
				arsQueryReceived = true;
				break;
			default:
				break;
		}
	}

	if (CONFIG_DMR_LRRP && !toPc && isUDP && (udp.appPort == DMR_UDP_PORT_LRRP) && !packet->group)
	{
		lrrpReceived(packet->src, udp.payload, udp.length);
	}

	// Motorola TMS: without CONFIG_DMR_TMS not decoded, so neither ACKed nor kept (the gateway still forwards it, and
	// confirmed data still gets its ETSI response above)
#if CONFIG_DMR_TMS
	bool isTMS = CONFIG_DMR_SMS && isUDP && (udp.appPort == DMR_UDP_PORT_TMS) && dmrDataDecodeTMS(udp.payload, udp.length, &tms);
#else
	bool isTMS = false;
#endif
	uint8_t format = DMR_SMS_FORMAT_TMS;

	if (toPc && !(isTMS && tms.isAck))
	{
		isTMS = false;// not ours to keep or to ACK (an ACK of our own message is still noted below)
	}

	// The ETSI response to our ETSI message
	if (CONFIG_DMR_SMS && (packet->dpf == DMR_DPF_RESPONSE) && !packet->group && (sms.state == DMR_REQ_SENDING) && sms.ack &&
			(sms.format == DMR_SMS_FORMAT_ETSI) && (packet->src == sms.dst) && DMR_RESPONSE_IS_ACK(packet->response))
	{
		stats.etsiResponsesReceived++;
		stats.smsAcked++;
		smsFinish(DMR_REQ_OK);
		return;
	}

	// ETSI IP text (TS 102 361-3 5.7.1, UDP 5016): into the inbox; no acknowledgment of its own (confirmed data got
	// its response above)
	if (CONFIG_DMR_SMS && !toPc && !isTMS && isUDP && (udp.dstPort == DMR_UDP_PORT_ETSI_TEXT) &&
			dmrDataDecodeIPText(udp.payload, udp.length, tms.text, sizeof(tms.text)))
	{
		isTMS = true;
		format = DMR_SMS_FORMAT_ETSI_IP;
		tms.isAck = false;
		tms.ackRequested = false;
		tms.seq = 0;
	}

	// ETSI short data text (defined short data, UDT text): into the same inbox; the sender's response request (A) is
	// answered with an ETSI ACK
	if (CONFIG_DMR_SMS && !isTMS && ((packet->dpf == DMR_DPF_DEFINED_SHORT) || (packet->dpf == DMR_DPF_UDT)) &&
			dmrDataDecodeEtsiText(packet, tms.text, sizeof(tms.text)))
	{
		isTMS = true;
		format = DMR_SMS_FORMAT_ETSI;
		tms.isAck = false;
		tms.ackRequested = false;
		tms.seq = 0;
		reply.response = (packet->responseRequested && !packet->group) ? DMR_RESPONSE_ACK(0) : 0;
		reply.sap = packet->sap;
	}

	// The ACK of our own message
	if (isTMS && tms.isAck && !packet->group && (sms.state == DMR_REQ_SENDING) && sms.ack &&
			(packet->src == sms.dst) && ((tms.seq & 0x1F) == sms.seq))
	{
		stats.smsAcked++;
		if (ipx.sms)
		{
			ipDelivered();// its link ACK lost: the TMS ACK shows it arrived
		}
		smsFinish(DMR_REQ_OK);
	}
	isTMS = isTMS && !tms.isAck;

	if (isTMS && tms.ackRequested && !packet->group)
	{
		reply.tms = true;
		reply.tmsSeq = tms.seq;
	}

	if ((reply.response != 0) || reply.tms)
	{
		queueReplyEntry(&reply);
	}

	if (!isTMS)
	{
		return;
	}

	// A sender that missed our ACK sends the message again: ACKed again above, but kept (and announced) once. The
	// sequence number isn't compared: BrandMeister resends an unacknowledged text with a new one (gotcha 5.8)
	for (int i = 0; i < inboxUsed; i++)
	{
		const dmrDataMessage_t *m = dmrDataServiceMessage(i);

		if ((m->src == packet->src) && (m->dst == packet->dst) && (m->group == packet->group) &&
				(m->format == format) &&
				((now - m->receivedAt) < DUPLICATE_MESSAGE_MS) && (strcmp(m->text, tms.text) == 0))
		{
			stats.smsDuplicates++;
			return;
		}
	}

	inboxStore(packet->src, packet->dst, packet->group, tms.seq, format, tms.text);
	stats.etsiSmsReceived += (format == DMR_SMS_FORMAT_ETSI) ? 1 : 0;
	stats.ipTextReceived += (format == DMR_SMS_FORMAT_ETSI_IP) ? 1 : 0;
}

void dmrDataServiceInboxAdd(uint32_t src, uint32_t dst, bool group, const char *text)
{
	if (CONFIG_DMR_SMS && (text[0] != '\0'))
	{
		inboxStore(src, dst, group, 0, DMR_SMS_FORMAT_T3_UDT, text);
	}
}

static bool groupIsOurs(uint32_t tg)
{
	return (tg == 0xFFFFFFu) || // all call
			((channel.talkGroup != 0) && (tg == channel.talkGroup)) ||
			((env.inRxGroup != NULL) && env.inRxGroup(tg, env.ctx));
}

// An emergency alarm heard (docs/spec/dmr-emergency.md 2): to us, or to a group we listen to, it alerts the user
static void handleEmergencyAlarm(const uint8_t *csbk)
{
	uint32_t target = getId(&csbk[4]);
	uint32_t source = getId(&csbk[7]);
	bool group = (csbk[2] & 0x80) == 0;

	if (((csbk[1] != DMR_FID_ETSI) && (csbk[1] != DMR_FID_MOTOROLA)) || (source == channel.ownId) || (source == 0))
	{
		return;// another manufacturer's opcode 0x27, or our own alarm repeated back
	}
	stats.emergencyAlarmsHeard++;
	if (group ? !groupIsOurs(target) : (target != channel.ownId))
	{
		return;
	}
	stats.emergencyAlarmsReceived++;
	post(DMR_DATA_EV_EMERGENCY_ALARM, source);
#if CONFIG_DMR_EMERGENCY
	dmr_emergency_heard(DMR_EMERGENCY_ALERT_ALARM, source, target, group, now);
#endif
}

// Our call alert or radio check of the kind is running: sent and waiting, or a retry held back by a busy channel (the
// busy channel may be the answer to the try before)
static bool signalRunning(uint8_t kind)
{
	return (sig.kind == kind) && ((sig.state == DMR_REQ_SENDING) || ((sig.state == DMR_REQ_QUEUED) && (sig.tries > 0)));
}

static void queueCsbkAnswer(const dmrBurst_t *answer)
{
	// A request repeated before its answer went out gets one answer, its time from the last one heard
	if (txPending && txIsReply && (txBursts[0].dataType == DMR_TYPE_CSBK) &&
			(memcmp(txBursts[0].payload, answer->payload, sizeof(csbkAnswers[0])) == 0))
	{
		txPendingSince = now;
		return;
	}
	for (int i = 0; i < csbkAnswerCount; i++)
	{
		if (memcmp(csbkAnswers[i], answer->payload, sizeof(csbkAnswers[0])) == 0)
		{
			csbkAnswerAt[i] = now;
			return;
		}
	}
	if (csbkAnswerCount < sizeof(csbkAnswers) / sizeof(csbkAnswers[0]))
	{
		csbkAnswerAt[csbkAnswerCount] = now;
		memcpy(csbkAnswers[csbkAnswerCount++], answer->payload, sizeof(csbkAnswers[0]));
	}
}

// A radio check to us (dmrDataRadioCheckKind): the answer to ours, or a request (answered when the setting allows). An
// answer from anyone else, or after the check ended, is dropped
static void handleRadioCheck(const uint8_t *csbk)
{
	uint32_t peer = 0;
	uint8_t kind = dmrDataRadioCheckKind(csbk, channel.ownId, &peer);
	dmrBurst_t answer;

	if (kind == DMR_RC_ANSWER)
	{
		if (signalRunning(DMR_DATA_EV_RADIO_CHECK_OK) && (peer == sig.dst))
		{
			stats.radioChecksAnswered++;
			signalFinish(true);
		}
		return;
	}
	if ((kind != DMR_RC_REQUEST) || (dmrDataBuildCSBKAnswer(csbk, channel.ownId, &answer) == 0))
	{
		return;
	}
	stats.radioChecksReceived++;
	if (!settings.radioCheckReply)
	{
		return;
	}
	post(DMR_DATA_EV_RADIO_CHECK_ANSWERED, peer);
	queueCsbkAnswer(&answer);
}

// Call alert and radio check: answers to ours, and requests to us (answered, a call alert rings); emergency alarms
static void handleCSBK(const uint8_t *csbk)
{
	uint8_t opcode = csbk[0] & 0x3F;
	uint32_t target = getId(&csbk[4]);
	uint32_t source = getId(&csbk[7]);

	if (CONFIG_DMR_EMERGENCY && (opcode == DMR_CSBKO_EMERGENCY_ALARM))
	{
		handleEmergencyAlarm(csbk);
		return;
	}
	if (!CONFIG_DMR_SIGNALING || (sig.replySent && signalReplyCanEcho(csbk)))
	{
		return;
	}
	if (opcode == DMR_CSBKO_RADIO_CHECK)
	{
		handleRadioCheck(csbk);
		return;
	}

	// The ack's IDs are the other way round from the alert: to the caller (us) from the alerted radio. One with the
	// alert's order counts too unless it could be our own reply.
	if (signalRunning(DMR_DATA_EV_CALL_ALERT_ACKED) && (opcode == DMR_CSBKO_CALL_ALERT_ACK) &&
			(((source == channel.ownId) && (target == sig.dst)) || ((target == channel.ownId) && (source == sig.dst))))
	{
		stats.callAlertsAcked++;
		signalFinish(true);
		return;
	}

	dmrBurst_t answer;

	if ((opcode != DMR_CSBKO_CALL_ALERT) || (channel.ownId == 0) ||
			(dmrDataBuildCSBKAnswer(csbk, channel.ownId, &answer) == 0))
	{
		return;
	}

	stats.callAlertsReceived++;
	if ((source != lastCallAlertSrc) || ((now - lastCallAlertTime) > CALL_ALERT_REPEAT_MS))
	{
		post(DMR_DATA_EV_CALL_ALERT, source);
	}
	lastCallAlertSrc = source;
	lastCallAlertTime = now;
	if (!settings.callAlertAck)
	{
		return;
	}

	queueCsbkAnswer(&answer);
}

void dmrDataServiceRxBurst(const dmrBurst_t *burst, uint32_t nowMs)
{
	now = nowMs;
	stats.rxBursts++;

	bool block = (burst->dataType == DMR_TYPE_RATE_1_2) || (burst->dataType == DMR_TYPE_RATE_3_4) || (burst->dataType == DMR_TYPE_RATE_1);

	if (block)
	{
		stats.rxBlocks++;
		if (!blockWindowValid || ((now - lastBlockWindow) > BLOCK_WINDOW_MS))
		{
			stats.rxBlocksStale++;
			dmrDataRxReset();
			return;// noise decodes as data blocks
		}
	}
	else if ((burst->dataType == DMR_TYPE_CSBK) || (burst->dataType == DMR_TYPE_DATA_HEADER))
	{
		// The receiver checks the CRC itself (dmr-modem.md 2.2: headers and CSBKs with a bad one are dropped); the
		// modem's flag is only compared with it, for the bench
		bool ok = dmrDataCheckCRC16(burst->payload, (burst->dataType == DMR_TYPE_CSBK) ? 0xA5 : 0xCC);
		bool flagOk = (burst->flags & DMR_BURST_FLAG_RX_CRC_ERROR) == 0;

		stats.rxCrcFlagMismatch += (ok != flagOk) ? 1 : 0;
		if (!ok)
		{
			stats.rxCrcErrors++;
			return;
		}
		if (burst->dataType == DMR_TYPE_CSBK)
		{
			stats.rxCsbk++;
		}
		else
		{
			stats.rxHeaders++;
		}
	}
	lastBlockWindow = now;
	blockWindowValid = true;

	dmrDataRxResult_t r = dmrDataRxBurst(burst);

	switch (r)
	{
		case DMR_DATA_RX_PACKET:
			handlePacket(&dmrDataRxPacket);
			break;
		case DMR_DATA_RX_CSBK:
			handleCSBK(burst->payload);
			break;
		case DMR_DATA_RX_ERROR:
			if (block)
			{
				stats.rxCrcErrors++;// the packet's CRC-32 (headers were counted above)
			}
			break;
		case DMR_DATA_RX_RETRY:
		case DMR_DATA_RX_NACK:
			rxResult(r);
			break;
		default:
			break;
	}
}

// --- The rest of the host's API ---

void dmrDataServiceInit(const dmrDataEnv_t *e)
{
	memset(&env, 0, sizeof(env));
	if (e != NULL)
	{
		env = *e;
	}
	ipConfirmedRate = env.noRate34 ? DMR_TYPE_RATE_1_2 : IP_CONFIRMED_RATE;
	txEnded = false;
	txEndStamp = false;
	dmrDataRxReset();
}

void dmrDataServiceSetSettings(const dmrDataSettings_t *s)
{
	settings = *s;
	dmrDataSetUdpCompression(settings.udpCompress);
}

void dmrDataServiceGetSettings(dmrDataSettings_t *s)
{
	*s = settings;
}

void dmrDataServiceSetPassthrough(bool on)
{
	on = on && CONFIG_DMR_CONTROL_STATION;
	if (on && !passthrough)
	{
		// Location requests and triggers belong to the PC from now on: nothing queued is answered later
		lrrpReadIdx = lrrpWriteIdx;
		memset(lrrpTriggers, 0, sizeof(lrrpTriggers));
	}
	passthrough = on;
}

bool dmrDataServicePassthrough(void)
{
	return passthrough;
}

void dmrDataServiceLock(void)
{
	lock();
}

void dmrDataServiceUnlock(void)
{
	unlock();
}

void dmrDataServicePostEvent(uint8_t kind, uint32_t id)
{
	post(kind, id);
}

void dmrDataServiceSetLock(void (*l)(void), void (*u)(void))
{
	lockFn = l;
	unlockFn = u;
}

int dmrDataServiceMessageCount(void)
{
	return inboxUsed;
}

const dmrDataMessage_t *dmrDataServiceMessage(int index)
{
	if ((index < 0) || (index >= inboxUsed))
	{
		return NULL;
	}

	return &inbox[(inboxNewest + DMR_DATA_INBOX_SIZE - index) % DMR_DATA_INBOX_SIZE];
}

void dmrDataServiceGetStats(dmrDataStats_t *out)
{
	*out = stats;
}

void dmrDataServiceResetStats(void)
{
	// Not the timing: a reset before a test mustn't hide when the radio last sent on its own. Field by field, not a
	// copy of the struct: this runs on the host link's task, whose stack is tight
	uint8_t kind = stats.txLastKind, attempts = stats.arsAttempts;
	uint32_t txMs = stats.txLastMs, arsMs = stats.arsLastMs, nextMs = stats.arsNextMs;

	memset(&stats, 0, sizeof(stats));
	stats.txLastKind = kind;
	stats.txLastMs = txMs;
	stats.arsLastMs = arsMs;
	stats.arsNextMs = nextMs;
	stats.arsAttempts = attempts;
}

const char *dmrDataServiceTxKindName(uint8_t kind)
{
	return (kind < TXK_COUNT) ? txKindNames[kind] : "?";
}

const char *dmrDataServiceTxStartingName(void)
{
	return dmrDataServiceTxKindName(txKind);
}

// --- dmr_data_api.h: any task ---

int sms_inbox_count(void)
{
	return inboxUsed;
}

int sms_inbox_unread(void)
{
	int n = 0;

	lock();
	for (int i = 0; i < inboxUsed; i++)
	{
		n += dmrDataServiceMessage(i)->unread ? 1 : 0;
	}
	unlock();
	return n;
}

bool sms_inbox_get(int i, dmrDataMessage_t *out)
{
	lock();
	const dmrDataMessage_t *m = dmrDataServiceMessage(i);

	if (m != NULL)
	{
		*out = *m;
	}
	unlock();
	return m != NULL;
}

void sms_inbox_mark_read(int i)
{
	lock();
	dmrDataMessage_t *m = (dmrDataMessage_t *)dmrDataServiceMessage(i);

	if ((m != NULL) && m->unread)
	{
		m->unread = false;
		dataSerial++;
	}
	unlock();
}

// Called with the inbox locked.
static bool inboxDelete(int i)
{
	bool ok = false;

	if ((i >= 0) && (i < inboxUsed))
	{
		// Logical index k is inbox[(newest - k) mod N]: each older message moves one place towards the newest, the
		// oldest slot becomes free (the next message goes to newest + 1, which is that slot once one is free)
		for (int k = i; k < inboxUsed - 1; k++)
		{
			inbox[(inboxNewest + DMR_DATA_INBOX_SIZE - k) % DMR_DATA_INBOX_SIZE] =
				inbox[(inboxNewest + DMR_DATA_INBOX_SIZE - (k + 1)) % DMR_DATA_INBOX_SIZE];
		}
		inboxUsed--;
		dataSerial++;
		ok = true;
	}
	return ok;
}

bool sms_inbox_delete(int i)
{
	lock();
	bool ok = inboxDelete(i);
	unlock();
	return ok;
}

static int inboxIndexById(uint16_t id)
{
	for (int i = 0; i < inboxUsed; i++)
	{
		if (dmrDataServiceMessage(i)->inboxId == id)
			return i;
	}
	return -1;
}

int sms_inbox_find(uint16_t id, dmrDataMessage_t *out, bool mark_read)
{
	lock();
	int i = inboxIndexById(id);
	if ((i >= 0) && (i < inboxUsed))
	{
		dmrDataMessage_t *m = (dmrDataMessage_t *)dmrDataServiceMessage(i);
		if (mark_read && m->unread)
		{
			m->unread = false;
			dataSerial++;
		}
		if (out != NULL)
			*out = *m;
	}
	unlock();
	return i;
}

bool sms_inbox_delete_id(uint16_t id)
{
	lock();
	bool ok = inboxDelete(inboxIndexById(id));
	unlock();
	return ok;
}

bool sms_send(uint32_t dst, bool group, const char *text, bool ack_requested, dmr_sms_format_t format)
{
	bool ok = false;

	if (!CONFIG_DMR_SMS || (text == NULL) || (text[0] == '\0') || (dst == 0) ||
			(!smsFormatBuilt(format) && format != DMR_SMS_FORMAT_DEFAULT && format != DMR_SMS_FORMAT_T3_UDT))
	{
		return false;
	}
	lock();
	if (!mailbox.smsPending && (sms.state != DMR_REQ_QUEUED) && (sms.state != DMR_REQ_SENDING))
	{
		mailbox.smsDst = dst;
		mailbox.smsGroup = group;
		mailbox.smsAck = ack_requested;
		mailbox.smsFormat = format;
		strncpy(mailbox.smsText, text, sizeof(mailbox.smsText) - 1u);
		mailbox.smsText[sizeof(mailbox.smsText) - 1u] = '\0';
		mailbox.smsPending = true;
		ok = true;
	}
	unlock();
	return ok;
}

bool sms_send_confirmed(void)
{
	return sms.ack;
}

dmr_req_state_t sms_send_state(void)
{
	return mailbox.smsPending ? DMR_REQ_QUEUED : (dmr_req_state_t)sms.state;
}

#if DMR_DATA_UDP_API
bool dmr_data_send_udp(uint32_t dst, bool group, uint16_t src_port, uint16_t dst_port, const uint8_t *payload, size_t len)
{
	bool ok = false;

	if ((dst == 0) || (dst > 0xFFFFFFu) || (payload == NULL) || (len == 0) || (len > DMR_DATA_UDP_MAX))
	{
		return false;
	}
	lock();
	if ((udpReq.state != DMR_REQ_QUEUED) && (udpReq.state != DMR_REQ_SENDING))
	{
		udpReq.dst = dst;
		udpReq.group = group;
		udpReq.srcPort = src_port;
		udpReq.dstPort = dst_port;
		udpReq.length = (uint8_t)len;
		memcpy(udpReq.data, payload, len);
		udpReq.stamped = false;
		// udpTick reads the fields without the lock once it sees QUEUED: the compiler must not move these stores
		// after the volatile one
		__atomic_signal_fence(__ATOMIC_RELEASE);
		udpReq.state = DMR_REQ_QUEUED;// last: the radio task takes it from here
		ok = true;
	}
	unlock();
	return ok;
}

dmr_req_state_t dmr_data_udp_state(void)
{
	return (dmr_req_state_t)udpReq.state;
}
#endif

static bool signalRequest(uint8_t kind, uint32_t dst)
{
	bool ok = false;

	if (!CONFIG_DMR_SIGNALING || (dst == 0))
	{
		return false;
	}
	lock();
	if (!mailbox.sigPending && (sig.state != DMR_REQ_QUEUED) && (sig.state != DMR_REQ_SENDING))
	{
		mailbox.sigKind = kind;
		mailbox.sigDst = dst;
		mailbox.sigPending = true;
		ok = true;
	}
	unlock();
	return ok;
}

bool dmr_signal_call_alert(uint32_t dst)
{
	return signalRequest(DMR_DATA_EV_CALL_ALERT_ACKED, dst);
}

bool dmr_signal_radio_check(uint32_t dst)
{
	return signalRequest(DMR_DATA_EV_RADIO_CHECK_OK, dst);
}

dmr_req_state_t dmr_signal_state(uint8_t *kind, uint32_t *dst)
{
	dmr_req_state_t st;

	lock();
	if (mailbox.sigPending)
	{
		st = DMR_REQ_QUEUED;
		if (kind)
		{
			*kind = mailbox.sigKind;
		}
		if (dst)
		{
			*dst = mailbox.sigDst;
		}
	}
	else
	{
		st = (dmr_req_state_t)sig.state;
		if (kind)
		{
			*kind = sig.kind;
		}
		if (dst)
		{
			*dst = sig.dst;
		}
	}
	unlock();
	return st;
}

uint32_t dmr_data_serial(void)
{
	return dataSerial;
}

dmrDataEvent_t dmr_data_last_event(void)
{
	lock();
	dmrDataEvent_t e = lastEvent;
	unlock();
	return e;
}

dmrArsState_t dmr_data_ars_state(void)
{
	return dmrDataServiceArsState();
}

void dmr_data_get_settings(dmrDataSettings_t *out)
{
	lock();
	*out = mailbox.settingsPending ? mailbox.settings : settings;
	unlock();
}

void dmr_data_set_settings(const dmrDataSettings_t *in)
{
	lock();
	mailbox.settings = *in;
	mailbox.settingsPending = true;
	unlock();
}

#endif

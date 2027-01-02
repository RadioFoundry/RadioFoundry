// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * DMR data service: text messages (ETSI IP text, ETSI defined short data and, with CONFIG_DMR_TMS, Motorola TMS)
 * with their ACKs, ETSI responses to
 * confirmed data, CSBK signaling (call alert, radio check in the Motorola and the ETSI form: answered and sent), the
 * emergency alarm (sent, heard: core/dmr/dmr_emergency.c), Motorola ARS registration and LRRP location answers.
 *
 * It sits on the DMR call stack (core/dmr/call/dmr_call.h): the host (core/radio/radio_sm.c in the firmware, a fake in
 * the host tests) hands it every data burst heard on our slot, ticks it, tells it about the channel, and sends the
 * burst lists it asks for (dmrDataEnv_t.txStart, then dmrDataServiceTxDone). Everything here runs in that one task
 * (the radio task); the user-facing calls in dmr/dmr_data_api.h may come from any task and only touch a mailbox and
 * copies under the lock given to dmrDataServiceSetLock(). Specs: docs/spec/dmr-data.md, gotchas 3.6-3.9, 5, 7.
 */

#ifndef RFOUNDRY_DMRDATASERVICE_H
#define RFOUNDRY_DMRDATASERVICE_H

#include "dmr/dmrData.h"
#include "dmr/dmrLrrp.h"

#define DMR_DATA_INBOX_SIZE			4
#define DMR_DATA_INBOX_ID_MAX		0x3FFFu		// nonzero local ID; fits the UI frame below its two message flags
#define DMR_DATA_SMS_PREAMBLES		2		// preamble CSBKs before an SMS, gives receivers time to sync
#define DMR_DATA_TX_PREAMBLES		16		// as many before a text or IP packet where it fits (docs/spec/dmr-data.md 12.6)
#define DMR_DATA_TEXT_MAX			(sizeof(((dmrDataTMS_t *)0)->text) - 1)

typedef struct
{
	uint32_t src;
	uint32_t dst;
	uint32_t receivedAt;					// the service's clock (ms)
	uint16_t inboxId : 14;					// preserved while newest-first positions move (bit fields: RAM)
	uint16_t group : 1;
	uint16_t unread : 1;					// not shown on the radio yet
	uint8_t  seq;							// TMS sequence number, to spot a sender's retries
	uint8_t  format;						// dmr_sms_format_t it came in (a reply goes the same way)
	char     text[sizeof(((dmrDataTMS_t *)0)->text)];
} dmrDataMessage_t;

// Confirmed delivery of IP packets: off, for the destinations and UDP ports in the rules, or every individual packet
#define DMR_IPC_OFF					0
#define DMR_IPC_RULES				1
#define DMR_IPC_ALL					2
#define DMR_IPC_RULES_MAX			2
#define DMR_IPC_PORT				0x80000000u	// rule: a UDP port (source or destination), else a radio ID
#define DMR_IPC_TRIES_DEFAULT		4			// the first transmission and 3 retries (N_RtryLmt 8 at most)
#define DMR_IPC_TRIES_MAX			8
#define DMR_IPC_RESPONSE_MS			3000		// T_RspnsWait: our transmission over to the response (through a hotspot
													// the answer comes from the network: dmr-data.md 12.4)

// What the service needs to know about the channel, from its host at every tick
typedef struct
{
	uint32_t ownId;							// our DMR ID on this channel; 0: nothing is sent
	uint32_t talkGroup;						// the channel's talkgroup (group data to it is ours); 0: none
	bool     rmo;							// through a repeater
	bool     canTransmit;					// a DMR channel we may send on now: not RX only, in band, no hotspot
	bool     trunked;						// default SMS uses the trunked short data service
	uint32_t channelKey;					// changes with the frequency, slot or color code (ARS registers again)
	dmrDataPrivacy_t privacy;				// the channel's data privacy (dmrData.h): data encrypted or held back
} dmrDataChannel_t;

// The off-net route's default: IPI, the system's IP gateway (TS 102 361-4 A.4), which a RadioFoundry Gateway answers
#define DMR_IP_GATEWAY_DEFAULT	0xFFFEC3u

// The off-net route in force: on a Tier III system with an IP gateway, IPI whatever the setting (dmr-trunking.md 7.7);
// on one without, a setting of IPI would only ask the TSCC for what it can't give: none
static inline uint32_t dmrIpGatewayRoute(uint32_t setting, bool tier3, bool tier3_gateway)
{
	if (tier3 && tier3_gateway) {
		return DMR_IP_GATEWAY_DEFAULT;
	}
	return tier3 && setting == DMR_IP_GATEWAY_DEFAULT ? 0 : setting;
}

// The service's user settings. Only committed settings, never an edit in progress (gotcha 3.7)
typedef struct
{
	uint32_t arsServer;						// the ARS radio ID to register with; 0: ARS off
	bool     radioCheckReply;				// answer radio checks
	bool     callAlertAck;					// acknowledge call alerts (they ring either way)
	bool     lrrpReply;						// answer LRRP location requests
	bool     hasGps;						// the radio has a position source (else LRRP says "no fix")
	uint8_t  smsFormat;						// dmr_sms_format_t of sms_send(..., DMR_SMS_FORMAT_DEFAULT): ETSI_IP, ETSI or TMS
	bool     radioCheckEtsi;				// our radio checks in the ETSI form (FID 0x00), else Motorola's (FID 0x10)
	// IP packets (docs/spec/dmr-data.md 11, 12)
	uint8_t  udpCompress;					// DMR_UDPC_OFF / AUTO / ALL: compressed UDP/IPv4 headers (SAP 3)
	uint8_t  ipConfirmed;					// DMR_IPC_OFF / RULES / ALL: which IP packets go as confirmed data
	uint8_t  ipConfirmedTries;				// transmissions per confirmed packet, 1-DMR_IPC_TRIES_MAX (0: the default)
	uint32_t ipConfirmedRule[DMR_IPC_RULES_MAX];	// 0 unused, a radio ID (that destination), or DMR_IPC_PORT | a UDP port
	// The IP gateway's off-net route (docs/spec/usb-network.md 3.1): the DMR ID that gets the host's unicast IP for an
	// address outside the radio and talkgroup ranges, with the real address in the full header; 0: dropped. By default
	// IPI, which a RadioFoundry Gateway answers on Tier II as on Tier III (a radio with a PC behind it answers only its
	// own ID)
	uint32_t ipGatewayId;
} dmrDataSettings_t;

// Events for the UI (dmr_data_api.h: dmr_data_last_event)
typedef enum
{
	DMR_DATA_EV_NONE = 0,
	DMR_DATA_EV_SMS_RECEIVED,				// id: the sender
	DMR_DATA_EV_SMS_SENT,					// id: the destination; acknowledged (or sent, to a group / unacknowledged)
	DMR_DATA_EV_SMS_FAILED,					// id: the destination; no ACK after the retries, or couldn't be sent
	DMR_DATA_EV_CALL_ALERT,					// id: the caller
	DMR_DATA_EV_CALL_ALERT_ACKED,			// id: the radio we alerted answered
	DMR_DATA_EV_CALL_ALERT_FAILED,			// id: no answer after the retries
	DMR_DATA_EV_RADIO_CHECK_OK,				// id: the radio we checked answered
	DMR_DATA_EV_RADIO_CHECK_FAILED,			// id: no answer after the retries
	DMR_DATA_EV_RADIO_CHECK_ANSWERED,		// id: a radio checked us and was answered
	DMR_DATA_EV_ARS_CHANGED,				// id: the ARS state (dmrArsState_t)
	DMR_DATA_EV_EMERGENCY_ALARM,			// id: the radio in emergency (an alarm to us or a group we listen to)
	DMR_DATA_EV_EMERGENCY_SENT,				// id: the alarm's destination; all tries have gone out
	DMR_DATA_EV_EMERGENCY_FAILED,			// id: the alarm's destination; it couldn't be sent
	DMR_DATA_EV_ZONE_OFFER,					// id: the sender; a zone or channel is offered (zone_share_api.h)
	DMR_DATA_EV_ZONE_SENT,					// id: the destination; our zone went out whole
	DMR_DATA_EV_ZONE_FAILED,				// id: the destination; it couldn't be sent
	DMR_DATA_EV_ZONE_REFUSED,				// id: the directory service; it answered our request with a refusal
	DMR_DATA_EV_SMS_BLOCKED,				// id: the destination; not sent: the channel's privacy has no data form
} dmrDataEventKind_t;

typedef struct
{
	uint32_t serial;						// bumped with every event
	uint8_t  kind;							// dmrDataEventKind_t
	uint32_t id;
	uint32_t atMs;
} dmrDataEvent_t;

typedef enum { DMR_ARS_STATE_OFF, DMR_ARS_STATE_REGISTERING, DMR_ARS_STATE_REGISTERED, DMR_ARS_STATE_REFUSED, DMR_ARS_STATE_NO_ANSWER } dmrArsState_t;

// The host's side
typedef struct
{
	// Send a burst list (the service's buffer, valid until dmrDataServiceTxDone): true when started. The service has
	// done its listen before talk. An accepted start may call dmrDataServiceTxDone synchronously; a start that
	// returns false must not call it (the service would count the list twice).
	bool (*txStart)(const dmrBurst_t *bursts, int count, void *ctx);
	// Start a Tier III short-data SMS. An accepted start completes via dmrDataServiceTxDone.
	bool (*txSmsUdt)(uint32_t dst, bool group, const char *text, uint32_t nowMs, void *ctx);
	// Listen before talk for machine traffic (gotcha 3.6; dmr_call_channel_clear in the firmware)
	bool (*channelClear)(uint32_t nowMs, void *ctx);
	// Another group whose data is ours: in the channel's listen list, or talked to for now (may be NULL)
	bool (*inRxGroup)(uint32_t talkGroup, void *ctx);
	// An event for the UI was posted (may be NULL; any task may poll dmr_data_last_event instead)
	void (*notify)(const dmrDataEvent_t *event, void *ctx);
	// Every packet received (to us or not), for the IP gateway when it is ported (may be NULL)
	void (*packet)(const dmrDataPacket_t *packet, void *ctx);
	// An NMEA sentence heard on UDP DMR_UDP_PORT_NMEA, whoever it is addressed to (outside passthrough, not our own,
	// DAID 0 or 2): a position report. The one hook called for packets not to us (may be NULL)
	void (*position)(uint32_t src, const uint8_t *nmea, int length, uint32_t nowMs, void *ctx);
	// Our position for LRRP (docs/spec/position.md): false for none, and NULL for none ever. Only asked when the
	// settings say hasGps
	bool (*ownPosition)(lrrpPosition_t *position, uint32_t nowMs, void *ctx);
	// The modem can't send rate 3/4 blocks a receiver decodes (hal_dmr_modem_t.tx_rate34_bad): confirmed IP packets
	// go at rate 1/2
	bool noRate34;
	void *ctx;
} dmrDataEnv_t;

// Counters for the debug link and the HIL tests (wrap freely)
typedef struct
{
	uint32_t rxBursts;						// data / control bursts handed to the service
	uint32_t rxCsbk;						// CSBKs with a good CRC (preambles included)
	uint32_t rxHeaders;						// data headers with a good CRC
	uint32_t rxBlocks;						// rate 1/2, 3/4, 1 blocks
	uint32_t rxBlocksStale;					// blocks dropped: no header in the last 400 ms (gotcha 5.4)
	uint32_t rxCrcErrors;					// headers / CSBKs failing their CRC, packets failing the CRC-32
	uint32_t rxCrcFlagMismatch;				// headers / CSBKs whose CRC checks but the modem flagged (or the reverse)
	uint32_t rxPackets;						// complete packets
	uint32_t rxForUs;						// ... addressed to us (or a group we listen to)
	uint32_t rxConfirmed;					// ... confirmed data to us
	uint32_t rxPrivacy;						// packets decrypted with the channel's privacy key
	uint32_t rxPrivacyDropped;				// encrypted packets dropped: another scheme, or no key
	uint32_t txPrivacy;						// lists sent with the privacy header (encrypted data)
	uint32_t txPrivacyBlocked;				// lists not sent: data the channel's privacy can't protect
	uint32_t smsReceived;					// text messages kept
	uint32_t smsDuplicates;					// a sender's retry: ACKed, not kept
	uint32_t smsSent;						// SMS lists sent
	uint32_t smsAcked;						// TMS ACKs received for ours
	uint32_t smsFailed;
	uint32_t tmsAcksSent;
	uint32_t responsesSent;					// ETSI responses to confirmed data
	uint32_t csbkAnswersSent;				// call alert acks and radio check answers
	uint32_t callAlertsReceived;
	uint32_t radioChecksReceived;			// radio checks to us (answered when the setting allows)
	uint32_t callAlertsSent;				// CSBKs sent, retries included
	uint32_t callAlertsAcked;
	uint32_t radioChecksSent;
	uint32_t radioChecksAnswered;
	uint32_t arsSent;						// registrations and deregistrations sent
	uint32_t arsAcks;
	uint32_t lrrpRequests;
	uint32_t lrrpAnswers;					// answers and reports sent
	uint32_t lrrpNoFix;						// ... of those, saying "no fix"
	uint32_t etsiSmsReceived;				// ... of smsReceived, ETSI short data (defined short data, UDT text)
	uint32_t etsiSmsSent;					// ... of smsSent, ETSI
	uint32_t etsiResponsesReceived;			// ETSI response ACKs for ours
	uint32_t ipTextReceived;				// ... of smsReceived, ETSI IP text (UDP 5016)
	uint32_t ipTextSent;					// ... of smsSent, ETSI IP text
	uint32_t ptYielded;						// IP based packets to us left to the PC (passthrough, docs/spec/usb-network.md 5)
	uint32_t emergencyAlarmsHeard;			// emergency alarm CSBKs with a good CRC, to anyone
	uint32_t emergencyAlarmsReceived;		// ... to us or a group we listen to (the alert)
	uint32_t emergencyAlarmsSent;			// alarm CSBKs sent, repeats included
	uint32_t txLists;						// burst lists started
	uint32_t txOk;							// ... that went out whole
	uint32_t txFailed;						// ... dropped by the stack (no repeater, refused, time-out)
	uint32_t txGaveUp;						// lists never started: no clear channel in time
	uint8_t  txLastError;					// dmr_tx_error_t of the last list
	uint8_t  txLastKind;					// what the last list started was for (dmrDataServiceTxKindName)
	uint32_t txLastMs;						// when it started (the service's clock), 0 = none yet
	// ARS timing, so that an unattended transmission can be told apart. Not counters: these and the two above survive
	// dmrDataServiceResetStats
	uint32_t arsLastMs;						// the last registration or deregistration given to the air, 0 = none
	uint32_t arsNextMs;						// when the next registration is due, 0 = none pending
	uint8_t  arsAttempts;					// registrations sent since the last change of channel, ID or server
	uint32_t txGuarded;						// lists held back by the guard after our last one
	uint32_t ipChains;						// transmissions that carried more than one IP packet
	uint32_t ipChained;						// ... the packets in them after the first
	// IP packets given to dmrDataServiceSendIP (docs/spec/dmr-data.md 11, 12)
	uint32_t ipPackets;						// taken
	uint32_t ipSent;						// ... delivered: on air (unconfirmed) or acknowledged (confirmed)
	uint32_t ipFailed;						// ... not: no clear channel, no answer after the tries, refused
	uint32_t ipConfirmed;					// ... sent as confirmed data
	uint32_t ipCnfTransmissions;			// confirmed transmissions, the retries included
	uint32_t ipCnfRetries;					// ... of those, retries (whole packet or selected blocks)
	uint32_t ipCnfAcks;						// ACKs received for ours
	uint32_t ipCnfSacks;					// selective ACKs (some blocks again)
	uint32_t ipCnfNacks;					// NACKs
	uint32_t ipCnfResyncs;					// ... of those, N(S) out of sequence: the receiver's next number taken
	uint32_t ipCnfTimeouts;					// no response within DMR_IPC_RESPONSE_MS
	uint32_t ipCnfFailed;					// confirmed packets given up after the tries (or refused)
	uint32_t ipCnfTooLong;					// wanted confirmed but too long for it: sent unconfirmed
	uint32_t ipCnfOther;					// responses to us that didn't answer our confirmed packet
	uint32_t ipCnfOtherLast;				// ... the last: response octet 7:0, its SAP 11:8, ours 15:12, our N(S)
											// 18:16, its source ours 19, our state 21:20 (3 waiting), confirmed 22
	// Confirmed data to us
	uint32_t rxSacksSent;					// selective ACKs asking for bad or lost blocks
	uint32_t rxNacksSent;					// NACKs (every block good, the CRC-32 not)
	uint32_t rxConfirmedDuplicates;			// a packet again with the N(S) we last ACKed: ACKed, not passed on
} dmrDataStats_t;

// --- The host's calls (the radio task) ---

void dmrDataServiceInit(const dmrDataEnv_t *env);
void dmrDataServiceSetSettings(const dmrDataSettings_t *settings);
void dmrDataServiceGetSettings(dmrDataSettings_t *settings);
// The lock that keeps the API callers' copies consistent (the firmware: scheduler suspend); NULL: none
void dmrDataServiceSetLock(void (*lock)(void), void (*unlock)(void));
// The same lock, for the modules on the service that share state with other tasks (dmrAirQueue.c, zoneShareSvc.c).
// Held briefly: no waits, no flash
void dmrDataServiceLock(void);
void dmrDataServiceUnlock(void);
// An event for the UI from a module on the service (the radio task)
void dmrDataServicePostEvent(uint8_t kind, uint32_t id);
// Our transmissions are spaced: a list other than a reply (an ACK, a CSBK answer) starts at the earliest the guard
// after our previous list ended (#154: receivers lost a packet sent in a new transmission right after ours; 250 ms
// was enough in every trial, the cause is not known). A workaround, so a build value and a RAM override for the
// bench; packets that can go together go in one transmission instead (dmrDataServiceSendIPChain). The value is
// DMR_DATA_TX_GUARD_MS, a board value (Makefile, default in config.h)
// The guard in ms (0: none) and whether unconfirmed IP packets to one destination are chained; not stored
void dmrDataServiceSetTxSpacing(uint16_t guardMs, bool chain);
uint16_t dmrDataServiceTxGuardMs(void);
bool dmrDataServiceTxChain(void);
// The block rate of confirmed IP packets (DMR_TYPE_RATE_3_4 by default, DMR_TYPE_RATE_1_2 or DMR_TYPE_RATE_1); not stored
void dmrDataServiceSetIpConfirmedRate(uint8_t dataType);
uint8_t dmrDataServiceIpConfirmedRate(void);
// Every 10-25 ms with the time and the channel
void dmrDataServiceTick(uint32_t nowMs, const dmrDataChannel_t *channel);
// A data / control burst heard on our slot (dmr_call_set_data_rx)
void dmrDataServiceRxBurst(const dmrBurst_t *burst, uint32_t nowMs);
// The list given to txStart is over: err 0 = sent whole, else the dmr_tx_error_t
void dmrDataServiceTxDone(uint8_t err);
bool dmrDataServiceIsBusy(void);
// Power off: true while the ARS deregistration is still going out, call again until it's false (gotcha 7.4)
bool dmrDataServicePowerOff(void);
void dmrDataServicePowerOffCanceled(void);

// Requests (the radio task, or through the dmr_data_api.h mailbox). False when one of the kind is still running or
// it can't be sent now
bool dmrDataServiceSendSMS(bool group, uint32_t dst, const char *text, bool ackRequested);
bool dmrDataServiceSendUDP(bool group, uint32_t dst, uint16_t srcPort, uint16_t dstPort, const uint8_t *payload, int length);
bool dmrDataServiceSendBursts(const dmrBurst_t *bursts, int count);
// Raw data: an unconfirmed Rate 1/2 R_HEAD packet with SAP 10 (short data), built in the service's own bursts (no copy). 1 if
// it was queued, 0 if it can't be sent now (busy, or no channel to send on), -1 if it is longer than one transmission
int dmrDataServiceSendShortData(bool group, uint32_t dst, uint32_t src, const uint8_t *data, int length, int preambles);
// An IP packet from layer 4 on (ICMP, UDP, SCTP; the IP gateway's packets from the host): built with the compressed
// UDP/IPv4 header when the setting allows it, sent as confirmed data with retries when a confirmed rule matches (an
// individual destination), else unconfirmed; rate 1/2, 2 preamble CSBKs. l4 is not copied: it must stay unchanged
// until dmrDataServiceIpBusy() is false. False when one is still going or it can't be sent now.
// The IPv4 addresses (host byte order, dmrData.h): srcIp DMR_DATA_IP_OURS is ours, the CAI address of the channel's
// own ID, DMR_DATA_IP_OUR_PERIPHERAL its peripheral network address (13.<the ID>, the host behind the radio), both
// resolved when the packet goes; dstIp DMR_DATA_IP_OURS is the destination ID's (dmrDataIdAddress). Another dstIp (an off-net host behind the
// radio dst) or srcIp goes in the full header (SAP 4) whatever the compression setting. ttl: the IPv4 TTL,
// DMR_IP_TTL_DEFAULT for the radio's own (64); a talkgroup always gets 1
#define DMR_DATA_IP_OURS			0u
#define DMR_DATA_IP_OUR_PERIPHERAL	1u
bool dmrDataServiceSendIP(bool group, uint32_t dst, uint32_t srcIp, uint32_t dstIp, uint8_t ttl, uint8_t protocol,
							const uint8_t *l4, int length);
// The same from us, with the IDs' own addresses and our TTL (DMR_DATA_IP_OURS, DMR_IP_TTL_DEFAULT), and the delivery
// chosen by the caller: DMR_IPS_SETTINGS (the confirmed rules, as above), DMR_IPS_CONFIRMED (an individual
// destination; a group goes unconfirmed) or DMR_IPS_UNCONFIRMED
#define DMR_IPS_SETTINGS			0
#define DMR_IPS_CONFIRMED			1
#define DMR_IPS_UNCONFIRMED			2
bool dmrDataServiceSendIPDelivery(bool group, uint32_t dst, uint8_t protocol, const uint8_t *l4, int length, uint8_t delivery);
// Several IP packets to one destination, with the same addresses and TTL (srcIp, dstIp, ttl as for
// dmrDataServiceSendIP): the first goes as dmrDataServiceSendIP would with its own delivery; when it goes unconfirmed,
// the ones after it that also go unconfirmed follow in the same transmission (preamble CSBKs once, then each packet's
// header and blocks), as many as the list holds, up to DMR_DATA_CHAIN_MAX. Returns how many it took (0: none; the
// first is refused as by dmrDataServiceSendIP). The service reads all of them in place until dmrDataServiceIpBusy()
// is false; dmrDataServiceIpResult() is the transmission's, the same for each
#define DMR_DATA_CHAIN_MAX			8
typedef struct
{
	uint8_t protocol;
	uint8_t delivery;
	const uint8_t *l4;
	int length;
} dmrDataChainPacket_t;
int dmrDataServiceSendIPChain(bool group, uint32_t dst, uint32_t srcIp, uint32_t dstIp, uint8_t ttl,
							const dmrDataChainPacket_t *packets, int count);
bool dmrDataServiceIpBusy(void);
// The IPv4 destination of the IP packet whose transmission is starting, when it carries one in a full header (off-net:
// not one addressed by DMR ID); 0 otherwise. A trunked system asks its IP gateway for it (dmr-trunking.md 7.7)
uint32_t dmrDataServiceTxIpDst(void);
// The last one's outcome: DMR_REQ_OK (on air; confirmed: acknowledged) or DMR_REQ_FAILED
uint8_t dmrDataServiceIpResult(void);
// How many IP packets have failed (on air or unacknowledged), whoever sent them: a change says an item of one's own failed
uint32_t dmrDataServiceIpFailures(void);
// Whether an IP packet to dst between these ports goes confirmed under the settings
bool dmrDataServiceIpWantConfirmed(const dmrDataSettings_t *s, bool group, uint32_t dst, uint8_t protocol, uint16_t srcPort,
									uint16_t dstPort);
bool dmrDataServiceCallAlert(uint32_t dst);
bool dmrDataServiceRadioCheck(uint32_t dst);
// The answer to the call alert or radio check being sent to dst, learned another way (a trunked system answers a radio
// check as a status poll): finishes it as if the answer was heard (ok) or never came. Before dmrDataServiceTxDone
void dmrDataServiceSignalResult(uint32_t dst, bool ok);
// A text received another way (a trunked system's short data) into the inbox, as a received message
void dmrDataServiceInboxAdd(uint32_t src, uint32_t dst, bool group, const char *text);
// format: dmr_sms_format_t (ETSI_IP, ETSI or TMS; DEFAULT: the setting)
bool dmrDataServiceSendSMSFormat(bool group, uint32_t dst, const char *text, bool ackRequested, uint8_t format);
// The emergency alarm (CONFIG_DMR_EMERGENCY): the CSBK to dst (group or individual) with the feature set ID fid,
// tries times, DMR_DATA_EMERGENCY_GAP_MS apart. Ahead of everything but a reply already queued. Ends with the event
// EMERGENCY_SENT or EMERGENCY_FAILED. False when one is running already or it can't be sent now
#define DMR_DATA_EMERGENCY_GAP_MS	1000
bool dmrDataServiceEmergencyAlarm(uint32_t dst, bool group, uint8_t fid, uint8_t tries);
void dmrDataServiceEmergencyAlarmCancel(void);
bool dmrDataServiceEmergencyAlarmBusy(void);
// The 10 octets of an emergency alarm CSBK (docs/spec/dmr-emergency.md 2)
void dmrDataBuildEmergencyAlarm(uint32_t dst, uint32_t src, bool group, uint8_t fid, uint8_t out[10]);

// Zone share (CONFIG_ZONE_SHARE): a UDP datagram to ZS_PORT for us (or a group we listen to), not left to the PC.
// zoneShareSvc.c has it
void dmrDataServiceZoneShareRx(uint32_t src, bool group, const uint8_t *payload, int length);

// Control station passthrough (CONFIG_DMR_CONTROL_STATION, docs/spec/usb-network.md 5): while on, IP based packets
// (SAP 4, SAP 3) to us or our groups are left to the PC on the USB network link: no TMS ACK, no inbox entry, no ARS
// or LRRP handling; our own ARS registration and LRRP reports stop. The link layer stays here (ETSI responses to
// confirmed data, CSBK signaling, defined short data text). The radio core sets it every tick
void dmrDataServiceSetPassthrough(bool on);
bool dmrDataServicePassthrough(void);

dmrArsState_t dmrDataServiceArsState(void);
int dmrDataServiceLrrpTriggerCount(void);
// When the service next needs a position, in ms (0: now or any time, UINT32_MAX: never): GPS power management
uint32_t dmrDataServiceLocationNeededInMs(void);
// The position LRRP would answer with now (dmrDataEnv_t.ownPosition; false: "no fix")
bool dmrDataServiceOwnPosition(lrrpPosition_t *position);

// The inbox: the last DMR_DATA_INBOX_SIZE messages, newest first; a new message replaces the oldest
int dmrDataServiceMessageCount(void);
const dmrDataMessage_t *dmrDataServiceMessage(int index);	// 0: the newest

void dmrDataServiceGetStats(dmrDataStats_t *stats);
// A short name for dmrDataStats_t.txLastKind: "other" "sms" "signal" "ars" "reply" "emergency" "ip" "udp"
const char *dmrDataServiceTxKindName(uint8_t kind);
// What the list being started now is for, as dmrDataServiceTxKindName gives it (the host's txStart may log it)
const char *dmrDataServiceTxStartingName(void);
void dmrDataServiceResetStats(void);

#endif

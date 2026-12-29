// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * DMR single frequency repeater (SFR): the hardware independent parts
 *
 * See functions/sfr.h and docs/sfr.md.
 */

#include "config.h"
#if CONFIG_SFR

#include <string.h>
#include "dmr/sfr.h"
#include "dmr/dmrData.h"
#include "dmr/call/dmr_lc.h"

// ETSI TS 102 361-1 table D.2, I(95) first
const uint8_t SFR_IDLE_INFO[12] = { 0xFF, 0x83, 0xDF, 0x17, 0x32, 0x09, 0x4E, 0xD1, 0xE7, 0xCD, 0x8A, 0x91 };

static const uint16_t HANG_MS[SFR_HANG_NUM] = { 1000, 2000, 4000, 0 };

#define FLAG1_ENABLED				SFR_CHANNEL_FLAG1_ENABLED
#define A_ROLE_MASK					0x07
#define A_FRAMING_SHIFT				3
#define A_FRAMING_MASK				0x03
#define A_INBOUND_TS2				0x20
#define A_HANG_SHIFT				6
#define B_OUTBOUND_CC_SET			0x80

bool sfrChannelDecode(uint8_t flag1, uint8_t byteA, uint8_t byteB, sfrChannelSettings_t *s)
{
	memset(s, 0, sizeof(sfrChannelSettings_t));

	if ((flag1 & FLAG1_ENABLED) == 0)
	{
		return false;
	}

	s->role = byteA & A_ROLE_MASK;

	if (s->role >= SFR_ROLE_NUM_STORED)
	{
		s->role = SFR_ROLE_OFF;// not a value this firmware wrote
	}

	s->framing = (byteA >> A_FRAMING_SHIFT) & A_FRAMING_MASK;
	s->inboundSlot = ((byteA & A_INBOUND_TS2) != 0) ? 1 : 0;
	s->hangIndex = byteA >> A_HANG_SHIFT;
	s->outboundCCSet = ((byteB & B_OUTBOUND_CC_SET) != 0);
	s->outboundCC = byteB & 0x0F;

	return (s->role != SFR_ROLE_OFF);
}

// Only the bits this module owns are changed in flag1
void sfrChannelEncode(const sfrChannelSettings_t *s, uint8_t *flag1, uint8_t *byteA, uint8_t *byteB)
{
	if (s->role == SFR_ROLE_OFF)
	{
		*flag1 &= ~FLAG1_ENABLED;
		*byteA = 0;
		*byteB = 0;
		return;
	}

	*flag1 |= FLAG1_ENABLED;
	*byteA = (s->role & A_ROLE_MASK) | ((s->framing & A_FRAMING_MASK) << A_FRAMING_SHIFT) |
			(s->inboundSlot ? A_INBOUND_TS2 : 0) | ((s->hangIndex & 0x03) << A_HANG_SHIFT);
	*byteB = (s->outboundCCSet ? (B_OUTBOUND_CC_SET | (s->outboundCC & 0x0F)) : 0);
}

uint16_t sfrHangMs(uint8_t hangIndex)
{
	return HANG_MS[hangIndex % SFR_HANG_NUM];
}

uint8_t sfrResolveFraming(uint8_t role, uint8_t framing)
{
	if ((framing != SFR_FRAMING_AUTO) && (framing < SFR_FRAMING_NUM))
	{
		return framing;
	}

	switch (role)
	{
		case SFR_ROLE_RPT_MOTOROLA:
		case SFR_ROLE_USER_ERDM:
			return SFR_FRAMING_BS;
		default:
			// The ETSI direct mode sync of the outbound slot: what dual capacity direct mode (DCDM) relays in mobiles
			// send, and the hotspot's host needs the slot in the burst
			return SFR_FRAMING_TS;
	}
}

void sfrConfigBuild(const sfrChannelSettings_t *s, uint8_t channelCC, uint8_t channelTot15s, sfrConfig_t *cfg)
{
	cfg->role = s->role;
	cfg->framing = sfrResolveFraming(s->role, s->framing);
	cfg->inboundSlot = s->inboundSlot ? 1 : 0;
	cfg->inboundCC = channelCC & 0x0F;
	// Only the Motorola roles have an outbound color code of their own
	cfg->outboundCC = (s->outboundCCSet && ((s->role == SFR_ROLE_RPT_MOTOROLA) || (s->role == SFR_ROLE_USER_ERDM))) ? (s->outboundCC & 0x0F) : cfg->inboundCC;
	cfg->hangMs = sfrHangMs(s->hangIndex);
	cfg->totMs = (channelTot15s != 0) ? (channelTot15s * 15000U) : SFR_TOT_DEFAULT_MS;
}

uint8_t sfrOutboundSync(const sfrConfig_t *cfg)
{
	switch (cfg->framing)
	{
		case SFR_FRAMING_BS:
			return SFR_SYNC_BS;
		case SFR_FRAMING_TS:
			return (cfg->inboundSlot == 0) ? SFR_SYNC_TS2 : SFR_SYNC_TS1;
		default:
			return SFR_SYNC_MS;
	}
}

// The repeater repeats what radios send: MS sync, or the direct mode sync of the inbound slot. Never a repeater's (BS
// sync, another SFR's output or our own echo) or the direct mode sync of the outbound slot
bool sfrInboundSyncAccepted(const sfrConfig_t *cfg, uint8_t sync)
{
	switch (sync)
	{
		case SFR_SYNC_MS:
			return true;
		case SFR_SYNC_TS1:
			return (cfg->inboundSlot == 0);
		case SFR_SYNC_TS2:
			return (cfg->inboundSlot == 1);
		default:
			return false;
	}
}

const char *sfrRoleName(uint8_t role)
{
	static const char *const NAMES[] = { "Off", "User", "ERDM", "Rpt", "Rpt Moto", "Hotspot" };

	return (role <= SFR_ROLE_HOTSPOT) ? NAMES[role] : "?";
}

const char *sfrFramingName(uint8_t framing)
{
	static const char *const NAMES[] = { "Auto", "MS", "TS", "BS" };

	return (framing < SFR_FRAMING_NUM) ? NAMES[framing] : "?";
}

void sfrDedupReset(sfrDedup_t *d)
{
	d->lastSeq = -1;
	d->lastMs = 0;
}

// Accepted: the first burst, one after a gap, or one 1 to 3 bursts after the last one played. A repeat (90 ms, so
// one or two bursts behind) or the same burst again is dropped
bool sfrDedupVoice(sfrDedup_t *d, uint8_t seq, uint32_t nowMs)
{
	if ((d->lastSeq >= 0) && ((nowMs - d->lastMs) < SFR_DEDUP_RESET_MS))
	{
		int ahead = (((int)seq - d->lastSeq) + 6) % 6;

		if ((ahead == 0) || (ahead > 3))
		{
			return false;
		}
	}

	d->lastSeq = (int8_t)(seq % 6);
	d->lastMs = nowMs;

	return true;
}

uint8_t sfrReportStep(uint32_t afterTimeslotMs)
{
	if (afterTimeslotMs >= SFR_REPORT_NO_TIMING_MS)
	{
		return SFR_STEP_UNKNOWN;
	}

	return ((afterTimeslotMs >= SFR_REPORT_MIN_MS) && (afterTimeslotMs <= SFR_REPORT_MAX_MS)) ? SFR_STEP_IN : SFR_STEP_OUT;
}

void sfrLateEntryReset(sfrLateEntry_t *l)
{
	l->armed = false;
	l->voiceAMs = 0;
}

bool sfrLateEntryVoice(sfrLateEntry_t *l, uint8_t seq, uint32_t nowMs)
{
	bool start = (seq == 1) && l->armed && ((nowMs - l->voiceAMs) >= SFR_LATE_ENTRY_MIN_MS) && ((nowMs - l->voiceAMs) <= SFR_LATE_ENTRY_MAX_MS);

	l->armed = (seq == 0);
	l->voiceAMs = nowMs;

	return start;
}

int sfrUserRxColorCode(const sfrConfig_t *cfg, uint8_t rxCC)
{
	return ((rxCC == cfg->inboundCC) || (rxCC == cfg->outboundCC)) ? rxCC : -1;
}

// Queue

static inline sfrBurst_t *queueAt(sfrEngine_t *e, int n)
{
	return &e->queue[(e->head + n) % SFR_QUEUE_SIZE];
}

static bool queuePush(sfrEngine_t *e, const sfrBurst_t *b)
{
	if (e->count >= SFR_QUEUE_SIZE)
	{
		return false;
	}

	memcpy(queueAt(e, e->count), b, sizeof(sfrBurst_t));
	e->count++;

	return true;
}

static bool queueHas(sfrEngine_t *e, uint8_t originFlag)
{
	for (int n = 0; n < e->count; n++)
	{
		if ((queueAt(e, n)->flags & SFR_BURST_FLAG_NET) == originFlag)
		{
			return true;
		}
	}

	return false;
}

// Drop the network bursts, keeping the others in order
static void queueDropNet(sfrEngine_t *e)
{
	int kept = 0;

	for (int n = 0; n < e->count; n++)
	{
		sfrBurst_t *b = queueAt(e, n);

		if ((b->flags & SFR_BURST_FLAG_NET) == 0)
		{
			if (kept != n)
			{
				memcpy(queueAt(e, kept), b, sizeof(sfrBurst_t));
			}
			kept++;
		}
	}

	e->count = kept;
}

static inline bool isLcBurst(const sfrBurst_t *b)
{
	return (b->kind == SFR_BURST_DATA) && ((b->type == DMR_TYPE_VOICE_LC_HEADER) || (b->type == DMR_TYPE_TERMINATOR_LC));
}

// Voice, its LC header or PI header: a voice call's. Anything else but idle (CSBK, MBC, data header, blocks): a data
// call's
static inline bool isVoiceCallBurst(const sfrBurst_t *b)
{
	return (b->kind == SFR_BURST_VOICE) || (b->type == DMR_TYPE_VOICE_LC_HEADER) || (b->type == DMR_TYPE_PI_HEADER);
}

bool sfrLcKnown(const uint8_t *lc)
{
	return ((lc[3] | lc[4] | lc[5]) != 0) && ((lc[6] | lc[7] | lc[8]) != 0);
}

void sfrEngineInit(sfrEngine_t *e, const sfrConfig_t *cfg)
{
	memset(e, 0, sizeof(sfrEngine_t));
	e->cfg = *cfg;
	sfrDedupReset(&e->rfDedup);
}

// A burst heard on the inbound slot (repeater roles). cc: its color code, sync: its sync type (sfrSync_t)
sfrRxResult_t sfrEngineRfBurst(sfrEngine_t *e, const sfrBurst_t *b, uint8_t cc, uint8_t sync, uint32_t nowMs)
{
	if ((cc != e->cfg.inboundCC) || ((b->kind == SFR_BURST_VOICE) ? (b->type > 5) : (b->type == DMR_TYPE_IDLE)) ||
			((b->kind == SFR_BURST_DATA) && !sfrInboundSyncAccepted(&e->cfg, sync)))
	{
		return SFR_RX_IGNORED;
	}

	bool header = (b->kind == SFR_BURST_DATA) && (b->type == DMR_TYPE_VOICE_LC_HEADER);
	bool terminator = (b->kind == SFR_BURST_DATA) && (b->type == DMR_TYPE_TERMINATOR_LC);
	bool newCall = (!e->rfCall || ((nowMs - e->rfLastMs) > SFR_RF_LOSS_MS));

	// Only a call's own terminator is repeated: the extra ones some radios send after it, or one heard alone, aren't
	if (newCall && terminator)
	{
		return SFR_RX_IGNORED;
	}

	// A new inbound call: the RF has the outbound slot, what the network had queued is dropped, and the rest of a
	// stream that was coming in refused
	if (newCall)
	{
		e->netTxOpen = false;	// inbound RF keeps priority over a network stream
		e->netTxHeader = false;
		e->netVoiceOpen = false;
		if (queueHas(e, SFR_BURST_FLAG_NET))
		{
			queueDropNet(e);
		}

		if (e->netStream)
		{
			e->netDropping = true;
		}

		e->rfCall = true;
		e->rfTot = false;
		e->rfTermQueued = false;
		e->rfStartMs = nowMs;
		sfrDedupReset(&e->rfDedup);
		// Nothing of the last call's carries over: its LC (on-air test 17: a header made with it for the HR-C6000's
		// voice reports after a data call), whether it was a voice call
		memset(e->rfLc, 0, SFR_LC_LENGTH);
		e->rfVoice = false;
		// A data call (CSBK, data header) is held until it's over: heard while the repeater sends, its bursts came
		// out with bit errors (on-air test 17: every CSBK and data header heard keyed failed its CRC)
		e->rfHold = !e->noDataHold && !isVoiceCallBurst(b);
		e->rfPiHold = false;
		e->rfHeld = false;
		e->rfTail = e->count;
	}

	// An encrypted call is held until its PI header, which is sent once: heard while the repeater sends, it often had
	// bit errors, and an HR_C7000 then lost the call's first 0.8 s (gotchas 14.17). Also after a CSBK, or keyed again
	// after a terminator that was missed
	bool holdStart = header && ((b->payload[2] & DMR_SVC_PRIVACY) != 0) && !e->rfClean && !e->rfPiHold &&
			(newCall || e->rfHold || ((nowMs - e->rfLastMs) > 90));

	if (holdStart)
	{
		if (!e->rfHold)
		{
			e->rfTail = e->count;
		}
		e->rfPiHold = true;
		e->rfHeld = true;
	}

	if (isVoiceCallBurst(b))
	{
		e->rfVoice = true;
		e->rfHold = false;
	}

	e->rfLastMs = nowMs;
	e->rfBusy = true;

	if (e->rfTot || ((nowMs - e->rfStartMs) > e->cfg.totMs))
	{
		e->rfTot = true;
		return SFR_RX_TOT;
	}

	if (b->kind == SFR_BURST_VOICE)
	{
		if (!sfrDedupVoice(&e->rfDedup, b->type, nowMs))
		{
			return SFR_RX_DUPLICATE;
		}
	}
	else if (isLcBurst(b))
	{
		memcpy(e->rfLc, b->payload, SFR_LC_LENGTH);
		sfrDedupReset(&e->rfDedup);
	}

	if (e->rfPiHold && !holdStart)
	{
		if (header)
		{
			return SFR_RX_COPY;// one header goes out: the others would only add to the delay
		}
		e->rfPiHold = false;// the PI header, or the voice of a call that has none or whose PI header wasn't read
	}

	// Behind a header not sent yet (the key-up takes longer than 90 ms, or the hang's bursts go first), a copy would delay
	// all of the call
	if (header && !newCall && !holdStart && e->rfHdrWaits)
	{
		return SFR_RX_COPY;
	}

	if (!queuePush(e, b))
	{
		return SFR_RX_FULL;
	}

	queueAt(e, e->count - 1)->flags = (b->flags & SFR_BURST_FLAG_MCU_CRC) | (e->rfHeld ? SFR_BURST_FLAG_LATE : 0);

	if (terminator)
	{
		e->rfTermQueued = true;
		e->rfCall = false;// over: the next burst heard is a new call
	}

	return SFR_RX_REPEATED;
}

void sfrEngineRfFirst(sfrEngine_t *e, const sfrBurst_t *b)
{
	// Not for a call that is over, nor before bursts of an earlier one
	if ((!e->rfCall && (e->count == 0)) || (e->rfTail != 0))
	{
		return;
	}

	if (e->count >= SFR_QUEUE_SIZE)
	{
		e->count--;// the newest burst is lost, as any that finds the queue full
	}

	e->head = (e->head + SFR_QUEUE_SIZE - 1) % SFR_QUEUE_SIZE;
	e->count++;
	memcpy(queueAt(e, 0), b, sizeof(sfrBurst_t));
	queueAt(e, 0)->flags |= e->rfHeld ? SFR_BURST_FLAG_LATE : 0;
}

// The inbound call's LC from its embedded signaling (late entry: no header heard)
void sfrEngineRfLc(sfrEngine_t *e, const uint8_t *lc)
{
	memcpy(e->rfLc, lc, SFR_LC_LENGTH);
}

// A burst from the network for the outbound slot (hotspot). lc: the stream's LC for a voice burst when the host's
// embedded LC gave one (NULL otherwise). Returns 0, or the NAK reason
uint8_t sfrEngineNetBurst(sfrEngine_t *e, const sfrBurst_t *b, const uint8_t *lc, uint32_t nowMs)
{
	bool header = (b->kind == SFR_BURST_DATA) && (b->type == DMR_TYPE_VOICE_LC_HEADER);
	bool terminator = (b->kind == SFR_BURST_DATA) && (b->type == DMR_TYPE_TERMINATOR_LC);

	if (e->rfCall && ((nowMs - e->rfLastMs) > SFR_RF_LOSS_MS))
	{
		e->rfCall = false;
	}

	// Busy until the inbound call's terminator is repeated; what the network sends once it's queued goes out after it
	bool busy = e->rfBusy && !e->rfTermQueued;

	// The stream an RF call cut into stays refused until it ends (its terminator, a gap) or a new one starts
	if (e->netDropping && (header || ((nowMs - e->netLastMs) > SFR_NET_LOSS_MS)) && !busy)
	{
		e->netDropping = false;
	}

	e->netLastMs = nowMs;

	if (busy || e->netDropping)
	{
		if (terminator)
		{
			e->netDropping = false;
			e->netStream = false;
		}
		else
		{
			e->netStream = true;
			e->netDropping = true;
		}

		return SFR_MMDVM_NAK_RF_BUSY;
	}

	if (terminator && (e->count > 0))
	{
		const sfrBurst_t *tail = queueAt(e, e->count - 1);

		if ((tail->flags & SFR_BURST_FLAG_NET) && (tail->kind == b->kind) && (tail->type == b->type) &&
			(memcmp(tail->payload, b->payload, SFR_LC_LENGTH) == 0))
		{
			return 0;
		}
	}

	if (e->count >= SFR_QUEUE_SIZE)
	{
		return SFR_MMDVM_NAK_FULL;
	}

	if (header)
	{
		memcpy(e->netLc, b->payload, SFR_LC_LENGTH);
	}
	else if (lc != NULL)
	{
		memcpy(e->netLc, lc, SFR_LC_LENGTH);
	}

	uint8_t tail = (e->head + e->count) % SFR_QUEUE_SIZE;
	queuePush(e, b);
	e->queue[tail].flags |= SFR_BURST_FLAG_NET;
	if (b->kind == SFR_BURST_VOICE)
	{
		// A later call can arrive before this burst reaches the outbound slot.
		memcpy(e->queuedNetLc[tail], e->netLc, SFR_LC_LENGTH);
	}
	// A delayed terminator must not mark the newer network stream as finished.
	if (!terminator || !sfrLcKnown(e->netLc) || (memcmp(b->payload, e->netLc, SFR_LC_LENGTH) == 0))
	{
		e->netStream = !terminator;
	}

	return 0;
}

// MMDVM DMR_ABORT: what the network had queued is dropped
void sfrEngineNetAbort(sfrEngine_t *e)
{
	queueDropNet(e);
	e->netStream = false;
	e->netDropping = false;
	e->netTxOpen = false;
	e->netTxHeader = false;
	e->netVoiceOpen = false;
}

void sfrEngineFlush(sfrEngine_t *e)
{
	e->head = 0;
	e->count = 0;
	e->rfTail = 0;
}

bool sfrEngineEndHang(sfrEngine_t *e)
{
	if (!e->keyed || (e->count > 0) || e->rfCall || e->netStream)
	{
		return false;
	}

	e->keyed = false;
	return true;
}

static sfrTxAction_t voiceSilence(sfrEngine_t *e, sfrBurst_t *out)
{
	*out = (sfrBurst_t){ .kind = SFR_BURST_VOICE, .type = dmrVoiceFill(&e->netVoice),
		.length = SFR_VOICE_LENGTH, .flags = e->voiceOrigin };
	if (e->voiceOrigin)
	{
		e->netTxIndex = out->type;
	}
	memcpy(out->payload, DMR_VOICE_SILENCE, SFR_VOICE_LENGTH);
	return SFR_TX_BURST;
}

// Each time the outbound slot is next: what to send in it
sfrTxAction_t sfrEngineOutboundSlot(sfrEngine_t *e, uint32_t nowMs, sfrBurst_t *out)
{
	// An inbound call lost without its terminator
	if (e->rfCall && ((nowMs - e->rfLastMs) > SFR_RF_LOSS_MS))
	{
		e->rfCall = false;
		e->rfTot = false;
	}

	if (e->rfBusy && !e->rfCall && !queueHas(e, 0))
	{
		e->rfBusy = false;// all of it has been repeated
	}

	// A data call is sent once it's over (no burst for SFR_DATA_HOLD_GAP_MS), all of it, from its first burst. Until
	// then the repeater doesn't send (it stops if it was: its hang time, the network's traffic it dropped)
	if (e->rfHold && (!e->rfCall || ((nowMs - e->rfLastMs) > SFR_DATA_HOLD_GAP_MS)))
	{
		e->rfHold = false;
	}

	if (e->rfPiHold && ((nowMs - e->rfLastMs) > SFR_PI_HOLD_MS))
	{
		e->rfPiHold = false;
	}

	if (sfrEngineHolding(e))
	{
		if (e->keyed)
		{
			e->keyed = false;
			return SFR_TX_END;
		}

		return SFR_TX_NONE;
	}

	if (e->netStream && ((nowMs - e->netLastMs) > SFR_NET_LOSS_MS))
	{
		e->netStream = false;
		e->netDropping = false;
	}

	sfrBurst_t *b = NULL;
	bool net = false, header = false, terminator = false;

	// Check ownership in playout order, not against the most recently received header.
	while (e->count > 0)
	{
		b = queueAt(e, 0);
		net = (b->flags & SFR_BURST_FLAG_NET) != 0;
		header = net && isLcBurst(b) && (b->type == DMR_TYPE_VOICE_LC_HEADER);
		terminator = net && isLcBurst(b) && (b->type == DMR_TYPE_TERMINATOR_LC);
		bool repeatedHeader = header && e->netTxOpen && e->netTxHeader && (e->netTxIndex != 6) &&
			(memcmp(b->payload, e->netTxLc, SFR_LC_LENGTH) == 0);
		bool keep = !terminator || (e->netTxOpen && (!e->netTxHeader ||
			(memcmp(b->payload, e->netTxLc, SFR_LC_LENGTH) == 0)));
		bool orphanVoice = net && (b->kind == SFR_BURST_VOICE) &&
			(!e->netVoiceOpen || (e->voiceOrigin != SFR_BURST_FLAG_NET));
		bool lateVoice = e->netVoiceOpen && !(b->flags & SFR_BURST_FLAG_LATE) &&
			((b->flags & SFR_BURST_FLAG_NET) == e->voiceOrigin) &&
			(b->kind == SFR_BURST_VOICE) &&
			dmrVoiceLate(&e->netVoice, b->type);
		if (!orphanVoice && !repeatedHeader && keep && !lateVoice)
		{
			break;
		}
		if (!net && (e->rfTail != 0))
		{
			e->rfTail--;
		}
		e->head = (e->head + 1) % SFR_QUEUE_SIZE;
		e->count--;
		b = NULL;
		header = false;
		terminator = false;
	}

	bool handoff = header && e->netTxOpen && e->netTxHeader &&
		((e->netTxIndex != 6) || (memcmp(b->payload, e->netTxLc, SFR_LC_LENGTH) != 0));
	bool localEnd = handoff || ((b == NULL) && !e->netStream);

	if (e->netTxOpen && (terminator || (localEnd && e->netTxHeader)))
	{
		if (e->netTxIndex < 5)
		{
			voiceSilence(e, out);
			e->lastTrafficMs = nowMs;
			return SFR_TX_BURST;
		}
		e->netTxOpen = false;
		e->netTxHeader = false;
		e->netVoiceOpen = false;
		if (localEnd)
		{
			*out = (sfrBurst_t){ .kind = SFR_BURST_DATA, .type = DMR_TYPE_TERMINATOR_LC,
				.length = SFR_LC_LENGTH, .flags = SFR_BURST_FLAG_NET };
			memcpy(out->payload, e->netTxLc, SFR_LC_LENGTH);
			e->lastTrafficMs = nowMs;
			return SFR_TX_BURST;
		}
	}

	if (b != NULL)
	{
		uint8_t origin = b->flags & SFR_BURST_FLAG_NET;
		bool voiceHeader = isLcBurst(b) && (b->type == DMR_TYPE_VOICE_LC_HEADER);
		bool voiceTerminator = isLcBurst(b) && (b->type == DMR_TYPE_TERMINATOR_LC);

		// Bursts wait in the queue: one lost before this one would close up, and the receivers count the superframe on.
		// A lost burst leaves the queue shorter. One with a wrong number doesn't, and would add to the call's delay
		if ((b->flags & SFR_BURST_FLAG_LATE) != 0)
		{
			if ((b->kind == SFR_BURST_VOICE) && ((e->count <= e->txDepth) || e->rfTermQueued) &&
			    (e->txSkipped < ((b->type + 6 - e->txNext) % 6)))
			{
				e->txSkipped++;
				return SFR_TX_IDLE;
			}
			if (b->kind == SFR_BURST_VOICE)
			{
				e->txNext = (b->type + 1) % 6;
			}
			else
			{
				e->txNext = 0;
				e->txDepth = e->count;
			}
			e->txSkipped = 0;
			e->netVoiceOpen = false;
		}
		else if (e->cfg.role == SFR_ROLE_HOTSPOT)
		{
			if (e->netVoiceOpen && (origin == e->voiceOrigin) &&
					((b->kind == SFR_BURST_VOICE && dmrVoiceNeedsFill(&e->netVoice, b->type)) ||
					 (voiceTerminator && dmrVoiceNeedsFill(&e->netVoice, 0))))
			{
				voiceSilence(e, out);
				e->lastTrafficMs = nowMs;
				return SFR_TX_BURST;
			}

			if (b->kind == SFR_BURST_VOICE)
			{
				e->netVoiceOpen = true;
				e->voiceOrigin = origin;
				dmrVoicePlayed(&e->netVoice, b->type);
			}
			else if (voiceHeader)
			{
				e->netVoiceOpen = true;
				e->voiceOrigin = origin;
				dmrVoicePlayed(&e->netVoice, 5);
			}
			else if (voiceTerminator && (origin == e->voiceOrigin))
			{
				e->netVoiceOpen = false;
			}
		}

		bool tail = (origin == 0) && (e->rfTail != 0);// a call's before the one being heard

		if (tail)
		{
			e->rfTail--;
		}

		memcpy(out, b, sizeof(sfrBurst_t));

		if (out->kind == SFR_BURST_VOICE)
		{
			if (net)
			{
				e->netTxOpen = true;
				e->netTxIndex = out->type;
			}
			if (!tail)
			{
				memcpy(e->txLc, (origin ? e->queuedNetLc[e->head] : e->rfLc), SFR_LC_LENGTH);
			}
			e->txLcOrigin = origin;
			e->hangVoice = sfrLcKnown(e->txLc) && dmr_lc_is_voice(e->txLc);
		}
		else if (isLcBurst(out))
		{
			if (header)
			{
				e->netTxOpen = true;
				e->netTxHeader = true;
				e->netTxIndex = 6;
				memcpy(e->netTxLc, out->payload, SFR_LC_LENGTH);
			}
			memcpy(e->txLc, out->payload, SFR_LC_LENGTH);
			e->txLcOrigin = origin;
			e->hangVoice = sfrLcKnown(e->txLc) && dmr_lc_is_voice(e->txLc);
		}
		else
		{
			e->hangVoice = false;
		}
		e->head = (e->head + 1) % SFR_QUEUE_SIZE;
		e->count--;

		// The MMDVM busy flag ends when the inbound call's terminator has been repeated, not with the hang time
		if ((origin == 0) && !tail && (out->kind == SFR_BURST_DATA) && (out->type == DMR_TYPE_TERMINATOR_LC))
		{
			e->rfCall = false;
			e->rfBusy = false;
		}

		e->keyed = true;
		e->lastTrafficMs = nowMs;

		return SFR_TX_BURST;
	}

	if (e->keyed)
	{
		if (e->netVoiceOpen && (e->voiceOrigin || e->rfTermQueued) && dmrVoiceNeedsFill(&e->netVoice, 0))
		{
			voiceSilence(e, out);
			e->lastTrafficMs = nowMs;
			return SFR_TX_BURST;
		}

		// Gaps in a call (a burst lost on the inbound slot, the host late) are filled with idle bursts
		if ((e->rfCall && !e->rfTot) || e->netStream)
		{
			if (e->netVoiceOpen)
			{
				e->netTxIndex = 0;	// the terminator must follow a complete voice superframe, not this idle gap
			}
			if (e->txSkipped < 6)
			{
				e->txSkipped++;
			}
			return SFR_TX_IDLE;
		}
		if ((nowMs - e->lastTrafficMs) < e->cfg.hangMs)
		{
			if (e->hangVoice)
			{
				memset(out, 0, sizeof(*out));
				out->kind = SFR_BURST_DATA;
				out->type = DMR_TYPE_TERMINATOR_LC;
				out->length = DMR_LC_FULL_BYTES;
				out->flags = SFR_BURST_FLAG_MCU_CRC;
				dmr_lc_encode_full(e->txLc, DMR_RS_MASK_TERMINATOR, out->payload);
				return SFR_TX_BURST;
			}
			return SFR_TX_IDLE;
		}

		e->keyed = false;
		e->netTxOpen = false;
		e->netTxHeader = false;
		e->netVoiceOpen = false;

		return SFR_TX_END;
	}

	return SFR_TX_NONE;
}

uint8_t sfrEngineSpace(const sfrEngine_t *e)
{
	return (uint8_t)(SFR_QUEUE_SIZE - e->count);
}

void sfrUplinkReset(sfrUplink_t *u)
{
	memset(u, 0, sizeof(*u));
	u->lastSeq = 5;
}

static bool uplinkClose(sfrUplink_t *u)
{
	bool announced = u->open && u->headerSent;

	u->open = false;
	u->headerSent = false;
	u->voiceSent = false;
	u->lastSeq = 5;
	return announced;
}

static void uplinkOpen(sfrUplink_t *u, uint32_t nowMs)
{
	u->open = true;
	u->headerSent = false;
	u->voiceSent = false;
	u->lastSeq = 5;
	u->lastMs = nowMs;
}

uint8_t sfrUplinkBurst(sfrUplink_t *u, const sfrBurst_t *b, const uint8_t *callLc, uint32_t nowMs, uint8_t *fillFirst)
{
	bool header = (b->kind == SFR_BURST_DATA) && (b->type == DMR_TYPE_VOICE_LC_HEADER);
	bool terminator = (b->kind == SFR_BURST_DATA) && (b->type == DMR_TYPE_TERMINATOR_LC);
	uint8_t actions = SFR_UP_SEND;

	if (u->open && ((nowMs - u->lastMs) > SFR_UPLINK_LOST_MS))
	{
		if (uplinkClose(u))
		{
			actions |= SFR_UP_LOST_FIRST;
		}
	}

	// The extra terminators radios send after the first go up as they are
	if (terminator && !u->open && ((nowMs - u->lastMs) <= SFR_UPLINK_LOST_MS))
	{
		u->lastMs = nowMs;
		return SFR_UP_SEND;
	}

	if (header)
	{
		if (u->open && u->headerSent &&
			(u->voiceSent || (memcmp(u->lc, b->payload, SFR_LC_LENGTH) != 0)))
		{
			uplinkClose(u);
			actions |= SFR_UP_LOST_FIRST;
		}
		if (!u->open)
		{
			uplinkOpen(u, nowMs);
		}
		memcpy(u->lc, b->payload, SFR_LC_LENGTH);
		u->headerSent = true;
		u->voiceSent = false;
		u->lastSeq = 5;
		u->lastMs = nowMs;
		return actions;
	}

	if ((b->kind != SFR_BURST_VOICE) && !terminator)
	{
		if (u->open)
		{
			u->lastMs = nowMs;
		}
		return actions;
	}

	if (!u->open)
	{
		uplinkOpen(u, nowMs);
	}

	uint32_t elapsed = nowMs - u->lastMs;

	u->lastMs = nowMs;
	if (terminator)
	{
		if (!uplinkClose(u))
		{
			return actions & SFR_UP_LOST_FIRST;
		}
		return actions;
	}

	if (b->type > 5)
	{
		return actions & SFR_UP_LOST_FIRST;
	}

	if (!u->headerSent)
	{
		if ((callLc == NULL) || !sfrLcKnown(callLc))
		{
			return actions & SFR_UP_LOST_FIRST;
		}
		memcpy(u->lc, callLc, SFR_LC_LENGTH);
		u->headerSent = true;
		u->lastSeq = 5;
		u->voiceSent = false;
		actions |= SFR_UP_HEADER_FIRST;
	}

	uint8_t expected = (uint8_t)((u->lastSeq + 1) % 6);

	if (!u->voiceSent)
	{
		if (b->type != 0)
		{
			*fillFirst = 0;
			actions |= SFR_UP_FILL;
		}
	}
	else if (b->type != expected)
	{
		uint8_t missing = (uint8_t)((b->type + 6 - expected) % 6);

		if ((missing > 0) && ((elapsed + 30U) >= ((uint32_t)(missing + 1) * 60U)))
		{
			*fillFirst = expected;
			actions |= SFR_UP_FILL;
		}
		else
		{
			return actions & SFR_UP_LOST_FIRST;
		}
	}

	u->lastSeq = b->type;
	u->voiceSent = true;
	return actions;
}

void sfrUplinkTouch(sfrUplink_t *u, uint32_t nowMs)
{
	if (u->open)
	{
		u->lastMs = nowMs;
	}
}

bool sfrUplinkLost(sfrUplink_t *u, uint32_t nowMs)
{
	if (u->open && ((nowMs - u->lastMs) > SFR_UPLINK_LOST_MS))
	{
		return uplinkClose(u);
	}

	return false;
}

// RS(12,9), the parity masked, or without its mask
static bool rs129Ok(const uint8_t *info, uint8_t mask)
{
	uint8_t p[3];

	dmr_rs129_parity(info, p);
	uint8_t d = info[9] ^ p[0];

	return ((d == 0) || (d == mask)) && ((info[10] ^ p[1]) == d) && ((info[11] ^ p[2]) == d);
}

// CRC-CCITT of the first 10 octets (B.3.7, fec/crc16.h), stored MSB first, masked or without its mask
static bool crc16Ok(const uint8_t *info, uint16_t mask)
{
	return dmr_crc16_ok(info, mask) || dmr_crc16_ok(info, 0);
}

// The checksum masked as on air, or without its mask (in case the HR-C6000 takes it off in its RX RAM)
bool sfrDataBurstCrcOk(uint8_t dataType, const uint8_t *info)
{
	switch (dataType)
	{
		case DMR_TYPE_VOICE_LC_HEADER:
			return rs129Ok(info, 0x96);
		case DMR_TYPE_TERMINATOR_LC:
			return rs129Ok(info, 0x99);
		case DMR_TYPE_PI_HEADER:
			return crc16Ok(info, DMR_CRC_MASK_PI);
		case DMR_TYPE_CSBK:
			return crc16Ok(info, DMR_CRC_MASK_CSBK);
		case DMR_TYPE_MBC_HEADER:
			return crc16Ok(info, DMR_CRC_MASK_MBC_HDR);
		case DMR_TYPE_DATA_HEADER:
			return crc16Ok(info, DMR_CRC_MASK_DATA_HDR);
		default:
			return true;
	}
}

// Bits 108-155 of a burst: the low nibble of byte 13, bytes 14-18, the high nibble of byte 19
static uint64_t rawMiddle(const uint8_t *frame)
{
	uint64_t v = (uint64_t)(frame[13] & 0x0F);

	for (int i = 14; i <= 18; i++)
	{
		v = (v << 8) | frame[i];
	}

	return (v << 4) | (frame[19] >> 4);
}

static int bitErrors(uint64_t a, uint64_t b)
{
	uint64_t x = a ^ b;
	int n = 0;

	while (x != 0)
	{
		x &= (x - 1);
		n++;
	}

	return n;
}

static inline bool rawBit(const uint8_t *frame, int n)
{
	return ((frame[n >> 3] >> (7 - (n & 7))) & 1) != 0;
}

// BPTC(196,96) without error correction (the checksum is checked after): the 96 data bits out of info bits 0-97 and
// 166-263. Data bit n is matrix row 0 columns 3-10 (n < 8), then rows 1-8 columns 0-10; matrix position m (1 + 15 *
// row + column) is sent as info bit (m * 181) mod 196.
static void bptcExtract(const uint8_t *frame, uint8_t *info)
{
	memset(info, 0, 12);

	for (int n = 0; n < 96; n++)
	{
		int row = (n < 8) ? 0 : (1 + ((n - 8) / 11));
		int column = (n < 8) ? (n + 3) : ((n - 8) % 11);
		int sent = ((1 + (15 * row) + column) * 181) % 196;

		if (rawBit(frame, (sent < 98) ? sent : (sent + 68)))
		{
			info[n >> 3] |= (uint8_t)(0x80 >> (n & 7));
		}
	}
}

// Sync patterns (48 bits), in sfrSync_t order, voice and data
static const uint64_t RAW_VOICE_SYNC[4] = { 0x7F7D5DD57DFDULL, 0x755FD7DF75F7ULL, 0x5D577F7757FFULL, 0x7DFFD5F55D5FULL };
static const uint64_t RAW_DATA_SYNC[4]  = { 0xD5D7F77FD757ULL, 0xDFF57D75DF5DULL, 0xF7FDD5DDFD55ULL, 0xD7557F5FF7F5ULL };

uint8_t sfrRawClassify(const uint8_t *frame, uint8_t colorCode, uint8_t *dataType, uint8_t *info, uint8_t *sync)
{
	uint64_t middle = rawMiddle(frame);

	for (int s = 0; s < 4; s++)
	{
		if (bitErrors(middle, RAW_DATA_SYNC[s]) <= SFR_RAW_MAX_SYNC_ERRORS)
		{
			// The slot type's Golay(20,8) is systematic: color code bits 98-101, data type 102-105
			uint8_t cc = (frame[12] >> 2) & 0x0F;
			uint8_t dt = (uint8_t)(((frame[12] & 0x03) << 2) | (frame[13] >> 6));

			*sync = (uint8_t)s;

			if ((cc != colorCode) || (dt > DMR_TYPE_RATE_1) || (dt == DMR_TYPE_RATE_3_4) || (dt == DMR_TYPE_RATE_1))
			{
				return SFR_RAW_NONE;// (rate 3/4 and 1 aren't BPTC: the HR-C6000's info bits are used for them)
			}

			bptcExtract(frame, info);

			if (!sfrDataBurstCrcOk(dt, info))
			{
				return SFR_RAW_NONE;
			}

			*dataType = dt;
			return SFR_RAW_DATA;
		}

		if (bitErrors(middle, RAW_VOICE_SYNC[s]) <= SFR_RAW_MAX_SYNC_ERRORS)
		{
			*sync = (uint8_t)s;
			return SFR_RAW_VOICE_A;
		}
	}

	// EMB: color code in bits 108-111
	if (((frame[13] & 0x0F)) == colorCode)
	{
		return SFR_RAW_VOICE_EMB;
	}

	return SFR_RAW_NONE;
}

void sfrRawAmbe(const uint8_t *frame, uint8_t *ambe)
{
	memcpy(ambe, frame, 13);
	ambe[13] = (frame[13] & 0xF0) | (frame[19] & 0x0F);
	memcpy(ambe + 14, frame + 20, 13);
}

uint8_t sfrLcBurstGuess(uint8_t reportedType, const uint8_t *info, const uint8_t *callLc, bool voiceSinceHeader)
{
	if (!sfrLcKnown(callLc) || (reportedType > DMR_TYPE_TERMINATOR_LC) || (memcmp(info, callLc, 5) != 0))
	{
		return 0xFF;
	}

	if (sfrDataBurstCrcOk(reportedType, info) && (reportedType != DMR_TYPE_PI_HEADER))
	{
		return 0xFF;// good as it is
	}

	return voiceSinceHeader ? DMR_TYPE_TERMINATOR_LC : DMR_TYPE_VOICE_LC_HEADER;
}

bool sfrMmdvmTrigger(bool simplexFlag, uint32_t rxFreq, uint32_t txFreq)
{
	return (!simplexFlag) && (rxFreq != 0) && (rxFreq == txFreq);
}

int sfrMmdvmVersionSuffix(const sfrConfig_t *cfg, char *buf, size_t size)
{
	// Not snprintf: it would be the image's only use of the C library's printf, and of the allocator behind it
	const char *const parts[2] = { (cfg->inboundSlot == 0) ? " SFR TS1>TS2 " : " SFR TS2>TS1 ",
				       sfrFramingName(cfg->framing) };
	size_t n = 0;

	for (int i = 0; i < 2; i++)
	{
		for (const char *s = parts[i]; *s != '\0'; s++, n++)
		{
			if (n + 1 < size)
			{
				buf[n] = *s;
			}
		}
	}
	if (size > 0)
	{
		buf[(n < size) ? n : (size - 1)] = '\0';
	}
	return (int)n;	// the whole length, as snprintf gave: past size - 1 says the text was cut
}

#endif // HAS_SFR

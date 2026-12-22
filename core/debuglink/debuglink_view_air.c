// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The air section: the air interface provider's receive counters (airp.*), the data service's TX queue
// (docs/spec/dmr-data.md 12), its post-TX guard, and zone sharing (docs/spec/zone-share.md). "airq.built=0" without
// the queue; "zs.built=0" without zone sharing
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_DMR_AIR_QUEUE
#include "dmr/dmrAirQueue.h"
#endif
#if CONFIG_DMR_DATA_CORE
#include "dmr/dmrDataService.h"
#endif
#if CONFIG_ZONE_SHARE
#include "dmr/zone_share_api.h"
#endif
#if CONFIG_AIR
#include "board.h"
#if CONFIG_AIR_RX_ADAPT
#include "air/air_softmodem.h"

// A DCS code's three octal digits (9 bits) as the decimal number that reads the same: the formatter has no %o
static unsigned dcs_octal(uint16_t c)
{
	return ((c >> 6) & 7u) * 100u + ((c >> 3) & 7u) * 10u + (c & 7u);
}
#endif
#endif

void debuglink_view_air(dl_text_t *t)
{
#if CONFIG_AIR
	air_rx_counts_t rc;

	// The air interface provider's receive side in the open P25 / NXDN / YSF session (hal_air.h air_rx_counts_t):
	// airp.open=0 while none is open or the provider doesn't count
	if (board.air != NULL && board.air->rx_counts != NULL && board.air->rx_counts(&rc)) {
		dl_text(t, "airp.open=1\nairp.records=%u\nairp.synced=%u\nairp.halves=%u\nairp.overruns=%u\nairp.chunks=%u\n"
			"airp.copy_restarts=%u\nairp.tx_slots=%u\nairp.tx_underruns=%u\nairp.tx_stalls=%u\n",
			(unsigned)rc.records, (unsigned)rc.synced, (unsigned)rc.halves, (unsigned)rc.overruns,
			(unsigned)rc.chunks, (unsigned)rc.copy_restarts, (unsigned)rc.tx_slots,
			(unsigned)rc.tx_underruns, (unsigned)rc.tx_stalls);
		if (board.air->rx_load != NULL) {
			uint32_t work, span;

			// What receive costs the MCU since the session opened: work / span is the share of the CPU
			if (board.air->rx_load(&work, &span))
				dl_text(t, "airp.rx_work_us=%u\nairp.rx_span_us=%u\n", (unsigned)work, (unsigned)span);
		}
		if (rc.lost_ms != 0) {
			dl_text(t, "airp.copy_lost_ms=%u\nairp.copy_lost_regs=%x,%x,%x,%x\n", (unsigned)rc.lost_ms,
				(unsigned)rc.lost_regs[0], (unsigned)rc.lost_regs[1], (unsigned)rc.lost_regs[2],
				(unsigned)rc.lost_regs[3]);
		}
	} else {
		dl_text(t, "airp.open=0\n");
	}
#if CONFIG_AIR_RX_ADAPT
	{
		air_softmodem_adapt_view_t v;

		// The soft modem's adaptive receive options (air-interface.md 6.3): which run, the equalizer's center tap
		// (x 16384), the tone notched (Hz x 10), the DCS code taken off (octal digits as 9 bits, 0x8000 inverted)
		air_softmodem_adapt_get(&v);
		dl_text(t, "airx.opts=%u\nairx.off=%u\nairx.eq_center=%d\nairx.eq_resets=%u\nairx.tone_dhz=%u\n"
			"airx.tone_blocks=%u\nairx.tone_picks=%u\nairx.dcs=%03u\nairx.dcs_inverted=%u\nairx.dcs_amp=%u\n"
			"airx.dcs_locks=%u\n", v.opts, air_softmodem_adapt_off, v.eq_center, v.eq_resets, v.tone_dhz,
			v.tone_blocks, v.tone_picks, dcs_octal(v.dcs_code), (v.dcs_code & 0x8000u) != 0, v.dcs_amp, v.dcs_locks);
	}
#endif
#endif
#if CONFIG_DMR_AIR_QUEUE
	airqStats_t q;

	airqGetStats(&q);
	// Depth in packets and in octets now, and the most of each since start: what sizes DMR_AIR_QUEUE_BYTES
	dl_text(t, "airq.built=1\nairq.depth=%u\nairq.bytes=%u\nairq.high=%u\nairq.high_bytes=%u\nairq.capacity=%u\n",
		q.depth, q.bytes, q.highWater, q.highWaterBytes, q.capacity);
	dl_text(t, "airq.queued=%u\nairq.full=%u\nairq.sent=%u\nairq.failed=%u\n", (unsigned)q.queued,
		(unsigned)q.refusedFull, (unsigned)q.sent, (unsigned)q.failed);
	dl_text(t, "airq.gave_up=%u\nairq.aged=%u\nairq.other=%u\nairq.waits=%u\nairq.chained=%u\n", (unsigned)q.gaveUp,
		(unsigned)q.aged, (unsigned)q.other, (unsigned)q.serviceBusy, (unsigned)q.chained);
#else
	dl_text(t, "airq.built=0\n");
#endif
#if CONFIG_DMR_DATA_CORE
	dmrDataStats_t d;

	dmrDataServiceGetStats(&d);
	dl_text(t, "data.tx_guarded=%u\ndata.tx_guard_ms=%u\ndata.tx_chain=%u\n", (unsigned)d.txGuarded,
		dmrDataServiceTxGuardMs(), dmrDataServiceTxChain());
	dl_text(t, "data.ip_cnf_rate=%s\n", dmrDataServiceIpConfirmedRate() == DMR_TYPE_RATE_1_2 ? "1/2" :
		dmrDataServiceIpConfirmedRate() == DMR_TYPE_RATE_1 ? "1" : "3/4");
	// Transmissions that carried more than one IP packet, and the packets after the first in them
	dl_text(t, "ip.chains=%u\nip.chained=%u\n", (unsigned)d.ipChains, (unsigned)d.ipChained);
#endif
#if CONFIG_ZONE_SHARE
	zone_share_stats_t z;
	zone_share_offer_t o;

	zone_share_get_stats(&z);
	bool pending = zone_share_offer(&o, NULL);
	dl_text(t, "zs.built=1\nzs.offers=%u\nzs.send_state=%u\nzs.offer_pending=%u\nzs.offer_src=%u\n",
		zone_share_offers(), (unsigned)zone_share_send_state(), pending, pending ? (unsigned)o.src : 0u);
	dl_text(t, "zs.rx_messages=%u\nzs.rx_bad=%u\nzs.rx_busy=%u\nzs.rx_off=%u\n", (unsigned)z.rxMessages,
		(unsigned)z.rxBad, (unsigned)z.rxBusy, (unsigned)z.rxOff);
	dl_text(t, "zs.offered=%u\nzs.rate_limited=%u\nzs.expired=%u\n", (unsigned)z.offers, (unsigned)z.rateLimited,
		(unsigned)z.expired);
	dl_text(t, "zs.sends=%u\nzs.sent=%u\nzs.send_failed=%u\nzs.requests=%u\nzs.refusals=%u\nzs.last_refusal=%u\n",
		(unsigned)z.sends, (unsigned)z.sent, (unsigned)z.sendFailed, (unsigned)z.requests, (unsigned)z.refusals,
		zone_share_last_refusal());
#else
	dl_text(t, "zs.built=0\n");
#endif
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The ysf sections, together more than one reply holds: YSF on the channel (docs/spec/ysf.md 5, core/radio/radio_ysf.h).
// ysf: the call heard, who we are on air (the callsign and the radio ID, with where the ID came from), the DG-IDs,
// positions, what the board's provider gives YSF, the engine's counters. ysf_rx: the full-rate voice path's counters
// (VW; DN's voice path is the DMR side's, dmr_stats, ambe.*) and the soft modem's receive options. ysf_rooms: rooms.
// "ysf.built=0" without CONFIG_YSF
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_YSF
#include "radio/radio_ysf.h"
#include "codeplug/codeplug.h"
#include "imbe/imbeVoice.h"
#endif
#if CONFIG_AIR_RX_ADAPT
#include "air/air_softmodem.h"
#endif

void debuglink_view_ysf(const radio_view_t *v, dl_text_t *t)
{
#if CONFIG_YSF
	const radio_ysf_view_t *y = &v->ysf;
	radio_ysf_settings_t s;
	radio_ysf_stats_t c;
	char rid[RADIO_YSF_RID_LEN + 1], call[RADIO_YSF_CALL_LEN + 1];
	bool weak;

	// The call heard now, or the last one (on=0: the engine is not running on this channel)
	dl_text(t, "ysf.\1built=1\non=%u\nrx=%u\nplayed=%u\nlate=%u\nnot_dn=%u\n",
		(y->flags & RADIO_YSF_ON) != 0, (y->flags & RADIO_YSF_RX) != 0, (y->flags & RADIO_YSF_PLAYED) != 0,
		(y->flags & RADIO_YSF_LATE) != 0, (y->flags & RADIO_YSF_NOT_DN) != 0);
	dl_text(t, "ysf.\1src=%s\nsrc_rid=%s\ndgid=%u\ntx=%u\ndeny=%u\n", y->src, y->src_rid, y->dgid, y->tx,
		v->tx_deny);
	// Who we are on air. rid_weak=1: no usable MCU unique ID, the RID is the fallback and may not be unique
	radio_ysf_rid(rid, &weak);
	radio_ysf_callsign(call);
	dl_text(t, "ysf.\1rid=%s\nrid_weak=%u\ncallsign=%s\n", rid, weak, call);
	// What the board's provider gives YSF (AIR_FIT_*: 1 receive, 2 transmit, 4 soft values, 32768 untested)
	dl_text(t, "ysf.fit=%u\n", (unsigned)radio_ysf_fit());
	radio_ysf_settings(&s);
	dl_text(t, "ysf.\1tx_dgid=%u\nrx_dgid=%u\nrun.tx_dgid=%u\nrun.rx_dgid=%u\n", s.tx_dgid, s.rx_dgid,
		y->tx_dgid, y->rx_dgid);
	// Sending VW (else DN): the RAM setting and in force; rx_vw: the call heard is VW
	dl_text(t, "ysf.\1tx_vw=%u\nrun.tx_vw=%u\nrx_vw=%u\n", s.tx_vw, y->tx_vw, y->rx_vw);
	// The caller's position (DN) with its range from us when ours is known; ours in our next DN call
	dl_text(t, "ysf.\1gps=%u\nrun.tx_gps=%u\n", y->gps_valid, y->tx_gps);
	if (y->gps_valid) {
		dl_text_deg(t, "ysf.gps_lat", y->gps_lat);
		dl_text_deg(t, "ysf.gps_lon", y->gps_lon);
	}
	if (y->gps_range)
		dl_text(t, "ysf.gps_\1dist_m=%u\nbearing=%u\n", (unsigned)y->gps_dist_m, y->gps_bearing);
	radio_ysf_stats(&c);
	dl_text(t, "ysf.\1begins=%u\nbegin_fails=%u\nrx_calls=%u\ntx_calls=%u\ntx_filler=%u\n",
		(unsigned)c.begins, (unsigned)c.begin_fails, (unsigned)c.air.rx_calls, (unsigned)c.air.tx_calls,
		(unsigned)c.air.tx_filler);
	dl_text(t, "ysf.\1frames=%u\nfich_fail=%u\ncsd_fail=%u\ndch_fail=%u\nvoice=%u\n",
		(unsigned)c.frames, (unsigned)c.fich_fail, (unsigned)c.csd_fail, (unsigned)c.dch_fail, (unsigned)c.voice);
	// fec_bits: bits the FICH, CSD and DCH decoders corrected; vch_fixed: voice bits the three copies' vote fixed
	dl_text(t, "ysf.\1voice_held=%u\nfec_bits=%u\nvch_fixed=%u\nrx_chunks=%u\n", (unsigned)c.voice_held,
		(unsigned)c.fec_bits, (unsigned)c.vch_fixed, (unsigned)c.air.rx_chunks);
	dl_text(t, "ysf.tx_\1underruns=%u\nsyms=%u\nfailed=%u\n", (unsigned)c.air.tx_underruns,
		(unsigned)c.air.tx_syms, (unsigned)c.air.tx_failed);
#if CONFIG_YSF_GM
	dl_text(t, "ysf.gm_packets=%u\nysf.sms_rx=%u\nysf.sms_tx=%u\nysf.ack_rx=%u\nysf.ack_tx=%u\n",
		(unsigned)c.gm_packets, (unsigned)c.sms_rx, (unsigned)c.sms_tx, (unsigned)c.ack_rx, (unsigned)c.ack_tx);
#endif
#else
	(void)v;
	dl_text(t, "ysf.built=0\n");
#endif
}

void debuglink_view_ysf_rx(dl_text_t *t)
{
#if CONFIG_YSF
	radio_ysf_stats_t c;

	radio_ysf_stats(&c);
	// VW voice frames, the bits their codes corrected; the PCM stream handed between the vocoders, voice frames that came
	// before it was. The full-rate voice path's counters (imbeVoice.h)
	imbe_voice_stats_t iv;

	imbeVoiceGetStats(&iv);
	dl_text(t, "ysf.\1vw=%u\nvw_bits=%u\nvoice_switches=%u\nvoice_waits=%u\n", (unsigned)c.vw,
		(unsigned)c.vw_bits, (unsigned)c.voice_switches, (unsigned)c.voice_waits);
	dl_text(t, "ysf.vw_\1frames=%u\nbad=%u\nconcealed=%u\nunderruns=%u\noverflows=%u\n",
		(unsigned)iv.rx_frames, (unsigned)iv.rx_bad, (unsigned)iv.rx_concealed, (unsigned)iv.rx_underruns,
		(unsigned)iv.rx_overflows);
	dl_text(t, "ysf.vw_\1peak=%u\ntx_encoded=%u\ntx_dropped=%u\nmic_peak=%u\n", (unsigned)iv.rx_peak,
		(unsigned)iv.tx_encoded, (unsigned)iv.tx_dropped, (unsigned)iv.tx_mic_peak);
	// V/D mode 1: its voice frames, the bits their codes corrected, and those whose first word failed. Many with a
	// strong signal would say its frame is not the DMR side's (ysf.md 3.6)
	dl_text(t, "ysf.\1vd1=%u\nvd1_bits=%u\nvd1_bad=%u\n", (unsigned)c.vd1, (unsigned)c.vd1_bits,
		(unsigned)c.vd1_bad);
#if CONFIG_AIR_RX_ADAPT
	// The soft modem's equalizer and tone notch (ysf.md 5.4): running now (rx_eq, rx_tone_on), the tone notched in
	// Hz (0.0 none), the center tap, and what the bench turned off (op 45's third byte)
	air_softmodem_adapt_view_t a;

	air_softmodem_adapt_get(&a);
	dl_text(t, "ysf.rx_\1eq=%u\ntone_on=%u\ntone=%u.%u\neq_center=%d\neq_resets=%u\n",
		(a.opts & AIR_RX_EQ) != 0, (a.opts & AIR_RX_TONE) != 0, a.tone_dhz / 10u, a.tone_dhz % 10u, a.eq_center,
		a.eq_resets);
	dl_text(t, "ysf.rx_\1tone_blocks=%u\ntone_picks=%u\nbench_off=%u\n", a.tone_blocks, a.tone_picks,
		air_softmodem_adapt_off);
#endif
#else
	dl_text(t, "ysf.built=0\n");
#endif
}

void debuglink_view_ysf_rooms(dl_text_t *t)
{
#if CONFIG_YSF
	// Rooms (ysf.md 9): what was asked (wx_asked counts commands sent), the node's last reply (wx_serial counts
	// them), the page of rooms held
	radio_ysf_wx_t w;

	radio_ysf_wx(&w);
	dl_text(t, "ysf.wx_\1asked=%u\nasked_cmd=%u\nserial=%u\nkind=%u\nconnected=%u\n",
		(unsigned)w.asked, w.asked_cmd, (unsigned)w.serial, w.kind, w.connected);
	dl_text(t, "ysf.wx_\1node=%s\nnode_call=%s\nroom=%s %s\nrooms=%u\nrooms_total=%u\n",
		w.node_name, w.node_call, w.room_id, w.room_name, w.rooms, w.rooms_total);
	// The last data transmission's first bytes in hex, how many it had, and its end marker + 1 (0 none): a node's
	// reply as it came, to check its layout against ysf.md 9.3
	{
		uint8_t raw[YSF_WX_HDR];
		uint16_t end, n = radio_ysf_wx_raw(raw, &end);

		dl_text(t, "ysf.wx_\1raw_len=%u\nraw_end=%u\nraw=", (unsigned)n, (unsigned)end);
		for (uint16_t i = 0; i < n && i < YSF_WX_HDR; i++)
			dl_text(t, "%02x", raw[i]);
		dl_text(t, "\n");
	}
#else
	dl_text(t, "ysf.built=0\n");
#endif
}

void debuglink_ysf_reset(void)
{
#if CONFIG_YSF
	radio_ysf_reset_stats();
	imbeVoiceResetStats();
#endif
}

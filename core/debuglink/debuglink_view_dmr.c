// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DMR parts of the debug link: the GET_VIEW sections dmr, dmr_call, dmr_stats and dmr_modem, the voice path
// diagnostics lines and their counter reset. Kept apart from debuglink_view.c so DMR work can extend it on its own: add
// keys freely (new keys don't bump DL_VIEW_VERSION), keep the existing ones.
#include <string.h>
#include "config.h"
#include "board.h"
#include "debuglink/debuglink.h"
#if CONFIG_DMR
#include "dmr/call/dmr_call.h"
#include "dmr/ambe/ambeVoice.h"
#include "dsp/miclimit.h"
#include "radio/mic_gain.h"
#endif

#if CONFIG_DMR

static const char *dmr_state_key(uint8_t s)
{
	static const char *const names[] = { "idle", "rx", "rx_other", "tx_wait", "tx", "tx_ending",
					     "tx_data", "tx_permit" };
	return s < sizeof(names) / sizeof(names[0]) ? names[s] : "?";
}

static const char *phase_key(uint8_t p)
{
	static const char *const names[] = { "idle", "rx_voice", "rx_busy", "tx_access", "tx_wakeup", "tx_voice",
					     "tx_ending", "tx_denied", "tx_data", "tx_permit" };
	return p < sizeof(names) / sizeof(names[0]) ? names[p] : "?";
}

static const char *tx_error_key(uint8_t e)
{
	static const char *const names[] = { "ok", "no_modem", "busy", "no_repeater", "rejected", "timeout",
					     "stalled", "ceased", "crypt", "modem_fault", "trunked" };
	return e < sizeof(names) / sizeof(names[0]) ? names[e] : "?";
}

static void call(dl_text_t *t, const char *p, const radio_dmr_call_t *c)
{
	char k[24];

	dl_text(t, "%s.src=%u\n%s.dst=%u\n", p, (unsigned)c->src, p, (unsigned)c->dst);
	dl_text(t, "%s.group=%u\n%s.to_us=%u\n%s.encrypted=%u\n", p, c->group, p, c->to_us, p, c->encrypted);
	dl_text(t, "%s.emergency=%u\n%s.pi_header=%u\n", p, c->emergency, p, c->pi_header);
	dl_fmt(k, sizeof(k), "%s.src_name", p);
	dl_text_kv_str(t, k, c->src_name);
	dl_fmt(k, sizeof(k), "%s.dst_name", p);
	dl_text_kv_str(t, k, c->dst_name);
	// ETSI GPS Info (CONFIG_DMR_GPS): degrees with 7 decimals, the error code, range and bearing from us
	dl_text(t, "%s.gps_valid=%u\n", p, c->gps_valid);
	if (c->gps_valid) {
		char la[DL_DEG_LEN], lo[DL_DEG_LEN];
		dl_text(t, "%s.gps_lat=%s\n%s.gps_lon=%s\n%s.gps_err=%u\n", p, dl_deg(la, c->gps_lat), p, dl_deg(lo, c->gps_lon), p,
			c->gps_err);
		if (c->gps_range)
			dl_text(t, "%s.gps_dist_m=%u\n%s.gps_bearing=%u\n", p, (unsigned)c->gps_dist_m, p, c->gps_bearing);
	}
}

void debuglink_view_dmr(uint8_t part, const radio_view_t *v, dl_text_t *t)
{
	const radio_dmr_view_t *d = &v->dmr;
	const dmr_call_view_t *cv = dmr_call_view();	// single bytes only (the stack's task writes it)

	switch (part) {
	case 0:
		dl_text(t, "dmr.built=1\n");
		dl_text(t, "dmr.\1active=%u\ncodec=%u\nkilled=%u\n", d->active, d->codec, d->killed);
		// The modem plays and records the voice itself (CAP_MODEM_VOICE): no frames reach the voice layer
		dl_text(t, "dmr.modem_voice=%u\n", board_modem_voice() ? 1u : 0u);
		// The talk permit has a place in DMR here (dmr_configure): not where it can't sound on air nor before keying
		dl_text(t, "dmr.permit_tone=%u\n", (board.caps & CAP_BEEP_NOT_ON_AIR) == 0 ||
			!(RFOUNDRY_PACKET_MODEM && board.radio->dmr_wake_listen != NULL) ? 1u : 0u);
		// Our overs can carry a GPS Info LC (hal_dmr_modem_t.tx_no_gps_lc)
		dl_text(t, "dmr.tx_gps=%u\n", board.dmr != NULL && !board.dmr->tx_no_gps_lc ? 1u : 0u);
		// The vocoder's TX state: here, as dmr_stats (the counters) fills most of a reply
		{
			ambe_voice_stats_t a;
			ambeVoiceGetStats(&a);
			dl_text(t, "voice.tx_\1mic_peak=%u\ntest=%u\n", (unsigned)a.tx_mic_peak,
				ambeVoiceTestSignal() ? 1u : 0u);
			// The mic gain (DMR's) in force now; after it, the encoder's largest sample and the
			// limiter's lowest gain in the latest transmission (- before one). Here, not in features: that section
			// is at a reply's size
			dl_text(t, "voice.\1mic_pcm_db=%d\ntx_enc_peak=%u\n", radio_mic_pcm_db(), (unsigned)a.tx_enc_peak);
			// Blocks sent as silence while a beep played (the mic gate)
			dl_text(t, "voice.tx_mic_muted=%u\n", (unsigned)a.tx_mic_muted);
			if (a.tx_mic_low_q8 != 0) {
				dl_text(t, "voice.tx_mic_low_db=%d\n", miclimit_q8_db((uint16_t)a.tx_mic_low_q8));
			} else {
				dl_text(t, "voice.tx_mic_low_db=-\n");
			}
		}
		// Encode options (VOCODER_OPT_*): in force and supported; the codec's own word when the board reports it
		dl_text(t, "voice.enc_\1options=0x%X\nsupported=0x%X\n", (unsigned)ambeVoiceEncodeOptions(),
			(unsigned)ambeVoiceEncodeOptionsSupported());
		if (board.vocoder != NULL && board.vocoder->encode_flags != NULL) {
			dl_text(t, "voice.enc_flags=0x%X\n", (unsigned)board.vocoder->encode_flags());
		}
		dl_text(t, "dmr.state=%s\n", dmr_state_key(d->state));
		dl_text(t, "dmr.phase=%s\n", phase_key(cv->phase));
		dl_text(t, "dmr.tx_error=%s\n", tx_error_key(cv->tx_error));
		dl_text(t, "dmr.\1own_id=%u\ncc=%u\nts=%u\n", (unsigned)d->own_id, d->cc, d->ts);
		dl_text(t, "dmr.rx_\1cc=%u\nts=%u\n", d->rx_cc, d->rx_ts);
		char alias[DMR_TA_TEXT_MAX + 1];
		dmr_call_tx_alias(alias);
		dl_text(t, "dmr.tx_alias=%s\n", alias);
		dl_text(t, "dmr.tx_released=%u\n", (unsigned)d->tx_released);
		uint32_t slc, slc_bad;
		uint32_t slcs = dmr_call_short_lc(&slc, &slc_bad);
		dl_text(t, "dmr.\1rmo=%u\nrepeater_up=%u\ntscc=%u\nshort_lcs=%u\n", d->rmo, d->repeater_up, cv->tscc,
			(unsigned)slcs);
		// The channel's SFR role (sfrRole_t; sfr.md 4) and whether its repeater role has the modem
		uint8_t sfr_rx, sfr_cwid;
		radio_get_sfr_settings(&sfr_rx, &sfr_cwid);
		dl_text(t, "dmr.sfr_\1role=%u\nrpt=%u\nrx=%u\n", d->sfr_role, d->sfr_rpt, sfr_rx);
		// The modem decodes one copy of an SFR's call at a time (hal_dmr_modem_t.rx_one_copy)
		dl_text(t, "dmr.sfr_one_copy=%u\n", board.dmr != NULL && board.dmr->rx_one_copy ? 1u : 0u);
		dl_text(t, "dmr.sfr_\1cwid=%u\ncw=%u\ncwid_sent=%u\ncwid_cut=%u\n", sfr_cwid, d->sfr_cw,
			d->sfr_cwid_sent, d->sfr_cwid_cut);
		if (board.radio->dmr_keying != NULL) {	// how the board keyed DMR bursts (hal_radio_t)
			hal_dmr_keying_t k;
			board.radio->dmr_keying(&k);
			dl_text(t, "dmr.keyed_\1direct=%u\ndirect_n=%u\nidle_n=%u\n", k.last_direct ? 1u : 0u,
				(unsigned)k.direct, (unsigned)k.idle);
		}
		dl_text(t, "dmr.target_\1id=%u\nprivate=%u\n", (unsigned)d->target_id, d->target_private);
		dl_text_kv_str(t, "dmr.target_name", d->target_name);
		dl_text(t, "dmr.reply_\1active=%u\ns=%u\n", d->reply_active, d->reply_s);
		dl_text(t, "dmr.hear_\1all=%u\nall_latch=%u\n", d->hear_all, d->hear_all_latch);
		dl_text(t, "dmr.\1focus_id=%u\nfocus_private=%u\none_shot=%u\n", (unsigned)d->focus_id,
			d->focus_private, d->one_shot);
		dl_text(t, "dmr.\1target_manual=%u\nprivacy=%u\nalias_tx=%u\ngps_tx_channel=%u\n",
			d->target_manual, d->privacy, d->alias_tx, d->gps_tx_channel);
		dl_text(t, "dmr.underruns=%u\n", (unsigned)d->underruns);
		break;
	case 1:
		call(t, "call", &d->call);
		dl_text(t, "call.late_entry=%u\n", d->late_entry);
		dl_text(t, "call.alias_complete=%u\n", cv->caller.alias_complete);
		dl_text(t, "call.\1fid=%u\nsvc=%u\npi_alg=%u\npi_key=%u\n", cv->caller.fid, cv->caller.svc,
			cv->caller.pi_alg, cv->caller.pi_key);
		dl_text_kv_str(t, "call.alias", d->alias);
		dl_text(t, "call.\1rssi_dbm=%d\nms=%u\n", d->rssi_dbm, (unsigned)d->call_ms);
		call(t, "last", &d->last);
		{
			// Why received calls ended, and what the filters dropped: a call cut short shows here
			dmr_call_stats_t c;
			dmr_call_get_stats(&c);
			dl_text(t, "call.rx_end_\1term=%u\nsync=%u\nfade=%u\n", (unsigned)c.rx_end_term,
				(unsigned)c.rx_end_sync, (unsigned)c.rx_end_fade);
			dl_text(t, "call.rx_\1ts_dropped=%u\ncc_dropped=%u\nlc_taken=%u\n",
				(unsigned)c.rx_ts_dropped, (unsigned)c.rx_cc_dropped, (unsigned)c.rx_lc_taken);
			// The reverse channel heard while sending: here, as dmr_stats fills a reply
			dl_text(t, "call.rc_\1good=%u\nbad=%u\nceased=%u\nlast=%u\n", (unsigned)c.rc_good,
				(unsigned)c.rc_bad, (unsigned)c.rc_ceased, (unsigned)c.rc_last);
		}
		dl_text(t, "last.ms=%u\n", (unsigned)d->last_ms);
		break;
	case 2: {
		dmr_call_stats_t c;
		ambe_voice_stats_t a;

		dmr_call_get_stats(&c);
		ambeVoiceGetStats(&a);
		dl_text(t, "call.rx_\1calls=%u\ncalls_played=%u\nlate_entries=%u\n", (unsigned)c.rx_calls,
			(unsigned)c.rx_calls_played, (unsigned)c.rx_late_entries);
		dl_text(t, "call.rx_calls_resumed=%u\n", (unsigned)c.rx_calls_resumed);
		dl_text(t, "call.rx_\1voice_bursts=%u\nlost_frames=%u\n", (unsigned)c.rx_voice_bursts,
			(unsigned)c.rx_lost_frames);
		dl_text(t, "call.rx_\1dup_dropped=%u\nenc_dropped=%u\nterm_dropped=%u\n",
			(unsigned)c.rx_dup_dropped, (unsigned)c.rx_enc_dropped, (unsigned)c.rx_term_dropped);
		// SFR user: the other copy of a burst played, the talker's copy dropped, dual-path RX's held bursts and fixed frames
		dl_text(t, "call.rx_sfr_\1dup=%u\ndirect=%u\nheld=%u\nfixed=%u\n",
			(unsigned)c.rx_sfr_dup, (unsigned)c.rx_sfr_direct, (unsigned)c.rx_sfr_held, (unsigned)c.rx_sfr_fixed);
		dl_text(t, "call.\1tx_calls=%u\ntx_denied=%u\ntx_underruns=%u\nevq_overflows=%u\n",
			(unsigned)c.tx_calls, (unsigned)c.tx_denied, (unsigned)c.tx_underruns, (unsigned)c.evq_overflows);
		dl_text(t, "call.rx_\1private_calls=%u\nemergency_calls=%u\nencrypted_calls=%u\n",
			(unsigned)c.rx_private_calls, (unsigned)c.rx_emergency_calls, (unsigned)c.rx_encrypted_calls);
		dl_text(t, "call.\1rx_pi_headers=%u\nrx_alias_complete=%u\ntx_alias_lcs=%u\n",
			(unsigned)c.rx_pi_headers, (unsigned)c.rx_alias_complete, (unsigned)c.tx_alias_lcs);
		dl_text(t, "call.\1rx_gps=%u\ntx_gps_lcs=%u\n", (unsigned)c.rx_gps, (unsigned)c.tx_gps_lcs);
		dl_text(t, "call.\1rx_in_tx=%u\nrx_bs_in_tx=%u\ntx_rpt_drops=%u\ntx_wake_lost=%u\n",
			(unsigned)c.rx_in_tx, (unsigned)c.rx_bs_in_tx, (unsigned)c.tx_rpt_drops, (unsigned)c.tx_wake_lost);
		dl_text(t, "voice.rx_\1in=%u\nframes=%u\nconcealed=%u\nsilence=%u\n",
			(unsigned)a.rx_in, (unsigned)a.rx_frames, (unsigned)a.rx_concealed, (unsigned)a.rx_silence);
		dl_text(t, "voice.rx_\1calls=%u\nqueue_max=%u\nbad=%u\nlost=%u\n",
			(unsigned)a.rx_calls, (unsigned)a.rx_queue_max, (unsigned)a.rx_bad, (unsigned)a.rx_lost);
		dl_text(t, "voice.rx_\1underruns=%u\nunderrun_at=%u\noverflows=%u\nbit_errors=%u\n",
			(unsigned)a.rx_underruns, (unsigned)a.rx_underrun_at, (unsigned)a.rx_overflows, (unsigned)a.rx_bit_errors);
		dl_text(t, "voice.rx_bad_at=%u,%u,%u\n", (unsigned)a.rx_bad_at[0], (unsigned)a.rx_bad_at[1],
			(unsigned)a.rx_bad_at[2]);
		dl_text(t, "voice.\1tx_frames=%u\ntx_overflows=%u\nrx_peak=%u\n", (unsigned)a.tx_frames,
			(unsigned)a.tx_overflows, (unsigned)a.rx_peak);
		dl_text(t, "voice.\1rx_repeats=%u\ntx_repeats=%u\n", (unsigned)a.rx_repeats, (unsigned)a.tx_repeats);
		break;
	}
	case 3:
		// In dmr until view version 9, where they made it outgrow a reply
		dl_text(t, "dmr.built=1\n");
		if (board.dmr != NULL && board.dmr->health != NULL) {
			// Modem interrupts the driver found lost and recovered from; the first one's controller words
			dmr_modem_health_t h;
			memset(&h, 0, sizeof h);
			board.dmr->health(&h);
			dl_text(t, "dmr.modem_\1stalls=%u\nstuck=%u\n", (unsigned)h.stalls, (unsigned)h.stuck);
			dl_text(t, "dmr.modem_\1fault=%u\nrecovers=%u\n", h.fault ? 1u : 0u, (unsigned)h.recovers);
			if (h.first_ms != 0) {
				dl_text(t, "dmr.modem_lost_\1ms=%u\nregs=%x,%x,%x,%x\n", (unsigned)h.first_ms,
					(unsigned)h.first_regs[0], (unsigned)h.first_regs[1], (unsigned)h.first_regs[2],
					(unsigned)h.first_regs[3]);
			}
		}
		// The mic content of the latest transmission
		{
			ambe_voice_stats_t a;
			ambeVoiceGetStats(&a);
			dl_text(t, "voice.tx_mic_\1level_db=%u\nspread_db=%u\nzc=%u\n"
				"blocks=%u\n", (unsigned)a.tx_mic_level_db, (unsigned)a.tx_mic_spread_db,
				(unsigned)a.tx_mic_zc, (unsigned)a.tx_mic_blocks);
		}
		break;
	default:
		break;
	}
}

bool debuglink_dmr_diag_line(uint8_t i, char *buf, uint8_t len)
{
	dmr_call_stats_t c;
	ambe_voice_stats_t a;

	dmr_call_get_stats(&c);
	ambeVoiceGetStats(&a);
	switch (i) {
	case 0:
		dl_fmt(buf, len, "call rx=%u play=%u late=%u tx=%u deny=%u", (unsigned)c.rx_calls,
		       (unsigned)c.rx_calls_played, (unsigned)c.rx_late_entries, (unsigned)c.tx_calls, (unsigned)c.tx_denied);
		return true;
	case 1:
		dl_fmt(buf, len, "call vb=%u lost=%u dup=%u enc=%u txu=%u evq=%u", (unsigned)c.rx_voice_bursts,
		       (unsigned)c.rx_lost_frames, (unsigned)c.rx_dup_dropped, (unsigned)c.rx_enc_dropped,
		       (unsigned)c.tx_underruns, (unsigned)c.evq_overflows);
		return true;
	case 2:
		dl_fmt(buf, len, "voice in=%u play=%u conc=%u sil=%u und=%u", (unsigned)a.rx_in, (unsigned)a.rx_frames,
		       (unsigned)a.rx_concealed, (unsigned)a.rx_silence, (unsigned)a.rx_underruns);
		return true;
	case 3:
		dl_fmt(buf, len, "voice ovf=%u bad=%u lost=%u bits=%u q=%u calls=%u", (unsigned)a.rx_overflows,
		       (unsigned)a.rx_bad, (unsigned)a.rx_lost, (unsigned)a.rx_bit_errors, (unsigned)a.rx_queue_max,
		       (unsigned)a.rx_calls);
		return true;
	default:
		return false;
	}
}

void debuglink_dmr_reset(void)
{
	dmr_call_reset_stats();
	ambeVoiceResetStats();
}

#else	// built without DMR

void debuglink_view_dmr(uint8_t part, const radio_view_t *v, dl_text_t *t)
{
	(void)part;
	(void)v;
	dl_text(t, "dmr.built=0\n");
}

#endif

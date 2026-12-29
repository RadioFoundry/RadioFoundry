// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The p25 section: P25 conventional on the channel (docs/spec/p25.md 7, core/radio/radio_p25.h): the call heard, the
// settings in force, the engine's and the voice path's counters. "p25.built=0" without CONFIG_P25
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_P25
#include "board.h"
#include "radio/radio_p25.h"
#include "p25/p25_engine.h"
#if CONFIG_IMBE
#include "imbe/imbeVoice.h"
#include "dsp/miclimit.h"
#endif
#endif

void debuglink_view_p25(const radio_view_t *v, dl_text_t *t)
{
#if CONFIG_P25
	const radio_p25_view_t *p = &v->p25;
	radio_p25_settings_t s;
	radio_p25_stats_t c;

	// The call heard now, or the last one (on=0: the engine is not running on this channel)
	dl_text(t, "p25.\1built=1\non=%u\nrx=%u\nplayed=%u\nenc=%u\nunit=%u\nlate=%u\n",
		(p->flags & RADIO_P25_ON) != 0, (p->flags & RADIO_P25_RX) != 0, (p->flags & RADIO_P25_PLAYED) != 0,
		(p->flags & RADIO_P25_ENC) != 0, (p->flags & RADIO_P25_UNIT) != 0, (p->flags & RADIO_P25_LATE) != 0);
	dl_text(t, "p25.\1nac=%u\nsrc=%u\ndst=%u\ntx=%u\n", p->nac, (unsigned)p->src, (unsigned)p->dst,
		p->tx);
	dl_text(t, "p25.selected=%u\n", p->selected);
#if CONFIG_P25_ALIAS
	dl_text(t, "p25.alias.built=1\np25.alias=%s\n", p->alias);
#else
	dl_text(t, "p25.alias.built=0\n");
#endif
	if ((p->flags & RADIO_P25_ON) != 0 && board.air != NULL && board.air->rx_load != NULL) {
		uint32_t work, span;

		// What receive costs the MCU since the engine opened the provider: work / span is the share of the CPU.
		// Early in the section: a reply cut short loses counters, not this
		if (board.air->rx_load(&work, &span)) {
			dl_text(t, "p25.rx_\1work_us=%u\nspan_us=%u\n", (unsigned)work, (unsigned)span);
		}
	}
	// What the board's air interface gives P25 (AIR_FIT_*: without TX a P25 PTT is refused)
	dl_text(t, "p25.fit=%u\n", board.air != NULL ? (unsigned)p25_engine_fit(board.air) : 0u);
#if CONFIG_BENCH_DIAG
	dl_text(t, "p25.pattern=%u\n", radio_p25_pattern());
#endif
	radio_p25_settings(&s);
	dl_text(t, "p25.\1rx_nac=%u\ntx_nac=%u\nrx_tgid=%u\ntalkaround=%u\nunit_call=%u\n", s.rx_nac,
		s.tx_nac, s.rx_tgid, s.talkaround, s.unit_call);
	dl_text(t, "p25.\1tx_dst=%u\nunit_id=%u\n", (unsigned)s.tx_dst, (unsigned)s.unit_id);
	if (radio_p25_in_force(&s)) {
		// What the engine runs on: a stored P25 channel's own, else the settings above (talkaround 1 on, 2 off)
		dl_text(t, "p25.run.\1rx_nac=%u\ntx_nac=%u\nrx_tgid=%u\ntalkaround=%u\n", s.rx_nac,
			s.tx_nac, s.rx_tgid, s.talkaround);
		dl_text(t, "p25.run.\1unit_call=%u\ntx_dst=%u\nunit_id=%u\n", s.unit_call,
			(unsigned)s.tx_dst, (unsigned)s.unit_id);
	}
	radio_p25_stats(&c);
	dl_text(t, "p25.\1begins=%u\nbegin_fails=%u\nmem_lent=%u\nrx_calls=%u\ntx_calls=%u\n",
		(unsigned)c.begins, (unsigned)c.begin_fails, (unsigned)c.mem_lent, (unsigned)c.rx_calls,
		(unsigned)c.tx_calls);
	dl_text(t, "p25.\1tx_filler=%u\nunits=%u\nvoice=%u\nvoice_bad=%u\nvoice_bits=%u\n",
		(unsigned)c.tx_filler, (unsigned)c.units, (unsigned)c.voice, (unsigned)c.voice_bad,
		(unsigned)c.voice_bits);
	dl_text(t, "p25.\1lc_fail=%u\nes_fail=%u\nrx_chunks=%u\ntx_underruns=%u\ntx_syms=%u\n",
		(unsigned)c.lc_fail, (unsigned)c.es_fail, (unsigned)c.rx_chunks, (unsigned)c.tx_underruns,
		(unsigned)c.tx_syms);
	dl_text(t, "p25.tx_failed=%u\n", (unsigned)c.tx_failed);
#if CONFIG_IMBE
	imbe_voice_stats_t vs;

	imbeVoiceGetStats(&vs);
	dl_text(t, "p25v.\1built=1\nin=%u\nframes=%u\nbad=%u\nconcealed=%u\ncalls=%u\n",
		(unsigned)vs.rx_in, (unsigned)vs.rx_frames, (unsigned)vs.rx_bad, (unsigned)vs.rx_concealed,
		(unsigned)vs.rx_calls);
	dl_text(t, "p25v.\1underruns=%u\nunderrun_at=%u\noverflows=%u\nbit_errors=%u\n",
		(unsigned)vs.rx_underruns, (unsigned)vs.rx_underrun_at, (unsigned)vs.rx_overflows,
		(unsigned)vs.rx_bit_errors);
	dl_text(t, "p25v.\1queue_max=%u\npeak=%u\ntx_frames=%u\n", (unsigned)vs.rx_queue_max,
		(unsigned)vs.rx_peak, (unsigned)vs.tx_frames);
	dl_text(t, "p25v.tx_\1encoded=%u\ndropped=%u\nsilent=%u\nmic_peak=%u\nmic_muted=%u\n",
		(unsigned)vs.tx_encoded, (unsigned)vs.tx_dropped, (unsigned)vs.tx_silent, (unsigned)vs.tx_mic_peak,
		(unsigned)vs.tx_mic_muted);
	dl_text(t, "p25v.tx_mic_low_db=%d\n", miclimit_q8_db((uint16_t)vs.tx_mic_low_q8));
#else
	dl_text(t, "p25v.built=0\n");
#endif
#else
	(void)v;
	dl_text(t, "p25.built=0\n");
#endif
}

// The p25_detail section: talker alias assembly, apart from p25 so neither fills a reply
void debuglink_view_p25_detail(dl_text_t *t)
{
#if CONFIG_P25_ALIAS
	radio_p25_stats_t c;

	radio_p25_stats(&c);
	const p25_alias_stats_t *a = &c.alias;
	dl_text(t, "p25.alias.\1built=1\nother=%u\nparts=%u\ncomplete=%u\nrejected=%u\nno_source=%u\nunpaired=%u\n",
		(unsigned)a->lc_other, (unsigned)a->parts, (unsigned)a->complete, (unsigned)a->rejected,
		(unsigned)a->no_source, (unsigned)a->unpaired);
	dl_text(t, "p25.alias.\1last_src=%u\nmfid90_src=%u\nresult=%u\nseen=%u\ncount=%u\nseq=%u\n",
		(unsigned)a->last_src, (unsigned)a->mfid90_src, a->mfid90_result, a->mfid90_seen, a->mfid90_count,
		a->mfid90_seq);
	dl_text(t, "p25.alias.\1decoded_src=%u\nlast_name=%s\n", (unsigned)a->decoded_src, a->last_name);
#else
	dl_text(t, "p25.alias.built=0\n");
#endif
}

// noinline: its copy of the view would otherwise sit in the section dispatcher's frame, under every section's path
__attribute__((noinline)) void debuglink_view_p25_trunk(dl_text_t *t)
{
#if CONFIG_P25_TRUNK
	radio_p25_trunk_view_t tv;
	const p25_follow_view_t *f = &tv.v;

	// The follower as the radio task last saw it (p25-trunking.md 4): on=0 when no trunked channel runs, the rest
	// then the last one's. wacn, sysid, rfss, site all ones until heard; cc 255 the channel's own or none
	radio_p25_trunk_view(&tv);
	dl_text(t, "p25t.\1built=1\non=%u\nstate=%u\ncc=%u\ncc_list=%u\ncc_hz=%u\nvoice_hz=%u\n", tv.on,
		f->state, f->cc, tv.cc_list, (unsigned)f->cc_hz, (unsigned)f->voice_hz);
	dl_text(t, "p25t.\1nac=%u\nwacn=%u\nsysid=%u\nrfss=%u\nsite=%u\n", f->nac,
		(unsigned)f->wacn, f->sysid, f->rfss, f->site);
	dl_text(t, "p25t.\1tg=%u\nsrc=%u\ndst=%u\nunit_call=%u\nenc=%u\n", f->tg,
		(unsigned)f->src, (unsigned)f->dst, f->unit_call, f->enc);
	dl_text(t, "p25t.\1idens=%u\nlearned=%u\nrefused=%u\nrefused_tg=%u\nfallback=%u\n",
		f->idens, f->learned, f->refused, f->refused_tg, f->fallback);
	dl_text(t, "p25t.\1blocks=%u\ncrc_fail=%u\ncrc_taken=%u\nunverified=%u\nmfr=%u\nmbt=%u\n"
		"mbt_op=%u\npdu_other=%u\n", (unsigned)f->blocks, (unsigned)f->crc_fail, f->crc_taken, f->unverified,
		f->mfr, f->mbt, f->mbt_op, f->pdu_other);
	dl_text(t, "p25t.\1grants=%u\nfollows=%u\nenc_skip=%u\ntdma=%u\nno_iden=%u\n", f->grants,
		f->follows, f->enc_skip, f->tdma, f->no_iden);
	dl_text(t, "p25t.\1wrong_sys=%u\nhunts=%u\ncc_lost=%u\nvoice_lost=%u\nwrong_call=%u\n",
		f->wrong_sys, f->hunts, f->cc_lost, f->voice_lost, f->wrong_call);
	dl_text(t, "p25t.\1retunes=%u\nuntuned=%u\nskips=%u\n", (unsigned)tv.retunes, (unsigned)tv.untuned,
		(unsigned)tv.skips);
	// The transmit side (p25-trunking.md 5)
	dl_text(t, "p25t.\1tx=%u\nreg=%u\nreq=%u\naff_tg=%u\ntalk_hz=%u\ndeny_svc=%u\ndeny_reason=%u\n",
		(unsigned)tv.tx, f->reg, f->req, f->aff_tg, (unsigned)f->talk_hz, f->deny_svc, f->deny_reason);
	dl_text(t, "p25t.\1reg_tx=%u\nreg_ok=%u\naff_tx=%u\naff_ok=%u\nreq_tx=%u\nreq_grant=%u\n",
		f->reg_tx, f->reg_ok, f->aff_tx, f->aff_ok, f->req_tx, f->req_grant);
	dl_text(t, "p25t.\1denials=%u\nqueued=%u\ntimeouts=%u\nsend_fail=%u\ninb_busy=%u\n",
		f->denials, f->queued, f->timeouts, f->send_fail, f->inb_busy);
	dl_text(t, "p25t.\1bursts=%u\nburst_refused=%u\n", (unsigned)tv.bursts, (unsigned)tv.burst_refused);
	// Phase 2 (p25-phase2.md 7.2): whether this build and board follow its voice channels, the slot followed (255
	// none), the radio view's reason (RADIO_P25_P2_*: why not, or what keeps the slot silent)
	dl_text(t, "p25t.\1tdma_rx=%u\nslot=%u\np2_why=%u\n", radio_p25_p2_able() == RADIO_P25_P2_NONE, f->slot,
		radio_p25_p2_why());
#else
	dl_text(t, "p25t.built=0\n");
#endif
}

// The Phase 2 slot receiver's counters (p25p2_stats_t), kept across voice channels: in p25_trunk until view version
// 9, where they made it outgrow a reply
void debuglink_view_p25_p2(dl_text_t *t)
{
#if CONFIG_P25_TRUNK && CONFIG_P25_PHASE2
	dl_text(t, "p25t.p2_built=1\n");
	const p25p2_stats_t *ps = radio_p25_p2_stats();
	if (ps != NULL) {
		dl_text(t, "p25t.p2_\1bursts=%u\nisch=%u\nisch_bad=%u\nslips=%u\nduid_bad=%u\n",
			ps->bursts, ps->isch, ps->isch_bad, ps->slips, ps->duid_bad);
		dl_text(t, "p25t.p2_\1pdus=%u\nrs_fail=%u\ncrc_fail=%u\nvoice=%u\nvoice_bad=%u\n",
			ps->pdus, ps->rs_fail, ps->crc_fail, ps->voice, ps->voice_bad);
		dl_text(t, "p25t.p2_\1voice_bits=%u\ness=%u\ness_fail=%u\nseeds=%u\nlost=%u\n"
			"calls=%u\n", ps->voice_bits, ps->ess, ps->ess_fail, ps->seeds, ps->lost, ps->calls);
	}
#else
	dl_text(t, "p25t.p2_built=0\n");
#endif
}

void debuglink_p25_reset(void)
{
#if CONFIG_P25
	radio_p25_reset_stats();
#if CONFIG_IMBE
	imbeVoiceResetStats();
#endif
#endif
}

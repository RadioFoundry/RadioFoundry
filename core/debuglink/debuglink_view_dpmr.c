// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The dpmr section: dPMR on the channel (docs/spec/dpmr.md 6, core/radio/radio_dpmr.h): the call heard, the
// settings, what the board's provider gives it, the engine's counters. The voice path's are the DMR side's
// (dmr_stats, ambe.*). "dpmr.built=0" without CONFIG_DPMR
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_DPMR
#include "radio/radio_dpmr.h"
#endif

void debuglink_view_dpmr(const radio_view_t *v, dl_text_t *t)
{
#if CONFIG_DPMR
	const radio_dpmr_view_t *d = &v->dpmr;
	radio_dpmr_settings_t s;
	radio_dpmr_stats_t c;

	// The call heard now, or the last one (on=0: the engine is not running on this channel)
	dl_text(t, "dpmr.built=1\ndpmr.on=%u\ndpmr.rx=%u\ndpmr.played=%u\ndpmr.late=%u\ndpmr.ids=%u\n",
		(d->flags & RADIO_DPMR_ON) != 0, (d->flags & RADIO_DPMR_RX) != 0, (d->flags & RADIO_DPMR_PLAYED) != 0,
		(d->flags & RADIO_DPMR_LATE) != 0, (d->flags & RADIO_DPMR_IDS) != 0);
	dl_text(t, "dpmr.src=%u\ndpmr.dst=%u\ndpmr.mode=%u\ndpmr.tx=%u\ndpmr.deny=%u\n", (unsigned)d->src, (unsigned)d->dst,
		d->mode, d->tx, v->tx_deny);
	// What the board's provider gives dPMR (AIR_FIT_*: 1 receive, 2 transmit, 4 soft values, 32768 untested)
	dl_text(t, "dpmr.fit=%u\n", d->fit);
	// The RAM settings (op 47): the VFO's and a channel's in dPMR for now
	radio_dpmr_settings(&s);
	dl_text(t, "dpmr.csf=%u\ndpmr.cc_set=%u\ndpmr.cc=%u\ndpmr.open=%u\ndpmr.cid=%u\ndpmr.called=%u\ndpmr.own=%u\n", s.csf,
		s.cc_set, s.cc, s.open, s.cid, (unsigned)s.called, (unsigned)s.own);
	if (radio_dpmr_in_force(&s)) {
		// What the engine runs on: a stored dPMR channel's own, else the settings above; nothing left to a default
		dl_text(t, "dpmr.run.csf=%u\ndpmr.run.cc=%u\ndpmr.run.cc_auto=%u\ndpmr.run.open=%u\n", s.csf, s.cc, !s.cc_set,
			s.open);
		dl_text(t, "dpmr.run.cid=%u\ndpmr.run.called=%u\ndpmr.run.own=%u\n", s.cid, (unsigned)s.called,
			(unsigned)s.own);
	}
	radio_dpmr_stats(&c);
	dl_text(t, "dpmr.begins=%u\ndpmr.begin_fails=%u\ndpmr.rx_calls=%u\ndpmr.tx_calls=%u\ndpmr.tx_filler=%u\n",
		(unsigned)c.begins, (unsigned)c.begin_fails, (unsigned)c.air.rx_calls, (unsigned)c.air.tx_calls,
		(unsigned)c.air.tx_filler);
	dl_text(t, "dpmr.calls=%u\ndpmr.frames=%u\ndpmr.hi_fail=%u\ndpmr.cch_fail=%u\ndpmr.cc_rejects=%u\ndpmr.voice=%u\n",
		(unsigned)c.calls, (unsigned)c.frames, (unsigned)c.hi_fail, (unsigned)c.cch_fail, (unsigned)c.cc_rejects,
		(unsigned)c.voice);
	dl_text(t, "dpmr.voice_held=%u\ndpmr.fec_bits=%u\ndpmr.ends=%u\ndpmr.rx_chunks=%u\n", (unsigned)c.voice_held,
		(unsigned)c.fec_bits, (unsigned)c.ends, (unsigned)c.air.rx_chunks);
	dl_text(t, "dpmr.tx_underruns=%u\ndpmr.tx_syms=%u\ndpmr.tx_failed=%u\n", (unsigned)c.air.tx_underruns,
		(unsigned)c.air.tx_syms, (unsigned)c.air.tx_failed);
	// A radio whose modem plays the voice (dmr.modem_voice=1): its frames bypass the voice path's voice.rx_* counters
	dl_text(t, "dpmr.modem_frames=%u\ndpmr.modem_refused=%u\ndpmr.modem_tx_frames=%u\n", (unsigned)c.modem_frames,
		(unsigned)c.modem_refused, (unsigned)c.modem_tx_frames);
#else
	(void)v;
	dl_text(t, "dpmr.built=0\n");
#endif
}

void debuglink_dpmr_reset(void)
{
#if CONFIG_DPMR
	radio_dpmr_reset_stats();
#endif
}

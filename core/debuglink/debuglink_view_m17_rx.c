// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 voice receive (docs/spec/m17.md 9.2), in two sections, as neither the m17 and m17_cal views nor one of these has
// room for the other. m17_rx: the receive FEC, the latest call's (m17v.last_*) and since boot or RESET_COUNTERS.
// m17_voice: what became of the codec frames, since boot and the latest call's
#include "config.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_view_m17_rx.h"

#if CONFIG_M17 && CONFIG_M17_VOICE
static void fec_lines(dl_text_t *t, const char *pre, const m17_voice_fec_t *f)
{
	dl_text(t, "m17v.\1%sfec_frames=%u\n%sfec_sum=%u\n%sfec_peak=%u\n%sfec_hist=", pre,
		(unsigned)f->frames, pre, (unsigned)f->sum, pre, (unsigned)f->peak, pre);
	for (unsigned i = 0; i < M17_VOICE_FEC_BINS; i++)
		dl_text(t, i == 0 ? "%u" : ",%u", (unsigned)f->hist[i]);
	dl_text(t, "\nm17v.%sfec_over=%u\nm17v.%slich_bad=%u\nm17v.%slich_played=%u\n", pre, (unsigned)f->over, pre,
		(unsigned)f->lich_bad, pre, (unsigned)f->lich_played);
	dl_text(t, "m17v.\1%slsf=%u\n%slsf_sum=%u\n%slsf_peak=%u\n", pre, (unsigned)f->lsf, pre,
		(unsigned)f->lsf_sum, pre, (unsigned)f->lsf_peak);
}

void debuglink_m17_fec_text(dl_text_t *t, const m17_voice_fec_t *call, const m17_voice_fec_t *total)
{
	dl_text(t, "m17v.fec_limit=%u\n", (unsigned)M17_VOICE_ERR_MAX);
	fec_lines(t, "last_", call);
	fec_lines(t, "", total);
}
#endif

void debuglink_view_m17_rx(dl_text_t *t)
{
#if CONFIG_M17 && CONFIG_M17_VOICE
	m17_voice_fec_t call, total;

	m17VoiceGetFec(&call, &total);
	debuglink_m17_fec_text(t, &call, &total);
#else
	dl_text(t, "m17_rx.built=0\n");
#endif
}

void debuglink_view_m17_voice(dl_text_t *t)
{
#if CONFIG_M17 && CONFIG_M17_VOICE
	m17_voice_counts_t c;

	m17VoiceGetCounts(&c);
	dl_text(t, "m17v.rx_\1frames=%u\nlost=%u\nunderruns=%u\ndropped=%u\n",
		(unsigned)c.rx_frames, (unsigned)c.rx_lost, (unsigned)c.rx_underruns, (unsigned)c.rx_dropped);
	dl_text(t, "m17v.\1rx_discarded=%u\nrx_own=%u\nrx_shed=%u\nspk_reprimes=%u\n",
		(unsigned)c.rx_discarded, (unsigned)c.rx_own, (unsigned)c.rx_shed, (unsigned)c.spk_reprimes);
	dl_text(t, "m17v.last_\1frames=%u\nlost=%u\nunderruns=%u\n",
		(unsigned)c.last.frames, (unsigned)c.last.lost, (unsigned)c.last.underruns);
	dl_text(t, "m17v.last_\1dropped=%u\ndiscarded=%u\nreprimes=%u\n",
		(unsigned)c.last.dropped, (unsigned)c.last.discarded, (unsigned)c.last.spk_reprimes);
#else
	dl_text(t, "m17_voice.built=0\n");
#endif
}

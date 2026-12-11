// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The m17_rx section: the receive FEC of M17 voice, the latest call's (m17v.last_*) and since boot or RESET_COUNTERS
// (docs/spec/m17.md 9.2). Its own section: the m17 and m17_cal views have no room left in a reply
#include "config.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_view_m17_rx.h"

#if CONFIG_M17 && CONFIG_M17_VOICE
static void fec_lines(dl_text_t *t, const char *pre, const m17_voice_fec_t *f)
{
	dl_text(t, "m17v.%sfec_frames=%u\nm17v.%sfec_sum=%u\nm17v.%sfec_peak=%u\nm17v.%sfec_hist=", pre,
		(unsigned)f->frames, pre, (unsigned)f->sum, pre, (unsigned)f->peak, pre);
	for (unsigned i = 0; i < M17_VOICE_FEC_BINS; i++)
		dl_text(t, i == 0 ? "%u" : ",%u", (unsigned)f->hist[i]);
	dl_text(t, "\nm17v.%sfec_over=%u\nm17v.%slich_bad=%u\nm17v.%slich_played=%u\n", pre, (unsigned)f->over, pre,
		(unsigned)f->lich_bad, pre, (unsigned)f->lich_played);
	dl_text(t, "m17v.%slsf=%u\nm17v.%slsf_sum=%u\nm17v.%slsf_peak=%u\n", pre, (unsigned)f->lsf, pre,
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

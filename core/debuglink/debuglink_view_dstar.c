// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR on the debug link (docs/spec/debuglink.md 3.7, 3.34; docs/spec/dstar.md 5, core/radio/radio_dstar.h), in two
// sections, as together they are more than one reply holds. dstar: the engine's state, the transmission heard, what
// PTT sends, what the board's provider gives D-STAR, the engine's counters. dstar_rx: the deframer's counters and the
// voice path's (the 2400 bit/s MBE codec on core/imbe's path). DL_CMD_DSTAR sets UR as the D-STAR page does. All of it
// is built with CONFIG_DSTAR only: the dispatchers answer "dstar.built=0" and an unknown command without it
#include "config.h"
#if CONFIG_DSTAR
#include <string.h>
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "radio/radio_dstar.h"
#include "imbe/imbeVoice.h"

void debuglink_view_dstar(bool counters, const radio_view_t *v, dl_text_t *t)
{
	static const char *const ur_modes[] = { "channel", "cq", "reply", "link", "unlink", "echo", "info" };
	const radio_dstar_view_t *d = &v->dstar;
	radio_dstar_stats_t c;
	radio_dstar_heard_t h;
	radio_dstar_sends_t x;

	radio_dstar_stats(&c);
	if (counters) {
		// The deframer (dstar_frame.h): headers from the coded header and from the slow data, voice frames, resync
		// patterns found and missed, transmissions ended by the end pattern, by the resync stopping (losts) and by
		// a hole in the symbols (gaps). polarity: +1, -1 (received inverted), 0 none yet
		imbe_voice_stats_t iv;

		dl_text(t, "dstar.built=1\ndstar.headers=%u\ndstar.headers_bad=%u\ndstar.slow_headers=%u\ndstar.frames=%u\n",
			(unsigned)c.headers, (unsigned)c.headers_bad, (unsigned)c.slow_headers, (unsigned)c.frames);
		dl_text(t, "dstar.syncs=%u\ndstar.sync_misses=%u\ndstar.late_entries=%u\ndstar.ends=%u\ndstar.losts=%u\n",
			(unsigned)c.syncs, (unsigned)c.sync_misses, (unsigned)c.late_entries, (unsigned)c.ends,
			(unsigned)c.losts);
		dl_text(t, "dstar.gaps=%u\ndstar.polarity=%d\ndstar.hdr_corrected=%u\n", (unsigned)c.gaps, c.polarity,
			c.hdr_corrected);
		// The voice path's counters (imbeVoice.h)
		imbeVoiceGetStats(&iv);
		dl_text(t, "dstar.voice_in=%u\ndstar.voice_frames=%u\ndstar.voice_bad=%u\ndstar.voice_concealed=%u\n",
			(unsigned)iv.rx_in, (unsigned)iv.rx_frames, (unsigned)iv.rx_bad, (unsigned)iv.rx_concealed);
		dl_text(t, "dstar.voice_underruns=%u\ndstar.voice_overflows=%u\ndstar.voice_bit_errors=%u\n"
			"dstar.voice_peak=%u\n", (unsigned)iv.rx_underruns, (unsigned)iv.rx_overflows,
			(unsigned)iv.rx_bit_errors, (unsigned)iv.rx_peak);
		dl_text(t, "dstar.voice_tx_frames=%u\ndstar.voice_tx_encoded=%u\ndstar.voice_tx_dropped=%u\n"
			"dstar.voice_mic_peak=%u\n", (unsigned)iv.tx_frames, (unsigned)iv.tx_encoded,
			(unsigned)iv.tx_dropped, (unsigned)iv.tx_mic_peak);
		// encoded and not sent by design: the air's settle and the frames made during the preamble and the header
		dl_text(t, "dstar.voice_tx_skipped=%u\ndstar.late_held=%u\ndstar.late_dropped=%u\n",
			(unsigned)(iv.tx_skipped + iv.tx_trimmed), (unsigned)c.late_held, (unsigned)c.late_dropped);
		return;
	}
	// on=0: the engine is not running on this channel. late: the header heard came from the slow data
	dl_text(t, "dstar.built=1\ndstar.on=%u\ndstar.rx=%u\ndstar.played=%u\ndstar.late=%u\ndstar.no_call=%u\n",
		(d->flags & RADIO_DSTAR_ON) != 0, (d->flags & RADIO_DSTAR_RX) != 0, (d->flags & RADIO_DSTAR_PLAYED) != 0,
		(d->flags & RADIO_DSTAR_LATE) != 0, (d->flags & RADIO_DSTAR_NO_CALL) != 0);
	// fit: what the board's provider gives D-STAR (AIR_FIT_*: 1 receive, 2 transmit, 4 soft values, 32768 untested)
	dl_text(t, "dstar.data=%u\ndstar.heard=%u\ndstar.no_voice=%u\ndstar.tx=%u\ndstar.deny=%u\ndstar.fit=%u\n",
		(d->flags & RADIO_DSTAR_DATA) != 0, (d->flags & RADIO_DSTAR_HEARD) != 0,
		(d->flags & RADIO_DSTAR_NO_VOICE) != 0, d->tx, v->tx_deny, d->fit);
	// The transmission heard now, or the last one. The fields keep their inner and leading spaces
	radio_dstar_heard(&h);
	dl_text(t, "dstar.my=%s\ndstar.suffix=%s\ndstar.ur=%s\ndstar.rpt1=%s\ndstar.rpt2=%s\n", h.my, h.suffix, h.ur,
		h.rpt1, h.rpt2);
	dl_text(t, "dstar.msg=%s\ndstar.repeater=%u\ndstar.own=%u\n", h.msg, d->repeater, d->own);
	// What PTT sends
	radio_dstar_sends(&x);
	dl_text(t, "dstar.tx_my=%s\ndstar.tx_suffix=%s\ndstar.tx_ur=%s\ndstar.tx_rpt1=%s\ndstar.tx_rpt2=%s\n", x.my,
		x.suffix, x.ur, x.rpt1, x.rpt2);
	dl_text(t, "dstar.ur_mode=%s\ndstar.tx_repeater=%u\ndstar.route_temp=%u\n",
		d->ur_mode < sizeof(ur_modes) / sizeof(ur_modes[0]) ? ur_modes[d->ur_mode] : "?", d->tx_repeater,
		d->route_temp);
	dl_text(t, "dstar.begins=%u\ndstar.begin_fails=%u\ndstar.rx_calls=%u\ndstar.tx_calls=%u\ndstar.tx_filler=%u\n",
		(unsigned)c.begins, (unsigned)c.begin_fails, (unsigned)c.air.rx_calls, (unsigned)c.air.tx_calls,
		(unsigned)c.air.tx_filler);
	dl_text(t, "dstar.rx_chunks=%u\ndstar.tx_underruns=%u\ndstar.tx_syms=%u\ndstar.tx_failed=%u\n",
		(unsigned)c.air.rx_chunks, (unsigned)c.air.tx_underruns, (unsigned)c.air.tx_syms,
		(unsigned)c.air.tx_failed);
}

size_t debuglink_cmd_dstar(const uint8_t *req, uint16_t len, uint8_t *out)
{
	// DL_DSTAR_OP_UR: mode u8 (radio_dstar_ur_t), then for a link the reflector and module as typed. The radio core
	// takes seven characters: a closing L past them is dropped, and it puts the L on itself
	char ref[RADIO_DSTAR_CALL + 1] = { 0 };

	out[0] = DL_ST_BAD_ARG;
	if (len >= 2 && len <= 2u + RADIO_DSTAR_CALL && req[0] == DL_DSTAR_OP_UR && req[1] <= RDSTAR_RPT2) {
		memcpy(ref, &req[2], len - 2u);
		radio_req_dstar_ur(req[1], ref);
		out[0] = DL_ST_OK;
	}
	return 1;
}

void debuglink_dstar_reset(void)
{
	radio_dstar_reset_stats();
	imbeVoiceResetStats();
}
#endif

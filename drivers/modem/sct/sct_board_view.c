// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The baseband's debug link lines (sct_board_view_line), the same on every radio with the shared board glue: the board
// section lists them after its own (docs/spec/debuglink.md 3.7). Fixed positions: a line a build or a board lacks
// stays as a placeholder
#include "config.h"
#if CONFIG_DEBUGLINK	// the whole file
#include <stddef.h>
#include "sct_board.h"
#include "debuglink/dl_fmt.h"

#if CONFIG_DMR
// sct_boot: sct_boot_result_t in order (ok, bus, no_app, silent, no_voice), "booting" while the first runs
static void line_boot(char *buf, uint8_t len)
{
	static const char *const names[] = { "ok", "bus", "no_app", "silent", "no_voice" };
	uint8_t r = sct_board_boot_result();

	dl_fmt(buf, len, "sct_boot=%s", sct_board_booting() ? "booting" : r < sizeof(names) / sizeof(names[0]) ? names[r] : "?");
}

// The DMR engine: carrier ready (last/sent), NAKs (count/last), voice and bad packets, bursts seen while keyed and
// their edges, frames sent and answered, frames unanswered, WORK_MODE timeouts, refused transmissions, idle probes,
// resyncs
static void line_engine(char *buf, uint8_t len, const sct_board_t *b, const sct_dmr_stats_t *st)
{
	const sct_dmr_port_t *p = b->port;

	dl_fmt(buf, len, "sct=cr%u/%lu,nak%lu/%02x,rx%lu,bad%lu,b%lu,e%lu,f%lu,a%lu,to%lu,mt%lu,rej%lu,pr%lu,rs%lu",
	       (unsigned)st->carrier, (unsigned long)st->carrier_sent, (unsigned long)st->naks, st->last_nak,
	       (unsigned long)st->rx_voice, (unsigned long)st->rx_bad,
	       (unsigned long)(b->burst_count != NULL ? b->burst_count() : 0u),
	       (unsigned long)(p->burst_edges != NULL ? p->burst_edges() : 0u), (unsigned long)st->tx_frames,
	       (unsigned long)st->tx_acks, (unsigned long)st->tx_timeouts, (unsigned long)st->mode_timeouts,
	       (unsigned long)st->tx_rejected, (unsigned long)st->probes, (unsigned long)st->resyncs);
}
#endif

#if CONFIG_AIR && CONFIG_DMR
// The symbol ring (sct_ring.h): on, words read, gaps, overruns, timeouts, answers, refusals, re-arms, stalls, the write
// pointer, timing set at a call's start. Short labels: hours of counts must fit the view's 80-byte line
static void line_ring(char *buf, uint8_t len, const sct_ring_t *r)
{
	if (r == NULL) {
		dl_fmt(buf, len, "ring=none");
		return;
	}
	dl_fmt(buf, len, "ring=on%u,w%lu,g%lu,ov%lu,to%lu,a%lu,rf%lu,re%lu,st%lu,wp%u,al%lu", (unsigned)r->on,
	       (unsigned long)r->words, (unsigned long)r->gaps, (unsigned long)r->overruns, (unsigned long)r->timeouts,
	       (unsigned long)r->answers, (unsigned long)r->refusals, (unsigned long)r->rearms, (unsigned long)r->stalls,
	       (unsigned)r->wp, (unsigned long)r->aligns);
}
#endif

// Out of line, as below
__attribute__((noinline)) void sct_board_view_tx_early(char *buf, uint8_t len)
{
#if CONFIG_DMR
	const sct_board_t *b = sct_board_get();
	sct_dmr_stats_t st;

	if (b != NULL && b->port->burst_edges != NULL) {
		sct_dmr_get_stats(&st);
		dl_fmt(buf, len, "sct_tx_early=%lu", (unsigned long)st.tx_early);
		return;
	}
#endif
	dl_fmt(buf, len, "sct_tx_early=none");
}

// Out of line: its stats frame would stack on the board's line table and its pointer calls
__attribute__((noinline)) bool sct_board_view_line(uint8_t i, char *buf, uint8_t len)
{
	static const char *const keys[SCT_BOARD_VIEW_LINES] = {
		"sct_boot", "sct", "pcm", "rec", "play", "sct_vf", "ring", "sct_nxdn", "sct_tx_early",
	};

	if (i >= SCT_BOARD_VIEW_LINES) {
		return false;
	}
#if CONFIG_DMR
	const sct_board_t *b = sct_board_get();
	sct_dmr_stats_t st;

	if (b == NULL) {
		dl_fmt(buf, len, "%s=none", keys[i]);
		return true;
	}
	sct_dmr_get_stats(&st);
	switch (i) {
	case 0:
		line_boot(buf, len);
		break;
	case 1:
		line_engine(buf, len, b, &st);
		break;
	case 2:		// the PCM stream: microphone blocks, speaker blocks, lost, waits, microphone lost, stalls,
			// the board's speaker feed: stalls, requests that took no block, setups
		dl_fmt(buf, len, "pcm=%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu", (unsigned long)st.pcm_mic, (unsigned long)st.pcm_spk,
		       (unsigned long)st.pcm_spk_lost, (unsigned long)st.pcm_spk_wait, (unsigned long)st.pcm_mic_lost,
		       (unsigned long)st.pcm_stalls, (unsigned long)st.spk_stalls, (unsigned long)st.spk_held,
		       (unsigned long)st.spk_setups);
		break;
	case 3:		// the encoder's frames for the MCU (rec_begin): given, lost
		dl_fmt(buf, len, "rec=%lu,%lu", (unsigned long)st.rec_frames, (unsigned long)st.rec_lost);
		break;
	case 4:		// the vocoder's play of frames from the MCU: blocks, frames dropped, blocks late
		dl_fmt(buf, len, "play=%lu,%lu,%lu", (unsigned long)st.play_blocks, (unsigned long)st.play_lost,
		       (unsigned long)st.play_late);
		break;
	case 5:		// voice frames through the MCU (hotspot, privacy): route, received, received missing, blocks sent,
			// frames missing in them, dropped
		dl_fmt(buf, len, "sct_vf=%02x,%lu,%lu,%lu,%lu,%lu", st.vf_io, (unsigned long)st.vf_rx,
		       (unsigned long)st.vf_rx_short, (unsigned long)st.vf_tx_blocks, (unsigned long)st.vf_tx_short,
		       (unsigned long)st.vf_lost);
		break;
	case 6:
#if CONFIG_AIR
		line_ring(buf, len, b->ring);
#else
		dl_fmt(buf, len, "ring.built=0");
#endif
		break;
	case 8:		// transmissions ended at the burst line's last fall, not by the chip's report
		sct_board_view_tx_early(buf, len);
		break;
	default:	// the NXDN image (sct_nxdn.h): frames, SACCH messages, bad packets, refused writes, frames sent, the
			// chip's requests, signals lost, boots, state, transmit state, unanswered
		if (b->nxdn_stats == NULL) {
			dl_fmt(buf, len, "sct_nxdn=none");
			break;
		}
		sct_nxdn_stats_t n;

		b->nxdn_stats(&n);
		dl_fmt(buf, len, "sct_nxdn=%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,st%u,tx%u,un%lu", (unsigned long)n.frames,
		       (unsigned long)n.sacch, (unsigned long)n.bad, (unsigned long)n.refused, (unsigned long)n.tx_frames,
		       (unsigned long)n.tx_requests, (unsigned long)n.losts, (unsigned long)n.boots, n.state, n.tx,
		       (unsigned long)n.unanswered);
		break;
	}
#else
	dl_fmt(buf, len, "%s.built=0", keys[i]);
#endif
	return true;
}

#endif	// CONFIG_DEBUGLINK

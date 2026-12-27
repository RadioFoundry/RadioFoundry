// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The m17 section: M17 conventional on the channel (docs/spec/m17.md 8.1, 10): the call heard, the CAN in force,
// whether BERT is running, and the engine's counters. "m17.built=0" without CONFIG_M17
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_M17
#include "m17/m17.h"
#include "radio/radio_m17.h"
#if CONFIG_DEBUGLINK && CONFIG_M17_VOICE
#endif
#if CONFIG_M17_VOICE
#include "m17/m17Voice.h"
#endif
#endif

#if CONFIG_M17 && CONFIG_M17_PACKET
static void packet_line(dl_text_t *t, const radio_m17_packet_stats_t *s, const radio_m17_packet_rx_snap_t *rx,
		const radio_m17_packet_tx_snap_t *tx)
{
	uint8_t raw[M17_ADDR_BYTES];
	char dst[RADIO_M17_CALL_LEN];

	dl_text(t, "m17.\1packet.built=1\npackets=%u\npacket_crc_fail=%u\nfec_bits=%u\n",
		(unsigned)s->crc_ok, (unsigned)s->crc_fail, (unsigned)s->fec_samples);
	dl_text(t, "m17.\1fec_reject=%u\ncan_reject=%u\npacket.unsupported=%u\npacket.bad_address=%u\n"
		"packet.malformed=%u\npacket.fec_peak=%u\n", (unsigned)s->fec_reject, (unsigned)s->can_reject,
		(unsigned)s->unsupported_type, (unsigned)s->bad_address, (unsigned)s->malformed_text,
		(unsigned)s->fec_peak);
	dl_text(t, "m17.packet.rx_\1seq=%u\nsrc=%s\nlen=%u\ncut=%u\n",
		(unsigned)rx->rx_seq, rx->rx_src, (unsigned)rx->rx_len, rx->rx_cut ? 1u : 0u);
	dl_text(t, "m17.packet.rx_hex=");
	for (uint8_t i = 0; i < rx->rx_wire_len; i++)
		dl_text(t, "%02x", rx->rx_wire[i]);
	dl_text(t, "\n");
	for (unsigned i = 0; i < sizeof raw; i++)
		raw[i] = (uint8_t)(tx->tx_dst >> (8u * (sizeof raw - 1u - i)));
	if (!m17_addr_decode(raw, dst, sizeof dst))
		dst[0] = '\0';
	dl_text(t, "m17.packet.tx_\1seq=%u\ndst=%s\nresult=%u\n",
		(unsigned)tx->tx_seq, dst, (unsigned)tx->tx_result);
}
#endif

void debuglink_view_m17(const radio_view_t *v, dl_text_t *t)
{
#if CONFIG_M17
	const radio_m17_view_t *m = &v->m17;
	radio_m17_stats_t c;
	radio_m17_settings_t s;

	dl_text(t, "m17.\1built=1\non=%u\nfit=%u\nsrc=%s\ndst=%s\ncan=%u\nlate=%u\n",
		(m->flags & RADIO_M17_ON) != 0, m->fit, m->caller, m->dest, m->can, (m->flags & RADIO_M17_LATE) != 0);
#if CONFIG_M17_VOICE
	// The voice receive counters are in the m17_voice section (debuglink_view_m17_rx.c): with them and the packet
	// keys this one outgrew a reply
	dl_text(t, "m17.\1voice_mem=%u\nengine_bytes=%u\n",
		(m->flags & RADIO_M17_VOICE_MEM) != 0 ? 1u : 0u, (unsigned)radio_m17_engine_bytes());
#endif
	if (radio_m17_in_force(&s)) {
		uint8_t raw[M17_ADDR_BYTES];
		char dst[RADIO_M17_CALL_LEN];

		for (unsigned i = 0; i < sizeof raw; i++)
			raw[i] = (uint8_t)(s.dst >> (8u * (sizeof raw - 1u - i)));
		if (!m17_addr_decode(raw, dst, sizeof dst))
			dst[0] = '\0';
		dl_text(t, "m17.run.\1can=%u\nsquelch=%u\ndst=%s\ncall=%s\n",
			s.can, s.can_squelch, dst, s.callsign);
	}
	radio_m17_stats(&c);
	dl_text(t, "m17.bert.\1on=%u\nsync=%u\nbits=%u\nerrs=%u\nframes=%u\n",
		radio_m17_bert_on(), c.bert_synced, (unsigned)c.bert_bits, (unsigned)c.bert_errors, (unsigned)c.bert_frames);
	dl_text(t, "m17.\1begins=%u\nbegin_fails=%u\n", (unsigned)c.begins, (unsigned)c.begin_fails);
#if CONFIG_M17_PACKET
	{
		radio_m17_packet_stats_t ps;
		radio_m17_packet_rx_snap_t rx;
		radio_m17_packet_tx_snap_t tx;

		radio_m17_packet_stats(&ps);
		radio_m17_packet_rx_snap(&rx);
		radio_m17_packet_tx_snap(&tx);
		packet_line(t, &ps, &rx, &tx);
	}
#else
	dl_text(t, "m17.packet.built=0\n");
#endif
#else
	(void)v;
	dl_text(t, "m17.built=0\n");
#endif
}

void debuglink_m17_reset(void)
{
#if CONFIG_M17
	radio_m17_reset_stats();
#if CONFIG_M17_VOICE
	m17VoiceFecReset();
#endif
#endif
}

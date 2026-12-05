// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// USRP voice over UDP on the radio's network address (usrp_net.h)
#include "config.h"
#if CONFIG_NET_USRP	// the whole file
#include "net/webctl.h"
#include "usbaudio/usrp_net.h"
#include "usbaudio/usrp.h"
#include "usbaudio/audio_mux.h"
#include "dmr/ipGateway.h"
#include "dmr/ambe/ambeVoice.h"
#include "radio/radio.h"
#include "hostlink/hostlink_view.h"
#include "board.h"
#include "hal_time.h"
#if CONFIG_USRP_SERIAL
#include "usbaudio/usrp_serial.h"
#endif

#define VIEW_MS		20u	// the radio's state (squelch, mode) read this often
#define SEND_BUDGET_MS	40u	// one poll sends audio for at most this long (send_rx)

typedef struct {
	uint32_t sent;		// frames sent to the peer
	uint32_t send_busy;	// frames dropped: the link refused them
	uint32_t refused;	// keyups not transmitted: hotspot mode, FM on a board without the transmit tap, P25, NXDN, YSF
	uint32_t tx_lost;	// keyed, but the radio not transmitting for USRP_TX_LOST_MS (TOT, refused, PTT taken): unkeyed
	uint32_t ptt_downs;	// transmissions started for the peer
} usrp_net_stats_t;

// ADPCM where the IP link is the UART: a quarter of PCM's payload, so 115200 baud carries it (docs/spec/usrp-adpcm.md)
#if USRP_ADPCM
#define TX_TYPE		USRP_TYPE_VOICE_ADPCM
#else
#define TX_TYPE		USRP_TYPE_VOICE
#endif

static usrp_link_t link;
static usrp_net_stats_t st;
static uint32_t view_ms;
static bool view_read;
static uint32_t peer_ip;	// learned from the last valid frame, 0 = none (the host's address then)
static uint32_t peer_ms;
static bool tx_on;		// we asked the radio to transmit
static uint32_t tx_seen_ms;	// tx_on: the key, or the last view that showed the radio transmitting
#define USRP_TX_LOST_MS	5000u	// keyed but not transmitting this long (a trunked grant can take seconds): unkey
static bool cos_sent;		// the last frame we sent had keyup 1
static bool rx_on;
static int16_t pcm[USRP_FRAME_SAMPLES];
#if CONFIG_USRP_SERIAL
static bool serial;		// this poll's transport: SLIP frames on the serial port (usrp_serial.c), not UDP
#endif

static bool dmr_mode(void)
{
	return hostlink_view.ch.mode == RADIO_MODE_DMR;
}

static bool fm_mode(void)
{
	return hostlink_view.ch.mode == RADIO_MODE_FM;
}

static bool fm_rx_audio(void)
{
	const hal_audio_tap_t *tap = board.audio_tap;
	return tap != NULL && (tap->caps & AUDIO_TAP_FM_RX) != 0;
}

// FM receive audio only from a board whose stream carries it: elsewhere the stream's input is the microphone
static audio_mux_rx_t rx_source(void)
{
	if (hostlink_view.hotspot) {
		return AUDIO_MUX_RX_OFF;
	}
	if (audio_mux_host_only_on()) {
		return dmr_mode() ? AUDIO_MUX_RX_SILENT : AUDIO_MUX_RX_INPUT;	// its input is FM receive audio
	}
	if (dmr_mode()) {
		return AUDIO_MUX_RX_OUTPUT;
	}
	return fm_rx_audio() ? AUDIO_MUX_RX_INPUT : AUDIO_MUX_RX_SILENT;
}

static void unkey(void)
{
	if (tx_on) {
		tx_on = false;
		audio_mux_host_tx(false, false);
		radio_req_ptt(false);
		ambeVoiceHostAudio(false);
#if USRP_ADPCM
		ipGatewayQuiet(0);
#endif
	}
}

static void key(void)
{
	if (tx_on) {
		return;
	}
	const hal_audio_tap_t *tap = board.audio_tap;
	bool fm_ok = tap != NULL && tap->fm_tx_inject != NULL && (tap->caps & AUDIO_TAP_FM_TX) != 0;
	// Only FM and DMR take the host's audio: in another mode the key would transmit the microphone.
	// DMR from the host needs the radio's own PCM stream: a host-only one carries FM receive audio alone
	bool dmr_ok = !audio_mux_host_only_on();
	if (hostlink_view.hotspot || !(dmr_mode() ? dmr_ok : fm_mode() && fm_ok)) {
		st.refused++;
		return;
	}
	tx_on = true;
	tx_seen_ms = hal_millis();
	st.ptt_downs++;
	ambeVoiceHostAudio(dmr_mode());
#if USRP_ADPCM
	ipGatewayQuiet(USRP_PORT);	// the stream alone on the UART host link (radio/host_tx.h)
#endif
	audio_mux_host_tx(true, dmr_mode());
	radio_req_ptt_host(true);
}

static void event(usrp_event_t ev)
{
	switch (ev) {
	case USRP_EV_KEY:
		key();
		break;
	case USRP_EV_UNKEY:
	case USRP_EV_TIMEOUT:
	case USRP_EV_TX_LIMIT:
		unkey();
		break;
	default:
		break;
	}
}

// A datagram from the peer, whichever transport brought it. True when it was valid
static bool frame_in(const uint8_t *data, size_t length, uint32_t now_ms)
{
	uint32_t bad = link.stats.bad;
	bool voice = false;
	usrp_event_t ev = usrp_link_rx(&link, data, length, now_ms, pcm, &voice);
	event(ev);
	if (voice && link.keyed && tx_on) {
		audio_mux_host_push(pcm, USRP_FRAME_SAMPLES);
	}
	return link.stats.bad == bad;
}

static void udp_in(bool air, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, const uint8_t *data,
		   int length)
{
	(void)sport;
	(void)dst;
	(void)dport;
	if (air || length < 0) {
		return;
	}
	uint32_t now = hal_millis();
	if (frame_in(data, (size_t)length, now)) {
		peer_ip = src;		// a valid frame: answer this peer
		peer_ms = now;
	}
}

#if CONFIG_USRP_SERIAL
bool usrp_net_frame_in(const uint8_t *data, size_t length, uint32_t now_ms)
{
	return frame_in(data, length, now_ms);
}
#endif

void usrp_net_start(void)
{
	usrp_link_init(&link, NULL);
	ipGatewayUdpBind(USRP_PORT, udp_in);
}

static uint32_t peer(uint32_t now_ms)
{
	if (peer_ip != 0 && usrp_since(now_ms, peer_ms) >= USRP_PEER_IDLE_MS) {
		peer_ip = 0;
	}
	return peer_ip != 0 ? peer_ip : ipGatewayHostIP();
}

// The receiver's audio, one frame per 20 ms block, while the squelch is open and one keyup 0 frame after it closes
//
// A send over the UART blocks while the frame clocks out (ADPCM: 13 ms of its 20 ms), so a pass stops after
// SEND_BUDGET_MS and the host link reads its port and the squelch state again. The rest of the backlog waits in the
// ring for the next pass: DMR audio comes three blocks at once, and dropping what one pass can't send lost a quarter
// of the frames. A link that can't keep up loses audio where the ring overflows (mux.rx_overflow)
static void send_rx(uint32_t now_ms)
{
	bool cos = hostlink_view.state == RS_RX && !tx_on && !hostlink_view.hotspot;
	uint32_t t0 = hal_millis();
	while (audio_mux_host_avail() >= USRP_FRAME_SAMPLES) {
		if ((hal_millis() - t0) >= SEND_BUDGET_MS) {
			break;
		}
		audio_mux_host_read(pcm, USRP_FRAME_SAMPLES);
#if CONFIG_NET_WEBCTL
		webctl_audio(pcm, USRP_FRAME_SAMPLES, cos);	// the web page's receive audio: the same frames
#endif
		if (!cos && !cos_sent) {
			continue;
		}
#if CONFIG_USRP_SERIAL
		if (serial) {
			uint8_t out[USRP_ADPCM_LEN];
			size_t n = usrp_link_tx(&link, out, sizeof out, cos ? pcm : NULL, cos, TX_TYPE);
			if (n != 0 && usrp_serial_send(out, n)) {
				st.sent++;
				cos_sent = cos;
			} else {
				st.send_busy++;
			}
			continue;
		}
#endif
		uint32_t ip = peer(now_ms);
		if (ip == 0) {
			continue;
		}
		uint8_t *out = ipGatewayUdpPayload();
		size_t n = usrp_link_tx(&link, out, IPGW_UDP_PAYLOAD_MAX, cos ? pcm : NULL, cos, TX_TYPE);
		if (n != 0 && ipGatewayUdpSend(ip, USRP_PORT, USRP_PEER_PORT, out, (int)n)) {
			st.sent++;
			cos_sent = cos;
		} else {
			st.send_busy++;
		}
	}
}

static void poll(uint32_t now_ms, bool up)
{
	if (!view_read || (now_ms - view_ms) >= VIEW_MS) {
		view_read = true;
		view_ms = now_ms;
		radio_get_view(&hostlink_view);
	}
	if (!up) {
		unkey();
		if (rx_on) {
			rx_on = false;
			audio_mux_host_rx(AUDIO_MUX_RX_OFF);
		}
		cos_sent = false;
		return;
	}
	if (hostlink_view.hotspot) {
		unkey();	// hotspot mode owns the modem (usb-audio.md 6.5)
	}
	// The radio ended or refused the transmission itself (its TOT, a receive-only channel, a local PTT's release):
	// unkey, so the host-transmit holds (radio/host_tx.h) don't outlive it. The peer's stream stays locked out until
	// its keyup 0, as at the 180 s limit. usrp_since: key() stamps the clock itself, which can be after a caller's now
	if (tx_on) {
		if (hostlink_view.state == RS_TX) {
			tx_seen_ms = now_ms;
		} else if (usrp_since(now_ms, tx_seen_ms) >= USRP_TX_LOST_MS) {
			st.tx_lost++;
			unkey();
		}
	}
	event(usrp_link_tick(&link, now_ms));
	audio_mux_host_rx(rx_source());
	rx_on = !hostlink_view.hotspot;
	send_rx(now_ms);
}

void usrp_net_poll(uint32_t now_ms, bool up)
{
#if CONFIG_USRP_SERIAL
	serial = false;
#endif
	poll(now_ms, up);
}

#if CONFIG_USRP_SERIAL
void usrp_net_serial_poll(uint32_t now_ms, bool up)
{
	serial = true;
	poll(now_ms, up);
}
#endif

#if USRP_ADPCM
bool usrp_net_voice(void)
{
	return cos_sent;
}
#endif

void usrp_net_view(dl_text_t *t)
{
	const usrp_link_stats_t *l = &link.stats;
	audio_mux_stats_t m;
	pcm_slip_stats_t s;

	audio_mux_stats(&m);
	audio_mux_slip_stats(&s);
	dl_text(t, "usrp.\1peer=%u.%u.%u.%u\nkeyed=%u\ntx=%u\ncos=%u\nrx_on=%u\n",
		(unsigned)(peer_ip >> 24), (unsigned)((peer_ip >> 16) & 0xFFu), (unsigned)((peer_ip >> 8) & 0xFFu),
		(unsigned)(peer_ip & 0xFFu), link.keyed, tx_on, cos_sent, rx_on);
	dl_text(t, "usrp.\1frames=%u\nvoice=%u\nlost=%u\nout_of_order=%u\nbad=%u\n",
		(unsigned)l->frames, (unsigned)l->voice, (unsigned)l->lost, (unsigned)l->out_of_order, (unsigned)l->bad);
	dl_text(t, "usrp.\1keys=%u\ntimeouts=%u\ntx_limits=%u\nsent=%u\nsend_busy=%u\nrefused=%u\n",
		(unsigned)l->keys, (unsigned)l->timeouts, (unsigned)l->tx_limits, (unsigned)st.sent,
		(unsigned)st.send_busy, (unsigned)st.refused);
	dl_text(t, "usrp.\1tx_lost=%u\nfm_rx_audio=%u\n", (unsigned)st.tx_lost, fm_rx_audio());
	dl_text(t, "usrp.ptt_downs=%u\nmux.blocks=%u\nmux.rx_samples=%u\nmux.rx_overflow=%u\nmux.tx_blocks=%u\n",
		(unsigned)st.ptt_downs, (unsigned)m.blocks, (unsigned)m.rx_samples, (unsigned)m.rx_overflow,
		(unsigned)m.tx_blocks);
	dl_text(t, "mux.\1fm_pulls=%u\nstarts=%u\nstart_fails=%u\ntx_fill=%u\n", (unsigned)m.fm_pulls,
		(unsigned)m.starts, (unsigned)m.start_fails, (unsigned)audio_mux_host_tx_fill());
	dl_text(t, "slip.\1pushed=%u\nunderruns=%u\ndrops=%u\nrepeats=%u\nprimes=%u\n",
		(unsigned)s.pushed, (unsigned)s.underruns, (unsigned)s.drops, (unsigned)s.repeats, (unsigned)s.primes);
	dl_text(t, "slip.overflow=%u\nmux.fm_in=%u\nmux.fm_in_fails=%u\n", (unsigned)s.overflow, (unsigned)m.fm_in,
		(unsigned)m.fm_in_fails);
}

#endif	// CONFIG_NET_USRP

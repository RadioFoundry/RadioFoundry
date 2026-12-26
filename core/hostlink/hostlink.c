// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The host link task (see hostlink.h)
#include <string.h>
#include "config.h"
#include "radio/host_tx.h"
#include "hostlink/hostlink.h"
#include "board.h"
#include "hal_time.h"
#if CONFIG_HOTSPOT
#include "hotspot/mmdvm.h"
#include "hotspot/hotspot.h"
#if CONFIG_SFR
#include "hotspot/hotspotSfr.h"
#endif
#if CONFIG_HOTSPOT_SPLIT
#include "hotspot/hotspotSplit.h"
#endif
#endif
#if CONFIG_DEBUGLINK
#include "debuglink/debuglink.h"
#elif CONFIG_STUB_ENTRY
#include "stubentry/stub_entry.h"
#endif
#if CONFIG_CPS_FAST
#include "cps/cps_fast.h"
#endif
#if CONFIG_TFTP
#include "net/tftp_codeplug.h"
#endif
#if CONFIG_DMR_IP_GATEWAY
#include "hostlink/hostlink_net.h"
#include "dmr/ipGateway.h"
#endif
#if CONFIG_SNMP
#include "snmp/snmp_agent.h"
#endif
#if CONFIG_APRS
#include "aprs/aprs_host.h"
#endif
#if CONFIG_NET_LOCAL
#include "net/net.h"
#endif
#if CONFIG_NET_PPP
#include "hostlink/hostlink_ppp.h"
#include "net/ppp.h"
#endif
#if USRP_ADPCM
#include "usbaudio/usrp_net.h"
#endif
#if CONFIG_BT_TUNNEL
#include "hostlink/bt_tunnel.h"
#endif
#include "debuglink/dlog.h"
#include "settings/settings.h"
#include "app/watchdog.h"
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"

#define HOSTLINK_TASK_PRIORITY	3	// with input and USB; above the UI (core/app/app.c task table)
#ifdef HOSTLINK_TASK_STACK
// the board's (board.mk), for a deeper chain on its platform
#elif CONFIG_DEBUGLINK
// words: MMDVM frames on the stack; debug link replies format diagnostics lines. The deepest chain (a hotspot frame
// on air > the radio view copied, with the trunked system's view in it, or an HTTP request > a debug link view) reads
// up to 2648 bytes with the CI's toolchain on the deepest board, and stack-check.md's overhead and margin come on top.
// The HTTP dispatch checks a request's Origin and Host (four words), and link-time inlining moves the frames by a word
// or two from build to build (three words)
#define HOSTLINK_TASK_STACK	752
#else
// words: MMDVM frames are built on the stack. The deepest chain without the debug link is a hotspot start into an SCT
// baseband (its PCM switch sends a vocoder block): 2176 bytes on the deepest board with the CI's toolchain, and
// stack-check.md's overhead and margin come on top, with three words for link-time inlining
#define HOSTLINK_TASK_STACK	640
#endif
#define POLL_IDLE_MS		20	// the housekeeping pass while nothing arrives: each costs 150-400 us of cold code
#define POLL_MS			5	// hotspot, CPS, a codeplug commit and USB network housekeeping while nothing arrives
#define POLL_TUNNEL_MS		2	// a Bluetooth module's bytes don't wake the wait, and its ring holds 44 ms of them
#define READ_CHUNK		64
#define TUNNEL_CHUNKS		8	// a ring's worth (512 bytes) of a Bluetooth module's bytes at a time
#define CPS_GAP_MS		3	// a new CPS request starts after this much quiet (open-firmware-cps.md 1.2)
#define PPP_FLAG		0x7E	// starts every PPP frame (RFC 1662); no other protocol here starts a request with it
#define KISS_FEND_BYTE		0xC0	// a short low pulse reads as this too
// The platform's host port is a UART (platform.mk): a transmission can disturb its line, so a lone 0xE0 or 0xC0 is
// checked before it changes the protocol. A USB port carries no such noise and builds without those checks
#ifndef HAL_HOST_PORT_UART
#define HAL_HOST_PORT_UART	0
#endif

#ifndef RFOUNDRY_GIT
#define RFOUNDRY_GIT "unknown"
#endif

static volatile hostlink_mode_t mode = HOSTLINK_IDLE;
#if CONFIG_BT_HOSTLINK
// The port the current request came from: the host port or the Bluetooth module's serial link (bluetooth.md 6).
// Replies go there; the other port's bytes wait their turn while a protocol holds this one, and are dropped
static const hal_stream_t *active;
static bool bt_up;			// the Bluetooth port started
static uint32_t port_drops;		// bytes dropped from the port not active
#endif
static volatile hostlink_leave_t last_leave = HOSTLINK_STAY;
static volatile bool hotspot_allowed = true;
static volatile bool exit_requested;
static volatile int8_t usb_switch = -1;		// a personality switch asked for: 1 network, 0 serial, -1 none
#if CONFIG_NET_PPP
static volatile int8_t ppp_switch = -1;		// PPP asked for: 1 start, 0 end, -1 none
static bool ppp_on;				// the port carries PPP: its bytes go to core/net/ppp.c, the serial
						// protocols run over UDP (the network personality, as on the adapter)
#endif
static hostlink_cps_fn cps_handler;
static bool (*cps_mid_request)(void);
static bool (*cps_request_start_fn)(uint8_t b);
static uint32_t (*cps_answered_fn)(void);
static uint32_t cps_answered_at_entry;
static uint32_t noise_bytes;
static hostlink_side_hold_t side_hold;
// What the port has seen, in one block: separate small statics each cost alignment padding, and the tightest radio's
// RAM has no room for it
static struct {
	uint32_t last_rx_ms;
	hostlink_probe_t probe;		// mmdvm_probe: a possible frame's first bytes
	uint32_t fend_ms;		// tnc_probe: when the held FEND came
	bool fend_held;
	bool rx_seen;
} sniff;
static const hostlink_side_t *side;
static const hostlink_tnc_t *tnc;
static uint32_t last_byte_ms;
static uint32_t last_main_ms;		// the last byte for the mode's own protocol (side frames don't count)
static bool side_ended;			// a side frame just ended: the next byte is at a request boundary
#if CONFIG_NET_LOCAL && CONFIG_DMR_IP_GATEWAY
static bool net_was_on;			// the last pass ran the network personality
#endif
#if CONFIG_HOTSPOT
static mmdvm_framer_t framer;
static char description[64];
static hostlink_session_t session;
static uint32_t entered_ms;		// when hotspot mode began (idle time before the first whole frame)
static uint32_t noise_count;		// 0xE0 starts that never opened an MMDVM session (hostlink_hotspot_noise)
#endif

hostlink_mode_t hostlink_mode(void)
{
#if CONFIG_HOTSPOT
	if ((mode == HOSTLINK_HOTSPOT) && mmdvm_in_trial()) {
		return HOSTLINK_IDLE;	// a trial (hostlink.h): no screen until a host shows itself
	}
#endif
	return mode;
}

uint32_t hostlink_hotspot_noise(void)
{
#if CONFIG_HOTSPOT
	return noise_count;
#else
	return 0;
#endif
}

hostlink_leave_t hostlink_last_leave(void)
{
	return last_leave;
}

void hostlink_set_hotspot_allowed(bool allowed)
{
	hotspot_allowed = allowed;
	if (!allowed) {
		exit_requested = true;
	}
}

void hostlink_hotspot_exit(void)
{
	exit_requested = true;
}

bool hostlink_request_usb_network(bool network)
{
	if ((board.netif == NULL) || (board.netif->select == NULL)) {
		return false;
	}
	usb_switch = network ? 1 : 0;
	return true;
}

bool hostlink_network_mode(void)
{
	return (board.netif != NULL) && board.netif->selected();
}

// How long a pass waits for input. 20 ms when the serial port is idle or carries PPP, whose bytes wake the wait. The 5 ms
// pass stays where the pass itself does the work: hotspot mode (MMDVM timing), CPS (a request without a length ends at
// a gap), a codeplug commit by the fast protocol or TFTP (one sector a pass, while the client only polls or waits) and
// a USB network link (its frames don't wake the wait, the pass collects them). Out of line: inlined, the codeplug
// protocol's stats copy added 24 bytes to hostlink_task's frame, which is under every deep chain of the task
static uint32_t __attribute__((noinline)) poll_ms(hostlink_mode_t m)
{
#if CONFIG_BT_TUNNEL
	if (bt_tunnel_active()) {
		return POLL_TUNNEL_MS;
	}
#endif
	if (m != HOSTLINK_IDLE) {
		return POLL_MS;
	}
#if CONFIG_CPS_FAST
	cps_fast_stats_t cs;
	cps_fast_get_stats(&cs);
	if (cs.state == CPSF_ST_COMMITTING) {
		return POLL_MS;
	}
#endif
	if (hostlink_network_mode()) {
#if CONFIG_NET_PPP
#if CONFIG_TFTP
		if (tftp_codeplug_writing()) {
			return POLL_MS;	// a TFTP codeplug commit copies one sector a pass too
		}
#endif
#if USRP_ADPCM
		if (usrp_net_voice()) {
			return POLL_MS;	// a frame every 20 ms: sent as it comes, not three at a time a pass later
		}
#endif
		return ppp_running() ? POLL_IDLE_MS : POLL_MS;
#else
		return POLL_MS;
#endif
	}
	return POLL_IDLE_MS;
}

#if CONFIG_NET_PPP
void hostlink_request_ppp(bool on)
{
	ppp_switch = on ? 1 : 0;
}
#endif

uint32_t hostlink_noise_bytes(void)
{
	return noise_bytes;
}

uint32_t hostlink_port_state(uint32_t now_ms)
{
	uint32_t s = sniff.rx_seen ? ((now_ms - sniff.last_rx_ms) / 1000u) : 255u;

	return ((uint32_t)mode << 24) | (((s > 255u) ? 255u : s) << 16);
}

void hostlink_side_hold(bool on, uint32_t now_ms)
{
	hostlink_side_hold_set(&side_hold, on, now_ms);
}

void hostlink_side_frame(uint32_t now_ms)
{
	hostlink_side_hold_frame(&side_hold, now_ms);
	if (hostlink_side_hold_active(&side_hold, now_ms) && (mode == HOSTLINK_CPS) && (cps_answered_fn != NULL) &&
	    (cps_answered_fn() == cps_answered_at_entry) && ((cps_mid_request == NULL) || !cps_mid_request())) {
		mode = HOSTLINK_IDLE;	// noise opened it: no request was ever answered
	}
}

void hostlink_set_cps_handler(hostlink_cps_fn fn, bool (*mid_request)(void), bool (*request_start)(uint8_t b),
			      uint32_t (*answered)(void))
{
	cps_handler = fn;
	cps_mid_request = mid_request;
	cps_request_start_fn = request_start;
	cps_answered_fn = answered;
}

void hostlink_set_side_protocol(const hostlink_side_t *p)
{
	side = p;
}

void hostlink_set_tnc(const hostlink_tnc_t *t)
{
	tnc = t;
}

// The port the current request came from
static const hal_stream_t *cur_port(void)
{
#if CONFIG_BT_HOSTLINK
	if (active != NULL) {
		return active;
	}
#endif
	return board.host_port;
}

size_t hostlink_port_write(const uint8_t *buf, size_t len)
{
	const hal_stream_t *p = cur_port();
	return p != NULL ? p->write(buf, len) : 0;
}

bool hostlink_remote(void)
{
	return cur_port() != board.host_port;
}

size_t hostlink_write(const uint8_t *buf, size_t len)
{
#if CONFIG_DMR_IP_GATEWAY
	if (hostlink_network_mode()) {
		return hostlink_net_write(buf, len);	// UDP serial: to whoever last sent to the radio's serial port
	}
#endif
	return hostlink_port_write(buf, len);
}

#if CONFIG_HOTSPOT
static void mmdvm_write(const uint8_t *buf, size_t len)
{
	hostlink_write(buf, len);
}

static const mmdvm_io_t mmdvm_io = {
	.write = mmdvm_write,
	.description = description,
};

static void make_description(void)
{
	static const char prefix[] = "RadioFoundry ";
	const char *parts[3] = { prefix, board.name, " " RFOUNDRY_GIT };
	size_t n = 0;

	for (int p = 0; p < 3; p++) {
		for (const char *s = parts[p]; (*s != '\0') && (n < sizeof(description) - 1); s++) {
			description[n++] = *s;
		}
	}
	description[n] = '\0';
}

static void leave_hotspot(hostlink_leave_t why)
{
	static const char *const names[] = { "", "user", "port closed (DTR dropped)", "port gone", "idle" };

	last_leave = why;
	dlog("hostlink: leaving hotspot mode: %s", ((unsigned)why < 5) ? names[why] : "?");
	(void)names;	// dlog() may be compiled out
	mmdvm_end();
	mmdvm_framer_reset(&framer);
	mode = HOSTLINK_IDLE;
}

// The 0xE0 that began the trial wasn't a host: line noise on a UART (a loose cable). Back to idle without a trace on
// the screen or in hostlink_last_leave
static void trial_failed(void)
{
	noise_count++;
	dlog("hostlink: 0xE0 without an MMDVM host (line noise?)");
	mmdvm_end();
	mmdvm_framer_reset(&framer);
	mode = HOSTLINK_IDLE;
}

static bool framer_idle(void)
{
	return (framer.len == 0) && (framer.skip == 0);
}

// MMDVM bytes up to the end of buf, or up to a side protocol frame starting between MMDVM frames. Returns the bytes
// taken
static size_t feed_mmdvm(const uint8_t *buf, size_t len, uint32_t now)
{
	for (size_t i = 0; i < len; i++) {
		if ((i > 0) && (side != NULL) && (buf[i] == side->start) && framer_idle()) {
			return i;
		}
		uint32_t junk = framer.junk + framer.skipped;
		uint16_t n = mmdvm_framer_byte(&framer, buf[i]);

		bool dropped = (n > 0) && !mmdvm_frame(framer.buf, n, now);

		if (hostlink_trial_failed(!mmdvm_in_trial(), dropped, framer.junk + framer.skipped != junk, now - entered_ms)) {
			trial_failed();		// a host sends neither junk nor another command first
			return i + 1;		// the rest goes to the protocols again
		}
	}
	return len;
}
#endif	// CONFIG_HOTSPOT

// Bytes of the side protocol at the start of buf, if they are its own (see hostlink.h for where a frame may start)
static size_t side_take(const uint8_t *buf, size_t len, uint32_t now, bool new_request)
{
	if (side == NULL) {
		return 0;
	}
	if (!side->in_frame(now)) {
		if (buf[0] != side->start) {
			return 0;
		}
		switch (mode) {
		case HOSTLINK_HOTSPOT:
#if CONFIG_HOTSPOT
			if (!framer_idle()) {
				return 0;
			}
#endif
			break;
		case HOSTLINK_CPS:
			// With no part of a request held, the byte can't be CPS data. Noise that keeps arriving leaves
			// no quiet gap, and must not hold the debug link off for as long as it lasts
			if (!new_request && ((cps_mid_request == NULL) || cps_mid_request())) {
				return 0;
			}
			break;
		case HOSTLINK_TNC:
			if (tnc->in_frame()) {
				return 0;
			}
			break;
		case HOSTLINK_IDLE:
			break;
		}
	}
	return side->feed(buf, len, now);
}

#if CONFIG_HOTSPOT
static void hotspot_enter(uint32_t now)
{
	mode = HOSTLINK_HOTSPOT;
	mmdvm_framer_reset(&framer);
	hostlink_session_start(&session, (cur_port() != NULL) && cur_port()->connected());
	entered_ms = now;
	mmdvm_trial_begin();
	dlog("hostlink: 0xE0: hotspot trial");
}

#if HAL_HOST_PORT_UART
static size_t dispatch_main(const uint8_t *buf, size_t len, uint32_t now, bool new_request);
#endif

// A transmission can disturb a UART line shared with other signals, and a short low pulse reads as 0xE0: the port
// changes mode only for what looks like a frame (hostlink_probe_feed decides). A frame enters hotspot mode; noise sends
// the bytes held after the 0xE0 on as a new request (a CPS request starting within HOSTLINK_PROBE_MS of the pulse).
// Returns the bytes taken, 0 when buf is not part of a possible frame
static size_t mmdvm_probe(const uint8_t *buf, size_t len, uint32_t now, bool new_request)
{
#if HAL_HOST_PORT_UART
	size_t taken;
	hostlink_probe_verdict_t v = hostlink_probe_feed(&sniff.probe, buf, len, now, new_request,
							 (side != NULL) ? (int)side->start : -1, &taken, &noise_bytes);

	if (v == HOSTLINK_PROBE_NOISE) {
		uint8_t rest[HOSTLINK_PROBE_LEN - 1u];
		size_t k = 0;

		memcpy(rest, &sniff.probe.b[1], sizeof(rest));
		while (k < sizeof(rest)) {
			size_t n = dispatch_main(&rest[k], sizeof(rest) - k, now, k == 0);

			if (n == 0) {
				break;
			}
			k += n;
		}
	} else if (v == HOSTLINK_PROBE_FRAME) {
		hotspot_enter(now);
		(void)feed_mmdvm(sniff.probe.b, HOSTLINK_PROBE_LEN, now);
	}
	return taken;
#else
	(void)len;
	if (new_request && (buf[0] == MMDVM_FRAME_START)) {
		hotspot_enter(now);	// the caller's hotspot branch feeds buf
	}
	return 0;
#endif
}
#endif	// CONFIG_HOTSPOT

// A KISS client's first frame starts with FEND and a command or another FEND. A FEND at the end of a chunk waits for the
// next byte. Returns the bytes taken, 0 when buf is not for the TNC
static size_t tnc_probe(const uint8_t *buf, size_t len, uint32_t now, bool new_request)
{
#if HAL_HOST_PORT_UART
	const uint8_t fend = KISS_FEND_BYTE;

	if (sniff.fend_held) {
		bool fresh = (now - sniff.fend_ms) <= HOSTLINK_PROBE_MS;

		sniff.fend_held = false;
		if (!fresh || !hostlink_kiss_second(buf[0])) {
			noise_bytes++;
		} else {
			mode = HOSTLINK_TNC;
			dlog("hostlink: TNC (KISS)");
			tnc->feed(&fend, 1, now);
			return 0;	// the caller's TNC branch feeds buf
		}
	}
#endif
	if ((mode == HOSTLINK_TNC) || !new_request || !tnc->claims(buf[0])) {
		return 0;
	}
#if HAL_HOST_PORT_UART
	if (buf[0] == KISS_FEND_BYTE) {
		if (len == 1) {
			sniff.fend_held = true;
			sniff.fend_ms = now;
			return 1;
		}
		if (!hostlink_kiss_second(buf[1])) {
			noise_bytes++;
			return 1;
		}
	}
#else
	(void)len;
	(void)now;
#endif
	mode = HOSTLINK_TNC;
	dlog("hostlink: TNC (KISS)");
	return 0;
}

// The other protocols: returns the bytes taken (all of them, except in hotspot mode before a side frame)
static size_t dispatch_main(const uint8_t *buf, size_t len, uint32_t now, bool new_request)
{
	bool held = hostlink_side_hold_active(&side_hold, now);

#if CONFIG_HOTSPOT
	if ((mode != HOSTLINK_HOTSPOT) && hotspot_allowed && !held) {
		size_t taken = mmdvm_probe(buf, len, now, new_request);

		if (taken > 0) {
			return taken;
		}
	}
	if (mode == HOSTLINK_HOTSPOT) {
		return feed_mmdvm(buf, len, now);
	}
#endif
	if ((tnc != NULL) && (mode == HOSTLINK_IDLE) && !held) {
		size_t taken = tnc_probe(buf, len, now, new_request);

		if (taken > 0) {
			return taken;
		}
	}
	if (mode == HOSTLINK_TNC) {
		tnc->feed(buf, len, now);
		return len;
	}
	if (cps_handler != NULL) {
		// A session holds the side protocol off, so only a request can open one: a letter byte at a request
		// boundary, not one in the middle of a burst of noise or of a debug link frame whose start was lost
		if ((mode == HOSTLINK_IDLE) && (held || ((cps_request_start_fn != NULL) &&
		    (!new_request || !cps_request_start_fn(buf[0]))))) {
			noise_bytes++;
			return 1;
		}
		if ((mode == HOSTLINK_IDLE) && (cps_answered_fn != NULL)) {
			cps_answered_at_entry = cps_answered_fn();
		}
		mode = HOSTLINK_CPS;
		cps_handler(buf, len, now);
	}
	return len;
}

static void dispatch(const uint8_t *buf, size_t len, uint32_t now)
{
	// A side frame's end is a request boundary too, also when the next request comes in a later chunk without the
	// gap (a debug link client sends its next request as soon as the reply is in)
	// A CPS request the engine holds part of continues after a gap: a UART delivers it in pieces, and a debug link or
	// MMDVM start byte in its rest is data (a cable on a UART host port)
	bool cps_mid = (mode == HOSTLINK_CPS) && (cps_mid_request != NULL) && cps_mid_request();
	bool new_request = side_ended || (((now - last_byte_ms) >= CPS_GAP_MS) && !cps_mid);

	last_byte_ms = now;
	while (len > 0) {
		size_t n = side_take(buf, len, now, new_request);

		if (n > 0) {
			side_ended = !side->in_frame(now);
			new_request = side_ended;	// what follows a side frame starts a new request
		} else {
			side_ended = false;
			last_main_ms = now;
			n = dispatch_main(buf, len, now, new_request);
			new_request = false;
			if (n == 0) {
				break;
			}
		}
		buf += n;
		len -= n;
	}
}

#if CONFIG_DMR_IP_GATEWAY
// UDP serial bytes from the IP gateway (network mode): the same protocols as on the serial port
static void net_serial_in(const uint8_t *buf, size_t len)
{
	dispatch(buf, len, hal_millis());
}
#endif

#if CONFIG_NET_PPP
// A request of one of the other protocols starts with b: where a PPP frame should start, it means the host moved on
bool ppp_foreign_start(uint8_t b)
{
	uint8_t lower = (uint8_t)(b | 0x20);

	return ((side != NULL) && (b == side->start)) ||
#if CONFIG_HOTSPOT
	       ((b == MMDVM_FRAME_START) && hotspot_allowed) ||
#endif
	       ((tnc != NULL) && tnc->claims(b)) || ((cps_handler != NULL) && (lower >= 'a') && (lower <= 'z'));
}

// The port is the serial protocols' again; what ran over UDP meanwhile ends with the link, as when the USB
// personality switches
static void ppp_end(void)
{
	ppp_on = false;
#if CONFIG_HOTSPOT
	if (mode == HOSTLINK_HOTSPOT) {
		leave_hotspot(HOSTLINK_LEAVE_GONE);
	}
#endif
	mode = HOSTLINK_IDLE;
	dlog("hostlink: PPP ended");
}

static void ppp_begin(bool as_active, uint32_t now)
{
#if CONFIG_HOTSPOT
	if (mode == HOSTLINK_HOTSPOT) {
		leave_hotspot(HOSTLINK_LEAVE_USER);
	}
#endif
	mode = HOSTLINK_IDLE;
	ppp_on = true;
	hostlink_ppp_begin(as_active, now);
	dlog("hostlink: PPP (%s)", as_active ? "active" : "passive");
}

// The port's bytes go to PPP while it runs; in idle mode a request starting with the PPP flag (pppd's first LCP frame)
// starts it. Returns the bytes PPP took: the rest (none, or what follows the end of the link) is the other protocols'.
// Only the port's bytes come here, never UDP serial ones
static size_t port_ppp(const uint8_t *buf, size_t len, uint32_t now)
{
	if (!ppp_on) {
		bool boundary = side_ended || ((now - last_byte_ms) >= CPS_GAP_MS);

		if ((buf[0] != PPP_FLAG) || (mode != HOSTLINK_IDLE) || !boundary || hostlink_network_mode() ||
		    hostlink_side_hold_active(&side_hold, now) ||
		    ((side != NULL) && side->in_frame(now))) {
			return 0;
		}
		ppp_begin(false, now);
	}
	size_t n = ppp_input(buf, len, now);

	if (!ppp_running()) {
		ppp_end();
	}
	return n;
}
#endif

// A personality switch asked for (the debug link's reply is out by now): hotspot mode ends first
static void usb_switch_now(void)
{
	int8_t s = usb_switch;

	if (s < 0) {
		return;
	}
	usb_switch = -1;
#if CONFIG_HOTSPOT
	if (mode == HOSTLINK_HOTSPOT) {
		leave_hotspot(HOSTLINK_LEAVE_USER);
	}
#endif
	mode = HOSTLINK_IDLE;
	dlog("hostlink: USB %s", s ? "network" : "serial");
	hal_delay_ms(20);	// the reply's last USB packet
	board.netif->select(s != 0);
}

#if CONFIG_NET_PPP
// PPP asked for by the debug link (its reply is out by now)
static void ppp_switch_now(uint32_t now)
{
	int8_t s = ppp_switch;

	if (s < 0) {
		return;
	}
	ppp_switch = -1;
	if ((s == 0) && ppp_on) {
		ppp_close(now);		// the serial protocols get the port back once the link has ended
	} else if ((s == 1) && !hostlink_network_mode()) {
		ppp_begin(true, now);
	}
}
#endif

void hostlink_settings_changed(void)
{
#if CONFIG_DMR_IP_GATEWAY
	// Two fields, not a settings_t: this runs under the UI task's setting writes, a 236 byte copy under them is too much
	const uint8_t net_flags = SETTINGS_FIELD(net_flags);
	const uint32_t link_ip = SETTINGS_FIELD(net_link_ip);

	hostlink_net_set_control((net_flags & SETTINGS_NET_PASSTHROUGH) != 0,
				 (net_flags & SETTINGS_NET_FIXED_LINK) ?
					 (link_ip != 0 ? link_ip : IPGW_FIXED_LINK_DEFAULT) : 0);
#endif
}

#if CONFIG_BT_TUNNEL
// The Bluetooth module's bytes to the host port, TUNNEL_CHUNKS at most: a module that sends without a pause fills its ring
// as fast as the port empties it, and the task's pass and the host's bytes must still get their turn. Its own frame, so
// the task's doesn't grow
static void __attribute__((noinline)) tunnel_out(void)
{
	uint8_t buf[READ_CHUNK];

	for (int i = 0; i < TUNNEL_CHUNKS; i++) {
		size_t n = bt_tunnel_out(buf, sizeof(buf), hal_millis());

		if (n == 0) {
			break;
		}
		hostlink_port_write(buf, n);
	}
}
#endif

// The serial protocols' bytes from one port (PPP first, while it runs or a request starts it)
static void port_in(const uint8_t *buf, size_t n, uint32_t now)
{
	sniff.last_rx_ms = now;
	sniff.rx_seen = true;
#if CONFIG_BT_TUNNEL
	if (bt_tunnel_active()) {
		size_t t = bt_tunnel_in(buf, n, now);

		tunnel_out();		// a host that keeps sending keeps the task in its read loop
		buf += t;
		n -= t;
		side_ended = true;	// what follows the tunnel starts a new request
		if (n == 0) {
			return;
		}
	}
#endif
#if CONFIG_NET_PPP
	size_t p = port_ppp(buf, n, now);

	if (p < n) {
		dispatch(buf + p, n - p, now);
	}
#else
	dispatch(buf, n, now);
#endif
}

#if CONFIG_BT_HOSTLINK
// A protocol holds the active port: a hotspot, CPS, TNC or PPP session, or a side frame under way
static bool port_held(uint32_t now)
{
	bool held = (mode != HOSTLINK_IDLE) || ((side != NULL) && side->in_frame(now));
#if CONFIG_NET_PPP
	held = held || ppp_on;
#endif
#if CONFIG_BT_TUNNEL
	held = held || bt_tunnel_active();
#endif
	return held;
}

// Bytes from port p: the active port's go in; the other port takes over only between requests with nothing holding the
// active one, else they are dropped
static void port_take(const hal_stream_t *p, const uint8_t *buf, size_t n, uint32_t now)
{
	if (p != cur_port()) {
		if (port_held(now)) {
			port_drops += n;
			return;
		}
		active = p;
		side_ended = true;	// a new request
		dlog("hostlink: %s port", p == board.host_port ? "host" : "Bluetooth");
	}
	port_in(buf, n, now);
}

// The Bluetooth port's bytes, every pass (its driver moves them in the key scan's task: never a wait here)
static void bt_poll(uint8_t *buf, size_t cap, uint32_t now)
{
	const hal_stream_t *p = board.bt != NULL ? board.bt->stream : NULL;

	if (p == NULL) {
		return;
	}
	if (!bt_up) {
		bt_up = p->start();
		if (!bt_up) {
			return;
		}
	}
	if (active == p && !p->connected()) {
		// The Bluetooth link ended: what held its port ends with it, so the host port isn't locked out until a
		// protocol's own time-out, and output nobody asked for (the TNC's) goes to the host port again. In network
		// mode the session is UDP serial's, not the port's
		if (!hostlink_network_mode()) {
#if CONFIG_NET_PPP
			if (ppp_on) {
				ppp_down();
				ppp_end();
			}
#endif
#if CONFIG_HOTSPOT
			if (mode == HOSTLINK_HOTSPOT) {
				leave_hotspot(HOSTLINK_LEAVE_GONE);
			}
#endif
			mode = HOSTLINK_IDLE;
		}
		// A side frame half in from the Bluetooth port times out first, so the cable's next bytes don't join it (a
		// KISS frame starts over at its next FEND)
		if ((side == NULL) || !side->in_frame(now)) {
			active = NULL;
			dlog("hostlink: host port");
		}
	}
	size_t n;

	while ((n = p->read(buf, cap)) > 0) {
		port_take(p, buf, n, now);
		now = hal_millis();
	}
}

uint32_t hostlink_port_drops(void)
{
	return port_drops;
}
#endif

// The host can keep this task busy for as long as it likes (a codeplug read), and the idle task feeds the watchdog: with
// the CPU nearly full (P25 trunking on a soft modem), the hang check restarted the radio in the middle of one
static void rest_if_idle_starved(void)
{
	uint32_t ms = watchdog_rest_ms(hal_millis());

	if (ms != 0) {
		vTaskDelay(pdMS_TO_TICKS(ms));
	}
}

static void hostlink_task(void *arg)
{
	(void)arg;
	const hal_stream_t *port = board.host_port;
	uint8_t buf[READ_CHUNK];

#if CONFIG_HOTSPOT
	make_description();
	hotspot_init(board.dmr, mmdvm_send);
	mmdvm_init(&mmdvm_io);
#if CONFIG_SFR
	hotspot_sfr_init();
#endif
#if CONFIG_HOTSPOT_SPLIT
	hotspot_split_init();		// after the SFR's: the priority extension (docs/spec/split-duplex.md)
#endif
	mmdvm_framer_reset(&framer);
#endif
#if CONFIG_DMR_IP_GATEWAY
	hostlink_net_init(net_serial_in);
	hostlink_settings_changed();
#endif
#if CONFIG_USB_NETWORK
	if ((SETTINGS_FIELD(usb_mode) == 1) && (board.netif != NULL) && (board.netif->select != NULL)) {
		// Before the stack starts: enumerates as the adapter straight away. The select arms the fallback to serial
		// for a host that never configures it (usb_ncm.c), counted from the host's first bus reset
		dlog("hostlink: USB network at power-on");
		board.netif->select(true);
	}
#endif
#if CONFIG_SNMP
	snmp_agent_init();	// binds UDP 161 in the gateway (docs/spec/snmp.md)
#endif
#if CONFIG_DEBUGLINK_DMRIP
	debuglink_dmrip_init();	// the key, the detour, UDP 3335 from the air in the gateway (debuglink.md 7)
#endif
	if ((port == NULL) || !port->start()) {
		vTaskDelete(NULL);
		return;
	}

	for (;;) {
		rest_if_idle_starved();
		bool more = port->wait_rx(poll_ms(mode));
		uint32_t now = hal_millis();
		bool exit_now = exit_requested;

		watchdog_task_pass(now);	// the stall check (watchdog.h): a pass that never comes back keeps a record

		exit_requested = false;
		(void)exit_now;

		while (more) {
			size_t n = port->read(buf, sizeof(buf));

			if (n == 0) {
				break;
			}
#if CONFIG_BT_HOSTLINK
			port_take(port, buf, n, now);
#else
			port_in(buf, n, now);
#endif
			rest_if_idle_starved();
			now = hal_millis();
		}
#if CONFIG_BT_HOSTLINK
		bt_poll(buf, sizeof(buf), now);
		now = hal_millis();
#endif
#if CONFIG_DMR_IP_GATEWAY
		hostlink_net_control_poll();
		if (hostlink_network_mode()) {
			hostlink_net_poll(now);		// frames from the host (UDP serial among them), packets from the air
			now = hal_millis();
#if CONFIG_NET_LOCAL
			net_was_on = true;
		} else if (net_was_on) {
			net_was_on = false;
			net_poll(now, false);		// back to serial: the services see the link go down (USRP's audio stops)
#endif
		}
#endif
#if CONFIG_FOTA
		debuglink_fota_service(now);	// a new app on trial confirms once it ran long enough
#endif
#if CONFIG_SNMP
		if (!radio_host_tx())	// held while a host transmits (radio/host_tx.h)
			snmp_agent_poll(now);		// requests over RF, notifications (in either USB personality)
#endif
#if CONFIG_DEBUGLINK_DMRIP
		if (!radio_host_tx())
			debuglink_dmrip_poll(now);	// the debug link over the air, and a detour's items and deadline
#endif
#if CONFIG_CPS_FAST
		cps_fast_tick(now);		// the fast codeplug protocol: session time-out, a commit's next sector
#endif
		usb_switch_now();
#if CONFIG_NET_PPP
		ppp_switch_now(now);
		if (ppp_on && !ppp_running()) {
			ppp_end();	// ended in its timers (board.netif->tick in hostlink_net_poll)
		}
#endif

		switch (mode) {
		case HOSTLINK_HOTSPOT:
#if CONFIG_HOTSPOT
			if (hostlink_trial_failed(!mmdvm_in_trial(), false, false, now - entered_ms)) {
				trial_failed();
				break;
			}
			mmdvm_poll(now);
			// Never gated on DTR being set, only on it dropping (hostlink.h). The port can't report USB unmount or
			// suspend apart from DTR yet (hal_stream_t has no such call), so with DTR never set an unplugged host
			// is noticed by the idle timeout
			uint32_t last = (mmdvm_last_frame_ms() != 0) ? mmdvm_last_frame_ms() : entered_ms;

			hostlink_leave_t why = hostlink_session_check(&session, cur_port()->connected(), true, exit_now,
								      now - last);

			if ((why != HOSTLINK_STAY) && mmdvm_in_trial()) {
				trial_failed();		// DTR dropped or hotspot turned off before a host showed: no trace either
			} else if (why != HOSTLINK_STAY) {
				leave_hotspot(why);
			}
#else
			mode = HOSTLINK_IDLE;
#endif
			break;
		case HOSTLINK_CPS:
			if (cps_handler != NULL) {
				cps_handler(NULL, 0, now);	// tick: gap-terminated requests, the session time-out
			}
			if ((now - last_main_ms) > HOSTLINK_CPS_IDLE_MS) {	// debug link traffic doesn't hold it
				mode = HOSTLINK_IDLE;
			}
			break;
		case HOSTLINK_TNC:
			if ((now - last_main_ms) > HOSTLINK_TNC_IDLE_MS) {
				mode = HOSTLINK_IDLE;
			}
			break;
		case HOSTLINK_IDLE:
			break;
		}
#if CONFIG_NET_TCP
		bool tnc_out = !net_tnc_taken();	// else KISS over TCP or APRS-IS takes it (core/net)
#else
		bool tnc_out = true;
#endif
#if CONFIG_BT_TUNNEL
		if (bt_tunnel_active()) {
			tunnel_out();
			tnc_out = false;	// the port's bytes are the module's
		}
#endif
		if ((tnc != NULL) && tnc_out && ((mode == HOSTLINK_IDLE) || (mode == HOSTLINK_TNC))) {
			size_t n;

			// received packets, iGate lines; to the end of every frame begun, which aprs_host_frame_take waits for
			while ((n = tnc->output(buf, sizeof(buf))) > 0) {
				hostlink_write(buf, n);
			}
		}
	}
}

void hostlink_start(void)
{
#if CONFIG_DEBUGLINK
	debuglink_start();	// registers itself as the side protocol; hands STUB frames to the stub entry
#elif CONFIG_STUB_ENTRY
	stub_entry_start();	// the stub entry's own listener on the same framing (docs/spec/stub-entry.md)
#endif
#if CONFIG_APRS
	aprs_host_start();	// registers the KISS TNC
#endif
	RTOS_TASK(hostlink_task, "host", HOSTLINK_TASK_STACK, NULL, HOSTLINK_TASK_PRIORITY, NULL);
}

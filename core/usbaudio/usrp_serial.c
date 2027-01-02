// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// USRP on the serial host port in SLIP frames (usrp_serial.h)
#include "config.h"
#if CONFIG_USRP_SERIAL	// the whole file
#include <string.h>
#include "usbaudio/usrp_serial.h"
#include "usbaudio/usrp_net.h"
#include "usbaudio/usrp.h"
#include "usbaudio/slip.h"
#include "hostlink/hostlink.h"
#include "hal_time.h"

#if !USRP_ADPCM
#error "CONFIG_USRP_SERIAL carries ADPCM datagrams (USRP_ADPCM_LEN): it needs the UART host port (HAL_HOST_PORT_UART)"
#endif

static const hostlink_tnc_t *kiss;	// the TNC the bytes are passed on to, NULL when none is built
static usrp_serial_stats_t st;
static uint32_t last_rx_ms;	// the host's last valid datagram
static uint32_t last_byte_ms;
static bool dropping;		// a frame stopped half way: its rest is dropped until an END (cut_ms + USRP_SERIAL_CUT_MS)
static bool release;		// serving ended: the port goes back to idle once the line lets it
static uint32_t cut_ms;
static slip_dec_t dec;
static uint8_t in_buf[USRP_ADPCM_LEN];	// the largest datagram that fits the port's rate (usrp-adpcm.md)

// The frame's first n bytes (in in_buf) are a USRP datagram's start: the magic
static bool is_usrp(size_t n)
{
	return n >= 4u && memcmp(in_buf, "USRP", 4) == 0;
}

// The user turned the TNC on: it claims its start bytes (0xC0 and '$', or only '$' without KISS over AFSK)
static bool kiss_on(void)
{
	return kiss != NULL && (kiss->claims(SLIP_END) || kiss->claims('$'));
}

// A frame stopped half way (no byte for USRP_SERIAL_GAP_MS): dropped, counted when it was a USRP datagram. Its rest
// may still come; it is dropped as well, so a 0xE0 or a letter in it never reaches the hotspot probe or CPS
static void cut_frame(void)
{
	if (is_usrp(dec.len)) {
		st.cut++;
	}
	slip_dec_reset(&dec);
	dropping = true;
	cut_ms = last_byte_ms;
}

static bool still_dropping(uint32_t now_ms)
{
	if (dropping && usrp_since(now_ms, cut_ms) >= USRP_SERIAL_CUT_MS) {
		dropping = false;
	}
	return dropping;
}

// Our decoder holds part of a frame, or drops the rest of one that stopped half way. A frame whose bytes stopped a gap
// ago is cut by the next feed or poll, whichever comes first; until then it holds the port as the cut would, so a
// rest that arrives first still comes here and is dropped (never the hotspot probe's or CPS's)
static bool ours_in_frame(void)
{
	uint32_t now_ms = hal_millis();
	return (dec.open && dec.len != 0 && usrp_since(now_ms, last_byte_ms) < USRP_SERIAL_CUT_MS) ||
	       still_dropping(now_ms);
}

static bool tnc_claims(uint8_t b)
{
	return b == SLIP_END || (kiss != NULL && kiss->claims(b));
}

static bool tnc_in_frame(void)
{
	return ours_in_frame() || (kiss_on() && kiss->in_frame());
}

static void tnc_feed(const uint8_t *buf, size_t len, uint32_t now_ms)
{
	if (kiss_on()) {
		kiss->feed(buf, len, now_ms);	// as before: a USRP frame is port 5's to KISS, and dropped
	}
	if (hostlink_network_mode()) {
		return;		// UDP serial bytes (the port is PPP's or the network's): KISS's only, never a USRP host's
	}
	if (dec.open && dec.len != 0 && usrp_since(now_ms, last_byte_ms) >= USRP_SERIAL_GAP_MS) {
		cut_frame();
	}
	(void)still_dropping(now_ms);
	for (size_t i = 0; i < len; i++) {
		last_byte_ms = now_ms;
		if (buf[i] == SLIP_END) {
			dropping = false;	// the line is back in step: this END closes the cut frame's rest or opens one
		}
		size_t had = dec.len;
		uint32_t dropped = dec.dropped;
		size_t n = slip_dec_byte(&dec, buf[i]);
		if (dec.dropped != dropped) {
			if (is_usrp(had)) {
				st.bad++;	// too long for the port's datagram (PCM), or a bad escape
			} else {
				st.other++;	// a KISS frame longer than a datagram
			}
			continue;
		}
		if (n == 0) {
			continue;
		}
		if (!is_usrp(n)) {
			st.other++;
			continue;
		}
		st.frames++;
		if (usrp_net_frame_in(in_buf, n, now_ms)) {
			last_rx_ms = now_ms;
			if (!st.host) {
				st.host = true;	// the first valid datagram: the port serves a USRP host
				st.starts++;
				release = false;
			}
		}
	}
}

static size_t tnc_output(uint8_t *buf, size_t max)
{
	if (st.host || kiss == NULL) {
		return 0;		// the TNC's packets wait while a USRP host has the port
	}
	return kiss->output(buf, max);
}

static const hostlink_tnc_t tnc = {
	.claims = tnc_claims,
	.feed = tnc_feed,
	.in_frame = tnc_in_frame,
	.output = tnc_output,
};

const hostlink_tnc_t *usrp_serial_tnc(void)
{
	return &tnc;
}

void usrp_serial_start(void)
{
	slip_dec_init(&dec, in_buf, sizeof in_buf);
	kiss = hostlink_tnc();
	hostlink_set_tnc(&tnc);
}

void usrp_serial_stats(usrp_serial_stats_t *out)
{
	*out = st;
}

bool usrp_serial_holds(void)
{
	return st.host;
}

bool usrp_serial_in_frame(void)
{
	return ours_in_frame();
}

bool usrp_serial_send(const uint8_t *datagram, size_t n)
{
	if (slip_send(datagram, n, hostlink_write) == slip_len(datagram, n)) {
		return true;
	}
	st.short_writes++;
	return false;
}

bool usrp_serial_poll(uint32_t now_ms, bool up)
{
	if (st.host) {
		if (up && usrp_since(now_ms, last_rx_ms) >= USRP_SERIAL_IDLE_MS) {
			st.idle_ends++;
			up = false;
		}
		if (!up) {
			st.host = false;
			release = true;	// kept until the port can go: a quiet line, no rest to drop, KISS not in a frame
			usrp_net_serial_poll(now_ms, false);	// unkeys, stops the receive audio
		} else {
			usrp_net_serial_poll(now_ms, true);
			return false;
		}
	}
	// The port goes back to the host link's idle mode once the line has been quiet for a gap: when serving a host
	// ends, and with KISS off whenever no host is served (a 0xC0 took the port: CPS and PPP get it back). With KISS on
	// and no host, the TNC mode lasts as before (HOSTLINK_TNC_IDLE_MS)
	if (usrp_since(now_ms, last_byte_ms) < USRP_SERIAL_GAP_MS) {
		return false;
	}
	if (dec.open && dec.len != 0) {
		cut_frame();		// it stopped half way, and no byte has come since
	}
	if (still_dropping(now_ms)) {
		return false;		// the rest of a cut frame may still come: it mustn't reach CPS or PPP
	}
	if (!kiss_on()) {
		release = false;
		return true;
	}
	if (release && !kiss->in_frame()) {
		release = false;
		return true;
	}
	return false;
}

#if CONFIG_DEBUGLINK
void usrp_serial_view(dl_text_t *t)
{
	dl_text(t, "usrp.serial=%u\nusrp.serial_starts=%u\nusrp.serial_idle_ends=%u\nusrp.serial_frames=%u\n",
		st.host, (unsigned)st.starts, (unsigned)st.idle_ends, (unsigned)st.frames);
	dl_text(t, "usrp.serial_other=%u\nusrp.serial_bad=%u\nusrp.serial_cut=%u\nusrp.serial_short_writes=%u\n",
		(unsigned)st.other, (unsigned)st.bad, (unsigned)st.cut, (unsigned)st.short_writes);
}
#endif

void usrp_serial_reset(void)
{
	memset(&st, 0, sizeof st);
	last_rx_ms = 0;
	last_byte_ms = 0;
	dropping = false;
	release = false;
	cut_ms = 0;
	kiss = NULL;
	slip_dec_init(&dec, in_buf, sizeof in_buf);
}

#endif	// CONFIG_USRP_SERIAL

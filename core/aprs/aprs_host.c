// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS on the host port (aprs_host.h)
#include <string.h>
#include "config.h"
#include "aprs/aprs_host.h"
#include "aprs/aprs.h"
#include "position/nmea.h"
#include "position/position.h"
#include "packet/packet.h"	// the host output: nothing without the AX.25 half
#if CONFIG_APRS_AFSK
#include "packet/kiss.h"
#include "packet/packet_tnc.h"
#endif
#if CONFIG_HOSTLINK
#include "hostlink/hostlink.h"
#endif

// Without the AX.25 half (CONFIG_APRS_AFSK) there is no TNC: the port takes only NMEA lines, the position for
// reports over DMR
#if CONFIG_APRS_AFSK
static kiss_dec_t kiss;
static aprs_kiss_src_t kiss_owner;
static uint32_t kiss_ms;		// the owner's last byte
static uint32_t kiss_contended;
// The serial stream's own framing, apart from the shared decoder (another source may hold that): a FEND seen, and
// bytes since. Between frames the port may go to NMEA or the debug link
static bool ser_open, ser_data;
#endif
static char nmea[NMEA_LINE_MAX + 1];
static uint8_t nmea_len;
static bool nmea_on;		// collecting a '$' line

bool aprs_host_claims(uint8_t b)
{
#if CONFIG_APRS_AFSK
	return aprs_host_enabled() && (b == KISS_FEND || b == '$');
#else
	return aprs_host_enabled() && b == '$';
#endif
}

#if CONFIG_APRS_AFSK
// The serial port in the middle of a KISS frame, whichever source holds the decoder
static bool serial_mid_frame(void)
{
	return ser_open && ser_data;
}

static void serial_track(uint8_t b)
{
	if (b == KISS_FEND) {
		ser_open = true;	// a FEND both ends a frame and may start the next
		ser_data = false;
	} else if (ser_open) {
		ser_data = true;	// an escape's first byte too: part of a frame
	}
}
#endif

bool aprs_host_in_frame(void)
{
#if CONFIG_APRS_AFSK
	return nmea_on || serial_mid_frame();
#else
	return nmea_on;
#endif
}

#if CONFIG_APRS_AFSK
void aprs_host_kiss_frame(const uint8_t *f, size_t n, uint32_t now_ms)
{
	uint8_t type = f[0];
	if (type == KISS_CMD_RETURN || (type >> 4) != 0) {
		return;		// leave KISS mode (nothing to leave), or another port
	}
	switch (type & 0x0Fu) {
	case KISS_CMD_DATA:
		// Packet mode's frames are the TNC's (packet.md 5), APRS mode's APRS's (aprs.md 9)
#if CONFIG_PACKET_TNC
		if (packet_tnc_on()) {
			packet_tnc_frame(f + 1, n - 1u, now_ms);
			break;
		}
#endif
		aprs_host_frame(f + 1, n - 1u, now_ms);
		break;
	case KISS_CMD_SETHW:
		if (n >= 2 && f[1] == KISS_TAG_IS_LINE) {
			aprs_host_is_line((const char *)f + 2, n - 2u, now_ms);
		} else if (n >= 2 && f[1] == KISS_TAG_NMEA) {
			position_nmea((const char *)f + 2, n - 2u, false, now_ms);
		}
		break;
	case KISS_CMD_TXDELAY:
	case KISS_CMD_PERSIST:
	case KISS_CMD_SLOTTIME:
	case KISS_CMD_TXTAIL:
		// The TNC uses them (packet.md 5); APRS mode ignores them: its own settings and CSMA apply (aprs.md 9)
#if CONFIG_PACKET_TNC
		if (n >= 2) {
			packet_tnc_param((uint8_t)(type & 0x0Fu), f[1]);
		}
#endif
		break;
	default:
		break;		// FULLDUPLEX: the radio is half duplex
	}
}

static bool kiss_byte(aprs_kiss_src_t src, uint8_t b, uint32_t now_ms)
{
	if (src == APRS_KISS_SERIAL) {
		serial_track(b);
	}
	if (src != kiss_owner) {
		if (!kiss_dec_idle(&kiss) && now_ms - kiss_ms < APRS_KISS_STALE_MS) {
			kiss_contended++;
			return false;
		}
		kiss_dec_init(&kiss);	// the other's half frame goes; this source starts at its next FEND
		kiss_owner = src;
	}
	kiss_ms = now_ms;
	size_t n = kiss_dec_byte(&kiss, b);
	if (n == 0) {
		return false;
	}
	aprs_host_kiss_frame(kiss.buf, n, now_ms);
	return true;
}

size_t aprs_host_kiss_bytes(aprs_kiss_src_t src, const uint8_t *buf, size_t len, uint32_t now_ms)
{
	size_t frames = 0;
	for (size_t i = 0; i < len; i++) {
		frames += kiss_byte(src, buf[i], now_ms) ? 1u : 0u;
	}
	return frames;
}

void aprs_host_kiss_end(aprs_kiss_src_t src)
{
	if (src == kiss_owner) {
		kiss_dec_init(&kiss);
	}
}

uint32_t aprs_host_kiss_contended(void)
{
	return kiss_contended;
}
#endif

void aprs_host_feed(const uint8_t *buf, size_t len, uint32_t now_ms)
{
	for (size_t i = 0; i < len; i++) {
		uint8_t b = buf[i];
#if CONFIG_APRS_AFSK
		bool idle = !serial_mid_frame();
#else
		bool idle = true;
#endif
		if (!nmea_on && b == '$' && idle) {
			nmea_on = true;
			nmea_len = 0;
		}
		if (nmea_on) {
			if (b == '\n' || b == '\r') {
				position_nmea(nmea, nmea_len, false, now_ms);
				nmea_on = false;
			} else if (nmea_len < NMEA_LINE_MAX) {
				nmea[nmea_len++] = (char)b;
			} else {
				nmea_on = false;	// too long: not NMEA
			}
			continue;
		}
#if CONFIG_APRS_AFSK
		(void)kiss_byte(APRS_KISS_SERIAL, b, now_ms);
#endif
	}
}

#if CONFIG_HOSTLINK
static const hostlink_tnc_t tnc = {
	.claims = aprs_host_claims,
	.feed = aprs_host_feed,
	.in_frame = aprs_host_in_frame,
	.output = packet_host_output,
};

void aprs_host_start(void)
{
#if CONFIG_APRS_AFSK
	kiss_dec_init(&kiss);
	ser_open = ser_data = false;
#endif
	hostlink_set_tnc(&tnc);
}
#else
void aprs_host_start(void)
{
#if CONFIG_APRS_AFSK
	kiss_dec_init(&kiss);
	ser_open = ser_data = false;
#endif
}
#endif

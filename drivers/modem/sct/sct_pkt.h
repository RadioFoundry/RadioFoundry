// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SCT DMR / dPMR baseband packet protocol (docs/spec/modem-sct.md): framing, field lengths, the packet builder and
// the parser for what the chip sends. Pure code: no bus, no timing, so the host tests run it as is.
//
// A packet is `84 A9 61 LEN_hi LEN_lo TYPE fields... [2F parity] [00]`. LEN counts the bytes after TYPE (with the
// parity marker and byte when parity is on). A field is its ID byte and data; most IDs have a fixed data length,
// a few carry their own length byte. An odd-length packet gets one 00 that LEN doesn't count.
#ifndef SCT_PKT_H
#define SCT_PKT_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_traits.h"

#define SCT_SYNC0		0x84
#define SCT_SYNC1		0xA9
#define SCT_SYNC2		0x61
#define SCT_HDR_BYTES		6		// sync (3), LEN (2), TYPE
#define SCT_PKT_MAX		256		// a 180-byte DIGC_DATA_FRAME and a few fields fit
// The longest packet the chip sends: a PCM block report (`00 00 A0` and 320 bytes, sct_dmr.h pcm_start), its pad
#define SCT_PCM_BLOCK_BYTES	(SCT_HDR_BYTES + 3 + 320)	// without its pad; no other report is as long
#define SCT_RX_MAX		(SCT_PCM_BLOCK_BYTES + 1)
#define SCT_PARITY_MARK		0x2F

// TYPE byte
#define SCT_TYPE_AMBE_BYPASS	0x80
#define SCT_TYPE_CODEC		0x40		// the body goes to the codec chip on the SCT's I2C (page, register, value)
#define SCT_TYPE_READ		0x20		// a query, and every report from the chip
#define SCT_TYPE_FAR		0x10
#define SCT_TYPE_CONTROL	0x00
#define SCT_TYPE_DPMR		0x03
#define SCT_TYPE_PROGRAM	0x04
#define SCT_TYPE_DMR		0x05

// Field IDs this driver uses
enum {
	SCT_F_CHAN_D		= 0x01,	// encoded voice: LEN, data
	SCT_F_VOCODER_SEL	= 0x10,
	SCT_F_PARITY_ENABLE	= 0x16,
	SCT_F_ACK		= 0x17,	// a status code, SCT_ACK_*
	SCT_F_WORK_MODE		= 0x18,
	SCT_F_CARRIER_READY	= 0x19,	// bits 1-0: carrier lost, ready, ready with the phase reversed
	SCT_F_PROCESS_MODE	= 0x1A,
	SCT_F_NEW_EVENT		= 0x1B,
	SCT_F_DEMOD_GAIN	= 0x1C,	// u16 MSB first, Q16.11 (2048 = 0 dB); 0 auto calibration
	SCT_F_REPORT_FIELD	= 0x1D,
	SCT_F_BER_REPORT	= 0x1E,
	SCT_F_CALL_STOP		= 0x21,
	SCT_F_SUBAUDIO		= 0x26,
	SCT_F_MOD_GAIN		= 0x2C,	// the modulator's gain: u16 MSB first, Q16.11 (2048 = 0 dB)
	SCT_F_CODEC_SELECT	= 0x2D,
	SCT_F_Q_PRO_STR		= 0x30,	// queries 0x30-0x33: the answer is LEN, text
	SCT_F_Q_HW_VER		= 0x31,
	SCT_F_Q_SW_VER		= 0x32,
	SCT_F_Q_CID_SN		= 0x33,
	SCT_F_VOCODER_IO_SET	= 0x3E,
	SCT_F_MODOUT_CONFIG	= 0x41,	// two-point modulation: the delay between the two outputs, 4 reserved bytes
	SCT_F_DATA_FRAME	= 0x43,	// DIGC_DATA_FRAME: PROP, LEN, data
	SCT_F_DIGI_MIC_GAIN	= 0x68,	// digital mode microphone gain: u16 MSB first, Q16.11 (2048 = 0 dB)
	SCT_F_DIGI_SPK_GAIN	= 0x69,	// digital mode speaker gain, the same
	SCT_F_SQ_LEVEL		= 0x6C,	// the chip's squelch: gains, OOBE interval and thresholds
	SCT_F_DMR_SLC		= 0x6E,
	SCT_F_DMR_CALL_SLOT	= 0x6F,
	SCT_F_DMR_FLC		= 0x76,
	SCT_F_DMR_CC		= 0x77,
	SCT_F_DMR_CALL_START	= 0x78,
	SCT_F_DMR_CALL_OPTION	= 0x79,
	SCT_F_DMR_OFFSET	= 0x7A,	// the RF_TIMING output's offset and length against the slot timing
	SCT_F_DMR_SLOT_TYPE	= 0x7B,
	SCT_F_DMR_EMB		= 0x7C,
	SCT_F_DMR_CALLED_ID	= 0x7D,
	SCT_F_DMR_OWN_ID	= 0x7E,
	SCT_F_DMR_SLOT_FOUND	= 0x7F,
};

// ACK_MESSAGE codes
enum {
	SCT_ACK_OK		= 0x00,
	SCT_ACK_RESET_READY	= 0x01,	// the application runs (after the boot block)
	SCT_ACK_TOO_LONG	= 0x02,
	SCT_ACK_PARITY		= 0x03,
	SCT_ACK_UNKNOWN		= 0x04,
	SCT_ACK_LENGTH		= 0x05,
	SCT_ACK_FIELD_ERROR	= 0x06,	// the Packet Interface: "error in processing field"
	SCT_ACK_FAR_DONE	= 0x0A,	// a message to the far end has gone
	SCT_ACK_NOT_ACTIVATED	= 0x0C,
	SCT_ACK_UNSUPPORTED	= 0x0D,
	SCT_ACK_NOT_LOADED	= 0x0E,
	SCT_ACK_SLIPPED		= 0x0F,	// "odd byte error": the chip's word framing is a byte out (sct_link.c)
};

// NEW_EVENT codes (DMR)
enum {
	SCT_EV_DATA_SYNC_FEC	= 1,	// data sync, FEC error in the block
	SCT_EV_DATA_SYNC	= 4,
	SCT_EV_VOICE_SYNC	= 5,
	SCT_EV_SYNC_LOST	= 8,
	SCT_EV_CARRIER		= 12,
	SCT_EV_CARRIER_LOST	= 13,
	SCT_EV_UNSUPPORTED_CALL	= 14,
	SCT_EV_WRONG_VOCODER	= 15,
	SCT_EV_SYNC_LOST_TS2	= 17,	// a port with slot_sync: slot 2's sync lost (8 is then slot 1's)
};

// A field of the DMR packet type (TYPE 5, the Packet Interface's table); the others used here are control (TYPE 0)
static inline bool sct_field_is_dmr(uint8_t id)
{
	return id == 0x36 || id == SCT_F_DMR_SLC || id == SCT_F_DMR_CALL_SLOT ||
	       (id >= SCT_F_DMR_FLC && id <= SCT_F_DMR_SLOT_FOUND);
}

// DMR_SLOT_FOUND. The Packet Interface's table has bit 6 as verified and bit 5 as inverted; its example (`7F A9`,
// "verify completed, with no need to invert") and every report seen on the air have them the other way round: bit 5
// comes alone (verified) or with bit 6 (verified, earlier reports inverted), and bit 6 never alone
#define SCT_SLOT_BS		0x80
#define SCT_SLOT_INVERTED	0x40
#define SCT_SLOT_VERIFIED	0x20
#define SCT_SLOT_LCSS		0x03	// the CACH's LCSS; one Short LC steps it through 1, 3, 3, 2
// Under base station sync: the CACH's AT bit (set: the inbound slot it names is busy) and TC (set: the next outbound
// burst is TS2)
#define SCT_SLOT_AT		0x08
#define SCT_SLOT_TC		0x04

// DIGC_DATA_FRAME PROP byte in DMR: bit 4 a voice burst (data = the 9-byte LC for the embedded signaling), bits 3-0
// the data type (TS 102 361-1 slot type, the same numbers as dmr_burst_kind_t's data kinds)
#define SCT_PROP_VOICE		0x10
// The PROP of the LC that starts a call's voice and renews its embedded signaling: a voice burst with data type 1
// (voice LC). The chip refuses a voice frame without it (ACK 0x01) and sends no traffic at all (Packet Interface 2.5.2.5)
#define SCT_PROP_VOICE_LC	0x11
// Voice burst F's embedded field: a voice burst with data type 15 (embedded signaling), the data its 11 information
// bits, big endian. The chip encodes it into every superframe until the next one
#define SCT_PROP_BURST_F	0x1F
#define SCT_PROP_TYPE		0x0F
// Received: the frame failed its FEC or CRC check (reported only with DMR_CALL_OPTION byte 3 bit 5)
#define SCT_PROP_BAD		0x40
// Received, under base station sync: the burst's slot, set for TS 2 (reserved in the Packet Interface document; seen
// on a repeater's outbound, where the chip reports both slots' frames in turn and DMR_SLOT_FOUND only now and then)
#define SCT_PROP_TS2		0x80
#define SCT_FRAME_MAX		180

// Field data length after the ID in a packet to the chip: >= 0 fixed, SCT_LEN_BYTE a length byte then that many
// bytes, SCT_LEN_FRAME a DIGC_DATA_FRAME (PROP, LEN, data), SCT_LEN_UNKNOWN an ID this table doesn't know
#define SCT_LEN_BYTE		(-1)
#define SCT_LEN_FRAME		(-2)
#define SCT_LEN_UNKNOWN		(-3)
int sct_field_len(uint8_t id);
// The same for a report from the chip, where a few fields differ (query answers carry a length byte)
int sct_report_len(uint8_t id);

typedef struct {
	uint8_t buf[SCT_PKT_MAX];
	uint16_t len;		// bytes written so far; after sct_pkt_end, the bytes to send (with any pad)
	bool bad;		// a field didn't fit or had the wrong length: sct_pkt_end returns 0
} sct_pkt_t;

void sct_pkt_begin(sct_pkt_t *p, uint8_t type);
// A field with a fixed data length (len must match sct_field_len) or a length byte (len is written before the data)
void sct_pkt_add(sct_pkt_t *p, uint8_t id, const uint8_t *data, uint8_t len);
void sct_pkt_add1(sct_pkt_t *p, uint8_t id, uint8_t value);
// A DIGC_DATA_FRAME
void sct_pkt_add_frame(sct_pkt_t *p, uint8_t prop, const uint8_t *data, uint8_t len);
// A codec-bypass body (TYPE SCT_TYPE_CODEC): raw bytes, no field IDs
void sct_pkt_add_raw(sct_pkt_t *p, const uint8_t *data, uint8_t len);
// LEN, parity (when on) and the pad. Returns the bytes to send, 0 if the packet is bad
uint16_t sct_pkt_end(sct_pkt_t *p, bool parity);

// One field as a board supplies it: its ID and data (len as sct_field_len gives it)
typedef struct {
	uint8_t id;
	uint8_t len;
	const uint8_t *data;
} sct_field_t;

// One write to the codec chip through the baseband (a codec-bypass packet, TYPE SCT_TYPE_CODEC, in the
// TLV320AIC3204 layout of the Analog Setup document: 0, page, register, value, 0, 0; the chip adds the codec's I2C
// address and refuses another length with ACK 0x05). The chip answers with a TYPE SCT_TYPE_CODEC packet holding an
// ACK_MESSAGE
typedef struct {
	uint8_t page;
	uint8_t reg;
	uint8_t value;
} sct_codec_write_t;

// The codec-bypass packet for one write: header and the six-byte body, no parity
#define SCT_CODEC_PKT_BYTES	12
void sct_pkt_codec(uint8_t out[SCT_CODEC_PKT_BYTES], const sct_codec_write_t *w);
// The same write to the chip's own codec (CODEC_SELECT 4): a two-byte body, register and value
#define SCT_INT_CODEC_PKT_BYTES	8
void sct_pkt_int_codec(uint8_t out[SCT_INT_CODEC_PKT_BYTES], uint8_t reg, uint8_t value);

// Byte-stream reassembly of what the chip sends. Bytes outside a packet (noise) are skipped
typedef struct {
	uint8_t buf[SCT_RX_MAX];
	uint16_t pos;
	uint16_t need;		// total bytes of the packet being read, 0 while still in the header
	uint32_t skipped;	// bytes outside any packet (and a whole one's last two where they are the start of a sync)
	uint32_t lost;		// odd packets found a word short (an even one doesn't show it for certain)
	uint32_t overruns;	// packets longer than buf
} sct_rx_t;

void sct_rx_reset(sct_rx_t *rx);
// Feed one byte. True when buf holds a whole packet (header and body, *len bytes), until the next feed. A packet that
// ends with the start of a sync may have lost a word: the next feed goes on from there, so leave buf's start as it is
bool sct_rx_feed(sct_rx_t *rx, uint8_t b, uint16_t *len);

// Walking a received packet's fields
typedef struct {
	const uint8_t *p;
	uint16_t left;
	uint8_t type;
} sct_fields_t;

// pkt holds len bytes from sct_rx_feed. With parity on, the parity is checked and stripped. False if the header or
// parity is wrong
bool sct_fields_begin(sct_fields_t *it, const uint8_t *pkt, uint16_t len, bool parity);
// The next field: its ID and data (for SCT_LEN_BYTE fields the data after the length byte; for a data frame
// PROP, LEN, data as sent). A write's answer (every field of a packet without the read bit, or a field with a single
// byte left after its ID): *ack is true and data[0] the status. False at the end (left 0) or on an ID the table
// doesn't know or a field cut short (left nonzero)
bool sct_fields_next(sct_fields_t *it, uint8_t *id, const uint8_t **data, uint8_t *len, bool *ack);

// 8-digit BCD of an ID (DMR_OWN_ID_BCD, DMR_CALLED_ID_BCD), most significant digits first
void sct_id_bcd(uint32_t id, uint8_t out[4]);

#endif

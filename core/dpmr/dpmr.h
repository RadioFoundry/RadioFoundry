// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR peer to peer voice (docs/spec/dpmr.md): the frames and their fields, the framer's table for the mode, and a
// voice call on top of them. Clause numbers are ETSI TS 102 490's unless another document is named.
//
// A transmission is a header frame (preamble, FS1, the header information twice around the channel code), superframes
// of four 80 ms payload frames (FS2 or the channel code, a control channel field, four 72-bit voice frames) and an end
// frame (FS3, the end information twice) (4.2). Buffers here hold symbols as on air: packed dibits (hal_air.h), two
// bits a symbol, the first bit sent in the dibit's high bit. No RTOS or board call: the host tests run all of it.
#ifndef RFOUNDRY_DPMR_H
#define RFOUNDRY_DPMR_H

#include <stdbool.h>
#include <stdint.h>

#include "../air/air_framer.h"

// ── The frames (4.2.2), in symbols ──
#define DPMR_FRAME_SYMS		192		// a payload frame, 80 ms
#define DPMR_PREAMBLE_SYMS	36		// 72 bits of 5F (6.1.6): what this side sends
#define DPMR_FS1_SYMS		24
#define DPMR_FS_SYMS		12		// FS2, FS3 and the channel code
#define DPMR_HI_SYMS		60		// a header information block, 120 bits
#define DPMR_CCH_SYMS		36		// the control channel field, 72 bits
#define DPMR_END_SYMS		36		// the end information, twice 36 bits
#define DPMR_TCH_SYMS		36		// one 72-bit voice frame
// A header from its FS1: FS1, HI0, the channel code, HI1. The receiver looks for the preamble's last eight symbols
// and FS1's first half (dpmr_rx.c says why)
#define DPMR_FS1_HEAD_SYMS	12
#define DPMR_LEAD_SYMS		(8 + DPMR_FS1_HEAD_SYMS)
#define DPMR_HDR_SYMS		(DPMR_FS1_SYMS + 2 * DPMR_HI_SYMS + DPMR_FS_SYMS)
#define DPMR_HDR_HI0_SYM	DPMR_FS1_SYMS
#define DPMR_HDR_CC_SYM		(DPMR_HDR_HI0_SYM + DPMR_HI_SYMS)
#define DPMR_HDR_HI1_SYM	(DPMR_HDR_CC_SYM + DPMR_FS_SYMS)
// A payload frame
#define DPMR_CCH_SYM		DPMR_FS_SYMS
#define DPMR_TCH_SYM(n)		(48 + DPMR_TCH_SYMS * (n))	// voice frame n = 0..3
#define DPMR_HEAD_SYMS		48		// FS2 or FS3 and the field behind it: what tells a frame
// An end frame: FS3 and the end information
#define DPMR_ENDF_SYMS		(DPMR_FS_SYMS + DPMR_END_SYMS)
// What the framer takes as one unit of a call: frames 1-2 or 3-4 of a superframe, the only ones that open with FS2
#define DPMR_PAIR_SYMS		(2 * DPMR_FRAME_SYMS)

#define DPMR_VOICE_BYTES	9		// a 72-bit voice frame with its FEC, as the vocoder gives it
#define DPMR_VOICE_FRAMES	4		// per payload frame
#define DPMR_CC_COUNT		64		// channel codes (6.1.5; numbered as TS 102 658 table 6.1)

// ── Fields ──
// Communication mode (5.7)
#define DPMR_MODE_VOICE		0
#define DPMR_MODE_VOICE_SLD	1		// voice with user data in the slow data field
#define DPMR_MODE_DATA1		2
#define DPMR_MODE_DATA2		3
#define DPMR_MODE_DATA3		4
#define DPMR_MODE_VOICE_DATA	5		// voice with appended data
// Communication format (5.8)
#define DPMR_FMT_ALL		0		// call all (broadcast)
#define DPMR_FMT_P2P		1		// peer to peer
// Header type (5.11)
#define DPMR_HT_START		0		// a superframe follows
#define DPMR_HT_CONNECT		1		// an end frame follows
#define DPMR_HT_UNCONNECT	2
#define DPMR_HT_ACK		3
// Addresses (8.1.1, annex A): 24 bits
#define DPMR_ID_MASK		0xFFFFFFu
#define DPMR_ISF_ID(cid)	((((uint32_t)(cid)) << 16) | 0xFFFFu)	// a Common ID's address (8.1.1.2)
#define DPMR_ISF_CID(id)	((uint8_t)((id) >> 16))
#define DPMR_ISF_IS(id)		(((id) & 0xFFFFu) == 0xFFFFu)
#define DPMR_CID_ALL		255u		// all call (table 8.2)
#define DPMR_ID_ALL_FIRST	0xF8339Cu	// All Talkgroup ID0 (table A.3) ...
#define DPMR_ID_ALL		0xF833A6u	// ... to ID10, every station (table A.4)

// The control channel field of a payload frame (5.1): 41 bits
typedef struct {
	uint8_t fn;		// frame of the superframe, 0..3
	uint16_t id;		// 12 bits: the called ID's upper, lower, the own ID's upper, lower half, by fn
	uint8_t mode;		// DPMR_MODE_xxx
	uint8_t version;	// 0: the standard's content (5.16)
	uint8_t format;		// DPMR_FMT_xxx
	uint32_t sld;		// 18 bits of slow data (5.9)
} dpmr_cch_t;

// The header information (5.2): 72 bits
typedef struct {
	uint8_t type;		// DPMR_HT_xxx
	uint32_t called, own;	// 24 bits each
	uint8_t mode, version, format;
	uint16_t ci;		// call information, 11 bits (5.10)
} dpmr_hi_t;

// The end information (5.3): 17 bits
typedef struct {
	uint8_t type;		// 0 normal, 1 with a status message (5.12)
	uint8_t arq;		// 1: an acknowledgement is asked for (5.13)
	uint8_t wait;		// 5.14
	uint8_t status;		// 5 bits
} dpmr_end_t;

// ── The frame codec (dpmr_frame.c). syms: a symbol buffer, at: the field's first symbol ──
extern const uint8_t dpmr_fs1[DPMR_FS1_SYMS / 4];	// 6.1.1
extern const uint8_t dpmr_fs2[DPMR_FS_SYMS / 4];	// 6.1.2
extern const uint8_t dpmr_fs3[DPMR_FS_SYMS / 4];	// 6.1.3
extern const uint8_t dpmr_fs4[DPMR_FS1_SYMS / 4];	// 6.1.4: a packet data header's (not taken)
// The twelve bits of channel code n (0..63), and its 24 bits on air (each bit as two, 7.1)
uint16_t dpmr_cc_bits(uint8_t n);
void dpmr_cc_put(uint8_t *syms, uint16_t at, uint8_t n);
// Symbols at `at` that differ from channel code n's (0..12)
uint8_t dpmr_cc_errs(const uint8_t *syms, uint16_t at, uint8_t n);
// The channel code a channel uses when none is set (dpmr-codeplug.md 2.1): by its transmit frequency, in the
// dPMR446 band by the addressing too (csf: Group B)
uint8_t dpmr_cc_auto(uint32_t tx_hz, bool csf);

void dpmr_cch_put(uint8_t *syms, uint16_t at, const dpmr_cch_t *c);
// Bits corrected (0..), or -1 when a block can't be corrected or the CRC fails
int dpmr_cch_get(const uint8_t *syms, uint16_t at, dpmr_cch_t *c);
void dpmr_hi_put(uint8_t *syms, uint16_t at, const dpmr_hi_t *h);
int dpmr_hi_get(const uint8_t *syms, uint16_t at, dpmr_hi_t *h);
// Both copies, DPMR_END_SYMS symbols
void dpmr_end_put(uint8_t *syms, uint16_t at, const dpmr_end_t *e);
// The first copy that reads, -1 when neither does
int dpmr_end_get(const uint8_t *syms, uint16_t at, dpmr_end_t *e);
// n = 0..3 of a payload frame at symbol 0 of syms. The 72 bits go as they are (figure 6): their FEC is the vocoder's
void dpmr_tch_put(uint8_t *syms, uint8_t n, const uint8_t in[DPMR_VOICE_BYTES]);
void dpmr_tch_get(const uint8_t *syms, uint8_t n, uint8_t out[DPMR_VOICE_BYTES]);

// The parts of the codec, for tests and tools
uint16_t dpmr_hamming_encode(uint8_t data);		// 12 bits: the data, then C3..C0 (7.3)
int dpmr_hamming_decode(uint16_t code, uint8_t *data);	// bits corrected (0, 1), -1 uncorrectable
uint8_t dpmr_crc(const uint8_t *bits, uint16_t n, uint8_t width, uint8_t poly);	// 7.2, over n packed bits
// The scrambler's first n bits into out, packed (7.4)
void dpmr_pn(uint8_t *out, uint16_t n);
// A dialed number of seven characters, 0-9 and in the last four also *, as its address (A.2.1.1.6.1); the two all
// call forms of tables A.3 and A.4 included. False: not such a number
bool dpmr_dial_to_id(const char *s, uint32_t *id);
// The number of an address (8 bytes with the NUL). False: no dialed number has it (out is "")
bool dpmr_id_to_dial(uint32_t id, char out[8]);

// ── Receive: the framer's table and its hooks (dpmr_rx.c) ──
enum { DPMR_RX_HEADER, DPMR_RX_FRAME, DPMR_RX_END };

// One frame as taken
typedef struct {
	uint8_t kind;		// DPMR_RX_xxx
	bool second;		// DPMR_RX_FRAME: the pair's second frame, which opens with the channel code
	bool synced;		// its FS2 was seen (a pair's first frame; else placed by counting)
	int8_t cch_errs;	// DPMR_RX_FRAME: -1 when the control channel field can't be read
	dpmr_cch_t cch;
	uint8_t flags;		// AIR_FRAME_xxx
	uint32_t t_us;
	int16_t rssi_dbm;
	const uint8_t *hard;	// the frame as on air, from its first symbol
} dpmr_rx_frame_t;

typedef struct {
	void (*frame)(const dpmr_rx_frame_t *f, void *ctx);
	void (*lost)(void *ctx);
	void *ctx;
	uint8_t unit;		// DPMR_RX_xxx of the unit in hand
	bool in_call;		// the unit before was a header or a pair: one more may be placed by counting
	uint8_t coasted;	// pairs in a row taken without a control channel field that reads
	int8_t cur_errs;	// the head's control channel field
	dpmr_cch_t cur_cch;
} dpmr_rx_t;

extern const air_mode_t dpmr_air_mode;		// 2400 symbols/s, a 6.25 kHz channel

void dpmr_rx_init(dpmr_rx_t *rx, void (*frame)(const dpmr_rx_frame_t *f, void *ctx), void (*lost)(void *ctx), void *ctx);

// ── A call (dpmr_call.c) ──
typedef struct {
	bool late;		// joined after its header: the addresses came from the superframe
	bool have_ids;		// called and own are in
	uint32_t called, own;
	uint8_t mode;		// DPMR_MODE_xxx, as the header or the last control channel field said
	uint8_t format;		// DPMR_FMT_xxx
	int16_t rssi_dbm;
} dpmr_call_t;

typedef struct {
	void (*start)(const dpmr_call_t *c, void *ctx);
	void (*update)(const dpmr_call_t *c, void *ctx);	// a field changed
	void (*voice)(const uint8_t v[DPMR_VOICE_BYTES], void *ctx);
	void (*end)(void *ctx);
} dpmr_call_sink_t;

typedef struct {
	uint32_t calls, frames;
	uint32_t hi_fail;	// header information blocks that didn't read
	uint32_t cch_fail;	// control channel fields that didn't read
	uint32_t cc_rejects;	// headers and frames with another channel code: not ours
	uint32_t voice;		// voice frames handed on
	uint32_t voice_held;	// ... not handed on: the addresses not in yet, or not a voice call
	uint32_t fec_bits;	// bits the Hamming decoders corrected
	uint32_t ends;		// end frames read
} dpmr_call_stats_t;

typedef struct {
	dpmr_rx_t rx;			// first: the framer's context is the call's
	const dpmr_call_sink_t *sink;
	void *ctx;
	uint8_t cc;			// our channel code number
	bool active;
	bool cc_seen;			// in this run of frames: ours (a pair's first frame is held until then)
	uint8_t foreign;		// pairs of another channel code in a row, inside a call
	dpmr_call_t call;
	// The addresses as a superframe's four control channel fields bring them, and a set that differs from the
	// call's, kept until the next superframe says the same: a field has a 7-bit CRC only
	uint16_t part[4];
	uint8_t parts;			// bit k: frame k's is in
	uint32_t pend_called, pend_own;
	bool pend;
	dpmr_call_stats_t stats;
} dpmr_call_rx_t;

void dpmr_call_rx_init(dpmr_call_rx_t *c, uint8_t cc, const dpmr_call_sink_t *sink, void *ctx);

// Transmit: a call's frames, built one at a time and released as they fill. ready: symbols from `first` that can go
// now; sent: n of them went
typedef struct {
	uint8_t state;
	bool ending;
	uint8_t cc;
	uint8_t sf_frame;	// frame of the superframe, 0..3
	uint8_t nvoice;		// voice frames filled in the frame in hand
	uint16_t nsyms, ready, sent;
	uint32_t called, own;
	uint8_t format;
	uint8_t silence[DPMR_VOICE_BYTES];	// what fills a superframe after the operator let go (9.1)
	uint8_t frame[DPMR_FRAME_SYMS / 4];
} dpmr_call_tx_t;

void dpmr_call_tx_begin(dpmr_call_tx_t *t, uint8_t cc, uint32_t called, uint32_t own, uint8_t format);
uint16_t dpmr_call_tx_ready(const dpmr_call_tx_t *t, uint16_t *first);
const uint8_t *dpmr_call_tx_syms(const dpmr_call_tx_t *t);
void dpmr_call_tx_sent(dpmr_call_tx_t *t, uint16_t n);
bool dpmr_call_tx_wants_voice(const dpmr_call_tx_t *t);
// False: the call takes no voice frame now
bool dpmr_call_tx_voice(dpmr_call_tx_t *t, const uint8_t v[DPMR_VOICE_BYTES]);
// The operator let go: the superframe in hand is filled with silence (one with nothing on air yet is not sent), then
// the end frame (4.2.3: a call is a whole number of superframes)
void dpmr_call_tx_end(dpmr_call_tx_t *t, const uint8_t silence[DPMR_VOICE_BYTES]);
bool dpmr_call_tx_done(const dpmr_call_tx_t *t);

#endif

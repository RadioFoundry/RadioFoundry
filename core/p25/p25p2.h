// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 Phase 2 (TDMA) outbound voice channel, receive side: the bursts as they are on air, their fields, FEC and
// scrambling (TIA-102.BBAB, TIA-102.BBAC, BBAC-1), and the MAC PDUs they carry. docs/spec/p25-phase2.md.
//
// A burst is 180 symbols of packed dibits (air_syms.h), as the framer hands it over: symbol 0 is the first of the
// burst, which holds the second half of the ISCH that straddles it and the burst before. Bit j of a burst is
// air_bit_get(burst, j): bit 1 of symbol 0 is bit 0. No RTOS or board call in this directory.
#ifndef RFOUNDRY_P25P2_H
#define RFOUNDRY_P25P2_H

#include <stdbool.h>
#include <stdint.h>

#include "../config.h"

#define P25P2_SYM_RATE		6000
#define P25P2_BURST_SYMS	180
#define P25P2_BURST_BITS	360
#define P25P2_BURST_BYTES	45
#define P25P2_SF_BURSTS		12	// a superframe: 360 ms, six bursts per logical channel
#define P25P2_ISCH_SYMS		10	// of the 20-symbol ISCH, at each end of a burst

// The logical channel (0 or 1) burst `pos` (0..11) of a superframe belongs to: alternate, except that the last two,
// the inverted SACCH bursts, swap (BBAC 4.1)
static inline uint8_t p25p2_lch_of(uint8_t pos)
{
	return pos < 10 ? (uint8_t)(pos & 1) : (uint8_t)(pos == 10);
}

// ── ISCH (BBAC 5.5): 40 bits, the first on air the most significant. A burst ends with bits 39..20 and the next
// opens with 19..0. Either the S-ISCH sync, or an I-ISCH: 9 information bits in a (40,9,16) code ──
#define P25P2_S_ISCH		0x575D57F7FFull	// +3 +3 +3 -3 +3 +3 -3 +3 +3 +3 +3 -3 -3 -3 +3 -3 -3 -3 -3 -3
// The other S-ISCH of BBAC-1 table 5-1 (a control channel's, informative). Taken as a sync too: the table's column
// headings leave which is which unclear, and both are 14 bits from every I-ISCH and 12 from each other
#define P25P2_S_ISCH_CCH	0xFFDFD575D5ull
#define P25P2_ISCH_CORRECT	6		// bit errors a decode takes

// I-ISCH information bits
#define P25P2_ISCH_CHAN(i)	(((i) >> 5) & 3)	// the burst's logical channel
#define P25P2_ISCH_LOC(i)	(((i) >> 3) & 3)	// the burst's place: 0, 1, 2 for the first, second, third third
#define P25P2_ISCH_FR(i)	(((i) >> 2) & 1)	// 1: the next inbound SACCH is free for a listener
#define P25P2_ISCH_UF(i)	((i) & 3)		// the superframe's place in the ultraframe

enum { P25P2_ISCH_NONE = -1, P25P2_ISCH_INFO = 0, P25P2_ISCH_SYNC = 1 };

uint64_t p25p2_isch_encode(uint16_t info);
// An I-ISCH (its information in *info), the S-ISCH, or neither. errs: the bits that differed
int p25p2_isch_decode(uint64_t w, uint16_t *info, uint8_t *errs);
// The burst an I-ISCH opens (the ISCH of a burst is the one ahead of it, BBAC 3.3, 3.4.2): 4 x loc + chan, which is
// 0, 1, 4, 5, 8 or 9; -1 for a reserved value. The others, the inverted bursts among them, open with the S-ISCH
int p25p2_isch_pos(uint16_t info);
// The ISCH that straddles burst `prev` (its last symbols) and burst `next` (its first)
uint64_t p25p2_isch_get(const uint8_t *prev, const uint8_t *next);

// ── DUID (BBAC 5.4): an (8,4,4) code, its dibits at symbols 10, 47, 132 and 169 ──
#define P25P2_DUID_4V		0x0
#define P25P2_DUID_SACCH_S	0x3	// scrambled
#define P25P2_DUID_2V		0x6
#define P25P2_DUID_FACCH_S	0x9	// scrambled
#define P25P2_DUID_SACCH	0xC
#define P25P2_DUID_FACCH	0xF

uint8_t p25p2_duid_encode(uint8_t duid);
// The DUID of an 8-bit word (one bit error corrected), or -1: two errors, or a reserved value
int p25p2_duid_decode(uint8_t w);
int p25p2_duid_get(const uint8_t *burst);
void p25p2_duid_put(uint8_t *burst, uint8_t duid);

// ── Scrambling (BBAC-1 7.2.5): a 44-bit LFSR, G(x) = x^44 + x^40 + x^35 + x^29 + x^24 + x^10 + 1, from a seed of
// the system's identity. Its sequence starts over with each superframe; burst `pos` takes bits 360 pos .. 360 pos +
// 359, every burst bit one (ISCH, DUID and sync bits are not scrambled but use theirs) ──
#define P25P2_SEED_BITS		44
uint64_t p25p2_seed(uint32_t wacn, uint16_t sysid, uint16_t cc);
// The next bit of the sequence; *state starts at the seed
uint8_t p25p2_lfsr_next(uint64_t *state);
// XOR the sequence into burst `pos`. sync: the burst carries the S-OEMI sync (a FACCH), which stays as it is
void p25p2_scramble(uint8_t burst[P25P2_BURST_BYTES], uint64_t seed, uint8_t pos, bool sync);

// ── Voice (BBAC-1 annex E): four 72-bit frames in a 4V burst, two in a 2V. A frame is the half-rate vocoder's C0..C3,
// coded as the DMR vocoder's frame is (TIA-102.BABA-1), handed on in that frame's 9-byte layout (ambeFec.h) ──
#define P25P2_VOICE_BYTES	9
void p25p2_voice_get(const uint8_t *burst, uint8_t n, uint8_t frame[P25P2_VOICE_BYTES]);
void p25p2_voice_put(uint8_t *burst, uint8_t n, const uint8_t frame[P25P2_VOICE_BYTES]);

// ── Signaling bursts (BBAC 5.6): the MAC PDU and its RS code. S-OEMI (FACCH, with a sync): 26 hexbits and 19
// parity; I-OEMI (SACCH): 30 and 22. ESS (encryption sync): 4 hexbits in each 4V burst, 28 parity in the 2V ──
#define P25P2_S_OEMI_BITS	156
#define P25P2_I_OEMI_BITS	180
#define P25P2_PDU_BYTES		23	// the longer PDU, 22.5 octets, the last 4 bits zero
#define P25P2_S_OEMI_SYNC	0x3FD55DDF5F5ull	// at symbols 79..99 (21 symbols)
#define P25P2_ESS_HEX		16	// information hexbits: ALGID 8, KID 16, MI 72 bits
#define P25P2_ESS_PAR		28
#define P25P2_ESS_B_HEX		4	// per 4V burst

// The MAC PDU of a FACCH (scrambled already undone) or SACCH burst, RS corrected: pdu gets P25P2_PDU_BYTES, the
// S-OEMI's 19.5 octets or the I-OEMI's 22.5. The number of hexbits corrected, or -1
int p25p2_oemi_decode(const uint8_t *burst, bool facch, uint8_t pdu[P25P2_PDU_BYTES]);
// The reverse, for tests and a transmitter: pdu (CRC in place) into burst's payload (ISCH, DUID left as they are)
void p25p2_oemi_encode(uint8_t *burst, bool facch, const uint8_t pdu[P25P2_PDU_BYTES]);
// ESS-B hexbits of a 4V burst, ESS-A parity hexbits of a 2V burst
void p25p2_ess_b_get(const uint8_t *burst, uint8_t hex[P25P2_ESS_B_HEX]);
void p25p2_ess_b_put(uint8_t *burst, const uint8_t hex[P25P2_ESS_B_HEX]);
void p25p2_ess_a_get(const uint8_t *burst, uint8_t hex[P25P2_ESS_PAR]);
void p25p2_ess_a_put(uint8_t *burst, const uint8_t hex[P25P2_ESS_PAR]);
// cw: the 16 information hexbits then the 28 parity, corrected in place. Hexbits changed, or -1
int p25p2_ess_decode(uint8_t cw[P25P2_ESS_HEX + P25P2_ESS_PAR]);

// ── MAC PDUs (BBAC 8) ──
#define P25P2_MAC_PTT		1
#define P25P2_MAC_END_PTT	2
#define P25P2_MAC_IDLE		3
#define P25P2_MAC_ACTIVE	4
#define P25P2_MAC_HANGTIME	6
#define P25P2_OPCODE(pdu)	((pdu)[0] >> 5)
#define P25P2_OFFSET(pdu)	(((pdu)[0] >> 2) & 7)	// 7: no voice framing
#define P25P2_OFFSET_NONE	7

// CRC-12 over the first `bits` bits, MSB first, as sent (inverted)
uint16_t p25p2_crc12(const uint8_t *p, uint16_t bits);
// The CRC in place: true when it matches. facch: the 19.5-octet PDU, else the 22.5-octet one
bool p25p2_pdu_crc_ok(const uint8_t *pdu, bool facch);
void p25p2_pdu_crc_set(uint8_t *pdu, bool facch);

// MAC messages (8.3) inside MAC_IDLE, MAC_ACTIVE and MAC_HANGTIME: B1 B2 and the opcode in the first octet
#define P25P2_MCO(m)		((m)[0])	// B1 B2 MCO as one octet
#define P25P2_MSG_NULL		0x00
#define P25P2_MSG_GRP_VCU	0x01	// group voice channel user, abbreviated
#define P25P2_MSG_UU_VCU	0x02	// unit to unit voice channel user, abbreviated
#define P25P2_MSG_TEL_VCU	0x03	// telephone interconnect voice channel user
#define P25P2_MSG_GRP_VCU_X	0x21	// extended
#define P25P2_MSG_UU_VCU_X	0x22
#define P25P2_MSG_MAC_RELEASE	0x31
#define P25P2_MSG_NET_STS	0x7B	// network status broadcast, abbreviated
#define P25P2_MSG_NET_STS_X	0xFB	// extended

// The length of the message at m, avail octets left in the PDU: its own length (the null message: all of avail),
// or 0 when it is unknown or longer than what is left (the walk stops there)
uint8_t p25p2_msg_len(const uint8_t *m, uint8_t avail);

// What a PDU says about the call on its logical channel
typedef struct {
	bool have_src, have_dst, have_svc, have_alg, have_sys;
	bool group;		// dst is a talk group (else a unit)
	uint8_t svc;		// service options (P25_SVC_PROTECTED: encrypted)
	uint8_t algid;		// P25_ALGID_CLEAR or encrypted
	uint16_t kid;
	uint32_t src, dst;
	uint32_t wacn;		// network status broadcast
	uint16_t sysid, cc;
} p25p2_pdu_info_t;

// Read the fields of a CRC-checked PDU into *info (the have_ flags of what was found). each: every MAC message in
// it, NULL for none
void p25p2_pdu_parse(const uint8_t *pdu, bool facch, p25p2_pdu_info_t *info,
		     void (*each)(const uint8_t *m, uint8_t len, void *ctx), void *ctx);

#endif

/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The RadioFoundry Authors
 *
 * RadioFoundry RT-4D clean-room D-STAR DV framing/header engine.
 *
 * Protocol facts are taken from the public JARL D-STAR standards and the
 * RadioFoundry clean-room specification (docs/spec/clean-room/dstar.md).
 * No GPL or third-party D-STAR implementation was used.  This module
 * contains receive framing plus a host-level DV transmission bitstream
 * builder: it contains no GMSK modulator/demodulator, no vocoder, no audio
 * path and no RF/PTT/hardware control.  Voice remains opaque 72-bit payloads.
 *
 * All bit buffers are arrays of bytes containing 0 or 1 in transmission
 * order (index 0 is transmitted first).  Octet fields are serialised
 * LSB-first (J7 Ver 7.0 Ap1.4), except where a helper explicitly names an
 * MSB-first packing (e.g. 15-bit sync words and 24-bit resync words).
 */
#ifndef RADIOFOUNDRY_DSTAR_H
#define RADIOFOUNDRY_DSTAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* DV framing constants                                               */
/* ------------------------------------------------------------------ */

#define DSTAR_BIT_RATE_BPS              4800u
#define DSTAR_FRAME_MS                  20u
#define DSTAR_BITSYNC_BITS              64u   /* standard "1010..." preamble */
#define DSTAR_FRAMESYNC_BITS            15u
#define DSTAR_FRAMESYNC_WORD            0x7650u /* 111011001010000 */
#define DSTAR_FRAMESYNC_WORD_INV        0x09AFu /* 000100110101111 */
#define DSTAR_BITSYNC_WORD_32A          0xAAAAAAAAu
#define DSTAR_BITSYNC_WORD_32B          0x55555555u

#define DSTAR_HEADER_INFO_BYTES         41u    /* 328 information bits */
#define DSTAR_HEADER_INFO_BITS          328u
#define DSTAR_HEADER_TAIL_BITS          2u     /* two zero tail bits */
#define DSTAR_HEADER_ENCODER_IN_BITS    330u   /* 328 + 2 */
#define DSTAR_HEADER_CODED_BITS         660u   /* rate-1/2 K=3 output */
#define DSTAR_HEADER_OPENING_BITS       739u   /* 64 + 15 + 660 */

#define DSTAR_FRAME_BITS                96u    /* 20 ms at 4800 bit/s */
#define DSTAR_FRAME_BYTES               12u
#define DSTAR_VOICE_BITS                72u    /* AMBE-2020 + FEC payload */
#define DSTAR_VOICE_BYTES               9u
#define DSTAR_DATA_BITS                 24u    /* slow data / resync field */
#define DSTAR_DATA_BYTES                3u

#define DSTAR_RESYNC_BITS               24u
#define DSTAR_RESYNC_INTERVAL_FRAMES    21u
#define DSTAR_RESYNC_INTERVAL_BITS      2016u  /* 21 * 96 */
#define DSTAR_RESYNC_INTERVAL_MS        420u

#define DSTAR_TERMINATION_BITS          48u
#define DSTAR_TERMINATION_BITSYNC_BITS  32u
#define DSTAR_TERMINATION_SYNC_WORD     0x09AFu /* inverse of frame sync */
#define DSTAR_TERMINATION_TAIL_BITS     1u

#define DSTAR_RESYNC_WORD               0xAAB468u /* JARL left-to-right bits */
#define DSTAR_RESYNC_WORD_INV           0x554B97u
#define DSTAR_RESYNC_WORD_PACKED        0x552D16u /* public packed variant */
#define DSTAR_RESYNC_WORD_PACKED_INV    0xAAD2E9u

#define DSTAR_SCRAMBLER_INIT            0x7Fu    /* seven ones */
#define DSTAR_SLOW_SCRAMBLE_BYTE0       0x70u
#define DSTAR_SLOW_SCRAMBLE_BYTE1       0x4Fu
#define DSTAR_SLOW_SCRAMBLE_BYTE2       0x93u

#define DSTAR_MAX_CALLSIGN_LEN          8u
#define DSTAR_MAX_CALLSIGN2_LEN         4u

/* Flag 1 bit assignments (J7 Ver 7.0 section 4.1.1 c). */
#define DSTAR_FLAG1_DATA                0x80u /* 1 = data, 0 = voice */
#define DSTAR_FLAG1_REPEATER            0x40u /* 1 = via repeater, 0 = direct */
#define DSTAR_FLAG1_INTERRUPT           0x20u /* 1 = break-in */
#define DSTAR_FLAG1_CONTROL             0x10u /* 1 = control, 0 = normal */
#define DSTAR_FLAG1_EMERGENCY           0x08u
#define DSTAR_FLAG1_FUNC_MASK           0x07u
#define DSTAR_FLAG1_FUNC_NULL           0x00u
#define DSTAR_FLAG1_FUNC_UNRELAYABLE    0x01u
#define DSTAR_FLAG1_FUNC_NO_RESPONSE    0x02u
#define DSTAR_FLAG1_FUNC_ACK            0x03u
#define DSTAR_FLAG1_FUNC_RESEND         0x04u
#define DSTAR_FLAG1_FUNC_SPARE          0x05u
#define DSTAR_FLAG1_FUNC_AUTO_REPLY     0x06u
#define DSTAR_FLAG1_FUNC_REPEATER_CTRL  0x07u

/* ------------------------------------------------------------------ */
/* Status codes                                                       */
/* ------------------------------------------------------------------ */

typedef enum {
    DSTAR_OK = 0,
    DSTAR_ERR_ARGUMENT = -1,
    DSTAR_ERR_NO_SYNC = -2,       /* no preamble + frame sync found */
    DSTAR_ERR_BAD_SYNC = -3,      /* alternating preamble + wrong/non-header sync */
    DSTAR_ERR_HEADER_CRC = -4,    /* P_FCS mismatch */
    DSTAR_ERR_HEADER_TAIL = -5,   /* two tail bits were not zero */
    DSTAR_ERR_TRUNCATED = -6,     /* stream ended before termination */
    DSTAR_ERR_STATE = -7,
    DSTAR_ERR_BUFFER = -8
} dstar_status;

const char *dstar_status_string(dstar_status status);

/* ------------------------------------------------------------------ */
/* Bit/byte helpers (D-STAR LSB-first octet order)                    */
/* ------------------------------------------------------------------ */

/* Unpack nbytes octets into nbytes*8 bits, LSB of each octet first. */
void dstar_bytes_to_bits_lsb(const uint8_t *bytes, size_t nbytes, uint8_t *bits);
/* Pack nbits bits into ceil(nbits/8) octets, LSB first; unused high bits are 0. */
void dstar_bits_to_bytes_lsb(const uint8_t *bits, size_t nbits, uint8_t *bytes);

/* Pack/unpack a 15-bit sync or 24-bit word in transmission (MSB-first) order. */
uint32_t dstar_bits_to_word_msb(const uint8_t *bits, size_t nbits);
void dstar_word_to_bits_msb(uint32_t word, size_t nbits, uint8_t *bits);

/* ------------------------------------------------------------------ */
/* P_FCS CRC-CCITT                                                    */
/* ------------------------------------------------------------------ */

/* CRC-CCITT, G(x) = x^16 + x^12 + x^5 + 1 (0x1021 / reflected 0x8408),
 * initial value 0xFFFF, no final XOR, processed in D-STAR LSB-first octet
 * order.  JARL states G(x); init/reflection are the established working
 * convention (see README). */
uint16_t dstar_pfcs_crc16(const uint8_t *data, size_t length);

/* ------------------------------------------------------------------ */
/* Radio header                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t flags[3];    /* Flag 1, Flag 2, Flag 3 */
    char rpt2[9];        /* destination repeater, trimmed, NUL terminated */
    char rpt1[9];        /* departure repeater, trimmed, NUL terminated */
    char ur[9];          /* companion callsign (UR), trimmed */
    char my[9];          /* own callsign 1 (MY), trimmed */
    char my2[5];         /* own callsign 2 / extension (4 octets), trimmed */
    uint16_t p_fcs;      /* P_FCS value as stored (low octet first on air) */
    uint8_t crc_ok;      /* 1 when p_fcs matches the 39 protected octets */
    uint8_t raw[DSTAR_HEADER_INFO_BYTES]; /* 41 octets, including P_FCS */
} dstar_header;

typedef struct {
    uint16_t path_metric; /* Viterbi accumulated Hamming metric, 0..660 */
    uint16_t rx_fcs;
    uint16_t calc_fcs;
    uint8_t crc_ok;
    uint8_t tail_ok;
} dstar_header_diag;

/* Initialise a voice/direct/NULL header with empty callsigns. */
void dstar_header_init(dstar_header *header);

/* Build the 41-octet unprotected header (callsigns space padded, P_FCS
 * computed and appended low octet first).  Strings longer than their field
 * are truncated. */
void dstar_header_pack(const dstar_header *header,
                       uint8_t info_out[DSTAR_HEADER_INFO_BYTES]);

/* Parse a 41-octet header and validate P_FCS.  Fields are filled even when
 * the CRC fails; returns DSTAR_ERR_HEADER_CRC in that case. */
dstar_status dstar_header_unpack(const uint8_t info[DSTAR_HEADER_INFO_BYTES],
                                 dstar_header *header);

/* Encode/decode the complete 660-bit on-air protected header block
 * (328 info bits + 2 zero tail bits -> convolutional code -> 24-way
 * interleave -> PN7 scramble).  Frame sync is not part of these buffers. */
void dstar_header_encode_coded(const dstar_header *header,
                               uint8_t coded_out[DSTAR_HEADER_CODED_BITS]);
dstar_status dstar_header_decode_coded(
    const uint8_t coded_in[DSTAR_HEADER_CODED_BITS], dstar_header *header,
    dstar_header_diag *diag);

/* Convenience flag tests. */
static inline bool dstar_header_is_data(const dstar_header *h)
{
    return (h->flags[0] & DSTAR_FLAG1_DATA) != 0u;
}
static inline bool dstar_header_is_repeater(const dstar_header *h)
{
    return (h->flags[0] & DSTAR_FLAG1_REPEATER) != 0u;
}
static inline bool dstar_header_is_emergency(const dstar_header *h)
{
    return (h->flags[0] & DSTAR_FLAG1_EMERGENCY) != 0u;
}
static inline uint8_t dstar_header_function(const dstar_header *h)
{
    return (uint8_t)(h->flags[0] & DSTAR_FLAG1_FUNC_MASK);
}

/* ------------------------------------------------------------------ */
/* Convolutional coder / Viterbi decoder / interleaver / scrambler    */
/* ------------------------------------------------------------------ */

/* Rate 1/2, K=3, G1(D)=1+D+D^2, G2(D)=1+D^2, registers zeroed.  For each
 * input bit the odd (G1) output bit precedes the even (G2) output bit. */
void dstar_conv_encode(const uint8_t *info_bits, size_t n_info_bits,
                       uint8_t *coded_bits);

/* Hard-decision Viterbi decoder for the same code, with the encoder
 * starting in state zero.  Traceback starts from the lowest-metric final
 * state, so the caller can inspect any tail bits (the header decoder
 * verifies the two zero tail bits itself).  survivor_workspace must hold
 * n_info_bits octets.  coded_bits holds 2*n_info_bits bits.  Returns the
 * winning path metric. */
uint16_t dstar_viterbi_decode(const uint8_t *coded_bits, size_t n_info_bits,
                              uint8_t *info_bits, uint8_t *survivor_workspace);

/* 660-bit header interleaver / deinterleaver from the J7 Ver 7.0 Ap2.2
 * matrix (24 rows x 28 columns, cell (r,c) = 24*c + r while < 660).
 * out may alias in. */
void dstar_interleave(const uint8_t in[DSTAR_HEADER_CODED_BITS],
                      uint8_t out[DSTAR_HEADER_CODED_BITS]);
void dstar_deinterleave(const uint8_t in[DSTAR_HEADER_CODED_BITS],
                        uint8_t out[DSTAR_HEADER_CODED_BITS]);

/* Additive PN7 scrambler, S(x) = x^7 + x^4 + 1, all-ones initial state.
 * It XORs each data bit with the next keystream bit, so the same call
 * performs both scrambling and descrambling. */
typedef struct {
    uint8_t state; /* 7-bit LFSR state */
} dstar_scrambler;

void dstar_scrambler_init(dstar_scrambler *scrambler);
uint8_t dstar_scrambler_next_bit(dstar_scrambler *scrambler);
void dstar_scrambler_apply(dstar_scrambler *scrambler, const uint8_t *in_bits,
                           uint8_t *out_bits, size_t n_bits);

/* XOR the 24 slow-data bits (3 LSB-first octets) with the first 24 bits of
 * PN7 from the all-ones state: octets 0x70, 0x4F, 0x93.  Symmetric. */
void dstar_slow_data_scramble(uint8_t data_bytes[DSTAR_DATA_BYTES]);

/* ------------------------------------------------------------------ */
/* Resynchronisation                                                  */
/* ------------------------------------------------------------------ */

typedef enum {
    DSTAR_RESYNC_NONE = 0,
    DSTAR_RESYNC_JARL = 1,       /* 0xAAB468 = 101010101011010001101000 */
    DSTAR_RESYNC_JARL_INV = 2,   /* 0x554B97 */
    DSTAR_RESYNC_PACKED = 3,     /* 0x552D16 = public packed variant */
    DSTAR_RESYNC_PACKED_INV = 4 /* 0xAAD2E9 */
} dstar_resync_variant;

#define DSTAR_RESYNC_ACCEPT_JARL       0x01u
#define DSTAR_RESYNC_ACCEPT_JARL_INV   0x02u
#define DSTAR_RESYNC_ACCEPT_PACKED     0x04u
#define DSTAR_RESYNC_ACCEPT_PACKED_INV 0x08u
#define DSTAR_RESYNC_ACCEPT_ALL        0x0Fu

/* Classify a 24-bit window built MSB-first from transmission-order bits. */
dstar_resync_variant dstar_resync_classify_word(uint32_t word24);
dstar_resync_variant dstar_resync_classify(const uint8_t bits[DSTAR_RESYNC_BITS]);
uint8_t dstar_resync_accept_mask(dstar_resync_variant variant);

/* ------------------------------------------------------------------ */
/* Streaming DV receiver / frame parser                               */
/* ------------------------------------------------------------------ */

typedef enum {
    DSTAR_POLARITY_NORMAL = 0,  /* logical 1 = input bit 1 (JARL convention) */
    DSTAR_POLARITY_INVERTED = 1 /* input bit is inverted before parsing */
} dstar_polarity;

typedef struct {
    dstar_polarity polarity;
    uint8_t resync_accept_mask; /* DSTAR_RESYNC_ACCEPT_*; 0 -> all */
} dstar_rx_config;

typedef struct {
    uint32_t index;                    /* zero-based frame index after header */
    uint32_t start_bit;                /* offset of first voice bit in input */
    uint8_t voice[DSTAR_VOICE_BITS];   /* 72 payload bits, transmission order */
    uint8_t data[DSTAR_DATA_BITS];     /* descrambled slow data, or raw resync */
    uint8_t data_raw[DSTAR_DATA_BITS]; /* raw on-air 24-bit data field */
    uint8_t voice_bytes[DSTAR_VOICE_BYTES]; /* 72 bits packed LSB-first */
    uint8_t data_bytes[DSTAR_DATA_BYTES];   /* slow data (or resync) octets */
    uint8_t is_resync;                 /* 1 if data field is a resync word */
    uint8_t resync_variant;            /* dstar_resync_variant */
    uint8_t resync_expected;           /* 1 at frame index 0, 21, 42, ... */
    uint8_t data_valid;                /* 1 if data_bytes is slow data */
} dstar_frame;

typedef enum {
    DSTAR_RX_SEARCH = 0, /* looking for preamble + frame sync */
    DSTAR_RX_HEADER,     /* collecting 660 coded header bits */
    DSTAR_RX_DATA,       /* collecting 96-bit frames or 48-bit termination */
    DSTAR_RX_DONE,       /* termination pattern consumed */
    DSTAR_RX_ERROR       /* unused; recoverable errors return to SEARCH */
} dstar_rx_state;

typedef enum {
    DSTAR_EVT_NONE = 0,
    DSTAR_EVT_HEADER = 1,      /* header decoded, CRC valid */
    DSTAR_EVT_FRAME = 2,       /* normal voice + descrambled slow-data frame */
    DSTAR_EVT_RESYNC = 3,      /* frame with resync word in data field */
    DSTAR_EVT_TERMINATION = 4, /* 48-bit termination pattern consumed */
    DSTAR_EVT_ERROR = 5        /* bad sync or bad header; rx->status set */
} dstar_event;

typedef struct {
    dstar_rx_config cfg;
    dstar_rx_state state;
    dstar_status status; /* last error, or OK */
    uint32_t bits_seen;  /* normalised input bits consumed */
    uint32_t header_start_bit;
    /* sync acquisition window (last 47 normalised bits) */
    uint64_t acq_window;
    uint8_t acq_count;
    /* header collection */
    uint8_t header_bits[DSTAR_HEADER_CODED_BITS];
    uint16_t header_pos;
    dstar_header header;
    dstar_header_diag header_diag;
    uint8_t header_valid;
    /* frame collection */
    uint8_t frame_bits[DSTAR_FRAME_BITS];
    uint8_t frame_pos;
    uint32_t frame_index;
    uint32_t frame_start_bit;
    dstar_frame frame;
    /* counters */
    uint32_t frames_decoded;
    uint32_t resync_frames;
    uint32_t resync_missing;
    uint32_t header_errors;
    dstar_status header_status; /* last coded-header decode failure */
    uint32_t other_sync_errors;
    uint8_t termination_seen;
} dstar_rx;

void dstar_rx_config_default(dstar_rx_config *cfg);
/* cfg may be NULL for defaults.  Caller owns the dstar_rx storage. */
dstar_status dstar_rx_init(dstar_rx *rx, const dstar_rx_config *cfg);
/* Push one normalised-polarity input bit.  Returns an event when a header,
 * frame, resync frame, termination or recoverable error is completed.
 * After EVT_ERROR the receiver has returned to SEARCH. */
dstar_event dstar_rx_push_bit(dstar_rx *rx, uint8_t bit);

typedef struct {
    uint8_t header_valid;
    uint8_t termination_seen;
    uint8_t final_state; /* dstar_rx_state */
    uint32_t header_start_bit;
    uint32_t frames_total;
    uint32_t frames_stored;
    uint32_t resync_total;
    uint32_t resync_missing;
    uint32_t header_errors;
    uint32_t other_sync_errors;
    uint32_t bits_consumed;
    dstar_status status;
} dstar_parse_info;

/* One-shot receive helper over a complete or truncated transmission.
 * header_out may be NULL.  frames_out may be NULL or have max_frames
 * entries; extra decoded frames are counted but not stored.  Stops after
 * the first termination pattern.  Returns OK only when a valid header and
 * termination were seen; a valid header without termination gives
 * DSTAR_ERR_TRUNCATED (frames already decoded are still returned). */
dstar_status dstar_parse_transmission(
    const uint8_t *bits, size_t n_bits, const dstar_rx_config *cfg,
    dstar_header *header_out, dstar_frame *frames_out, size_t max_frames,
    dstar_parse_info *info_out);

/* ------------------------------------------------------------------ */
/* DV transmission bitstream builder                                  */
/* ------------------------------------------------------------------ */

/* Minimum accepted preamble length; the standard preamble is 64 bits. */
#define DSTAR_TX_MIN_PREAMBLE_BITS      32u

typedef struct {
    /* Output bit polarity.  NORMAL emits JARL logical bits directly;
     * INVERTED inverts every output bit (for an inverted feeder/slicer). */
    dstar_polarity polarity;
    /* Alternating preamble length.  0 or DSTAR_BITSYNC_BITS selects the
     * standard 64-bit "1010..." preamble; otherwise it must be >= 32. */
    size_t preamble_bits;
    /* 24-bit resync word emitted in frame 0 and every 21st frame.
     * DSTAR_RESYNC_NONE selects the default DSTAR_RESYNC_JARL form. */
    dstar_resync_variant resync_variant;
} dstar_tx_config;

typedef struct {
    /* 72 opaque voice payload bits in transmission order (0 or 1 each),
     * passed through unchanged.  No vocoder is performed here. */
    uint8_t voice[DSTAR_VOICE_BITS];
    /* 24 slow-data bits as 3 LSB-first octets; ignored in resync slots. */
    uint8_t data[DSTAR_DATA_BYTES];
} dstar_tx_frame;

/* Select NORMAL polarity, 64-bit preamble and the JARL resync word. */
void dstar_tx_config_default(dstar_tx_config *cfg);

/* Compute the required output size in bits for a complete transmission
 * (preamble + frame sync + coded header + n_frames frames + termination).
 * cfg may be NULL for defaults.  n_frames must be >= 1. */
dstar_status dstar_tx_required_bits(const dstar_tx_config *cfg,
                                    size_t n_frames, size_t *n_bits_out);

/* Build a complete DV transmission into caller-provided out_bits:
 *   alternating preamble (configurable, standard 64 bits)
 *   + 15-bit frame sync 0x7650
 *   + 660-bit coded/interleaved/scrambled header from header fields
 *   + n_frames x (72-bit voice passthrough + 24-bit slow data scrambled
 *     per frame, or unscrambled resync word at frame 0 and every 21st)
 *   + 48-bit termination pattern.
 * cfg may be NULL for defaults.  header, frames, out_bits and n_frames >= 1
 * are required.  Polarity inversion, when configured, is applied last to
 * every output bit including preamble, header, frames and termination.
 * Returns DSTAR_ERR_BUFFER when out_capacity is too small without modifying
 * out_bits; n_bits_out (optional) receives the written or required bit
 * count (0 on other errors) and is always set to 0 before validation. */
dstar_status dstar_tx_build_transmission(
    const dstar_header *header, const dstar_tx_frame *frames, size_t n_frames,
    const dstar_tx_config *cfg, uint8_t *out_bits, size_t out_capacity,
    size_t *n_bits_out);

#ifdef __cplusplus
}
#endif

#endif /* RADIOFOUNDRY_DSTAR_H */

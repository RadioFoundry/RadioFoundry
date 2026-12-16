/*
 * m17.h - Clean-room M17 protocol engine (receive-first) for RadioFoundry RT-4D.
 *
 * SPDX-License-Identifier: MIT
 *
 * Original implementation written from the M17 Protocol Specification 2.2.0
 * (https://spec.m17project.org) prose, tables and equations.  No GPL source
 * code, no embedded specification code listings and no third-party M17 stack
 * were used.  No Codec 2 source or vocoder is included: decoded Stream payloads
 * are exposed as raw 128-bit (or split 64+64-bit) values for an external codec
 * pack.
 *
 * Portable C99, no heap, no floating point, no static mutable state.
 */
#ifndef RADIOFOUNDRY_M17_H
#define RADIOFOUNDRY_M17_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Constants                                                                  */
/* ------------------------------------------------------------------------- */

#define M17_FRAME_BITS            384u
#define M17_FRAME_SYMBOLS         192u
#define M17_FRAME_BYTES           48u
#define M17_PAYLOAD_BITS          368u /* Type 4 payload bits (after sync) */
#define M17_PAYLOAD_BYTES         46u
#define M17_PREAMBLE_MIN_SYMBOLS  192u
#define M17_EOT_SYMBOLS           192u

#define M17_LSF_BITS              240u
#define M17_LSF_BYTES             30u
#define M17_LSF_INFO_BYTES        28u /* DST+SRC+TYPE+META, covered by CRC */
#define M17_LSF_CODED_BITS        488u /* 244 input bits * 2 */
#define M17_LSF_PUNCTURED_BITS    368u

#define M17_STREAM_TYPE1_BITS     144u /* FN + 128-bit payload */
#define M17_STREAM_CODED_BITS     296u /* 148 input bits * 2 */
#define M17_STREAM_PUNCTURED_BITS 272u
#define M17_STREAM_PAYLOAD_BITS   128u
#define M17_STREAM_PAYLOAD_BYTES  16u

#define M17_LICH_BITS             48u
#define M17_LICH_BYTES            6u
#define M17_LICH_CODED_BITS       96u

#define M17_LSF_SYNC              0x55F7u
#define M17_BERT_SYNC             0xDF55u
#define M17_STREAM_SYNC           0xFF5Du
#define M17_PACKET_SYNC           0x75FFu

/* Largest convolutional frame supported by the Viterbi decoder (in input
 * bits, including the four zero tail bits).  LSF needs 244, Stream 148. */
#define M17_VITERBI_MAX_STEPS     256u

/* ------------------------------------------------------------------------- */
/* Status codes                                                               */
/* ------------------------------------------------------------------------- */

typedef enum {
    M17_OK = 0,
    M17_ERR_ARG = -1,            /* null pointer / bad parameter */
    M17_ERR_SYNC = -2,           /* missing or mismatched sync / preamble */
    M17_ERR_CRC = -3,            /* LSF CRC mismatch */
    M17_ERR_GOLAY = -4,          /* Golay word uncorrectable or ambiguous */
    M17_ERR_FEC = -5,            /* Viterbi / FEC failure */
    M17_ERR_PACKET_MODE = -6,    /* valid LSF, Packet mode not supported */
    M17_ERR_ENCRYPTED = -7,      /* encrypted stream (scrambler/AES) */
    M17_ERR_RESERVED_TYPE = -8,  /* reserved Data Type or Encryption Type */
    M17_ERR_SIGNED_STREAM = -9,  /* signed stream (authentication not verified) */
    M17_ERR_LATE_ENTRY = -10,    /* LSF not yet known (collecting LICH chunks) */
    M17_ERR_TIMEOUT = -11,       /* stream timed out (6 frame periods) */
    M17_ERR_RANGE = -12          /* value out of implementation range */
} m17_status_t;

const char *m17_strerror(int status);

/* ------------------------------------------------------------------------- */
/* Frame types, sync bursts, preamble and EoT                                 */
/* ------------------------------------------------------------------------- */

typedef enum {
    M17_FRAME_LSF = 0,
    M17_FRAME_BERT = 1,
    M17_FRAME_STREAM = 2,
    M17_FRAME_PACKET = 3
} m17_frame_type_t;

const char *m17_frame_type_name(m17_frame_type_t type);
uint16_t m17_sync_word(m17_frame_type_t type);

/* Returns frame type (0..3), or -1 when the 16-bit sync is not an M17 sync. */
int m17_sync_type(uint16_t sync);
int m17_frame_type_from_sync(uint16_t sync, m17_frame_type_t *out);

/* Match 8 hard symbols (each one of +3,+1,-1,-3) against all four sync bursts.
 * Accepts the closest sync when its symbol Hamming distance is <= max_errors.
 * Returns M17_OK and writes type/errors, or M17_ERR_SYNC. */
int m17_sync_from_symbols(const int8_t sym[8], unsigned max_errors,
                          m17_frame_type_t *type, unsigned *errors);
int m17_sync_to_symbols(m17_frame_type_t type, int8_t out[8]);

/* Preamble helpers.  Only LSF (+3,-3) and BERT (-3,+3) have preambles.
 * symbol_count must be even and >= M17_PREAMBLE_MIN_SYMBOLS.  Validate checks
 * the alternating pair and that the last preamble symbol is opposite the first
 * symbol of the following sync burst. */
int m17_preamble_generate(m17_frame_type_t following, int8_t *out,
                          size_t symbol_count);
int m17_preamble_validate(const int8_t *sym, size_t symbol_count,
                          m17_frame_type_t following);

/* End-of-transmission marker: 192 symbols = 24 repetitions of 0x555D. */
void m17_eot_generate(int8_t out[M17_EOT_SYMBOLS]);
bool m17_eot_validate(const int8_t sym[M17_EOT_SYMBOLS]);

/* Dibit/symbol mapping: 00->+1, 01->+3, 10->-1, 11->-3.
 * m17_symbol_to_dibit returns 0xFF for an invalid symbol. */
int8_t m17_dibit_to_symbol(uint8_t dibit);
uint8_t m17_symbol_to_dibit(int8_t symbol);

/* 384-bit frame (48 bytes, sync included) <-> 192 hard symbols. */
void m17_frame_to_symbols(const uint8_t frame[M17_FRAME_BYTES],
                          int8_t sym[M17_FRAME_SYMBOLS]);
int m17_frame_from_symbols(const int8_t sym[M17_FRAME_SYMBOLS],
                           uint8_t frame[M17_FRAME_BYTES]);

/* Unpacked bit helpers (one bit per byte, MSB first).  bits_to_bytes zero
 * pads the final partial byte. */
void m17_bytes_to_bits(const uint8_t *bytes, size_t nbytes, uint8_t *bits);
void m17_bits_to_bytes(const uint8_t *bits, size_t nbits, uint8_t *bytes);

/* ------------------------------------------------------------------------- */
/* CRC-16: poly 0x5935, init 0xFFFF, MSB-first, no reflection                  */
/* ------------------------------------------------------------------------- */

uint16_t m17_crc16_update(uint16_t crc, uint8_t byte);
uint16_t m17_crc16(const uint8_t *data, size_t len);
/* Validates a full 30-byte LSF (CRC residue over all 30 bytes is zero). */
bool m17_lsf_crc_residue_ok(const uint8_t raw[M17_LSF_BYTES]);

/* ------------------------------------------------------------------------- */
/* FEC primitives                                                             */
/* ------------------------------------------------------------------------- */

/* Convolutional encoder, K=5, rate 1/2, G1=1+D^3+D^4, G2=1+D+D^2+D^4.
 * Appends four zero tail bits, so output has 2*(in_len+4) bits. */
void m17_conv_encode(const uint8_t *in_bits, size_t in_len, uint8_t *out_bits);

/* Hard-decision Viterbi decoder with erasures.
 * in_bits[i]: 0/1 hard bit, negative = erasure (depunctured position).
 * in_len must be even (2*bits_per_step).  Decodes with zero start state and
 * forces zero end state (tail bits zero).  out_bits receives in_len/2 bits
 * including the four tail bits.  metric_out is optional (path metric =
 * number of hard-decision mismatches; erasures cost zero). */
int m17_viterbi_decode(const int8_t *in_bits, size_t in_len, uint8_t *out_bits,
                       size_t out_cap, size_t *out_len, uint32_t *metric_out);

/* Puncturing / depuncturing.  Depuncture marks dropped positions as -1. */
void m17_puncture_p1(const uint8_t in_bits[M17_LSF_CODED_BITS],
                     uint8_t out_bits[M17_LSF_PUNCTURED_BITS]);
void m17_depuncture_p1(const uint8_t in_bits[M17_LSF_PUNCTURED_BITS],
                       int8_t out_bits[M17_LSF_CODED_BITS]);
void m17_puncture_p2(const uint8_t in_bits[M17_STREAM_CODED_BITS],
                     uint8_t out_bits[M17_STREAM_PUNCTURED_BITS]);
void m17_depuncture_p2(const uint8_t in_bits[M17_STREAM_PUNCTURED_BITS],
                       int8_t out_bits[M17_STREAM_CODED_BITS]);

/* QPP interleaver: pi(x) = (45x + 92x^2) mod 368, out[pi(x)] = in[x]. */
size_t m17_interleave_index(size_t input_index);
void m17_interleave(const uint8_t in_bits[M17_PAYLOAD_BITS],
                    uint8_t out_bits[M17_PAYLOAD_BITS]);
void m17_deinterleave(const uint8_t in_bits[M17_PAYLOAD_BITS],
                      uint8_t out_bits[M17_PAYLOAD_BITS]);

/* 368-bit payload randomizer (XOR with the 46-byte sequence).  In-place use
 * (in_bits == out_bits) is allowed.  Randomize and derandomize are identical. */
uint8_t m17_randomizer_byte(size_t index);
void m17_randomize_bits(const uint8_t in_bits[M17_PAYLOAD_BITS],
                        uint8_t out_bits[M17_PAYLOAD_BITS]);
void m17_derandomize_bits(const uint8_t in_bits[M17_PAYLOAD_BITS],
                          uint8_t out_bits[M17_PAYLOAD_BITS]);

/* ------------------------------------------------------------------------- */
/* Extended Golay(24,12)                                                      */
/* ------------------------------------------------------------------------- */

/* data12 and codeword24 are plain integers in transmission bit order:
 * data bit 11 is sent first; codeword bit 23 is sent first. */
uint32_t m17_golay_encode(uint32_t data12);
int m17_golay_decode(uint32_t codeword24, uint32_t *data12,
                     uint8_t *corrections);

/* ------------------------------------------------------------------------- */
/* Address encoding (M17 base-40 alphabet)                                    */
/* ------------------------------------------------------------------------- */

/* m17_address_encode accepts callsigns up to 9 chars, "@ALL" (any case) and
 * "#name" (up to 8 chars after '#').  Lowercase is accepted and uppercased.
 * m17_address_decode writes at most 9 chars + NUL into out[10]; it returns
 * M17_ERR_RESERVED_TYPE for reserved/extended addresses it cannot render and
 * still writes an empty string. */
int m17_address_encode(const char *text, uint8_t out[6]);
int m17_address_decode(const uint8_t addr[6], char out[10]);

/* ------------------------------------------------------------------------- */
/* LSF                                                                        */
/* ------------------------------------------------------------------------- */

typedef enum {
    M17_DATA_RESERVED = 0,
    M17_DATA_DATA = 1,
    M17_DATA_VOICE = 2,
    M17_DATA_VOICE_DATA = 3
} m17_data_type_t;

typedef enum {
    M17_ENC_NONE = 0,
    M17_ENC_SCRAMBLER = 1,
    M17_ENC_AES = 2,
    M17_ENC_RESERVED = 3
} m17_enc_type_t;

typedef enum {
    M17_META_TEXT = 0,
    M17_META_GNSS = 1,
    M17_META_EXT_CALLSIGN = 2,
    M17_META_RESERVED = 3
} m17_meta_type_t;

typedef struct {
    bool stream_mode;      /* TYPE bit 0: 1 = Stream, 0 = Packet */
    uint8_t data_type;     /* TYPE bits 2..1 */
    uint8_t enc_type;      /* TYPE bits 4..3 */
    uint8_t enc_subtype;   /* TYPE bits 6..5 (key length or META type) */
    uint8_t meta_type;     /* = enc_subtype when enc_type == NONE */
    uint8_t can;           /* TYPE bits 10..7, Channel Access Number 0..15 */
    bool signed_stream;    /* TYPE bit 11 */
    uint8_t reserved_bits; /* TYPE bits 15..12, ignored by receiver */
    uint16_t raw;
} m17_type_t;

void m17_type_decode(uint16_t raw, m17_type_t *out);
uint16_t m17_type_encode(const m17_type_t *in);

typedef struct {
    uint8_t dst[6];
    uint8_t src[6];
    uint16_t type;
    uint8_t meta[14];
    uint16_t crc; /* filled by parse; ignored/recomputed by encode */
} m17_lsf_t;

/* Encode/parse a 30-byte raw LSF.  parse fills out even on CRC failure (for
 * diagnostics) but returns M17_ERR_CRC. */
int m17_lsf_encode(const m17_lsf_t *lsf, uint8_t raw[M17_LSF_BYTES]);
int m17_lsf_parse(const uint8_t raw[M17_LSF_BYTES], m17_lsf_t *out);

/* Policy check for the receive-first Stream engine.  Returns M17_OK only for
 * an unencrypted, unsigned Stream LSF with a defined Data Type (Data, Voice,
 * Voice+Data).  Reserved META type and reserved TYPE bits are ignored, as
 * required by the specification.  All other cases return a specific error. */
int m17_lsf_check_stream(const m17_lsf_t *lsf, m17_type_t *type_out);

/* Build the complete 384-bit LSF frame (sync 0x55F7 + FEC + randomizer).
 * _raw encodes the 30 bytes as given, without recomputing the CRC (used to
 * construct negative tests and pre-CRC frames). */
int m17_lsf_frame_encode(const m17_lsf_t *lsf,
                         uint8_t frame[M17_FRAME_BYTES]);
int m17_lsf_frame_encode_raw(const uint8_t raw[M17_LSF_BYTES],
                             uint8_t frame[M17_FRAME_BYTES]);
int m17_lsf_frame_decode(const uint8_t frame[M17_FRAME_BYTES],
                         m17_lsf_t *out);
int m17_lsf_frame_decode_stream(const uint8_t frame[M17_FRAME_BYTES],
                                m17_lsf_t *out, m17_type_t *type_out);

/* ------------------------------------------------------------------------- */
/* Stream frame LICH and contents                                             */
/* ------------------------------------------------------------------------- */

/* Pack 40-bit LSF chunk (bytes 5*cnt..5*cnt+4) and LICH_CNT into 6 bytes. */
int m17_lich_pack(const uint8_t raw_lsf[M17_LSF_BYTES], uint8_t lich_cnt,
                  uint8_t lich[M17_LICH_BYTES]);
/* Get LICH_CNT from the top three bits of lich[5]. */
uint8_t m17_lich_cnt(const uint8_t lich[M17_LICH_BYTES]);

/* Encode/decode the 48 LICH bits as four MSB-first Golay(24,12) codewords.
 * Decode returns M17_ERR_GOLAY if any of the four words is uncorrectable. */
void m17_lich_encode_bits(const uint8_t lich[M17_LICH_BYTES],
                          uint8_t out_bits[M17_LICH_CODED_BITS]);
int m17_lich_decode_bits(const uint8_t in_bits[M17_LICH_CODED_BITS],
                         uint8_t lich[M17_LICH_BYTES],
                         uint8_t errors_out[4]);

/* Stream contents: 16-bit FN + 128-bit payload -> convolution -> P2.
 * Decode returns M17_ERR_FEC or M17_ERR_ARG on failure. */
void m17_stream_contents_encode(uint16_t fn,
                                const uint8_t payload[M17_STREAM_PAYLOAD_BYTES],
                                uint8_t out_type3[M17_STREAM_PUNCTURED_BITS]);
int m17_stream_contents_decode(
    const uint8_t in_type3[M17_STREAM_PUNCTURED_BITS], uint16_t *fn,
    uint8_t payload[M17_STREAM_PAYLOAD_BYTES]);

/* Build/decode a complete 384-bit Stream frame (sync 0xFF5D). */
int m17_stream_frame_encode(
    const uint8_t raw_lsf[M17_LSF_BYTES], uint8_t lich_cnt, uint16_t fn,
    const uint8_t payload[M17_STREAM_PAYLOAD_BYTES],
    uint8_t frame[M17_FRAME_BYTES]);
int m17_stream_frame_encode_lsf(
    const m17_lsf_t *lsf, uint8_t lich_cnt, uint16_t fn,
    const uint8_t payload[M17_STREAM_PAYLOAD_BYTES],
    uint8_t frame[M17_FRAME_BYTES]);

typedef struct {
    m17_frame_type_t frame_type; /* M17_FRAME_STREAM */
    uint8_t lich[M17_LICH_BYTES];
    uint8_t lich_chunk[5]; /* first 40 bits of lich = LSF chunk */
    uint8_t lich_cnt;      /* 0..5, or 6/7 if malformed */
    uint8_t lich_reserved; /* low 5 bits of lich[5], ignored */
    uint8_t lich_errors[4]; /* corrected bits per Golay codeword */
    uint8_t lich_errors_total;
    uint16_t fn;           /* raw 16-bit Frame Number, bit 15 = end flag */
    uint16_t seq;          /* fn & 0x7FFF */
    bool end_of_stream;    /* bit 15 of FN */
    uint8_t payload[M17_STREAM_PAYLOAD_BYTES]; /* 128 bits, MSB-first */
} m17_stream_frame_t;

/* Decode one Stream frame.  Rejects wrong sync, uncorrectable Golay (any of
 * the four LICH words) and stream FEC failure.  On M17_ERR_GOLAY the partial
 * LICH/error fields are filled for diagnostics and payload is zeroed. */
int m17_stream_frame_decode(const uint8_t frame[M17_FRAME_BYTES],
                            m17_stream_frame_t *out);

/* ------------------------------------------------------------------------- */
/* Late entry: rebuild the LSF from six 40-bit LICH chunks                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t chunks[6][5];
    uint8_t have_mask; /* bit n set when chunk n has been received */
    bool have_all;     /* all six chunk slots have been seen */
    bool crc_ok;       /* concatenated LSF passed CRC */
    bool ready;        /* have_all && crc_ok; lsf is valid */
    uint16_t crc_calc; /* CRC computed over first 28 bytes of assembled LSF */
    m17_lsf_t lsf;
} m17_late_entry_t;

void m17_late_entry_init(m17_late_entry_t *le);
/* Feed a decoded 6-byte LICH.  Returns M17_OK when the chunk was accepted
 * (check le->ready for completion), M17_ERR_CRC when all six chunks are
 * present but the rebuilt LSF fails CRC, or M17_ERR_ARG for LICH_CNT > 5. */
int m17_late_entry_push(m17_late_entry_t *le,
                        const uint8_t lich[M17_LICH_BYTES]);
int m17_late_entry_push_chunk(m17_late_entry_t *le, uint8_t lich_cnt,
                              const uint8_t chunk[5]);

/* ------------------------------------------------------------------------- */
/* Stream receive session: LSF/first-frame policy, late entry, FN and timeout */
/* ------------------------------------------------------------------------- */

typedef struct {
    bool active;             /* deliverable stream in progress */
    bool have_lsf;           /* lsf is filled (direct or late-entry) */
    bool lsf_supported;      /* lsf check returned M17_OK */
    bool lsf_from_late_entry;
    int lsf_status;          /* M17_OK or m17_lsf_check_stream error */
    m17_lsf_t lsf;
    m17_type_t type;
    m17_late_entry_t late;
    bool have_last_seq;
    uint16_t last_seq;
    uint8_t missed_periods;  /* consecutive frame periods without a frame */
    uint32_t frames_received; /* Stream sync bursts seen */
    uint32_t frames_decoded;  /* frames that passed LICH/FEC */
    uint32_t frames_delivered; /* frames whose payload was released */
} m17_stream_rx_t;

typedef struct {
    bool sync_seen;          /* a Stream sync burst was present */
    bool frame_decoded;      /* Golay + Viterbi decode succeeded */
    bool payload_valid;      /* safe to consume payload (unencrypted, LSF ok) */
    bool lsf_known;          /* a validated LSF is available */
    bool lsf_supported;      /* that LSF passed m17_lsf_check_stream */
    bool lsf_from_late_entry;
    bool end_of_stream;
    bool gap_detected;
    uint16_t missed_frames;  /* FN gap before this frame (0..0x7FFE) */
    uint16_t fn;
    uint16_t seq;
    uint16_t lich_cnt;
    uint8_t lich[M17_LICH_BYTES];
    uint8_t payload[M17_STREAM_PAYLOAD_BYTES];
    uint8_t lich_errors_total;
    int status;              /* M17_OK when payload_valid, else reason */
} m17_stream_event_t;

void m17_stream_rx_init(m17_stream_rx_t *rx);

/* Install an LSF decoded from an LSF frame.  The LSF is stored even when
 * unsupported (so the UI may display it), but no payload will be released.
 * Returns M17_OK, or the m17_lsf_check_stream error. */
int m17_stream_rx_set_lsf(m17_stream_rx_t *rx, const m17_lsf_t *lsf);

/* Feed one candidate Stream frame (sync must be 0xFF5D).  Wrong sync is not
 * counted as a received frame.  A frame with a valid Stream sync counts as
 * received for timeout purposes even when its contents fail to decode. */
int m17_stream_rx_frame(m17_stream_rx_t *rx, const uint8_t frame[M17_FRAME_BYTES],
                        m17_stream_event_t *ev);

/* Report one missing 40 ms frame period.  The stream ends after six
 * consecutive missed periods since the last received Stream frame.  Returns
 * M17_ERR_TIMEOUT on the period that times out, otherwise M17_OK. */
int m17_stream_rx_lost(m17_stream_rx_t *rx);

/* Drop any stream state (e.g. on retune). */
void m17_stream_rx_reset(m17_stream_rx_t *rx);

/* ------------------------------------------------------------------------- */
/* Transmit transmission builder (protocol bits/symbols only, no RF/audio)    */
/* ------------------------------------------------------------------------- */

/* Default LSF preamble length in symbols (>= M17_PREAMBLE_MIN_SYMBOLS). */
#define M17_TX_DEFAULT_PREAMBLE_SYMBOLS 192u

/* Complete M17 Stream Mode transmission description.  The builder is a
 * deterministic protocol bit/symbol generator for host tests and future pack
 * use; it performs no audio, vocoder, RF modulation, PTT or hardware control.
 *
 * Layout produced:
 *   LSF preamble (+3,-3 alternating, preamble_symbols symbols)
 *   + one 384-bit LSF frame (sync 0x55F7, CRC computed from lsf fields)
 *   + frame_count 384-bit Stream frames (sync 0xFF5D, payloads[i] 16 bytes,
 *     FN = start_seq + i modulo 0x8000 with bit 15 set on the final frame
 *     when end_of_stream is true, LICH_CNT = i modulo 6)
 *   + 192-symbol EoT (24 repetitions of 0x555D).
 *
 * The LSF must be a supported unencrypted unsigned Stream LSF as checked by
 * m17_lsf_check_stream(); other LSFs return the corresponding policy error. */
typedef struct {
    const m17_lsf_t *lsf;        /* caller-owned LSF fields */
    const uint8_t *payloads;     /* frame_count * 16-byte raw stream payloads */
    size_t frame_count;          /* must be >= 1 */
    uint16_t start_seq;          /* 15-bit initial FN sequence, 0..0x7FFF */
    bool end_of_stream;          /* set FN bit 15 on the final Stream frame */
    size_t preamble_symbols;     /* 0 = default 192; else even and >= 192 */
} m17_tx_config_t;

/* Sizes in symbols / packed bytes for a configuration.  These validate only
 * cfg, frame_count and preamble_symbols (plus the 4-symbol byte alignment for
 * m17_tx_byte_count) and return M17_OK, M17_ERR_ARG or M17_ERR_RANGE. */
int m17_tx_symbol_count(const m17_tx_config_t *cfg, size_t *out_symbols);
int m17_tx_byte_count(const m17_tx_config_t *cfg, size_t *out_bytes);

/* Build the full transmission as hard symbols (+3,+1,-1,-3).  out_symbols
 * needs m17_tx_symbol_count() entries.  M17_ERR_RANGE is returned when
 * out_cap is too small.  out_len is optional. */
int m17_tx_build_symbols(const m17_tx_config_t *cfg, int8_t *out_symbols,
                         size_t out_cap, size_t *out_len);

/* Build the same transmission as packed big-endian bytes: preamble bytes
 * (0x77 per 4 symbols; requires preamble_symbols % 4 == 0) + 48-byte LSF
 * frame + frame_count * 48-byte Stream frames + 48-byte EoT (0x55 0x5D x24).
 * out_bytes needs m17_tx_byte_count() entries. */
int m17_tx_build_bytes(const m17_tx_config_t *cfg, uint8_t *out_bytes,
                       size_t out_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* RADIOFOUNDRY_M17_H */

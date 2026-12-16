/* SPDX-License-Identifier: MIT */
/*
 * ysf.h - Clean-room receive-first Yaesu System Fusion (YSF / C4FM) engine.
 *
 * Original MIT implementation written from:
 *   - Yaesu Musen Co., Ltd., "Amateur Radio Digital Standards", v1.02
 *     (2015-07-29), referred to as [YDS] below.
 *   - RadioFoundry docs/spec/clean-room/ysf.md.
 *
 * No third-party digital-voice implementation was consulted.  This module
 * contains no AMBE/AMBE+2 codec, tables, or binaries: it stops at the 49-bit
 * half-rate and 88-bit full-rate voice payload boundary.
 *
 * All bit vectors passed to this API are "unpacked": one bit per uint8_t,
 * value 0 or 1, in transmission order (first transmitted bit at index 0).
 * Multi-bit fields are MSB-first, matching the serial bit order of [YDS].
 *
 * Portable C99.  No heap allocation, no floating point, no global state.
 * Caller supplies all buffers.  Budget about 3 KiB of stack for the deepest
 * parser path (ysf_frame_parse_dibits -> type-1 parse -> DCH360 decode ->
 * Viterbi traceback); ysf_frame_t itself is about 2.7 KiB.
 */
#ifndef YSF_H
#define YSF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Physical-layer and frame constants [YDS 3.1-3.2, 4.1, 4.2.1(3)]           */
/* ------------------------------------------------------------------------- */

#define YSF_SYMBOL_RATE_HZ      4800u   /* symbols/s */
#define YSF_BIT_RATE_BPS        9600u   /* 2 bits per symbol */
#define YSF_FRAME_MS            100u    /* frame duration */
#define YSF_FRAME_SYMBOLS       480u    /* 480 symbols = 960 bits */
#define YSF_FRAME_BITS          960u
#define YSF_FS_BITS             40u     /* 20 symbols */
#define YSF_FS_VALUE            0xD471C9634DULL
#define YSF_FICH_BITS           200u
#define YSF_FICH_DIBITS         100u
#define YSF_PAYLOAD_BITS        720u

/*
 * C4FM symbol mapping [YDS Table 3-1] for reference (not used by this
 * protocol engine, which starts at hard-decision dibits):
 *   dibit 00 -> +1 (+900 Hz wide / +450 Hz narrow)
 *   dibit 01 -> +3 (+2700 Hz / +1350 Hz)
 *   dibit 10 -> -1 (-900 Hz / -450 Hz)
 *   dibit 11 -> -3 (-2700 Hz / -1350 Hz)
 */

/* ------------------------------------------------------------------------- */
/* FEC / coding constants [YDS 4.5, Appendices A and B]                       */
/* ------------------------------------------------------------------------- */

#define YSF_CRC16_POLY          0x1021u /* x^16 + x^12 + x^5 + 1, MSB-first */
#define YSF_CRC16_INIT          0x0000u
#define YSF_CRC16_XOROUT        0xFFFFu /* all register bits inverted at end */

#define YSF_GOLAY_DATA_BITS     12u
#define YSF_GOLAY_CODE_BITS     24u

#define YSF_CONV_K              5u
/*
 * Generators from [YDS Appendix B]:
 *   G1 = x^4 + x^3 + 1      -> 0b11001 = 0x19 (bit k = tap at delay k)
 *   G2 = x^4 + x^2 + x + 1  -> 0b10111 = 0x17
 * Note: 0x13 would be x^4 + x + 1 and is NOT the documented G1; [YDS]
 * Figure B-1 and the in-tree clean-room spec both give x^4 + x^3 + 1.
 * These masks apply to the 5-bit window sr = (u_t << 0) | (u_{t-1} << 1)
 * | (u_{t-2} << 2) | (u_{t-3} << 3) | (u_{t-4} << 4).
 */
#define YSF_CONV_POLY_G1        0x19u
#define YSF_CONV_POLY_G2        0x17u
#define YSF_VITERBI_MAX_INPUT_BITS 180u /* 360 coded bits; covers DCH360 */

#define YSF_FICH_INFO_BITS      32u
#define YSF_FICH_CRC_BITS       16u
#define YSF_FICH_GOLAY_BITS     96u
#define YSF_FICH_TAIL_BITS      4u
#define YSF_FICH_CONV_INPUT_BITS 100u

#define YSF_DCH360_DATA_BITS    160u
#define YSF_DCH360_CODED_BITS   360u
#define YSF_DCH360_DIBITS       180u
#define YSF_DCH200_DATA_BITS    80u
#define YSF_DCH200_CODED_BITS   200u
#define YSF_DCH200_DIBITS       100u

#define YSF_DCH_SUBBLOCK_BITS   72u  /* DCH(0..4) per frame */
#define YSF_DCH2_SUBBLOCK_BITS  40u  /* type-2 DCH(0..4) per frame */

#define YSF_HALFRATE_VOICE_BITS 49u  /* AMBE+2 Enhanced Half-Rate payload */
#define YSF_VCH_HALFRATE_BITS   72u  /* 49 voice + 23 FEC, V/D type 1 */
#define YSF_HALFRATE_FEC_BITS   (YSF_VCH_HALFRATE_BITS - YSF_HALFRATE_VOICE_BITS)
#define YSF_VECH_TYPE2_BITS     32u  /* type-2 VeCH(0..4) */
#define YSF_TYPE2_PROTECTED_BITS 104u
#define YSF_FULLRATE_VOICE_BITS 88u  /* AMBE+2 Enhanced Full-Rate payload */
#define YSF_VCH_FULLRATE_BITS   144u /* 88 voice + 56 FEC, Voice FR */
#define YSF_FULLRATE_FEC_BITS   (YSF_VCH_FULLRATE_BITS - YSF_FULLRATE_VOICE_BITS)

#define YSF_MAX_DCH_UNITS       2u
#define YSF_MAX_VOICE_BLOCKS    5u
#define YSF_CSD_CALL_BYTES      10u  /* 80-bit callsign field */
#define YSF_CSD_REM_BYTES       5u   /* 40-bit remark/ID field */

/* FICH field values [YDS Table 4-1] */
#define YSF_FI_HEADER           0u   /* 00 HC */
#define YSF_FI_COMM             1u   /* 01 CC */
#define YSF_FI_TERMINATOR       2u   /* 10 TC */
#define YSF_FI_TEST             3u   /* 11 Test Channel */

#define YSF_DT_VD_TYPE1         0u   /* 00 V/D mode type 1 (DN) */
#define YSF_DT_DATA_FR          1u   /* 01 Data FR mode */
#define YSF_DT_VD_TYPE2         2u   /* 10 V/D mode type 2 (DN) */
#define YSF_DT_VOICE_FR         3u   /* 11 Voice FR mode (VW) */

#define YSF_CS_ASSIGN_123       2u   /* 10: assign callsigns 1, 2 and 3 */

/* Callsign-data group bits in ysf_callsigns_t.valid_mask */
#define YSF_CSD_MASK_CSD1       0x01u /* dest + src */
#define YSF_CSD_MASK_CSD2       0x02u /* downlink + uplink */
#define YSF_CSD_MASK_CSD3       0x04u /* rem1..rem4 */

/* ------------------------------------------------------------------------- */
/* Status codes                                                               */
/* ------------------------------------------------------------------------- */

typedef enum {
    YSF_OK                    =  0,
    YSF_ERR_ARG               = -1,
    YSF_ERR_SYNC              = -2, /* frame sync word mismatch */
    YSF_ERR_UNCORRECTABLE     = -3, /* Golay word had >3 errors */
    YSF_ERR_FICH_CRC          = -4, /* FICH CRC-16 mismatch */
    YSF_ERR_DCH_CRC           = -5, /* DCH CRC-16 mismatch (unit level) */
    YSF_ERR_FIXED_BIT         = -6, /* type-2 voice fixed zero bit was 1 */
    YSF_ERR_UNSUPPORTED       = -7
} ysf_status_t;

/* ------------------------------------------------------------------------- */
/* Decoded FICH                                                               */
/* ------------------------------------------------------------------------- */

/*
 * FICH field structure [YDS Figure 4-9, Table 4-1].
 * All fields are right-aligned unsigned values of the documented width.
 *   fi  2  Frame Information: 00 HC, 01 CC, 10 TC, 11 Test Channel
 *   cs  2  Type of Callsign: 10 assigns callsigns 1,2,3
 *   cm  2  Call Mode: 00 Group/CQ, 01 Radio ID, 11 Individual
 *   bn  2  Block Number
 *   bt  2  Block Total
 *   fn  3  Frame Number
 *   ft  3  Frame Total
 *   rsv 1  Reserved
 *   dev 1  Deviation: 0 wide, 1 narrow
 *   mr  3  Message Routing: 000 direct, 001 downlink idle,
 *                          010 downlink busy, others reserved
 *   voip 1 VoIP path: 0 local/simplex, 1 via Internet
 *   dt  2  Data Type: 00 V/D type 1, 01 Data FR, 10 V/D type 2,
 *                     11 Voice FR
 *   sql 1  SQL type: 0 SQL code enabled, 1 SQL code disabled
 *   sc  7  Squelch code: 0 no value, 1..126 code, 127 break-out
 */
typedef struct {
    uint8_t fi;
    uint8_t cs;
    uint8_t cm;
    uint8_t bn;
    uint8_t bt;
    uint8_t fn;
    uint8_t ft;
    uint8_t rsv;
    uint8_t dev;
    uint8_t mr;
    uint8_t voip;
    uint8_t dt;
    uint8_t sql;
    uint8_t sc;
} ysf_fich_fields_t;

typedef struct {
    uint8_t info[YSF_FICH_INFO_BITS]; /* unpacked info bits, info[0] = bit 31 */
    ysf_fich_fields_t fields;
    uint16_t crc_rx;      /* received CRC bits as a 16-bit MSB-first value */
    uint16_t crc_calc;    /* CRC recomputed over info[] */
    uint8_t crc_ok;       /* 1 when crc_rx == crc_calc */
    uint8_t golay_ok;     /* 1 when all four Golay words decoded */
    uint8_t golay_errors; /* total bits corrected by the four Golay decoders */
    uint8_t conv_metric;  /* Viterbi path metric (0..200 coded-bit differences) */
} ysf_fich_t;

/* ------------------------------------------------------------------------- */
/* Callsigns and decoded frame                                                */
/* ------------------------------------------------------------------------- */

/*
 * Callsign fields hold raw bytes extracted MSB-first from the 80-bit / 40-bit
 * DCH areas.  They are normally space-padded ASCII (0x20).  In Call Mode
 * CM=01 (Radio ID mode) the 10-byte dest area carries a 5-byte destination
 * radio ID followed by a 5-byte source radio ID [YDS Table 4-2].
 */
typedef struct {
    uint8_t valid_mask; /* YSF_CSD_MASK_* bits populated by this frame */
    uint8_t dest[YSF_CSD_CALL_BYTES];
    uint8_t src[YSF_CSD_CALL_BYTES];
    uint8_t downlink[YSF_CSD_CALL_BYTES];
    uint8_t uplink[YSF_CSD_CALL_BYTES];
    uint8_t rem[4][YSF_CSD_REM_BYTES]; /* rem1..rem4 (CSD3) */
} ysf_callsigns_t;

typedef enum {
    YSF_FRAME_UNKNOWN = 0,        /* FI=11 Test Channel or other */
    YSF_FRAME_HC,                 /* FI=00 Header */
    YSF_FRAME_TC,                 /* FI=10 Terminator */
    YSF_FRAME_CC_TYPE1,           /* FI=01, DT=00: DCH(72)+VCH(72) x5 */
    YSF_FRAME_CC_TYPE2,           /* FI=01, DT=10: DCH(40)+VCH(72)+VeCH(32) x5 */
    YSF_FRAME_CC_DATA_FR,         /* FI=01, DT=01: DCH-1(72)+DCH-2(72) x5 */
    YSF_FRAME_CC_VOICE_FR,        /* FI=01, DT=11: VCH(144) x5 */
    YSF_FRAME_CC_VOICE_FR_SUBHDR  /* FI=01, DT=11, FT=1, FN=0: CC0 sub-header */
} ysf_frame_kind_t;

/*
 * Parsed frame.  Raw air bits are kept in payload[]; FEC-decoded data and
 * voice payloads are exposed per unit/block.  Voice payload buffers are
 * unpacked bits in transmission order.
 */
typedef struct {
    ysf_fich_t fich;
    ysf_frame_kind_t kind;

    uint8_t payload[YSF_PAYLOAD_BITS]; /* raw 720 payload bits (unpacked) */

    /* DCH results.  For type 2 there is one 200-bit unit carrying 80 data
     * bits; for all other DCH-bearing frames each 360-bit unit carries 160. */
    uint8_t dch_units;       /* 0, 1 or 2 decoded units */
    uint8_t dch_data_bits;   /* 160 or 80 (0 if dch_units == 0) */
    uint8_t dch_ok[YSF_MAX_DCH_UNITS]; /* 1 = DCH CRC ok (0 if failed) */
    uint8_t dch_data[YSF_MAX_DCH_UNITS][YSF_DCH360_DATA_BITS];

    ysf_callsigns_t cs;

    /* Voice results */
    uint8_t voice_blocks; /* 0..5 (2 for the Voice FR sub-header) */
    uint8_t voice_vch[YSF_MAX_VOICE_BLOCKS][YSF_VCH_FULLRATE_BITS];
    uint8_t voice_vech[YSF_MAX_VOICE_BLOCKS][YSF_VECH_TYPE2_BITS];
    uint8_t voice_halfrate[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_VOICE_BITS];
    uint8_t voice_fullrate[YSF_MAX_VOICE_BLOCKS][YSF_FULLRATE_VOICE_BITS];
    uint8_t voice_ok[YSF_MAX_VOICE_BLOCKS];       /* type 2: fixed bit was 0 */
    uint8_t voice_mismatch[YSF_MAX_VOICE_BLOCKS]; /* type 2: non-unanimous triplets */
} ysf_frame_t;

/* ------------------------------------------------------------------------- */
/* API: utilities                                                             */
/* ------------------------------------------------------------------------- */

const char *ysf_status_str(ysf_status_t st);
const char *ysf_frame_kind_str(ysf_frame_kind_t kind);

/* FS helpers */
void ysf_fs_to_bits(uint8_t fs_bits[YSF_FS_BITS]);
unsigned ysf_fs_bit_errors(const uint8_t fs_bits[YSF_FS_BITS]);

/* Bit / dibit packing helpers.  Bit i of a packed buffer is (packed[i/8] >>
 * (7 - i%8)) & 1.  Dibits are packed four per byte with the first dibit in
 * bits 7:6 (the RT-4D HF6853 calibration RX symbol order). */
void ysf_bits_to_dibits(const uint8_t *bits, size_t ndibits, uint8_t *dibits);
void ysf_dibits_to_bits(const uint8_t *dibits, size_t ndibits, uint8_t *bits);
void ysf_dibits_pack(const uint8_t *dibits, size_t ndibits, uint8_t *packed);
void ysf_dibits_unpack(const uint8_t *packed, size_t ndibits, uint8_t *dibits);
void ysf_bits_pack(const uint8_t *bits, size_t nbits, uint8_t *packed);
void ysf_bits_unpack(const uint8_t *packed, size_t nbits, uint8_t *bits);
void ysf_bits_to_bytes(const uint8_t *bits, size_t nbytes, uint8_t *bytes);
void ysf_bytes_to_bits(const uint8_t *bytes, size_t nbytes, uint8_t *bits);

/* Convert a fixed raw callsign/remark byte field to a NUL-terminated string.
 * Non-printable bytes become '?'; trailing spaces are trimmed. */
void ysf_field_to_cstr(const uint8_t *raw, size_t len, char *out);

/* ------------------------------------------------------------------------- */
/* API: FEC primitives                                                        */
/* ------------------------------------------------------------------------- */

/* CRC-16, polynomial 0x1021, init 0, final inversion (xorout 0xFFFF),
 * bits processed in transmission order.  This is the FICH/DCH CRC of [YDS
 * Figures 4-25/4-29]. */
uint16_t ysf_crc16_bits(const uint8_t *bits, size_t nbits);

void ysf_golay24_encode(const uint8_t data[YSF_GOLAY_DATA_BITS],
                        uint8_t codeword[YSF_GOLAY_CODE_BITS]);
/* Corrects up to 3 bit errors.  On uncorrectable input returns
 * YSF_ERR_UNCORRECTABLE and copies the 12 received data bits unchanged. */
ysf_status_t ysf_golay24_decode(const uint8_t codeword[YSF_GOLAY_CODE_BITS],
                                uint8_t data[YSF_GOLAY_DATA_BITS],
                                uint8_t *corrected_bits);

/* Rate-1/2 K=5 convolutional coder.  Caller appends the four zero tail bits
 * to in_bits when terminated coding is required.  Output has 2*n bits:
 * G1, G2, G1, G2, ... */
void ysf_conv_encode(const uint8_t *in_bits, size_t n_input_bits,
                     uint8_t *out_bits);

/* Hard-decision Viterbi decoder for the terminated code above (start and end
 * state 0).  n_coded_bits must be even and <= 2*YSF_VITERBI_MAX_INPUT_BITS.
 * out_bits receives n_coded_bits/2 bits.  path_metric may be NULL. */
ysf_status_t ysf_viterbi_decode(const uint8_t *coded_bits, size_t n_coded_bits,
                                uint8_t *out_bits, uint16_t *path_metric);

/* PN(9,5) whitening [YDS Figure 4-28], in place, register reloaded on every
 * call.  Same operation for whitening and de-whitening. */
void ysf_whiten_bits(uint8_t *bits, size_t nbits);

/* Rectangular block interleaver [YDS Figures 4-26, 4-30, 4-31, 4-32].
 * Input is written row-major into rows x cols; output is read column-major. */
void ysf_interleave(const uint8_t *in, uint8_t *out, size_t rows, size_t cols);
void ysf_deinterleave(const uint8_t *in, uint8_t *out, size_t rows, size_t cols);

/* ------------------------------------------------------------------------- */
/* API: FICH, DCH units, type-2 voice protection                              */
/* ------------------------------------------------------------------------- */

void ysf_fich_fields_pack(const ysf_fich_fields_t *fields,
                          uint8_t info[YSF_FICH_INFO_BITS]);
void ysf_fich_fields_unpack(const uint8_t info[YSF_FICH_INFO_BITS],
                            ysf_fich_fields_t *fields);

void ysf_fich_encode(const uint8_t info[YSF_FICH_INFO_BITS],
                     uint8_t out_bits[YSF_FICH_BITS]);
/* Decodes 200 FICH bits.  On YSF_ERR_UNCORRECTABLE or YSF_ERR_FICH_CRC,
 * out->crc_ok / golay_ok and best-effort fields are still populated. */
ysf_status_t ysf_fich_decode(const uint8_t in_bits[YSF_FICH_BITS],
                             ysf_fich_t *out);

/* 360-bit DCH unit: 160 data bits (HC/TC, V/D type 1 CC, Data FR CC). */
void ysf_dch360_encode(const uint8_t data[YSF_DCH360_DATA_BITS],
                       uint8_t out_bits[YSF_DCH360_CODED_BITS]);
ysf_status_t ysf_dch360_decode(const uint8_t in_bits[YSF_DCH360_CODED_BITS],
                               uint8_t data[YSF_DCH360_DATA_BITS]);

/* 200-bit DCH unit: 80 data bits (V/D type 2 CC). */
void ysf_dch200_encode(const uint8_t data[YSF_DCH200_DATA_BITS],
                       uint8_t out_bits[YSF_DCH200_CODED_BITS]);
ysf_status_t ysf_dch200_decode(const uint8_t in_bits[YSF_DCH200_CODED_BITS],
                               uint8_t data[YSF_DCH200_DATA_BITS]);

/* V/D type 2 VCH(72)+VeCH(32) protection [YDS 4.5(3), Figure 4-32].
 * On YSF_ERR_FIXED_BIT the 49 voice bits are still returned (best effort). */
void ysf_voice_type2_encode(const uint8_t voice49[YSF_HALFRATE_VOICE_BITS],
                            uint8_t vch72[YSF_VCH_HALFRATE_BITS],
                            uint8_t vech32[YSF_VECH_TYPE2_BITS]);
ysf_status_t ysf_voice_type2_decode(const uint8_t vch72[YSF_VCH_HALFRATE_BITS],
                                    const uint8_t vech32[YSF_VECH_TYPE2_BITS],
                                    uint8_t voice49[YSF_HALFRATE_VOICE_BITS],
                                    uint8_t *mismatch_count);

/* ------------------------------------------------------------------------- */
/* API: frame builders (TX-side frame assembly, host use only)               */
/* ------------------------------------------------------------------------- */

/*
 * Assemble complete 960-bit frames (unpacked air bits, FS + FICH + payload)
 * from caller-provided payload fields using the same FEC encoders as the
 * receive path.  Use ysf_bits_to_dibits(out, YSF_FRAME_SYMBOLS, dibits) for
 * the 480-dibit form accepted by ysf_frame_parse_dibits().
 *
 * These helpers are protocol-frame assemblers only: they contain no codec,
 * audio, RF modulation, deviation shaping, or PTT hardware control.  Voice
 * inputs are opaque 49-bit / 88-bit payloads and (where applicable) the
 * caller-provided FEC bits.  Frame-type-specific FICH fields are forced
 * (FI, and DT for CC builders) so the produced frame parses as that kind.
 *
 * All return YSF_ERR_ARG on NULL arguments.  ysf_frame_build_cc_voice_fr()
 * also returns YSF_ERR_ARG for FN=0/FT=1, which the parser classifies as the
 * CC0 sub-header; use ysf_frame_build_cc_voice_fr_subhdr() for that frame.
 */

/* HC / TC: callsigns map to DCH-1 = CSD1 (dest+src), DCH-2 = CSD2
 * (downlink+uplink), each byte MSB-first into 80-bit fields. */
ysf_status_t ysf_frame_build_hc(uint8_t out_bits[YSF_FRAME_BITS],
                                const ysf_fich_fields_t *fields,
                                const ysf_callsigns_t *callsigns);
ysf_status_t ysf_frame_build_tc(uint8_t out_bits[YSF_FRAME_BITS],
                                const ysf_fich_fields_t *fields,
                                const ysf_callsigns_t *callsigns);

/* V/D type 1 CC: DCH(72)x5 + (49 voice + 23 FEC)x5. */
ysf_status_t ysf_frame_build_cc_type1(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t dch_data[YSF_DCH360_DATA_BITS],
    const uint8_t voice[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_VOICE_BITS],
    const uint8_t fec[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_FEC_BITS]);

/* V/D type 2 CC: DCH(40)x5 + VCH(72)+VeCH(32) x5 derived from 49 voice bits. */
ysf_status_t ysf_frame_build_cc_type2(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t dch_data[YSF_DCH200_DATA_BITS],
    const uint8_t voice[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_VOICE_BITS]);

/* Data FR CC: two 160-bit data units mapped to DCH-1/DCH-2 (FN-dependent). */
ysf_status_t ysf_frame_build_cc_data_fr(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t dch1_data[YSF_DCH360_DATA_BITS],
    const uint8_t dch2_data[YSF_DCH360_DATA_BITS]);

/* Voice FR CC: five VCH(144) = 88 voice + 56 FEC. */
ysf_status_t ysf_frame_build_cc_voice_fr(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t voice[YSF_MAX_VOICE_BLOCKS][YSF_FULLRATE_VOICE_BITS],
    const uint8_t fec[YSF_MAX_VOICE_BLOCKS][YSF_FULLRATE_FEC_BITS]);

/* Voice FR CC0 sub-header: forces FN=0/FT=1, DCH unit carries CSD3 bits,
 * 72-bit reserved field is zero-filled, two VCH(144) blocks follow. */
ysf_status_t ysf_frame_build_cc_voice_fr_subhdr(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t csd3_data[YSF_DCH360_DATA_BITS],
    const uint8_t voice[2][YSF_FULLRATE_VOICE_BITS],
    const uint8_t fec[2][YSF_FULLRATE_FEC_BITS]);

/* ------------------------------------------------------------------------- */
/* API: frame parser                                                          */
/* ------------------------------------------------------------------------- */

/* frame_bits: 960 unpacked bits (FS + FICH + payload).
 * Rejects wrong length/arguments (YSF_ERR_ARG), wrong FS (YSF_ERR_SYNC) and
 * invalid FICH (YSF_ERR_UNCORRECTABLE or YSF_ERR_FICH_CRC).
 * DCH CRC failures do not reject the frame; check dch_ok[] and voice_ok[]. */
ysf_status_t ysf_frame_parse(const uint8_t *frame_bits, size_t nbits,
                             ysf_frame_t *out);

/* Convenience wrapper for 480 hard-decision dibits (values 0..3), e.g. a
 * single 100 ms frame sliced from the C4FM demodulator. */
ysf_status_t ysf_frame_parse_dibits(const uint8_t *dibits, size_t nsymbols,
                                    ysf_frame_t *out);

#ifdef __cplusplus
}
#endif

#endif /* YSF_H */

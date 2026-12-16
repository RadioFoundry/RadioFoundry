/* SPDX-License-Identifier: MIT */
/*
 * ysf.c - Clean-room receive-first Yaesu System Fusion (YSF / C4FM) engine.
 *
 * Written from Yaesu Musen "Amateur Radio Digital Standards" v1.02 ([YDS])
 * and docs/spec/clean-room/ysf.md.  See README.md for the provenance notes
 * and for which details remain provisional pending off-air captures.
 */
#include "ysf.h"

#include <string.h>

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

static unsigned parity5(unsigned x)
{
    x &= 0x1Fu;
    x ^= x >> 4;
    x ^= x >> 2;
    x ^= x >> 1;
    return x & 1u;
}

static void copy_bits(uint8_t *dst, const uint8_t *src, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        dst[i] = (uint8_t)(src[i] & 1u);
    }
}

const char *ysf_status_str(ysf_status_t st)
{
    switch (st) {
    case YSF_OK:                return "OK";
    case YSF_ERR_ARG:           return "invalid argument";
    case YSF_ERR_SYNC:          return "frame sync mismatch";
    case YSF_ERR_UNCORRECTABLE: return "uncorrectable Golay word";
    case YSF_ERR_FICH_CRC:      return "FICH CRC mismatch";
    case YSF_ERR_DCH_CRC:       return "DCH CRC mismatch";
    case YSF_ERR_FIXED_BIT:     return "type-2 voice fixed bit not zero";
    case YSF_ERR_UNSUPPORTED:   return "unsupported";
    default:                    return "unknown status";
    }
}

const char *ysf_frame_kind_str(ysf_frame_kind_t kind)
{
    switch (kind) {
    case YSF_FRAME_UNKNOWN:             return "unknown";
    case YSF_FRAME_HC:                  return "HC";
    case YSF_FRAME_TC:                  return "TC";
    case YSF_FRAME_CC_TYPE1:            return "CC_V/D_TYPE1";
    case YSF_FRAME_CC_TYPE2:            return "CC_V/D_TYPE2";
    case YSF_FRAME_CC_DATA_FR:          return "CC_DATA_FR";
    case YSF_FRAME_CC_VOICE_FR:         return "CC_VOICE_FR";
    case YSF_FRAME_CC_VOICE_FR_SUBHDR:  return "CC_VOICE_FR_SUBHDR";
    default:                            return "unknown";
    }
}

/* ------------------------------------------------------------------------- */
/* Frame sync and bit/dibit packing                                           */
/* ------------------------------------------------------------------------- */

void ysf_fs_to_bits(uint8_t fs_bits[YSF_FS_BITS])
{
    size_t i;
    uint64_t v = (uint64_t)YSF_FS_VALUE;
    for (i = 0; i < YSF_FS_BITS; i++) {
        fs_bits[i] = (uint8_t)((v >> (YSF_FS_BITS - 1u - i)) & 1u);
    }
}

unsigned ysf_fs_bit_errors(const uint8_t fs_bits[YSF_FS_BITS])
{
    size_t i;
    unsigned errors = 0;
    uint64_t v = (uint64_t)YSF_FS_VALUE;
    for (i = 0; i < YSF_FS_BITS; i++) {
        unsigned expect = (unsigned)((v >> (YSF_FS_BITS - 1u - i)) & 1u);
        if ((unsigned)(fs_bits[i] & 1u) != expect) {
            errors++;
        }
    }
    return errors;
}

void ysf_bits_to_dibits(const uint8_t *bits, size_t ndibits, uint8_t *dibits)
{
    size_t i;
    for (i = 0; i < ndibits; i++) {
        dibits[i] = (uint8_t)(((bits[2u * i] & 1u) << 1) | (bits[2u * i + 1u] & 1u));
    }
}

void ysf_dibits_to_bits(const uint8_t *dibits, size_t ndibits, uint8_t *bits)
{
    size_t i;
    for (i = 0; i < ndibits; i++) {
        uint8_t d = (uint8_t)(dibits[i] & 3u);
        bits[2u * i] = (uint8_t)((d >> 1) & 1u);
        bits[2u * i + 1u] = (uint8_t)(d & 1u);
    }
}

void ysf_dibits_pack(const uint8_t *dibits, size_t ndibits, uint8_t *packed)
{
    size_t i;
    size_t nbytes = (ndibits + 3u) / 4u;
    for (i = 0; i < nbytes; i++) {
        uint8_t b = 0;
        size_t k;
        for (k = 0; k < 4u; k++) {
            size_t idx = 4u * i + k;
            uint8_t d = (idx < ndibits) ? (uint8_t)(dibits[idx] & 3u) : 0u;
            b = (uint8_t)(b | (unsigned)(d << (6u - 2u * k)));
        }
        packed[i] = b;
    }
}

void ysf_dibits_unpack(const uint8_t *packed, size_t ndibits, uint8_t *dibits)
{
    size_t i;
    for (i = 0; i < ndibits; i++) {
        dibits[i] = (uint8_t)((packed[i / 4u] >> (6u - 2u * (i % 4u))) & 3u);
    }
}

void ysf_bits_pack(const uint8_t *bits, size_t nbits, uint8_t *packed)
{
    size_t nbytes = (nbits + 7u) / 8u;
    size_t i;
    memset(packed, 0, nbytes);
    for (i = 0; i < nbits; i++) {
        if (bits[i] & 1u) {
            packed[i / 8u] = (uint8_t)(packed[i / 8u] | (unsigned)(1u << (7u - (i % 8u))));
        }
    }
}

void ysf_bits_unpack(const uint8_t *packed, size_t nbits, uint8_t *bits)
{
    size_t i;
    for (i = 0; i < nbits; i++) {
        bits[i] = (uint8_t)((packed[i / 8u] >> (7u - (i % 8u))) & 1u);
    }
}

void ysf_bits_to_bytes(const uint8_t *bits, size_t nbytes, uint8_t *bytes)
{
    size_t i, k;
    for (i = 0; i < nbytes; i++) {
        uint8_t v = 0;
        for (k = 0; k < 8u; k++) {
            v = (uint8_t)((unsigned)(v << 1) | (unsigned)(bits[8u * i + k] & 1u));
        }
        bytes[i] = v;
    }
}

void ysf_bytes_to_bits(const uint8_t *bytes, size_t nbytes, uint8_t *bits)
{
    size_t i, k;
    for (i = 0; i < nbytes; i++) {
        for (k = 0; k < 8u; k++) {
            bits[8u * i + k] = (uint8_t)((bytes[i] >> (7u - k)) & 1u);
        }
    }
}

void ysf_field_to_cstr(const uint8_t *raw, size_t len, char *out)
{
    size_t i;
    size_t n = 0;
    for (i = 0; i < len; i++) {
        uint8_t c = raw[i];
        out[i] = (c >= 0x20u && c <= 0x7Eu) ? (char)c : '?';
        if (out[i] != ' ') {
            n = i + 1u;
        }
    }
    out[n] = '\0';
}

/* ------------------------------------------------------------------------- */
/* CRC-16 [YDS Figures 4-25 and 4-29]                                        */
/* ------------------------------------------------------------------------- */

uint16_t ysf_crc16_bits(const uint8_t *bits, size_t nbits)
{
    uint16_t crc = (uint16_t)YSF_CRC16_INIT;
    size_t i;
    for (i = 0; i < nbits; i++) {
        unsigned fb = (unsigned)(bits[i] & 1u) ^ (unsigned)((crc >> 15) & 1u);
        crc = (uint16_t)(crc << 1);
        if (fb) {
            crc = (uint16_t)(crc ^ YSF_CRC16_POLY);
        }
    }
    return (uint16_t)(crc ^ YSF_CRC16_XOROUT);
}

/* ------------------------------------------------------------------------- */
/* Extended Golay (24,12,8) [YDS Appendix A]                                  */
/* ------------------------------------------------------------------------- */

/*
 * Parity part P of the systematic generator matrix G = [I12 | P] from [YDS
 * Appendix A].  Row i holds p11..p0 as a 12-bit value (p11 in bit 11).
 */
static const uint16_t golay_parity[12] = {
    0xC75u, /* 110001110101 */
    0x63Bu, /* 011000111011 */
    0xF68u, /* 111101101000 */
    0x7B4u, /* 011110110100 */
    0x3DAu, /* 001111011010 */
    0xD99u, /* 110110011001 */
    0x6CDu, /* 011011001101 */
    0x367u, /* 001101100111 */
    0xDC6u, /* 110111000110 */
    0xA97u, /* 101010010111 */
    0x93Eu, /* 100100111110 */
    0x8EBu  /* 100011101011 */
};

static uint16_t golay_column(unsigned pos)
{
    if (pos < 12u) {
        return golay_parity[pos];
    }
    return (uint16_t)(1u << (23u - pos));
}

void ysf_golay24_encode(const uint8_t data[YSF_GOLAY_DATA_BITS],
                        uint8_t codeword[YSF_GOLAY_CODE_BITS])
{
    uint16_t p = 0;
    unsigned i;
    for (i = 0; i < 12u; i++) {
        uint8_t b = (uint8_t)(data[i] & 1u);
        codeword[i] = b;
        if (b) {
            p = (uint16_t)(p ^ golay_parity[i]);
        }
    }
    for (i = 0; i < 12u; i++) {
        codeword[12u + i] = (uint8_t)((p >> (11u - i)) & 1u);
    }
}

ysf_status_t ysf_golay24_decode(const uint8_t codeword[YSF_GOLAY_CODE_BITS],
                                uint8_t data[YSF_GOLAY_DATA_BITS],
                                uint8_t *corrected_bits)
{
    uint8_t tmp[YSF_GOLAY_CODE_BITS];
    uint16_t syn = 0;
    unsigned i, j, k;
    unsigned pos[3] = {0, 0, 0};
    unsigned nerr = 0;

    for (i = 0; i < YSF_GOLAY_CODE_BITS; i++) {
        tmp[i] = (uint8_t)(codeword[i] & 1u);
        if (tmp[i]) {
            syn = (uint16_t)(syn ^ golay_column(i));
        }
    }

    if (syn != 0u) {
        /* Weight 1 */
        for (i = 0; i < 24u; i++) {
            if (golay_column(i) == syn) {
                pos[0] = i;
                nerr = 1u;
                break;
            }
        }
        /* Weight 2 */
        if (nerr == 0u) {
            for (i = 0; i < 23u && nerr == 0u; i++) {
                for (j = i + 1u; j < 24u; j++) {
                    if ((uint16_t)(golay_column(i) ^ golay_column(j)) == syn) {
                        pos[0] = i;
                        pos[1] = j;
                        nerr = 2u;
                        break;
                    }
                }
            }
        }
        /* Weight 3.  Because d_min = 8, at most one pattern of weight <= 3
         * maps to a given nonzero syndrome. */
        if (nerr == 0u) {
            for (i = 0; i < 22u && nerr == 0u; i++) {
                for (j = i + 1u; j < 23u && nerr == 0u; j++) {
                    uint16_t s2 = (uint16_t)(golay_column(i) ^ golay_column(j));
                    for (k = j + 1u; k < 24u; k++) {
                        if ((uint16_t)(s2 ^ golay_column(k)) == syn) {
                            pos[0] = i;
                            pos[1] = j;
                            pos[2] = k;
                            nerr = 3u;
                            break;
                        }
                    }
                }
            }
        }
        if (nerr == 0u) {
            for (i = 0; i < 12u; i++) {
                data[i] = tmp[i];
            }
            if (corrected_bits) {
                *corrected_bits = 0;
            }
            return YSF_ERR_UNCORRECTABLE;
        }
        for (i = 0; i < nerr; i++) {
            tmp[pos[i]] = (uint8_t)(tmp[pos[i]] ^ 1u);
        }
    }

    for (i = 0; i < 12u; i++) {
        data[i] = tmp[i];
    }
    if (corrected_bits) {
        *corrected_bits = (uint8_t)nerr;
    }
    return YSF_OK;
}

/* ------------------------------------------------------------------------- */
/* Convolutional code and Viterbi decoder [YDS Appendix B]                    */
/* ------------------------------------------------------------------------- */

void ysf_conv_encode(const uint8_t *in_bits, size_t n_input_bits,
                     uint8_t *out_bits)
{
    unsigned hist = 0; /* bit0 = u(t-1), bit1 = u(t-2), bit2 = u(t-3), bit3 = u(t-4) */
    size_t t;
    for (t = 0; t < n_input_bits; t++) {
        unsigned u = (unsigned)(in_bits[t] & 1u);
        unsigned sr = ((hist << 1) | u) & 0x1Fu; /* bit0 = u(t), bit4 = u(t-4) */
        out_bits[2u * t] = (uint8_t)parity5(sr & YSF_CONV_POLY_G1);
        out_bits[2u * t + 1u] = (uint8_t)parity5(sr & YSF_CONV_POLY_G2);
        hist = sr & 0x0Fu;
    }
}

ysf_status_t ysf_viterbi_decode(const uint8_t *coded_bits, size_t n_coded_bits,
                                uint8_t *out_bits, uint16_t *path_metric)
{
    uint16_t decisions[YSF_VITERBI_MAX_INPUT_BITS];
    unsigned metric[16];
    unsigned next_metric[16];
    size_t n;
    size_t t;
    unsigned ns;

    if (!coded_bits || !out_bits || n_coded_bits < 2u || (n_coded_bits & 1u) != 0u) {
        return YSF_ERR_ARG;
    }
    n = n_coded_bits / 2u;
    if (n > YSF_VITERBI_MAX_INPUT_BITS) {
        return YSF_ERR_ARG;
    }

    for (ns = 0; ns < 16u; ns++) {
        metric[ns] = 0xFFFFu;
    }
    metric[0] = 0u;

    for (t = 0; t < n; t++) {
        unsigned r0 = (unsigned)(coded_bits[2u * t] & 1u);
        unsigned r1 = (unsigned)(coded_bits[2u * t + 1u] & 1u);
        uint16_t dec = 0;
        for (ns = 0; ns < 16u; ns++) {
            /* New state ns = ((prev << 1) | u) & 0xF.  Input u = ns & 1;
             * predecessors are ((ns >> 1) & 7) and that value with bit 3 set. */
            unsigned u = ns & 1u;
            unsigned p0 = (ns >> 1) & 7u;
            unsigned p1 = p0 | 8u;
            unsigned pred[2];
            unsigned best_m = 0xFFFFu;
            unsigned best_pred = 0u;
            unsigned q;
            pred[0] = p0;
            pred[1] = p1;
            for (q = 0; q < 2u; q++) {
                unsigned ps = pred[q];
                unsigned sr, e0, e1, m;
                if (metric[ps] >= 0xFFFFu) {
                    continue;
                }
                sr = (ps << 1) | u;
                e0 = parity5(sr & YSF_CONV_POLY_G1);
                e1 = parity5(sr & YSF_CONV_POLY_G2);
                m = metric[ps] + (r0 != e0 ? 1u : 0u) + (r1 != e1 ? 1u : 0u);
                if (m < best_m) {
                    best_m = m;
                    best_pred = q; /* 0 -> p0, 1 -> p1 (bit 3 set) */
                }
            }
            next_metric[ns] = best_m;
            if (best_pred) {
                dec = (uint16_t)(dec | (uint16_t)(1u << ns));
            }
        }
        decisions[t] = dec;
        for (ns = 0; ns < 16u; ns++) {
            metric[ns] = next_metric[ns];
        }
    }

    if (path_metric) {
        *path_metric = (uint16_t)metric[0];
    }

    /* Terminated traceback from state 0. */
    {
        unsigned state = 0;
        for (t = n; t > 0u; t--) {
            unsigned step = (unsigned)(t - 1u);
            unsigned pred_msb = (unsigned)((decisions[step] >> state) & 1u);
            out_bits[step] = (uint8_t)(state & 1u);
            state = ((state >> 1) & 7u) | (pred_msb << 3);
        }
    }
    return YSF_OK;
}

/* ------------------------------------------------------------------------- */
/* Whitening and block interleaving [YDS Figures 4-28, 4-26, 4-30..4-32]      */
/* ------------------------------------------------------------------------- */

void ysf_whiten_bits(uint8_t *bits, size_t nbits)
{
    /* S08..S00 initial value 1 1 1 0 0 1 0 0 1 = 0x1C9 (S00 in bit 0). */
    unsigned s = 0x1C9u;
    size_t i;
    for (i = 0; i < nbits; i++) {
        unsigned out = s & 1u;              /* S00 output */
        unsigned fb = ((s >> 4) & 1u) ^ out; /* S04 XOR S00 into S08 */
        bits[i] = (uint8_t)((bits[i] & 1u) ^ out);
        s = (s >> 1) | (fb << 8);
    }
}

void ysf_interleave(const uint8_t *in, uint8_t *out, size_t rows, size_t cols)
{
    size_t r, c;
    for (c = 0; c < cols; c++) {
        for (r = 0; r < rows; r++) {
            out[c * rows + r] = in[r * cols + c];
        }
    }
}

void ysf_deinterleave(const uint8_t *in, uint8_t *out, size_t rows, size_t cols)
{
    size_t r, c;
    for (c = 0; c < cols; c++) {
        for (r = 0; r < rows; r++) {
            out[r * cols + c] = in[c * rows + r];
        }
    }
}

/* ------------------------------------------------------------------------- */
/* FICH [YDS 4.2.1(4), 4.5(1), Figures 4-9, 4-24..4-26]                       */
/* ------------------------------------------------------------------------- */

void ysf_fich_fields_pack(const ysf_fich_fields_t *fields,
                          uint8_t info[YSF_FICH_INFO_BITS])
{
    uint8_t fi = (uint8_t)(fields->fi & 3u);
    uint8_t cs = (uint8_t)(fields->cs & 3u);
    uint8_t cm = (uint8_t)(fields->cm & 3u);
    uint8_t bn = (uint8_t)(fields->bn & 3u);
    uint8_t bt = (uint8_t)(fields->bt & 3u);
    uint8_t fn = (uint8_t)(fields->fn & 7u);
    uint8_t ft = (uint8_t)(fields->ft & 7u);
    uint8_t mr = (uint8_t)(fields->mr & 7u);
    uint8_t dt = (uint8_t)(fields->dt & 3u);
    uint8_t sc = (uint8_t)(fields->sc & 0x7Fu);

    /* Bit 31 (info[0]) down to bit 0 (info[31]) per [YDS Figure 4-9]. */
    info[0]  = (uint8_t)((fi >> 1) & 1u);
    info[1]  = (uint8_t)(fi & 1u);
    info[2]  = (uint8_t)((cs >> 1) & 1u);
    info[3]  = (uint8_t)(cs & 1u);
    info[4]  = (uint8_t)((cm >> 1) & 1u);
    info[5]  = (uint8_t)(cm & 1u);
    info[6]  = (uint8_t)((bn >> 1) & 1u);
    info[7]  = (uint8_t)(bn & 1u);
    info[8]  = (uint8_t)((bt >> 1) & 1u);
    info[9]  = (uint8_t)(bt & 1u);
    info[10] = (uint8_t)((fn >> 2) & 1u);
    info[11] = (uint8_t)((fn >> 1) & 1u);
    info[12] = (uint8_t)(fn & 1u);
    info[13] = (uint8_t)((ft >> 2) & 1u);
    info[14] = (uint8_t)((ft >> 1) & 1u);
    info[15] = (uint8_t)(ft & 1u);
    info[16] = (uint8_t)(fields->rsv & 1u);
    info[17] = (uint8_t)(fields->dev & 1u);
    info[18] = (uint8_t)((mr >> 2) & 1u);
    info[19] = (uint8_t)((mr >> 1) & 1u);
    info[20] = (uint8_t)(mr & 1u);
    info[21] = (uint8_t)(fields->voip & 1u);
    info[22] = (uint8_t)((dt >> 1) & 1u);
    info[23] = (uint8_t)(dt & 1u);
    info[24] = (uint8_t)(fields->sql & 1u);
    info[25] = (uint8_t)((sc >> 6) & 1u);
    info[26] = (uint8_t)((sc >> 5) & 1u);
    info[27] = (uint8_t)((sc >> 4) & 1u);
    info[28] = (uint8_t)((sc >> 3) & 1u);
    info[29] = (uint8_t)((sc >> 2) & 1u);
    info[30] = (uint8_t)((sc >> 1) & 1u);
    info[31] = (uint8_t)(sc & 1u);
}

void ysf_fich_fields_unpack(const uint8_t info[YSF_FICH_INFO_BITS],
                            ysf_fich_fields_t *fields)
{
    fields->fi   = (uint8_t)(((info[0] & 1u) << 1) | (info[1] & 1u));
    fields->cs   = (uint8_t)(((info[2] & 1u) << 1) | (info[3] & 1u));
    fields->cm   = (uint8_t)(((info[4] & 1u) << 1) | (info[5] & 1u));
    fields->bn   = (uint8_t)(((info[6] & 1u) << 1) | (info[7] & 1u));
    fields->bt   = (uint8_t)(((info[8] & 1u) << 1) | (info[9] & 1u));
    fields->fn   = (uint8_t)(((info[10] & 1u) << 2) | ((info[11] & 1u) << 1) | (info[12] & 1u));
    fields->ft   = (uint8_t)(((info[13] & 1u) << 2) | ((info[14] & 1u) << 1) | (info[15] & 1u));
    fields->rsv  = (uint8_t)(info[16] & 1u);
    fields->dev  = (uint8_t)(info[17] & 1u);
    fields->mr   = (uint8_t)(((info[18] & 1u) << 2) | ((info[19] & 1u) << 1) | (info[20] & 1u));
    fields->voip = (uint8_t)(info[21] & 1u);
    fields->dt   = (uint8_t)(((info[22] & 1u) << 1) | (info[23] & 1u));
    fields->sql  = (uint8_t)(info[24] & 1u);
    fields->sc   = (uint8_t)(((info[25] & 1u) << 6) | ((info[26] & 1u) << 5) |
                             ((info[27] & 1u) << 4) | ((info[28] & 1u) << 3) |
                             ((info[29] & 1u) << 2) | ((info[30] & 1u) << 1) |
                             (info[31] & 1u));
}

void ysf_fich_encode(const uint8_t info[YSF_FICH_INFO_BITS],
                     uint8_t out_bits[YSF_FICH_BITS])
{
    uint8_t raw48[48];
    uint8_t golay96[96];
    uint8_t conv_in[YSF_FICH_CONV_INPUT_BITS];
    uint8_t coded[YSF_FICH_BITS];
    uint8_t din[YSF_FICH_DIBITS];
    uint8_t dout[YSF_FICH_DIBITS];
    uint16_t crc;
    size_t i;

    copy_bits(raw48, info, 32u);
    crc = ysf_crc16_bits(raw48, 32u);
    for (i = 0; i < 16u; i++) {
        raw48[32u + i] = (uint8_t)((crc >> (15u - i)) & 1u);
    }
    for (i = 0; i < 4u; i++) {
        ysf_golay24_encode(&raw48[12u * i], &golay96[24u * i]);
    }
    copy_bits(conv_in, golay96, 96u);
    conv_in[96] = 0;
    conv_in[97] = 0;
    conv_in[98] = 0;
    conv_in[99] = 0;
    ysf_conv_encode(conv_in, YSF_FICH_CONV_INPUT_BITS, coded);
    ysf_bits_to_dibits(coded, YSF_FICH_DIBITS, din);
    ysf_interleave(din, dout, 20u, 5u); /* 20 x 5-dibit matrix, Figure 4-26 */
    ysf_dibits_to_bits(dout, YSF_FICH_DIBITS, out_bits);
}

ysf_status_t ysf_fich_decode(const uint8_t in_bits[YSF_FICH_BITS],
                             ysf_fich_t *out)
{
    uint8_t din[YSF_FICH_DIBITS];
    uint8_t dout[YSF_FICH_DIBITS];
    uint8_t coded[YSF_FICH_BITS];
    uint8_t dec[YSF_FICH_CONV_INPUT_BITS];
    uint8_t raw48[48];
    uint16_t metric = 0;
    size_t i;
    ysf_status_t st;
    unsigned golay_errs = 0;
    int golay_ok = 1;

    if (!in_bits || !out) {
        return YSF_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));

    ysf_bits_to_dibits(in_bits, YSF_FICH_DIBITS, din);
    ysf_deinterleave(din, dout, 20u, 5u);
    ysf_dibits_to_bits(dout, YSF_FICH_DIBITS, coded);
    st = ysf_viterbi_decode(coded, YSF_FICH_BITS, dec, &metric);
    if (st != YSF_OK) {
        return st;
    }
    out->conv_metric = (uint8_t)metric;

    for (i = 0; i < 4u; i++) {
        uint8_t corr = 0;
        st = ysf_golay24_decode(&dec[24u * i], &raw48[12u * i], &corr);
        golay_errs += corr;
        if (st != YSF_OK) {
            golay_ok = 0;
        }
    }
    if (golay_errs > 255u) {
        golay_errs = 255u;
    }
    out->golay_errors = (uint8_t)golay_errs;
    out->golay_ok = (uint8_t)(golay_ok ? 1u : 0u);

    copy_bits(out->info, raw48, 32u);
    ysf_fich_fields_unpack(out->info, &out->fields);

    out->crc_rx = 0;
    for (i = 0; i < 16u; i++) {
        out->crc_rx = (uint16_t)((unsigned)(out->crc_rx << 1) | (unsigned)(raw48[32u + i] & 1u));
    }
    out->crc_calc = ysf_crc16_bits(out->info, 32u);
    out->crc_ok = (uint8_t)(out->crc_rx == out->crc_calc ? 1u : 0u);

    if (!golay_ok) {
        return YSF_ERR_UNCORRECTABLE;
    }
    if (!out->crc_ok) {
        return YSF_ERR_FICH_CRC;
    }
    return YSF_OK;
}

/* ------------------------------------------------------------------------- */
/* DCH units [YDS 4.5(2), Figures 4-27..4-31]                                 */
/* ------------------------------------------------------------------------- */

/*
 * DCH coding chain per 360-bit (or 200-bit) unit:
 *   data -> PN9 whitening -> +CRC16 -> +4 zero tail -> conv encode
 *        -> dibitize -> block interleave (20 x 9 or 20 x 5) -> air bits.
 * Note that whitening precedes CRC addition [YDS Figure 4-27]; the CRC and
 * tail bits are therefore not whitened.
 */

void ysf_dch360_encode(const uint8_t data[YSF_DCH360_DATA_BITS],
                       uint8_t out_bits[YSF_DCH360_CODED_BITS])
{
    uint8_t conv_in[YSF_DCH360_DATA_BITS + YSF_FICH_CRC_BITS + YSF_FICH_TAIL_BITS];
    uint8_t coded[YSF_DCH360_CODED_BITS];
    uint8_t din[YSF_DCH360_DIBITS];
    uint8_t dout[YSF_DCH360_DIBITS];
    uint16_t crc;
    size_t i;

    copy_bits(conv_in, data, 160u);
    ysf_whiten_bits(conv_in, 160u);
    crc = ysf_crc16_bits(conv_in, 160u);
    for (i = 0; i < 16u; i++) {
        conv_in[160u + i] = (uint8_t)((crc >> (15u - i)) & 1u);
    }
    for (i = 0; i < 4u; i++) {
        conv_in[176u + i] = 0;
    }
    ysf_conv_encode(conv_in, 180u, coded);
    ysf_bits_to_dibits(coded, YSF_DCH360_DIBITS, din);
    ysf_interleave(din, dout, 20u, 9u); /* 20 x 9-dibit matrix, Figure 4-30 */
    ysf_dibits_to_bits(dout, YSF_DCH360_DIBITS, out_bits);
}

ysf_status_t ysf_dch360_decode(const uint8_t in_bits[YSF_DCH360_CODED_BITS],
                               uint8_t data[YSF_DCH360_DATA_BITS])
{
    uint8_t din[YSF_DCH360_DIBITS];
    uint8_t dout[YSF_DCH360_DIBITS];
    uint8_t coded[YSF_DCH360_CODED_BITS];
    uint8_t dec[180];
    uint16_t crc_rx = 0;
    uint16_t crc_calc;
    size_t i;
    ysf_status_t st;

    if (!in_bits || !data) {
        return YSF_ERR_ARG;
    }
    ysf_bits_to_dibits(in_bits, YSF_DCH360_DIBITS, din);
    ysf_deinterleave(din, dout, 20u, 9u);
    ysf_dibits_to_bits(dout, YSF_DCH360_DIBITS, coded);
    st = ysf_viterbi_decode(coded, YSF_DCH360_CODED_BITS, dec, NULL);
    if (st != YSF_OK) {
        return st;
    }
    for (i = 0; i < 16u; i++) {
        crc_rx = (uint16_t)((unsigned)(crc_rx << 1) | (unsigned)(dec[160u + i] & 1u));
    }
    crc_calc = ysf_crc16_bits(dec, 160u);
    copy_bits(data, dec, 160u);
    ysf_whiten_bits(data, 160u);
    return (crc_rx == crc_calc) ? YSF_OK : YSF_ERR_DCH_CRC;
}

void ysf_dch200_encode(const uint8_t data[YSF_DCH200_DATA_BITS],
                       uint8_t out_bits[YSF_DCH200_CODED_BITS])
{
    uint8_t conv_in[YSF_DCH200_DATA_BITS + YSF_FICH_CRC_BITS + YSF_FICH_TAIL_BITS];
    uint8_t coded[YSF_DCH200_CODED_BITS];
    uint8_t din[YSF_DCH200_DIBITS];
    uint8_t dout[YSF_DCH200_DIBITS];
    uint16_t crc;
    size_t i;

    copy_bits(conv_in, data, 80u);
    ysf_whiten_bits(conv_in, 80u);
    crc = ysf_crc16_bits(conv_in, 80u);
    for (i = 0; i < 16u; i++) {
        conv_in[80u + i] = (uint8_t)((crc >> (15u - i)) & 1u);
    }
    for (i = 0; i < 4u; i++) {
        conv_in[96u + i] = 0;
    }
    ysf_conv_encode(conv_in, 100u, coded);
    ysf_bits_to_dibits(coded, YSF_DCH200_DIBITS, din);
    ysf_interleave(din, dout, 20u, 5u); /* 20 x 5-dibit matrix, Figure 4-31 */
    ysf_dibits_to_bits(dout, YSF_DCH200_DIBITS, out_bits);
}

ysf_status_t ysf_dch200_decode(const uint8_t in_bits[YSF_DCH200_CODED_BITS],
                               uint8_t data[YSF_DCH200_DATA_BITS])
{
    uint8_t din[YSF_DCH200_DIBITS];
    uint8_t dout[YSF_DCH200_DIBITS];
    uint8_t coded[YSF_DCH200_CODED_BITS];
    uint8_t dec[100];
    uint16_t crc_rx = 0;
    uint16_t crc_calc;
    size_t i;
    ysf_status_t st;

    if (!in_bits || !data) {
        return YSF_ERR_ARG;
    }
    ysf_bits_to_dibits(in_bits, YSF_DCH200_DIBITS, din);
    ysf_deinterleave(din, dout, 20u, 5u);
    ysf_dibits_to_bits(dout, YSF_DCH200_DIBITS, coded);
    st = ysf_viterbi_decode(coded, YSF_DCH200_CODED_BITS, dec, NULL);
    if (st != YSF_OK) {
        return st;
    }
    for (i = 0; i < 16u; i++) {
        crc_rx = (uint16_t)((unsigned)(crc_rx << 1) | (unsigned)(dec[80u + i] & 1u));
    }
    crc_calc = ysf_crc16_bits(dec, 80u);
    copy_bits(data, dec, 80u);
    ysf_whiten_bits(data, 80u);
    return (crc_rx == crc_calc) ? YSF_OK : YSF_ERR_DCH_CRC;
}

/* ------------------------------------------------------------------------- */
/* V/D type 2 VCH/VeCH protection [YDS 4.5(3), Figure 4-32]                   */
/* ------------------------------------------------------------------------- */

void ysf_voice_type2_encode(const uint8_t voice49[YSF_HALFRATE_VOICE_BITS],
                            uint8_t vch72[YSF_VCH_HALFRATE_BITS],
                            uint8_t vech32[YSF_VECH_TYPE2_BITS])
{
    uint8_t prot[YSF_TYPE2_PROTECTED_BITS];
    uint8_t il[YSF_TYPE2_PROTECTED_BITS];
    size_t i;

    /* First 27 voice bits triplicated, last 22 bits single, fixed 0 tail. */
    for (i = 0; i < 27u; i++) {
        uint8_t b = (uint8_t)(voice49[i] & 1u);
        prot[3u * i] = b;
        prot[3u * i + 1u] = b;
        prot[3u * i + 2u] = b;
    }
    for (i = 0; i < 22u; i++) {
        prot[81u + i] = (uint8_t)(voice49[27u + i] & 1u);
    }
    prot[103] = 0;
    ysf_whiten_bits(prot, YSF_TYPE2_PROTECTED_BITS);
    ysf_interleave(prot, il, 4u, 26u); /* 4 rows x 26 bits, Figure 4-32 */
    copy_bits(vch72, il, YSF_VCH_HALFRATE_BITS);
    copy_bits(vech32, il + YSF_VCH_HALFRATE_BITS, YSF_VECH_TYPE2_BITS);
}

ysf_status_t ysf_voice_type2_decode(const uint8_t vch72[YSF_VCH_HALFRATE_BITS],
                                    const uint8_t vech32[YSF_VECH_TYPE2_BITS],
                                    uint8_t voice49[YSF_HALFRATE_VOICE_BITS],
                                    uint8_t *mismatch_count)
{
    uint8_t il[YSF_TYPE2_PROTECTED_BITS];
    uint8_t prot[YSF_TYPE2_PROTECTED_BITS];
    uint8_t mismatches = 0;
    size_t i;

    if (!vch72 || !vech32 || !voice49) {
        return YSF_ERR_ARG;
    }
    copy_bits(il, vch72, YSF_VCH_HALFRATE_BITS);
    copy_bits(il + YSF_VCH_HALFRATE_BITS, vech32, YSF_VECH_TYPE2_BITS);
    ysf_deinterleave(il, prot, 4u, 26u);
    ysf_whiten_bits(prot, YSF_TYPE2_PROTECTED_BITS);

    for (i = 0; i < 27u; i++) {
        uint8_t a = prot[3u * i];
        uint8_t b = prot[3u * i + 1u];
        uint8_t c = prot[3u * i + 2u];
        unsigned sum = (unsigned)a + (unsigned)b + (unsigned)c;
        voice49[i] = (uint8_t)(sum >= 2u ? 1u : 0u);
        if (!(a == b && b == c)) {
            mismatches++;
        }
    }
    for (i = 0; i < 22u; i++) {
        voice49[27u + i] = prot[81u + i];
    }
    if (mismatch_count) {
        *mismatch_count = mismatches;
    }
    return (prot[103] == 0u) ? YSF_OK : YSF_ERR_FIXED_BIT;
}

/* ------------------------------------------------------------------------- */
/* Frame builders (TX-side assembly, host use only)                           */
/* ------------------------------------------------------------------------- */

#define YSF_PAYLOAD_OFFSET (YSF_FS_BITS + YSF_FICH_BITS) /* 240 */

static void build_frame_base(uint8_t frame[YSF_FRAME_BITS],
                             const ysf_fich_fields_t *fields)
{
    uint8_t info[YSF_FICH_INFO_BITS];
    uint8_t fich[YSF_FICH_BITS];

    memset(frame, 0, YSF_FRAME_BITS);
    ysf_fs_to_bits(frame);
    ysf_fich_fields_pack(fields, info);
    ysf_fich_encode(info, fich);
    copy_bits(frame + YSF_FS_BITS, fich, YSF_FICH_BITS);
}

static void write_dual_dch_payload(uint8_t frame[YSF_FRAME_BITS],
                                   const uint8_t d1[YSF_DCH360_DATA_BITS],
                                   const uint8_t d2[YSF_DCH360_DATA_BITS])
{
    uint8_t c1[YSF_DCH360_CODED_BITS];
    uint8_t c2[YSF_DCH360_CODED_BITS];
    size_t i;

    ysf_dch360_encode(d1, c1);
    ysf_dch360_encode(d2, c2);
    for (i = 0; i < 5u; i++) {
        copy_bits(frame + YSF_PAYLOAD_OFFSET + i * 144u, c1 + i * 72u, 72u);
        copy_bits(frame + YSF_PAYLOAD_OFFSET + i * 144u + 72u,
                  c2 + i * 72u, 72u);
    }
}

static ysf_status_t build_hc_tc(uint8_t out_bits[YSF_FRAME_BITS],
                                const ysf_fich_fields_t *fields,
                                const ysf_callsigns_t *callsigns,
                                uint8_t fi)
{
    uint8_t d1[YSF_DCH360_DATA_BITS];
    uint8_t d2[YSF_DCH360_DATA_BITS];
    ysf_fich_fields_t f;

    if (!out_bits || !fields || !callsigns) {
        return YSF_ERR_ARG;
    }
    f = *fields;
    f.fi = fi;
    ysf_bytes_to_bits(callsigns->dest, YSF_CSD_CALL_BYTES, d1);
    ysf_bytes_to_bits(callsigns->src, YSF_CSD_CALL_BYTES, d1 + 80u);
    ysf_bytes_to_bits(callsigns->downlink, YSF_CSD_CALL_BYTES, d2);
    ysf_bytes_to_bits(callsigns->uplink, YSF_CSD_CALL_BYTES, d2 + 80u);
    build_frame_base(out_bits, &f);
    write_dual_dch_payload(out_bits, d1, d2);
    return YSF_OK;
}

ysf_status_t ysf_frame_build_hc(uint8_t out_bits[YSF_FRAME_BITS],
                                const ysf_fich_fields_t *fields,
                                const ysf_callsigns_t *callsigns)
{
    return build_hc_tc(out_bits, fields, callsigns, YSF_FI_HEADER);
}

ysf_status_t ysf_frame_build_tc(uint8_t out_bits[YSF_FRAME_BITS],
                                const ysf_fich_fields_t *fields,
                                const ysf_callsigns_t *callsigns)
{
    return build_hc_tc(out_bits, fields, callsigns, YSF_FI_TERMINATOR);
}

ysf_status_t ysf_frame_build_cc_type1(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t dch_data[YSF_DCH360_DATA_BITS],
    const uint8_t voice[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_VOICE_BITS],
    const uint8_t fec[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_FEC_BITS])
{
    uint8_t coded[YSF_DCH360_CODED_BITS];
    uint8_t vch[YSF_VCH_HALFRATE_BITS];
    ysf_fich_fields_t f;
    size_t i;

    if (!out_bits || !fields || !dch_data || !voice || !fec) {
        return YSF_ERR_ARG;
    }
    f = *fields;
    f.fi = YSF_FI_COMM;
    f.dt = YSF_DT_VD_TYPE1;
    ysf_dch360_encode(dch_data, coded);
    build_frame_base(out_bits, &f);
    for (i = 0; i < 5u; i++) {
        copy_bits(vch, voice[i], YSF_HALFRATE_VOICE_BITS);
        copy_bits(vch + YSF_HALFRATE_VOICE_BITS, fec[i],
                  YSF_HALFRATE_FEC_BITS);
        copy_bits(out_bits + YSF_PAYLOAD_OFFSET + i * 144u,
                  coded + i * 72u, 72u);
        copy_bits(out_bits + YSF_PAYLOAD_OFFSET + i * 144u + 72u,
                  vch, YSF_VCH_HALFRATE_BITS);
    }
    return YSF_OK;
}

ysf_status_t ysf_frame_build_cc_type2(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t dch_data[YSF_DCH200_DATA_BITS],
    const uint8_t voice[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_VOICE_BITS])
{
    uint8_t coded[YSF_DCH200_CODED_BITS];
    uint8_t vch[YSF_VCH_HALFRATE_BITS];
    uint8_t vech[YSF_VECH_TYPE2_BITS];
    ysf_fich_fields_t f;
    size_t i;

    if (!out_bits || !fields || !dch_data || !voice) {
        return YSF_ERR_ARG;
    }
    f = *fields;
    f.fi = YSF_FI_COMM;
    f.dt = YSF_DT_VD_TYPE2;
    ysf_dch200_encode(dch_data, coded);
    build_frame_base(out_bits, &f);
    for (i = 0; i < 5u; i++) {
        ysf_voice_type2_encode(voice[i], vch, vech);
        copy_bits(out_bits + YSF_PAYLOAD_OFFSET + i * 144u,
                  coded + i * 40u, 40u);
        copy_bits(out_bits + YSF_PAYLOAD_OFFSET + i * 144u + 40u,
                  vch, YSF_VCH_HALFRATE_BITS);
        copy_bits(out_bits + YSF_PAYLOAD_OFFSET + i * 144u + 112u,
                  vech, YSF_VECH_TYPE2_BITS);
    }
    return YSF_OK;
}

ysf_status_t ysf_frame_build_cc_data_fr(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t dch1_data[YSF_DCH360_DATA_BITS],
    const uint8_t dch2_data[YSF_DCH360_DATA_BITS])
{
    ysf_fich_fields_t f;

    if (!out_bits || !fields || !dch1_data || !dch2_data) {
        return YSF_ERR_ARG;
    }
    f = *fields;
    f.fi = YSF_FI_COMM;
    f.dt = YSF_DT_DATA_FR;
    build_frame_base(out_bits, &f);
    write_dual_dch_payload(out_bits, dch1_data, dch2_data);
    return YSF_OK;
}

ysf_status_t ysf_frame_build_cc_voice_fr(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t voice[YSF_MAX_VOICE_BLOCKS][YSF_FULLRATE_VOICE_BITS],
    const uint8_t fec[YSF_MAX_VOICE_BLOCKS][YSF_FULLRATE_FEC_BITS])
{
    uint8_t vch[YSF_VCH_FULLRATE_BITS];
    ysf_fich_fields_t f;
    size_t i;

    if (!out_bits || !fields || !voice || !fec) {
        return YSF_ERR_ARG;
    }
    if (fields->fn == 0u && fields->ft == 1u) {
        return YSF_ERR_ARG; /* parser classifies this as the CC0 sub-header */
    }
    f = *fields;
    f.fi = YSF_FI_COMM;
    f.dt = YSF_DT_VOICE_FR;
    build_frame_base(out_bits, &f);
    for (i = 0; i < 5u; i++) {
        copy_bits(vch, voice[i], YSF_FULLRATE_VOICE_BITS);
        copy_bits(vch + YSF_FULLRATE_VOICE_BITS, fec[i],
                  YSF_FULLRATE_FEC_BITS);
        copy_bits(out_bits + YSF_PAYLOAD_OFFSET + i * 144u,
                  vch, YSF_VCH_FULLRATE_BITS);
    }
    return YSF_OK;
}

ysf_status_t ysf_frame_build_cc_voice_fr_subhdr(
    uint8_t out_bits[YSF_FRAME_BITS],
    const ysf_fich_fields_t *fields,
    const uint8_t csd3_data[YSF_DCH360_DATA_BITS],
    const uint8_t voice[2][YSF_FULLRATE_VOICE_BITS],
    const uint8_t fec[2][YSF_FULLRATE_FEC_BITS])
{
    uint8_t coded[YSF_DCH360_CODED_BITS];
    uint8_t vch[YSF_VCH_FULLRATE_BITS];
    ysf_fich_fields_t f;
    size_t i;

    if (!out_bits || !fields || !csd3_data || !voice || !fec) {
        return YSF_ERR_ARG;
    }
    f = *fields;
    f.fi = YSF_FI_COMM;
    f.dt = YSF_DT_VOICE_FR;
    f.fn = 0;
    f.ft = 1;
    ysf_dch360_encode(csd3_data, coded);
    build_frame_base(out_bits, &f);
    copy_bits(out_bits + YSF_PAYLOAD_OFFSET, coded, YSF_DCH360_CODED_BITS);
    /* Reserved 72-bit field at payload offset 360 stays zero-filled. */
    for (i = 0; i < 2u; i++) {
        copy_bits(vch, voice[i], YSF_FULLRATE_VOICE_BITS);
        copy_bits(vch + YSF_FULLRATE_VOICE_BITS, fec[i],
                  YSF_FULLRATE_FEC_BITS);
        copy_bits(out_bits + YSF_PAYLOAD_OFFSET + 432u + i * 144u,
                  vch, YSF_VCH_FULLRATE_BITS);
    }
    return YSF_OK;
}

/* ------------------------------------------------------------------------- */
/* Frame parsing                                                              */
/* ------------------------------------------------------------------------- */

static void fill_csd1(ysf_frame_t *out, const uint8_t data[YSF_DCH360_DATA_BITS])
{
    ysf_bits_to_bytes(data, 10u, out->cs.dest);
    ysf_bits_to_bytes(data + 80u, 10u, out->cs.src);
    out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD1);
}

static void fill_csd2(ysf_frame_t *out, const uint8_t data[YSF_DCH360_DATA_BITS])
{
    ysf_bits_to_bytes(data, 10u, out->cs.downlink);
    ysf_bits_to_bytes(data + 80u, 10u, out->cs.uplink);
    out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD2);
}

static void fill_csd3(ysf_frame_t *out, const uint8_t data[YSF_DCH360_DATA_BITS])
{
    size_t i;
    for (i = 0; i < 4u; i++) {
        ysf_bits_to_bytes(data + 40u * i, YSF_CSD_REM_BYTES, out->cs.rem[i]);
    }
    out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD3);
}

/* Payload layout shared by HC, TC and Data FR:
 *   five repetitions of DCH-1(72) + DCH-2(72). */
static void decode_dual_dch_360(ysf_frame_t *out)
{
    uint8_t coded[YSF_MAX_DCH_UNITS][YSF_DCH360_CODED_BITS];
    const uint8_t *p = out->payload;
    size_t i;

    for (i = 0; i < 5u; i++) {
        copy_bits(coded[0] + i * 72u, p + i * 144u, 72u);
        copy_bits(coded[1] + i * 72u, p + i * 144u + 72u, 72u);
    }
    out->dch_units = 2;
    out->dch_data_bits = 160;
    for (i = 0; i < 2u; i++) {
        ysf_status_t st = ysf_dch360_decode(coded[i], out->dch_data[i]);
        out->dch_ok[i] = (uint8_t)(st == YSF_OK ? 1u : 0u);
    }
}

static void parse_hc_tc(ysf_frame_t *out)
{
    decode_dual_dch_360(out);
    if (out->dch_ok[0]) {
        fill_csd1(out, out->dch_data[0]);
    }
    if (out->dch_ok[1]) {
        fill_csd2(out, out->dch_data[1]);
    }
}

static void parse_data_fr(ysf_frame_t *out)
{
    const ysf_fich_fields_t *f = &out->fich.fields;
    decode_dual_dch_360(out);
    if (f->fn == 0u) {
        if (out->dch_ok[0]) {
            fill_csd1(out, out->dch_data[0]);
        }
        if (out->dch_ok[1]) {
            fill_csd2(out, out->dch_data[1]);
        }
    } else if (f->fn == 1u) {
        /* Table 4-5: FN=1 carries CSD3 in DCH-1 and DT1 in DCH-2. */
        if (out->dch_ok[0]) {
            fill_csd3(out, out->dch_data[0]);
        }
    }
}

static void parse_cc_type1(ysf_frame_t *out)
{
    const ysf_fich_fields_t *f = &out->fich.fields;
    const uint8_t *p = out->payload;
    uint8_t dch_coded[YSF_DCH360_CODED_BITS];
    size_t i;

    for (i = 0; i < 5u; i++) {
        copy_bits(dch_coded + i * 72u, p + i * 144u, 72u);
    }
    out->dch_units = 1;
    out->dch_data_bits = 160;
    {
        ysf_status_t st = ysf_dch360_decode(dch_coded, out->dch_data[0]);
        out->dch_ok[0] = (uint8_t)(st == YSF_OK ? 1u : 0u);
    }
    if (out->dch_ok[0]) {
        /* Table 4-3: FN=0 CSD1, FN=1 CSD2, FN=2 CSD3, FN>=3 text data. */
        if (f->fn == 0u) {
            fill_csd1(out, out->dch_data[0]);
        } else if (f->fn == 1u) {
            fill_csd2(out, out->dch_data[0]);
        } else if (f->fn == 2u) {
            fill_csd3(out, out->dch_data[0]);
        }
    }

    out->voice_blocks = YSF_MAX_VOICE_BLOCKS;
    for (i = 0; i < 5u; i++) {
        copy_bits(out->voice_vch[i], p + i * 144u + 72u, YSF_VCH_HALFRATE_BITS);
        /* Figure 4-10: 72-bit VCH = 49 voice bits + 23 FEC bits. */
        copy_bits(out->voice_halfrate[i], out->voice_vch[i], YSF_HALFRATE_VOICE_BITS);
        out->voice_ok[i] = 1;
    }
}

static void parse_cc_type2(ysf_frame_t *out)
{
    const ysf_fich_fields_t *f = &out->fich.fields;
    const uint8_t *p = out->payload;
    uint8_t dch_coded[YSF_DCH200_CODED_BITS];
    size_t i;

    for (i = 0; i < 5u; i++) {
        copy_bits(dch_coded + i * 40u, p + i * 144u, 40u);
    }
    out->dch_units = 1;
    out->dch_data_bits = 80;
    {
        ysf_status_t st = ysf_dch200_decode(dch_coded, out->dch_data[0]);
        out->dch_ok[0] = (uint8_t)(st == YSF_OK ? 1u : 0u);
    }
    if (out->dch_ok[0]) {
        const uint8_t *d = out->dch_data[0];
        /* Table 4-4: FN 0..5 = Dest, Src, Down, Up, Rem1+2, Rem3+4. */
        switch (f->fn) {
        case 0:
            ysf_bits_to_bytes(d, 10u, out->cs.dest);
            out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD1);
            break;
        case 1:
            ysf_bits_to_bytes(d, 10u, out->cs.src);
            out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD1);
            break;
        case 2:
            ysf_bits_to_bytes(d, 10u, out->cs.downlink);
            out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD2);
            break;
        case 3:
            ysf_bits_to_bytes(d, 10u, out->cs.uplink);
            out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD2);
            break;
        case 4:
            ysf_bits_to_bytes(d, 5u, out->cs.rem[0]);
            ysf_bits_to_bytes(d + 40u, 5u, out->cs.rem[1]);
            out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD3);
            break;
        case 5:
            ysf_bits_to_bytes(d, 5u, out->cs.rem[2]);
            ysf_bits_to_bytes(d + 40u, 5u, out->cs.rem[3]);
            out->cs.valid_mask = (uint8_t)(out->cs.valid_mask | YSF_CSD_MASK_CSD3);
            break;
        default:
            break;
        }
    }

    out->voice_blocks = YSF_MAX_VOICE_BLOCKS;
    for (i = 0; i < 5u; i++) {
        uint8_t mismatches = 0;
        ysf_status_t vst;
        copy_bits(out->voice_vch[i], p + i * 144u + 40u, YSF_VCH_HALFRATE_BITS);
        copy_bits(out->voice_vech[i], p + i * 144u + 112u, YSF_VECH_TYPE2_BITS);
        vst = ysf_voice_type2_decode(out->voice_vch[i], out->voice_vech[i],
                                     out->voice_halfrate[i], &mismatches);
        out->voice_ok[i] = (uint8_t)(vst == YSF_OK ? 1u : 0u);
        out->voice_mismatch[i] = mismatches;
    }
}

static void parse_cc_voice_fr(ysf_frame_t *out)
{
    const uint8_t *p = out->payload;
    size_t i;

    out->voice_blocks = YSF_MAX_VOICE_BLOCKS;
    for (i = 0; i < 5u; i++) {
        copy_bits(out->voice_vch[i], p + i * 144u, YSF_VCH_FULLRATE_BITS);
        /* Figure 4-23: 144-bit VCH = 88 voice bits + 56 FEC bits. */
        copy_bits(out->voice_fullrate[i], out->voice_vch[i], YSF_FULLRATE_VOICE_BITS);
        out->voice_ok[i] = 1;
    }
}

static void parse_cc_voice_fr_subhdr(ysf_frame_t *out)
{
    const uint8_t *p = out->payload;
    uint8_t dch_coded[YSF_DCH360_CODED_BITS];
    size_t i;

    /* Figure 4-21: DCH(0..4) = 360 bits, Reserved 72, VCH(3) 144, VCH(4) 144. */
    copy_bits(dch_coded, p, 360u);
    out->dch_units = 1;
    out->dch_data_bits = 160;
    {
        ysf_status_t st = ysf_dch360_decode(dch_coded, out->dch_data[0]);
        out->dch_ok[0] = (uint8_t)(st == YSF_OK ? 1u : 0u);
    }
    if (out->dch_ok[0]) {
        fill_csd3(out, out->dch_data[0]);
    }
    out->voice_blocks = 2;
    for (i = 0; i < 2u; i++) {
        copy_bits(out->voice_vch[i], p + 432u + i * 144u, YSF_VCH_FULLRATE_BITS);
        copy_bits(out->voice_fullrate[i], out->voice_vch[i], YSF_FULLRATE_VOICE_BITS);
        out->voice_ok[i] = 1;
    }
}

ysf_status_t ysf_frame_parse(const uint8_t *frame_bits, size_t nbits,
                             ysf_frame_t *out)
{
    ysf_status_t st;
    const ysf_fich_fields_t *f;
    size_t i;

    if (!frame_bits || !out || nbits != YSF_FRAME_BITS) {
        return YSF_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));

    if (ysf_fs_bit_errors(frame_bits) != 0u) {
        return YSF_ERR_SYNC;
    }

    st = ysf_fich_decode(frame_bits + YSF_FS_BITS, &out->fich);
    if (st != YSF_OK) {
        return st;
    }

    for (i = 0; i < YSF_PAYLOAD_BITS; i++) {
        out->payload[i] = (uint8_t)(frame_bits[YSF_FS_BITS + YSF_FICH_BITS + i] & 1u);
    }

    f = &out->fich.fields;
    switch (f->fi) {
    case YSF_FI_HEADER:
        out->kind = YSF_FRAME_HC;
        parse_hc_tc(out);
        break;
    case YSF_FI_TERMINATOR:
        out->kind = YSF_FRAME_TC;
        parse_hc_tc(out);
        break;
    case YSF_FI_COMM:
        switch (f->dt) {
        case YSF_DT_VD_TYPE1:
            out->kind = YSF_FRAME_CC_TYPE1;
            parse_cc_type1(out);
            break;
        case YSF_DT_DATA_FR:
            out->kind = YSF_FRAME_CC_DATA_FR;
            parse_data_fr(out);
            break;
        case YSF_DT_VD_TYPE2:
            out->kind = YSF_FRAME_CC_TYPE2;
            parse_cc_type2(out);
            break;
        case YSF_DT_VOICE_FR:
            if (f->fn == 0u && f->ft == 1u) {
                out->kind = YSF_FRAME_CC_VOICE_FR_SUBHDR;
                parse_cc_voice_fr_subhdr(out);
            } else {
                out->kind = YSF_FRAME_CC_VOICE_FR;
                parse_cc_voice_fr(out);
            }
            break;
        default:
            out->kind = YSF_FRAME_UNKNOWN;
            break;
        }
        break;
    case YSF_FI_TEST:
    default:
        out->kind = YSF_FRAME_UNKNOWN;
        break;
    }
    return YSF_OK;
}

ysf_status_t ysf_frame_parse_dibits(const uint8_t *dibits, size_t nsymbols,
                                    ysf_frame_t *out)
{
    uint8_t bits[YSF_FRAME_BITS];
    if (!dibits || !out || nsymbols != YSF_FRAME_SYMBOLS) {
        return YSF_ERR_ARG;
    }
    ysf_dibits_to_bits(dibits, nsymbols, bits);
    return ysf_frame_parse(bits, YSF_FRAME_BITS, out);
}

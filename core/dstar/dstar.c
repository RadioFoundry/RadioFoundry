/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The RadioFoundry Authors
 *
 * RadioFoundry RT-4D clean-room D-STAR DV framing/header engine.
 * Original implementation from JARL D-STAR standards and the RadioFoundry
 * clean-room specification.  No malloc, no static mutable state.
 */
#include "dstar.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Status strings                                                     */
/* ------------------------------------------------------------------ */

const char *dstar_status_string(dstar_status status)
{
    switch (status) {
    case DSTAR_OK:
        return "ok";
    case DSTAR_ERR_ARGUMENT:
        return "invalid argument";
    case DSTAR_ERR_NO_SYNC:
        return "no preamble/frame sync";
    case DSTAR_ERR_BAD_SYNC:
        return "bad frame sync after preamble";
    case DSTAR_ERR_HEADER_CRC:
        return "header P_FCS mismatch";
    case DSTAR_ERR_HEADER_TAIL:
        return "header tail bits not zero";
    case DSTAR_ERR_TRUNCATED:
        return "truncated transmission";
    case DSTAR_ERR_STATE:
        return "invalid parser state";
    case DSTAR_ERR_BUFFER:
        return "buffer too small";
    default:
        return "unknown error";
    }
}

/* ------------------------------------------------------------------ */
/* Bit/byte helpers                                                   */
/* ------------------------------------------------------------------ */

void dstar_bytes_to_bits_lsb(const uint8_t *bytes, size_t nbytes, uint8_t *bits)
{
    size_t i;
    unsigned j;

    for (i = 0u; i < nbytes; i++) {
        for (j = 0u; j < 8u; j++) {
            bits[i * 8u + j] = (uint8_t)((bytes[i] >> j) & 1u);
        }
    }
}

void dstar_bits_to_bytes_lsb(const uint8_t *bits, size_t nbits, uint8_t *bytes)
{
    size_t nbytes = (nbits + 7u) / 8u;
    size_t i;
    unsigned j;

    for (i = 0u; i < nbytes; i++) {
        uint8_t value = 0u;
        for (j = 0u; j < 8u; j++) {
            size_t bit_index = i * 8u + j;
            if (bit_index < nbits && (bits[bit_index] & 1u) != 0u) {
                value |= (uint8_t)(1u << j);
            }
        }
        bytes[i] = value;
    }
}

uint32_t dstar_bits_to_word_msb(const uint8_t *bits, size_t nbits)
{
    uint32_t word = 0u;
    size_t i;

    for (i = 0u; i < nbits; i++) {
        word = (word << 1) | (uint32_t)(bits[i] & 1u);
    }
    return word;
}

void dstar_word_to_bits_msb(uint32_t word, size_t nbits, uint8_t *bits)
{
    size_t i;

    for (i = 0u; i < nbits; i++) {
        bits[i] = (uint8_t)((word >> (nbits - 1u - i)) & 1u);
    }
}

/* ------------------------------------------------------------------ */
/* Radio header P_FCS (CRC-CCITT, polynomial 0x1021)                  */
/* ------------------------------------------------------------------ */

uint16_t dstar_pfcs_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xFFFFu;
    size_t i;
    unsigned j;

    /* Reflected (LSB-first) form of G(x) = x^16 + x^12 + x^5 + 1.
     * 0x1021 bit-reversed is 0x8408, as quoted by JARL Ap2.1 for the
     * convolutional code and used for the D-STAR LSB-first header CRC. */
    for (i = 0u; i < length; i++) {
        crc ^= (uint16_t)data[i];
        for (j = 0u; j < 8u; j++) {
            if ((crc & 1u) != 0u) {
                crc = (uint16_t)((crc >> 1) ^ 0x8408u);
            } else {
                crc = (uint16_t)(crc >> 1);
            }
        }
    }
    return crc;
}

/* ------------------------------------------------------------------ */
/* Radio header pack/unpack                                           */
/* ------------------------------------------------------------------ */

static void pack_field(uint8_t *dst, size_t width, const char *src)
{
    size_t i;

    for (i = 0u; i < width; i++) {
        char c = (src[i] != '\0') ? src[i] : ' ';
        dst[i] = (uint8_t)c;
    }
}

static void unpack_field(const uint8_t *src, size_t width, char *dst)
{
    size_t n = width;

    /* Strip trailing space/NUL padding, keeping internal spaces. */
    while (n > 0u && (src[n - 1u] == (uint8_t)' ' || src[n - 1u] == 0u)) {
        n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void dstar_header_init(dstar_header *header)
{
    if (header == NULL) {
        return;
    }
    memset(header, 0, sizeof(*header));
    /* flags[0..2] = 0: voice, direct, no interruption, normal, NULL func. */
    header->rpt2[0] = '\0';
    header->rpt1[0] = '\0';
    header->ur[0] = '\0';
    header->my[0] = '\0';
    header->my2[0] = '\0';
}

void dstar_header_pack(const dstar_header *header,
                       uint8_t info_out[DSTAR_HEADER_INFO_BYTES])
{
    uint16_t crc;

    if (header == NULL || info_out == NULL) {
        return;
    }

    /* 41-octet layout (J7 section 4.1.1): Flag1, Flag2, Flag3, destination
     * repeater (8), departure repeater (8), companion/UR (8), own call 1
     * (8), own call 2 (4), P_FCS (2, low octet first). */
    info_out[0] = header->flags[0];
    info_out[1] = header->flags[1];
    info_out[2] = header->flags[2];
    pack_field(&info_out[3], 8u, header->rpt2);
    pack_field(&info_out[11], 8u, header->rpt1);
    pack_field(&info_out[19], 8u, header->ur);
    pack_field(&info_out[27], 8u, header->my);
    pack_field(&info_out[35], 4u, header->my2);

    crc = dstar_pfcs_crc16(info_out, 39u);
    info_out[39] = (uint8_t)(crc & 0xFFu);
    info_out[40] = (uint8_t)(crc >> 8);
}

dstar_status dstar_header_unpack(const uint8_t info[DSTAR_HEADER_INFO_BYTES],
                                 dstar_header *header)
{
    uint16_t calc;
    uint16_t stored;

    if (info == NULL || header == NULL) {
        return DSTAR_ERR_ARGUMENT;
    }

    memset(header, 0, sizeof(*header));
    memcpy(header->raw, info, DSTAR_HEADER_INFO_BYTES);
    header->flags[0] = info[0];
    header->flags[1] = info[1];
    header->flags[2] = info[2];
    unpack_field(&info[3], 8u, header->rpt2);
    unpack_field(&info[11], 8u, header->rpt1);
    unpack_field(&info[19], 8u, header->ur);
    unpack_field(&info[27], 8u, header->my);
    unpack_field(&info[35], 4u, header->my2);

    stored = (uint16_t)((uint16_t)info[39] | ((uint16_t)info[40] << 8));
    calc = dstar_pfcs_crc16(info, 39u);
    header->p_fcs = stored;
    header->crc_ok = (uint8_t)(stored == calc ? 1u : 0u);
    if (stored != calc) {
        return DSTAR_ERR_HEADER_CRC;
    }
    return DSTAR_OK;
}

/* ------------------------------------------------------------------ */
/* Convolutional encoder and hard-decision Viterbi decoder            */
/* ------------------------------------------------------------------ */

/* J7 Ver 7.0 Ap2.1/Ap2.2: rate 1/2, K=3, G1(D) = 1 + D + D^2 (odd output),
 * G2(D) = 1 + D^2 (even output), X1/X2 cleared before encoding.  With
 * X1 = previous input bit and X2 = bit before that:
 *   odd  = u ^ X1 ^ X2
 *   even = u ^ X2
 * After two zero tail bits both registers return to zero. */
void dstar_conv_encode(const uint8_t *info_bits, size_t n_info_bits,
                       uint8_t *coded_bits)
{
    uint8_t x1 = 0u;
    uint8_t x2 = 0u;
    size_t i;

    for (i = 0u; i < n_info_bits; i++) {
        uint8_t u = (uint8_t)(info_bits[i] & 1u);
        uint8_t g1 = (uint8_t)(u ^ x1 ^ x2);
        uint8_t g2 = (uint8_t)(u ^ x2);

        coded_bits[2u * i] = g1;
        coded_bits[2u * i + 1u] = g2;
        x2 = x1;
        x1 = u;
    }
}

/* State encoding: bit 1 = X1 (previous input), bit 0 = X2.
 * A transition on input u goes from ps=(x1,x2) to ns=(u,x1).
 * For each next state ns the two candidate predecessors differ only in x2,
 * so one decision bit per next state is stored per trellis step. */
uint16_t dstar_viterbi_decode(const uint8_t *coded_bits, size_t n_info_bits,
                              uint8_t *info_bits, uint8_t *survivor_workspace)
{
    const uint16_t inf = 0x3FFFu;
    uint16_t metric[4];
    uint16_t next_metric[4];
    size_t step;
    uint8_t state;

    if (n_info_bits == 0u) {
        return 0u;
    }

    metric[0] = 0u;
    metric[1] = inf;
    metric[2] = inf;
    metric[3] = inf;

    for (step = 0u; step < n_info_bits; step++) {
        uint8_t r0 = (uint8_t)(coded_bits[2u * step] & 1u);
        uint8_t r1 = (uint8_t)(coded_bits[2u * step + 1u] & 1u);
        uint8_t decisions = 0u;
        uint8_t ns;

        for (ns = 0u; ns < 4u; ns++) {
            uint8_t u = (uint8_t)((ns >> 1) & 1u);
            uint8_t x1 = (uint8_t)(ns & 1u);
            uint8_t best_bit = 0u;
            uint16_t best_metric = 0xFFFFu;
            uint8_t x2;

            for (x2 = 0u; x2 < 2u; x2++) {
                uint8_t ps = (uint8_t)((x1 << 1) | x2);
                uint8_t g1 = (uint8_t)(u ^ x1 ^ x2);
                uint8_t g2 = (uint8_t)(u ^ x2);
                uint16_t pm = metric[ps];
                uint16_t m;

                if (pm >= inf) {
                    continue;
                }
                m = (uint16_t)(pm + (uint16_t)(g1 != r0) +
                               (uint16_t)(g2 != r1));
                if (m < best_metric) {
                    best_metric = m;
                    best_bit = x2;
                }
            }

            if (best_bit != 0u) {
                decisions |= (uint8_t)(1u << ns);
            }
            next_metric[ns] = best_metric;
        }

        survivor_workspace[step] = decisions;
        metric[0] = next_metric[0];
        metric[1] = next_metric[1];
        metric[2] = next_metric[2];
        metric[3] = next_metric[3];
    }

    /* Trace back from the lowest-metric final state.  For a header whose
     * two zero tail bits were transmitted, this is state 0; leaving it
     * unconstrained lets the header layer verify the tail bits instead of
     * silently forcing them to zero. */
    state = 0u;
    {
        uint16_t best = metric[0];
        uint8_t s;
        for (s = 1u; s < 4u; s++) {
            if (metric[s] < best) {
                best = metric[s];
                state = s;
            }
        }
    }
    {
        uint8_t end_state = state;
        for (step = n_info_bits; step-- > 0u;) {
            uint8_t ns = state;
            uint8_t u = (uint8_t)((ns >> 1) & 1u);
            uint8_t dec = (uint8_t)((survivor_workspace[step] >> ns) & 1u);

            info_bits[step] = u;
            state = (uint8_t)(((ns & 1u) << 1) | dec);
        }
        return metric[end_state];
    }
}

/* ------------------------------------------------------------------ */
/* Interleaver                                                        */
/* ------------------------------------------------------------------ */

/* J7 Ver 7.0 (May 2025) Ap2.2, p.100 "interleave structure MATRIX"
 * (identical to J-old AP3).  Protocol matrix transcribed as a rule:
 *   - 24 rows (r = 0..23), 28 columns (c = 0..27);
 *   - cell (r,c) holds codeword bit index n = 24*c + r;
 *   - cells with n >= 660 do not exist: rows 0..11 have 28 entries,
 *     rows 12..23 have 27 entries, total 12*28 + 12*27 = 660.
 * Transmit (J-old AP3): fill the table down columns with the coded stream,
 * then read it across rows.  Cell (r,c) holds coded[24*c + r], so the
 * transmitted sequence is the row-major reading of those cell values.
 * Receive performs the inverse: place the received stream row-major and
 * read it down columns. */
void dstar_interleave(const uint8_t in[DSTAR_HEADER_CODED_BITS],
                      uint8_t out[DSTAR_HEADER_CODED_BITS])
{
    uint8_t tmp[DSTAR_HEADER_CODED_BITS];
    size_t r;
    size_t c;
    size_t k = 0u;

    for (r = 0u; r < 24u; r++) {
        for (c = 0u; c < 28u; c++) {
            size_t n = 24u * c + r;
            if (n < DSTAR_HEADER_CODED_BITS) {
                tmp[k++] = (uint8_t)(in[n] & 1u);
            }
        }
    }
    memcpy(out, tmp, sizeof(tmp));
}

void dstar_deinterleave(const uint8_t in[DSTAR_HEADER_CODED_BITS],
                        uint8_t out[DSTAR_HEADER_CODED_BITS])
{
    uint8_t tmp[DSTAR_HEADER_CODED_BITS];
    size_t r;
    size_t c;
    size_t k = 0u;

    for (r = 0u; r < 24u; r++) {
        for (c = 0u; c < 28u; c++) {
            size_t n = 24u * c + r;
            if (n < DSTAR_HEADER_CODED_BITS) {
                tmp[n] = (uint8_t)(in[k++] & 1u);
            }
        }
    }
    memcpy(out, tmp, sizeof(tmp));
}

/* ------------------------------------------------------------------ */
/* PN7 scrambler and slow-data mask                                   */
/* ------------------------------------------------------------------ */

/* J7 Ver 7.0 Ap1.1: S(x) = x^7 + x^4 + 1, initialisation all ones.  The
 * diagram feeds the feedback (not the scrambled data) back into the shift
 * register, making this an additive keystream XOR.  With state bit 3 and
 * bit 6 as the x^4 and x^7 taps, the first 24 keystream bits packed
 * LSB-first are 0x70, 0x4F, 0x93. */
void dstar_scrambler_init(dstar_scrambler *scrambler)
{
    if (scrambler == NULL) {
        return;
    }
    scrambler->state = DSTAR_SCRAMBLER_INIT;
}

uint8_t dstar_scrambler_next_bit(dstar_scrambler *scrambler)
{
    uint8_t state;
    uint8_t feedback;

    if (scrambler == NULL) {
        return 0u;
    }
    state = (uint8_t)(scrambler->state & 0x7Fu);
    feedback = (uint8_t)(((state >> 3) ^ (state >> 6)) & 1u);
    scrambler->state =
        (uint8_t)((((uint32_t)state << 1) & 0x7Fu) | feedback);
    return feedback;
}

void dstar_scrambler_apply(dstar_scrambler *scrambler, const uint8_t *in_bits,
                           uint8_t *out_bits, size_t n_bits)
{
    size_t i;

    if (scrambler == NULL || in_bits == NULL || out_bits == NULL) {
        return;
    }
    for (i = 0u; i < n_bits; i++) {
        out_bits[i] =
            (uint8_t)((in_bits[i] ^ dstar_scrambler_next_bit(scrambler)) & 1u);
    }
}

void dstar_slow_data_scramble(uint8_t data_bytes[DSTAR_DATA_BYTES])
{
    dstar_scrambler scrambler;
    size_t i;

    if (data_bytes == NULL) {
        return;
    }
    dstar_scrambler_init(&scrambler);
    for (i = 0u; i < DSTAR_DATA_BYTES; i++) {
        uint8_t mask = 0u;
        unsigned j;
        for (j = 0u; j < 8u; j++) {
            mask |= (uint8_t)(dstar_scrambler_next_bit(&scrambler) << j);
        }
        data_bytes[i] ^= mask;
    }
}

/* ------------------------------------------------------------------ */
/* Header coded layer                                                 */
/* ------------------------------------------------------------------ */

void dstar_header_encode_coded(const dstar_header *header,
                               uint8_t coded_out[DSTAR_HEADER_CODED_BITS])
{
    uint8_t info[DSTAR_HEADER_INFO_BYTES];
    uint8_t input_bits[DSTAR_HEADER_ENCODER_IN_BITS];
    uint8_t conv_bits[DSTAR_HEADER_CODED_BITS];
    uint8_t interleaved[DSTAR_HEADER_CODED_BITS];
    dstar_scrambler scrambler;

    if (header == NULL || coded_out == NULL) {
        return;
    }

    dstar_header_pack(header, info);
    dstar_bytes_to_bits_lsb(info, DSTAR_HEADER_INFO_BYTES, input_bits);
    input_bits[DSTAR_HEADER_INFO_BITS] = 0u;
    input_bits[DSTAR_HEADER_INFO_BITS + 1u] = 0u;

    dstar_conv_encode(input_bits, DSTAR_HEADER_ENCODER_IN_BITS, conv_bits);
    dstar_interleave(conv_bits, interleaved);
    dstar_scrambler_init(&scrambler);
    dstar_scrambler_apply(&scrambler, interleaved, coded_out,
                          DSTAR_HEADER_CODED_BITS);
}

dstar_status dstar_header_decode_coded(
    const uint8_t coded_in[DSTAR_HEADER_CODED_BITS], dstar_header *header,
    dstar_header_diag *diag)
{
    uint8_t descrambled[DSTAR_HEADER_CODED_BITS];
    uint8_t deinterleaved[DSTAR_HEADER_CODED_BITS];
    uint8_t info_bits[DSTAR_HEADER_ENCODER_IN_BITS];
    uint8_t survivor[DSTAR_HEADER_ENCODER_IN_BITS];
    uint8_t info[DSTAR_HEADER_INFO_BYTES];
    dstar_scrambler scrambler;
    dstar_status status;
    uint16_t metric;
    uint8_t tail_ok;

    if (coded_in == NULL || header == NULL) {
        return DSTAR_ERR_ARGUMENT;
    }

    dstar_scrambler_init(&scrambler);
    dstar_scrambler_apply(&scrambler, coded_in, descrambled,
                          DSTAR_HEADER_CODED_BITS);
    dstar_deinterleave(descrambled, deinterleaved);
    metric = dstar_viterbi_decode(deinterleaved, DSTAR_HEADER_ENCODER_IN_BITS,
                                  info_bits, survivor);
    dstar_bits_to_bytes_lsb(info_bits, DSTAR_HEADER_INFO_BITS, info);

    status = dstar_header_unpack(info, header);
    tail_ok = (uint8_t)((info_bits[DSTAR_HEADER_INFO_BITS] == 0u &&
                         info_bits[DSTAR_HEADER_INFO_BITS + 1u] == 0u)
                            ? 1u
                            : 0u);

    if (diag != NULL) {
        diag->path_metric = metric;
        diag->rx_fcs = header->p_fcs;
        diag->calc_fcs = dstar_pfcs_crc16(info, 39u);
        diag->crc_ok = header->crc_ok;
        diag->tail_ok = tail_ok;
    }

    if (tail_ok == 0u) {
        return DSTAR_ERR_HEADER_TAIL;
    }
    return status;
}

/* ------------------------------------------------------------------ */
/* Resynchronisation words                                            */
/* ------------------------------------------------------------------ */

dstar_resync_variant dstar_resync_classify_word(uint32_t word24)
{
    word24 &= 0xFFFFFFu;
    if (word24 == DSTAR_RESYNC_WORD) {
        return DSTAR_RESYNC_JARL;
    }
    if (word24 == DSTAR_RESYNC_WORD_INV) {
        return DSTAR_RESYNC_JARL_INV;
    }
    if (word24 == DSTAR_RESYNC_WORD_PACKED) {
        return DSTAR_RESYNC_PACKED;
    }
    if (word24 == DSTAR_RESYNC_WORD_PACKED_INV) {
        return DSTAR_RESYNC_PACKED_INV;
    }
    return DSTAR_RESYNC_NONE;
}

dstar_resync_variant dstar_resync_classify(
    const uint8_t bits[DSTAR_RESYNC_BITS])
{
    if (bits == NULL) {
        return DSTAR_RESYNC_NONE;
    }
    return dstar_resync_classify_word(
        dstar_bits_to_word_msb(bits, DSTAR_RESYNC_BITS));
}

uint8_t dstar_resync_accept_mask(dstar_resync_variant variant)
{
    switch (variant) {
    case DSTAR_RESYNC_JARL:
        return DSTAR_RESYNC_ACCEPT_JARL;
    case DSTAR_RESYNC_JARL_INV:
        return DSTAR_RESYNC_ACCEPT_JARL_INV;
    case DSTAR_RESYNC_PACKED:
        return DSTAR_RESYNC_ACCEPT_PACKED;
    case DSTAR_RESYNC_PACKED_INV:
        return DSTAR_RESYNC_ACCEPT_PACKED_INV;
    default:
        return 0u;
    }
}

/* ------------------------------------------------------------------ */
/* Streaming receiver                                                 */
/* ------------------------------------------------------------------ */

void dstar_rx_config_default(dstar_rx_config *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->polarity = DSTAR_POLARITY_NORMAL;
    cfg->resync_accept_mask = DSTAR_RESYNC_ACCEPT_ALL;
}

dstar_status dstar_rx_init(dstar_rx *rx, const dstar_rx_config *cfg)
{
    if (rx == NULL) {
        return DSTAR_ERR_ARGUMENT;
    }
    memset(rx, 0, sizeof(*rx));
    if (cfg == NULL) {
        dstar_rx_config_default(&rx->cfg);
    } else {
        if (cfg->polarity != DSTAR_POLARITY_NORMAL &&
            cfg->polarity != DSTAR_POLARITY_INVERTED) {
            return DSTAR_ERR_ARGUMENT;
        }
        rx->cfg = *cfg;
        if (rx->cfg.resync_accept_mask == 0u) {
            rx->cfg.resync_accept_mask = DSTAR_RESYNC_ACCEPT_ALL;
        }
    }
    rx->state = DSTAR_RX_SEARCH;
    rx->status = DSTAR_OK;
    return DSTAR_OK;
}

static uint8_t sync_is_alternating32(uint32_t word)
{
    return (uint8_t)((word == 0xAAAAAAAAu || word == 0x55555555u) ? 1u : 0u);
}

static uint8_t termination_matches(const uint8_t bits[DSTAR_TERMINATION_BITS])
{
    uint32_t alt = dstar_bits_to_word_msb(bits, DSTAR_TERMINATION_BITSYNC_BITS);
    uint32_t sync =
        dstar_bits_to_word_msb(bits + DSTAR_TERMINATION_BITSYNC_BITS,
                               DSTAR_FRAMESYNC_BITS);

    if (sync_is_alternating32(alt) == 0u) {
        return 0u;
    }
    if (sync != DSTAR_TERMINATION_SYNC_WORD) {
        return 0u;
    }
    if (bits[DSTAR_TERMINATION_BITS - 1u] != 0u) {
        return 0u;
    }
    return 1u;
}

static dstar_event rx_finish_frame(dstar_rx *rx)
{
    dstar_frame *frame = &rx->frame;
    uint8_t mask = rx->cfg.resync_accept_mask;
    uint32_t word;
    dstar_resync_variant variant;
    uint8_t expected;
    uint8_t i;
    dstar_event event;

    memset(frame, 0, sizeof(*frame));
    frame->index = rx->frame_index;
    frame->start_bit = rx->frame_start_bit;

    for (i = 0u; i < DSTAR_VOICE_BITS; i++) {
        frame->voice[i] = (uint8_t)(rx->frame_bits[i] & 1u);
    }
    for (i = 0u; i < DSTAR_DATA_BITS; i++) {
        frame->data_raw[i] =
            (uint8_t)(rx->frame_bits[DSTAR_VOICE_BITS + i] & 1u);
    }
    dstar_bits_to_bytes_lsb(frame->voice, DSTAR_VOICE_BITS,
                            frame->voice_bytes);

    word = dstar_bits_to_word_msb(frame->data_raw, DSTAR_DATA_BITS);
    variant = dstar_resync_classify_word(word);
    expected = (uint8_t)((rx->frame_index % DSTAR_RESYNC_INTERVAL_FRAMES == 0u)
                             ? 1u
                             : 0u);
    frame->resync_expected = expected;

    if (variant != DSTAR_RESYNC_NONE &&
        (mask & dstar_resync_accept_mask(variant)) != 0u) {
        /* Resync field replaces slow data and is unscrambled. */
        frame->is_resync = 1u;
        frame->resync_variant = (uint8_t)variant;
        frame->data_valid = 0u;
        memcpy(frame->data, frame->data_raw, DSTAR_DATA_BITS);
        dstar_bits_to_bytes_lsb(frame->data, DSTAR_DATA_BITS,
                                frame->data_bytes);
        rx->resync_frames++;
        event = DSTAR_EVT_RESYNC;
    } else {
        /* Slow data is XORed with the first 24 PN7 bits (0x70 4F 93),
         * re-initialised for every frame (J7 Ap1.3). */
        uint8_t i2;

        frame->is_resync = 0u;
        frame->resync_variant = (uint8_t)DSTAR_RESYNC_NONE;
        frame->data_valid = 1u;
        for (i2 = 0u; i2 < DSTAR_DATA_BITS; i2++) {
            frame->data[i2] = frame->data_raw[i2];
        }
        dstar_bits_to_bytes_lsb(frame->data, DSTAR_DATA_BITS,
                                frame->data_bytes);
        dstar_slow_data_scramble(frame->data_bytes);
        dstar_bytes_to_bits_lsb(frame->data_bytes, DSTAR_DATA_BYTES,
                                frame->data);
        if (expected != 0u) {
            rx->resync_missing++;
        }
        event = DSTAR_EVT_FRAME;
    }

    return event;
}

dstar_event dstar_rx_push_bit(dstar_rx *rx, uint8_t bit)
{
    uint8_t b;

    if (rx == NULL) {
        return DSTAR_EVT_ERROR;
    }
    if (rx->state == DSTAR_RX_DONE) {
        return DSTAR_EVT_NONE;
    }

    b = (uint8_t)(bit & 1u);
    if (rx->cfg.polarity == DSTAR_POLARITY_INVERTED) {
        b ^= 1u;
    }
    rx->bits_seen++;

    if (rx->state == DSTAR_RX_SEARCH) {
        uint32_t alt;
        uint32_t sync;

        rx->acq_window =
            ((rx->acq_window << 1) | (uint64_t)b) & 0x7FFFFFFFFFFFULL;
        if (rx->acq_count < 47u) {
            rx->acq_count++;
        }
        if (rx->acq_count < 47u) {
            return DSTAR_EVT_NONE;
        }

        alt = (uint32_t)((rx->acq_window >> DSTAR_FRAMESYNC_BITS) &
                         0xFFFFFFFFu);
        sync = (uint32_t)(rx->acq_window & 0x7FFFu);
        if (sync_is_alternating32(alt) == 0u) {
            return DSTAR_EVT_NONE;
        }

        if (sync == DSTAR_FRAMESYNC_WORD) {
            rx->state = DSTAR_RX_HEADER;
            rx->header_pos = 0u;
            rx->header_valid = 0u;
            rx->header_start_bit = rx->bits_seen;
            rx->acq_window = 0u;
            rx->acq_count = 0u;
            return DSTAR_EVT_NONE;
        }

        if (sync == DSTAR_FRAMESYNC_WORD_INV) {
            /* 0x09AF after an alternating preamble is the termination tail
             * or an inverted-polarity header, never a header. */
            rx->other_sync_errors++;
            rx->status = DSTAR_ERR_BAD_SYNC;
            rx->acq_window = 0u;
            rx->acq_count = 0u;
            return DSTAR_EVT_ERROR;
        }

        /* While the 15 sync bits arrive, the low 15-bit window of the
         * 47-bit register is only a partial word (preamble tail mixed with
         * sync prefix); 0x2AAA/0x5555 is a longer preamble.  Keep sliding
         * until a complete 0x7650 appears; any other word is ignored. */
        return DSTAR_EVT_NONE;
    }

    if (rx->state == DSTAR_RX_HEADER) {
        if (rx->header_pos < DSTAR_HEADER_CODED_BITS) {
            rx->header_bits[rx->header_pos++] = b;
        }
        if (rx->header_pos < DSTAR_HEADER_CODED_BITS) {
            return DSTAR_EVT_NONE;
        }

        {
            dstar_status st = dstar_header_decode_coded(
                rx->header_bits, &rx->header, &rx->header_diag);
            rx->header_pos = 0u;
            if (st == DSTAR_OK) {
                rx->header_valid = 1u;
                rx->state = DSTAR_RX_DATA;
                rx->frame_pos = 0u;
                rx->frame_index = 0u;
                rx->frames_decoded = 0u;
                rx->resync_frames = 0u;
                rx->resync_missing = 0u;
                rx->termination_seen = 0u;
                rx->frame_start_bit = rx->bits_seen;
                rx->status = DSTAR_OK;
                return DSTAR_EVT_HEADER;
            }
            rx->header_valid = 0u;
            rx->header_errors++;
            rx->header_status = st;
            rx->status = st;
            rx->state = DSTAR_RX_SEARCH;
            rx->acq_window = 0u;
            rx->acq_count = 0u;
            return DSTAR_EVT_ERROR;
        }
    }

    if (rx->state == DSTAR_RX_DATA) {
        if (rx->frame_pos == 0u) {
            rx->frame_start_bit = rx->bits_seen - 1u;
        }
        if (rx->frame_pos < DSTAR_FRAME_BITS) {
            rx->frame_bits[rx->frame_pos++] = b;
        }

        /* A 48-bit termination pattern replaces the next 96-bit frame. */
        if (rx->frame_pos == DSTAR_TERMINATION_BITS &&
            termination_matches(rx->frame_bits) != 0u) {
            rx->state = DSTAR_RX_DONE;
            rx->termination_seen = 1u;
            rx->frame_pos = 0u;
            rx->status = DSTAR_OK;
            return DSTAR_EVT_TERMINATION;
        }

        if (rx->frame_pos == DSTAR_FRAME_BITS) {
            dstar_event event = rx_finish_frame(rx);
            rx->frame_pos = 0u;
            rx->frame_index++;
            rx->frames_decoded++;
            rx->status = DSTAR_OK;
            return event;
        }
    }

    return DSTAR_EVT_NONE;
}

dstar_status dstar_parse_transmission(
    const uint8_t *bits, size_t n_bits, const dstar_rx_config *cfg,
    dstar_header *header_out, dstar_frame *frames_out, size_t max_frames,
    dstar_parse_info *info_out)
{
    dstar_rx rx;
    dstar_status init_status;
    size_t i;
    size_t total = 0u;
    size_t stored = 0u;
    dstar_status status;

    if ((bits == NULL && n_bits != 0u) ||
        (max_frames > 0u && frames_out == NULL)) {
        return DSTAR_ERR_ARGUMENT;
    }

    init_status = dstar_rx_init(&rx, cfg);
    if (init_status != DSTAR_OK) {
        return init_status;
    }

    for (i = 0u; i < n_bits; i++) {
        dstar_event event = dstar_rx_push_bit(&rx, bits[i]);
        if (event == DSTAR_EVT_FRAME || event == DSTAR_EVT_RESYNC) {
            if (frames_out != NULL && stored < max_frames) {
                frames_out[stored++] = rx.frame;
            }
            total++;
        } else if (event == DSTAR_EVT_TERMINATION) {
            break;
        }
    }

    if (rx.termination_seen != 0u && rx.header_valid != 0u) {
        status = DSTAR_OK;
    } else if (rx.header_valid == 0u) {
        if (rx.header_errors > 0u) {
            status = rx.header_status;
            if (status == DSTAR_OK) {
                status = DSTAR_ERR_HEADER_CRC;
            }
        } else if (rx.other_sync_errors > 0u) {
            status = DSTAR_ERR_BAD_SYNC;
        } else {
            status = DSTAR_ERR_NO_SYNC;
        }
    } else {
        status = DSTAR_ERR_TRUNCATED;
    }

    if (header_out != NULL && rx.header_valid != 0u) {
        *header_out = rx.header;
    }
    if (info_out != NULL) {
        memset(info_out, 0, sizeof(*info_out));
        info_out->header_valid = rx.header_valid;
        info_out->termination_seen = rx.termination_seen;
        info_out->final_state = (uint8_t)rx.state;
        info_out->header_start_bit = rx.header_start_bit;
        info_out->frames_total = (uint32_t)total;
        info_out->frames_stored = (uint32_t)stored;
        info_out->resync_total = rx.resync_frames;
        info_out->resync_missing = rx.resync_missing;
        info_out->header_errors = rx.header_errors;
        info_out->other_sync_errors = rx.other_sync_errors;
        info_out->bits_consumed = rx.bits_seen;
        info_out->status = status;
    }

    return status;
}

/* ------------------------------------------------------------------ */
/* DV transmission bitstream builder                                  */
/* ------------------------------------------------------------------ */

void dstar_tx_config_default(dstar_tx_config *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->polarity = DSTAR_POLARITY_NORMAL;
    cfg->preamble_bits = DSTAR_BITSYNC_BITS;
    cfg->resync_variant = DSTAR_RESYNC_JARL;
}

static dstar_status tx_resolve_config(const dstar_tx_config *cfg,
                                      dstar_tx_config *resolved)
{
    if (cfg == NULL) {
        dstar_tx_config_default(resolved);
    } else {
        *resolved = *cfg;
        if (resolved->preamble_bits == 0u) {
            resolved->preamble_bits = DSTAR_BITSYNC_BITS;
        }
        if (resolved->resync_variant == DSTAR_RESYNC_NONE) {
            resolved->resync_variant = DSTAR_RESYNC_JARL;
        }
    }

    if (resolved->polarity != DSTAR_POLARITY_NORMAL &&
        resolved->polarity != DSTAR_POLARITY_INVERTED) {
        return DSTAR_ERR_ARGUMENT;
    }
    if (resolved->preamble_bits < DSTAR_TX_MIN_PREAMBLE_BITS) {
        return DSTAR_ERR_ARGUMENT;
    }
    if (resolved->resync_variant != DSTAR_RESYNC_JARL &&
        resolved->resync_variant != DSTAR_RESYNC_JARL_INV &&
        resolved->resync_variant != DSTAR_RESYNC_PACKED &&
        resolved->resync_variant != DSTAR_RESYNC_PACKED_INV) {
        return DSTAR_ERR_ARGUMENT;
    }
    return DSTAR_OK;
}

static dstar_status tx_required_bits_resolved(const dstar_tx_config *cfg,
                                              size_t n_frames,
                                              size_t *n_bits_out)
{
    const size_t max_size = (size_t)-1;
    const size_t sync_header_term =
        DSTAR_FRAMESYNC_BITS + DSTAR_HEADER_CODED_BITS +
        DSTAR_TERMINATION_BITS;
    size_t fixed;

    if (n_frames == 0u) {
        return DSTAR_ERR_ARGUMENT;
    }
    if (cfg->preamble_bits > max_size - sync_header_term) {
        return DSTAR_ERR_ARGUMENT;
    }
    fixed = cfg->preamble_bits + sync_header_term;
    if (n_frames > (max_size - fixed) / DSTAR_FRAME_BITS) {
        return DSTAR_ERR_ARGUMENT;
    }
    *n_bits_out = fixed + n_frames * DSTAR_FRAME_BITS;
    return DSTAR_OK;
}

dstar_status dstar_tx_required_bits(const dstar_tx_config *cfg,
                                    size_t n_frames, size_t *n_bits_out)
{
    dstar_tx_config resolved;
    dstar_status status;

    if (n_bits_out == NULL) {
        return DSTAR_ERR_ARGUMENT;
    }
    *n_bits_out = 0u;
    status = tx_resolve_config(cfg, &resolved);
    if (status != DSTAR_OK) {
        return status;
    }
    return tx_required_bits_resolved(&resolved, n_frames, n_bits_out);
}

static void tx_write_alternating(uint8_t *out, size_t n_bits)
{
    size_t i;

    for (i = 0u; i < n_bits; i++) {
        out[i] = (uint8_t)((i & 1u) == 0u ? 1u : 0u);
    }
}

static uint32_t tx_resync_word(dstar_resync_variant variant)
{
    switch (variant) {
    case DSTAR_RESYNC_JARL_INV:
        return DSTAR_RESYNC_WORD_INV;
    case DSTAR_RESYNC_PACKED:
        return DSTAR_RESYNC_WORD_PACKED;
    case DSTAR_RESYNC_PACKED_INV:
        return DSTAR_RESYNC_WORD_PACKED_INV;
    case DSTAR_RESYNC_JARL:
    default:
        return DSTAR_RESYNC_WORD;
    }
}

dstar_status dstar_tx_build_transmission(
    const dstar_header *header, const dstar_tx_frame *frames, size_t n_frames,
    const dstar_tx_config *cfg, uint8_t *out_bits, size_t out_capacity,
    size_t *n_bits_out)
{
    dstar_tx_config resolved;
    dstar_status status;
    size_t required = 0u;
    size_t pos = 0u;
    size_t i;
    size_t f;
    uint8_t coded[DSTAR_HEADER_CODED_BITS];
    uint32_t resync_word;

    if (n_bits_out != NULL) {
        *n_bits_out = 0u;
    }
    if (header == NULL || frames == NULL || out_bits == NULL) {
        return DSTAR_ERR_ARGUMENT;
    }
    status = tx_resolve_config(cfg, &resolved);
    if (status != DSTAR_OK) {
        return status;
    }
    status = tx_required_bits_resolved(&resolved, n_frames, &required);
    if (status != DSTAR_OK) {
        return status;
    }
    if (out_capacity < required) {
        if (n_bits_out != NULL) {
            *n_bits_out = required;
        }
        return DSTAR_ERR_BUFFER;
    }

    tx_write_alternating(&out_bits[pos], resolved.preamble_bits);
    pos += resolved.preamble_bits;

    dstar_word_to_bits_msb(DSTAR_FRAMESYNC_WORD, DSTAR_FRAMESYNC_BITS,
                           &out_bits[pos]);
    pos += DSTAR_FRAMESYNC_BITS;

    dstar_header_encode_coded(header, coded);
    memcpy(&out_bits[pos], coded, DSTAR_HEADER_CODED_BITS);
    pos += DSTAR_HEADER_CODED_BITS;

    resync_word = tx_resync_word(resolved.resync_variant);
    for (f = 0u; f < n_frames; f++) {
        for (i = 0u; i < DSTAR_VOICE_BITS; i++) {
            out_bits[pos++] = (uint8_t)(frames[f].voice[i] & 1u);
        }

        if ((f % DSTAR_RESYNC_INTERVAL_FRAMES) == 0u) {
            dstar_word_to_bits_msb(resync_word, DSTAR_RESYNC_BITS,
                                   &out_bits[pos]);
            pos += DSTAR_RESYNC_BITS;
        } else {
            uint8_t data[DSTAR_DATA_BYTES];

            memcpy(data, frames[f].data, DSTAR_DATA_BYTES);
            dstar_slow_data_scramble(data);
            dstar_bytes_to_bits_lsb(data, DSTAR_DATA_BYTES, &out_bits[pos]);
            pos += DSTAR_DATA_BITS;
        }
    }

    tx_write_alternating(&out_bits[pos], DSTAR_TERMINATION_BITSYNC_BITS);
    pos += DSTAR_TERMINATION_BITSYNC_BITS;
    dstar_word_to_bits_msb(DSTAR_TERMINATION_SYNC_WORD, DSTAR_FRAMESYNC_BITS,
                           &out_bits[pos]);
    pos += DSTAR_FRAMESYNC_BITS;
    out_bits[pos++] = 0u;

    if (resolved.polarity == DSTAR_POLARITY_INVERTED) {
        for (i = 0u; i < pos; i++) {
            out_bits[i] ^= 1u;
        }
    }

    if (n_bits_out != NULL) {
        *n_bits_out = pos;
    }
    return DSTAR_OK;
}

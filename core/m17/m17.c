/*
 * m17.c - Clean-room M17 protocol engine (receive-first) for RadioFoundry RT-4D.
 *
 * SPDX-License-Identifier: MIT
 *
 * Written from the M17 Protocol Specification 2.2.0 (prose, tables and
 * equations only).  No GPL implementation, no specification code listing and
 * no third-party M17 stack was consulted.  No Codec 2 or other vocoder code is
 * present.  Portable C99; no heap allocation; no mutable static state.
 */
#include "m17.h"

#include <string.h>

/* ------------------------------------------------------------------------- */
/* Protocol constant tables                                                   */
/* ------------------------------------------------------------------------- */

/* Sync burst symbols indexed by m17_frame_type_t (spec 2.4). */
static const int8_t M17_SYNC_SYMBOLS[4][8] = {
    {3, 3, 3, 3, -3, -3, 3, -3},    /* LSF    0x55F7 */
    {-3, 3, -3, -3, 3, 3, 3, 3},    /* BERT   0xDF55 */
    {-3, -3, -3, -3, 3, 3, -3, 3},  /* Stream 0xFF5D */
    {3, -3, 3, 3, -3, -3, -3, -3}   /* Packet 0x75FF */
};

static const uint16_t M17_SYNC_WORDS[4] = {
    M17_LSF_SYNC, M17_BERT_SYNC, M17_STREAM_SYNC, M17_PACKET_SYNC
};

static const char *const M17_FRAME_NAMES[4] = {
    "LSF", "BERT", "Stream", "Packet"
};

/* 46-byte randomizer sequence (spec Appendix B). */
static const uint8_t M17_RANDOMIZER[46] = {
    0xD6, 0xB5, 0xE2, 0x30, 0x82, 0xFF, 0x84, 0x62, 0xBA, 0x4E, 0x96, 0x90,
    0xD8, 0x98, 0xDD, 0x5D, 0x0C, 0xC8, 0x52, 0x43, 0x91, 0x1D, 0xF8, 0x6E,
    0x68, 0x2F, 0x35, 0xDA, 0x14, 0xEA, 0xCD, 0x76, 0x19, 0x8D, 0xD5, 0x80,
    0xD1, 0x33, 0x87, 0x13, 0x57, 0x18, 0x2D, 0x29, 0x78, 0xC3
};

/* Extended Golay(24,12) parity rows P (spec Appendix D, G = [I12 | P]).
 * Each 12-bit row holds the 11 check bits (bits 11..1) and the even parity
 * bit (bit 0) contributed by one data bit. */
static const uint16_t M17_GOLAY_P[12] = {
    0xC75, 0x63B, 0xF68, 0x7B4, 0x3DA, 0xD99,
    0x6CD, 0x367, 0xDC6, 0xA97, 0x93E, 0x8EB
};

#define M17_BASE40_POW9  0xEE6B28000000ULL /* 40^9, reserved single address */
#define M17_BASE40_HASH  0xEE6B28000000ULL /* offset added to hash addresses  */
#define M17_EXT_START    0xF46109000000ULL /* first non-hash extended address */
#define M17_BROADCAST    0xFFFFFFFFFFFFULL

/* ------------------------------------------------------------------------- */
/* Error strings                                                              */
/* ------------------------------------------------------------------------- */

const char *m17_strerror(int status)
{
    switch (status) {
    case M17_OK: return "ok";
    case M17_ERR_ARG: return "invalid argument";
    case M17_ERR_SYNC: return "sync mismatch";
    case M17_ERR_CRC: return "CRC mismatch";
    case M17_ERR_GOLAY: return "Golay word uncorrectable";
    case M17_ERR_FEC: return "FEC decode failure";
    case M17_ERR_PACKET_MODE: return "packet mode unsupported";
    case M17_ERR_ENCRYPTED: return "encrypted stream unsupported";
    case M17_ERR_RESERVED_TYPE: return "reserved/unsupported TYPE or address";
    case M17_ERR_SIGNED_STREAM: return "signed stream unsupported";
    case M17_ERR_LATE_ENTRY: return "LSF not yet available (late entry)";
    case M17_ERR_TIMEOUT: return "stream timeout";
    case M17_ERR_RANGE: return "value out of range";
    default: return "unknown error";
    }
}

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

void m17_bytes_to_bits(const uint8_t *bytes, size_t nbytes, uint8_t *bits)
{
    size_t i;

    if (!bytes || !bits)
        return;
    for (i = 0; i < nbytes; i++) {
        unsigned b;
        for (b = 0; b < 8; b++)
            bits[i * 8 + b] = (uint8_t)((bytes[i] >> (7 - b)) & 1u);
    }
}

void m17_bits_to_bytes(const uint8_t *bits, size_t nbits, uint8_t *bytes)
{
    size_t nbytes, i;

    if (!bits || !bytes)
        return;
    nbytes = (nbits + 7) / 8;
    memset(bytes, 0, nbytes);
    for (i = 0; i < nbits; i++) {
        if (bits[i] & 1u)
            bytes[i / 8] |= (uint8_t)(1u << (7 - (i % 8)));
    }
}

/* ------------------------------------------------------------------------- */
/* CRC-16                                                                     */
/* ------------------------------------------------------------------------- */

uint16_t m17_crc16_update(uint16_t crc, uint8_t byte)
{
    unsigned i;

    crc ^= (uint16_t)((uint16_t)byte << 8);
    for (i = 0; i < 8; i++) {
        if (crc & 0x8000u)
            crc = (uint16_t)((crc << 1) ^ 0x5935u);
        else
            crc = (uint16_t)(crc << 1);
    }
    return crc;
}

uint16_t m17_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu;
    size_t i;

    if (!data)
        return crc;
    for (i = 0; i < len; i++)
        crc = m17_crc16_update(crc, data[i]);
    return crc;
}

bool m17_lsf_crc_residue_ok(const uint8_t raw[M17_LSF_BYTES])
{
    if (!raw)
        return false;
    return m17_crc16(raw, M17_LSF_BYTES) == 0;
}

/* ------------------------------------------------------------------------- */
/* Frame types, sync, preamble, EoT, dibits/symbols                           */
/* ------------------------------------------------------------------------- */

const char *m17_frame_type_name(m17_frame_type_t type)
{
    if ((int)type < 0 || (int)type > 3)
        return "Unknown";
    return M17_FRAME_NAMES[type];
}

uint16_t m17_sync_word(m17_frame_type_t type)
{
    if ((int)type < 0 || (int)type > 3)
        return 0;
    return M17_SYNC_WORDS[type];
}

int m17_sync_type(uint16_t sync)
{
    int i;

    for (i = 0; i < 4; i++) {
        if (M17_SYNC_WORDS[i] == sync)
            return i;
    }
    return -1;
}

int m17_frame_type_from_sync(uint16_t sync, m17_frame_type_t *out)
{
    int t = m17_sync_type(sync);

    if (t < 0)
        return M17_ERR_SYNC;
    if (out)
        *out = (m17_frame_type_t)t;
    return M17_OK;
}

int m17_sync_to_symbols(m17_frame_type_t type, int8_t out[8])
{
    if (!out || (int)type < 0 || (int)type > 3)
        return M17_ERR_ARG;
    memcpy(out, M17_SYNC_SYMBOLS[type], 8);
    return M17_OK;
}

int m17_sync_from_symbols(const int8_t sym[8], unsigned max_errors,
                          m17_frame_type_t *type, unsigned *errors)
{
    unsigned best_err = 9;
    int best = -1;
    bool tie = false;
    int t, i;

    if (!sym)
        return M17_ERR_ARG;
    if (max_errors > 8)
        max_errors = 8;

    for (t = 0; t < 4; t++) {
        unsigned err = 0;
        for (i = 0; i < 8; i++) {
            if (sym[i] != M17_SYNC_SYMBOLS[t][i])
                err++;
        }
        if (err < best_err) {
            best_err = err;
            best = t;
            tie = false;
        } else if (err == best_err && best >= 0) {
            tie = true;
        }
    }

    if (best < 0 || tie || best_err > max_errors) {
        if (errors)
            *errors = best_err;
        return M17_ERR_SYNC;
    }
    if (type)
        *type = (m17_frame_type_t)best;
    if (errors)
        *errors = best_err;
    return M17_OK;
}

int m17_preamble_generate(m17_frame_type_t following, int8_t *out,
                          size_t symbol_count)
{
    int8_t first;
    size_t i;

    if (!out)
        return M17_ERR_ARG;
    if (following != M17_FRAME_LSF && following != M17_FRAME_BERT)
        return M17_ERR_ARG;
    if (symbol_count < M17_PREAMBLE_MIN_SYMBOLS || (symbol_count & 1u) != 0)
        return M17_ERR_ARG;

    first = (following == M17_FRAME_LSF) ? 3 : -3;
    for (i = 0; i < symbol_count; i++)
        out[i] = ((i & 1u) == 0) ? first : (int8_t)(-first);
    return M17_OK;
}

int m17_preamble_validate(const int8_t *sym, size_t symbol_count,
                          m17_frame_type_t following)
{
    int8_t first, last_expected;
    size_t i;

    if (!sym)
        return M17_ERR_ARG;
    if (following != M17_FRAME_LSF && following != M17_FRAME_BERT)
        return M17_ERR_ARG;
    if (symbol_count < M17_PREAMBLE_MIN_SYMBOLS || (symbol_count & 1u) != 0)
        return M17_ERR_SYNC;

    first = (following == M17_FRAME_LSF) ? 3 : -3;
    for (i = 0; i < symbol_count; i++) {
        int8_t expect = ((i & 1u) == 0) ? first : (int8_t)(-first);
        if (sym[i] != expect)
            return M17_ERR_SYNC;
    }

    /* Last preamble symbol must oppose the first following sync symbol. */
    last_expected = (int8_t)(-M17_SYNC_SYMBOLS[following][0]);
    if (sym[symbol_count - 1] != last_expected)
        return M17_ERR_SYNC;
    return M17_OK;
}

void m17_eot_generate(int8_t out[M17_EOT_SYMBOLS])
{
    static const int8_t pat[8] = {3, 3, 3, 3, 3, 3, -3, 3};
    size_t i;

    if (!out)
        return;
    for (i = 0; i < M17_EOT_SYMBOLS; i++)
        out[i] = pat[i % 8];
}

bool m17_eot_validate(const int8_t sym[M17_EOT_SYMBOLS])
{
    static const int8_t pat[8] = {3, 3, 3, 3, 3, 3, -3, 3};
    size_t i;

    if (!sym)
        return false;
    for (i = 0; i < M17_EOT_SYMBOLS; i++) {
        if (sym[i] != pat[i % 8])
            return false;
    }
    return true;
}

int8_t m17_dibit_to_symbol(uint8_t dibit)
{
    static const int8_t map[4] = {1, 3, -1, -3};

    return map[dibit & 3u];
}

uint8_t m17_symbol_to_dibit(int8_t symbol)
{
    switch (symbol) {
    case 1: return 0;
    case 3: return 1;
    case -1: return 2;
    case -3: return 3;
    default: return 0xFFu;
    }
}

void m17_frame_to_symbols(const uint8_t frame[M17_FRAME_BYTES],
                          int8_t sym[M17_FRAME_SYMBOLS])
{
    size_t i;

    if (!frame || !sym)
        return;
    for (i = 0; i < M17_FRAME_BYTES; i++) {
        sym[i * 4 + 0] = m17_dibit_to_symbol((uint8_t)((frame[i] >> 6) & 3u));
        sym[i * 4 + 1] = m17_dibit_to_symbol((uint8_t)((frame[i] >> 4) & 3u));
        sym[i * 4 + 2] = m17_dibit_to_symbol((uint8_t)((frame[i] >> 2) & 3u));
        sym[i * 4 + 3] = m17_dibit_to_symbol((uint8_t)(frame[i] & 3u));
    }
}

int m17_frame_from_symbols(const int8_t sym[M17_FRAME_SYMBOLS],
                           uint8_t frame[M17_FRAME_BYTES])
{
    size_t i;

    if (!sym || !frame)
        return M17_ERR_ARG;
    for (i = 0; i < M17_FRAME_BYTES; i++) {
        uint8_t d0 = m17_symbol_to_dibit(sym[i * 4 + 0]);
        uint8_t d1 = m17_symbol_to_dibit(sym[i * 4 + 1]);
        uint8_t d2 = m17_symbol_to_dibit(sym[i * 4 + 2]);
        uint8_t d3 = m17_symbol_to_dibit(sym[i * 4 + 3]);

        if (d0 == 0xFFu || d1 == 0xFFu || d2 == 0xFFu || d3 == 0xFFu)
            return M17_ERR_ARG;
        frame[i] = (uint8_t)((d0 << 6) | (d1 << 4) | (d2 << 2) | d3);
    }
    return M17_OK;
}

/* ------------------------------------------------------------------------- */
/* Convolutional encoder (K=5, rate 1/2) and Viterbi decoder                  */
/* ------------------------------------------------------------------------- */

/* State layout before an input bit: bit0 = x[n-1], bit1 = x[n-2],
 * bit2 = x[n-3], bit3 = x[n-4].  After input b the new state is
 * ((state << 1) & 0xF) | b. */
static void conv_outputs(unsigned state, uint8_t bit, uint8_t *g1, uint8_t *g2)
{
    unsigned s = state & 0xFu;
    uint8_t b = (uint8_t)(bit & 1u);

    /* G1 = 1 + D^3 + D^4 ; G2 = 1 + D + D^2 + D^4 */
    *g1 = (uint8_t)(b ^ ((s >> 2) & 1u) ^ ((s >> 3) & 1u));
    *g2 = (uint8_t)(b ^ (s & 1u) ^ ((s >> 1) & 1u) ^ ((s >> 3) & 1u));
}

void m17_conv_encode(const uint8_t *in_bits, size_t in_len, uint8_t *out_bits)
{
    size_t total, i;
    unsigned state = 0;

    if (!in_bits || !out_bits)
        return;
    total = in_len + 4;
    for (i = 0; i < total; i++) {
        uint8_t b = (i < in_len) ? (uint8_t)(in_bits[i] & 1u) : 0;
        uint8_t g1, g2;

        conv_outputs(state, b, &g1, &g2);
        out_bits[i * 2 + 0] = g1;
        out_bits[i * 2 + 1] = g2;
        state = ((state << 1) & 0xFu) | b;
    }
}

static unsigned branch_cost(int8_t sample, uint8_t expected)
{
    unsigned hard;

    if (sample < 0)
        return 0; /* erasure: no information */
    hard = (sample != 0) ? 1u : 0u;
    return (hard == (unsigned)(expected & 1u)) ? 0u : 1u;
}

int m17_viterbi_decode(const int8_t *in_bits, size_t in_len, uint8_t *out_bits,
                       size_t out_cap, size_t *out_len, uint32_t *metric_out)
{
    enum { NSTATES = 16, INF = 0x3FFFu };
    uint8_t trace[M17_VITERBI_MAX_STEPS][2];
    uint16_t pm[NSTATES], next_pm[NSTATES];
    size_t steps, t;
    unsigned ns, cur;
    int p;

    if (!in_bits || !out_bits || in_len == 0 || (in_len & 1u) != 0)
        return M17_ERR_ARG;
    steps = in_len / 2;
    if (steps > M17_VITERBI_MAX_STEPS || out_cap < steps)
        return M17_ERR_RANGE;

    for (ns = 0; ns < NSTATES; ns++)
        pm[ns] = INF;
    pm[0] = 0;

    for (t = 0; t < steps; t++) {
        int8_t s0 = in_bits[t * 2 + 0];
        int8_t s1 = in_bits[t * 2 + 1];
        uint8_t choice0 = 0, choice1 = 0;

        for (ns = 0; ns < NSTATES; ns++) {
            uint8_t b = (uint8_t)(ns & 1u);
            uint16_t best = INF;
            uint8_t best_p = 0;

            next_pm[ns] = INF;
            for (p = 0; p < 2; p++) {
                unsigned ps = (ns >> 1) | ((unsigned)p << 3);
                uint8_t g1, g2;
                uint16_t cost;

                if (pm[ps] >= INF)
                    continue;
                conv_outputs(ps, b, &g1, &g2);
                cost = (uint16_t)(pm[ps] + branch_cost(s0, g1) +
                                  branch_cost(s1, g2));
                if (cost < best) {
                    best = cost;
                    best_p = (uint8_t)p;
                }
            }
            next_pm[ns] = best;
            if (ns < 8) {
                if (best_p)
                    choice0 |= (uint8_t)(1u << ns);
            } else {
                if (best_p)
                    choice1 |= (uint8_t)(1u << (ns - 8));
            }
        }
        trace[t][0] = choice0;
        trace[t][1] = choice1;
        memcpy(pm, next_pm, sizeof(pm));
    }

    /* Require zero start state (already enforced by initial metrics) and
     * zero end state (all four tail bits zero). */
    if (pm[0] >= INF)
        return M17_ERR_FEC;

    cur = 0;
    for (t = steps; t-- > 0;) {
        uint8_t b = (uint8_t)(cur & 1u);
        unsigned choice;

        out_bits[t] = b;
        choice = (trace[t][cur >> 3] >> (cur & 7u)) & 1u;
        cur = (cur >> 1) | (choice << 3);
    }
    if (cur != 0)
        return M17_ERR_FEC;

    if (out_len)
        *out_len = steps;
    if (metric_out)
        *metric_out = pm[0];
    return M17_OK;
}

/* ------------------------------------------------------------------------- */
/* Puncturing, interleaving, randomizer                                       */
/* ------------------------------------------------------------------------- */

static unsigned p1_keep(size_t index) /* 61-entry P1 pattern, repeated */
{
    size_t i = index % 61u;

    if (i == 0)
        return 1;
    switch ((i - 1) % 4u) {
    case 1: return 0;
    default: return 1;
    }
    /* Sequence per group of four: 1, 0, 1, 1 */
}

static unsigned p2_keep(size_t index) /* every 12th bit dropped */
{
    return ((index % 12u) == 11u) ? 0u : 1u;
}

void m17_puncture_p1(const uint8_t in_bits[M17_LSF_CODED_BITS],
                     uint8_t out_bits[M17_LSF_PUNCTURED_BITS])
{
    size_t i, k = 0;

    if (!in_bits || !out_bits)
        return;
    for (i = 0; i < M17_LSF_CODED_BITS; i++) {
        if (p1_keep(i) && k < M17_LSF_PUNCTURED_BITS)
            out_bits[k++] = (uint8_t)(in_bits[i] & 1u);
    }
}

void m17_depuncture_p1(const uint8_t in_bits[M17_LSF_PUNCTURED_BITS],
                       int8_t out_bits[M17_LSF_CODED_BITS])
{
    size_t i, k = 0;

    if (!in_bits || !out_bits)
        return;
    for (i = 0; i < M17_LSF_CODED_BITS; i++) {
        if (p1_keep(i) && k < M17_LSF_PUNCTURED_BITS)
            out_bits[i] = (int8_t)(in_bits[k++] & 1u);
        else
            out_bits[i] = -1;
    }
}

void m17_puncture_p2(const uint8_t in_bits[M17_STREAM_CODED_BITS],
                     uint8_t out_bits[M17_STREAM_PUNCTURED_BITS])
{
    size_t i, k = 0;

    if (!in_bits || !out_bits)
        return;
    for (i = 0; i < M17_STREAM_CODED_BITS; i++) {
        if (p2_keep(i) && k < M17_STREAM_PUNCTURED_BITS)
            out_bits[k++] = (uint8_t)(in_bits[i] & 1u);
    }
}

void m17_depuncture_p2(const uint8_t in_bits[M17_STREAM_PUNCTURED_BITS],
                       int8_t out_bits[M17_STREAM_CODED_BITS])
{
    size_t i, k = 0;

    if (!in_bits || !out_bits)
        return;
    for (i = 0; i < M17_STREAM_CODED_BITS; i++) {
        if (p2_keep(i) && k < M17_STREAM_PUNCTURED_BITS)
            out_bits[i] = (int8_t)(in_bits[k++] & 1u);
        else
            out_bits[i] = -1;
    }
}

size_t m17_interleave_index(size_t input_index)
{
    size_t x = input_index % M17_PAYLOAD_BITS;

    return (45u * x + 92u * x * x) % M17_PAYLOAD_BITS;
}

void m17_interleave(const uint8_t in_bits[M17_PAYLOAD_BITS],
                    uint8_t out_bits[M17_PAYLOAD_BITS])
{
    size_t x;

    if (!in_bits || !out_bits)
        return;
    for (x = 0; x < M17_PAYLOAD_BITS; x++)
        out_bits[m17_interleave_index(x)] = (uint8_t)(in_bits[x] & 1u);
}

void m17_deinterleave(const uint8_t in_bits[M17_PAYLOAD_BITS],
                      uint8_t out_bits[M17_PAYLOAD_BITS])
{
    size_t x;

    if (!in_bits || !out_bits)
        return;
    for (x = 0; x < M17_PAYLOAD_BITS; x++)
        out_bits[x] = (uint8_t)(in_bits[m17_interleave_index(x)] & 1u);
}

uint8_t m17_randomizer_byte(size_t index)
{
    return M17_RANDOMIZER[index % 46u];
}

void m17_randomize_bits(const uint8_t in_bits[M17_PAYLOAD_BITS],
                        uint8_t out_bits[M17_PAYLOAD_BITS])
{
    size_t i;

    if (!in_bits || !out_bits)
        return;
    for (i = 0; i < M17_PAYLOAD_BITS; i++) {
        uint8_t mask = (uint8_t)((M17_RANDOMIZER[i >> 3] >> (7 - (i & 7u))) & 1u);
        out_bits[i] = (uint8_t)((in_bits[i] ^ mask) & 1u);
    }
}

void m17_derandomize_bits(const uint8_t in_bits[M17_PAYLOAD_BITS],
                          uint8_t out_bits[M17_PAYLOAD_BITS])
{
    m17_randomize_bits(in_bits, out_bits);
}

/* ------------------------------------------------------------------------- */
/* Extended Golay(24,12)                                                      */
/* ------------------------------------------------------------------------- */

uint32_t m17_golay_encode(uint32_t data12)
{
    uint32_t d = data12 & 0xFFFu;
    uint16_t par = 0;
    unsigned i;

    for (i = 0; i < 12; i++) {
        if (d & (1u << (11 - i)))
            par ^= M17_GOLAY_P[i];
    }
    return (d << 12) | par;
}

static unsigned popcount24(uint32_t v)
{
    unsigned n = 0;

    v &= 0xFFFFFFu;
    while (v) {
        n += (unsigned)(v & 1u);
        v >>= 1;
    }
    return n;
}

/* Parity bit j (0..11) maps to syndrome bit j; data bit j (12..23)
 * corresponds to row (23 - j) of P. */
static uint16_t golay_col(unsigned bit)
{
    if (bit < 12)
        return (uint16_t)(1u << bit);
    return M17_GOLAY_P[23 - bit];
}

static uint16_t golay_syndrome24(uint32_t cw)
{
    uint16_t s = 0;
    unsigned j = 0;
    uint32_t c = cw & 0xFFFFFFu;

    while (c) {
        if (c & 1u)
            s ^= golay_col(j);
        c >>= 1;
        j++;
    }
    return s;
}

int m17_golay_decode(uint32_t codeword24, uint32_t *data12,
                     uint8_t *corrections)
{
    uint32_t cw = codeword24 & 0xFFFFFFu;
    uint16_t s = golay_syndrome24(cw);
    uint32_t mask = 0;
    unsigned found = 0;
    unsigned i, j, k;

    if (data12)
        *data12 = 0;
    if (corrections)
        *corrections = 0;
    if (s == 0) {
        if (data12)
            *data12 = cw >> 12;
        return M17_OK;
    }

    for (i = 0; i < 24; i++) {
        if (golay_col(i) == s) {
            mask = 1u << i;
            found++;
        }
    }
    for (i = 0; i < 24; i++) {
        for (j = i + 1; j < 24; j++) {
            if ((uint16_t)(golay_col(i) ^ golay_col(j)) == s) {
                mask = (1u << i) | (1u << j);
                found++;
            }
        }
    }
    for (i = 0; i < 24; i++) {
        for (j = i + 1; j < 24; j++) {
            uint16_t ij = (uint16_t)(golay_col(i) ^ golay_col(j));
            for (k = j + 1; k < 24; k++) {
                if ((uint16_t)(ij ^ golay_col(k)) == s) {
                    mask = (1u << i) | (1u << j) | (1u << k);
                    found++;
                }
            }
        }
    }

    if (found != 1)
        return M17_ERR_GOLAY; /* uncorrectable (0) or ambiguous (>1) */

    cw ^= mask;
    if (golay_syndrome24(cw) != 0)
        return M17_ERR_GOLAY;
    if (data12)
        *data12 = cw >> 12;
    if (corrections)
        *corrections = (uint8_t)popcount24(mask);
    return M17_OK;
}

/* ------------------------------------------------------------------------- */
/* Address encoding                                                           */
/* ------------------------------------------------------------------------- */

static int m17_char_value(char c, unsigned *val)
{
    if (c >= 'A' && c <= 'Z')
        *val = (unsigned)(c - 'A' + 1);
    else if (c >= 'a' && c <= 'z')
        *val = (unsigned)(c - 'a' + 1);
    else if (c >= '0' && c <= '9')
        *val = (unsigned)(c - '0' + 27);
    else if (c == '-')
        *val = 37;
    else if (c == '/')
        *val = 38;
    else if (c == '.')
        *val = 39;
    else if (c == ' ')
        *val = 0;
    else
        return M17_ERR_ARG;
    return M17_OK;
}

static int base40_decode_text(const char *s, size_t max_chars, uint64_t *out)
{
    size_t len, i;
    uint64_t value = 0;

    if (!s || !out)
        return M17_ERR_ARG;
    len = strlen(s);
    if (len == 0 || len > max_chars)
        return M17_ERR_ARG;
    for (i = len; i-- > 0;) {
        unsigned v;

        if (m17_char_value(s[i], &v) != M17_OK)
            return M17_ERR_ARG;
        value = value * 40u + v;
    }
    if (value == 0)
        return M17_ERR_ARG; /* empty or all spaces */
    if (value >= M17_BASE40_POW9)
        return M17_ERR_ARG;
    *out = value;
    return M17_OK;
}

int m17_address_encode(const char *text, uint8_t out[6])
{
    uint64_t addr;
    size_t len;
    int i;

    if (!text || !out)
        return M17_ERR_ARG;
    len = strlen(text);
    if (len == 0 || len > 9)
        return M17_ERR_ARG;

    /* "@ALL" in any case is the broadcast address. */
    if (len == 4 && text[0] == '@') {
        char c1 = text[1], c2 = text[2], c3 = text[3];
        if (c1 >= 'a' && c1 <= 'z') c1 = (char)(c1 - 'a' + 'A');
        if (c2 >= 'a' && c2 <= 'z') c2 = (char)(c2 - 'a' + 'A');
        if (c3 >= 'a' && c3 <= 'z') c3 = (char)(c3 - 'a' + 'A');
        if (c1 == 'A' && c2 == 'L' && c3 == 'L')
            addr = M17_BROADCAST;
        else
            return M17_ERR_ARG;
    } else if (text[0] == '#') {
        uint64_t v = 0;
        if (base40_decode_text(text + 1, 8, &v) != M17_OK)
            return M17_ERR_ARG;
        addr = v + M17_BASE40_HASH;
    } else {
        if (base40_decode_text(text, 9, &addr) != M17_OK)
            return M17_ERR_ARG;
    }

    for (i = 5; i >= 0; i--) {
        out[i] = (uint8_t)(addr & 0xFFu);
        addr >>= 8;
    }
    return M17_OK;
}

int m17_address_decode(const uint8_t addr[6], char out[10])
{
    static const char alphabet[41] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";
    uint64_t value = 0;
    size_t n = 0;
    int i;

    if (!addr || !out)
        return M17_ERR_ARG;
    out[0] = '\0';
    for (i = 0; i < 6; i++)
        value = (value << 8) | addr[i];

    if (value == M17_BROADCAST) {
        memcpy(out, "@ALL", 5);
        return M17_OK;
    }
    if (value == 0 || value == M17_BASE40_POW9 || value >= M17_EXT_START)
        return M17_ERR_RESERVED_TYPE;

    if (value > M17_BASE40_POW9) {
        value -= M17_BASE40_POW9;
        out[n++] = '#';
    }
    while (value != 0) {
        unsigned digit = (unsigned)(value % 40u);
        if (n >= 9)
            return M17_ERR_RANGE; /* nine characters max, including '#' */
        out[n++] = alphabet[digit];
        value /= 40u;
    }
    if (n == 0)
        return M17_ERR_RESERVED_TYPE;
    out[n] = '\0';
    return M17_OK;
}

/* ------------------------------------------------------------------------- */
/* TYPE and LSF                                                               */
/* ------------------------------------------------------------------------- */

void m17_type_decode(uint16_t raw, m17_type_t *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->raw = raw;
    out->stream_mode = (raw & 0x0001u) != 0;
    out->data_type = (uint8_t)((raw >> 1) & 0x3u);
    out->enc_type = (uint8_t)((raw >> 3) & 0x3u);
    out->enc_subtype = (uint8_t)((raw >> 5) & 0x3u);
    out->meta_type = out->enc_subtype;
    out->can = (uint8_t)((raw >> 7) & 0xFu);
    out->signed_stream = (raw & 0x0800u) != 0;
    out->reserved_bits = (uint8_t)((raw >> 12) & 0xFu);
}

uint16_t m17_type_encode(const m17_type_t *in)
{
    uint16_t raw;

    if (!in)
        return 0;
    raw = 0;
    if (in->stream_mode)
        raw |= 0x0001u;
    raw |= (uint16_t)((in->data_type & 0x3u) << 1);
    raw |= (uint16_t)((in->enc_type & 0x3u) << 3);
    raw |= (uint16_t)((in->enc_subtype & 0x3u) << 5);
    raw |= (uint16_t)((in->can & 0xFu) << 7);
    if (in->signed_stream)
        raw |= 0x0800u;
    raw |= (uint16_t)((in->reserved_bits & 0xFu) << 12);
    return raw;
}

int m17_lsf_encode(const m17_lsf_t *lsf, uint8_t raw[M17_LSF_BYTES])
{
    uint16_t crc;

    if (!lsf || !raw)
        return M17_ERR_ARG;
    memcpy(raw, lsf->dst, 6);
    memcpy(raw + 6, lsf->src, 6);
    wr_be16(raw + 12, lsf->type);
    memcpy(raw + 14, lsf->meta, 14);
    crc = m17_crc16(raw, M17_LSF_INFO_BYTES);
    wr_be16(raw + 28, crc);
    return M17_OK;
}

int m17_lsf_parse(const uint8_t raw[M17_LSF_BYTES], m17_lsf_t *out)
{
    uint16_t calc, got;

    if (!raw || !out)
        return M17_ERR_ARG;
    memset(out, 0, sizeof(*out));
    memcpy(out->dst, raw, 6);
    memcpy(out->src, raw + 6, 6);
    out->type = rd_be16(raw + 12);
    memcpy(out->meta, raw + 14, 14);
    got = rd_be16(raw + 28);
    out->crc = got;
    calc = m17_crc16(raw, M17_LSF_INFO_BYTES);
    return (calc == got) ? M17_OK : M17_ERR_CRC;
}

int m17_lsf_check_stream(const m17_lsf_t *lsf, m17_type_t *type_out)
{
    m17_type_t t;

    if (!lsf)
        return M17_ERR_ARG;
    m17_type_decode(lsf->type, &t);
    if (type_out)
        *type_out = t;

    if (!t.stream_mode)
        return M17_ERR_PACKET_MODE;
    if (t.enc_type == M17_ENC_SCRAMBLER || t.enc_type == M17_ENC_AES)
        return M17_ERR_ENCRYPTED;
    if (t.enc_type == M17_ENC_RESERVED)
        return M17_ERR_RESERVED_TYPE;
    if (t.data_type == M17_DATA_RESERVED)
        return M17_ERR_RESERVED_TYPE;
    if (t.signed_stream)
        return M17_ERR_SIGNED_STREAM;
    return M17_OK;
}

/* ------------------------------------------------------------------------- */
/* LSF frame encode/decode                                                    */
/* ------------------------------------------------------------------------- */

int m17_lsf_frame_encode_raw(const uint8_t raw[M17_LSF_BYTES],
                             uint8_t frame[M17_FRAME_BYTES])
{
    uint8_t bits240[M17_LSF_BITS];
    uint8_t coded[M17_LSF_CODED_BITS];
    uint8_t punct[M17_LSF_PUNCTURED_BITS];
    uint8_t inter[M17_PAYLOAD_BITS];
    uint8_t rnd[M17_PAYLOAD_BITS];

    if (!raw || !frame)
        return M17_ERR_ARG;
    m17_bytes_to_bits(raw, M17_LSF_BYTES, bits240);
    m17_conv_encode(bits240, M17_LSF_BITS, coded);
    m17_puncture_p1(coded, punct);
    m17_interleave(punct, inter);
    m17_randomize_bits(inter, rnd);
    wr_be16(frame, M17_LSF_SYNC);
    m17_bits_to_bytes(rnd, M17_PAYLOAD_BITS, frame + 2);
    return M17_OK;
}

int m17_lsf_frame_encode(const m17_lsf_t *lsf,
                         uint8_t frame[M17_FRAME_BYTES])
{
    uint8_t raw[M17_LSF_BYTES];
    int st;

    if (!lsf || !frame)
        return M17_ERR_ARG;
    st = m17_lsf_encode(lsf, raw);
    if (st != M17_OK)
        return st;
    return m17_lsf_frame_encode_raw(raw, frame);
}

int m17_lsf_frame_decode(const uint8_t frame[M17_FRAME_BYTES],
                         m17_lsf_t *out)
{
    uint8_t rnd[M17_PAYLOAD_BITS];
    uint8_t inter[M17_PAYLOAD_BITS];
    uint8_t punct[M17_LSF_PUNCTURED_BITS];
    int8_t soft[M17_LSF_CODED_BITS];
    uint8_t dec[M17_LSF_BITS + 4];
    uint8_t bytes[M17_LSF_BYTES];
    size_t dec_len = 0;
    int st;

    if (!frame || !out)
        return M17_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (rd_be16(frame) != M17_LSF_SYNC)
        return M17_ERR_SYNC;

    m17_bytes_to_bits(frame + 2, M17_PAYLOAD_BYTES, rnd);
    m17_derandomize_bits(rnd, inter);
    m17_deinterleave(inter, punct);
    m17_depuncture_p1(punct, soft);
    st = m17_viterbi_decode(soft, M17_LSF_CODED_BITS, dec, sizeof(dec),
                            &dec_len, NULL);
    if (st != M17_OK || dec_len != M17_LSF_BITS + 4)
        return M17_ERR_FEC;
    /* Four flush bits are guaranteed zero by the forced zero end state. */
    m17_bits_to_bytes(dec, M17_LSF_BITS, bytes);
    return m17_lsf_parse(bytes, out);
}

int m17_lsf_frame_decode_stream(const uint8_t frame[M17_FRAME_BYTES],
                                m17_lsf_t *out, m17_type_t *type_out)
{
    int st;

    if (!out)
        return M17_ERR_ARG;
    st = m17_lsf_frame_decode(frame, out);
    if (st != M17_OK)
        return st;
    return m17_lsf_check_stream(out, type_out);
}

/* ------------------------------------------------------------------------- */
/* LICH and stream contents                                                   */
/* ------------------------------------------------------------------------- */

int m17_lich_pack(const uint8_t raw_lsf[M17_LSF_BYTES], uint8_t lich_cnt,
                  uint8_t lich[M17_LICH_BYTES])
{
    if (!raw_lsf || !lich)
        return M17_ERR_ARG;
    if (lich_cnt > 5)
        return M17_ERR_ARG;
    memcpy(lich, raw_lsf + (size_t)lich_cnt * 5u, 5);
    lich[5] = (uint8_t)((lich_cnt & 0x7u) << 5); /* reserved bits zero */
    return M17_OK;
}

uint8_t m17_lich_cnt(const uint8_t lich[M17_LICH_BYTES])
{
    if (!lich)
        return 0;
    return (uint8_t)((lich[5] >> 5) & 0x7u);
}

void m17_lich_encode_bits(const uint8_t lich[M17_LICH_BYTES],
                          uint8_t out_bits[M17_LICH_CODED_BITS])
{
    uint8_t bits48[M17_LICH_BITS];
    unsigned g, b;

    if (!lich || !out_bits)
        return;
    m17_bytes_to_bits(lich, M17_LICH_BYTES, bits48);
    for (g = 0; g < 4; g++) {
        uint32_t data = 0;
        uint32_t cw;

        for (b = 0; b < 12; b++)
            data = (data << 1) | bits48[g * 12 + b];
        cw = m17_golay_encode(data);
        for (b = 0; b < 24; b++)
            out_bits[g * 24 + b] = (uint8_t)((cw >> (23 - b)) & 1u);
    }
}

int m17_lich_decode_bits(const uint8_t in_bits[M17_LICH_CODED_BITS],
                         uint8_t lich[M17_LICH_BYTES],
                         uint8_t errors_out[4])
{
    uint8_t bits48[M17_LICH_BITS];
    unsigned g, b;
    int first_err = M17_OK;

    if (!in_bits || !lich)
        return M17_ERR_ARG;
    memset(bits48, 0, sizeof(bits48));
    if (errors_out)
        memset(errors_out, 0, 4);

    for (g = 0; g < 4; g++) {
        uint32_t cw = 0, data = 0;
        uint8_t corr = 0;
        int st;

        for (b = 0; b < 24; b++)
            cw = (cw << 1) | (uint32_t)(in_bits[g * 24 + b] & 1u);
        st = m17_golay_decode(cw, &data, &corr);
        if (errors_out)
            errors_out[g] = corr;
        if (st != M17_OK) {
            if (first_err == M17_OK)
                first_err = st;
            continue; /* leave this 12-bit group zeroed */
        }
        for (b = 0; b < 12; b++)
            bits48[g * 12 + b] = (uint8_t)((data >> (11 - b)) & 1u);
    }
    m17_bits_to_bytes(bits48, M17_LICH_BITS, lich);
    return first_err;
}

void m17_stream_contents_encode(uint16_t fn,
                                const uint8_t payload[M17_STREAM_PAYLOAD_BYTES],
                                uint8_t out_type3[M17_STREAM_PUNCTURED_BITS])
{
    uint8_t bits144[M17_STREAM_TYPE1_BITS];
    uint8_t coded[M17_STREAM_CODED_BITS];
    unsigned i;

    if (!payload || !out_type3)
        return;
    for (i = 0; i < 16; i++)
        bits144[i] = (uint8_t)((fn >> (15 - i)) & 1u);
    m17_bytes_to_bits(payload, M17_STREAM_PAYLOAD_BYTES, bits144 + 16);
    m17_conv_encode(bits144, M17_STREAM_TYPE1_BITS, coded);
    m17_puncture_p2(coded, out_type3);
}

int m17_stream_contents_decode(
    const uint8_t in_type3[M17_STREAM_PUNCTURED_BITS], uint16_t *fn,
    uint8_t payload[M17_STREAM_PAYLOAD_BYTES])
{
    int8_t soft[M17_STREAM_CODED_BITS];
    uint8_t dec[M17_STREAM_TYPE1_BITS + 4];
    uint8_t bytes[18];
    size_t dec_len = 0;
    int st;
    unsigned i;

    if (!in_type3 || !fn || !payload)
        return M17_ERR_ARG;
    m17_depuncture_p2(in_type3, soft);
    st = m17_viterbi_decode(soft, M17_STREAM_CODED_BITS, dec, sizeof(dec),
                            &dec_len, NULL);
    if (st != M17_OK || dec_len != M17_STREAM_TYPE1_BITS + 4)
        return M17_ERR_FEC;
    for (i = 0; i < 4; i++) {
        if (dec[M17_STREAM_TYPE1_BITS + i] != 0)
            return M17_ERR_FEC;
    }
    m17_bits_to_bytes(dec, M17_STREAM_TYPE1_BITS, bytes);
    *fn = rd_be16(bytes);
    memcpy(payload, bytes + 2, M17_STREAM_PAYLOAD_BYTES);
    return M17_OK;
}

int m17_stream_frame_encode(
    const uint8_t raw_lsf[M17_LSF_BYTES], uint8_t lich_cnt, uint16_t fn,
    const uint8_t payload[M17_STREAM_PAYLOAD_BYTES],
    uint8_t frame[M17_FRAME_BYTES])
{
    uint8_t lich[M17_LICH_BYTES];
    uint8_t lich_bits[M17_LICH_CODED_BITS];
    uint8_t type3[M17_STREAM_PUNCTURED_BITS];
    uint8_t combined[M17_PAYLOAD_BITS];
    uint8_t inter[M17_PAYLOAD_BITS];
    uint8_t rnd[M17_PAYLOAD_BITS];
    int st;

    if (!raw_lsf || !payload || !frame)
        return M17_ERR_ARG;
    st = m17_lich_pack(raw_lsf, lich_cnt, lich);
    if (st != M17_OK)
        return st;
    m17_lich_encode_bits(lich, lich_bits);
    m17_stream_contents_encode(fn, payload, type3);
    memcpy(combined, lich_bits, M17_LICH_CODED_BITS);
    memcpy(combined + M17_LICH_CODED_BITS, type3, M17_STREAM_PUNCTURED_BITS);
    m17_interleave(combined, inter);
    m17_randomize_bits(inter, rnd);
    wr_be16(frame, M17_STREAM_SYNC);
    m17_bits_to_bytes(rnd, M17_PAYLOAD_BITS, frame + 2);
    return M17_OK;
}

int m17_stream_frame_encode_lsf(
    const m17_lsf_t *lsf, uint8_t lich_cnt, uint16_t fn,
    const uint8_t payload[M17_STREAM_PAYLOAD_BYTES],
    uint8_t frame[M17_FRAME_BYTES])
{
    uint8_t raw[M17_LSF_BYTES];
    int st;

    if (!lsf || !payload || !frame)
        return M17_ERR_ARG;
    st = m17_lsf_encode(lsf, raw);
    if (st != M17_OK)
        return st;
    return m17_stream_frame_encode(raw, lich_cnt, fn, payload, frame);
}

int m17_stream_frame_decode(const uint8_t frame[M17_FRAME_BYTES],
                            m17_stream_frame_t *out)
{
    uint8_t rnd[M17_PAYLOAD_BITS];
    uint8_t inter[M17_PAYLOAD_BITS];
    uint8_t combined[M17_PAYLOAD_BITS];
    int st;

    if (!frame || !out)
        return M17_ERR_ARG;
    memset(out, 0, sizeof(*out));
    out->frame_type = M17_FRAME_STREAM;
    if (rd_be16(frame) != M17_STREAM_SYNC)
        return M17_ERR_SYNC;

    m17_bytes_to_bits(frame + 2, M17_PAYLOAD_BYTES, rnd);
    m17_derandomize_bits(rnd, inter);
    m17_deinterleave(inter, combined);

    st = m17_lich_decode_bits(combined, out->lich, out->lich_errors);
    out->lich_errors_total = (uint8_t)(out->lich_errors[0] + out->lich_errors[1] +
                                       out->lich_errors[2] + out->lich_errors[3]);
    memcpy(out->lich_chunk, out->lich, 5);
    out->lich_cnt = m17_lich_cnt(out->lich);
    out->lich_reserved = (uint8_t)(out->lich[5] & 0x1Fu);
    if (st != M17_OK)
        return st;

    st = m17_stream_contents_decode(combined + M17_LICH_CODED_BITS, &out->fn,
                                    out->payload);
    if (st != M17_OK) {
        memset(out->payload, 0, sizeof(out->payload));
        return st;
    }
    out->seq = (uint16_t)(out->fn & 0x7FFFu);
    out->end_of_stream = (out->fn & 0x8000u) != 0;
    return M17_OK;
}

/* ------------------------------------------------------------------------- */
/* Late entry                                                                 */
/* ------------------------------------------------------------------------- */

void m17_late_entry_init(m17_late_entry_t *le)
{
    if (!le)
        return;
    memset(le, 0, sizeof(*le));
}

int m17_late_entry_push_chunk(m17_late_entry_t *le, uint8_t lich_cnt,
                              const uint8_t chunk[5])
{
    uint8_t raw[M17_LSF_BYTES];
    uint16_t calc;
    unsigned n;
    int st;

    if (!le || !chunk)
        return M17_ERR_ARG;
    if (lich_cnt > 5)
        return M17_ERR_ARG;
    memcpy(le->chunks[lich_cnt], chunk, 5);
    le->have_mask |= (uint8_t)(1u << lich_cnt);

    if (le->have_mask != 0x3Fu) {
        le->have_all = false;
        le->ready = false;
        return M17_OK;
    }

    le->have_all = true;
    for (n = 0; n < 6; n++)
        memcpy(raw + n * 5u, le->chunks[n], 5);
    calc = m17_crc16(raw, M17_LSF_INFO_BYTES);
    le->crc_calc = calc;
    st = m17_lsf_parse(raw, &le->lsf);
    if (st != M17_OK) {
        le->crc_ok = false;
        le->ready = false;
        return st;
    }
    le->crc_ok = true;
    le->ready = true;
    return M17_OK;
}

int m17_late_entry_push(m17_late_entry_t *le,
                        const uint8_t lich[M17_LICH_BYTES])
{
    uint8_t cnt;

    if (!le || !lich)
        return M17_ERR_ARG;
    cnt = m17_lich_cnt(lich);
    if (cnt > 5)
        return M17_ERR_ARG;
    return m17_late_entry_push_chunk(le, cnt, lich);
}

/* ------------------------------------------------------------------------- */
/* Stream receive session                                                     */
/* ------------------------------------------------------------------------- */

void m17_stream_rx_init(m17_stream_rx_t *rx)
{
    if (!rx)
        return;
    memset(rx, 0, sizeof(*rx));
    m17_late_entry_init(&rx->late);
}

void m17_stream_rx_reset(m17_stream_rx_t *rx)
{
    m17_stream_rx_init(rx);
}

int m17_stream_rx_set_lsf(m17_stream_rx_t *rx, const m17_lsf_t *lsf)
{
    int st;

    if (!rx || !lsf)
        return M17_ERR_ARG;
    m17_stream_rx_reset(rx);
    rx->lsf = *lsf;
    rx->have_lsf = true;
    rx->lsf_from_late_entry = false;
    st = m17_lsf_check_stream(&rx->lsf, &rx->type);
    rx->lsf_status = st;
    rx->lsf_supported = (st == M17_OK);
    rx->active = rx->lsf_supported;
    return st;
}

static void stream_fill_lsf_fields(const m17_stream_rx_t *rx,
                                   m17_stream_event_t *ev)
{
    ev->lsf_known = rx->have_lsf;
    ev->lsf_supported = rx->lsf_supported;
    ev->lsf_from_late_entry = rx->lsf_from_late_entry;
}

int m17_stream_rx_frame(m17_stream_rx_t *rx, const uint8_t frame[M17_FRAME_BYTES],
                        m17_stream_event_t *ev)
{
    m17_stream_frame_t sf;
    int st;

    if (!rx || !frame || !ev)
        return M17_ERR_ARG;
    memset(ev, 0, sizeof(*ev));

    /* A Stream sync burst counts as a received frame even if decoding fails. */
    if (rd_be16(frame) != M17_STREAM_SYNC) {
        ev->status = M17_ERR_SYNC;
        return M17_ERR_SYNC;
    }
    ev->sync_seen = true;
    rx->frames_received++;
    rx->missed_periods = 0;

    st = m17_stream_frame_decode(frame, &sf);
    ev->fn = sf.fn;
    ev->seq = sf.seq;
    ev->end_of_stream = sf.end_of_stream;
    ev->lich_cnt = sf.lich_cnt;
    memcpy(ev->lich, sf.lich, M17_LICH_BYTES);
    ev->lich_errors_total = sf.lich_errors_total;

    if (st != M17_OK) {
        ev->frame_decoded = false;
        ev->payload_valid = false;
        ev->status = st;
        stream_fill_lsf_fields(rx, ev);
        return st;
    }

    ev->frame_decoded = true;
    rx->frames_decoded++;
    memcpy(ev->payload, sf.payload, M17_STREAM_PAYLOAD_BYTES);

    /* Late entry: collect LSF chunks from LICH until a full CRC-valid LSF
     * has been rebuilt, then apply the same TYPE policy as a direct LSF. */
    if (!rx->have_lsf && sf.lich_cnt <= 5) {
        int lst = m17_late_entry_push(&rx->late, sf.lich);

        (void)lst; /* M17_ERR_CRC leaves the collector running */
        if (rx->late.ready) {
            rx->lsf = rx->late.lsf;
            rx->have_lsf = true;
            rx->lsf_from_late_entry = true;
            st = m17_lsf_check_stream(&rx->lsf, &rx->type);
            rx->lsf_status = st;
            rx->lsf_supported = (st == M17_OK);
            rx->active = rx->lsf_supported;
        }
    }

    stream_fill_lsf_fields(rx, ev);

    if (rx->have_lsf && !rx->lsf_supported) {
        memset(ev->payload, 0, sizeof(ev->payload));
        ev->payload_valid = false;
        ev->status = rx->lsf_status;
        return rx->lsf_status;
    }
    if (!rx->have_lsf || !rx->active) {
        memset(ev->payload, 0, sizeof(ev->payload));
        ev->payload_valid = false;
        ev->status = M17_ERR_LATE_ENTRY;
        return M17_ERR_LATE_ENTRY;
    }

    if (rx->have_last_seq) {
        uint16_t delta = (uint16_t)((sf.seq - rx->last_seq) & 0x7FFFu);
        if (delta > 1) {
            ev->gap_detected = true;
            ev->missed_frames = (uint16_t)(delta - 1);
        }
    }
    rx->last_seq = sf.seq;
    rx->have_last_seq = true;

    ev->payload_valid = true;
    ev->status = M17_OK;
    rx->frames_delivered++;

    if (sf.end_of_stream) {
        ev->end_of_stream = true;
        stream_fill_lsf_fields(rx, ev);
        m17_stream_rx_reset(rx); /* stream ends with FN bit 15 set */
    }
    return M17_OK;
}

int m17_stream_rx_lost(m17_stream_rx_t *rx)
{
    if (!rx)
        return M17_ERR_ARG;
    if (!rx->have_lsf && rx->late.have_mask == 0)
        return M17_OK; /* nothing in progress */

    if (rx->missed_periods < 0xFFu)
        rx->missed_periods++;
    if (rx->missed_periods >= 6u) {
        m17_stream_rx_reset(rx);
        return M17_ERR_TIMEOUT;
    }
    return M17_OK;
}

/* ------------------------------------------------------------------------- */
/* Transmit transmission builder                                              */
/* ------------------------------------------------------------------------- */

static int tx_normalize_preamble(size_t *symbols)
{
    size_t n = (*symbols == 0) ? M17_TX_DEFAULT_PREAMBLE_SYMBOLS : *symbols;

    if (n < M17_PREAMBLE_MIN_SYMBOLS || (n & 1u) != 0)
        return M17_ERR_ARG;
    *symbols = n;
    return M17_OK;
}

int m17_tx_symbol_count(const m17_tx_config_t *cfg, size_t *out_symbols)
{
    size_t pre, frames_sym;

    if (!cfg || !out_symbols || cfg->frame_count == 0)
        return M17_ERR_ARG;
    pre = cfg->preamble_symbols;
    if (tx_normalize_preamble(&pre) != M17_OK)
        return M17_ERR_ARG;
    if (cfg->frame_count > (SIZE_MAX / M17_FRAME_SYMBOLS) - 2u)
        return M17_ERR_RANGE;
    /* LSF + frame_count streams + EoT. */
    frames_sym = (cfg->frame_count + 2u) * M17_FRAME_SYMBOLS;
    if (pre > SIZE_MAX - frames_sym)
        return M17_ERR_RANGE;
    *out_symbols = pre + frames_sym;
    return M17_OK;
}

int m17_tx_byte_count(const m17_tx_config_t *cfg, size_t *out_bytes)
{
    size_t pre, frames_bytes;

    if (!cfg || !out_bytes || cfg->frame_count == 0)
        return M17_ERR_ARG;
    pre = cfg->preamble_symbols;
    if (tx_normalize_preamble(&pre) != M17_OK)
        return M17_ERR_ARG;
    if ((pre & 3u) != 0)
        return M17_ERR_ARG;
    if (cfg->frame_count > (SIZE_MAX / M17_FRAME_BYTES) - 2u)
        return M17_ERR_RANGE;
    /* Preamble + LSF + frame_count streams + EoT. */
    frames_bytes = (cfg->frame_count + 2u) * M17_FRAME_BYTES;
    if (pre / 4u > SIZE_MAX - frames_bytes)
        return M17_ERR_RANGE;
    *out_bytes = pre / 4u + frames_bytes;
    return M17_OK;
}

static uint16_t tx_frame_fn(const m17_tx_config_t *cfg, size_t index)
{
    uint16_t seq = (uint16_t)(((size_t)cfg->start_seq + index) & 0x7FFFu);
    uint16_t fn = seq;

    if (cfg->end_of_stream && index + 1u == cfg->frame_count)
        fn |= 0x8000u;
    return fn;
}

int m17_tx_build_symbols(const m17_tx_config_t *cfg, int8_t *out_symbols,
                         size_t out_cap, size_t *out_len)
{
    uint8_t frame[M17_FRAME_BYTES];
    size_t pre, need, total, i;
    int st;

    if (!cfg || !out_symbols)
        return M17_ERR_ARG;
    if (!cfg->lsf || !cfg->payloads || cfg->frame_count == 0)
        return M17_ERR_ARG;
    if (cfg->start_seq > 0x7FFFu)
        return M17_ERR_ARG;
    pre = cfg->preamble_symbols;
    st = tx_normalize_preamble(&pre);
    if (st != M17_OK)
        return st;
    st = m17_lsf_check_stream(cfg->lsf, NULL);
    if (st != M17_OK)
        return st;
    st = m17_tx_symbol_count(cfg, &need);
    if (st != M17_OK)
        return st;
    if (out_cap < need)
        return M17_ERR_RANGE;

    st = m17_preamble_generate(M17_FRAME_LSF, out_symbols, pre);
    if (st != M17_OK)
        return st;
    st = m17_lsf_frame_encode(cfg->lsf, frame);
    if (st != M17_OK)
        return st;
    m17_frame_to_symbols(frame, out_symbols + pre);
    total = pre + M17_FRAME_SYMBOLS;

    for (i = 0; i < cfg->frame_count; i++) {
        const uint8_t *payload = cfg->payloads + i * M17_STREAM_PAYLOAD_BYTES;
        uint8_t lich_cnt = (uint8_t)(i % 6u);
        uint16_t fn = tx_frame_fn(cfg, i);

        st = m17_stream_frame_encode_lsf(cfg->lsf, lich_cnt, fn, payload,
                                         frame);
        if (st != M17_OK)
            return st;
        m17_frame_to_symbols(frame, out_symbols + total);
        total += M17_FRAME_SYMBOLS;
    }

    m17_eot_generate(out_symbols + total);
    total += M17_EOT_SYMBOLS;
    if (out_len)
        *out_len = total;
    return M17_OK;
}

int m17_tx_build_bytes(const m17_tx_config_t *cfg, uint8_t *out_bytes,
                       size_t out_cap, size_t *out_len)
{
    size_t pre, need, total, i, b;
    int st;

    if (!cfg || !out_bytes)
        return M17_ERR_ARG;
    if (!cfg->lsf || !cfg->payloads || cfg->frame_count == 0)
        return M17_ERR_ARG;
    if (cfg->start_seq > 0x7FFFu)
        return M17_ERR_ARG;
    pre = cfg->preamble_symbols;
    st = tx_normalize_preamble(&pre);
    if (st != M17_OK)
        return st;
    if ((pre & 3u) != 0)
        return M17_ERR_ARG;
    st = m17_lsf_check_stream(cfg->lsf, NULL);
    if (st != M17_OK)
        return st;
    st = m17_tx_byte_count(cfg, &need);
    if (st != M17_OK)
        return st;
    if (out_cap < need)
        return M17_ERR_RANGE;

    total = 0;
    for (b = 0; b < pre / 4u; b++)
        out_bytes[total++] = 0x77u; /* +3,-3,+3,-3 -> 01 11 01 11 */
    st = m17_lsf_frame_encode(cfg->lsf, out_bytes + total);
    if (st != M17_OK)
        return st;
    total += M17_FRAME_BYTES;

    for (i = 0; i < cfg->frame_count; i++) {
        const uint8_t *payload = cfg->payloads + i * M17_STREAM_PAYLOAD_BYTES;
        uint8_t lich_cnt = (uint8_t)(i % 6u);
        uint16_t fn = tx_frame_fn(cfg, i);

        st = m17_stream_frame_encode_lsf(cfg->lsf, lich_cnt, fn, payload,
                                         out_bytes + total);
        if (st != M17_OK)
            return st;
        total += M17_FRAME_BYTES;
    }

    for (b = 0; b < M17_EOT_SYMBOLS / 8u; b++) {
        out_bytes[total++] = 0x55u;
        out_bytes[total++] = 0x5Du;
    }
    if (out_len)
        *out_len = total;
    return M17_OK;
}

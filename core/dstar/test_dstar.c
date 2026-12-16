/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The RadioFoundry Authors
 *
 * Host tests for the clean-room D-STAR DV framing/header engine.
 */
#include "dstar.h"

#include <stdio.h>
#include <string.h>

#define TX_MAX_BITS 16384u
#define MAX_FRAMES 80u

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

#define RUN_TEST(fn)                                                         \
    do {                                                                     \
        unsigned before = g_failures;                                        \
        fn();                                                                \
        printf("[%s] %s\n", g_failures == before ? "PASS" : "FAIL", #fn);    \
    } while (0)

/* Deterministic xorshift32 PRNG for test vectors. */
static uint32_t g_prng = 0x12345678u;

static uint32_t prng_next(void)
{
    uint32_t x = g_prng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_prng = x;
    return x;
}

static void fill_random_bits(uint8_t *bits, size_t n)
{
    size_t i;
    for (i = 0u; i < n; i++) {
        bits[i] = (uint8_t)(prng_next() & 1u);
    }
}

static void invert_bits(uint8_t *bits, size_t n)
{
    size_t i;
    for (i = 0u; i < n; i++) {
        bits[i] ^= 1u;
    }
}

static void set_str(char *dst, const char *src)
{
    strcpy(dst, src); /* test literals only */
}

/* Standard test header: voice, via repeater, with callsigns. */
static void make_header(dstar_header *h)
{
    dstar_header_init(h);
    h->flags[0] = DSTAR_FLAG1_REPEATER | DSTAR_FLAG1_FUNC_NULL;
    h->flags[1] = 0x00u;
    h->flags[2] = 0x00u;
    set_str(h->rpt2, "K5TIT B");
    set_str(h->rpt1, "K5TIT A");
    set_str(h->ur, "CQCQCQ");
    set_str(h->my, "W1ABC");
    set_str(h->my2, " /P");
}

/* Encode arbitrary 41 info octets (including a deliberately bad P_FCS)
 * into the 660-bit on-air protected header block. */
static void encode_info_air(const uint8_t info[DSTAR_HEADER_INFO_BYTES],
                            uint8_t coded_out[DSTAR_HEADER_CODED_BITS])
{
    uint8_t in_bits[DSTAR_HEADER_ENCODER_IN_BITS];
    uint8_t conv[DSTAR_HEADER_CODED_BITS];
    uint8_t ilv[DSTAR_HEADER_CODED_BITS];
    dstar_scrambler sc;

    dstar_bytes_to_bits_lsb(info, DSTAR_HEADER_INFO_BYTES, in_bits);
    in_bits[328] = 0u;
    in_bits[329] = 0u;
    dstar_conv_encode(in_bits, DSTAR_HEADER_ENCODER_IN_BITS, conv);
    dstar_interleave(conv, ilv);
    dstar_scrambler_init(&sc);
    dstar_scrambler_apply(&sc, ilv, coded_out, DSTAR_HEADER_CODED_BITS);
}

/* Build a synthetic DV transmission from already-encoded header bits.
 * resync_words may be NULL; a zero entry for a resync slot selects the
 * JARL left-to-right word 0xAAB468. */
static size_t tx_build_coded(const uint8_t coded_header[DSTAR_HEADER_CODED_BITS],
                             const uint8_t *voice_bits, const uint8_t *slow_bytes,
                             size_t n_frames, size_t preamble_bits,
                             const uint32_t *resync_words, int invert_polarity,
                             int with_termination, uint8_t *out)
{
    size_t pos = 0u;
    size_t i;
    size_t f;

    for (i = 0u; i < preamble_bits; i++) {
        out[pos++] = (uint8_t)((i & 1u) == 0u ? 1u : 0u);
    }
    dstar_word_to_bits_msb(DSTAR_FRAMESYNC_WORD, DSTAR_FRAMESYNC_BITS, &out[pos]);
    pos += DSTAR_FRAMESYNC_BITS;

    memcpy(&out[pos], coded_header, DSTAR_HEADER_CODED_BITS);
    pos += DSTAR_HEADER_CODED_BITS;

    for (f = 0u; f < n_frames; f++) {
        memcpy(&out[pos], &voice_bits[f * DSTAR_VOICE_BITS], DSTAR_VOICE_BITS);
        pos += DSTAR_VOICE_BITS;

        if ((f % DSTAR_RESYNC_INTERVAL_FRAMES) == 0u) {
            uint32_t word = (resync_words != NULL) ? resync_words[f] : 0u;
            if (word == 0u) {
                word = DSTAR_RESYNC_WORD;
            }
            dstar_word_to_bits_msb(word, DSTAR_RESYNC_BITS, &out[pos]);
            pos += DSTAR_RESYNC_BITS;
        } else {
            uint8_t raw[DSTAR_DATA_BYTES] = {
                slow_bytes[f * DSTAR_DATA_BYTES + 0u],
                slow_bytes[f * DSTAR_DATA_BYTES + 1u],
                slow_bytes[f * DSTAR_DATA_BYTES + 2u]
            };
            dstar_slow_data_scramble(raw);
            dstar_bytes_to_bits_lsb(raw, DSTAR_DATA_BYTES, &out[pos]);
            pos += DSTAR_DATA_BITS;
        }
    }

    if (with_termination) {
        for (i = 0u; i < DSTAR_TERMINATION_BITSYNC_BITS; i++) {
            out[pos++] = (uint8_t)((i & 1u) == 0u ? 1u : 0u);
        }
        dstar_word_to_bits_msb(DSTAR_TERMINATION_SYNC_WORD,
                               DSTAR_FRAMESYNC_BITS, &out[pos]);
        pos += DSTAR_FRAMESYNC_BITS;
        out[pos++] = 0u;
    }

    if (invert_polarity) {
        invert_bits(out, pos);
    }
    return pos;
}

static size_t tx_build(const dstar_header *hdr, const uint8_t *voice_bits,
                       const uint8_t *slow_bytes, size_t n_frames,
                       size_t preamble_bits, const uint32_t *resync_words,
                       int invert_polarity, int with_termination, uint8_t *out)
{
    uint8_t coded[DSTAR_HEADER_CODED_BITS];
    dstar_header_encode_coded(hdr, coded);
    return tx_build_coded(coded, voice_bits, slow_bytes, n_frames,
                          preamble_bits, resync_words, invert_polarity,
                          with_termination, out);
}

/* ------------------------------------------------------------------ */

static void test_bit_helpers(void)
{
    const uint8_t bytes[4] = { 0x01u, 0x80u, 0xA5u, 0x3Cu };
    uint8_t bits[32];
    uint8_t packed[4];
    uint8_t twelve[12];
    uint8_t wbits[32];
    uint8_t rbits[DSTAR_RESYNC_BITS];
    uint8_t rbytes[DSTAR_DATA_BYTES];
    static const char jarl_pattern[] = "101010101011010001101000";
    unsigned i;

    dstar_bytes_to_bits_lsb(bytes, 4u, bits);
    CHECK(bits[0] == 1u && bits[1] == 0u && bits[7] == 0u);
    CHECK(bits[8] == 0u && bits[15] == 1u);
    CHECK(bits[16] == 1u && bits[17] == 0u && bits[18] == 1u &&
          bits[19] == 0u && bits[20] == 0u && bits[21] == 1u &&
          bits[22] == 0u && bits[23] == 1u);
    dstar_bits_to_bytes_lsb(bits, 32u, packed);
    CHECK(memcmp(packed, bytes, 4u) == 0);

    memset(twelve, 1, sizeof(twelve));
    memset(packed, 0xAA, sizeof(packed));
    dstar_bits_to_bytes_lsb(twelve, 12u, packed);
    CHECK(packed[0] == 0xFFu && packed[1] == 0x0Fu);

    dstar_word_to_bits_msb(DSTAR_FRAMESYNC_WORD, 15u, wbits);
    CHECK(dstar_bits_to_word_msb(wbits, 15u) == 0x7650u);
    CHECK(wbits[0] == 1u && wbits[1] == 1u && wbits[2] == 1u &&
          wbits[3] == 0u && wbits[14] == 0u);
    dstar_word_to_bits_msb(DSTAR_FRAMESYNC_WORD_INV, 15u, wbits);
    CHECK(dstar_bits_to_word_msb(wbits, 15u) == 0x09AFu);

    dstar_word_to_bits_msb(DSTAR_RESYNC_WORD, 24u, rbits);
    for (i = 0u; i < 24u; i++) {
        CHECK(rbits[i] == (uint8_t)(jarl_pattern[i] - '0'));
    }
    dstar_bits_to_bytes_lsb(rbits, 24u, rbytes);
    CHECK(rbytes[0] == 0x55u && rbytes[1] == 0x2Du && rbytes[2] == 0x16u);

    CHECK(DSTAR_HEADER_OPENING_BITS == 739u);
    CHECK(DSTAR_FRAME_BITS == DSTAR_VOICE_BITS + DSTAR_DATA_BITS);
    CHECK(DSTAR_RESYNC_INTERVAL_BITS == 2016u);
    CHECK(DSTAR_RESYNC_INTERVAL_FRAMES * DSTAR_FRAME_BITS == 2016u);
    CHECK(DSTAR_FRAME_MS * DSTAR_BIT_RATE_BPS / 1000u == DSTAR_FRAME_BITS);
}

static void test_crc_and_header(void)
{
    static const uint8_t crc_vector[9] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    dstar_header h;
    dstar_header out;
    dstar_header data_h;
    uint8_t info[DSTAR_HEADER_INFO_BYTES];
    uint8_t bad[DSTAR_HEADER_INFO_BYTES];
    uint16_t crc;

    CHECK(dstar_pfcs_crc16(crc_vector, 9u) == 0x6F91u);

    make_header(&h);
    dstar_header_pack(&h, info);
    CHECK(info[0] == (DSTAR_FLAG1_REPEATER | DSTAR_FLAG1_FUNC_NULL));
    CHECK(memcmp(&info[3], "K5TIT B ", 8u) == 0);
    CHECK(memcmp(&info[11], "K5TIT A ", 8u) == 0);
    CHECK(memcmp(&info[19], "CQCQCQ  ", 8u) == 0);
    CHECK(memcmp(&info[27], "W1ABC   ", 8u) == 0);
    CHECK(memcmp(&info[35], " /P ", 4u) == 0);
    crc = dstar_pfcs_crc16(info, 39u);
    CHECK(info[39] == (uint8_t)(crc & 0xFFu));
    CHECK(info[40] == (uint8_t)(crc >> 8));

    CHECK(dstar_header_unpack(info, &out) == DSTAR_OK);
    CHECK(out.crc_ok == 1u);
    CHECK(out.flags[0] == h.flags[0] && out.flags[1] == h.flags[1] &&
          out.flags[2] == h.flags[2]);
    CHECK(strcmp(out.rpt2, "K5TIT B") == 0);
    CHECK(strcmp(out.rpt1, "K5TIT A") == 0);
    CHECK(strcmp(out.ur, "CQCQCQ") == 0);
    CHECK(strcmp(out.my, "W1ABC") == 0);
    CHECK(strcmp(out.my2, " /P") == 0);
    CHECK(out.p_fcs == crc);
    CHECK(memcmp(out.raw, info, sizeof(info)) == 0);
    CHECK(!dstar_header_is_data(&out));
    CHECK(dstar_header_is_repeater(&out));
    CHECK(!dstar_header_is_emergency(&out));
    CHECK(dstar_header_function(&out) == DSTAR_FLAG1_FUNC_NULL);

    /* Data flag, full-width callsigns, non-empty Flag 2/3. */
    dstar_header_init(&data_h);
    data_h.flags[0] = DSTAR_FLAG1_DATA | DSTAR_FLAG1_REPEATER |
                      DSTAR_FLAG1_EMERGENCY | DSTAR_FLAG1_FUNC_ACK;
    data_h.flags[1] = 0xA5u;
    data_h.flags[2] = 0x5Au;
    set_str(data_h.rpt2, "12345678");
    set_str(data_h.rpt1, "ABCDEFGH");
    set_str(data_h.ur, "CQCQCQ");
    set_str(data_h.my, "N0CALL");
    set_str(data_h.my2, "ABCD");
    dstar_header_pack(&data_h, info);
    CHECK(dstar_header_unpack(info, &out) == DSTAR_OK);
    CHECK(out.crc_ok == 1u && dstar_header_is_data(&out) &&
          dstar_header_is_emergency(&out));
    CHECK(dstar_header_function(&out) == DSTAR_FLAG1_FUNC_ACK);
    CHECK(strcmp(out.rpt2, "12345678") == 0);
    CHECK(strcmp(out.rpt1, "ABCDEFGH") == 0);
    CHECK(strcmp(out.my2, "ABCD") == 0);
    CHECK(out.flags[1] == 0xA5u && out.flags[2] == 0x5Au);

    /* Payload bit error must fail P_FCS but still parse fields. */
    make_header(&h);
    dstar_header_pack(&h, info);
    memcpy(bad, info, sizeof(info));
    bad[10] ^= 0x01u; /* padding byte of destination repeater */
    CHECK(dstar_header_unpack(bad, &out) == DSTAR_ERR_HEADER_CRC);
    CHECK(out.crc_ok == 0u);
    CHECK(strcmp(out.my, "W1ABC") == 0);
    CHECK(strcmp(out.rpt2, "K5TIT B!") == 0);

    /* Corrupted P_FCS byte must fail. */
    memcpy(bad, info, sizeof(info));
    bad[39] ^= 0x80u;
    CHECK(dstar_header_unpack(bad, &out) == DSTAR_ERR_HEADER_CRC);
    CHECK(out.crc_ok == 0u);
    memcpy(bad, info, sizeof(info));
    bad[40] ^= 0x01u;
    CHECK(dstar_header_unpack(bad, &out) == DSTAR_ERR_HEADER_CRC);

    /* NULL argument handling. */
    CHECK(dstar_header_unpack(NULL, &out) == DSTAR_ERR_ARGUMENT);
    CHECK(dstar_header_unpack(info, NULL) == DSTAR_ERR_ARGUMENT);
}

static void test_conv_viterbi(void)
{
    static const uint8_t vec_in[8] = { 1, 0, 1, 1, 0, 0, 0, 0 };
    static const uint8_t vec_expected[16] = {
        1, 1, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 0, 0, 0
    };
    static const size_t single_error_positions[] = {
        0u, 1u, 2u, 3u, 17u, 58u, 123u, 329u, 330u, 500u, 658u, 659u
    };
    uint8_t info[DSTAR_HEADER_ENCODER_IN_BITS];
    uint8_t coded[DSTAR_HEADER_CODED_BITS];
    uint8_t decoded[DSTAR_HEADER_ENCODER_IN_BITS];
    uint8_t survivor[DSTAR_HEADER_ENCODER_IN_BITS];
    uint8_t vec_out[16];
    uint16_t metric;
    size_t i;
    size_t p;

    dstar_conv_encode(vec_in, 8u, vec_out);
    CHECK(memcmp(vec_out, vec_expected, 16u) == 0);
    metric = dstar_viterbi_decode(vec_out, 8u, decoded, survivor);
    CHECK(metric == 0u && memcmp(decoded, vec_in, 8u) == 0);

    memset(info, 0, sizeof(info));
    memset(coded, 0xAA, sizeof(coded));
    dstar_conv_encode(info, DSTAR_HEADER_ENCODER_IN_BITS, coded);
    for (i = 0u; i < DSTAR_HEADER_CODED_BITS; i++) {
        if (coded[i] != 0u) {
            CHECK(0);
            break;
        }
    }
    memset(decoded, 0xAA, sizeof(decoded));
    metric = dstar_viterbi_decode(coded, DSTAR_HEADER_ENCODER_IN_BITS,
                                  decoded, survivor);
    CHECK(metric == 0u);
    for (i = 0u; i < DSTAR_HEADER_ENCODER_IN_BITS; i++) {
        if (decoded[i] != 0u) {
            CHECK(0);
            break;
        }
    }

    /* Random 328-bit header + two zero tail bits round trip. */
    fill_random_bits(info, DSTAR_HEADER_INFO_BITS);
    info[328] = 0u;
    info[329] = 0u;
    dstar_conv_encode(info, DSTAR_HEADER_ENCODER_IN_BITS, coded);
    memset(decoded, 0xAA, sizeof(decoded));
    metric = dstar_viterbi_decode(coded, DSTAR_HEADER_ENCODER_IN_BITS,
                                  decoded, survivor);
    CHECK(metric == 0u);
    CHECK(memcmp(decoded, info, sizeof(info)) == 0);

    /* Single-bit hard-decision errors are corrected (metric 1). */
    for (p = 0u; p < sizeof(single_error_positions) / sizeof(single_error_positions[0]); p++) {
        uint8_t corrupted[DSTAR_HEADER_CODED_BITS];
        size_t pos = single_error_positions[p];
        memcpy(corrupted, coded, sizeof(corrupted));
        corrupted[pos] ^= 1u;
        memset(decoded, 0xAA, sizeof(decoded));
        metric = dstar_viterbi_decode(corrupted, DSTAR_HEADER_ENCODER_IN_BITS,
                                      decoded, survivor);
        CHECK(metric == 1u);
        CHECK(memcmp(decoded, info, sizeof(info)) == 0);
    }

    /* Two bit errors in separate symbols and inside one symbol. */
    {
        uint8_t corrupted[DSTAR_HEADER_CODED_BITS];
        memcpy(corrupted, coded, sizeof(corrupted));
        corrupted[10] ^= 1u;
        corrupted[500] ^= 1u;
        metric = dstar_viterbi_decode(corrupted, DSTAR_HEADER_ENCODER_IN_BITS,
                                      decoded, survivor);
        CHECK(metric == 2u);
        CHECK(memcmp(decoded, info, sizeof(info)) == 0);

        memcpy(corrupted, coded, sizeof(corrupted));
        corrupted[4] ^= 1u;
        corrupted[5] ^= 1u;
        metric = dstar_viterbi_decode(corrupted, DSTAR_HEADER_ENCODER_IN_BITS,
                                      decoded, survivor);
        CHECK(metric == 2u);
        CHECK(memcmp(decoded, info, sizeof(info)) == 0);
    }
}

static void test_interleaver(void)
{
    uint8_t in[DSTAR_HEADER_CODED_BITS];
    uint8_t ilv[DSTAR_HEADER_CODED_BITS];
    uint8_t back[DSTAR_HEADER_CODED_BITS];
    uint8_t win[DSTAR_HEADER_CODED_BITS];
    uint8_t aliased[DSTAR_HEADER_CODED_BITS];
    size_t k;
    size_t c;

    /* Row 0 of the J7 matrix holds indices 0, 24, 48, ..., 648. */
    memset(in, 0, sizeof(in));
    for (c = 0u; c < 28u; c++) {
        in[24u * c] = 1u;
    }
    dstar_interleave(in, ilv);
    for (k = 0u; k < 28u; k++) {
        CHECK(ilv[k] == 1u);
    }
    for (k = 28u; k < DSTAR_HEADER_CODED_BITS; k++) {
        CHECK(ilv[k] == 0u);
    }

    /* Row 11 is the last full 28-entry row: index 659 at output 335. */
    memset(in, 0, sizeof(in));
    in[659] = 1u;
    dstar_interleave(in, ilv);
    CHECK(ilv[335] == 1u);
    memset(win, 0, sizeof(win));
    dstar_deinterleave(ilv, win);
    CHECK(win[659] == 1u);

    /* Row 12 has 27 entries and ends at index 636 (output 362). */
    memset(in, 0, sizeof(in));
    in[636] = 1u;
    dstar_interleave(in, ilv);
    CHECK(ilv[362] == 1u);
    /* Row 13 starts at output 363 and holds indices 13, 37, ..., 637. */
    memset(in, 0, sizeof(in));
    in[637] = 1u;
    dstar_interleave(in, ilv);
    CHECK(ilv[389] == 1u);
    memset(in, 0, sizeof(in));
    in[13] = 1u;
    dstar_interleave(in, ilv);
    CHECK(ilv[363] == 1u);
    /* Row 23 is the final 27-entry row, ending at index 647/output 659. */
    memset(in, 0, sizeof(in));
    in[647] = 1u;
    dstar_interleave(in, ilv);
    CHECK(ilv[659] == 1u);
    memset(in, 0, sizeof(in));
    in[648] = 1u;
    dstar_interleave(in, ilv);
    CHECK(ilv[27] == 1u);

    /* Full round trips in both directions. */
    fill_random_bits(in, DSTAR_HEADER_CODED_BITS);
    dstar_interleave(in, ilv);
    dstar_deinterleave(ilv, back);
    CHECK(memcmp(in, back, DSTAR_HEADER_CODED_BITS) == 0);
    dstar_deinterleave(in, ilv);
    dstar_interleave(ilv, back);
    CHECK(memcmp(in, back, DSTAR_HEADER_CODED_BITS) == 0);

    /* In-place operation. */
    dstar_interleave(in, ilv);
    memcpy(aliased, in, sizeof(aliased));
    dstar_interleave(aliased, aliased);
    CHECK(memcmp(aliased, ilv, DSTAR_HEADER_CODED_BITS) == 0);
    dstar_deinterleave(aliased, aliased);
    CHECK(memcmp(aliased, in, DSTAR_HEADER_CODED_BITS) == 0);
}

static void test_scrambler(void)
{
    dstar_scrambler sc;
    uint8_t ks[DSTAR_HEADER_CODED_BITS];
    uint8_t in[DSTAR_HEADER_CODED_BITS];
    uint8_t out[DSTAR_HEADER_CODED_BITS];
    uint8_t back[DSTAR_HEADER_CODED_BITS];
    uint8_t seq[254];
    uint8_t slow[3] = { 0x66u, 0x66u, 0x66u };
    uint8_t zeros[3] = { 0x00u, 0x00u, 0x00u };
    uint8_t packed[4];
    size_t i;
    unsigned ones = 0u;

    dstar_scrambler_init(&sc);
    for (i = 0u; i < 32u; i++) {
        ks[i] = dstar_scrambler_next_bit(&sc);
    }
    dstar_bits_to_bytes_lsb(ks, 32u, packed);
    CHECK(packed[0] == 0x70u && packed[1] == 0x4Fu &&
          packed[2] == 0x93u && packed[3] == 0x40u);

    /* Docs/test the exact slow-data mask bytes. */
    dstar_slow_data_scramble(slow);
    CHECK(slow[0] == 0x16u && slow[1] == 0x29u && slow[2] == 0xF5u);
    dstar_slow_data_scramble(slow);
    CHECK(slow[0] == 0x66u && slow[1] == 0x66u && slow[2] == 0x66u);
    dstar_slow_data_scramble(zeros);
    CHECK(zeros[0] == 0x70u && zeros[1] == 0x4Fu && zeros[2] == 0x93u);

    /* PN7 period is 127 (x^7 + x^4 + 1 is primitive). */
    dstar_scrambler_init(&sc);
    for (i = 0u; i < 254u; i++) {
        seq[i] = dstar_scrambler_next_bit(&sc);
    }
    for (i = 0u; i < 127u; i++) {
        CHECK(seq[i] == seq[i + 127u]);
        ones += seq[i];
    }
    CHECK(ones == 64u);

    /* Apply/apply round trip and equality with the explicit keystream. */
    fill_random_bits(in, DSTAR_HEADER_CODED_BITS);
    dstar_scrambler_init(&sc);
    for (i = 0u; i < DSTAR_HEADER_CODED_BITS; i++) {
        ks[i] = dstar_scrambler_next_bit(&sc);
    }
    dstar_scrambler_init(&sc);
    dstar_scrambler_apply(&sc, in, out, DSTAR_HEADER_CODED_BITS);
    for (i = 0u; i < DSTAR_HEADER_CODED_BITS; i++) {
        CHECK(out[i] == (uint8_t)(in[i] ^ ks[i]));
    }
    dstar_scrambler_init(&sc);
    dstar_scrambler_apply(&sc, out, back, DSTAR_HEADER_CODED_BITS);
    CHECK(memcmp(back, in, DSTAR_HEADER_CODED_BITS) == 0);

    /* In-place apply. */
    memcpy(back, in, sizeof(back));
    dstar_scrambler_init(&sc);
    dstar_scrambler_apply(&sc, back, back, DSTAR_HEADER_CODED_BITS);
    CHECK(memcmp(back, out, DSTAR_HEADER_CODED_BITS) == 0);
}

static void test_resync_words(void)
{
    static const struct {
        uint32_t word;
        dstar_resync_variant variant;
        uint8_t accept;
    } cases[4] = {
        { DSTAR_RESYNC_WORD, DSTAR_RESYNC_JARL, DSTAR_RESYNC_ACCEPT_JARL },
        { DSTAR_RESYNC_WORD_INV, DSTAR_RESYNC_JARL_INV, DSTAR_RESYNC_ACCEPT_JARL_INV },
        { DSTAR_RESYNC_WORD_PACKED, DSTAR_RESYNC_PACKED, DSTAR_RESYNC_ACCEPT_PACKED },
        { DSTAR_RESYNC_WORD_PACKED_INV, DSTAR_RESYNC_PACKED_INV, DSTAR_RESYNC_ACCEPT_PACKED_INV }
    };
    uint8_t bits[24];
    size_t i;

    CHECK(DSTAR_RESYNC_WORD == 0xAAB468u);
    CHECK(DSTAR_RESYNC_WORD_INV == 0x554B97u);
    CHECK(DSTAR_RESYNC_WORD_PACKED == 0x552D16u);
    CHECK(DSTAR_RESYNC_WORD_PACKED_INV == 0xAAD2E9u);
    CHECK((DSTAR_RESYNC_WORD ^ 0xFFFFFFu) == DSTAR_RESYNC_WORD_INV);
    CHECK((DSTAR_RESYNC_WORD_PACKED ^ 0xFFFFFFu) == DSTAR_RESYNC_WORD_PACKED_INV);

    for (i = 0u; i < 4u; i++) {
        dstar_word_to_bits_msb(cases[i].word, 24u, bits);
        CHECK(dstar_resync_classify_word(cases[i].word) == cases[i].variant);
        CHECK(dstar_resync_classify(bits) == cases[i].variant);
        CHECK(dstar_resync_accept_mask(cases[i].variant) == cases[i].accept);
        CHECK((DSTAR_RESYNC_ACCEPT_ALL & cases[i].accept) != 0u);
        CHECK((cases[i].accept & ~DSTAR_RESYNC_ACCEPT_ALL) == 0u);
        /* Inverting the bits selects the inverse variant. */
        invert_bits(bits, 24u);
        CHECK(dstar_resync_classify(bits) ==
              (cases[i].word == DSTAR_RESYNC_WORD || cases[i].word == DSTAR_RESYNC_WORD_PACKED
                   ? (cases[i].variant == DSTAR_RESYNC_JARL ? DSTAR_RESYNC_JARL_INV : DSTAR_RESYNC_PACKED_INV)
                   : (cases[i].variant == DSTAR_RESYNC_JARL_INV ? DSTAR_RESYNC_JARL : DSTAR_RESYNC_PACKED)));
    }
    CHECK(dstar_resync_classify_word(0u) == DSTAR_RESYNC_NONE);
    CHECK(dstar_resync_classify_word(0x123456u) == DSTAR_RESYNC_NONE);
    CHECK(dstar_resync_classify_word(0xFFFFFFu) == DSTAR_RESYNC_NONE);
    CHECK(dstar_resync_accept_mask(DSTAR_RESYNC_NONE) == 0u);
}

static void test_header_coded(void)
{
    dstar_header h;
    dstar_header out;
    dstar_header_diag diag;
    uint8_t coded[DSTAR_HEADER_CODED_BITS];
    uint8_t plain[DSTAR_HEADER_CODED_BITS];
    uint8_t descr[DSTAR_HEADER_CODED_BITS];
    uint8_t in_bits[DSTAR_HEADER_ENCODER_IN_BITS];
    uint8_t conv[DSTAR_HEADER_CODED_BITS];
    uint8_t info[DSTAR_HEADER_INFO_BYTES];
    uint8_t bad_info[DSTAR_HEADER_INFO_BYTES];
    dstar_scrambler sc;
    static const size_t error_pos[4] = { 0u, 100u, 329u, 659u };
    size_t i;

    make_header(&h);
    dstar_header_encode_coded(&h, coded);
    memset(&diag, 0xAA, sizeof(diag));
    CHECK(dstar_header_decode_coded(coded, &out, &diag) == DSTAR_OK);
    CHECK(out.crc_ok == 1u);
    CHECK(out.flags[0] == h.flags[0]);
    CHECK(strcmp(out.rpt2, h.rpt2) == 0);
    CHECK(strcmp(out.rpt1, h.rpt1) == 0);
    CHECK(strcmp(out.ur, h.ur) == 0);
    CHECK(strcmp(out.my, h.my) == 0);
    CHECK(strcmp(out.my2, h.my2) == 0);
    CHECK(diag.path_metric == 0u);
    CHECK(diag.crc_ok == 1u && diag.tail_ok == 1u);
    CHECK(diag.rx_fcs == out.p_fcs && diag.calc_fcs == out.p_fcs);

    /* The 660-bit air block is interleaved then PN7-scrambled. */
    dstar_header_pack(&h, info);
    dstar_bytes_to_bits_lsb(info, DSTAR_HEADER_INFO_BYTES, in_bits);
    in_bits[328] = 0u;
    in_bits[329] = 0u;
    dstar_conv_encode(in_bits, DSTAR_HEADER_ENCODER_IN_BITS, conv);
    dstar_interleave(conv, plain);
    CHECK(memcmp(coded, plain, DSTAR_HEADER_CODED_BITS) != 0);
    dstar_scrambler_init(&sc);
    dstar_scrambler_apply(&sc, coded, descr, DSTAR_HEADER_CODED_BITS);
    CHECK(memcmp(descr, plain, DSTAR_HEADER_CODED_BITS) == 0);

    /* Correctable errors in the on-air coded block. */
    for (i = 0u; i < 4u; i++) {
        uint8_t corrupted[DSTAR_HEADER_CODED_BITS];
        memcpy(corrupted, coded, sizeof(corrupted));
        corrupted[error_pos[i]] ^= 1u;
        memset(&diag, 0, sizeof(diag));
        CHECK(dstar_header_decode_coded(corrupted, &out, &diag) == DSTAR_OK);
        CHECK(diag.path_metric == 1u);
        CHECK(diag.crc_ok == 1u && diag.tail_ok == 1u);
        CHECK(out.crc_ok == 1u && strcmp(out.my, h.my) == 0 &&
              strcmp(out.rpt2, h.rpt2) == 0);
    }

    /* Two bit errors are still within the (7,5) code's correction radius. */
    {
        uint8_t corrupted[DSTAR_HEADER_CODED_BITS];
        memcpy(corrupted, coded, sizeof(corrupted));
        corrupted[10] ^= 1u;
        corrupted[500] ^= 1u;
        CHECK(dstar_header_decode_coded(corrupted, &out, &diag) == DSTAR_OK);
        CHECK(diag.path_metric == 2u && out.crc_ok == 1u);
        CHECK(strcmp(out.my, h.my) == 0);
    }

    /* Well-formed code block carrying a bad P_FCS must be rejected. */
    dstar_header_pack(&h, info);
    memcpy(bad_info, info, sizeof(info));
    bad_info[39] ^= 0x01u;
    encode_info_air(bad_info, coded);
    memset(&diag, 0, sizeof(diag));
    CHECK(dstar_header_decode_coded(coded, &out, &diag) == DSTAR_ERR_HEADER_CRC);
    CHECK(out.crc_ok == 0u && diag.crc_ok == 0u && diag.tail_ok == 1u);
    CHECK(diag.rx_fcs != diag.calc_fcs);
    CHECK(diag.path_metric == 0u);
    CHECK(strcmp(out.my, h.my) == 0);

    /* Well-formed code block carrying non-zero tail bits must be flagged. */
    {
        uint8_t tail_in[DSTAR_HEADER_ENCODER_IN_BITS];
        uint8_t tail_conv[DSTAR_HEADER_CODED_BITS];
        uint8_t tail_ilv[DSTAR_HEADER_CODED_BITS];
        uint8_t tail_coded[DSTAR_HEADER_CODED_BITS];

        dstar_header_pack(&h, info);
        dstar_bytes_to_bits_lsb(info, DSTAR_HEADER_INFO_BYTES, tail_in);
        tail_in[328] = 1u;
        tail_in[329] = 0u;
        dstar_conv_encode(tail_in, DSTAR_HEADER_ENCODER_IN_BITS, tail_conv);
        dstar_interleave(tail_conv, tail_ilv);
        dstar_scrambler_init(&sc);
        dstar_scrambler_apply(&sc, tail_ilv, tail_coded,
                              DSTAR_HEADER_CODED_BITS);
        memset(&diag, 0, sizeof(diag));
        CHECK(dstar_header_decode_coded(tail_coded, &out, &diag) ==
              DSTAR_ERR_HEADER_TAIL);
        CHECK(diag.tail_ok == 0u);
        CHECK(diag.crc_ok == 1u);
    }

    CHECK(dstar_header_decode_coded(NULL, &out, &diag) == DSTAR_ERR_ARGUMENT);
}

static void test_dv_21_frames(void)
{
    enum { NFRAMES = 21 };
    dstar_header h;
    dstar_header rh;
    dstar_frame frames[NFRAMES];
    dstar_parse_info info;
    uint8_t voice[NFRAMES * DSTAR_VOICE_BITS];
    uint8_t slow[NFRAMES * DSTAR_DATA_BYTES];
    uint8_t tx[TX_MAX_BITS];
    uint8_t bits24[DSTAR_DATA_BITS];
    uint8_t bytes3[DSTAR_DATA_BYTES];
    uint8_t vbytes[DSTAR_VOICE_BYTES];
    size_t txlen;
    size_t f;
    size_t i;
    size_t base;

    make_header(&h);
    fill_random_bits(voice, sizeof(voice));
    for (i = 0u; i < sizeof(slow); i++) {
        slow[i] = (uint8_t)(i * 37u + 0x11u);
    }
    slow[1u * 3u + 0u] = 0x66u;
    slow[1u * 3u + 1u] = 0x66u;
    slow[1u * 3u + 2u] = 0x66u;

    txlen = tx_build(&h, voice, slow, NFRAMES, 64u, NULL, 0, 1, tx);
    CHECK(txlen == 739u + NFRAMES * 96u + 48u);
    CHECK(txlen == 2803u);

    /* Raw on-air framing: preamble, sync, resync word, scrambled slow
     * data, unscrambled voice. */
    for (i = 0u; i < 64u; i++) {
        CHECK(tx[i] == (uint8_t)((i & 1u) == 0u ? 1u : 0u));
    }
    CHECK(dstar_bits_to_word_msb(&tx[64], 15u) == 0x7650u);
    base = 79u + 660u; /* first frame payload bit */
    CHECK(dstar_bits_to_word_msb(&tx[base + 72u], 24u) == DSTAR_RESYNC_WORD);
    dstar_bits_to_bytes_lsb(&tx[base + 72u], 24u, bytes3);
    CHECK(bytes3[0] == 0x55u && bytes3[1] == 0x2Du && bytes3[2] == 0x16u);
    /* Frame 1 voice is passed through; slow data is XORed with 70 4F 93. */
    CHECK(memcmp(&tx[base + 96u], &voice[72u], 72u) == 0);
    dstar_bits_to_bytes_lsb(&tx[base + 96u + 72u], 24u, bytes3);
    CHECK(bytes3[0] == 0x16u && bytes3[1] == 0x29u && bytes3[2] == 0xF5u);
    /* Frame 6 holds arbitrary slow data: on-air bytes = plain ^ mask. */
    {
        uint8_t expected[3];
        size_t off = base + 6u * 96u + 72u;
        dstar_bits_to_bytes_lsb(&tx[off], 24u, bytes3);
        expected[0] = (uint8_t)(slow[18] ^ 0x70u);
        expected[1] = (uint8_t)(slow[19] ^ 0x4Fu);
        expected[2] = (uint8_t)(slow[20] ^ 0x93u);
        CHECK(memcmp(bytes3, expected, 3u) == 0);
    }

    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, frames, NFRAMES,
                                   &info) == DSTAR_OK);
    CHECK(info.header_valid == 1u);
    CHECK(info.termination_seen == 1u);
    CHECK(info.final_state == DSTAR_RX_DONE);
    CHECK(info.header_start_bit == 79u);
    CHECK(info.frames_total == NFRAMES && info.frames_stored == NFRAMES);
    CHECK(info.resync_total == 1u && info.resync_missing == 0u);
    CHECK(info.header_errors == 0u && info.other_sync_errors == 0u);
    CHECK(info.bits_consumed == txlen);
    CHECK(info.status == DSTAR_OK);

    CHECK(rh.crc_ok == 1u);
    CHECK(rh.flags[0] == h.flags[0]);
    CHECK(strcmp(rh.rpt2, "K5TIT B") == 0);
    CHECK(strcmp(rh.rpt1, "K5TIT A") == 0);
    CHECK(strcmp(rh.ur, "CQCQCQ") == 0);
    CHECK(strcmp(rh.my, "W1ABC") == 0);
    CHECK(strcmp(rh.my2, " /P") == 0);

    for (f = 0u; f < NFRAMES; f++) {
        CHECK(frames[f].index == (uint32_t)f);
        CHECK(frames[f].start_bit == 79u + 660u + (uint32_t)(f * 96u));
        CHECK(memcmp(frames[f].voice, &voice[f * 72u], 72u) == 0);
        dstar_bits_to_bytes_lsb(&voice[f * 72u], 72u, vbytes);
        CHECK(memcmp(frames[f].voice_bytes, vbytes, 9u) == 0);
        if (f == 0u) {
            CHECK(frames[f].is_resync == 1u);
            CHECK(frames[f].resync_variant == DSTAR_RESYNC_JARL);
            CHECK(frames[f].resync_expected == 1u);
            CHECK(frames[f].data_valid == 0u);
            CHECK(frames[f].data_bytes[0] == 0x55u &&
                  frames[f].data_bytes[1] == 0x2Du &&
                  frames[f].data_bytes[2] == 0x16u);
            dstar_word_to_bits_msb(DSTAR_RESYNC_WORD, 24u, bits24);
            CHECK(memcmp(frames[f].data, bits24, 24u) == 0);
            CHECK(memcmp(frames[f].data_raw, bits24, 24u) == 0);
        } else {
            CHECK(frames[f].is_resync == 0u);
            CHECK(frames[f].resync_variant == DSTAR_RESYNC_NONE);
            CHECK(frames[f].resync_expected == 0u);
            CHECK(frames[f].data_valid == 1u);
            CHECK(frames[f].data_bytes[0] == slow[f * 3u + 0u] &&
                  frames[f].data_bytes[1] == slow[f * 3u + 1u] &&
                  frames[f].data_bytes[2] == slow[f * 3u + 2u]);
            dstar_bytes_to_bits_lsb(&slow[f * 3u], 3u, bits24);
            CHECK(memcmp(frames[f].data, bits24, 24u) == 0);
        }
    }
}

static void test_dv_spacing_and_resync_variants(void)
{
    dstar_header h;
    dstar_header rh;
    dstar_frame frames[43];
    dstar_parse_info info;
    uint8_t voice[43u * DSTAR_VOICE_BITS];
    uint8_t slow[43u * DSTAR_DATA_BYTES];
    uint32_t resync_words[43];
    uint8_t tx[TX_MAX_BITS];
    size_t txlen;
    size_t f;
    size_t i;
    static const uint32_t test_words[4] = {
        DSTAR_RESYNC_WORD, DSTAR_RESYNC_WORD_PACKED,
        DSTAR_RESYNC_WORD_INV, DSTAR_RESYNC_WORD_PACKED_INV
    };
    static const dstar_resync_variant test_variants[4] = {
        DSTAR_RESYNC_JARL, DSTAR_RESYNC_PACKED,
        DSTAR_RESYNC_JARL_INV, DSTAR_RESYNC_PACKED_INV
    };

    make_header(&h);
    fill_random_bits(voice, sizeof(voice));
    for (i = 0u; i < sizeof(slow); i++) {
        slow[i] = (uint8_t)(i * 13u + 0x5Au);
    }
    memset(resync_words, 0, sizeof(resync_words));
    resync_words[0] = DSTAR_RESYNC_WORD;
    resync_words[21] = DSTAR_RESYNC_WORD_PACKED;
    resync_words[42] = DSTAR_RESYNC_WORD_INV;

    txlen = tx_build(&h, voice, slow, 43u, 64u, resync_words, 0, 1, tx);
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, frames, 43u, &info) ==
          DSTAR_OK);
    CHECK(info.frames_total == 43u && info.frames_stored == 43u);
    CHECK(info.resync_total == 3u && info.resync_missing == 0u);
    CHECK(info.termination_seen == 1u);
    CHECK(info.bits_consumed == 739u + 43u * 96u + 48u);
    CHECK(frames[0].is_resync == 1u &&
          frames[0].resync_variant == DSTAR_RESYNC_JARL &&
          frames[0].resync_expected == 1u);
    CHECK(frames[21].is_resync == 1u &&
          frames[21].resync_variant == DSTAR_RESYNC_PACKED &&
          frames[21].resync_expected == 1u);
    CHECK(frames[42].is_resync == 1u &&
          frames[42].resync_variant == DSTAR_RESYNC_JARL_INV &&
          frames[42].resync_expected == 1u);
    CHECK(frames[21].start_bit - frames[0].start_bit == 2016u);
    CHECK(frames[42].start_bit - frames[21].start_bit == 2016u);
    for (f = 0u; f < 43u; f++) {
        CHECK(frames[f].index == (uint32_t)f);
        CHECK(frames[f].start_bit == 739u + (uint32_t)(f * 96u));
        CHECK(memcmp(frames[f].voice, &voice[f * 72u], 72u) == 0);
        if ((f % 21u) != 0u) {
            CHECK(frames[f].is_resync == 0u);
            CHECK(frames[f].resync_expected == 0u);
            CHECK(frames[f].data_valid == 1u);
            CHECK(frames[f].data_bytes[0] == slow[f * 3u + 0u] &&
                  frames[f].data_bytes[1] == slow[f * 3u + 1u] &&
                  frames[f].data_bytes[2] == slow[f * 3u + 2u]);
        } else {
            CHECK(frames[f].resync_expected == 1u);
            CHECK(frames[f].is_resync == 1u);
            CHECK(frames[f].data_valid == 0u);
        }
    }

    /* Each of the four documented 24-bit forms is accepted. */
    for (i = 0u; i < 4u; i++) {
        enum { NF = 22 };
        dstar_header rh2;
        dstar_frame f2[NF];
        dstar_parse_info info2;
        uint8_t voice2[NF * DSTAR_VOICE_BITS];
        uint8_t slow2[NF * DSTAR_DATA_BYTES];
        uint32_t words2[NF];
        uint8_t tx2[TX_MAX_BITS];
        size_t len2;

        fill_random_bits(voice2, sizeof(voice2));
        for (f = 0u; f < sizeof(slow2); f++) {
            slow2[f] = (uint8_t)(f * 11u + 1u);
        }
        memset(words2, 0, sizeof(words2));
        words2[0] = test_words[i];
        words2[21] = test_words[i];
        len2 = tx_build(&h, voice2, slow2, NF, 64u, words2, 0, 1, tx2);
        memset(&info2, 0, sizeof(info2));
        CHECK(dstar_parse_transmission(tx2, len2, NULL, &rh2, f2, NF,
                                       &info2) == DSTAR_OK);
        CHECK(info2.frames_total == NF && info2.resync_total == 2u);
        CHECK(info2.resync_missing == 0u && info2.termination_seen == 1u);
        CHECK(f2[0].is_resync == 1u &&
              f2[0].resync_variant == (uint8_t)test_variants[i]);
        CHECK(f2[21].is_resync == 1u &&
              f2[21].resync_variant == (uint8_t)test_variants[i]);
        CHECK(f2[21].start_bit - f2[0].start_bit == 2016u);
        CHECK(f2[1].is_resync == 0u && f2[1].data_valid == 1u &&
              f2[1].data_bytes[0] == slow2[3] &&
              f2[1].data_bytes[1] == slow2[4] &&
              f2[1].data_bytes[2] == slow2[5]);
    }
}

static void test_dv_polarity_preamble_stream(void)
{
    enum { NF = 3 };
    dstar_header h;
    dstar_header rh;
    dstar_frame frames[NF];
    dstar_parse_info info;
    uint8_t voice[NF * DSTAR_VOICE_BITS];
    uint8_t slow[NF * DSTAR_DATA_BYTES];
    uint8_t tx[TX_MAX_BITS];
    uint8_t inv[TX_MAX_BITS];
    size_t txlen;
    size_t i;
    dstar_rx_config cfg;
    dstar_rx rx;
    unsigned ev_header = 0u, ev_frame = 0u, ev_resync = 0u;
    unsigned ev_term = 0u, ev_error = 0u;

    make_header(&h);
    fill_random_bits(voice, sizeof(voice));
    for (i = 0u; i < sizeof(slow); i++) {
        slow[i] = (uint8_t)(0xC0u + i);
    }
    txlen = tx_build(&h, voice, slow, NF, 64u, NULL, 0, 1, tx);
    CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, frames, NF, &info) ==
          DSTAR_OK);
    CHECK(info.frames_total == NF && info.resync_total == 1u);

    /* Inverted discriminator stream, normal parser config: rejection. */
    memcpy(inv, tx, txlen);
    invert_bits(inv, txlen);
    memset(&info, 0, sizeof(info));
    memset(&rh, 0, sizeof(rh));
    CHECK(dstar_parse_transmission(inv, txlen, NULL, &rh, frames, NF, &info) ==
          DSTAR_ERR_BAD_SYNC);
    CHECK(info.header_valid == 0u && info.frames_total == 0u);
    CHECK(info.other_sync_errors >= 1u);
    CHECK(rh.crc_ok == 0u);

    /* Same inverted stream with configured inverted polarity. */
    dstar_rx_config_default(&cfg);
    cfg.polarity = DSTAR_POLARITY_INVERTED;
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(inv, txlen, &cfg, &rh, frames, NF, &info) ==
          DSTAR_OK);
    CHECK(info.frames_total == NF && info.resync_total == 1u);
    CHECK(info.header_start_bit == 79u && info.termination_seen == 1u);
    CHECK(rh.crc_ok == 1u && strcmp(rh.my, "W1ABC") == 0);
    CHECK(frames[0].is_resync == 1u &&
          frames[0].resync_variant == DSTAR_RESYNC_JARL);
    for (i = 0u; i < NF; i++) {
        CHECK(memcmp(frames[i].voice, &voice[i * 72u], 72u) == 0);
        if (i != 0u) {
            CHECK(frames[i].data_bytes[0] == slow[i * 3u + 0u] &&
                  frames[i].data_bytes[1] == slow[i * 3u + 1u] &&
                  frames[i].data_bytes[2] == slow[i * 3u + 2u]);
        }
    }

    /* Extended preamble, including an odd length that flips the phase of
     * the last 32 alternating bits before the sync word. */
    {
        uint8_t tx_ext[TX_MAX_BITS];
        size_t len_ext = tx_build(&h, voice, slow, NF, 99u, NULL, 0, 1, tx_ext);
        memset(&info, 0, sizeof(info));
        CHECK(dstar_parse_transmission(tx_ext, len_ext, NULL, &rh, frames, NF,
                                       &info) == DSTAR_OK);
        CHECK(info.header_valid == 1u && info.frames_total == NF);
        CHECK(info.header_start_bit == 99u + 15u);
        CHECK(info.termination_seen == 1u);
        CHECK(memcmp(frames[1].voice, &voice[72u], 72u) == 0);
    }

    /* Streaming API: exact event sequence on a 3-frame transmission. */
    CHECK(dstar_rx_init(&rx, NULL) == DSTAR_OK);
    for (i = 0u; i < txlen; i++) {
        dstar_event ev = dstar_rx_push_bit(&rx, tx[i]);
        if (ev == DSTAR_EVT_HEADER) {
            ev_header++;
            CHECK(rx.header.crc_ok == 1u && strcmp(rx.header.ur, "CQCQCQ") == 0);
        } else if (ev == DSTAR_EVT_FRAME) {
            ev_frame++;
            CHECK(rx.frame.is_resync == 0u);
        } else if (ev == DSTAR_EVT_RESYNC) {
            ev_resync++;
            CHECK(rx.frame.is_resync == 1u);
        } else if (ev == DSTAR_EVT_TERMINATION) {
            ev_term++;
        } else if (ev == DSTAR_EVT_ERROR) {
            ev_error++;
        }
    }
    CHECK(ev_header == 1u && ev_resync == 1u && ev_frame == 2u);
    CHECK(ev_term == 1u && ev_error == 0u);
    CHECK(rx.state == DSTAR_RX_DONE && rx.header_valid == 1u);
    CHECK(rx.frames_decoded == 3u && rx.resync_frames == 1u);
    CHECK(rx.termination_seen == 1u);
    CHECK(dstar_rx_push_bit(&rx, 1u) == DSTAR_EVT_NONE);

    /* Restricting the accepted resync set turns an unaccepted word into
     * ordinary (descrambled) slow data and counts it as missing. */
    {
        uint32_t words[NF];
        uint8_t txp[TX_MAX_BITS];
        size_t lenp;
        memset(words, 0, sizeof(words));
        words[0] = DSTAR_RESYNC_WORD_PACKED;
        lenp = tx_build(&h, voice, slow, NF, 64u, words, 0, 1, txp);
        dstar_rx_config_default(&cfg);
        cfg.resync_accept_mask = DSTAR_RESYNC_ACCEPT_JARL;
        memset(&info, 0, sizeof(info));
        CHECK(dstar_parse_transmission(txp, lenp, &cfg, &rh, frames, NF,
                                       &info) == DSTAR_OK);
        CHECK(info.frames_total == NF && info.resync_total == 0u);
        CHECK(info.resync_missing == 1u);
        CHECK(frames[0].is_resync == 0u && frames[0].resync_expected == 1u);
        CHECK(frames[0].data_valid == 1u);
        /* The accepted-as-data resync word is then descrambled like slow
         * data: packed LSB-first bytes AA B4 68 XOR 70 4F 93. */
        CHECK(frames[0].data_bytes[0] == (uint8_t)(0xAAu ^ 0x70u) &&
              frames[0].data_bytes[1] == (uint8_t)(0xB4u ^ 0x4Fu) &&
              frames[0].data_bytes[2] == (uint8_t)(0x68u ^ 0x93u));
        cfg.resync_accept_mask = DSTAR_RESYNC_ACCEPT_ALL;
        memset(&info, 0, sizeof(info));
        CHECK(dstar_parse_transmission(txp, lenp, &cfg, &rh, frames, NF,
                                       &info) == DSTAR_OK);
        CHECK(info.resync_total == 1u && info.resync_missing == 0u);
        CHECK(frames[0].is_resync == 1u &&
              frames[0].resync_variant == DSTAR_RESYNC_PACKED);
    }
}

static void test_rejection_and_truncation(void)
{
    dstar_header h;
    dstar_header rh;
    dstar_parse_info info;
    dstar_frame frames[MAX_FRAMES];
    uint8_t voice[21u * DSTAR_VOICE_BITS];
    uint8_t slow[21u * DSTAR_DATA_BYTES];
    uint8_t tx[TX_MAX_BITS];
    uint8_t term[48];
    uint8_t junk[64 + 15 + 660];
    uint8_t bad_info[DSTAR_HEADER_INFO_BYTES];
    uint8_t bad_coded[DSTAR_HEADER_CODED_BITS];
    size_t txlen;
    size_t n;
    size_t i;
    size_t pos;

    make_header(&h);
    fill_random_bits(voice, 5u * DSTAR_VOICE_BITS);
    for (i = 0u; i < 5u * DSTAR_DATA_BYTES; i++) {
        slow[i] = (uint8_t)(i + 0x40u);
    }

    /* Termination tail alone must not be taken for a header. */
    for (i = 0u; i < 32u; i++) {
        term[i] = (uint8_t)((i & 1u) == 0u ? 1u : 0u);
    }
    dstar_word_to_bits_msb(DSTAR_TERMINATION_SYNC_WORD, 15u, &term[32]);
    term[47] = 0u;
    memset(&info, 0, sizeof(info));
    memset(&rh, 0, sizeof(rh));
    CHECK(dstar_parse_transmission(term, 48u, NULL, &rh, frames, 4u, &info) ==
          DSTAR_ERR_BAD_SYNC);
    CHECK(info.header_valid == 0u && info.frames_total == 0u);
    CHECK(info.other_sync_errors >= 1u && rh.crc_ok == 0u);

    /* Preamble + some other 15-bit word is rejected as a header. */
    pos = 0u;
    for (i = 0u; i < 64u; i++) {
        junk[pos++] = (uint8_t)((i & 1u) == 0u ? 1u : 0u);
    }
    dstar_word_to_bits_msb(0x1234u, 15u, &junk[pos]);
    pos += 15u;
    memset(&junk[pos], 0, 660u);
    pos += 660u;
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(junk, pos, NULL, &rh, frames, 4u, &info) ==
          DSTAR_ERR_NO_SYNC);
    CHECK(info.header_valid == 0u && info.frames_total == 0u);
    CHECK(info.header_errors == 0u);

    /* A frame sync without an alternating preamble is not acquired. */
    pos = 0u;
    memset(&junk[pos], 0, 64u);
    pos += 64u;
    dstar_word_to_bits_msb(DSTAR_FRAMESYNC_WORD, 15u, &junk[pos]);
    pos += 15u;
    memset(&junk[pos], 0, 660u);
    pos += 660u;
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(junk, pos, NULL, &rh, frames, 4u, &info) ==
          DSTAR_ERR_NO_SYNC);
    CHECK(info.header_valid == 0u && info.frames_total == 0u);

    /* Complete transmission with a bad P_FCS is rejected at the header. */
    dstar_header_pack(&h, bad_info);
    bad_info[39] ^= 0x10u;
    encode_info_air(bad_info, bad_coded);
    txlen = tx_build_coded(bad_coded, voice, slow, 2u, 64u, NULL, 0, 1, tx);
    memset(&info, 0, sizeof(info));
    memset(&rh, 0, sizeof(rh));
    CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, frames, 4u, &info) ==
          DSTAR_ERR_HEADER_CRC);
    CHECK(info.header_valid == 0u && info.frames_total == 0u);
    CHECK(info.header_errors == 1u && info.termination_seen == 0u);
    CHECK(rh.crc_ok == 0u);

    /* Complete 21-frame transmission for truncation/capacity checks. */
    txlen = tx_build(&h, voice, slow, 21u, 64u, NULL, 0, 1, tx);
    CHECK(txlen == 739u + 21u * 96u + 48u);

    /* No termination: all frames returned, status truncated. */
    n = txlen - 48u;
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx, n, NULL, &rh, frames, MAX_FRAMES,
                                   &info) == DSTAR_ERR_TRUNCATED);
    CHECK(info.header_valid == 1u && info.termination_seen == 0u);
    CHECK(info.frames_total == 21u && info.frames_stored == 21u);
    CHECK(info.resync_total == 1u);

    /* Cut inside the fifth frame: four complete frames only. */
    n = 739u + 4u * 96u + 50u;
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx, n, NULL, &rh, frames, MAX_FRAMES,
                                   &info) == DSTAR_ERR_TRUNCATED);
    CHECK(info.frames_total == 4u && info.frames_stored == 4u);
    CHECK(info.termination_seen == 0u);

    /* Limited output capacity: all frames counted, only 5 stored. */
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, frames, 5u, &info) ==
          DSTAR_OK);
    CHECK(info.frames_total == 21u && info.frames_stored == 5u);
    for (i = 0u; i < 5u; i++) {
        CHECK(memcmp(frames[i].voice, &voice[i * 72u], 72u) == 0);
    }

    /* No output array: still validates and counts. */
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, NULL, 0u, &info) ==
          DSTAR_OK);
    CHECK(info.frames_total == 21u && info.frames_stored == 0u);
    CHECK(info.resync_total == 1u);

    /* Argument validation. */
    CHECK(dstar_parse_transmission(NULL, 10u, NULL, NULL, NULL, 0u, NULL) ==
          DSTAR_ERR_ARGUMENT);
    CHECK(dstar_parse_transmission(tx, txlen, NULL, NULL, NULL, 3u, NULL) ==
          DSTAR_ERR_ARGUMENT);
}

static void test_tx_config_and_args(void)
{
    dstar_tx_config cfg;
    dstar_header h;
    dstar_header rh;
    dstar_frame parsed;
    dstar_parse_info info;
    dstar_tx_frame frame;
    uint8_t out[64];
    uint8_t tx[1024];
    size_t nbits;
    size_t txlen;

    dstar_tx_config_default(NULL);
    dstar_tx_config_default(&cfg);
    CHECK(cfg.polarity == DSTAR_POLARITY_NORMAL);
    CHECK(cfg.preamble_bits == DSTAR_BITSYNC_BITS);
    CHECK(cfg.resync_variant == DSTAR_RESYNC_JARL);

    make_header(&h);
    memset(&frame, 0, sizeof(frame));
    frame.data[0] = 0x12u;
    frame.data[1] = 0x34u;
    frame.data[2] = 0x56u;

    nbits = 123u;
    CHECK(dstar_tx_required_bits(NULL, 21u, &nbits) == DSTAR_OK);
    CHECK(nbits == 2803u);
    CHECK(dstar_tx_required_bits(NULL, 1u, &nbits) == DSTAR_OK);
    CHECK(nbits == 739u + DSTAR_FRAME_BITS + DSTAR_TERMINATION_BITS);

    cfg.preamble_bits = 99u;
    CHECK(dstar_tx_required_bits(&cfg, 1u, &nbits) == DSTAR_OK);
    CHECK(nbits == 99u + 15u + 660u + 96u + 48u);
    cfg.preamble_bits = 0u;
    CHECK(dstar_tx_required_bits(&cfg, 2u, &nbits) == DSTAR_OK);
    CHECK(nbits == 739u + 2u * 96u + 48u);

    CHECK(dstar_tx_required_bits(NULL, 1u, NULL) == DSTAR_ERR_ARGUMENT);
    nbits = 777u;
    CHECK(dstar_tx_required_bits(NULL, 0u, &nbits) == DSTAR_ERR_ARGUMENT);
    CHECK(nbits == 0u);
    cfg.preamble_bits = 31u;
    nbits = 777u;
    CHECK(dstar_tx_required_bits(&cfg, 1u, &nbits) == DSTAR_ERR_ARGUMENT);
    CHECK(nbits == 0u);
    cfg.preamble_bits = 64u;
    cfg.polarity = (dstar_polarity)2;
    CHECK(dstar_tx_required_bits(&cfg, 1u, &nbits) == DSTAR_ERR_ARGUMENT);
    cfg.polarity = DSTAR_POLARITY_NORMAL;
    cfg.resync_variant = (dstar_resync_variant)9;
    CHECK(dstar_tx_required_bits(&cfg, 1u, &nbits) == DSTAR_ERR_ARGUMENT);
    cfg.resync_variant = DSTAR_RESYNC_NONE;
    CHECK(dstar_tx_required_bits(&cfg, 1u, &nbits) == DSTAR_OK);
    CHECK(nbits == 739u + 96u + 48u);
    CHECK(dstar_tx_required_bits(NULL, (size_t)-1, &nbits) ==
          DSTAR_ERR_ARGUMENT);

    nbits = 555u;
    CHECK(dstar_tx_build_transmission(NULL, &frame, 1u, NULL, tx,
                                      sizeof(tx), &nbits) ==
          DSTAR_ERR_ARGUMENT);
    CHECK(nbits == 0u);
    CHECK(dstar_tx_build_transmission(&h, NULL, 1u, NULL, tx, sizeof(tx),
                                      &nbits) == DSTAR_ERR_ARGUMENT);
    CHECK(dstar_tx_build_transmission(&h, &frame, 0u, NULL, tx, sizeof(tx),
                                      &nbits) == DSTAR_ERR_ARGUMENT);
    CHECK(dstar_tx_build_transmission(&h, &frame, 1u, NULL, NULL,
                                      sizeof(tx), &nbits) ==
          DSTAR_ERR_ARGUMENT);
    cfg.preamble_bits = 31u;
    CHECK(dstar_tx_build_transmission(&h, &frame, 1u, &cfg, tx, sizeof(tx),
                                      &nbits) == DSTAR_ERR_ARGUMENT);
    cfg.preamble_bits = 64u;
    cfg.polarity = (dstar_polarity)2;
    CHECK(dstar_tx_build_transmission(&h, &frame, 1u, &cfg, tx, sizeof(tx),
                                      &nbits) == DSTAR_ERR_ARGUMENT);
    cfg.polarity = DSTAR_POLARITY_NORMAL;
    cfg.resync_variant = (dstar_resync_variant)9;
    CHECK(dstar_tx_build_transmission(&h, &frame, 1u, &cfg, tx, sizeof(tx),
                                      &nbits) == DSTAR_ERR_ARGUMENT);

    /* Insufficient capacity returns ERR_BUFFER, reports required size and
     * leaves the output buffer untouched. */
    memset(out, 0xA5, sizeof(out));
    nbits = 0u;
    CHECK(dstar_tx_build_transmission(&h, &frame, 1u, NULL, out, sizeof(out),
                                      &nbits) == DSTAR_ERR_BUFFER);
    CHECK(nbits == 739u + 96u + 48u);
    CHECK(out[0] == 0xA5u && out[63] == 0xA5u);

    /* One-frame transmission with NULL cfg (defaults) and optional size
     * output omitted, parsed back as a stream. */
    txlen = 739u + 96u + 48u;
    CHECK(dstar_tx_build_transmission(&h, &frame, 1u, NULL, tx, sizeof(tx),
                                      NULL) == DSTAR_OK);
    memset(&info, 0, sizeof(info));
    memset(&rh, 0, sizeof(rh));
    memset(&parsed, 0, sizeof(parsed));
    CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, &parsed, 1u,
                                   &info) == DSTAR_OK);
    CHECK(info.frames_total == 1u && info.frames_stored == 1u);
    CHECK(info.resync_total == 1u && info.termination_seen == 1u);
    CHECK(parsed.index == 0u && parsed.is_resync == 1u &&
          parsed.resync_variant == DSTAR_RESYNC_JARL);
    CHECK(strcmp(rh.my, "W1ABC") == 0 && rh.crc_ok == 1u);
}

static void test_tx_roundtrip_43_frames(void)
{
    enum { NF = 43 };
    dstar_header h;
    dstar_header rh;
    dstar_frame frames[NF];
    dstar_tx_frame txf[NF];
    dstar_parse_info info;
    dstar_rx rx;
    uint8_t tx[TX_MAX_BITS];
    uint8_t coded[DSTAR_HEADER_CODED_BITS];
    uint8_t bits24[DSTAR_DATA_BITS];
    uint8_t bytes3[DSTAR_DATA_BYTES];
    uint8_t vbytes[DSTAR_VOICE_BYTES];
    size_t txlen = 0u;
    size_t f;
    size_t i;
    size_t base;
    unsigned ev_header = 0u;
    unsigned ev_frame = 0u;
    unsigned ev_resync = 0u;
    unsigned ev_term = 0u;
    unsigned ev_error = 0u;

    make_header(&h);
    h.flags[0] = (uint8_t)(DSTAR_FLAG1_DATA | DSTAR_FLAG1_REPEATER |
                           DSTAR_FLAG1_FUNC_ACK);
    h.flags[1] = 0xA5u;
    h.flags[2] = 0x5Au;

    memset(txf, 0, sizeof(txf));
    for (f = 0u; f < NF; f++) {
        fill_random_bits(txf[f].voice, DSTAR_VOICE_BITS);
        txf[f].data[0] = (uint8_t)(f * 37u + 0x11u);
        txf[f].data[1] = (uint8_t)(f * 53u + 0x22u);
        txf[f].data[2] = (uint8_t)(f * 71u + 0x33u);
    }
    txf[1].data[0] = 0x66u;
    txf[1].data[1] = 0x66u;
    txf[1].data[2] = 0x66u;

    CHECK(dstar_tx_build_transmission(&h, txf, NF, NULL, tx, sizeof(tx),
                                      &txlen) == DSTAR_OK);
    CHECK(txlen == 739u + NF * DSTAR_FRAME_BITS + 48u);
    CHECK(txlen == 4915u);

    for (i = 0u; i < 64u; i++) {
        CHECK(tx[i] == (uint8_t)((i & 1u) == 0u ? 1u : 0u));
    }
    CHECK(dstar_bits_to_word_msb(&tx[64], 15u) == DSTAR_FRAMESYNC_WORD);
    dstar_header_encode_coded(&h, coded);
    CHECK(memcmp(&tx[79], coded, DSTAR_HEADER_CODED_BITS) == 0);
    base = 79u + DSTAR_HEADER_CODED_BITS;

    CHECK(memcmp(&tx[base], txf[0].voice, DSTAR_VOICE_BITS) == 0);
    CHECK(dstar_bits_to_word_msb(&tx[base + 72u], 24u) == DSTAR_RESYNC_WORD);
    dstar_bits_to_bytes_lsb(&tx[base + 72u], 24u, bytes3);
    CHECK(bytes3[0] == 0x55u && bytes3[1] == 0x2Du && bytes3[2] == 0x16u);

    CHECK(memcmp(&tx[base + 96u], txf[1].voice, DSTAR_VOICE_BITS) == 0);
    dstar_bits_to_bytes_lsb(&tx[base + 96u + 72u], 24u, bytes3);
    CHECK(bytes3[0] == 0x16u && bytes3[1] == 0x29u && bytes3[2] == 0xF5u);

    {
        size_t off = base + 6u * DSTAR_FRAME_BITS + DSTAR_VOICE_BITS;
        dstar_bits_to_bytes_lsb(&tx[off], 24u, bytes3);
        CHECK(bytes3[0] == (uint8_t)(txf[6].data[0] ^ 0x70u));
        CHECK(bytes3[1] == (uint8_t)(txf[6].data[1] ^ 0x4Fu));
        CHECK(bytes3[2] == (uint8_t)(txf[6].data[2] ^ 0x93u));
    }
    CHECK(dstar_bits_to_word_msb(&tx[base + 21u * 96u + 72u], 24u) ==
          DSTAR_RESYNC_WORD);
    CHECK(dstar_bits_to_word_msb(&tx[base + 42u * 96u + 72u], 24u) ==
          DSTAR_RESYNC_WORD);

    {
        size_t tpos = base + NF * DSTAR_FRAME_BITS;
        CHECK(tpos == txlen - DSTAR_TERMINATION_BITS);
        for (i = 0u; i < DSTAR_TERMINATION_BITSYNC_BITS; i++) {
            CHECK(tx[tpos + i] == (uint8_t)((i & 1u) == 0u ? 1u : 0u));
        }
        CHECK(dstar_bits_to_word_msb(&tx[tpos + 32u], 15u) ==
              DSTAR_TERMINATION_SYNC_WORD);
        CHECK(tx[tpos + 47u] == 0u);
    }

    memset(&info, 0, sizeof(info));
    memset(&rh, 0, sizeof(rh));
    memset(frames, 0, sizeof(frames));
    CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, frames, NF,
                                   &info) == DSTAR_OK);
    CHECK(info.header_valid == 1u && info.termination_seen == 1u);
    CHECK(info.final_state == DSTAR_RX_DONE);
    CHECK(info.header_start_bit == 79u);
    CHECK(info.frames_total == NF && info.frames_stored == NF);
    CHECK(info.resync_total == 3u && info.resync_missing == 0u);
    CHECK(info.header_errors == 0u && info.other_sync_errors == 0u);
    CHECK(info.bits_consumed == txlen && info.status == DSTAR_OK);

    CHECK(rh.crc_ok == 1u && rh.p_fcs == dstar_pfcs_crc16(rh.raw, 39u));
    CHECK(rh.flags[0] == h.flags[0] && rh.flags[1] == h.flags[1] &&
          rh.flags[2] == h.flags[2]);
    CHECK(dstar_header_is_data(&rh) && dstar_header_is_repeater(&rh));
    CHECK(dstar_header_function(&rh) == DSTAR_FLAG1_FUNC_ACK);
    CHECK(strcmp(rh.rpt2, "K5TIT B") == 0);
    CHECK(strcmp(rh.rpt1, "K5TIT A") == 0);
    CHECK(strcmp(rh.ur, "CQCQCQ") == 0);
    CHECK(strcmp(rh.my, "W1ABC") == 0);
    CHECK(strcmp(rh.my2, " /P") == 0);

    for (f = 0u; f < NF; f++) {
        CHECK(frames[f].index == (uint32_t)f);
        CHECK(frames[f].start_bit ==
              739u + (uint32_t)(f * DSTAR_FRAME_BITS));
        CHECK(memcmp(frames[f].voice, txf[f].voice, DSTAR_VOICE_BITS) == 0);
        dstar_bits_to_bytes_lsb(txf[f].voice, DSTAR_VOICE_BITS, vbytes);
        CHECK(memcmp(frames[f].voice_bytes, vbytes, DSTAR_VOICE_BYTES) == 0);
        if ((f % DSTAR_RESYNC_INTERVAL_FRAMES) == 0u) {
            CHECK(frames[f].is_resync == 1u);
            CHECK(frames[f].resync_variant == DSTAR_RESYNC_JARL);
            CHECK(frames[f].resync_expected == 1u);
            CHECK(frames[f].data_valid == 0u);
            CHECK(frames[f].data_bytes[0] == 0x55u &&
                  frames[f].data_bytes[1] == 0x2Du &&
                  frames[f].data_bytes[2] == 0x16u);
            dstar_word_to_bits_msb(DSTAR_RESYNC_WORD, 24u, bits24);
            CHECK(memcmp(frames[f].data, bits24, 24u) == 0);
            CHECK(memcmp(frames[f].data_raw, bits24, 24u) == 0);
        } else {
            CHECK(frames[f].is_resync == 0u);
            CHECK(frames[f].resync_variant == DSTAR_RESYNC_NONE);
            CHECK(frames[f].resync_expected == 0u);
            CHECK(frames[f].data_valid == 1u);
            CHECK(memcmp(frames[f].data_bytes, txf[f].data,
                         DSTAR_DATA_BYTES) == 0);
            dstar_bytes_to_bits_lsb(txf[f].data, DSTAR_DATA_BYTES, bits24);
            CHECK(memcmp(frames[f].data, bits24, 24u) == 0);
        }
    }
    CHECK(frames[21].start_bit - frames[0].start_bit == 2016u);
    CHECK(frames[42].start_bit - frames[21].start_bit == 2016u);

    CHECK(dstar_rx_init(&rx, NULL) == DSTAR_OK);
    for (i = 0u; i < txlen; i++) {
        dstar_event ev = dstar_rx_push_bit(&rx, tx[i]);
        if (ev == DSTAR_EVT_HEADER) {
            ev_header++;
            CHECK(rx.header.crc_ok == 1u &&
                  strcmp(rx.header.my, "W1ABC") == 0);
        } else if (ev == DSTAR_EVT_FRAME) {
            ev_frame++;
            CHECK(rx.frame.is_resync == 0u);
        } else if (ev == DSTAR_EVT_RESYNC) {
            ev_resync++;
            CHECK(rx.frame.is_resync == 1u);
        } else if (ev == DSTAR_EVT_TERMINATION) {
            ev_term++;
        } else if (ev == DSTAR_EVT_ERROR) {
            ev_error++;
        }
    }
    CHECK(ev_header == 1u && ev_resync == 3u && ev_frame == 40u);
    CHECK(ev_term == 1u && ev_error == 0u);
    CHECK(rx.state == DSTAR_RX_DONE && rx.header_valid == 1u);
    CHECK(rx.frames_decoded == 43u && rx.resync_frames == 3u);
    CHECK(rx.termination_seen == 1u);
}

static void test_tx_polarity_and_preamble(void)
{
    enum { NF = 3 };
    dstar_header h;
    dstar_header rh;
    dstar_frame frames[NF];
    dstar_tx_frame txf[NF];
    dstar_tx_config cfg;
    dstar_tx_config zcfg;
    dstar_rx_config rxcfg;
    dstar_parse_info info;
    uint8_t tx[TX_MAX_BITS];
    uint8_t inv[TX_MAX_BITS];
    uint8_t tx2[TX_MAX_BITS];
    size_t txlen = 0u;
    size_t len2 = 0u;
    size_t i;

    make_header(&h);
    memset(txf, 0, sizeof(txf));
    for (i = 0u; i < NF; i++) {
        fill_random_bits(txf[i].voice, DSTAR_VOICE_BITS);
        txf[i].data[0] = (uint8_t)(0x40u + i);
        txf[i].data[1] = (uint8_t)(0x80u + i);
        txf[i].data[2] = (uint8_t)(0xC0u + i);
    }

    dstar_tx_config_default(&cfg);
    CHECK(dstar_tx_build_transmission(&h, txf, NF, &cfg, tx, sizeof(tx),
                                      &txlen) == DSTAR_OK);
    CHECK(txlen == 739u + NF * 96u + 48u);

    /* Zero-initialised config has the same defaults (preamble 0 -> 64,
     * resync NONE -> JARL). */
    memset(&zcfg, 0, sizeof(zcfg));
    CHECK(dstar_tx_build_transmission(&h, txf, NF, &zcfg, tx2, sizeof(tx2),
                                      &len2) == DSTAR_OK);
    CHECK(len2 == txlen && memcmp(tx, tx2, txlen) == 0);

    /* Inverted output polarity is the bitwise inverse of the normal
     * transmission, including preamble, header, frames and termination. */
    cfg.polarity = DSTAR_POLARITY_INVERTED;
    CHECK(dstar_tx_build_transmission(&h, txf, NF, &cfg, inv, sizeof(inv),
                                      &len2) == DSTAR_OK);
    CHECK(len2 == txlen);
    for (i = 0u; i < txlen; i++) {
        CHECK(inv[i] == (uint8_t)(tx[i] ^ 1u));
    }

    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(inv, txlen, NULL, &rh, frames, NF,
                                   &info) == DSTAR_ERR_BAD_SYNC);
    CHECK(info.header_valid == 0u && info.frames_total == 0u);

    dstar_rx_config_default(&rxcfg);
    rxcfg.polarity = DSTAR_POLARITY_INVERTED;
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx, txlen, &rxcfg, &rh, frames, NF,
                                   &info) == DSTAR_ERR_BAD_SYNC);
    CHECK(info.header_valid == 0u && info.frames_total == 0u);

    memset(&info, 0, sizeof(info));
    memset(&rh, 0, sizeof(rh));
    memset(frames, 0, sizeof(frames));
    CHECK(dstar_parse_transmission(inv, txlen, &rxcfg, &rh, frames, NF,
                                   &info) == DSTAR_OK);
    CHECK(info.header_valid == 1u && info.termination_seen == 1u);
    CHECK(info.frames_total == NF && info.resync_total == 1u);
    CHECK(rh.crc_ok == 1u && strcmp(rh.ur, "CQCQCQ") == 0);
    for (i = 0u; i < NF; i++) {
        CHECK(memcmp(frames[i].voice, txf[i].voice, DSTAR_VOICE_BITS) == 0);
        if (i != 0u) {
            CHECK(memcmp(frames[i].data_bytes, txf[i].data,
                         DSTAR_DATA_BYTES) == 0);
        }
    }

    /* Streaming receiver with inverted polarity recovers the same events. */
    {
        dstar_rx rx;
        unsigned ev_header = 0u, ev_frame = 0u, ev_resync = 0u;
        unsigned ev_term = 0u, ev_error = 0u;

        CHECK(dstar_rx_init(&rx, &rxcfg) == DSTAR_OK);
        for (i = 0u; i < txlen; i++) {
            dstar_event ev = dstar_rx_push_bit(&rx, inv[i]);
            if (ev == DSTAR_EVT_HEADER) {
                ev_header++;
            } else if (ev == DSTAR_EVT_FRAME) {
                ev_frame++;
            } else if (ev == DSTAR_EVT_RESYNC) {
                ev_resync++;
            } else if (ev == DSTAR_EVT_TERMINATION) {
                ev_term++;
            } else if (ev == DSTAR_EVT_ERROR) {
                ev_error++;
            }
        }
        CHECK(ev_header == 1u && ev_resync == 1u && ev_frame == 2u);
        CHECK(ev_term == 1u && ev_error == 0u);
        CHECK(rx.frames_decoded == NF && rx.termination_seen == 1u);
    }

    /* Extended odd-length preamble (99 bits) and minimum 32-bit preamble. */
    dstar_tx_config_default(&cfg);
    cfg.preamble_bits = 99u;
    CHECK(dstar_tx_build_transmission(&h, txf, NF, &cfg, tx2, sizeof(tx2),
                                      &len2) == DSTAR_OK);
    CHECK(len2 == 99u + 15u + 660u + NF * 96u + 48u);
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx2, len2, NULL, &rh, frames, NF,
                                   &info) == DSTAR_OK);
    CHECK(info.header_start_bit == 99u + 15u);
    CHECK(info.frames_total == NF && info.bits_consumed == len2);
    CHECK(info.termination_seen == 1u && info.resync_total == 1u);
    CHECK(memcmp(frames[1].voice, txf[1].voice, DSTAR_VOICE_BITS) == 0);

    cfg.preamble_bits = 32u;
    CHECK(dstar_tx_build_transmission(&h, txf, NF, &cfg, tx2, sizeof(tx2),
                                      &len2) == DSTAR_OK);
    CHECK(len2 == 32u + 15u + 660u + NF * 96u + 48u);
    memset(&info, 0, sizeof(info));
    CHECK(dstar_parse_transmission(tx2, len2, NULL, &rh, frames, NF,
                                   &info) == DSTAR_OK);
    CHECK(info.header_start_bit == 32u + 15u);
    CHECK(info.frames_total == NF && info.termination_seen == 1u);
    CHECK(memcmp(frames[2].data_bytes, txf[2].data, DSTAR_DATA_BYTES) == 0);
}

static void test_tx_resync_variants_and_truncation(void)
{
    enum { NF = 22 };
    static const dstar_resync_variant variants[4] = {
        DSTAR_RESYNC_JARL, DSTAR_RESYNC_JARL_INV,
        DSTAR_RESYNC_PACKED, DSTAR_RESYNC_PACKED_INV
    };
    static const uint32_t words[4] = {
        DSTAR_RESYNC_WORD, DSTAR_RESYNC_WORD_INV,
        DSTAR_RESYNC_WORD_PACKED, DSTAR_RESYNC_WORD_PACKED_INV
    };
    dstar_header h;
    dstar_header rh;
    dstar_tx_config cfg;
    dstar_tx_frame txf[NF];
    dstar_parse_info info;
    dstar_frame frames[NF];
    uint8_t tx[TX_MAX_BITS];
    uint8_t tx2[TX_MAX_BITS];
    size_t txlen = 0u;
    size_t txlen2 = 0u;
    size_t i;
    size_t f;

    make_header(&h);
    memset(txf, 0, sizeof(txf));
    for (f = 0u; f < NF; f++) {
        fill_random_bits(txf[f].voice, DSTAR_VOICE_BITS);
        txf[f].data[0] = (uint8_t)(f * 17u + 3u);
        txf[f].data[1] = (uint8_t)(f * 29u + 5u);
        txf[f].data[2] = (uint8_t)(f * 43u + 7u);
    }

    for (i = 0u; i < 4u; i++) {
        dstar_tx_config_default(&cfg);
        cfg.resync_variant = variants[i];
        txlen = 0u;
        CHECK(dstar_tx_build_transmission(&h, txf, NF, &cfg, tx,
                                          sizeof(tx), &txlen) == DSTAR_OK);
        CHECK(txlen == 739u + NF * 96u + 48u);
        CHECK(dstar_bits_to_word_msb(&tx[739u + 72u], 24u) == words[i]);
        CHECK(dstar_bits_to_word_msb(&tx[739u + 21u * 96u + 72u], 24u) ==
              words[i]);

        memset(&info, 0, sizeof(info));
        memset(&rh, 0, sizeof(rh));
        memset(frames, 0, sizeof(frames));
        CHECK(dstar_parse_transmission(tx, txlen, NULL, &rh, frames, NF,
                                       &info) == DSTAR_OK);
        CHECK(info.frames_total == NF && info.frames_stored == NF);
        CHECK(info.resync_total == 2u && info.resync_missing == 0u);
        CHECK(info.termination_seen == 1u);
        CHECK(frames[0].is_resync == 1u &&
              frames[0].resync_variant == (uint8_t)variants[i]);
        CHECK(frames[21].is_resync == 1u &&
              frames[21].resync_variant == (uint8_t)variants[i]);
        CHECK(frames[21].start_bit - frames[0].start_bit == 2016u);
        CHECK(frames[1].is_resync == 0u && frames[1].data_valid == 1u);
        CHECK(memcmp(frames[1].data_bytes, txf[1].data,
                     DSTAR_DATA_BYTES) == 0);
    }

    /* Truncation and limited-capacity checks on a builder-produced
     * 21-frame transmission. */
    {
        enum { N21 = 21 };
        dstar_tx_config_default(&cfg);
        memset(&info, 0, sizeof(info));
        CHECK(dstar_tx_build_transmission(&h, txf, N21, &cfg, tx2,
                                          sizeof(tx2), &txlen2) == DSTAR_OK);
        CHECK(txlen2 == 739u + N21 * 96u + 48u);

        memset(&info, 0, sizeof(info));
        memset(&rh, 0, sizeof(rh));
        memset(frames, 0, sizeof(frames));
        CHECK(dstar_parse_transmission(tx2, txlen2 - 48u, NULL, &rh, frames,
                                       N21, &info) == DSTAR_ERR_TRUNCATED);
        CHECK(info.header_valid == 1u && info.termination_seen == 0u);
        CHECK(info.frames_total == N21 && info.frames_stored == N21);
        CHECK(info.resync_total == 1u);

        memset(&info, 0, sizeof(info));
        CHECK(dstar_parse_transmission(tx2, 739u + 4u * 96u + 50u, NULL, &rh,
                                       frames, N21, &info) ==
              DSTAR_ERR_TRUNCATED);
        CHECK(info.header_valid == 1u && info.termination_seen == 0u);
        CHECK(info.frames_total == 4u && info.frames_stored == 4u);

        memset(&info, 0, sizeof(info));
        CHECK(dstar_parse_transmission(tx2, 739u + 50u, NULL, &rh, frames,
                                       N21, &info) == DSTAR_ERR_TRUNCATED);
        CHECK(info.header_valid == 1u && info.frames_total == 0u);

        memset(&info, 0, sizeof(info));
        CHECK(dstar_parse_transmission(tx2, txlen2, NULL, &rh, frames, 5u,
                                       &info) == DSTAR_OK);
        CHECK(info.frames_total == N21 && info.frames_stored == 5u);
        for (i = 0u; i < 5u; i++) {
            CHECK(memcmp(frames[i].voice, txf[i].voice,
                         DSTAR_VOICE_BITS) == 0);
        }
    }
}

int main(void)
{
    printf("D-STAR clean-room host tests\n");
    RUN_TEST(test_bit_helpers);
    RUN_TEST(test_crc_and_header);
    RUN_TEST(test_conv_viterbi);
    RUN_TEST(test_interleaver);
    RUN_TEST(test_scrambler);
    RUN_TEST(test_resync_words);
    RUN_TEST(test_header_coded);
    RUN_TEST(test_dv_21_frames);
    RUN_TEST(test_dv_spacing_and_resync_variants);
    RUN_TEST(test_dv_polarity_preamble_stream);
    RUN_TEST(test_rejection_and_truncation);
    RUN_TEST(test_tx_config_and_args);
    RUN_TEST(test_tx_roundtrip_43_frames);
    RUN_TEST(test_tx_polarity_and_preamble);
    RUN_TEST(test_tx_resync_variants_and_truncation);

    printf("%u checks, %u failure%s\n", g_checks, g_failures,
           g_failures == 1u ? "" : "s");
    if (g_failures != 0u) {
        return 1;
    }
    printf("All tests passed.\n");
    return 0;
}

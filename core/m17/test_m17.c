/*
 * test_m17.c - Host tests for the clean-room M17 protocol engine.
 *
 * SPDX-License-Identifier: MIT
 *
 * Protocol vectors marked "conformance" are selected constants from
 * M17-Project/m17-conformance (test-vector data: CC0-1.0), pinned to
 * M17 spec 2.2.0 by the clean-room specification.  No conformance harness
 * code was copied.
 */
#include "m17.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static int g_checks;
static int g_failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_failures++;                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

static size_t hex_to_bytes(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = 0;
    int hi = -1;

    while (*hex) {
        int v;
        char c = *hex++;

        if (c == ' ' || c == '\n' || c == '\t')
            continue;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else return (size_t)-1;
        if (hi < 0) {
            hi = v;
        } else {
            if (n >= cap)
                return (size_t)-1;
            out[n++] = (uint8_t)((hi << 4) | v);
            hi = -1;
        }
    }
    return (hi < 0) ? n : (size_t)-1;
}

static int bytes_eq_hex(const uint8_t *buf, size_t len, const char *hex)
{
    uint8_t tmp[128];
    size_t n = hex_to_bytes(hex, tmp, sizeof(tmp));

    return n == len && memcmp(buf, tmp, len) == 0;
}

#define CHECK_HEX(buf, len, hex)                                             \
    do {                                                                     \
        g_checks++;                                                          \
        if (!bytes_eq_hex((buf), (len), (hex))) {                            \
            size_t _i;                                                       \
            g_failures++;                                                    \
            printf("FAIL %s:%d: %s\n  got: ", __FILE__, __LINE__, #buf);     \
            for (_i = 0; _i < (len); _i++) printf("%02x", (buf)[_i]);        \
            printf("\n  exp: %s\n", (hex));                                  \
        }                                                                    \
    } while (0)

static uint32_t g_rng = 0x12345678u;

static uint32_t rng_next(void)
{
    uint32_t x = g_rng;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

static void fill_payload(uint8_t p[16], unsigned seed)
{
    unsigned i;

    for (i = 0; i < 16; i++)
        p[i] = (uint8_t)((seed * 29u + i * 17u + 3u) & 0xFFu);
}

static int lsf_equal(const m17_lsf_t *a, const m17_lsf_t *b)
{
    return memcmp(a->dst, b->dst, 6) == 0 &&
           memcmp(a->src, b->src, 6) == 0 &&
           a->type == b->type &&
           memcmp(a->meta, b->meta, 14) == 0 &&
           a->crc == b->crc;
}

static int bytes_all_zero(const uint8_t *p, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (p[i] != 0)
            return 0;
    }
    return 1;
}

static void make_lsf(uint16_t type, m17_lsf_t *lsf, uint8_t raw[30])
{
    static const uint8_t dst[6] = {0x12, 0x02, 0xBC, 0xCE, 0xCA, 0xED};
    static const uint8_t src[6] = {0x00, 0x00, 0x4B, 0x13, 0xD1, 0x06};

    memset(lsf, 0, sizeof(*lsf));
    memcpy(lsf->dst, dst, 6);
    memcpy(lsf->src, src, 6);
    lsf->type = type;
    m17_lsf_encode(lsf, raw);
    m17_lsf_parse(raw, lsf);
}

static void flip_payload_bit(uint8_t frame[48], size_t bit_index)
{
    bit_index %= M17_PAYLOAD_BITS;
    frame[2 + bit_index / 8] ^= (uint8_t)(1u << (7 - (bit_index % 8)));
}

/* Flip combined Type 2/3 bit x before interleaving. */
static void flip_combined_bit(uint8_t frame[48], size_t combined_index)
{
    flip_payload_bit(frame, m17_interleave_index(combined_index));
}

static const char *HEX_LSF_RAW =
    "1202bccecaed00004b13d106000500000000000000000000000000009212";
static const char *HEX_LSF_FRAME =
    "55f7963d8b918bd7a44b9b0eeed09aa8e57d16c05c1d830fec6a6c2139d816f8"
    "58f09d09d082f1368297f318eda9f822";
static const char *HEX_STREAM_FRAME0 =
    "ff5dd0a8d3b984ee84701f6dd45f1bfb5ebc01549eaa295cf96d490f4cb949e8"
    "967765ebbfde83f17780c816f27a26c4";

/* ------------------------------------------------------------------------- */

static void test_crc(void)
{
    uint8_t bytes[256];
    uint16_t crc;
    uint8_t raw[30];
    unsigned i;

    for (i = 0; i < 256; i++)
        bytes[i] = (uint8_t)i;

    CHECK(m17_crc16(NULL, 0) == 0xFFFFu);
    CHECK(m17_crc16((const uint8_t *)"", 0) == 0xFFFFu);
    CHECK(m17_crc16((const uint8_t *)"A", 1) == 0x206Eu);
    CHECK(m17_crc16((const uint8_t *)"123456789", 9) == 0x772Bu);
    CHECK(m17_crc16(bytes, 256) == 0x1C31u);

    crc = 0xFFFFu;
    for (i = 0; i < 9; i++)
        crc = m17_crc16_update(crc, (uint8_t)"123456789"[i]);
    CHECK(crc == 0x772Bu);

    /* LSF CRC residue over a valid 30-byte LSF is zero. */
    CHECK(hex_to_bytes(HEX_LSF_RAW, raw, sizeof(raw)) == 30);
    CHECK(m17_crc16(raw, 28) == 0x9212u);
    CHECK(m17_lsf_crc_residue_ok(raw));
    raw[28] ^= 0x01;
    CHECK(!m17_lsf_crc_residue_ok(raw));
}

static uint32_t flip_three(uint32_t cw, unsigned a, unsigned b, unsigned c)
{
    return cw ^ (1u << a) ^ (1u << b) ^ (1u << c);
}

static void test_golay(void)
{
    static const uint32_t samples[] = {0x000, 0x123, 0x800, 0xA5C, 0xFFF};
    uint32_t cw, data;
    uint8_t corr;
    unsigned d, i, j, k;
    int all_ok;

    /* Conformance vector golay/encode/pattern-123. */
    CHECK(m17_golay_encode(0x123u) == 0x1230ACu);
    CHECK(m17_golay_encode(0x000u) == 0x000000u);

    all_ok = 1;
    for (d = 0; d < 4096; d++) {
        uint32_t t;
        unsigned ones = 0;

        cw = m17_golay_encode(d);
        if ((cw >> 12) != d) /* systematic */
            all_ok = 0;
        for (t = cw; t != 0; t >>= 1)
            ones += (unsigned)(t & 1u);
        if ((ones & 1u) != 0) /* extended code is even parity */
            all_ok = 0;
        if (m17_golay_decode(cw, &data, &corr) != M17_OK || data != d ||
            corr != 0)
            all_ok = 0;
    }
    CHECK(all_ok);

    /* Exhaustive 1, 2 and 3 bit corrections for two data words. */
    all_ok = 1;
    for (d = 0; d < 2; d++) {
        uint32_t orig = samples[d ? 3 : 1];
        uint32_t enc = m17_golay_encode(orig);

        for (i = 0; i < 24; i++) {
            if (m17_golay_decode(enc ^ (1u << i), &data, &corr) != M17_OK ||
                data != orig || corr != 1)
                all_ok = 0;
        }
        for (i = 0; i < 24; i++) {
            for (j = i + 1; j < 24; j++) {
                uint32_t r = enc ^ (1u << i) ^ (1u << j);
                if (m17_golay_decode(r, &data, &corr) != M17_OK ||
                    data != orig || corr != 2)
                    all_ok = 0;
            }
        }
        for (i = 0; i < 24; i++) {
            for (j = i + 1; j < 24; j++) {
                for (k = j + 1; k < 24; k++) {
                    uint32_t r = flip_three(enc, i, j, k);
                    if (m17_golay_decode(r, &data, &corr) != M17_OK ||
                        data != orig || corr != 3)
                        all_ok = 0;
                }
            }
        }
    }
    CHECK(all_ok);

    /* Conformance vector golay/decode/123-4err-1: four errors must be
     * reported as uncorrectable, not guessed. */
    data = 0xDEADu;
    corr = 0xAAu;
    CHECK(m17_golay_decode(0x86B0ACu, &data, &corr) == M17_ERR_GOLAY);
    CHECK(data == 0 && corr == 0);

    all_ok = 1;
    for (d = 0; d < 3; d++) {
        uint32_t orig = samples[d ? (d == 1 ? 1 : 3) : 0];
        uint32_t enc = m17_golay_encode(orig);
        for (i = 0; i < 64; i++) {
            unsigned chosen[4];
            uint32_t mask = 0;

            for (j = 0; j < 4; j++) {
                unsigned pos;
                int dup;

                do {
                    pos = rng_next() % 24u;
                    dup = 0;
                    for (k = 0; k < j; k++) {
                        if (chosen[k] == pos)
                            dup = 1;
                    }
                } while (dup);
                chosen[j] = pos;
                mask |= 1u << pos;
            }
            if (m17_golay_decode(enc ^ mask, &data, &corr) != M17_ERR_GOLAY ||
                data != 0 || corr != 0)
                all_ok = 0;
        }
    }
    CHECK(all_ok);
}

static void test_conv_viterbi(void)
{
    uint8_t in[244], coded[488], dec[248];
    int8_t soft[488];
    size_t dec_len = 0;
    uint32_t metric = 0;
    unsigned i, t;
    int st, all_ok;

    /* All-zero input gives all-zero coded output. */
    memset(in, 0, sizeof(in));
    memset(coded, 0xAA, sizeof(coded));
    m17_conv_encode(in, 64, coded);
    all_ok = 1;
    for (i = 0; i < (64 + 4) * 2; i++) {
        if (coded[i] != 0)
            all_ok = 0;
    }
    CHECK(all_ok);

    /* Clean full-rate roundtrip with several lengths. */
    all_ok = 1;
    for (t = 0; t < 24; t++) {
        size_t len = 16u + (t * 9u) % 220u; /* up to 235 */
        size_t total = (len + 4u) * 2u;

        for (i = 0; i < len; i++)
            in[i] = (uint8_t)(rng_next() & 1u);
        m17_conv_encode(in, len, coded);
        memset(soft, 0, sizeof(soft));
        for (i = 0; i < total; i++)
            soft[i] = (int8_t)coded[i];
        st = m17_viterbi_decode(soft, total, dec, sizeof(dec), &dec_len,
                                &metric);
        if (st != M17_OK || dec_len != len + 4u || metric != 0)
            all_ok = 0;
        for (i = 0; i < len; i++) {
            if (dec[i] != in[i])
                all_ok = 0;
        }
        for (i = 0; i < 4; i++) {
            if (dec[len + i] != 0)
                all_ok = 0;
        }
    }
    CHECK(all_ok);

    /* LSF-sized block (240 data + 4 tail = 488 coded bits) with isolated
     * hard errors and erasures. */
    for (i = 0; i < 240; i++)
        in[i] = (uint8_t)(rng_next() & 1u);
    m17_conv_encode(in, 240, coded);
    for (i = 0; i < 488; i++)
        soft[i] = (int8_t)coded[i];
    for (i = 5; i < 488; i += 61)
        soft[i] ^= 1; /* eight isolated errors */
    st = m17_viterbi_decode(soft, 488, dec, sizeof(dec), &dec_len, &metric);
    CHECK(st == M17_OK && dec_len == 244 && metric == 8);
    CHECK(memcmp(dec, in, 240) == 0);
    CHECK(dec[240] == 0 && dec[241] == 0 && dec[242] == 0 && dec[243] == 0);

    for (i = 0; i < 488; i++)
        soft[i] = (int8_t)coded[i];
    for (i = 11; i < 488; i += 67)
        soft[i] = -1; /* erasures cost zero */
    st = m17_viterbi_decode(soft, 488, dec, sizeof(dec), &dec_len, &metric);
    CHECK(st == M17_OK && metric == 0);
    CHECK(memcmp(dec, in, 240) == 0);

    CHECK(m17_viterbi_decode(soft, 487, dec, sizeof(dec), &dec_len, NULL) ==
          M17_ERR_ARG);
    CHECK(m17_viterbi_decode(soft, 488, dec, 10, &dec_len, NULL) ==
          M17_ERR_RANGE);
}

static void test_fec_primitives(void)
{
    static const char *RND_IN =
        "8fc27363afe256513b9a5b8008721261e87961d9c2e2d0581949c5cc419b063d"
        "ef8e3dd71a8f5088cf7a427d4ec0";
    static const char *RND_OUT =
        "597791532d1dd23381d4cd10d0eacf3ce4b1339a53ff28367166f0165571cb4b"
        "f603e857cbbcd79b98626f543603";
    static const char *IL_IN =
        "b8250f7befbb586bce2227383c1e8b2d5fb077696d0cf9e275dec624b2fa00b8"
        "e45d65337559030ee836dc55b497";
    static const char *IL_OUT =
        "bde9a91db207bc2f2a487a781565cd9f39bb8c0ecae438f686326f443bfe735f"
        "9130632d017cf67867d6a45d4671";
    static const char *P1_IN =
        "517e74b9d04589697b7fb39f4f0396d4a666a0f2e01739d33ed1a403f1622c8f"
        "a73cc0968aa0c6460f5d1722ee53319fefa3b22e9c2c38b90f658b508f";
    static const char *P1_OUT =
        "65e6ade1395475fa675c18f62db21d607b35bd4e01f292d3c676154906698eb0"
        "64fe8d93f74da58c51cf47467227";
    static const char *P2_IN =
        "6c72a9b9bce5316a1217728afcb2d82883753056717c63db4311b0e0a883884b"
        "b2b249c14d";
    static const char *P2_OUT =
        "6c6552e6e723174245d945fca5b0a21ba304ce1f19ed43036382c41885766c94"
        "e04d";
    uint8_t bytes[61], out[46], bits[488], out_bits[488];
    uint8_t in_bits[368], inter[368];
    int8_t soft[488];
    uint8_t dec[244];
    size_t n, dec_len;
    unsigned i, trial;
    int all_ok;

    /* Interleaver QPP table entries from the specification Appendix F. */
    CHECK(m17_interleave_index(0) == 0);
    CHECK(m17_interleave_index(1) == 137);
    CHECK(m17_interleave_index(2) == 90);
    CHECK(m17_interleave_index(3) == 227);
    CHECK(m17_interleave_index(367) != 999); /* in range */

    /* Conformance vector randomize/random. */
    CHECK(hex_to_bytes(RND_IN, bytes, sizeof(bytes)) == 46);
    m17_bytes_to_bits(bytes, 46, in_bits);
    m17_randomize_bits(in_bits, inter);
    m17_bits_to_bytes(inter, 368, out);
    CHECK_HEX(out, 46, RND_OUT);

    /* In-place and derandomize inverse. */
    memcpy(inter, in_bits, 368);
    m17_randomize_bits(inter, inter);
    m17_derandomize_bits(inter, inter);
    all_ok = 1;
    for (i = 0; i < 368; i++) {
        if (inter[i] != in_bits[i])
            all_ok = 0;
    }
    CHECK(all_ok);
    CHECK(m17_randomizer_byte(0) == 0xD6);
    CHECK(m17_randomizer_byte(45) == 0xC3);
    CHECK(m17_randomizer_byte(46) == 0xD6);

    /* Conformance vector interleave/random and deinterleave inverse. */
    CHECK(hex_to_bytes(IL_IN, bytes, sizeof(bytes)) == 46);
    m17_bytes_to_bits(bytes, 46, in_bits);
    m17_interleave(in_bits, inter);
    m17_bits_to_bytes(inter, 368, out);
    CHECK_HEX(out, 46, IL_OUT);
    m17_deinterleave(inter, out_bits);
    all_ok = 1;
    for (i = 0; i < 368; i++) {
        if (out_bits[i] != in_bits[i])
            all_ok = 0;
    }
    CHECK(all_ok);

    /* Random interleave/deinterleave roundtrips. */
    all_ok = 1;
    for (trial = 0; trial < 64; trial++) {
        for (i = 0; i < 368; i++)
            in_bits[i] = (uint8_t)(rng_next() & 1u);
        m17_interleave(in_bits, inter);
        m17_deinterleave(inter, out_bits);
        if (memcmp(in_bits, out_bits, 368) != 0)
            all_ok = 0;
    }
    CHECK(all_ok);

    /* Conformance vector puncture/p1-lsf-random. */
    CHECK(hex_to_bytes(P1_IN, bytes, sizeof(bytes)) == 61);
    m17_bytes_to_bits(bytes, 61, bits);
    m17_puncture_p1(bits, out_bits);
    m17_bits_to_bytes(out_bits, 368, out);
    CHECK_HEX(out, 46, P1_OUT);

    /* Depuncture P1 restores the 488 positions with 120 erasures. */
    m17_depuncture_p1(out_bits, soft);
    {
        unsigned kept = 0, erased = 0;
        for (i = 0; i < 488; i++) {
            if (soft[i] < 0) erased++;
            else kept++;
        }
        CHECK(kept == 368 && erased == 120);
    }

    /* Conformance vector puncture/p2-stream-random. */
    CHECK(hex_to_bytes(P2_IN, bytes, sizeof(bytes)) == 37);
    m17_bytes_to_bits(bytes, 37, bits);
    m17_puncture_p2(bits, out_bits);
    m17_bits_to_bytes(out_bits, 272, out);
    CHECK_HEX(out, 34, P2_OUT);

    m17_depuncture_p2(out_bits, soft);
    {
        unsigned kept = 0, erased = 0;
        for (i = 0; i < 296; i++) {
            if (soft[i] < 0) erased++;
            else kept++;
        }
        CHECK(kept == 272 && erased == 24);
    }

    /* Full LSF FEC pipeline without interleave/randomizer: encode -> P1 ->
     * depuncture -> Viterbi. */
    all_ok = 1;
    for (trial = 0; trial < 16; trial++) {
        uint8_t msg[244], coded[488], punct[368];
        int8_t dsoft[488];

        for (i = 0; i < 240; i++)
            msg[i] = (uint8_t)(rng_next() & 1u);
        m17_conv_encode(msg, 240, coded);
        m17_puncture_p1(coded, punct);
        m17_depuncture_p1(punct, dsoft);
        if (m17_viterbi_decode(dsoft, 488, dec, sizeof(dec), &dec_len,
                               NULL) != M17_OK || dec_len != 244)
            all_ok = 0;
        for (i = 0; i < 240; i++) {
            if (dec[i] != msg[i])
                all_ok = 0;
        }
        for (i = 0; i < 4; i++) {
            if (dec[240 + i] != 0)
                all_ok = 0;
        }
    }
    CHECK(all_ok);
    n = dec_len;
    CHECK(n == 244);
}

static void test_address(void)
{
    static const uint8_t zero_addr[6] = {0, 0, 0, 0, 0, 0};
    uint8_t a[6], b[6];
    static const uint8_t reserved_40_9[6] = {0xEE, 0x6B, 0x28, 0x00, 0x00, 0x00};
    static const uint8_t extended[6] = {0xF4, 0x61, 0x09, 0x00, 0x00, 0x00};
    char out[10];

    /* Conformance vector callsign/encode/published-ab1cd. */
    CHECK(m17_address_encode("AB1CD", a) == M17_OK);
    CHECK_HEX(a, 6, "0000009fdd51");
    CHECK(m17_address_decode(a, out) == M17_OK);
    CHECK(strcmp(out, "AB1CD") == 0);

    CHECK(m17_address_encode("ab1cd", b) == M17_OK);
    CHECK(memcmp(a, b, 6) == 0);
    CHECK(m17_address_encode("AB1CD   ", b) == M17_OK);
    CHECK(memcmp(a, b, 6) == 0);
    CHECK(m17_address_decode(b, out) == M17_OK);
    CHECK(strcmp(out, "AB1CD") == 0);

    CHECK(m17_address_encode("@ALL", a) == M17_OK);
    CHECK_HEX(a, 6, "ffffffffffff");
    CHECK(m17_address_decode(a, out) == M17_OK);
    CHECK(strcmp(out, "@ALL") == 0);
    CHECK(m17_address_encode("@all", b) == M17_OK);
    CHECK(memcmp(a, b, 6) == 0);

    /* Conformance vector callsign/decode/hash-abc. */
    CHECK(m17_address_encode("#ABC", a) == M17_OK);
    CHECK_HEX(a, 6, "ee6b28001311");
    CHECK(m17_address_decode(a, out) == M17_OK);
    CHECK(strcmp(out, "#ABC") == 0);
    CHECK(m17_address_encode("#abc", b) == M17_OK);
    CHECK(memcmp(a, b, 6) == 0);

    CHECK(m17_address_encode("W1AW", a) == M17_OK);
    CHECK(m17_address_decode(a, out) == M17_OK);
    CHECK(strcmp(out, "W1AW") == 0);
    CHECK(m17_address_encode("N0CALL", a) == M17_OK);
    CHECK(m17_address_decode(a, out) == M17_OK);
    CHECK(strcmp(out, "N0CALL") == 0);
    CHECK(m17_address_encode("M17-M17 C", a) == M17_OK);
    CHECK(m17_address_decode(a, out) == M17_OK);
    CHECK(strcmp(out, "M17-M17 C") == 0);
    CHECK(m17_address_encode(".........", a) == M17_OK);
    CHECK(m17_address_decode(a, out) == M17_OK);
    CHECK(strcmp(out, ".........") == 0);
    CHECK(m17_address_encode("#........", a) == M17_OK);
    CHECK(m17_address_decode(a, out) == M17_OK);
    CHECK(strcmp(out, "#........") == 0);

    /* Rejections. */
    CHECK(m17_address_encode("", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("         ", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("ABCDEFGHIJ", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("AB@CD", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("AB1CD*", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("#", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("#       ", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("#ABCDEFGHI", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("#AB#CD", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("@AL", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("@ALLX", a) == M17_ERR_ARG);
    CHECK(m17_address_encode("ALL!", a) == M17_ERR_ARG);

    CHECK(m17_address_decode(zero_addr, out) == M17_ERR_RESERVED_TYPE);
    CHECK(out[0] == '\0');
    CHECK(m17_address_decode(reserved_40_9, out) == M17_ERR_RESERVED_TYPE);
    CHECK(m17_address_decode(extended, out) == M17_ERR_RESERVED_TYPE);
}

static void test_lsf(void)
{
    uint8_t raw[30], raw2[30], frame[48], frame2[48];
    m17_lsf_t lsf, dec, built;
    m17_type_t ti;
    unsigned i, trial;
    int st, all_ok;
    int ok_count = 0, err_count = 0, mismatch = 0;

    /* Conformance vector lsf/encode/voice-basic. */
    CHECK(hex_to_bytes(HEX_LSF_RAW, raw, sizeof(raw)) == 30);
    CHECK(m17_lsf_parse(raw, &lsf) == M17_OK);
    CHECK_HEX(lsf.dst, 6, "1202bccecaed");
    CHECK_HEX(lsf.src, 6, "00004b13d106");
    CHECK(lsf.type == 0x0005u);
    CHECK(lsf.crc == 0x9212u);
    CHECK(bytes_all_zero(lsf.meta, 14));

    m17_type_decode(lsf.type, &ti);
    CHECK(ti.stream_mode);
    CHECK(ti.data_type == M17_DATA_VOICE);
    CHECK(ti.enc_type == M17_ENC_NONE);
    CHECK(ti.enc_subtype == 0 && ti.meta_type == M17_META_TEXT);
    CHECK(ti.can == 0);
    CHECK(!ti.signed_stream);
    CHECK(ti.reserved_bits == 0);
    CHECK(m17_type_encode(&ti) == 0x0005u);
    CHECK(m17_lsf_check_stream(&lsf, NULL) == M17_OK);

    /* Field encode roundtrip and official frame bytes. */
    CHECK(m17_lsf_encode(&lsf, raw2) == M17_OK);
    CHECK_HEX(raw2, 30, HEX_LSF_RAW);
    CHECK(m17_lsf_frame_encode(&lsf, frame) == M17_OK);
    CHECK_HEX(frame, 48, HEX_LSF_FRAME);
    CHECK(m17_lsf_frame_decode(frame, &dec) == M17_OK);
    CHECK(lsf_equal(&lsf, &dec));
    CHECK(m17_lsf_frame_decode_stream(frame, &dec, &ti) == M17_OK);
    CHECK(lsf_equal(&lsf, &dec));

    /* CRC rejection: tamper raw LSF without recomputing CRC, then FEC-encode. */
    memcpy(raw2, raw, 30);
    raw2[5] ^= 0x01;
    CHECK(m17_lsf_frame_encode_raw(raw2, frame2) == M17_OK);
    CHECK(m17_lsf_frame_decode(frame2, &dec) == M17_ERR_CRC);
    raw2[5] ^= 0x01;
    raw2[28] ^= 0x01;
    CHECK(m17_lsf_frame_encode_raw(raw2, frame2) == M17_OK);
    CHECK(m17_lsf_frame_decode(frame2, &dec) == M17_ERR_CRC);

    /* Wrong sync rejection. */
    memcpy(frame2, frame, 48);
    frame2[0] = 0xFF;
    frame2[1] = 0x5D;
    CHECK(m17_lsf_frame_decode(frame2, &dec) == M17_ERR_SYNC);
    frame2[0] = 0x12;
    frame2[1] = 0x34;
    CHECK(m17_lsf_frame_decode(frame2, &dec) == M17_ERR_SYNC);

    /* FEC corrects scattered payload-bit errors. */
    memcpy(frame2, frame, 48);
    {
        static const size_t pos[] = {0, 37, 89, 140, 201, 255, 301, 350};
        for (i = 0; i < sizeof(pos) / sizeof(pos[0]); i++)
            flip_payload_bit(frame2, pos[i]);
    }
    CHECK(m17_lsf_frame_decode(frame2, &dec) == M17_OK);
    CHECK(lsf_equal(&lsf, &dec));

    /* Random bit errors: either reject or recover the exact LSF (CRC guards
     * against accepting corrupted content). */
    g_rng = 0xC0FFEE01u;
    for (trial = 0; trial < 200; trial++) {
        unsigned nerr = trial % 13u;
        uint16_t used[16];
        unsigned e;

        memcpy(frame2, frame, 48);
        for (e = 0; e < nerr; e++) {
            size_t pos;
            unsigned u;
            int dup;

            do {
                pos = rng_next() % M17_PAYLOAD_BITS;
                dup = 0;
                for (u = 0; u < e; u++) {
                    if (used[u] == pos)
                        dup = 1;
                }
            } while (dup);
            used[e] = (uint16_t)pos;
            flip_payload_bit(frame2, pos);
        }
        st = m17_lsf_frame_decode(frame2, &dec);
        if (st == M17_OK) {
            ok_count++;
            if (!lsf_equal(&lsf, &dec))
                mismatch++;
        } else {
            err_count++;
        }
    }
    CHECK(mismatch == 0);
    CHECK(ok_count > 0);
    CHECK(err_count > 0);

    /* Construction helper used by later tests. */
    make_lsf(0x0005u, &built, raw2);
    CHECK(built.dst[0] == 0x12 && built.src[2] == 0x4B);
    CHECK(hex_to_bytes(HEX_LSF_RAW, raw, sizeof(raw)) == 30);
    all_ok = 1;
    (void)all_ok;
}

static void test_stream_frame(void)
{
    uint8_t raw[30], frame[48], frame2[48], payload[16], payload2[16];
    m17_stream_frame_t sf;
    uint8_t lich[6], lich2[6], bits96[96], errors[4];
    uint8_t type3[272], type3_bad[272];
    uint16_t fn;
    int st, all_ok;
    unsigned cnt, i, g;

    CHECK(hex_to_bytes(HEX_LSF_RAW, raw, sizeof(raw)) == 30);
    fill_payload(payload, 0);
    for (i = 0; i < 16; i++)
        payload[i] = (uint8_t)i; /* 00 01 02 ... 0f */

    /* Conformance vector stream/encode/voice-basic-lich0. */
    CHECK(m17_stream_frame_encode(raw, 0, 0x0000u, payload, frame) == M17_OK);
    CHECK_HEX(frame, 48, HEX_STREAM_FRAME0);
    CHECK(m17_lich_pack(raw, 0, lich) == M17_OK);
    CHECK_HEX(lich, 6, "1202bcceca00");
    m17_lich_encode_bits(lich, bits96);
    {
        uint8_t ib[12];
        m17_bits_to_bytes(bits96, 96, ib);
        CHECK_HEX(ib, 12, "1201792bce49cec591a0031d");
    }

    /* Conformance vector stream/decode/voice-basic-lich0. */
    memset(&sf, 0, sizeof(sf));
    CHECK(m17_stream_frame_decode(frame, &sf) == M17_OK);
    CHECK(sf.frame_type == M17_FRAME_STREAM);
    CHECK_HEX(sf.lich, 6, "1202bcceca00");
    CHECK_HEX(sf.lich_chunk, 5, "1202bcceca");
    CHECK(sf.lich_cnt == 0);
    CHECK(sf.lich_reserved == 0);
    CHECK(sf.lich_errors_total == 0);
    CHECK(sf.fn == 0x0000u && sf.seq == 0 && !sf.end_of_stream);
    CHECK(hex_to_bytes("000102030405060708090a0b0c0d0e0f", payload2, 16) == 16);
    CHECK(memcmp(sf.payload, payload2, 16) == 0);

    /* LICH counters 0..5, FN fields including end flag and wrap value. */
    all_ok = 1;
    for (cnt = 0; cnt < 6; cnt++) {
        static const uint16_t fns[] = {0x0000u, 0x0001u, 0x7FFFu,
                                       0x8000u, 0x8005u, 0x7FFEu};
        uint8_t expect_chunk[5];

        fill_payload(payload, 100u + cnt);
        fn = fns[cnt];
        st = m17_stream_frame_encode(raw, cnt, fn, payload, frame);
        if (st != M17_OK)
            all_ok = 0;
        memset(&sf, 0, sizeof(sf));
        if (m17_stream_frame_decode(frame, &sf) != M17_OK)
            all_ok = 0;
        memcpy(expect_chunk, raw + cnt * 5u, 5);
        if (memcmp(sf.lich_chunk, expect_chunk, 5) != 0)
            all_ok = 0;
        if (sf.lich_cnt != cnt)
            all_ok = 0;
        if (sf.fn != fn || sf.seq != (fn & 0x7FFFu))
            all_ok = 0;
        if (sf.end_of_stream != ((fn & 0x8000u) != 0))
            all_ok = 0;
        if (memcmp(sf.payload, payload, 16) != 0)
            all_ok = 0;
    }
    CHECK(all_ok);
    CHECK(m17_stream_frame_encode(raw, 6, 0, payload, frame) == M17_ERR_ARG);
    CHECK(m17_lich_pack(raw, 6, lich) == M17_ERR_ARG);

    /* Golay LICH: 3 errors per codeword correctable; 4 in one word rejected. */
    CHECK(m17_lich_pack(raw, 3, lich) == M17_OK);
    m17_lich_encode_bits(lich, bits96);
    for (g = 0; g < 4; g++) {
        bits96[g * 24 + 2] ^= 1;
        bits96[g * 24 + 7] ^= 1;
        bits96[g * 24 + 19] ^= 1;
    }
    CHECK(m17_lich_decode_bits(bits96, lich2, errors) == M17_OK);
    CHECK(memcmp(lich, lich2, 6) == 0);
    CHECK(errors[0] == 3 && errors[1] == 3 && errors[2] == 3 && errors[3] == 3);
    bits96[0] ^= 1; /* fourth error in first codeword */
    CHECK(m17_lich_decode_bits(bits96, lich2, errors) == M17_ERR_GOLAY);

    /* Same LICH error injection at frame level via interleaver positions. */
    fill_payload(payload, 7);
    CHECK(m17_stream_frame_encode(raw, 2, 0x002Au, payload, frame) == M17_OK);
    CHECK(m17_lich_pack(raw, 2, lich2) == M17_OK);
    memcpy(frame2, frame, 48);
    for (g = 0; g < 4; g++) {
        flip_combined_bit(frame2, g * 24 + 0);
        flip_combined_bit(frame2, g * 24 + 1);
        flip_combined_bit(frame2, g * 24 + 2);
    }
    memset(&sf, 0, sizeof(sf));
    CHECK(m17_stream_frame_decode(frame2, &sf) == M17_OK);
    CHECK(sf.lich_errors_total == 12);
    CHECK(sf.lich_cnt == 2);
    CHECK(memcmp(sf.lich, lich2, 6) == 0);
    CHECK(sf.fn == 0x002Au);
    CHECK(memcmp(sf.payload, payload, 16) == 0);

    memcpy(frame2, frame, 48);
    for (i = 0; i < 4; i++)
        flip_combined_bit(frame2, 24 + i); /* 4 errors in LICH word 1 */
    memset(&sf, 0, sizeof(sf));
    CHECK(m17_stream_frame_decode(frame2, &sf) == M17_ERR_GOLAY);
    CHECK(sf.frame_type == M17_FRAME_STREAM);
    CHECK(bytes_all_zero(sf.payload, 16));
    CHECK(sf.lich_errors[1] == 0 && sf.lich_errors_total == 0);

    /* Stream contents FEC: puncturing + Viterbi corrects isolated errors. */
    fill_payload(payload, 55);
    m17_stream_contents_encode(0xBEEFu, payload, type3);
    memcpy(type3_bad, type3, sizeof(type3));
    {
        static const size_t pos[] = {0, 19, 47, 88, 131, 177, 221, 260};
        for (i = 0; i < sizeof(pos) / sizeof(pos[0]); i++)
            type3_bad[pos[i]] ^= 1;
    }
    fn = 0;
    memset(payload2, 0, 16);
    CHECK(m17_stream_contents_decode(type3_bad, &fn, payload2) == M17_OK);
    CHECK(fn == 0xBEEFu);
    CHECK(memcmp(payload2, payload, 16) == 0);

    /* Wrong sync rejection. */
    memcpy(frame2, frame, 48);
    frame2[0] = 0x55;
    frame2[1] = 0xF7;
    CHECK(m17_stream_frame_decode(frame2, &sf) == M17_ERR_SYNC);
}

static void test_late_entry(void)
{
    uint8_t raw[30], bad_raw[30], lich[6], bad_lich[6];
    m17_late_entry_t le;
    unsigned i;
    static const uint8_t order2[6] = {2, 5, 0, 4, 1, 3};
    int st;

    CHECK(hex_to_bytes(HEX_LSF_RAW, raw, sizeof(raw)) == 30);

    /* In-order collection: ready only after the sixth chunk. */
    m17_late_entry_init(&le);
    for (i = 0; i < 6; i++) {
        CHECK(m17_lich_pack(raw, (uint8_t)i, lich) == M17_OK);
        st = m17_late_entry_push(&le, lich);
        CHECK(st == M17_OK);
        if (i < 5) {
            CHECK(!le.ready && !le.have_all);
            CHECK(le.have_mask == (uint8_t)((1u << (i + 1)) - 1u));
        }
    }
    CHECK(le.have_all && le.ready && le.crc_ok && le.have_mask == 0x3F);
    CHECK(le.crc_calc == 0x9212u);
    {
        m17_lsf_t expect;
        uint8_t tmp[30];

        CHECK(m17_lsf_parse(raw, &expect) == M17_OK);
        CHECK(lsf_equal(&le.lsf, &expect));
        CHECK(m17_lsf_encode(&le.lsf, tmp) == M17_OK);
        CHECK(memcmp(tmp, raw, 30) == 0);
    }

    /* Out-of-order chunks and duplicates still reconstruct the LSF. */
    m17_late_entry_init(&le);
    for (i = 0; i < 6; i++) {
        CHECK(m17_lich_pack(raw, order2[i], lich) == M17_OK);
        CHECK(m17_late_entry_push(&le, lich) == M17_OK);
        if (i < 5) {
            CHECK(!le.ready);
            /* duplicate push must not complete anything */
            CHECK(m17_late_entry_push(&le, lich) == M17_OK);
            CHECK(!le.ready);
        }
    }
    CHECK(le.ready && le.crc_ok && le.have_mask == 0x3F);
    CHECK(le.lsf.crc == 0x9212u);

    /* Bad CRC is reported; a later corrected chunk recovers the LSF. */
    memcpy(bad_raw, raw, 30);
    bad_raw[0] ^= 0x80;
    m17_late_entry_init(&le);
    for (i = 0; i < 5; i++) {
        CHECK(m17_lich_pack(bad_raw, (uint8_t)i, lich) == M17_OK);
        CHECK(m17_late_entry_push(&le, lich) == M17_OK);
        CHECK(!le.ready);
    }
    /* Fifth chunk (index 5) from original raw, chunks 0..4 from bad raw:
     * actually use bad chunk 5 too for a clean CRC failure test. */
    CHECK(m17_lich_pack(bad_raw, 5, lich) == M17_OK);
    CHECK(m17_late_entry_push(&le, lich) == M17_ERR_CRC);
    CHECK(le.have_all && !le.crc_ok && !le.ready);
    /* Correct chunk 0 arrives and fixes the assembled LSF. */
    CHECK(m17_lich_pack(raw, 0, lich) == M17_OK);
    CHECK(m17_late_entry_push(&le, lich) == M17_OK);
    CHECK(le.ready && le.crc_ok);
    CHECK(le.lsf.crc == 0x9212u);

    /* Invalid LICH_CNT 6/7 is rejected without touching chunks. */
    m17_late_entry_init(&le);
    CHECK(m17_lich_pack(raw, 0, lich) == M17_OK);
    CHECK(m17_late_entry_push(&le, lich) == M17_OK);
    memcpy(bad_lich, lich, 6);
    bad_lich[5] = (uint8_t)(6u << 5);
    CHECK(m17_lich_cnt(bad_lich) == 6);
    CHECK(m17_late_entry_push(&le, bad_lich) == M17_ERR_ARG);
    CHECK(le.have_mask == 0x01);

    /* Reserved bits in the LICH are ignored on receive. */
    lich[5] |= 0x1Fu;
    CHECK(m17_late_entry_push(&le, lich) == M17_OK);
    CHECK(m17_lich_cnt(lich) == 0);
}

static void test_preamble_sync(void)
{
    static const int8_t lsf_sync[8] = {3, 3, 3, 3, -3, -3, 3, -3};
    static const int8_t bert_sync[8] = {-3, 3, -3, -3, 3, 3, 3, 3};
    static const int8_t stream_sync[8] = {-3, -3, -3, -3, 3, 3, -3, 3};
    static const int8_t packet_sync[8] = {3, -3, 3, 3, -3, -3, -3, -3};
    int8_t sym[8], media[192], preamble[192], eot[192], full[576];
    uint8_t frame[48], frame2[48], raw[30];
    m17_lsf_t lsf, dec;
    m17_type_t ti;
    unsigned i, err;
    m17_frame_type_t ft;
    int st;

    CHECK(m17_sync_word(M17_FRAME_LSF) == 0x55F7u);
    CHECK(m17_sync_word(M17_FRAME_BERT) == 0xDF55u);
    CHECK(m17_sync_word(M17_FRAME_STREAM) == 0xFF5Du);
    CHECK(m17_sync_word(M17_FRAME_PACKET) == 0x75FFu);
    CHECK(m17_sync_type(0x55F7u) == M17_FRAME_LSF);
    CHECK(m17_sync_type(0xDF55u) == M17_FRAME_BERT);
    CHECK(m17_sync_type(0xFF5Du) == M17_FRAME_STREAM);
    CHECK(m17_sync_type(0x75FFu) == M17_FRAME_PACKET);
    CHECK(m17_sync_type(0x1234u) == -1);
    CHECK(m17_frame_type_from_sync(0xFF5Du, &ft) == M17_OK &&
          ft == M17_FRAME_STREAM);
    CHECK(m17_frame_type_from_sync(0x0000u, &ft) == M17_ERR_SYNC);
    CHECK(strcmp(m17_frame_type_name(M17_FRAME_STREAM), "Stream") == 0);
    CHECK(strcmp(m17_frame_type_name(M17_FRAME_LSF), "LSF") == 0);

    m17_sync_to_symbols(M17_FRAME_LSF, sym);
    CHECK(memcmp(sym, lsf_sync, 8) == 0);
    m17_sync_to_symbols(M17_FRAME_BERT, sym);
    CHECK(memcmp(sym, bert_sync, 8) == 0);
    m17_sync_to_symbols(M17_FRAME_STREAM, sym);
    CHECK(memcmp(sym, stream_sync, 8) == 0);
    m17_sync_to_symbols(M17_FRAME_PACKET, sym);
    CHECK(memcmp(sym, packet_sync, 8) == 0);

    /* Recognition tolerance: exact, one-symbol error, two-symbol rejection. */
    CHECK(m17_sync_from_symbols(lsf_sync, 1, &ft, &err) == M17_OK &&
          ft == M17_FRAME_LSF && err == 0);
    for (i = 0; i < 4; i++) {
        const int8_t *ref = (i == 0) ? lsf_sync : (i == 1) ? bert_sync :
                            (i == 2) ? stream_sync : packet_sync;
        memcpy(sym, ref, 8);
        sym[3] = (int8_t)(-sym[3]);
        CHECK(m17_sync_from_symbols(sym, 1, &ft, &err) == M17_OK &&
              (int)ft == (int)i && err == 1);
        CHECK(m17_sync_from_symbols(sym, 0, &ft, &err) == M17_ERR_SYNC);
        sym[6] = (int8_t)(-sym[6]);
        CHECK(m17_sync_from_symbols(sym, 1, &ft, &err) == M17_ERR_SYNC);
        CHECK(err == 2);
    }

    /* Dibit/symbol mapping including spec example 0xB4. */
    CHECK(m17_dibit_to_symbol(0) == 1);
    CHECK(m17_dibit_to_symbol(1) == 3);
    CHECK(m17_dibit_to_symbol(2) == -1);
    CHECK(m17_dibit_to_symbol(3) == -3);
    for (i = 0; i < 4; i++)
        CHECK(m17_symbol_to_dibit(m17_dibit_to_symbol((uint8_t)i)) == i);
    CHECK(m17_symbol_to_dibit(0) == 0xFFu);
    CHECK(m17_symbol_to_dibit(2) == 0xFFu);
    {
        static const int8_t b4[4] = {-1, -3, 3, 1};
        uint8_t d0 = m17_symbol_to_dibit(b4[0]);
        uint8_t d1 = m17_symbol_to_dibit(b4[1]);
        uint8_t d2 = m17_symbol_to_dibit(b4[2]);
        uint8_t d3 = m17_symbol_to_dibit(b4[3]);
        CHECK(((d0 << 6) | (d1 << 4) | (d2 << 2) | d3) == 0xB4u);
    }
    CHECK(hex_to_bytes(HEX_STREAM_FRAME0, frame, 48) == 48);
    {
        int8_t all192[M17_FRAME_SYMBOLS];
        uint8_t back[48];

        m17_frame_to_symbols(frame, all192);
        CHECK(memcmp(all192, stream_sync, 8) == 0);
        CHECK(m17_frame_from_symbols(all192, back) == M17_OK);
        CHECK(memcmp(back, frame, 48) == 0);
        all192[5] = 0;
        CHECK(m17_frame_from_symbols(all192, back) == M17_ERR_ARG);
    }

    /* Preamble generation and validation. */
    CHECK(m17_preamble_generate(M17_FRAME_LSF, preamble, 190) == M17_ERR_ARG);
    CHECK(m17_preamble_generate(M17_FRAME_LSF, preamble, 193) == M17_ERR_ARG);
    CHECK(m17_preamble_generate(M17_FRAME_STREAM, preamble, 192) == M17_ERR_ARG);
    CHECK(m17_preamble_generate(M17_FRAME_LSF, preamble, 192) == M17_OK);
    CHECK(preamble[0] == 3 && preamble[1] == -3 && preamble[190] == 3 &&
          preamble[191] == -3);
    CHECK(m17_preamble_validate(preamble, 192, M17_FRAME_LSF) == M17_OK);
    CHECK(m17_preamble_validate(preamble, 192, M17_FRAME_BERT) == M17_ERR_SYNC);
    CHECK(m17_preamble_validate(preamble, 190, M17_FRAME_LSF) == M17_ERR_SYNC);
    memcpy(media, preamble, 192);
    media[20] = (int8_t)-media[20];
    CHECK(m17_preamble_validate(media, 192, M17_FRAME_LSF) == M17_ERR_SYNC);

    CHECK(m17_preamble_generate(M17_FRAME_BERT, preamble, 192) == M17_OK);
    CHECK(preamble[0] == -3 && preamble[191] == 3);
    CHECK(m17_preamble_validate(preamble, 192, M17_FRAME_BERT) == M17_OK);
    /* Longer even preamble is accepted. */
    {
        int8_t longpre[256];
        CHECK(m17_preamble_generate(M17_FRAME_LSF, longpre, 256) == M17_OK);
        CHECK(m17_preamble_validate(longpre, 256, M17_FRAME_LSF) == M17_OK);
    }

    /* EoT marker: 192 symbols = 24 x 0x555D. */
    m17_eot_generate(eot);
    CHECK(m17_eot_validate(eot));
    for (i = 0; i < 8; i++) {
        static const int8_t pat[8] = {3, 3, 3, 3, 3, 3, -3, 3};
        CHECK(eot[i] == pat[i]);
    }
    memcpy(media, eot, 192);
    media[77] = (int8_t)-media[77];
    CHECK(!m17_eot_validate(media));

    /* Preamble + LSF frame + EoT complete symbol transmission. */
    CHECK(hex_to_bytes(HEX_LSF_RAW, raw, sizeof(raw)) == 30);
    CHECK(m17_lsf_parse(raw, &lsf) == M17_OK);
    CHECK(m17_lsf_frame_encode(&lsf, frame) == M17_OK);
    CHECK(m17_preamble_generate(M17_FRAME_LSF, full, 192) == M17_OK);
    m17_frame_to_symbols(frame, full + 192);
    m17_eot_generate(full + 384);
    CHECK(m17_preamble_validate(full, 192, M17_FRAME_LSF) == M17_OK);
    CHECK(m17_preamble_validate(full + 384, 192, M17_FRAME_LSF) ==
          M17_ERR_SYNC); /* EoT is not an alternating preamble */
    CHECK(m17_frame_from_symbols(full + 192, frame2) == M17_OK);
    CHECK(m17_lsf_frame_decode_stream(frame2, &dec, &ti) == M17_OK);
    CHECK(lsf_equal(&lsf, &dec));
    CHECK(m17_eot_validate(full + 384));

    /* Bad CRC after symbol roundtrip rejects. */
    raw[0] ^= 0x04;
    CHECK(m17_lsf_frame_encode_raw(raw, frame) == M17_OK);
    m17_frame_to_symbols(frame, full + 192);
    CHECK(m17_frame_from_symbols(full + 192, frame2) == M17_OK);
    st = m17_lsf_frame_decode(frame2, &dec);
    CHECK(st == M17_ERR_CRC);

    /* Frame whose LICH Golay is corrupted then decoded as LSF is rejected. */
    CHECK(hex_to_bytes(HEX_STREAM_FRAME0, frame, 48) == 48);
    CHECK(m17_lsf_frame_decode(frame, &dec) == M17_ERR_SYNC);
}

static void test_type_policy(void)
{
    static const struct {
        uint16_t type;
        int expect;
        bool meta_type_3;
        uint8_t can;
        bool stream_mode;
        uint8_t data_type;
        uint8_t enc_type;
        bool signed_stream;
        uint8_t reserved;
    } cases[] = {
        {0x0005u, M17_OK, false, 0, true, 2, 0, false, 0},
        {0x0003u, M17_OK, false, 0, true, 1, 0, false, 0},
        {0x0007u, M17_OK, false, 0, true, 3, 0, false, 0},
        {0x0065u, M17_OK, true, 0, true, 2, 0, false, 0}, /* META 11 ignored */
        {0xF005u, M17_OK, false, 0, true, 2, 0, false, 0xF}, /* reserved bits */
        {0x0785u, M17_OK, false, 15, true, 2, 0, false, 0}, /* CAN 15 */
        {0x0405u, M17_OK, false, 8, true, 2, 0, false, 0}, /* CAN 8 */
        {0x0004u, M17_ERR_PACKET_MODE, false, 0, false, 2, 0, false, 0},
        {0x0001u, M17_ERR_RESERVED_TYPE, false, 0, true, 0, 0, false, 0},
        {0x000Du, M17_ERR_ENCRYPTED, false, 0, true, 2, 1, false, 0},
        {0x0015u, M17_ERR_ENCRYPTED, false, 0, true, 2, 2, false, 0},
        {0x001Du, M17_ERR_RESERVED_TYPE, false, 0, true, 2, 3, false, 0},
        {0x0805u, M17_ERR_SIGNED_STREAM, false, 0, true, 2, 0, true, 0},
    };
    uint8_t raw[30];
    m17_lsf_t lsf;
    m17_type_t ti;
    m17_stream_rx_t rx;
    m17_stream_event_t ev;
    uint8_t payload[16], frame[48];
    unsigned i;
    int st;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        make_lsf(cases[i].type, &lsf, raw);
        CHECK(lsf.type == cases[i].type);
        st = m17_lsf_check_stream(&lsf, &ti);
        CHECK(st == cases[i].expect);
        CHECK(ti.raw == cases[i].type);
        CHECK(ti.stream_mode == cases[i].stream_mode);
        CHECK(ti.data_type == cases[i].data_type);
        CHECK(ti.enc_type == cases[i].enc_type);
        CHECK(ti.can == cases[i].can);
        CHECK(ti.signed_stream == cases[i].signed_stream);
        CHECK(ti.reserved_bits == cases[i].reserved);
        CHECK(ti.meta_type == ((cases[i].type >> 5) & 3u));
        if (cases[i].meta_type_3)
            CHECK(ti.meta_type == M17_META_RESERVED);
        CHECK(m17_type_encode(&ti) == cases[i].type);

        /* Session policy: unsupported streams never release payload. */
        m17_stream_rx_init(&rx);
        CHECK(m17_stream_rx_set_lsf(&rx, &lsf) == cases[i].expect);
        CHECK(rx.have_lsf);
        CHECK(rx.lsf_supported == (cases[i].expect == M17_OK));
        CHECK(rx.active == (cases[i].expect == M17_OK));

        fill_payload(payload, 200u + i);
        CHECK(m17_stream_frame_encode(raw, 0, 0x0001u, payload, frame) ==
              M17_OK);
        st = m17_stream_rx_frame(&rx, frame, &ev);
        CHECK(st == cases[i].expect);
        CHECK(ev.sync_seen && ev.frame_decoded);
        CHECK(ev.payload_valid == (cases[i].expect == M17_OK));
        CHECK(ev.lsf_known && ev.lsf_supported == (cases[i].expect == M17_OK));
        if (cases[i].expect == M17_OK) {
            CHECK(memcmp(ev.payload, payload, 16) == 0);
            CHECK(rx.frames_delivered == 1);
        } else {
            CHECK(bytes_all_zero(ev.payload, 16));
            CHECK(rx.frames_delivered == 0);
            CHECK(ev.status == cases[i].expect);
        }
    }
}

static void test_stream_session(void)
{
    uint8_t raw[30], frame[48], frame2[48], payload[16];
    m17_lsf_t lsf;
    m17_stream_rx_t rx;
    m17_stream_event_t ev;
    unsigned i;

    CHECK(hex_to_bytes(HEX_LSF_RAW, raw, sizeof(raw)) == 30);
    CHECK(m17_lsf_parse(raw, &lsf) == M17_OK);
    m17_stream_rx_init(&rx);

    /* Wrong sync before any LSF is not counted and does not arm anything. */
    CHECK(hex_to_bytes(HEX_LSF_FRAME, frame2, 48) == 48);
    CHECK(m17_stream_rx_frame(&rx, frame2, &ev) == M17_ERR_SYNC);
    CHECK(!ev.sync_seen && !ev.payload_valid);
    CHECK(rx.frames_received == 0);

    /* Normal stream: LSF, sequence, gap detection, end-of-stream. */
    CHECK(m17_stream_rx_set_lsf(&rx, &lsf) == M17_OK);
    CHECK(rx.active && rx.have_lsf && rx.lsf_supported && !rx.lsf_from_late_entry);

    fill_payload(payload, 1);
    CHECK(m17_stream_frame_encode(raw, 0, 0x0000u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.sync_seen && ev.frame_decoded && ev.payload_valid);
    CHECK(ev.lsf_known && ev.lsf_supported && !ev.lsf_from_late_entry);
    CHECK(ev.fn == 0 && ev.seq == 0 && !ev.end_of_stream);
    CHECK(!ev.gap_detected && ev.missed_frames == 0);
    CHECK(memcmp(ev.payload, payload, 16) == 0);
    CHECK(ev.lich_cnt == 0);

    fill_payload(payload, 2);
    CHECK(m17_stream_frame_encode(raw, 1, 0x0001u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && !ev.gap_detected && ev.seq == 1);
    CHECK(memcmp(ev.payload, payload, 16) == 0);

    /* FN jump 1 -> 5: three frames missed. */
    fill_payload(payload, 5);
    CHECK(m17_stream_frame_encode(raw, 5, 0x0005u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && ev.gap_detected && ev.missed_frames == 3);
    CHECK(ev.seq == 5);

    /* Sequence wrap 0x7FFE -> 0x7FFF -> 0x0000 is contiguous. */
    m17_stream_rx_init(&rx);
    CHECK(m17_stream_rx_set_lsf(&rx, &lsf) == M17_OK);
    fill_payload(payload, 6);
    CHECK(m17_stream_frame_encode(raw, 0, 0x7FFEu, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && !ev.gap_detected && ev.seq == 0x7FFEu);
    fill_payload(payload, 7);
    CHECK(m17_stream_frame_encode(raw, 1, 0x7FFFu, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && !ev.gap_detected && ev.seq == 0x7FFFu);
    CHECK(m17_stream_frame_encode(raw, 2, 0x0000u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && !ev.gap_detected && ev.seq == 0);

    /* Last frame: FN bit 15 set -> payload delivered and stream terminated. */
    fill_payload(payload, 8);
    CHECK(m17_stream_frame_encode(raw, 3, 0x8000u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && ev.end_of_stream);
    CHECK(ev.fn == 0x8000u && ev.seq == 0);
    CHECK(memcmp(ev.payload, payload, 16) == 0);
    CHECK(!rx.active && !rx.have_lsf && !rx.have_last_seq);

    /* A following frame without a new LSF must not be delivered. */
    fill_payload(payload, 9);
    CHECK(m17_stream_frame_encode(raw, 3, 0x8002u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_ERR_LATE_ENTRY);
    CHECK(ev.sync_seen && ev.frame_decoded && !ev.payload_valid);
    CHECK(bytes_all_zero(ev.payload, 16));
    CHECK(!rx.active);

    /* Timeout: 6 consecutive missed frame periods after last received frame. */
    m17_stream_rx_init(&rx);
    CHECK(m17_stream_rx_set_lsf(&rx, &lsf) == M17_OK);
    fill_payload(payload, 10);
    CHECK(m17_stream_frame_encode(raw, 0, 0x0000u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    for (i = 0; i < 5; i++)
        CHECK(m17_stream_rx_lost(&rx) == M17_OK);
    CHECK(rx.active && rx.have_lsf && rx.missed_periods == 5);
    CHECK(m17_stream_rx_lost(&rx) == M17_ERR_TIMEOUT);
    CHECK(!rx.active && !rx.have_lsf && rx.missed_periods == 0);
    CHECK(m17_stream_rx_lost(&rx) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_ERR_LATE_ENTRY);
    CHECK(!ev.payload_valid);

    /* A frame with valid Stream sync but undecodable contents still counts as
     * received for timeout purposes and withholds its payload. */
    m17_stream_rx_init(&rx);
    CHECK(m17_stream_rx_set_lsf(&rx, &lsf) == M17_OK);
    fill_payload(payload, 11);
    CHECK(m17_stream_frame_encode(raw, 0, 0x0010u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(m17_stream_rx_lost(&rx) == M17_OK);
    CHECK(rx.missed_periods == 1);
    memcpy(frame2, frame, 48);
    for (i = 0; i < 4; i++)
        flip_combined_bit(frame2, 24 + i); /* LICH word 1 uncorrectable */
    CHECK(m17_stream_rx_frame(&rx, frame2, &ev) == M17_ERR_GOLAY);
    CHECK(ev.sync_seen && !ev.frame_decoded && !ev.payload_valid);
    CHECK(bytes_all_zero(ev.payload, 16));
    CHECK(rx.missed_periods == 0);
    CHECK(rx.frames_received == 2 && rx.frames_decoded == 1);
    for (i = 0; i < 5; i++)
        CHECK(m17_stream_rx_lost(&rx) == M17_OK);
    CHECK(rx.active);
    fill_payload(payload, 12);
    CHECK(m17_stream_frame_encode(raw, 1, 0x0011u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && !ev.gap_detected && ev.seq == 0x0011u);

    /* Wrong-sync frames do not reset the missed-period counter. */
    CHECK(m17_stream_rx_lost(&rx) == M17_OK);
    CHECK(rx.missed_periods == 1);
    CHECK(hex_to_bytes(HEX_LSF_FRAME, frame2, 48) == 48);
    CHECK(m17_stream_rx_frame(&rx, frame2, &ev) == M17_ERR_SYNC);
    CHECK(!ev.sync_seen);
    CHECK(rx.missed_periods == 1);
}

static void test_late_entry_session(void)
{
    uint8_t raw[30], frame[48], payload[16];
    m17_lsf_t lsf;
    m17_stream_rx_t rx;
    m17_stream_event_t ev;
    static const uint8_t order[6] = {2, 0, 1, 3, 4, 5};
    uint8_t expect_mask = 0;
    unsigned k, i;
    int st;

    CHECK(hex_to_bytes(HEX_LSF_RAW, raw, sizeof(raw)) == 30);
    CHECK(m17_lsf_parse(raw, &lsf) == M17_OK);

    m17_stream_rx_init(&rx);
    for (k = 0; k < 6; k++) {
        expect_mask |= (uint8_t)(1u << order[k]);
        fill_payload(payload, 300u + k);
        CHECK(m17_stream_frame_encode(raw, order[k], (uint16_t)k, payload,
                                      frame) == M17_OK);
        st = m17_stream_rx_frame(&rx, frame, &ev);
        CHECK(ev.sync_seen && ev.frame_decoded);
        CHECK(ev.gap_detected == false); /* sequence is contiguous */
        if (k < 5) {
            CHECK(st == M17_ERR_LATE_ENTRY);
            CHECK(!ev.payload_valid && !ev.lsf_known && !ev.lsf_supported);
            CHECK(bytes_all_zero(ev.payload, 16));
            CHECK(!rx.active && !rx.have_lsf);
            CHECK(!rx.late.ready);
            CHECK(rx.late.have_mask == expect_mask);
        } else {
            CHECK(st == M17_OK);
            CHECK(ev.payload_valid && ev.lsf_known && ev.lsf_supported);
            CHECK(ev.lsf_from_late_entry);
            CHECK(memcmp(ev.payload, payload, 16) == 0);
            CHECK(rx.active && rx.have_lsf && rx.lsf_from_late_entry);
            CHECK(lsf_equal(&rx.lsf, &lsf));
            CHECK(rx.late.ready && rx.late.have_all && rx.late.crc_ok);
        }
    }

    /* After completion the next frame is delivered normally using the
     * rebuilt LSF. */
    fill_payload(payload, 400);
    CHECK(m17_stream_frame_encode(raw, 0, 6u, payload, frame) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && ev.lsf_from_late_entry && ev.seq == 6);
    CHECK(!ev.gap_detected);
    CHECK(memcmp(ev.payload, payload, 16) == 0);

    /* Late-entry collection also times out after six missed periods. */
    m17_stream_rx_init(&rx);
    for (k = 0; k < 3; k++) {
        fill_payload(payload, 500u + k);
        CHECK(m17_stream_frame_encode(raw, (uint8_t)k, (uint16_t)k, payload,
                                      frame) == M17_OK);
        CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_ERR_LATE_ENTRY);
    }
    for (i = 0; i < 5; i++)
        CHECK(m17_stream_rx_lost(&rx) == M17_OK);
    CHECK(m17_stream_rx_lost(&rx) == M17_ERR_TIMEOUT);
    CHECK(rx.late.have_mask == 0);

    /* Late-entry rebuilt LSF that is encrypted is rejected too. */
    {
        m17_lsf_t enc_lsf;
        uint8_t enc_raw[30];
        uint16_t enc_type = 0x000Du; /* Stream, Voice, Scrambler */
        make_lsf(enc_type, &enc_lsf, enc_raw);
        m17_stream_rx_init(&rx);
        for (k = 0; k < 6; k++) {
            fill_payload(payload, 600u + k);
            CHECK(m17_stream_frame_encode(enc_raw, (uint8_t)k, (uint16_t)k,
                                          payload, frame) == M17_OK);
            st = m17_stream_rx_frame(&rx, frame, &ev);
            if (k < 5) {
                CHECK(st == M17_ERR_LATE_ENTRY);
                CHECK(!ev.payload_valid);
            } else {
                CHECK(st == M17_ERR_ENCRYPTED);
                CHECK(ev.frame_decoded && !ev.payload_valid);
                CHECK(ev.lsf_known && !ev.lsf_supported);
                CHECK(bytes_all_zero(ev.payload, 16));
                CHECK(!rx.active && rx.lsf_status == M17_ERR_ENCRYPTED);
                CHECK(rx.frames_delivered == 0);
            }
        }
    }
}

static int tx_decode_lsf_at(const int8_t *sym, size_t offset,
                            const m17_lsf_t *expect, m17_type_t *type_out)
{
    uint8_t frame[M17_FRAME_BYTES];
    m17_lsf_t dec;
    int st;

    if (m17_frame_from_symbols(sym + offset, frame) != M17_OK)
        return M17_ERR_ARG;
    st = m17_lsf_frame_decode_stream(frame, &dec, type_out);
    if (st != M17_OK)
        return st;
    return lsf_equal(&dec, expect) ? M17_OK : M17_ERR_CRC;
}

static void test_tx_builder(void)
{
    uint8_t raw[30], frame[M17_FRAME_BYTES], frame2[M17_FRAME_BYTES];
    uint8_t payloads[7 * M17_STREAM_PAYLOAD_BYTES];
    uint8_t payload[16];
    int8_t sym[2400];
    uint8_t bytes[600];
    m17_lsf_t lsf, dec, bad_lsf;
    m17_type_t ti;
    m17_stream_frame_t sf;
    m17_stream_rx_t rx;
    m17_stream_event_t ev;
    m17_tx_config_t cfg;
    uint8_t bad_raw[30];
    size_t sym_len, byte_len, need;
    size_t i, b;
    int st;

    memset(&lsf, 0, sizeof(lsf));
    make_lsf(0x0005u, &lsf, raw);
    for (i = 0; i < 14; i++)
        lsf.meta[i] = (uint8_t)(0xA0u + i);
    CHECK(m17_lsf_encode(&lsf, raw) == M17_OK);
    CHECK(m17_lsf_parse(raw, &lsf) == M17_OK);
    fill_payload(payload, 11);

    /* Size helpers, including default preamble (0 => 192). */
    cfg.lsf = &lsf;
    cfg.payloads = payload;
    cfg.frame_count = 1;
    cfg.start_seq = 0;
    cfg.end_of_stream = true;
    cfg.preamble_symbols = 0;
    CHECK(m17_tx_symbol_count(&cfg, &need) == M17_OK && need == 768);
    CHECK(m17_tx_byte_count(&cfg, &need) == M17_OK && need == 192);
    cfg.frame_count = 7;
    CHECK(m17_tx_symbol_count(&cfg, &need) == M17_OK && need == 1920);
    CHECK(m17_tx_byte_count(&cfg, &need) == M17_OK && need == 480);

    /* Single-frame transmission: preamble + LSF + Stream + EoT as symbols. */
    cfg.frame_count = 1;
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) == M17_OK);
    CHECK(sym_len == 768);
    CHECK(m17_preamble_validate(sym, M17_TX_DEFAULT_PREAMBLE_SYMBOLS,
                                M17_FRAME_LSF) == M17_OK);
    CHECK(tx_decode_lsf_at(sym, 192, &lsf, &ti) == M17_OK);
    CHECK(ti.stream_mode && ti.data_type == M17_DATA_VOICE &&
          ti.enc_type == M17_ENC_NONE && ti.can == 0);
    CHECK(m17_frame_from_symbols(sym + 192, frame) == M17_OK);
    CHECK(m17_lsf_frame_decode_stream(frame, &dec, &ti) == M17_OK);
    CHECK(lsf_equal(&dec, &lsf));
    CHECK(memcmp(dec.meta, lsf.meta, 14) == 0);
    CHECK(m17_frame_from_symbols(sym + 384, frame) == M17_OK);
    CHECK(m17_stream_frame_decode(frame, &sf) == M17_OK);
    CHECK(sf.fn == 0x8000u && sf.seq == 0 && sf.end_of_stream);
    CHECK(sf.lich_cnt == 0);
    CHECK(memcmp(sf.lich_chunk, raw, 5) == 0);
    CHECK(memcmp(sf.payload, payload, 16) == 0);
    CHECK(m17_eot_validate(sym + 576));

    /* Existing session receive engine consumes the parsed LSF and frame. */
    m17_stream_rx_init(&rx);
    CHECK(m17_stream_rx_set_lsf(&rx, &dec) == M17_OK);
    CHECK(m17_stream_rx_frame(&rx, frame, &ev) == M17_OK);
    CHECK(ev.payload_valid && ev.lsf_known && ev.lsf_supported);
    CHECK(ev.fn == 0x8000u && ev.seq == 0 && ev.end_of_stream);
    CHECK(memcmp(ev.payload, payload, 16) == 0);
    CHECK(!rx.active);

    /* Packed-byte transmission matches symbol output and raw frame layout. */
    CHECK(m17_tx_build_bytes(&cfg, bytes, sizeof(bytes), &byte_len) ==
          M17_OK);
    CHECK(byte_len == 192);
    for (i = 0; i < 48; i++)
        CHECK(bytes[i] == 0x77u);
    CHECK(m17_frame_from_symbols(sym, frame2) == M17_OK);
    CHECK(memcmp(frame2, bytes, 48) == 0);
    CHECK(m17_frame_from_symbols(sym + 192, frame2) == M17_OK);
    CHECK(memcmp(frame2, bytes + 48, 48) == 0);
    CHECK(m17_frame_from_symbols(sym + 384, frame2) == M17_OK);
    CHECK(memcmp(frame2, bytes + 96, 48) == 0);
    CHECK(m17_frame_from_symbols(sym + 576, frame2) == M17_OK);
    CHECK(memcmp(frame2, bytes + 144, 48) == 0);
    for (b = 0; b < 24; b++) {
        CHECK(bytes[144 + b * 2] == 0x55u);
        CHECK(bytes[144 + b * 2 + 1] == 0x5Du);
    }
    CHECK(m17_lsf_frame_decode_stream(bytes + 48, &dec, &ti) == M17_OK);
    CHECK(lsf_equal(&dec, &lsf));
    CHECK(m17_stream_frame_decode(bytes + 96, &sf) == M17_OK);
    CHECK(sf.fn == 0x8000u && memcmp(sf.payload, payload, 16) == 0);

    /* Multiple frames: LICH_CNT cycling, FN wrap and final end flag. */
    for (i = 0; i < 7; i++)
        fill_payload(payloads + i * 16, 20u + (unsigned)i);
    cfg.payloads = payloads;
    cfg.frame_count = 7;
    cfg.start_seq = 0x7FFDu;
    cfg.end_of_stream = true;
    cfg.preamble_symbols = 0;
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) == M17_OK);
    CHECK(sym_len == 1920);
    CHECK(m17_preamble_validate(sym, 192, M17_FRAME_LSF) == M17_OK);
    CHECK(tx_decode_lsf_at(sym, 192, &lsf, &ti) == M17_OK);
    CHECK(m17_eot_validate(sym + 1920 - M17_EOT_SYMBOLS));

    m17_stream_rx_init(&rx);
    CHECK(m17_stream_rx_set_lsf(&rx, &lsf) == M17_OK);
    {
        uint8_t frames[7][M17_FRAME_BYTES];

        for (i = 0; i < 7; i++) {
            uint16_t seq = (uint16_t)((0x7FFDu + i) & 0x7FFFu);
            uint16_t fn = (uint16_t)(seq | ((i == 6) ? 0x8000u : 0u));

            CHECK(m17_frame_from_symbols(sym + 384 + i * 192, frames[i]) ==
                  M17_OK);
            CHECK(m17_stream_frame_decode(frames[i], &sf) == M17_OK);
            CHECK(sf.fn == fn && sf.seq == seq);
            CHECK(sf.end_of_stream == (i == 6));
            CHECK(sf.lich_cnt == (uint8_t)(i % 6u));
            CHECK(memcmp(sf.lich_chunk, raw + (i % 6u) * 5u, 5) == 0);
            CHECK(memcmp(sf.payload, payloads + i * 16, 16) == 0);

            CHECK(m17_stream_rx_frame(&rx, frames[i], &ev) == M17_OK);
            CHECK(ev.payload_valid && !ev.gap_detected);
            CHECK(ev.seq == seq && ev.fn == fn);
            CHECK(ev.end_of_stream == (i == 6));
            CHECK(memcmp(ev.payload, payloads + i * 16, 16) == 0);
            if (i == 6)
                CHECK(!rx.active);
        }

        /* Late entry rebuilds the same LSF from the six LICH chunks. */
        m17_stream_rx_init(&rx);
        for (i = 0; i < 6; i++) {
            st = m17_stream_rx_frame(&rx, frames[i], &ev);
            if (i < 5) {
                CHECK(st == M17_ERR_LATE_ENTRY);
                CHECK(!ev.payload_valid && !rx.late.ready);
            } else {
                CHECK(st == M17_OK);
                CHECK(ev.payload_valid && ev.lsf_from_late_entry);
                CHECK(lsf_equal(&rx.lsf, &lsf));
                CHECK(memcmp(ev.payload, payloads + i * 16, 16) == 0);
            }
        }
    }

    /* Byte output for multiple frames matches symbol-derived frames. */
    CHECK(m17_tx_build_bytes(&cfg, bytes, sizeof(bytes), &byte_len) ==
          M17_OK);
    CHECK(byte_len == 480);
    CHECK(m17_lsf_frame_decode_stream(bytes + 48, &dec, &ti) == M17_OK);
    CHECK(lsf_equal(&dec, &lsf));
    for (i = 0; i < 7; i++) {
        size_t off = 96 + i * 48;
        uint16_t seq = (uint16_t)((0x7FFDu + i) & 0x7FFFu);
        uint16_t fn = (uint16_t)(seq | ((i == 6) ? 0x8000u : 0u));

        CHECK(m17_stream_frame_decode(bytes + off, &sf) == M17_OK);
        CHECK(sf.fn == fn && sf.lich_cnt == (uint8_t)(i % 6u));
        CHECK(memcmp(sf.payload, payloads + i * 16, 16) == 0);
    }
    CHECK(bytes[432] == 0x55u && bytes[433] == 0x5Du);

    /* Longer preamble and optional end flag suppression. */
    cfg.frame_count = 1;
    cfg.payloads = payload;
    cfg.start_seq = 1;
    cfg.end_of_stream = false;
    cfg.preamble_symbols = 256;
    CHECK(m17_tx_symbol_count(&cfg, &need) == M17_OK && need == 832);
    CHECK(m17_tx_byte_count(&cfg, &need) == M17_OK && need == 208);
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) == M17_OK);
    CHECK(sym_len == 832);
    CHECK(m17_preamble_validate(sym, 256, M17_FRAME_LSF) == M17_OK);
    CHECK(tx_decode_lsf_at(sym, 256, &lsf, &ti) == M17_OK);
    CHECK(m17_frame_from_symbols(sym + 256 + 192, frame) == M17_OK);
    CHECK(m17_stream_frame_decode(frame, &sf) == M17_OK);
    CHECK(sf.fn == 1u && sf.seq == 1 && !sf.end_of_stream);
    CHECK(m17_eot_validate(sym + 832 - 192));
    CHECK(m17_tx_build_bytes(&cfg, bytes, sizeof(bytes), &byte_len) ==
          M17_OK);
    CHECK(byte_len == 208);
    for (i = 0; i < 64; i++)
        CHECK(bytes[i] == 0x77u);
    CHECK(m17_lsf_frame_decode_stream(bytes + 64, &dec, &ti) == M17_OK);
    CHECK(lsf_equal(&dec, &lsf));
    CHECK(m17_stream_frame_decode(bytes + 112, &sf) == M17_OK);
    CHECK(sf.fn == 1u && !sf.end_of_stream);

    /* 194-symbol preamble is valid for symbols but not byte-aligned. */
    cfg.end_of_stream = true;
    cfg.preamble_symbols = 194;
    CHECK(m17_tx_symbol_count(&cfg, &need) == M17_OK && need == 770);
    CHECK(m17_tx_byte_count(&cfg, &need) == M17_ERR_ARG);
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) == M17_OK);
    CHECK(sym_len == 770 && sym[0] == 3 && sym[193] == -3);
    CHECK(m17_tx_build_bytes(&cfg, bytes, sizeof(bytes), &byte_len) ==
          M17_ERR_ARG);

    /* Argument, cap and policy checks. */
    cfg.payloads = payload;
    cfg.frame_count = 1;
    cfg.start_seq = 0;
    cfg.end_of_stream = true;
    cfg.preamble_symbols = 0;
    CHECK(m17_tx_build_symbols(NULL, sym, sizeof(sym), &sym_len) ==
          M17_ERR_ARG);
    CHECK(m17_tx_build_symbols(&cfg, NULL, sizeof(sym), &sym_len) ==
          M17_ERR_ARG);
    CHECK(m17_tx_build_bytes(NULL, bytes, sizeof(bytes), &byte_len) ==
          M17_ERR_ARG);
    CHECK(m17_tx_build_bytes(&cfg, NULL, sizeof(bytes), &byte_len) ==
          M17_ERR_ARG);
    CHECK(m17_tx_symbol_count(NULL, &need) == M17_ERR_ARG);
    CHECK(m17_tx_symbol_count(&cfg, NULL) == M17_ERR_ARG);
    CHECK(m17_tx_byte_count(NULL, &need) == M17_ERR_ARG);
    CHECK(m17_tx_byte_count(&cfg, NULL) == M17_ERR_ARG);

    cfg.lsf = NULL;
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) ==
          M17_ERR_ARG);
    cfg.lsf = &lsf;
    cfg.payloads = NULL;
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) ==
          M17_ERR_ARG);
    cfg.payloads = payload;
    cfg.frame_count = 0;
    CHECK(m17_tx_symbol_count(&cfg, &need) == M17_ERR_ARG);
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) ==
          M17_ERR_ARG);
    cfg.frame_count = 1;
    cfg.start_seq = 0x8000u;
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) ==
          M17_ERR_ARG);
    CHECK(m17_tx_build_bytes(&cfg, bytes, sizeof(bytes), &byte_len) ==
          M17_ERR_ARG);
    cfg.start_seq = 0;

    cfg.preamble_symbols = 190;
    CHECK(m17_tx_symbol_count(&cfg, &need) == M17_ERR_ARG);
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) ==
          M17_ERR_ARG);
    cfg.preamble_symbols = 193;
    CHECK(m17_tx_symbol_count(&cfg, &need) == M17_ERR_ARG);
    CHECK(m17_tx_build_bytes(&cfg, bytes, sizeof(bytes), &byte_len) ==
          M17_ERR_ARG);
    cfg.preamble_symbols = 0;

    CHECK(m17_tx_build_symbols(&cfg, sym, 767, &sym_len) == M17_ERR_RANGE);
    CHECK(m17_tx_build_bytes(&cfg, bytes, 191, &byte_len) == M17_ERR_RANGE);
    CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), NULL) == M17_OK);
    CHECK(m17_tx_build_bytes(&cfg, bytes, sizeof(bytes), NULL) == M17_OK);

    cfg.frame_count = (size_t)-1;
    CHECK(m17_tx_symbol_count(&cfg, &need) == M17_ERR_RANGE);
    CHECK(m17_tx_byte_count(&cfg, &need) == M17_ERR_RANGE);
    cfg.frame_count = 1;

    /* Unsupported LSFs are rejected with their policy status. */
    {
        static const struct {
            uint16_t type;
            int expect;
        } bad_cases[] = {
            {0x0004u, M17_ERR_PACKET_MODE},
            {0x000Du, M17_ERR_ENCRYPTED},
            {0x0001u, M17_ERR_RESERVED_TYPE},
            {0x0805u, M17_ERR_SIGNED_STREAM},
        };

        for (i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
            make_lsf(bad_cases[i].type, &bad_lsf, bad_raw);
            cfg.lsf = &bad_lsf;
            CHECK(m17_tx_build_symbols(&cfg, sym, sizeof(sym), &sym_len) ==
                  bad_cases[i].expect);
            CHECK(m17_tx_build_bytes(&cfg, bytes, sizeof(bytes), &byte_len) ==
                  bad_cases[i].expect);
        }
    }
}

int main(void)
{
    clock_t t0 = clock();
    double elapsed;

    test_crc();
    test_golay();
    test_conv_viterbi();
    test_fec_primitives();
    test_address();
    test_lsf();
    test_stream_frame();
    test_late_entry();
    test_preamble_sync();
    test_type_policy();
    test_stream_session();
    test_late_entry_session();
    test_tx_builder();

    elapsed = (double)(clock() - t0) / (double)CLOCKS_PER_SEC;
    printf("m17 tests: %d checks, %d failures (%.3f s)\n", g_checks,
           g_failures, elapsed);
    if (g_failures != 0)
        return 1;
    if (elapsed >= 2.0) {
        printf("FAIL: test runtime %.3f s exceeds 2 s budget\n", elapsed);
        return 1;
    }
    return 0;
}

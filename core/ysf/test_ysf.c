/* SPDX-License-Identifier: MIT */
/*
 * test_ysf.c - Host tests for the clean-room YSF/C4FM protocol engine.
 *
 * Builds synthetic 960-bit frames from the spec-derived encoders and checks
 * the parser, FEC chains, field decoding, callsign extraction, voice payload
 * extraction, and rejection paths.
 */
#include "ysf.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_failures++;                                                    \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

#define PAYLOAD_OFF (YSF_FS_BITS + YSF_FICH_BITS) /* 240 */

/* ------------------------------------------------------------------------- */
/* Test helpers                                                               */
/* ------------------------------------------------------------------------- */

static int bits_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if ((a[i] & 1u) != (b[i] & 1u)) {
            return 0;
        }
    }
    return 1;
}

static void put_bits(uint8_t *dst, const uint8_t *src, size_t n)
{
    memcpy(dst, src, n);
}

static void fill_bits_lcg(uint8_t *bits, size_t n, unsigned seed)
{
    uint32_t s = (uint32_t)seed * 2654435761u + 0x9E3779B9u;
    size_t i;
    for (i = 0; i < n; i++) {
        s = s * 1664525u + 1013904223u;
        bits[i] = (uint8_t)((s >> 24) & 1u);
    }
}

static int fields_equal(const ysf_fich_fields_t *a, const ysf_fich_fields_t *b)
{
    return a->fi == b->fi && a->cs == b->cs && a->cm == b->cm &&
           a->bn == b->bn && a->bt == b->bt && a->fn == b->fn &&
           a->ft == b->ft && a->rsv == b->rsv && a->dev == b->dev &&
           a->mr == b->mr && a->voip == b->voip && a->dt == b->dt &&
           a->sql == b->sql && a->sc == b->sc;
}

static void ascii_field(const char *s, uint8_t *out, size_t len)
{
    size_t n = strlen(s);
    memset(out, ' ', len);
    if (n > len) {
        n = len;
    }
    memcpy(out, s, n);
}

static void put_u16_bits(uint8_t *dst, uint16_t v)
{
    unsigned i;
    for (i = 0; i < 16u; i++) {
        dst[i] = (uint8_t)((v >> (15u - i)) & 1u);
    }
}

/* ------------------------------------------------------------------------- */
/* Synthetic frame builders (test side, using the public unit encoders)       */
/* ------------------------------------------------------------------------- */

static void frame_base(uint8_t frame[YSF_FRAME_BITS], const ysf_fich_fields_t *f)
{
    uint8_t info[YSF_FICH_INFO_BITS];
    uint8_t fich[YSF_FICH_BITS];
    memset(frame, 0, YSF_FRAME_BITS);
    ysf_fs_to_bits(frame);
    ysf_fich_fields_pack(f, info);
    ysf_fich_encode(info, fich);
    put_bits(frame + YSF_FS_BITS, fich, YSF_FICH_BITS);
}

/* HC, TC and Data FR: five pairs of DCH-1(72) + DCH-2(72). */
static void build_dual_frame(uint8_t frame[YSF_FRAME_BITS],
                             const ysf_fich_fields_t *f,
                             const uint8_t d1[160], const uint8_t d2[160])
{
    uint8_t c1[YSF_DCH360_CODED_BITS], c2[YSF_DCH360_CODED_BITS];
    size_t i;
    frame_base(frame, f);
    ysf_dch360_encode(d1, c1);
    ysf_dch360_encode(d2, c2);
    for (i = 0; i < 5u; i++) {
        put_bits(frame + PAYLOAD_OFF + i * 144u, c1 + i * 72u, 72u);
        put_bits(frame + PAYLOAD_OFF + i * 144u + 72u, c2 + i * 72u, 72u);
    }
}

/* V/D type 1 CC: five pairs of DCH(72) + VCH(72). */
static void build_type1_frame(uint8_t frame[YSF_FRAME_BITS],
                              const ysf_fich_fields_t *f,
                              const uint8_t dch[160],
                              const uint8_t vch[5][72])
{
    uint8_t coded[YSF_DCH360_CODED_BITS];
    size_t i;
    frame_base(frame, f);
    ysf_dch360_encode(dch, coded);
    for (i = 0; i < 5u; i++) {
        put_bits(frame + PAYLOAD_OFF + i * 144u, coded + i * 72u, 72u);
        put_bits(frame + PAYLOAD_OFF + i * 144u + 72u, vch[i], 72u);
    }
}

static void put_type1_dch_chunks(uint8_t frame[YSF_FRAME_BITS],
                                 const uint8_t coded[YSF_DCH360_CODED_BITS])
{
    size_t i;
    for (i = 0; i < 5u; i++) {
        put_bits(frame + PAYLOAD_OFF + i * 144u, coded + i * 72u, 72u);
    }
}

/* V/D type 2 CC: five blocks of DCH(40) + VCH(72) + VeCH(32). */
static void build_type2_frame(uint8_t frame[YSF_FRAME_BITS],
                              const ysf_fich_fields_t *f,
                              const uint8_t dch[80],
                              const uint8_t voice[5][49])
{
    uint8_t coded[YSF_DCH200_CODED_BITS];
    uint8_t vch[72], vech[32];
    size_t i;
    frame_base(frame, f);
    ysf_dch200_encode(dch, coded);
    for (i = 0; i < 5u; i++) {
        put_bits(frame + PAYLOAD_OFF + i * 144u, coded + i * 40u, 40u);
        ysf_voice_type2_encode(voice[i], vch, vech);
        put_bits(frame + PAYLOAD_OFF + i * 144u + 40u, vch, 72u);
        put_bits(frame + PAYLOAD_OFF + i * 144u + 112u, vech, 32u);
    }
}

static void fill_vch_fec_bits(uint8_t *fec, size_t n, unsigned seed)
{
    fill_bits_lcg(fec, n, seed);
}

/* Voice FR CC: five VCH(144) = 88 voice + 56 FEC. */
static void build_voice_fr_frame(uint8_t frame[YSF_FRAME_BITS],
                                 const ysf_fich_fields_t *f,
                                 const uint8_t voice[5][88])
{
    size_t i;
    frame_base(frame, f);
    for (i = 0; i < 5u; i++) {
        uint8_t *vch = frame + PAYLOAD_OFF + i * 144u;
        put_bits(vch, voice[i], 88u);
        fill_vch_fec_bits(vch + 88u, 56u, (unsigned)(900u + i));
    }
}

/* Voice FR CC0 sub-header: DCH(0..4) 360, Reserved 72, VCH(3) 144, VCH(4) 144. */
static void build_voice_fr_subhdr_frame(uint8_t frame[YSF_FRAME_BITS],
                                        const ysf_fich_fields_t *f,
                                        const uint8_t csd3[160],
                                        const uint8_t voice[2][88])
{
    uint8_t coded[YSF_DCH360_CODED_BITS];
    uint8_t reserved[72];
    size_t i;
    frame_base(frame, f);
    ysf_dch360_encode(csd3, coded);
    put_bits(frame + PAYLOAD_OFF, coded, 360u);
    fill_bits_lcg(reserved, 72u, 777u);
    put_bits(frame + PAYLOAD_OFF + 360u, reserved, 72u);
    for (i = 0; i < 2u; i++) {
        uint8_t *vch = frame + PAYLOAD_OFF + 432u + i * 144u;
        put_bits(vch, voice[i], 88u);
        fill_vch_fec_bits(vch + 88u, 56u, (unsigned)(950u + i));
    }
}

/* FICH builders for negative tests. */
static void fich_wrap_golay96(const uint8_t golay96[96], uint8_t out[200])
{
    uint8_t conv_in[YSF_FICH_CONV_INPUT_BITS];
    uint8_t coded[YSF_FICH_BITS];
    uint8_t din[YSF_FICH_DIBITS], dout[YSF_FICH_DIBITS];
    put_bits(conv_in, golay96, 96u);
    conv_in[96] = 0;
    conv_in[97] = 0;
    conv_in[98] = 0;
    conv_in[99] = 0;
    ysf_conv_encode(conv_in, YSF_FICH_CONV_INPUT_BITS, coded);
    ysf_bits_to_dibits(coded, YSF_FICH_DIBITS, din);
    ysf_interleave(din, dout, 20u, 5u);
    ysf_dibits_to_bits(dout, YSF_FICH_DIBITS, out);
}

static void fich_encode_custom_crc(const uint8_t info[32], uint16_t crc,
                                   uint8_t out[200])
{
    uint8_t raw[48], golay[96];
    size_t g;
    put_bits(raw, info, 32u);
    put_u16_bits(raw + 32u, crc);
    for (g = 0; g < 4u; g++) {
        ysf_golay24_encode(raw + 12u * g, golay + 24u * g);
    }
    fich_wrap_golay96(golay, out);
}

static void fich_encode_bad_golay(const uint8_t info[32], uint8_t out[200])
{
    uint8_t raw[48], golay[96];
    size_t g;
    put_bits(raw, info, 32u);
    put_u16_bits(raw + 32u, ysf_crc16_bits(info, 32u));
    for (g = 0; g < 4u; g++) {
        ysf_golay24_encode(raw + 12u * g, golay + 24u * g);
    }
    /* Four bit errors in the first 24-bit Golay word -> uncorrectable. */
    golay[0] ^= 1u;
    golay[3] ^= 1u;
    golay[7] ^= 1u;
    golay[12] ^= 1u;
    fich_wrap_golay96(golay, out);
}

/* DCH units with a deliberately wrong CRC, built from public primitives. */
static void dch360_encode_bad_crc(const uint8_t data[160], uint8_t out[360])
{
    uint8_t conv_in[180];
    uint8_t coded[YSF_DCH360_CODED_BITS];
    uint8_t din[YSF_DCH360_DIBITS], dout[YSF_DCH360_DIBITS];
    uint16_t crc;
    put_bits(conv_in, data, 160u);
    ysf_whiten_bits(conv_in, 160u);
    crc = (uint16_t)(ysf_crc16_bits(conv_in, 160u) ^ 0x0001u);
    put_u16_bits(conv_in + 160u, crc);
    conv_in[176] = conv_in[177] = conv_in[178] = conv_in[179] = 0;
    ysf_conv_encode(conv_in, 180u, coded);
    ysf_bits_to_dibits(coded, YSF_DCH360_DIBITS, din);
    ysf_interleave(din, dout, 20u, 9u);
    ysf_dibits_to_bits(dout, YSF_DCH360_DIBITS, out);
}

static void dch200_encode_bad_crc(const uint8_t data[80], uint8_t out[200])
{
    uint8_t conv_in[100];
    uint8_t coded[YSF_DCH200_CODED_BITS];
    uint8_t din[YSF_DCH200_DIBITS], dout[YSF_DCH200_DIBITS];
    uint16_t crc;
    put_bits(conv_in, data, 80u);
    ysf_whiten_bits(conv_in, 80u);
    crc = (uint16_t)(ysf_crc16_bits(conv_in, 80u) ^ 0x0001u);
    put_u16_bits(conv_in + 80u, crc);
    conv_in[96] = conv_in[97] = conv_in[98] = conv_in[99] = 0;
    ysf_conv_encode(conv_in, 100u, coded);
    ysf_bits_to_dibits(coded, YSF_DCH200_DIBITS, din);
    ysf_interleave(din, dout, 20u, 5u);
    ysf_dibits_to_bits(dout, YSF_DCH200_DIBITS, out);
}

/* ------------------------------------------------------------------------- */
/* 1. Constants, FS, bit/dibit packing                                        */
/* ------------------------------------------------------------------------- */

static void test_constants_and_packing(void)
{
    uint8_t fs[YSF_FS_BITS];
    uint8_t fs_dibits[20];
    uint8_t packed[8];
    static const uint8_t fs_bytes_expect[5] = {0xD4u, 0x71u, 0xC9u, 0x63u, 0x4Du};
    static const uint8_t fs_dibits_expect[20] = {
        3u, 1u, 1u, 0u, 1u, 3u, 0u, 1u, 3u, 0u,
        2u, 1u, 1u, 2u, 0u, 3u, 1u, 0u, 3u, 1u
    };
    uint8_t b13[13] = {1, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0};
    uint8_t b13_rt[13];
    uint8_t bits8[8] = {1, 1, 0, 1, 0, 1, 1, 0};
    uint8_t dib4[4], bits8_rt[8];
    uint8_t dib8[8] = {0, 1, 2, 3, 3, 2, 1, 0};
    uint8_t dib8_packed[2], dib8_rt[8];
    uint8_t bytes2[2] = {0x57u, 0x31u}; /* "W1" */
    uint8_t bits16[16], bytes2_rt[2];
    uint8_t raw[10];
    char str[11];

    CHECK(YSF_FRAME_BITS == 960u);
    CHECK(YSF_FRAME_SYMBOLS == 480u);
    CHECK(YSF_FS_BITS + YSF_FICH_BITS + YSF_PAYLOAD_BITS == YSF_FRAME_BITS);
    CHECK(YSF_FRAME_MS == 100u);
    CHECK(YSF_SYMBOL_RATE_HZ == 4800u);
    CHECK(YSF_BIT_RATE_BPS == 9600u);
    CHECK(YSF_FRAME_SYMBOLS * 2u == YSF_FRAME_BITS);
    CHECK(YSF_FS_VALUE == 0xD471C9634DULL);
    /* Caller-owned result struct stays small enough for the RT-4D target. */
    CHECK(sizeof(ysf_frame_t) < 4096u);

    /* FS bit order and dibit sequence from the clean-room spec. */
    ysf_fs_to_bits(fs);
    ysf_bits_pack(fs, YSF_FS_BITS, packed);
    CHECK(memcmp(packed, fs_bytes_expect, 5) == 0);
    ysf_bits_to_dibits(fs, 20u, fs_dibits);
    CHECK(memcmp(fs_dibits, fs_dibits_expect, 20) == 0);
    ysf_dibits_pack(fs_dibits, 20u, packed);
    CHECK(memcmp(packed, fs_bytes_expect, 5) == 0);
    CHECK(ysf_fs_bit_errors(fs) == 0u);
    fs[39] ^= 1u;
    CHECK(ysf_fs_bit_errors(fs) == 1u);
    fs[0] ^= 1u;
    fs[17] ^= 1u;
    fs[25] ^= 1u;
    CHECK(ysf_fs_bit_errors(fs) == 4u);

    /* Packed bit order: MSB-first, trailing padding zero. */
    ysf_bits_pack(b13, 13u, packed);
    CHECK(packed[0] == 0xB2u); /* 10110010 */
    CHECK(packed[1] == 0xD0u); /* 11010_000 */
    ysf_bits_unpack(packed, 13u, b13_rt);
    CHECK(bits_equal(b13, b13_rt, 13u));

    /* Bits <-> dibits. */
    ysf_bits_to_dibits(bits8, 4u, dib4);
    CHECK(dib4[0] == 3u && dib4[1] == 1u && dib4[2] == 1u && dib4[3] == 2u);
    ysf_dibits_to_bits(dib4, 4u, bits8_rt);
    CHECK(bits_equal(bits8, bits8_rt, 8u));

    /* Dibit packing: four per byte, first dibit in bits 7:6. */
    ysf_dibits_pack(dib8, 8u, dib8_packed);
    CHECK(dib8_packed[0] == 0x1Bu); /* 00 01 10 11 */
    CHECK(dib8_packed[1] == 0xE4u); /* 11 10 01 00 */
    ysf_dibits_unpack(dib8_packed, 8u, dib8_rt);
    CHECK(memcmp(dib8, dib8_rt, 8) == 0);

    /* Bytes <-> bits. */
    ysf_bytes_to_bits(bytes2, 2u, bits16);
    CHECK(bits16[0] == 0u && bits16[1] == 1u && bits16[2] == 0u && bits16[3] == 1u &&
          bits16[7] == 1u && bits16[8] == 0u && bits16[15] == 1u);
    ysf_bits_to_bytes(bits16, 2u, bytes2_rt);
    CHECK(memcmp(bytes2, bytes2_rt, 2) == 0);

    /* Callsign field to string. */
    ascii_field("W1AW", raw, 10u);
    ysf_field_to_cstr(raw, 10u, str);
    CHECK(strcmp(str, "W1AW") == 0);
    ascii_field("", raw, 10u);
    ysf_field_to_cstr(raw, 10u, str);
    CHECK(strcmp(str, "") == 0);
    raw[0] = 'A';
    raw[1] = 0x01u;
    raw[2] = 'B';
    raw[3] = ' ';
    raw[4] = ' ';
    ysf_field_to_cstr(raw, 5u, str);
    CHECK(strcmp(str, "A?B") == 0);

    CHECK(strcmp(ysf_status_str(YSF_OK), "OK") == 0);
    CHECK(strcmp(ysf_frame_kind_str(YSF_FRAME_CC_TYPE2), "CC_V/D_TYPE2") == 0);
}

/* ------------------------------------------------------------------------- */
/* 2. CRC-16 and extended Golay                                               */
/* ------------------------------------------------------------------------- */

static void test_crc_and_golay(void)
{
    const char *digits = "123456789";
    uint8_t bits[72];
    uint8_t d[12], cw[24], out[12];
    uint8_t expect0[24] = {
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        1, 1, 0, 0, 0, 1, 1, 1, 0, 1, 0, 1
    };
    unsigned hist[25];
    unsigned x, t, ne;

    /* CRC-16 "123456789" anchor for poly 0x1021/init 0/xorout 0xFFFF. */
    ysf_bytes_to_bits((const uint8_t *)digits, 9u, bits);
    CHECK(ysf_crc16_bits(bits, 72u) == 0xCE3Cu);
    CHECK(ysf_crc16_bits(bits, 0u) == 0xFFFFu);

    /* Golay row 0 of the [YDS Appendix A] generator matrix. */
    memset(d, 0, sizeof(d));
    d[0] = 1;
    ysf_golay24_encode(d, cw);
    CHECK(bits_equal(cw, expect0, 24u));

    /* Weight enumerator of the extended Golay code: verifies the full
     * generator matrix (1 + 759 z^8 + 2576 z^12 + 759 z^16 + z^24). */
    memset(hist, 0, sizeof(hist));
    for (x = 0; x < 4096u; x++) {
        unsigned i, w = 0;
        for (i = 0; i < 12u; i++) {
            d[i] = (uint8_t)((x >> (11u - i)) & 1u);
        }
        ysf_golay24_encode(d, cw);
        for (i = 0; i < 24u; i++) {
            w += (unsigned)(cw[i] & 1u);
        }
        hist[w]++;
    }
    CHECK(hist[0] == 1u && hist[8] == 759u && hist[12] == 2576u &&
          hist[16] == 759u && hist[24] == 1u);

    /* Roundtrip and correction of 1, 2, 3 errors; 4 errors uncorrectable. */
    for (t = 0; t < 20u; t++) {
        uint8_t rx[24];
        uint8_t corr = 0xFFu;
        unsigned pos[4];
        unsigned i;
        fill_bits_lcg(d, 12u, 100u + t);
        ysf_golay24_encode(d, cw);
        pos[0] = t % 24u;
        pos[1] = (t + 5u) % 24u;
        pos[2] = (t + 11u) % 24u;
        pos[3] = (t + 17u) % 24u;

        CHECK(ysf_golay24_decode(cw, out, &corr) == YSF_OK);
        CHECK(bits_equal(out, d, 12u) && corr == 0u);

        for (ne = 1; ne <= 3u; ne++) {
            memcpy(rx, cw, 24u);
            for (i = 0; i < ne; i++) {
                rx[pos[i]] ^= 1u;
            }
            corr = 0u;
            CHECK(ysf_golay24_decode(rx, out, &corr) == YSF_OK);
            CHECK(bits_equal(out, d, 12u) && corr == ne);
        }

        memcpy(rx, cw, 24u);
        for (i = 0; i < 4u; i++) {
            rx[pos[i]] ^= 1u;
        }
        corr = 0xAAu;
        CHECK(ysf_golay24_decode(rx, out, &corr) == YSF_ERR_UNCORRECTABLE);
        CHECK(corr == 0u);
        /* Uncorrectable output returns received data bits unchanged. */
        CHECK(bits_equal(out, rx, 12u));
    }
}

/* ------------------------------------------------------------------------- */
/* 3. Convolutional encoder and Viterbi decoder                               */
/* ------------------------------------------------------------------------- */

static void test_conv_viterbi(void)
{
    uint8_t in[180], coded[360], dec[180];
    uint16_t metric = 0;
    unsigned t;

    /* Impulse response: 1 followed by zeros gives G1 taps at 0,3,4 and G2
     * taps at 0,1,2,4 (pairs 11 01 01 10 11, then zeros). */
    memset(in, 0, sizeof(in));
    in[0] = 1;
    ysf_conv_encode(in, 9u, coded);
    {
        static const uint8_t imp[10] = {1, 1, 0, 1, 0, 1, 1, 0, 1, 1};
        CHECK(bits_equal(coded, imp, 10u));
        for (t = 10; t < 18u; t++) {
            CHECK(coded[t] == 0u);
        }
    }

    /* Roundtrip with terminated data of several lengths. */
    for (t = 0; t < 10u; t++) {
        size_t payload = 20u + 7u * t;
        size_t total = payload + 4u;
        fill_bits_lcg(in, payload, 200u + t);
        in[payload] = 0;
        in[payload + 1u] = 0;
        in[payload + 2u] = 0;
        in[payload + 3u] = 0;
        ysf_conv_encode(in, total, coded);
        memset(dec, 0xAA, sizeof(dec));
        CHECK(ysf_viterbi_decode(coded, 2u * total, dec, &metric) == YSF_OK);
        CHECK(metric == 0u);
        CHECK(bits_equal(dec, in, total));
    }

    /* Exhaustive single-bit error correction at every position (n = 100). */
    fill_bits_lcg(in, 96u, 4242u);
    in[96] = in[97] = in[98] = in[99] = 0;
    ysf_conv_encode(in, 100u, coded);
    for (t = 0; t < 200u; t++) {
        uint8_t rx[200];
        memcpy(rx, coded, 200u);
        rx[t] ^= 1u;
        metric = 999u;
        CHECK(ysf_viterbi_decode(rx, 200u, dec, &metric) == YSF_OK);
        CHECK(metric == 1u);
        CHECK(bits_equal(dec, in, 100u));
    }

    /* Any three bit errors are correctable (free distance is 7). */
    for (t = 0; t < 10u; t++) {
        uint8_t rx[200];
        size_t p0 = (t * 37u + 13u) % 200u;
        size_t p1 = (t * 53u + 71u) % 200u;
        size_t p2 = (t * 29u + 131u) % 200u;
        memcpy(rx, coded, 200u);
        rx[p0] ^= 1u;
        rx[p1] ^= 1u;
        rx[p2] ^= 1u;
        metric = 999u;
        CHECK(ysf_viterbi_decode(rx, 200u, dec, &metric) == YSF_OK);
        CHECK(metric == 3u);
        CHECK(bits_equal(dec, in, 100u));
    }

    /* Argument validation. */
    CHECK(ysf_viterbi_decode(coded, 199u, dec, NULL) == YSF_ERR_ARG);
    CHECK(ysf_viterbi_decode(coded, 0u, dec, NULL) == YSF_ERR_ARG);
    CHECK(ysf_viterbi_decode(coded, 362u, dec, NULL) == YSF_ERR_ARG);
    CHECK(ysf_viterbi_decode(NULL, 200u, dec, NULL) == YSF_ERR_ARG);
    CHECK(ysf_viterbi_decode(coded, 200u, NULL, NULL) == YSF_ERR_ARG);
}

/* ------------------------------------------------------------------------- */
/* 4. Whitening and interleaver                                               */
/* ------------------------------------------------------------------------- */

static void test_whitening_and_interleave(void)
{
    static const uint8_t pn9_expect[32] = {
        1, 0, 0, 1, 0, 0, 1, 1, 1, 1, 0, 1, 0, 1, 1, 1,
        0, 1, 0, 1, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 1
    };
    uint8_t bits[32], bits2[32];
    uint8_t in[180], il[180], back[180];
    size_t i;

    /* PN(9,5) sequence from initial state S08..S00 = 111001001. */
    memset(bits, 0, sizeof(bits));
    ysf_whiten_bits(bits, 32u);
    CHECK(bits_equal(bits, pn9_expect, 32u));
    ysf_whiten_bits(bits, 32u);
    for (i = 0; i < 32u; i++) {
        CHECK(bits[i] == 0u);
    }

    /* Register is reloaded on each call. */
    fill_bits_lcg(bits, 16u, 55u);
    memcpy(bits2, bits, 16u);
    ysf_whiten_bits(bits, 16u);
    ysf_whiten_bits(bits, 16u);
    CHECK(bits_equal(bits, bits2, 16u));
    memset(bits2, 0, 32u);
    ysf_whiten_bits(bits2, 32u);
    CHECK(bits_equal(bits2, pn9_expect, 32u));

    /* FICH interleaver shape: 20 rows x 5 columns read column-major. */
    fill_bits_lcg(in, 100u, 77u);
    ysf_interleave(in, il, 20u, 5u);
    CHECK(il[0] == in[0] && il[1] == in[5] && il[2] == in[10] &&
          il[19] == in[95] && il[20] == in[1] && il[99] == in[99]);
    ysf_deinterleave(il, back, 20u, 5u);
    CHECK(bits_equal(in, back, 100u));

    /* DCH360 interleaver: 20 rows x 9 columns. */
    fill_bits_lcg(in, 180u, 88u);
    ysf_interleave(in, il, 20u, 9u);
    CHECK(il[0] == in[0] && il[1] == in[9] && il[19] == in[171] &&
          il[20] == in[1] && il[179] == in[179]);
    ysf_deinterleave(il, back, 20u, 9u);
    CHECK(bits_equal(in, back, 180u));

    /* Type-2 voice interleaver: 4 rows x 26 bits. */
    fill_bits_lcg(in, 104u, 99u);
    ysf_interleave(in, il, 4u, 26u);
    CHECK(il[0] == in[0] && il[1] == in[26] && il[2] == in[52] &&
          il[3] == in[78] && il[4] == in[1] && il[103] == in[103]);
    ysf_deinterleave(il, back, 4u, 26u);
    CHECK(bits_equal(in, back, 104u));
}

/* ------------------------------------------------------------------------- */
/* 5. FICH field packing, FICH coding and rejection                           */
/* ------------------------------------------------------------------------- */

static void test_fich(void)
{
    ysf_fich_fields_t f = {
        .fi = 1, .cs = 2, .cm = 3, .bn = 1, .bt = 2, .fn = 3, .ft = 5,
        .rsv = 0, .dev = 1, .mr = 2, .voip = 1, .dt = 3, .sql = 0, .sc = 0x55
    };
    static const uint8_t info_expect[32] = {
        0, 1, 1, 0, 1, 1, 0, 1, 1, 0, 0, 1, 1, 1, 0, 1,
        0, 1, 0, 1, 0, 1, 1, 1, 0, 1, 0, 1, 0, 1, 0, 1
    };
    uint8_t info[32], info_rt[32], packed[4];
    ysf_fich_fields_t fr;
    uint8_t enc[YSF_FICH_BITS], rx[YSF_FICH_BITS];
    ysf_fich_t fich;
    unsigned t;

    /* Field map: FI|CS|CM|BN|BT|FN|FT|rsv|Dev|MR|VoIP|DT|SQL|SC. */
    ysf_fich_fields_pack(&f, info);
    CHECK(bits_equal(info, info_expect, 32u));
    ysf_bits_pack(info, 32u, packed);
    CHECK(packed[0] == 0x6Du && packed[1] == 0x9Du &&
          packed[2] == 0x57u && packed[3] == 0x55u);
    ysf_fich_fields_unpack(info, &fr);
    CHECK(fields_equal(&fr, &f));
    /* Unpack must tolerate non-normalised byte values. */
    for (t = 0; t < 32u; t++) {
        info_rt[t] = (uint8_t)(info[t] | 0x80u);
    }
    memset(&fr, 0, sizeof(fr));
    ysf_fich_fields_unpack(info_rt, &fr);
    CHECK(fields_equal(&fr, &f));

    /* Encode/decode roundtrip on pseudo-random info words. */
    for (t = 0; t < 20u; t++) {
        uint8_t src[32];
        fill_bits_lcg(src, 32u, 300u + t);
        ysf_fich_encode(src, enc);
        memset(&fich, 0xAA, sizeof(fich));
        CHECK(ysf_fich_decode(enc, &fich) == YSF_OK);
        CHECK(bits_equal(fich.info, src, 32u));
        ysf_fich_fields_unpack(src, &fr);
        CHECK(fields_equal(&fich.fields, &fr));
        CHECK(fich.crc_ok == 1u && fich.golay_ok == 1u);
        CHECK(fich.golay_errors == 0u && fich.conv_metric == 0u);
        CHECK(fich.crc_rx == fich.crc_calc);
    }

    /* Single-bit error at every coded position is corrected. */
    ysf_fich_fields_pack(&f, info);
    ysf_fich_encode(info, enc);
    for (t = 0; t < YSF_FICH_BITS; t++) {
        memcpy(rx, enc, YSF_FICH_BITS);
        rx[t] ^= 1u;
        CHECK(ysf_fich_decode(rx, &fich) == YSF_OK);
        CHECK(fich.crc_ok == 1u && bits_equal(fich.info, info, 32u));
        CHECK(fields_equal(&fich.fields, &f));
    }

    /* Three arbitrary coded-bit errors are corrected (conv d_free = 7). */
    for (t = 0; t < 12u; t++) {
        size_t p0 = (t * 31u + 7u) % 200u;
        size_t p1 = (t * 47u + 67u) % 200u;
        size_t p2 = (t * 61u + 129u) % 200u;
        memcpy(rx, enc, YSF_FICH_BITS);
        rx[p0] ^= 1u;
        rx[p1] ^= 1u;
        rx[p2] ^= 1u;
        CHECK(ysf_fich_decode(rx, &fich) == YSF_OK);
        CHECK(bits_equal(fich.info, info, 32u));
    }

    /* CRC rejection: correct Golay chain but wrong CRC bits. */
    fich_encode_custom_crc(info, (uint16_t)(ysf_crc16_bits(info, 32u) ^ 0x0001u), rx);
    memset(&fich, 0, sizeof(fich));
    CHECK(ysf_fich_decode(rx, &fich) == YSF_ERR_FICH_CRC);
    CHECK(fich.crc_ok == 0u && fich.golay_ok == 1u);
    CHECK(bits_equal(fich.info, info, 32u));
    CHECK(fields_equal(&fich.fields, &f));

    /* Uncorrectable Golay word (4 bit errors in one 24-bit word). */
    fich_encode_bad_golay(info, rx);
    memset(&fich, 0, sizeof(fich));
    CHECK(ysf_fich_decode(rx, &fich) == YSF_ERR_UNCORRECTABLE);
    CHECK(fich.golay_ok == 0u);

    /* All-zero FICH: valid Golay zero codewords, but CRC must fail. */
    memset(rx, 0, sizeof(rx));
    CHECK(ysf_fich_decode(rx, &fich) == YSF_ERR_FICH_CRC);
    CHECK(fich.crc_ok == 0u && fich.golay_ok == 1u);

    CHECK(ysf_fich_decode(NULL, &fich) == YSF_ERR_ARG);
    CHECK(ysf_fich_decode(enc, NULL) == YSF_ERR_ARG);
}

/* ------------------------------------------------------------------------- */
/* 6. DCH units and type-2 voice protection                                   */
/* ------------------------------------------------------------------------- */

static void test_dch_units(void)
{
    uint8_t data160[160], dec160[160];
    uint8_t data80[80], dec80[80];
    uint8_t coded360[YSF_DCH360_CODED_BITS];
    uint8_t coded200[YSF_DCH200_CODED_BITS];
    uint8_t rx[YSF_DCH360_CODED_BITS];
    uint8_t bad[YSF_DCH360_CODED_BITS];
    unsigned t;

    fill_bits_lcg(data160, 160u, 501u);
    fill_bits_lcg(data80, 80u, 502u);

    /* DCH360 clean roundtrip. */
    ysf_dch360_encode(data160, coded360);
    CHECK(ysf_dch360_decode(coded360, dec160) == YSF_OK);
    CHECK(bits_equal(dec160, data160, 160u));

    /* DCH360 every single coded-bit error corrected. */
    for (t = 0; t < YSF_DCH360_CODED_BITS; t++) {
        memcpy(rx, coded360, YSF_DCH360_CODED_BITS);
        rx[t] ^= 1u;
        CHECK(ysf_dch360_decode(rx, dec160) == YSF_OK);
        CHECK(bits_equal(dec160, data160, 160u));
    }

    /* DCH360 arbitrary three-bit errors. */
    for (t = 0; t < 6u; t++) {
        size_t p0 = (t * 41u + 3u) % 360u;
        size_t p1 = (t * 73u + 101u) % 360u;
        size_t p2 = (t * 59u + 233u) % 360u;
        memcpy(rx, coded360, 360u);
        rx[p0] ^= 1u;
        rx[p1] ^= 1u;
        rx[p2] ^= 1u;
        CHECK(ysf_dch360_decode(rx, dec160) == YSF_OK);
        CHECK(bits_equal(dec160, data160, 160u));
    }

    /* DCH360 CRC failure: reports error but still de-whitens data. */
    dch360_encode_bad_crc(data160, bad);
    CHECK(ysf_dch360_decode(bad, dec160) == YSF_ERR_DCH_CRC);
    CHECK(bits_equal(dec160, data160, 160u));

    /* DCH200 clean roundtrip and every single coded-bit error. */
    ysf_dch200_encode(data80, coded200);
    CHECK(ysf_dch200_decode(coded200, dec80) == YSF_OK);
    CHECK(bits_equal(dec80, data80, 80u));
    for (t = 0; t < YSF_DCH200_CODED_BITS; t++) {
        memcpy(rx, coded200, YSF_DCH200_CODED_BITS);
        rx[t] ^= 1u;
        CHECK(ysf_dch200_decode(rx, dec80) == YSF_OK);
        CHECK(bits_equal(dec80, data80, 80u));
    }
    dch200_encode_bad_crc(data80, bad);
    CHECK(ysf_dch200_decode(bad, dec80) == YSF_ERR_DCH_CRC);
    CHECK(bits_equal(dec80, data80, 80u));

    CHECK(ysf_dch360_decode(NULL, dec160) == YSF_ERR_ARG);
    CHECK(ysf_dch360_decode(coded360, NULL) == YSF_ERR_ARG);
    CHECK(ysf_dch200_decode(NULL, dec80) == YSF_ERR_ARG);
    CHECK(ysf_dch200_decode(coded200, NULL) == YSF_ERR_ARG);
}

static void flip_il_bit(uint8_t vch[72], uint8_t vech[32], unsigned prot_bit)
{
    unsigned idx = (prot_bit % 26u) * 4u + (prot_bit / 26u);
    if (idx < 72u) {
        vch[idx] ^= 1u;
    } else {
        vech[idx - 72u] ^= 1u;
    }
}

static void test_type2_voice(void)
{
    uint8_t voice[49], dec[49], orig[49];
    uint8_t vch[72], vech[32], vch_rx[72], vech_rx[32];
    uint8_t mism = 0xFFu;
    unsigned t, k;

    for (t = 0; t < 12u; t++) {
        fill_bits_lcg(voice, 49u, 700u + t);
        ysf_voice_type2_encode(voice, vch, vech);
        mism = 0xFFu;
        CHECK(ysf_voice_type2_decode(vch, vech, dec, &mism) == YSF_OK);
        CHECK(bits_equal(dec, voice, 49u));
        CHECK(mism == 0u);
    }

    /* Corrupting one copy of a triplicated bit: majority still wins. */
    fill_bits_lcg(voice, 49u, 811u);
    memcpy(orig, voice, 49u);
    ysf_voice_type2_encode(voice, vch, vech);
    for (k = 0; k < 27u; k++) {
        memcpy(vch_rx, vch, 72u);
        memcpy(vech_rx, vech, 32u);
        /* second copy of triplicated voice bit k */
        flip_il_bit(vch_rx, vech_rx, 3u * k + 1u);
        mism = 0xFFu;
        CHECK(ysf_voice_type2_decode(vch_rx, vech_rx, dec, &mism) == YSF_OK);
        CHECK(bits_equal(dec, orig, 49u));
        CHECK(mism == 1u);
    }

    /* Corrupting the fixed zero bit (protected bit 103) is flagged. */
    memcpy(vch_rx, vch, 72u);
    memcpy(vech_rx, vech, 32u);
    flip_il_bit(vch_rx, vech_rx, 103u);
    mism = 0xFFu;
    CHECK(ysf_voice_type2_decode(vch_rx, vech_rx, dec, &mism) == YSF_ERR_FIXED_BIT);
    CHECK(bits_equal(dec, orig, 49u));
    CHECK(mism == 0u);

    CHECK(ysf_voice_type2_decode(NULL, vech, dec, NULL) == YSF_ERR_ARG);
    CHECK(ysf_voice_type2_decode(vch, NULL, dec, NULL) == YSF_ERR_ARG);
    CHECK(ysf_voice_type2_decode(vch, vech, NULL, NULL) == YSF_ERR_ARG);
}

/* ------------------------------------------------------------------------- */
/* 7. Synthetic 960-bit frames                                                */
/* ------------------------------------------------------------------------- */

static ysf_fich_fields_t make_fields(uint8_t fi, uint8_t dt, uint8_t fn, uint8_t ft)
{
    ysf_fich_fields_t f;
    memset(&f, 0, sizeof(f));
    f.fi = fi;
    f.cs = YSF_CS_ASSIGN_123;
    f.cm = 3; /* individual */
    f.bn = 0;
    f.bt = 0;
    f.fn = fn;
    f.ft = ft;
    f.rsv = 0;
    f.dev = 0;
    f.mr = 0;
    f.voip = 0;
    f.dt = dt;
    f.sql = 0;
    f.sc = 0;
    return f;
}

static void test_header_and_terminator_frames(void)
{
    uint8_t frame[YSF_FRAME_BITS];
    uint8_t d1[160], d2[160];
    uint8_t dest[10], src[10], down[10], up[10];
    ysf_fich_fields_t f = make_fields(YSF_FI_HEADER, YSF_DT_VD_TYPE1, 0, 2);
    ysf_frame_t fr;
    char s[11];
    uint8_t dibits[YSF_FRAME_SYMBOLS], packed[YSF_FRAME_SYMBOLS / 4u];
    uint8_t dibits_rt[YSF_FRAME_SYMBOLS];
    ysf_status_t st;

    f.bn = 0;
    f.bt = 1;
    f.mr = 1;
    f.voip = 0;
    f.dev = 0;
    f.sql = 1;
    f.sc = 0;
    ascii_field("W1AW", dest, 10u);
    ascii_field("K2ABC", src, 10u);
    ascii_field("K1XYZ", down, 10u);
    ascii_field("W9ABC", up, 10u);
    ysf_bytes_to_bits(dest, 10u, d1);
    ysf_bytes_to_bits(src, 10u, d1 + 80u);
    ysf_bytes_to_bits(down, 10u, d2);
    ysf_bytes_to_bits(up, 10u, d2 + 80u);

    build_dual_frame(frame, &f, d1, d2);
    memset(&fr, 0xAA, sizeof(fr));
    st = ysf_frame_parse(frame, YSF_FRAME_BITS, &fr);
    CHECK(st == YSF_OK);
    CHECK(fr.kind == YSF_FRAME_HC);
    CHECK(fields_equal(&fr.fich.fields, &f));
    CHECK(fr.fich.crc_ok == 1u && fr.fich.golay_ok == 1u);
    CHECK(fr.fich.golay_errors == 0u && fr.fich.conv_metric == 0u);
    CHECK(fr.fich.crc_rx == fr.fich.crc_calc);
    CHECK(bits_equal(fr.payload, frame + PAYLOAD_OFF, YSF_PAYLOAD_BITS));
    CHECK(fr.dch_units == 2u && fr.dch_data_bits == 160u);
    CHECK(fr.dch_ok[0] == 1u && fr.dch_ok[1] == 1u);
    CHECK(bits_equal(fr.dch_data[0], d1, 160u));
    CHECK(bits_equal(fr.dch_data[1], d2, 160u));
    CHECK(fr.cs.valid_mask == (YSF_CSD_MASK_CSD1 | YSF_CSD_MASK_CSD2));
    CHECK(memcmp(fr.cs.dest, dest, 10u) == 0);
    CHECK(memcmp(fr.cs.src, src, 10u) == 0);
    CHECK(memcmp(fr.cs.downlink, down, 10u) == 0);
    CHECK(memcmp(fr.cs.uplink, up, 10u) == 0);
    ysf_field_to_cstr(fr.cs.dest, 10u, s);
    CHECK(strcmp(s, "W1AW") == 0);
    ysf_field_to_cstr(fr.cs.src, 10u, s);
    CHECK(strcmp(s, "K2ABC") == 0);
    ysf_field_to_cstr(fr.cs.downlink, 10u, s);
    CHECK(strcmp(s, "K1XYZ") == 0);
    ysf_field_to_cstr(fr.cs.uplink, 10u, s);
    CHECK(strcmp(s, "W9ABC") == 0);
    CHECK(fr.voice_blocks == 0u);
    /* rem fields untouched (zeroed struct). */
    CHECK(fr.cs.rem[0][0] == 0u && fr.cs.rem[3][4] == 0u);

    /* Same frame through dibits and HF6853-style 4-dibit packing. */
    ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits);
    ysf_dibits_pack(dibits, YSF_FRAME_SYMBOLS, packed);
    CHECK(sizeof(packed) == 120u);
    ysf_dibits_unpack(packed, YSF_FRAME_SYMBOLS, dibits_rt);
    CHECK(memcmp(dibits, dibits_rt, YSF_FRAME_SYMBOLS) == 0);
    {
        ysf_frame_t fr2;
        memset(&fr2, 0, sizeof(fr2));
        st = ysf_frame_parse_dibits(dibits_rt, YSF_FRAME_SYMBOLS, &fr2);
        CHECK(st == YSF_OK);
        CHECK(fr2.kind == YSF_FRAME_HC);
        CHECK(fields_equal(&fr2.fich.fields, &f));
        CHECK(fr2.cs.valid_mask == fr.cs.valid_mask);
        CHECK(memcmp(fr2.cs.dest, dest, 10u) == 0);
    }

    /* Terminator: same physical layout, wide/narrow toggle preserved and
     * empty DCH-2 (space-filled) decodes cleanly. */
    f.fi = YSF_FI_TERMINATOR;
    f.dev = 1;
    f.fn = 1;
    f.ft = 2;
    f.sql = 0;
    f.sc = 0x7F; /* break-out code */
    ascii_field("", down, 10u);
    ascii_field("", up, 10u);
    ysf_bytes_to_bits(down, 10u, d2);
    ysf_bytes_to_bits(up, 10u, d2 + 80u);
    build_dual_frame(frame, &f, d1, d2);
    memset(&fr, 0, sizeof(fr));
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
    CHECK(fr.kind == YSF_FRAME_TC);
    CHECK(fields_equal(&fr.fich.fields, &f));
    CHECK(fr.fich.fields.dev == 1u && fr.fich.fields.sql == 0u &&
          fr.fich.fields.sc == 0x7Fu);
    CHECK(fr.cs.valid_mask == (YSF_CSD_MASK_CSD1 | YSF_CSD_MASK_CSD2));
    ysf_field_to_cstr(fr.cs.downlink, 10u, s);
    CHECK(strcmp(s, "") == 0);
    CHECK(fr.cs.downlink[0] == ' ' && fr.cs.downlink[9] == ' ');
    ysf_field_to_cstr(fr.cs.dest, 10u, s);
    CHECK(strcmp(s, "W1AW") == 0);
}

static void test_type1_frames(void)
{
    uint8_t frame[YSF_FRAME_BITS];
    uint8_t dch[160];
    uint8_t vch[5][72];
    uint8_t b_dest[10], b_src[10], b_down[10], b_up[10];
    unsigned fn;

    ascii_field("W1AW", b_dest, 10u);
    ascii_field("K2ABC", b_src, 10u);
    ascii_field("K1XYZ", b_down, 10u);
    ascii_field("W9ABC", b_up, 10u);

    for (fn = 0; fn < 4u; fn++) {
        ysf_fich_fields_t f = make_fields(YSF_FI_COMM, YSF_DT_VD_TYPE1, (uint8_t)fn, 4);
        ysf_frame_t fr;
        ysf_status_t st;
        size_t i, b;
        uint8_t mask_expect = 0;

        f.dev = (uint8_t)(fn & 1u);
        f.voip = (uint8_t)(fn & 1u);
        f.mr = (uint8_t)(1u + (fn & 1u));
        f.sql = (uint8_t)(fn & 1u);
        f.sc = (uint8_t)(10u + 20u * fn);

        if (fn == 0u) {
            ysf_bytes_to_bits(b_dest, 10u, dch);
            ysf_bytes_to_bits(b_src, 10u, dch + 80u);
            mask_expect = YSF_CSD_MASK_CSD1;
        } else if (fn == 1u) {
            ysf_bytes_to_bits(b_down, 10u, dch);
            ysf_bytes_to_bits(b_up, 10u, dch + 80u);
            mask_expect = YSF_CSD_MASK_CSD2;
        } else if (fn == 2u) {
            /* CSD3 = rem1..rem4, 40 bits each. */
            uint8_t rem[20];
            memcpy(rem, "R0001R0002R0003R0004", 20u);
            ysf_bytes_to_bits(rem, 20u, dch);
            mask_expect = YSF_CSD_MASK_CSD3;
        } else {
            /* Text data payload. */
            uint8_t text[20];
            memcpy(text, "HELLO YSF TEXT 01234", 20u);
            ysf_bytes_to_bits(text, 20u, dch);
            mask_expect = 0u;
        }

        for (b = 0; b < 5u; b++) {
            fill_bits_lcg(vch[b], 72u, (unsigned)(1000u + fn * 10u + b));
        }
        build_type1_frame(frame, &f, dch, vch);
        memset(&fr, 0xAA, sizeof(fr));
        st = ysf_frame_parse(frame, YSF_FRAME_BITS, &fr);
        CHECK(st == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_TYPE1);
        CHECK(fields_equal(&fr.fich.fields, &f));
        CHECK(fr.dch_units == 1u && fr.dch_data_bits == 160u);
        CHECK(fr.dch_ok[0] == 1u);
        CHECK(bits_equal(fr.dch_data[0], dch, 160u));
        CHECK(fr.cs.valid_mask == mask_expect);
        if (fn == 0u) {
            CHECK(memcmp(fr.cs.dest, b_dest, 10u) == 0);
            CHECK(memcmp(fr.cs.src, b_src, 10u) == 0);
        } else if (fn == 1u) {
            CHECK(memcmp(fr.cs.downlink, b_down, 10u) == 0);
            CHECK(memcmp(fr.cs.uplink, b_up, 10u) == 0);
        } else if (fn == 2u) {
            CHECK(memcmp(fr.cs.rem[0], "R0001", 5u) == 0);
            CHECK(memcmp(fr.cs.rem[1], "R0002", 5u) == 0);
            CHECK(memcmp(fr.cs.rem[2], "R0003", 5u) == 0);
            CHECK(memcmp(fr.cs.rem[3], "R0004", 5u) == 0);
        }
        CHECK(fr.voice_blocks == 5u);
        for (b = 0; b < 5u; b++) {
            CHECK(fr.voice_ok[b] == 1u && fr.voice_mismatch[b] == 0u);
            CHECK(bits_equal(fr.voice_vch[b], vch[b], 72u));
            for (i = 0; i < 49u; i++) {
                CHECK(fr.voice_halfrate[b][i] == vch[b][i]);
            }
            for (i = 0; i < 49u; i++) {
                CHECK(fr.voice_fullrate[b][i] == 0u);
            }
        }
    }

    /* DCH CRC failure: frame accepted, voice still extracted, dch_ok = 0. */
    {
        ysf_fich_fields_t f = make_fields(YSF_FI_COMM, YSF_DT_VD_TYPE1, 0, 4);
        ysf_frame_t fr;
        uint8_t bad[YSF_DCH360_CODED_BITS];
        ysf_bytes_to_bits(b_dest, 10u, dch);
        ysf_bytes_to_bits(b_src, 10u, dch + 80u);
        for (size_t b = 0; b < 5u; b++) {
            fill_bits_lcg(vch[b], 72u, (unsigned)(1200u + b));
        }
        build_type1_frame(frame, &f, dch, vch);
        dch360_encode_bad_crc(dch, bad);
        put_type1_dch_chunks(frame, bad);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_TYPE1);
        CHECK(fr.dch_ok[0] == 0u);
        CHECK(fr.cs.valid_mask == 0u);
        CHECK(bits_equal(fr.dch_data[0], dch, 160u));
        CHECK(fr.voice_blocks == 5u);
        for (size_t b = 0; b < 5u; b++) {
            CHECK(fr.voice_ok[b] == 1u);
            CHECK(bits_equal(fr.voice_halfrate[b], vch[b], 49u));
        }
    }
}

static void test_type2_frames(void)
{
    uint8_t frame[YSF_FRAME_BITS];
    uint8_t dch[80];
    uint8_t voice[5][49];
    unsigned fn;

    for (fn = 0; fn < 6u; fn++) {
        ysf_fich_fields_t f = make_fields(YSF_FI_COMM, YSF_DT_VD_TYPE2, (uint8_t)fn, 6);
        ysf_frame_t fr;
        ysf_status_t st;
        uint8_t bytes[10];
        uint8_t mask_expect = 0;
        size_t b, i;

        if (fn == 0u) {
            ascii_field("W1AW", bytes, 10u);
            mask_expect = YSF_CSD_MASK_CSD1;
        } else if (fn == 1u) {
            ascii_field("K2ABC", bytes, 10u);
            mask_expect = YSF_CSD_MASK_CSD1;
        } else if (fn == 2u) {
            ascii_field("K1XYZ", bytes, 10u);
            mask_expect = YSF_CSD_MASK_CSD2;
        } else if (fn == 3u) {
            ascii_field("W9ABC", bytes, 10u);
            mask_expect = YSF_CSD_MASK_CSD2;
        } else if (fn == 4u) {
            memcpy(bytes, "R1111R2222", 10u);
            mask_expect = YSF_CSD_MASK_CSD3;
        } else {
            memcpy(bytes, "R3333R4444", 10u);
            mask_expect = YSF_CSD_MASK_CSD3;
        }
        ysf_bytes_to_bits(bytes, 10u, dch);
        for (b = 0; b < 5u; b++) {
            fill_bits_lcg(voice[b], 49u, (unsigned)(1400u + fn * 10u + b));
        }

        build_type2_frame(frame, &f, dch, voice);
        memset(&fr, 0xAA, sizeof(fr));
        st = ysf_frame_parse(frame, YSF_FRAME_BITS, &fr);
        CHECK(st == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_TYPE2);
        CHECK(fields_equal(&fr.fich.fields, &f));
        CHECK(fr.dch_units == 1u && fr.dch_data_bits == 80u);
        CHECK(fr.dch_ok[0] == 1u);
        CHECK(bits_equal(fr.dch_data[0], dch, 80u));
        CHECK(fr.cs.valid_mask == mask_expect);
        if (fn == 0u) {
            CHECK(memcmp(fr.cs.dest, bytes, 10u) == 0);
        } else if (fn == 1u) {
            CHECK(memcmp(fr.cs.src, bytes, 10u) == 0);
        } else if (fn == 2u) {
            CHECK(memcmp(fr.cs.downlink, bytes, 10u) == 0);
        } else if (fn == 3u) {
            CHECK(memcmp(fr.cs.uplink, bytes, 10u) == 0);
        } else if (fn == 4u) {
            CHECK(memcmp(fr.cs.rem[0], "R1111", 5u) == 0);
            CHECK(memcmp(fr.cs.rem[1], "R2222", 5u) == 0);
        } else {
            CHECK(memcmp(fr.cs.rem[2], "R3333", 5u) == 0);
            CHECK(memcmp(fr.cs.rem[3], "R4444", 5u) == 0);
        }
        /* FN 0..3 must not populate rem; FN 4..5 only populate rem. */
        if (fn < 4u) {
            CHECK(fr.cs.rem[0][0] == 0u);
        }

        CHECK(fr.voice_blocks == 5u);
        for (b = 0; b < 5u; b++) {
            uint8_t vch[72], vech[32];
            ysf_voice_type2_encode(voice[b], vch, vech);
            CHECK(fr.voice_ok[b] == 1u && fr.voice_mismatch[b] == 0u);
            CHECK(bits_equal(fr.voice_halfrate[b], voice[b], 49u));
            CHECK(bits_equal(fr.voice_vch[b], vch, 72u));
            CHECK(bits_equal(fr.voice_vech[b], vech, 32u));
            for (i = 0; i < 49u; i++) {
                CHECK(fr.voice_fullrate[b][i] == 0u);
            }
        }
    }

    /* Majority robustness and fixed-bit flag at frame level. */
    {
        ysf_fich_fields_t f = make_fields(YSF_FI_COMM, YSF_DT_VD_TYPE2, 2, 6);
        ysf_frame_t fr;
        uint8_t ref[5][49];
        size_t b;
        memcpy(dch, "K1XYZ     ", 10u);
        for (b = 0; b < 5u; b++) {
            fill_bits_lcg(voice[b], 49u, (unsigned)(1500u + b));
            memcpy(ref[b], voice[b], 49u);
        }
        build_type2_frame(frame, &f, dch, voice);

        /* Block 1: one copy of triplicated bit 2 (protected bit 7) flipped.
         * Interleaved bit index = (7 % 26)*4 + (7 / 26) = 28. */
        frame[PAYLOAD_OFF + 144u + 40u + 28u] ^= 1u;
        /* Block 2: fixed zero bit (protected bit 103 -> interleaved index 103)
         * lives in VeCH[31]: offset 2*144 + 112 + 31 = 431. */
        frame[PAYLOAD_OFF + 2u * 144u + 112u + 31u] ^= 1u;

        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_TYPE2);
        CHECK(bits_equal(fr.voice_halfrate[1], ref[1], 49u));
        CHECK(fr.voice_ok[1] == 1u && fr.voice_mismatch[1] == 1u);
        CHECK(bits_equal(fr.voice_halfrate[2], ref[2], 49u));
        CHECK(fr.voice_ok[2] == 0u && fr.voice_mismatch[2] == 0u);
        CHECK(fr.voice_ok[0] == 1u && fr.voice_mismatch[0] == 0u);
        CHECK(fr.voice_ok[3] == 1u && fr.voice_mismatch[3] == 0u);
        CHECK(fr.voice_ok[4] == 1u && fr.voice_mismatch[4] == 0u);
    }
}

static void test_data_fr_frames(void)
{
    uint8_t frame[YSF_FRAME_BITS];
    uint8_t d1[160], d2[160];
    uint8_t b_dest[10], b_src[10], b_down[10], b_up[10];
    ysf_frame_t fr;
    ysf_fich_fields_t f;

    ascii_field("W1AW", b_dest, 10u);
    ascii_field("K2ABC", b_src, 10u);
    ascii_field("K1XYZ", b_down, 10u);
    ascii_field("W9ABC", b_up, 10u);

    /* FN=0: DCH-1 = CSD1, DCH-2 = CSD2. */
    f = make_fields(YSF_FI_COMM, YSF_DT_DATA_FR, 0, 2);
    f.bn = 0;
    f.bt = 1;
    ysf_bytes_to_bits(b_dest, 10u, d1);
    ysf_bytes_to_bits(b_src, 10u, d1 + 80u);
    ysf_bytes_to_bits(b_down, 10u, d2);
    ysf_bytes_to_bits(b_up, 10u, d2 + 80u);
    build_dual_frame(frame, &f, d1, d2);
    memset(&fr, 0, sizeof(fr));
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
    CHECK(fr.kind == YSF_FRAME_CC_DATA_FR);
    CHECK(fields_equal(&fr.fich.fields, &f));
    CHECK(fr.dch_units == 2u && fr.dch_data_bits == 160u);
    CHECK(fr.dch_ok[0] == 1u && fr.dch_ok[1] == 1u);
    CHECK(bits_equal(fr.dch_data[0], d1, 160u));
    CHECK(bits_equal(fr.dch_data[1], d2, 160u));
    CHECK(fr.cs.valid_mask == (YSF_CSD_MASK_CSD1 | YSF_CSD_MASK_CSD2));
    CHECK(memcmp(fr.cs.dest, b_dest, 10u) == 0);
    CHECK(memcmp(fr.cs.src, b_src, 10u) == 0);
    CHECK(memcmp(fr.cs.downlink, b_down, 10u) == 0);
    CHECK(memcmp(fr.cs.uplink, b_up, 10u) == 0);
    CHECK(fr.voice_blocks == 0u);

    /* FN=1: DCH-1 = CSD3, DCH-2 = DT1 (opaque 160-bit data block). */
    f.fn = 1;
    {
        uint8_t rem[20];
        memcpy(rem, "S0001S0002S0003S0004", 20u);
        ysf_bytes_to_bits(rem, 20u, d1);
    }
    fill_bits_lcg(d2, 160u, 1701u);
    build_dual_frame(frame, &f, d1, d2);
    memset(&fr, 0, sizeof(fr));
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
    CHECK(fr.kind == YSF_FRAME_CC_DATA_FR);
    CHECK(fr.dch_ok[0] == 1u && fr.dch_ok[1] == 1u);
    CHECK(bits_equal(fr.dch_data[1], d2, 160u));
    CHECK(fr.cs.valid_mask == YSF_CSD_MASK_CSD3);
    CHECK(memcmp(fr.cs.rem[0], "S0001", 5u) == 0);
    CHECK(memcmp(fr.cs.rem[1], "S0002", 5u) == 0);
    CHECK(memcmp(fr.cs.rem[2], "S0003", 5u) == 0);
    CHECK(memcmp(fr.cs.rem[3], "S0004", 5u) == 0);
    CHECK(fr.cs.dest[0] == 0u);

    /* FN=2: two opaque 160-bit data blocks, no callsign interpretation. */
    f.fn = 2;
    fill_bits_lcg(d1, 160u, 1702u);
    fill_bits_lcg(d2, 160u, 1703u);
    build_dual_frame(frame, &f, d1, d2);
    memset(&fr, 0, sizeof(fr));
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
    CHECK(fr.kind == YSF_FRAME_CC_DATA_FR);
    CHECK(fr.dch_units == 2u && fr.dch_ok[0] == 1u && fr.dch_ok[1] == 1u);
    CHECK(fr.cs.valid_mask == 0u);
    CHECK(bits_equal(fr.dch_data[0], d1, 160u));
    CHECK(bits_equal(fr.dch_data[1], d2, 160u));
}

static void test_voice_fr_frames(void)
{
    uint8_t frame[YSF_FRAME_BITS];
    uint8_t voice[5][88];
    ysf_frame_t fr;
    ysf_fich_fields_t f;
    size_t b, i;

    /* Normal Voice FR CC: five 144-bit VCH blocks. */
    for (b = 0; b < 5u; b++) {
        fill_bits_lcg(voice[b], 88u, (unsigned)(1800u + b));
    }
    f = make_fields(YSF_FI_COMM, YSF_DT_VOICE_FR, 2, 3);
    f.dev = 1;
    build_voice_fr_frame(frame, &f, voice);
    memset(&fr, 0, sizeof(fr));
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
    CHECK(fr.kind == YSF_FRAME_CC_VOICE_FR);
    CHECK(fields_equal(&fr.fich.fields, &f));
    CHECK(fr.dch_units == 0u && fr.dch_data_bits == 0u);
    CHECK(fr.cs.valid_mask == 0u);
    CHECK(fr.voice_blocks == 5u);
    for (b = 0; b < 5u; b++) {
        uint8_t ref_vch[144];
        memcpy(ref_vch, voice[b], 88u);
        fill_vch_fec_bits(ref_vch + 88u, 56u, (unsigned)(900u + b));
        CHECK(fr.voice_ok[b] == 1u && fr.voice_mismatch[b] == 0u);
        CHECK(bits_equal(fr.voice_vch[b], ref_vch, 144u));
        CHECK(bits_equal(fr.voice_fullrate[b], voice[b], 88u));
        for (i = 0; i < 49u; i++) {
            CHECK(fr.voice_halfrate[b][i] == 0u);
        }
    }

    /* FN=0, FT=2 is a normal full-rate frame, not the CC0 sub-header. */
    f.fn = 0;
    f.ft = 2;
    build_voice_fr_frame(frame, &f, voice);
    memset(&fr, 0, sizeof(fr));
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
    CHECK(fr.kind == YSF_FRAME_CC_VOICE_FR);
    CHECK(fr.voice_blocks == 5u);

    /* CC0 sub-header: FT=1, FN=0; DCH carries CSD3, Reserved 72, VCH(3)/(4). */
    {
        uint8_t csd3[160];
        uint8_t rem[20];
        uint8_t voice2[2][88];
        uint8_t reserved[72];
        memcpy(rem, "T0001T0002T0003T0004", 20u);
        ysf_bytes_to_bits(rem, 20u, csd3);
        for (b = 0; b < 2u; b++) {
            fill_bits_lcg(voice2[b], 88u, (unsigned)(1900u + b));
        }
        f = make_fields(YSF_FI_COMM, YSF_DT_VOICE_FR, 0, 1);
        build_voice_fr_subhdr_frame(frame, &f, csd3, voice2);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_VOICE_FR_SUBHDR);
        CHECK(fields_equal(&fr.fich.fields, &f));
        CHECK(fr.dch_units == 1u && fr.dch_data_bits == 160u);
        CHECK(fr.dch_ok[0] == 1u);
        CHECK(bits_equal(fr.dch_data[0], csd3, 160u));
        CHECK(fr.cs.valid_mask == YSF_CSD_MASK_CSD3);
        CHECK(memcmp(fr.cs.rem[0], "T0001", 5u) == 0);
        CHECK(memcmp(fr.cs.rem[1], "T0002", 5u) == 0);
        CHECK(memcmp(fr.cs.rem[2], "T0003", 5u) == 0);
        CHECK(memcmp(fr.cs.rem[3], "T0004", 5u) == 0);
        CHECK(fr.cs.dest[0] == 0u);
        CHECK(fr.voice_blocks == 2u);
        fill_bits_lcg(reserved, 72u, 777u);
        CHECK(bits_equal(fr.payload + 360u, reserved, 72u));
        for (b = 0; b < 2u; b++) {
            uint8_t ref_vch[144];
            memcpy(ref_vch, voice2[b], 88u);
            fill_vch_fec_bits(ref_vch + 88u, 56u, (unsigned)(950u + b));
            CHECK(fr.voice_ok[b] == 1u);
            CHECK(bits_equal(fr.voice_vch[b], ref_vch, 144u));
            CHECK(bits_equal(fr.voice_fullrate[b], voice2[b], 88u));
        }
    }
}

static void test_tx_frame_builders(void)
{
    uint8_t frame[YSF_FRAME_BITS];
    uint8_t dibits[YSF_FRAME_SYMBOLS];
    ysf_frame_t fr;
    ysf_status_t st;
    size_t i, b;

    /* HC builder: callsigns -> CSD1/CSD2, both bits and dibit paths. */
    {
        ysf_fich_fields_t f = make_fields(YSF_FI_COMM, YSF_DT_VD_TYPE2, 0, 2);
        ysf_fich_fields_t expect;
        ysf_callsigns_t cs;
        uint8_t d1[160], d2[160];
        char s[11];

        f.bn = 1;
        f.bt = 1;
        f.mr = 1;
        f.dev = 1;
        f.sql = 0;
        f.sc = 0x12;
        memset(&cs, 0, sizeof(cs));
        ascii_field("W1AW", cs.dest, 10u);
        ascii_field("K2ABC", cs.src, 10u);
        ascii_field("K1XYZ", cs.downlink, 10u);
        ascii_field("W9ABC", cs.uplink, 10u);
        ysf_bytes_to_bits(cs.dest, 10u, d1);
        ysf_bytes_to_bits(cs.src, 10u, d1 + 80u);
        ysf_bytes_to_bits(cs.downlink, 10u, d2);
        ysf_bytes_to_bits(cs.uplink, 10u, d2 + 80u);

        expect = f;
        expect.fi = YSF_FI_HEADER;
        memset(frame, 0xAA, sizeof(frame));
        CHECK(ysf_frame_build_hc(frame, &f, &cs) == YSF_OK);
        memset(&fr, 0, sizeof(fr));
        st = ysf_frame_parse(frame, YSF_FRAME_BITS, &fr);
        CHECK(st == YSF_OK && fr.kind == YSF_FRAME_HC);
        CHECK(fields_equal(&fr.fich.fields, &expect));
        CHECK(fr.dch_units == 2u && fr.dch_ok[0] == 1u && fr.dch_ok[1] == 1u);
        CHECK(bits_equal(fr.dch_data[0], d1, 160u));
        CHECK(bits_equal(fr.dch_data[1], d2, 160u));
        CHECK(fr.cs.valid_mask == (YSF_CSD_MASK_CSD1 | YSF_CSD_MASK_CSD2));
        ysf_field_to_cstr(fr.cs.dest, 10u, s);
        CHECK(strcmp(s, "W1AW") == 0);
        ysf_field_to_cstr(fr.cs.src, 10u, s);
        CHECK(strcmp(s, "K2ABC") == 0);
        ysf_field_to_cstr(fr.cs.downlink, 10u, s);
        CHECK(strcmp(s, "K1XYZ") == 0);
        ysf_field_to_cstr(fr.cs.uplink, 10u, s);
        CHECK(strcmp(s, "W9ABC") == 0);

        ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_HC);
        CHECK(fields_equal(&fr.fich.fields, &expect));
        CHECK(memcmp(fr.cs.dest, cs.dest, 10u) == 0);
        CHECK(bits_equal(fr.dch_data[0], d1, 160u));

        /* TC builder forces FI=TERMINATOR and uses the same callsign map. */
        f.fi = YSF_FI_HEADER;
        expect = f;
        expect.fi = YSF_FI_TERMINATOR;
        ascii_field("", cs.downlink, 10u);
        ascii_field("", cs.uplink, 10u);
        CHECK(ysf_frame_build_tc(frame, &f, &cs) == YSF_OK);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_TC);
        CHECK(fields_equal(&fr.fich.fields, &expect));
        CHECK(fr.cs.dest[0] == 'W' && fr.cs.downlink[0] == ' ');
        CHECK(fr.cs.downlink[9] == ' ');

        /* Builder argument rejection. */
        CHECK(ysf_frame_build_hc(NULL, &f, &cs) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_hc(frame, NULL, &cs) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_hc(frame, &f, NULL) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_tc(NULL, &f, &cs) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_tc(frame, NULL, &cs) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_tc(frame, &f, NULL) == YSF_ERR_ARG);
    }

    /* V/D type 1 CC builder: DCH + five 49-bit voice + 23 FEC bits. */
    {
        ysf_fich_fields_t f = make_fields(YSF_FI_HEADER, YSF_DT_VD_TYPE2, 1, 4);
        ysf_fich_fields_t expect;
        uint8_t dch[160], voice[5][49], fec[5][23];
        uint8_t ref_vch[72];

        f.fi = YSF_FI_TERMINATOR;
        f.dt = YSF_DT_VOICE_FR;
        fill_bits_lcg(dch, 160u, 2101u);
        fill_bits_lcg(&voice[0][0], 5u * 49u, 2102u);
        fill_bits_lcg(&fec[0][0], 5u * 23u, 2103u);
        expect = f;
        expect.fi = YSF_FI_COMM;
        expect.dt = YSF_DT_VD_TYPE1;
        memset(frame, 0xAA, sizeof(frame));
        CHECK(ysf_frame_build_cc_type1(frame, &f, dch, voice, fec) == YSF_OK);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_TYPE1);
        CHECK(fields_equal(&fr.fich.fields, &expect));
        CHECK(fr.dch_units == 1u && fr.dch_data_bits == 160u);
        CHECK(fr.dch_ok[0] == 1u);
        CHECK(bits_equal(fr.dch_data[0], dch, 160u));
        CHECK(fr.voice_blocks == 5u);
        for (b = 0; b < 5u; b++) {
            memcpy(ref_vch, voice[b], 49u);
            memcpy(ref_vch + 49u, fec[b], 23u);
            CHECK(fr.voice_ok[b] == 1u && fr.voice_mismatch[b] == 0u);
            CHECK(bits_equal(fr.voice_halfrate[b], voice[b], 49u));
            CHECK(bits_equal(fr.voice_vch[b], ref_vch, 72u));
        }
        ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_TYPE1);
        CHECK(bits_equal(fr.dch_data[0], dch, 160u));
        CHECK(bits_equal(fr.voice_halfrate[4], voice[4], 49u));

        CHECK(ysf_frame_build_cc_type1(NULL, &f, dch, voice, fec) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_type1(frame, NULL, dch, voice, fec) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_type1(frame, &f, NULL, voice, fec) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_type1(frame, &f, dch, NULL, fec) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_type1(frame, &f, dch, voice, NULL) == YSF_ERR_ARG);
    }

    /* V/D type 2 CC builder: DCH200 + five 49-bit voice payloads. */
    {
        ysf_fich_fields_t f = make_fields(YSF_FI_HEADER, YSF_DT_VD_TYPE1, 2, 6);
        ysf_fich_fields_t expect;
        uint8_t dch[80], voice[5][49];
        uint8_t down[10];

        f.fi = YSF_FI_TERMINATOR;
        f.dt = YSF_DT_DATA_FR;
        ascii_field("K1XYZ", down, 10u);
        ysf_bytes_to_bits(down, 10u, dch);
        fill_bits_lcg(&voice[0][0], 5u * 49u, 2201u);
        expect = f;
        expect.fi = YSF_FI_COMM;
        expect.dt = YSF_DT_VD_TYPE2;
        memset(frame, 0xAA, sizeof(frame));
        CHECK(ysf_frame_build_cc_type2(frame, &f, dch, voice) == YSF_OK);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_TYPE2);
        CHECK(fields_equal(&fr.fich.fields, &expect));
        CHECK(fr.dch_units == 1u && fr.dch_data_bits == 80u);
        CHECK(fr.dch_ok[0] == 1u);
        CHECK(bits_equal(fr.dch_data[0], dch, 80u));
        CHECK(fr.cs.valid_mask == YSF_CSD_MASK_CSD2);
        CHECK(memcmp(fr.cs.downlink, down, 10u) == 0);
        CHECK(fr.voice_blocks == 5u);
        for (b = 0; b < 5u; b++) {
            uint8_t vch[72], vech[32];
            ysf_voice_type2_encode(voice[b], vch, vech);
            CHECK(fr.voice_ok[b] == 1u && fr.voice_mismatch[b] == 0u);
            CHECK(bits_equal(fr.voice_halfrate[b], voice[b], 49u));
            CHECK(bits_equal(fr.voice_vch[b], vch, 72u));
            CHECK(bits_equal(fr.voice_vech[b], vech, 32u));
        }
        ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_TYPE2);
        CHECK(bits_equal(fr.voice_halfrate[3], voice[3], 49u));

        CHECK(ysf_frame_build_cc_type2(NULL, &f, dch, voice) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_type2(frame, NULL, dch, voice) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_type2(frame, &f, NULL, voice) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_type2(frame, &f, dch, NULL) == YSF_ERR_ARG);
    }

    /* Data FR CC builder: raw DCH-1/DCH-2 data units. */
    {
        ysf_fich_fields_t f = make_fields(YSF_FI_HEADER, YSF_DT_VD_TYPE1, 0, 2);
        ysf_fich_fields_t expect;
        uint8_t d1[160], d2[160];
        uint8_t dest[10], src[10], down[10], up[10];

        ascii_field("W1AW", dest, 10u);
        ascii_field("K2ABC", src, 10u);
        ascii_field("K1XYZ", down, 10u);
        ascii_field("W9ABC", up, 10u);
        ysf_bytes_to_bits(dest, 10u, d1);
        ysf_bytes_to_bits(src, 10u, d1 + 80u);
        ysf_bytes_to_bits(down, 10u, d2);
        ysf_bytes_to_bits(up, 10u, d2 + 80u);
        expect = f;
        expect.fi = YSF_FI_COMM;
        expect.dt = YSF_DT_DATA_FR;
        CHECK(ysf_frame_build_cc_data_fr(frame, &f, d1, d2) == YSF_OK);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_DATA_FR);
        CHECK(fields_equal(&fr.fich.fields, &expect));
        CHECK(fr.dch_units == 2u && fr.dch_ok[0] == 1u && fr.dch_ok[1] == 1u);
        CHECK(bits_equal(fr.dch_data[0], d1, 160u));
        CHECK(bits_equal(fr.dch_data[1], d2, 160u));
        CHECK(memcmp(fr.cs.dest, dest, 10u) == 0);
        CHECK(memcmp(fr.cs.uplink, up, 10u) == 0);
        CHECK(fr.voice_blocks == 0u);

        /* FN=1: CSD3 in DCH-1, opaque 160-bit data in DCH-2. */
        f.fn = 1;
        expect.fn = 1;
        {
            uint8_t rem[20];
            memcpy(rem, "D0001D0002D0003D0004", 20u);
            ysf_bytes_to_bits(rem, 20u, d1);
        }
        fill_bits_lcg(d2, 160u, 2301u);
        CHECK(ysf_frame_build_cc_data_fr(frame, &f, d1, d2) == YSF_OK);
        ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_DATA_FR);
        CHECK(fields_equal(&fr.fich.fields, &expect));
        CHECK(fr.cs.valid_mask == YSF_CSD_MASK_CSD3);
        CHECK(memcmp(fr.cs.rem[0], "D0001", 5u) == 0);
        CHECK(memcmp(fr.cs.rem[3], "D0004", 5u) == 0);
        CHECK(bits_equal(fr.dch_data[1], d2, 160u));

        CHECK(ysf_frame_build_cc_data_fr(NULL, &f, d1, d2) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_data_fr(frame, NULL, d1, d2) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_data_fr(frame, &f, NULL, d2) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_data_fr(frame, &f, d1, NULL) == YSF_ERR_ARG);
    }

    /* Voice FR CC builder and CC0 sub-header builder. */
    {
        ysf_fich_fields_t f = make_fields(YSF_FI_HEADER, YSF_DT_VD_TYPE1, 2, 3);
        ysf_fich_fields_t expect;
        uint8_t voice[5][88], fec[5][56];
        uint8_t ref_vch[144];

        fill_bits_lcg(&voice[0][0], 5u * 88u, 2401u);
        fill_bits_lcg(&fec[0][0], 5u * 56u, 2402u);
        expect = f;
        expect.fi = YSF_FI_COMM;
        expect.dt = YSF_DT_VOICE_FR;
        CHECK(ysf_frame_build_cc_voice_fr(frame, &f, voice, fec) == YSF_OK);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_VOICE_FR);
        CHECK(fields_equal(&fr.fich.fields, &expect));
        CHECK(fr.dch_units == 0u && fr.voice_blocks == 5u);
        for (b = 0; b < 5u; b++) {
            memcpy(ref_vch, voice[b], 88u);
            memcpy(ref_vch + 88u, fec[b], 56u);
            CHECK(fr.voice_ok[b] == 1u);
            CHECK(bits_equal(fr.voice_fullrate[b], voice[b], 88u));
            CHECK(bits_equal(fr.voice_vch[b], ref_vch, 144u));
        }
        ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits);
        memset(&fr, 0, sizeof(fr));
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &fr) == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_CC_VOICE_FR);
        CHECK(bits_equal(fr.voice_fullrate[2], voice[2], 88u));

        CHECK(ysf_frame_build_cc_voice_fr(NULL, &f, voice, fec) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_voice_fr(frame, NULL, voice, fec) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_voice_fr(frame, &f, NULL, fec) == YSF_ERR_ARG);
        CHECK(ysf_frame_build_cc_voice_fr(frame, &f, voice, NULL) == YSF_ERR_ARG);
        /* FN=0/FT=1 is reserved for the sub-header builder. */
        f.fn = 0;
        f.ft = 1;
        CHECK(ysf_frame_build_cc_voice_fr(frame, &f, voice, fec) == YSF_ERR_ARG);

        /* CC0 Voice FR sub-header: forces FN=0/FT=1, CSD3 DCH, zero rsv. */
        {
            uint8_t csd3[160], rem[20];
            uint8_t voice2[2][88], fec2[2][56];
            ysf_fich_fields_t sf = make_fields(YSF_FI_HEADER, YSF_DT_VD_TYPE1, 5, 7);
            ysf_fich_fields_t sexpect;

            memcpy(rem, "C0001C0002C0003C0004", 20u);
            ysf_bytes_to_bits(rem, 20u, csd3);
            fill_bits_lcg(&voice2[0][0], 2u * 88u, 2501u);
            fill_bits_lcg(&fec2[0][0], 2u * 56u, 2502u);
            sexpect = sf;
            sexpect.fi = YSF_FI_COMM;
            sexpect.dt = YSF_DT_VOICE_FR;
            sexpect.fn = 0;
            sexpect.ft = 1;
            memset(frame, 0xAA, sizeof(frame));
            CHECK(ysf_frame_build_cc_voice_fr_subhdr(frame, &sf, csd3,
                                                    voice2, fec2) == YSF_OK);
            memset(&fr, 0, sizeof(fr));
            CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_OK);
            CHECK(fr.kind == YSF_FRAME_CC_VOICE_FR_SUBHDR);
            CHECK(fields_equal(&fr.fich.fields, &sexpect));
            CHECK(fr.dch_units == 1u && fr.dch_ok[0] == 1u);
            CHECK(bits_equal(fr.dch_data[0], csd3, 160u));
            CHECK(fr.cs.valid_mask == YSF_CSD_MASK_CSD3);
            CHECK(memcmp(fr.cs.rem[0], "C0001", 5u) == 0);
            CHECK(memcmp(fr.cs.rem[3], "C0004", 5u) == 0);
            CHECK(fr.voice_blocks == 2u);
            for (i = 0; i < 72u; i++) {
                CHECK(fr.payload[360u + i] == 0u);
            }
            for (b = 0; b < 2u; b++) {
                memcpy(ref_vch, voice2[b], 88u);
                memcpy(ref_vch + 88u, fec2[b], 56u);
                CHECK(bits_equal(fr.voice_fullrate[b], voice2[b], 88u));
                CHECK(bits_equal(fr.voice_vch[b], ref_vch, 144u));
            }
            ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits);
            memset(&fr, 0, sizeof(fr));
            CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &fr) == YSF_OK);
            CHECK(fr.kind == YSF_FRAME_CC_VOICE_FR_SUBHDR);
            CHECK(bits_equal(fr.voice_fullrate[1], voice2[1], 88u));

            CHECK(ysf_frame_build_cc_voice_fr_subhdr(NULL, &sf, csd3,
                                                    voice2, fec2) == YSF_ERR_ARG);
            CHECK(ysf_frame_build_cc_voice_fr_subhdr(frame, NULL, csd3,
                                                    voice2, fec2) == YSF_ERR_ARG);
            CHECK(ysf_frame_build_cc_voice_fr_subhdr(frame, &sf, NULL,
                                                    voice2, fec2) == YSF_ERR_ARG);
            CHECK(ysf_frame_build_cc_voice_fr_subhdr(frame, &sf, csd3,
                                                    NULL, fec2) == YSF_ERR_ARG);
            CHECK(ysf_frame_build_cc_voice_fr_subhdr(frame, &sf, csd3,
                                                    voice2, NULL) == YSF_ERR_ARG);
        }
    }

    /* Parser-side rejection on a built frame still applies unchanged. */
    {
        ysf_fich_fields_t f = make_fields(YSF_FI_HEADER, YSF_DT_VD_TYPE1, 0, 2);
        ysf_callsigns_t cs;
        memset(&cs, 0, sizeof(cs));
        ascii_field("W1AW", cs.dest, 10u);
        ascii_field("K2ABC", cs.src, 10u);
        ascii_field("", cs.downlink, 10u);
        ascii_field("", cs.uplink, 10u);
        CHECK(ysf_frame_build_hc(frame, &f, &cs) == YSF_OK);
        frame[0] ^= 1u;
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_ERR_SYNC);
        CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS - 1u, &fr) == YSF_ERR_ARG);
    }
}

static void test_frame_rejections_and_errors(void)
{
    uint8_t frame[YSF_FRAME_BITS], good[YSF_FRAME_BITS];
    uint8_t d1[160], d2[160];
    uint8_t info[32], bad_fich[YSF_FICH_BITS];
    ysf_fich_fields_t f = make_fields(YSF_FI_HEADER, YSF_DT_VD_TYPE1, 0, 2);
    ysf_frame_t fr;
    ysf_status_t st;
    uint8_t dest[10], src[10];

    ascii_field("W1AW", dest, 10u);
    ascii_field("K2ABC", src, 10u);
    ysf_bytes_to_bits(dest, 10u, d1);
    ysf_bytes_to_bits(src, 10u, d1 + 80u);
    memset(d2, 0, sizeof(d2));
    /* space-filled CSD2 */
    {
        uint8_t sp[10];
        ascii_field("", sp, 10u);
        ysf_bytes_to_bits(sp, 10u, d2);
        ysf_bytes_to_bits(sp, 10u, d2 + 80u);
    }
    build_dual_frame(good, &f, d1, d2);
    CHECK(ysf_frame_parse(good, YSF_FRAME_BITS, &fr) == YSF_OK);

    /* Wrong sync: single bit error anywhere in FS. */
    memcpy(frame, good, YSF_FRAME_BITS);
    frame[0] ^= 1u;
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_ERR_SYNC);
    memcpy(frame, good, YSF_FRAME_BITS);
    frame[YSF_FS_BITS - 1u] ^= 1u;
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_ERR_SYNC);

    /* All-zero frame: no sync. */
    memset(frame, 0, YSF_FRAME_BITS);
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_ERR_SYNC);

    /* Valid FS, all-zero FICH: CRC rejected. */
    ysf_fs_to_bits(frame);
    memset(frame + YSF_FS_BITS, 0, YSF_FICH_BITS);
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_ERR_FICH_CRC);
    CHECK(fr.fich.crc_ok == 0u);

    /* Valid FS, FICH with uncorrectable Golay word. */
    memcpy(frame, good, YSF_FRAME_BITS);
    ysf_fich_fields_pack(&f, info);
    fich_encode_bad_golay(info, bad_fich);
    memcpy(frame + YSF_FS_BITS, bad_fich, YSF_FICH_BITS);
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_ERR_UNCORRECTABLE);
    CHECK(fr.fich.golay_ok == 0u);

    /* Valid FS, FICH with bad CRC (Golay chain intact). */
    memcpy(frame, good, YSF_FRAME_BITS);
    fich_encode_custom_crc(info, (uint16_t)(ysf_crc16_bits(info, 32u) ^ 0x4000u), bad_fich);
    memcpy(frame + YSF_FS_BITS, bad_fich, YSF_FICH_BITS);
    CHECK(ysf_frame_parse(frame, YSF_FRAME_BITS, &fr) == YSF_ERR_FICH_CRC);
    CHECK(fr.fich.crc_ok == 0u && fr.fich.golay_ok == 1u);

    /* Correctable errors in FICH and both DCH units still parse. */
    memcpy(frame, good, YSF_FRAME_BITS);
    frame[YSF_FS_BITS + 23u] ^= 1u;          /* FICH */
    frame[PAYLOAD_OFF + 5u] ^= 1u;           /* DCH-1 coded unit */
    frame[PAYLOAD_OFF + 72u + 11u] ^= 1u;    /* DCH-2 coded unit */
    memset(&fr, 0, sizeof(fr));
    st = ysf_frame_parse(frame, YSF_FRAME_BITS, &fr);
    CHECK(st == YSF_OK);
    CHECK(fr.kind == YSF_FRAME_HC);
    CHECK(fr.fich.conv_metric == 1u);
    CHECK(fr.dch_ok[0] == 1u && fr.dch_ok[1] == 1u);
    CHECK(memcmp(fr.cs.dest, dest, 10u) == 0);
    CHECK(memcmp(fr.cs.src, src, 10u) == 0);

    /* FI=11 Test Channel: FICH valid, payload unsupported/opaque. */
    {
        ysf_fich_fields_t tf = make_fields(YSF_FI_TEST, 0, 0, 0);
        frame_base(frame, &tf);
        memset(&fr, 0, sizeof(fr));
        st = ysf_frame_parse(frame, YSF_FRAME_BITS, &fr);
        CHECK(st == YSF_OK);
        CHECK(fr.kind == YSF_FRAME_UNKNOWN);
        CHECK(fr.fich.fields.fi == YSF_FI_TEST);
        CHECK(fr.dch_units == 0u && fr.voice_blocks == 0u);
    }

    /* Argument validation. */
    CHECK(ysf_frame_parse(NULL, YSF_FRAME_BITS, &fr) == YSF_ERR_ARG);
    CHECK(ysf_frame_parse(good, YSF_FRAME_BITS, NULL) == YSF_ERR_ARG);
    CHECK(ysf_frame_parse(good, YSF_FRAME_BITS - 1u, &fr) == YSF_ERR_ARG);
    CHECK(ysf_frame_parse(good, 0u, &fr) == YSF_ERR_ARG);
    {
        uint8_t dibits[YSF_FRAME_SYMBOLS];
        ysf_bits_to_dibits(good, YSF_FRAME_SYMBOLS, dibits);
        CHECK(ysf_frame_parse_dibits(NULL, YSF_FRAME_SYMBOLS, &fr) == YSF_ERR_ARG);
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, NULL) == YSF_ERR_ARG);
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS - 1u, &fr) == YSF_ERR_ARG);
        dibits[0] ^= 1u;
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &fr) == YSF_ERR_SYNC);
    }
}

/* ------------------------------------------------------------------------- */
/* main                                                                       */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    void (*fn)(void);
} test_case_t;

int main(void)
{
    static const test_case_t tests[] = {
        {"constants and packing", test_constants_and_packing},
        {"CRC and Golay", test_crc_and_golay},
        {"convolutional/Viterbi", test_conv_viterbi},
        {"whitening and interleave", test_whitening_and_interleave},
        {"FICH", test_fich},
        {"DCH units", test_dch_units},
        {"type-2 voice protection", test_type2_voice},
        {"HC/TC frames", test_header_and_terminator_frames},
        {"type-1 CC frames", test_type1_frames},
        {"type-2 CC frames", test_type2_frames},
        {"Data FR frames", test_data_fr_frames},
        {"Voice FR frames", test_voice_fr_frames},
        {"TX frame builders", test_tx_frame_builders},
        {"rejections and errors", test_frame_rejections_and_errors}
    };
    size_t i;
    clock_t t0 = clock();

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        unsigned before = g_failures;
        tests[i].fn();
        printf("[%s] %s\n", g_failures == before ? "PASS" : "FAIL", tests[i].name);
    }

    {
        double elapsed_ms = 1000.0 * (double)(clock() - t0) / (double)CLOCKS_PER_SEC;
        printf("ysf tests: %u checks, %u failures (%.1f ms)\n",
               g_checks, g_failures, elapsed_ms);
        if (g_failures != 0u) {
            return 1;
        }
        if (elapsed_ms > 2000.0) {
            /* Hard performance guard from the task: runtime must stay < 2 s. */
            fprintf(stderr, "ysf tests: runtime %.1f ms exceeds 2000 ms\n", elapsed_ms);
            return 1;
        }
    }
    return 0;
}

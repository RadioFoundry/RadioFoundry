/* SPDX-License-Identifier: MIT */
/*
 * ysf_voice_loop.c - Host-only YSF DN payload round-trip using core/ysf.
 *
 * Builds a synthetic System Fusion DN transmission with the in-tree MIT
 * clean-room TX frame builders (HC + V/D type 1 and type 2 voice frames + TC),
 * converts each 960-bit frame to 480 hard-decision dibits, and parses it back
 * through the public RX parser.  Voice payloads are synthetic opaque 49-bit
 * AMBE+2 half-rate bit vectors: there is no vocoder or DVSI code here.
 * Real YSF voice remains opaque pending an HF6853 vocoder tap or a licensed
 * external vocoder module.
 */
#include "ysf.h"

#include <stdio.h>
#include <string.h>

#define PAYLOAD_OFFSET (YSF_FS_BITS + YSF_FICH_BITS) /* 240 */
#define WIDE_FRAMES    6u /* HC + 4 type-1 voice + TC */
#define NARROW_FRAMES  4u /* HC + 2 type-2 voice + TC */

static unsigned g_checks;
static unsigned g_failures;
static unsigned g_frames_built;
static unsigned g_frames_parsed;
static const char *g_section;
static unsigned g_section_checks;
static unsigned g_section_failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_failures++;                                                    \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)
#define CHECK_ARG(expr) CHECK((expr) == YSF_ERR_ARG)

/* Section accounting and small bit/field helpers. */

static void section_begin(const char *name)
{
    g_section = name;
    g_section_checks = g_checks;
    g_section_failures = g_failures;
    printf("\n== %s ==\n", name);
}

static void section_end(void)
{
    printf("-- %s: %u checks, %u failures\n", g_section,
           g_checks - g_section_checks, g_failures - g_section_failures);
}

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

static int fields_equal(const ysf_fich_fields_t *a, const ysf_fich_fields_t *b)
{
    return a->fi == b->fi && a->cs == b->cs && a->cm == b->cm &&
           a->bn == b->bn && a->bt == b->bt && a->fn == b->fn &&
           a->ft == b->ft && a->rsv == b->rsv && a->dev == b->dev &&
           a->mr == b->mr && a->voip == b->voip && a->dt == b->dt &&
           a->sql == b->sql && a->sc == b->sc;
}

static uint32_t fnv1a_bits(const uint8_t *bits, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (uint32_t)(bits[i] & 1u);
        h *= 16777619u;
    }
    return h;
}

static void fill_lcg_bits(uint8_t *bits, size_t n, unsigned seed)
{
    uint32_t s = (uint32_t)seed * 2654435761u + 0x9E3779B9u;
    size_t i;
    for (i = 0; i < n; i++) {
        s = s * 1664525u + 1013904223u;
        bits[i] = (uint8_t)((s >> 31) & 1u);
    }
}

static void fill_voice49(uint8_t voice[YSF_HALFRATE_VOICE_BITS], unsigned seed)
{ fill_lcg_bits(voice, YSF_HALFRATE_VOICE_BITS, seed); }

static void put_padded(uint8_t *field, size_t len, const char *s)
{
    size_t n = strlen(s);
    memset(field, ' ', len);
    memcpy(field, s, n > len ? len : n);
}
#define put_call(field, s) put_padded((field), YSF_CSD_CALL_BYTES, (s))
#define put_rem(field, s)  put_padded((field), YSF_CSD_REM_BYTES, (s))

static int field_is(const uint8_t *raw, size_t len, const char *expect)
{
    char buf[YSF_CSD_CALL_BYTES + 1];
    ysf_field_to_cstr(raw, len, buf);
    return strcmp(buf, expect) == 0;
}

static void dch160_two_calls(uint8_t dch[YSF_DCH360_DATA_BITS],
                             const char *a, const char *b)
{
    uint8_t bytes[20];
    put_call(bytes, a);
    put_call(bytes + 10, b);
    ysf_bytes_to_bits(bytes, 20, dch);
}

static void dch160_four_rem(uint8_t dch[YSF_DCH360_DATA_BITS],
                            const char *r1, const char *r2,
                            const char *r3, const char *r4)
{
    uint8_t bytes[20];
    put_rem(bytes, r1);
    put_rem(bytes + 5, r2);
    put_rem(bytes + 10, r3);
    put_rem(bytes + 15, r4);
    ysf_bytes_to_bits(bytes, 20, dch);
}

static void dch160_text(uint8_t dch[YSF_DCH360_DATA_BITS], const char *text)
{ uint8_t bytes[20]; put_call(bytes, text); ysf_bytes_to_bits(bytes, 20, dch); }

static void dch200_call(uint8_t dch[YSF_DCH200_DATA_BITS], const char *call)
{
    uint8_t bytes[10];
    put_call(bytes, call);
    ysf_bytes_to_bits(bytes, 10, dch);
}

static void set_stream_callsigns(ysf_callsigns_t *cs)
{
    memset(cs, 0, sizeof(*cs));
    cs->valid_mask = (uint8_t)(YSF_CSD_MASK_CSD1 | YSF_CSD_MASK_CSD2 |
                               YSF_CSD_MASK_CSD3);
    put_call(cs->dest, "ALL");
    put_call(cs->src, "W1AW");
    put_call(cs->downlink, "K1ABC");
    put_call(cs->uplink, "N0CALL");
    put_rem(cs->rem[0], "R1");
    put_rem(cs->rem[1], "R2");
    put_rem(cs->rem[2], "R3");
    put_rem(cs->rem[3], "R4");
}

static void base_fields(ysf_fich_fields_t *f, uint8_t dev)
{
    memset(f, 0, sizeof(*f));
    f->cs = YSF_CS_ASSIGN_123;
    f->bt = 1;
    f->dev = dev;
}

static void print_frame_line(unsigned idx, const ysf_frame_t *fr)
{
    char extra[8] = "";
    if (fr->dch_units > 1u) {
        snprintf(extra, sizeof(extra), ",%u", fr->dch_ok[1]);
    }
    printf("  frame %u: kind=%-14s FI=%u DT=%u DEV=%s FN=%u/%u "
           "dch_units=%u dch_ok=[%u%s] voice_blocks=%u\n",
           idx, ysf_frame_kind_str(fr->kind), fr->fich.fields.fi,
           fr->fich.fields.dt, fr->fich.fields.dev ? "narrow(1)" : "wide(0)",
           fr->fich.fields.fn, fr->fich.fields.ft, fr->dch_units,
           fr->dch_ok[0], extra, fr->voice_blocks);
}

static void check_distinct_voice(const uint8_t *voices, unsigned nframes)
{
    unsigned f, b, f2, b2;
    for (f = 0; f < nframes; f++) {
        for (b = 0; b < YSF_MAX_VOICE_BLOCKS; b++) {
            for (f2 = 0; f2 <= f; f2++) {
                unsigned bmax = (f2 == f) ? b : YSF_MAX_VOICE_BLOCKS;
                for (b2 = 0; b2 < bmax; b2++) {
                    CHECK(!bits_equal(voices + (f * 5u + b) * 49u,
                                      voices + (f2 * 5u + b2) * 49u, 49u));
                }
            }
        }
    }
}

static void check_hc_tc_cs(const ysf_frame_t *p, const ysf_callsigns_t *want,
                           const char *d, const char *s,
                           const char *dl, const char *ul)
{
    CHECK(p->dch_units == 2u);
    CHECK(p->dch_data_bits == 160u);
    CHECK(p->dch_ok[0] == 1u && p->dch_ok[1] == 1u);
    CHECK(p->voice_blocks == 0u);
    CHECK(p->cs.valid_mask == (YSF_CSD_MASK_CSD1 | YSF_CSD_MASK_CSD2));
    CHECK(memcmp(p->cs.dest, want->dest, YSF_CSD_CALL_BYTES) == 0);
    CHECK(memcmp(p->cs.src, want->src, YSF_CSD_CALL_BYTES) == 0);
    CHECK(memcmp(p->cs.downlink, want->downlink, YSF_CSD_CALL_BYTES) == 0);
    CHECK(memcmp(p->cs.uplink, want->uplink, YSF_CSD_CALL_BYTES) == 0);
    CHECK(field_is(p->cs.dest, YSF_CSD_CALL_BYTES, d));
    CHECK(field_is(p->cs.src, YSF_CSD_CALL_BYTES, s));
    CHECK(field_is(p->cs.downlink, YSF_CSD_CALL_BYTES, dl));
    CHECK(field_is(p->cs.uplink, YSF_CSD_CALL_BYTES, ul));
}

/* FICH/DCH negative-path helpers using only public primitives. */

static void fich_wrap_golay96(const uint8_t golay96[96], uint8_t out[200])
{
    uint8_t conv_in[YSF_FICH_CONV_INPUT_BITS];
    uint8_t coded[YSF_FICH_BITS];
    uint8_t din[YSF_FICH_DIBITS], dout[YSF_FICH_DIBITS];
    memcpy(conv_in, golay96, 96u);
    conv_in[96] = conv_in[97] = conv_in[98] = conv_in[99] = 0;
    ysf_conv_encode(conv_in, YSF_FICH_CONV_INPUT_BITS, coded);
    ysf_bits_to_dibits(coded, YSF_FICH_DIBITS, din);
    ysf_interleave(din, dout, 20u, 5u);
    ysf_dibits_to_bits(dout, YSF_FICH_DIBITS, out);
}

static void fich_encode_variant(const uint8_t info[YSF_FICH_INFO_BITS],
                                uint16_t crc_xor, int break_golay,
                                uint8_t out[YSF_FICH_BITS])
{
    uint8_t raw[48], golay[96];
    uint16_t crc = (uint16_t)(ysf_crc16_bits(info, YSF_FICH_INFO_BITS) ^ crc_xor);
    size_t i, g;
    memcpy(raw, info, YSF_FICH_INFO_BITS);
    for (i = 0; i < 16u; i++) {
        raw[32u + i] = (uint8_t)((crc >> (15u - i)) & 1u);
    }
    for (g = 0; g < 4u; g++) {
        ysf_golay24_encode(raw + 12u * g, golay + 24u * g);
    }
    if (break_golay) {
        golay[0] ^= 1u;
        golay[3] ^= 1u;
        golay[7] ^= 1u;
        golay[12] ^= 1u;
    }
    fich_wrap_golay96(golay, out);
}

static void dch360_encode_bad_crc(const uint8_t data[YSF_DCH360_DATA_BITS],
                                  uint8_t out[YSF_DCH360_CODED_BITS])
{
    uint8_t conv_in[180];
    uint8_t coded[YSF_DCH360_CODED_BITS];
    uint8_t din[YSF_DCH360_DIBITS], dout[YSF_DCH360_DIBITS];
    uint16_t crc;
    size_t i;
    memcpy(conv_in, data, 160u);
    ysf_whiten_bits(conv_in, 160u);
    crc = (uint16_t)(ysf_crc16_bits(conv_in, 160u) ^ 0x0001u);
    for (i = 0; i < 16u; i++) {
        conv_in[160u + i] = (uint8_t)((crc >> (15u - i)) & 1u);
    }
    for (i = 0; i < 4u; i++) {
        conv_in[176u + i] = 0;
    }
    ysf_conv_encode(conv_in, 180u, coded);
    ysf_bits_to_dibits(coded, YSF_DCH360_DIBITS, din);
    ysf_interleave(din, dout, 20u, 9u);
    ysf_dibits_to_bits(dout, YSF_DCH360_DIBITS, out);
}

/* 1. Wide stream: HC + 4 V/D type-1 DN voice frames + TC. */

static void test_wide_type1_stream(void)
{
    static uint8_t frames[WIDE_FRAMES][YSF_FRAME_BITS];
    static uint8_t exp_voice[4][YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_VOICE_BITS];
    static uint8_t exp_fec[4][YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_FEC_BITS];
    static uint8_t exp_dch[4][YSF_DCH360_DATA_BITS];
    ysf_fich_fields_t exp_fields[WIDE_FRAMES];
    ysf_callsigns_t cs;
    unsigned f, b, i;

    section_begin("Wide (DEV=0) V/D type 1 DN stream: HC + 4 voice + TC");
    set_stream_callsigns(&cs);

    /* Header: deliberately pass the wrong FI to check builder forcing. */
    {
        ysf_fich_fields_t hf;
        base_fields(&hf, 0);
        hf.fi = YSF_FI_TEST;
        hf.dt = YSF_DT_VD_TYPE1;
        hf.sql = 1;
        exp_fields[0] = hf;
        exp_fields[0].fi = YSF_FI_HEADER;
        CHECK(ysf_frame_build_hc(frames[0], &hf, &cs) == YSF_OK);
    }
    g_frames_built++;

    /* Four V/D type-1 DN voice frames, each with 5 distinct 49-bit payloads. */
    for (f = 0; f < 4u; f++) {
        ysf_fich_fields_t vf;
        base_fields(&vf, 0);
        vf.fi = YSF_FI_TEST;      /* builder must force COMM */
        vf.dt = YSF_DT_VOICE_FR;  /* builder must force V/D type 1 */
        vf.fn = (uint8_t)f;
        vf.ft = 4;
        vf.voip = (uint8_t)(f & 1u);
        vf.sql = (uint8_t)(f & 1u);
        vf.sc = (uint8_t)(12u + f);
        exp_fields[1u + f] = vf;
        exp_fields[1u + f].fi = YSF_FI_COMM;
        exp_fields[1u + f].dt = YSF_DT_VD_TYPE1;

        if (f == 0u) {
            dch160_two_calls(exp_dch[f], "ALL", "W1AW");
        } else if (f == 1u) {
            dch160_two_calls(exp_dch[f], "K1ABC", "N0CALL");
        } else if (f == 2u) {
            dch160_four_rem(exp_dch[f], "R1", "R2", "R3", "R4");
        } else {
            dch160_text(exp_dch[f], "YSF E2E DCH DATA");
        }
        for (b = 0; b < YSF_MAX_VOICE_BLOCKS; b++) {
            fill_voice49(exp_voice[f][b], 1000u + f * 16u + b);
            fill_lcg_bits(exp_fec[f][b], YSF_HALFRATE_FEC_BITS,
                          5000u + f * 16u + b);
        }
        CHECK(ysf_frame_build_cc_type1(frames[1u + f], &vf, exp_dch[f],
                                       exp_voice[f], exp_fec[f]) == YSF_OK);
        g_frames_built++;
    }

    /* Terminator. */
    {
        ysf_fich_fields_t tf;
        base_fields(&tf, 0);
        tf.fi = YSF_FI_HEADER; /* builder must force TERMINATOR */
        tf.dt = YSF_DT_VD_TYPE1;
        tf.fn = 4;
        tf.ft = 4;
        tf.sql = 1;
        exp_fields[WIDE_FRAMES - 1u] = tf;
        exp_fields[WIDE_FRAMES - 1u].fi = YSF_FI_TERMINATOR;
        CHECK(ysf_frame_build_tc(frames[WIDE_FRAMES - 1u], &tf, &cs) ==
              YSF_OK);
    }
    g_frames_built++;

    /* All 20 voice payloads plus the block set must be distinct. */
    check_distinct_voice(&exp_voice[0][0][0], 4u);
    printf("  generated %u frames, 20 distinct 49-bit opaque voice payloads\n",
           WIDE_FRAMES);

    for (i = 0; i < WIDE_FRAMES; i++) {
        ysf_frame_t parsed, parsed_bits;
        uint8_t dibits[YSF_FRAME_SYMBOLS];
        ysf_frame_kind_t want_kind = (i == 0u) ? YSF_FRAME_HC :
                                     (i == WIDE_FRAMES - 1u) ? YSF_FRAME_TC :
                                     YSF_FRAME_CC_TYPE1;

        ysf_bits_to_dibits(frames[i], YSF_FRAME_SYMBOLS, dibits);
        CHECK(ysf_frame_parse(frames[i], YSF_FRAME_BITS, &parsed_bits) ==
              YSF_OK);
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &parsed) ==
              YSF_OK);
        g_frames_parsed++;
        CHECK(parsed.kind == want_kind);
        CHECK(parsed_bits.kind == want_kind);
        CHECK(fields_equal(&parsed.fich.fields, &exp_fields[i]));
        CHECK(parsed.fich.crc_ok == 1u && parsed.fich.golay_ok == 1u &&
              parsed.fich.golay_errors == 0u && parsed.fich.conv_metric == 0u);
        CHECK(parsed.fich.crc_rx == parsed.fich.crc_calc);
        CHECK(parsed.fich.fields.dev == 0u);
        CHECK(bits_equal(parsed.payload, frames[i] + PAYLOAD_OFFSET,
                         YSF_PAYLOAD_BITS));
        print_frame_line(i + 1u, &parsed);

        if (i == 0u) {
            check_hc_tc_cs(&parsed, &cs, "ALL", "W1AW", "K1ABC", "N0CALL");
            printf("    HC callsigns: dest=ALL src=W1AW downlink=K1ABC "
                   "uplink=N0CALL\n");
        } else if (i == WIDE_FRAMES - 1u) {
            check_hc_tc_cs(&parsed, &cs, "ALL", "W1AW", "K1ABC", "N0CALL");
        } else {
            f = i - 1u;
            CHECK(parsed.dch_units == 1u);
            CHECK(parsed.dch_data_bits == 160u);
            CHECK(parsed.dch_ok[0] == 1u);
            CHECK(bits_equal(parsed.dch_data[0], exp_dch[f],
                             YSF_DCH360_DATA_BITS));
            CHECK(parsed.voice_blocks == YSF_MAX_VOICE_BLOCKS);
            printf("    VCH49 hashes:\n");
            for (b = 0; b < YSF_MAX_VOICE_BLOCKS; b++) {
                CHECK(parsed.voice_ok[b] == 1u);
                CHECK(bits_equal(parsed.voice_halfrate[b], exp_voice[f][b],
                                 YSF_HALFRATE_VOICE_BITS));
                CHECK(bits_equal(parsed.voice_vch[b], exp_voice[f][b],
                                 YSF_HALFRATE_VOICE_BITS));
                CHECK(bits_equal(parsed.voice_vch[b] +
                                 YSF_HALFRATE_VOICE_BITS,
                                 exp_fec[f][b], YSF_HALFRATE_FEC_BITS));
                printf("      block %u: %08X\n", b,
                       fnv1a_bits(parsed.voice_halfrate[b],
                                  YSF_HALFRATE_VOICE_BITS));
            }
            if (f == 0u) {
                CHECK(parsed.cs.valid_mask == YSF_CSD_MASK_CSD1);
                CHECK(field_is(parsed.cs.dest, YSF_CSD_CALL_BYTES, "ALL"));
                CHECK(field_is(parsed.cs.src, YSF_CSD_CALL_BYTES, "W1AW"));
            } else if (f == 1u) {
                CHECK(parsed.cs.valid_mask == YSF_CSD_MASK_CSD2);
                CHECK(field_is(parsed.cs.downlink, YSF_CSD_CALL_BYTES,
                               "K1ABC"));
                CHECK(field_is(parsed.cs.uplink, YSF_CSD_CALL_BYTES,
                               "N0CALL"));
            } else if (f == 2u) {
                CHECK(parsed.cs.valid_mask == YSF_CSD_MASK_CSD3);
                CHECK(field_is(parsed.cs.rem[0], YSF_CSD_REM_BYTES, "R1"));
                CHECK(field_is(parsed.cs.rem[1], YSF_CSD_REM_BYTES, "R2"));
                CHECK(field_is(parsed.cs.rem[2], YSF_CSD_REM_BYTES, "R3"));
                CHECK(field_is(parsed.cs.rem[3], YSF_CSD_REM_BYTES, "R4"));
            } else {
                CHECK(parsed.cs.valid_mask == 0u);
            }
        }
    }
    CHECK(g_frames_built == WIDE_FRAMES);
    CHECK(g_frames_parsed == WIDE_FRAMES);
    section_end();
}

/* 2. Narrow stream: radio-ID HC + 2 V/D type-2 DN voice frames + TC. */

static void test_narrow_type2_stream(void)
{
    static uint8_t frames[NARROW_FRAMES][YSF_FRAME_BITS];
    static uint8_t exp_voice[2][YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_VOICE_BITS];
    static uint8_t exp_vch[2][YSF_MAX_VOICE_BLOCKS][YSF_VCH_HALFRATE_BITS];
    static uint8_t exp_vech[2][YSF_MAX_VOICE_BLOCKS][YSF_VECH_TYPE2_BITS];
    static uint8_t exp_dch[2][YSF_DCH200_DATA_BITS];
    static const uint8_t radio_dest[YSF_CSD_CALL_BYTES] = {
        'D', 'S', 'T', '0', '1', 'S', 'R', 'C', '0', '2'
    };
    ysf_fich_fields_t exp_fields[NARROW_FRAMES];
    ysf_callsigns_t cs;
    unsigned f, b, i;

    section_begin("Narrow (DEV=1) V/D type 2 DN stream with radio-ID header");
    memset(&cs, 0, sizeof(cs));
    cs.valid_mask = (uint8_t)(YSF_CSD_MASK_CSD1 | YSF_CSD_MASK_CSD2 |
                              YSF_CSD_MASK_CSD3);
    memcpy(cs.dest, radio_dest, YSF_CSD_CALL_BYTES);
    put_call(cs.src, "W1AW");
    put_call(cs.downlink, "K1ABC");
    put_call(cs.uplink, "N0CALL");

    /* Header, Call Mode CM=01 (Radio ID): dest area = 5-byte dest + 5-byte src ID. */
    {
        ysf_fich_fields_t hf;
        base_fields(&hf, 1);
        hf.fi = YSF_FI_TEST;
        hf.cm = 1;
        hf.dt = YSF_DT_VD_TYPE1;
        hf.sql = 1;
        exp_fields[0] = hf;
        exp_fields[0].fi = YSF_FI_HEADER;
        CHECK(ysf_frame_build_hc(frames[0], &hf, &cs) == YSF_OK);
    }
    g_frames_built++;

    for (f = 0; f < 2u; f++) {
        ysf_fich_fields_t vf;
        base_fields(&vf, 1);
        vf.fi = YSF_FI_HEADER;     /* builder must force COMM */
        vf.dt = YSF_DT_VD_TYPE1;   /* builder must force V/D type 2 */
        vf.cm = 1;
        vf.fn = (uint8_t)f;
        vf.ft = 2;
        vf.voip = (uint8_t)f;
        vf.sql = 1;
        vf.sc = (uint8_t)(42u + f);
        exp_fields[1u + f] = vf;
        exp_fields[1u + f].fi = YSF_FI_COMM;
        exp_fields[1u + f].dt = YSF_DT_VD_TYPE2;

        dch200_call(exp_dch[f], f == 0u ? "ALL" : "W1AW");
        for (b = 0; b < YSF_MAX_VOICE_BLOCKS; b++) {
            fill_voice49(exp_voice[f][b], 3000u + f * 16u + b);
            ysf_voice_type2_encode(exp_voice[f][b], exp_vch[f][b],
                                   exp_vech[f][b]);
        }
        CHECK(ysf_frame_build_cc_type2(frames[1u + f], &vf, exp_dch[f],
                                       exp_voice[f]) == YSF_OK);
        g_frames_built++;
    }

    {
        ysf_fich_fields_t tf;
        base_fields(&tf, 1);
        tf.fi = YSF_FI_HEADER;
        tf.cm = 1;
        tf.dt = YSF_DT_VD_TYPE2;
        tf.fn = 2;
        tf.ft = 2;
        tf.sql = 1;
        exp_fields[NARROW_FRAMES - 1u] = tf;
        exp_fields[NARROW_FRAMES - 1u].fi = YSF_FI_TERMINATOR;
        CHECK(ysf_frame_build_tc(frames[NARROW_FRAMES - 1u], &tf, &cs) ==
              YSF_OK);
    }
    g_frames_built++;

    check_distinct_voice(&exp_voice[0][0][0], 2u);
    printf("  generated %u frames, 10 distinct 49-bit opaque voice payloads\n",
           NARROW_FRAMES);

    for (i = 0; i < NARROW_FRAMES; i++) {
        ysf_frame_t parsed;
        uint8_t dibits[YSF_FRAME_SYMBOLS];
        ysf_frame_kind_t want_kind = (i == 0u) ? YSF_FRAME_HC :
                                     (i == NARROW_FRAMES - 1u) ?
                                     YSF_FRAME_TC : YSF_FRAME_CC_TYPE2;

        ysf_bits_to_dibits(frames[i], YSF_FRAME_SYMBOLS, dibits);
        CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &parsed) ==
              YSF_OK);
        g_frames_parsed++;
        CHECK(parsed.kind == want_kind);
        CHECK(fields_equal(&parsed.fich.fields, &exp_fields[i]));
        CHECK(parsed.fich.crc_ok == 1u && parsed.fich.golay_ok == 1u &&
              parsed.fich.golay_errors == 0u && parsed.fich.conv_metric == 0u);
        CHECK(parsed.fich.fields.dev == 1u);
        CHECK(bits_equal(parsed.payload, frames[i] + PAYLOAD_OFFSET,
                         YSF_PAYLOAD_BITS));
        print_frame_line(i + 1u, &parsed);

        if (i == 0u) {
            CHECK(parsed.fich.fields.cm == 1u);
            check_hc_tc_cs(&parsed, &cs, "DST01SRC02", "W1AW", "K1ABC",
                           "N0CALL");
            CHECK(memcmp(parsed.cs.dest, radio_dest,
                         YSF_CSD_CALL_BYTES) == 0);
            printf("    Radio-ID header: dest area=DST01SRC02 "
                   "(dest ID=DST01 src ID=SRC02)\n");
        } else if (i == NARROW_FRAMES - 1u) {
            check_hc_tc_cs(&parsed, &cs, "DST01SRC02", "W1AW", "K1ABC",
                           "N0CALL");
        } else {
            f = i - 1u;
            CHECK(parsed.dch_units == 1u);
            CHECK(parsed.dch_data_bits == 80u);
            CHECK(parsed.dch_ok[0] == 1u);
            CHECK(bits_equal(parsed.dch_data[0], exp_dch[f],
                             YSF_DCH200_DATA_BITS));
            CHECK(parsed.voice_blocks == YSF_MAX_VOICE_BLOCKS);
            printf("    VCH72/VeCH32 hashes:\n");
            for (b = 0; b < YSF_MAX_VOICE_BLOCKS; b++) {
                CHECK(parsed.voice_ok[b] == 1u);
                CHECK(parsed.voice_mismatch[b] == 0u);
                CHECK(bits_equal(parsed.voice_halfrate[b], exp_voice[f][b],
                                 YSF_HALFRATE_VOICE_BITS));
                CHECK(bits_equal(parsed.voice_vch[b], exp_vch[f][b],
                                 YSF_VCH_HALFRATE_BITS));
                CHECK(bits_equal(parsed.voice_vech[b], exp_vech[f][b],
                                 YSF_VECH_TYPE2_BITS));
                printf("      block %u: VCH=%08X VeCH=%08X\n", b,
                       fnv1a_bits(parsed.voice_vch[b], YSF_VCH_HALFRATE_BITS),
                       fnv1a_bits(parsed.voice_vech[b], YSF_VECH_TYPE2_BITS));
            }
            if (f == 0u) {
                CHECK(parsed.cs.valid_mask == YSF_CSD_MASK_CSD1);
                CHECK(field_is(parsed.cs.dest, YSF_CSD_CALL_BYTES, "ALL"));
            } else {
                CHECK(parsed.cs.valid_mask == YSF_CSD_MASK_CSD1);
                CHECK(field_is(parsed.cs.src, YSF_CSD_CALL_BYTES, "W1AW"));
            }
        }
    }

    /* Fixed bit of type-2 voice block 0 is bit 31 of VeCH(32), air bit 143. */
    {
        uint8_t corrupt[YSF_FRAME_BITS];
        ysf_frame_t bad;
        memcpy(corrupt, frames[1], YSF_FRAME_BITS);
        /* Block layout is DCH(40) + VCH(72) + VeCH(32). */
        corrupt[PAYLOAD_OFFSET + 0u * 144u + 40u + YSF_VCH_HALFRATE_BITS +
                YSF_VECH_TYPE2_BITS - 1u] ^= 1u;
        CHECK(ysf_frame_parse(corrupt, YSF_FRAME_BITS, &bad) == YSF_OK);
        CHECK(bad.kind == YSF_FRAME_CC_TYPE2);
        CHECK(bad.dch_ok[0] == 1u);
        CHECK(bad.voice_ok[0] == 0u);
        CHECK(bad.voice_mismatch[0] == 0u);
        for (b = 1u; b < YSF_MAX_VOICE_BLOCKS; b++) {
            CHECK(bad.voice_ok[b] == 1u);
        }
        CHECK(bits_equal(bad.voice_halfrate[0], exp_voice[0][0],
                         YSF_HALFRATE_VOICE_BITS));
        printf("  fixed-bit corruption: frame accepted, voice_ok[0]=0 "
               "(best-effort 49 bits preserved)\n");
    }
    section_end();
}

/* 3. Direct type-2 VCH/VeCH protection behaviour. */

static void test_type2_voice_protection(void)
{
    uint8_t voice[YSF_HALFRATE_VOICE_BITS], dec[YSF_HALFRATE_VOICE_BITS];
    uint8_t vch[YSF_VCH_HALFRATE_BITS], vech[YSF_VECH_TYPE2_BITS];
    uint8_t mismatch = 0xFFu;

    section_begin("Type-2 VCH(72)+VeCH(32) protection: round-trip and errors");
    fill_voice49(voice, 4242u);
    ysf_voice_type2_encode(voice, vch, vech);
    CHECK(ysf_voice_type2_decode(vch, vech, dec, &mismatch) == YSF_OK &&
          mismatch == 0u);
    CHECK(bits_equal(dec, voice, YSF_HALFRATE_VOICE_BITS));
    CHECK(ysf_voice_type2_decode(vch, vech, dec, NULL) == YSF_OK);
    /* Flip one triplicated bit: mismatch=1, majority still recovers voice. */
    vch[0] ^= 1u;
    mismatch = 0xFFu;
    CHECK(ysf_voice_type2_decode(vch, vech, dec, &mismatch) == YSF_OK &&
          mismatch == 1u);
    CHECK(bits_equal(dec, voice, YSF_HALFRATE_VOICE_BITS));
    vch[0] ^= 1u;
    /* Flip the fixed zero tail bit: YSF_ERR_FIXED_BIT, voice bits intact. */
    vech[YSF_VECH_TYPE2_BITS - 1u] ^= 1u;
    mismatch = 0xFFu;
    CHECK(ysf_voice_type2_decode(vch, vech, dec, &mismatch) ==
          YSF_ERR_FIXED_BIT && mismatch == 0u);
    CHECK(bits_equal(dec, voice, YSF_HALFRATE_VOICE_BITS));
    CHECK(ysf_voice_type2_decode(NULL, vech, dec, &mismatch) == YSF_ERR_ARG);
    CHECK(ysf_voice_type2_decode(vch, NULL, dec, &mismatch) == YSF_ERR_ARG);
    CHECK(ysf_voice_type2_decode(vch, vech, NULL, &mismatch) == YSF_ERR_ARG);
    printf("  encode/decode OK, triplet-error corrected (mismatch=1), fixed-bit rejected\n");
    section_end();
}

/* 4. Builder/parser argument guards and engine rejection paths. */

static void test_guards_and_rejections(void)
{
    static uint8_t frame[YSF_FRAME_BITS];
    static uint8_t bad[YSF_FRAME_BITS];
    static uint8_t dibits[YSF_FRAME_SYMBOLS];
    ysf_fich_fields_t f;
    ysf_callsigns_t cs;
    ysf_frame_t parsed;
    uint8_t dch360[YSF_DCH360_DATA_BITS] = {0}, dch200[YSF_DCH200_DATA_BITS] = {0};
    uint8_t v49[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_VOICE_BITS] = {{0}};
    uint8_t fec23[YSF_MAX_VOICE_BLOCKS][YSF_HALFRATE_FEC_BITS] = {{0}};
    uint8_t v88[YSF_MAX_VOICE_BLOCKS][YSF_FULLRATE_VOICE_BITS] = {{0}};
    uint8_t fec56[YSF_MAX_VOICE_BLOCKS][YSF_FULLRATE_FEC_BITS] = {{0}};
    uint8_t v88_2[2][YSF_FULLRATE_VOICE_BITS] = {{0}};
    uint8_t fec56_2[2][YSF_FULLRATE_FEC_BITS] = {{0}};
    uint8_t info[YSF_FICH_INFO_BITS], bad_fich[YSF_FICH_BITS];
    unsigned i;
    size_t k;

    section_begin("Guards, metadata forcing and rejection paths");
    base_fields(&f, 0);
    f.fi = YSF_FI_HEADER;
    set_stream_callsigns(&cs);
    CHECK(ysf_frame_build_hc(frame, &f, &cs) == YSF_OK);

    /* Builder NULL guards. */
    CHECK_ARG(ysf_frame_build_hc(NULL, &f, &cs));
    CHECK_ARG(ysf_frame_build_hc(frame, NULL, &cs));
    CHECK_ARG(ysf_frame_build_hc(frame, &f, NULL));
    CHECK_ARG(ysf_frame_build_tc(NULL, &f, &cs));
    CHECK_ARG(ysf_frame_build_tc(frame, NULL, &cs));
    CHECK_ARG(ysf_frame_build_tc(frame, &f, NULL));
    CHECK_ARG(ysf_frame_build_cc_type1(NULL, &f, dch360, v49, fec23));
    CHECK_ARG(ysf_frame_build_cc_type1(frame, NULL, dch360, v49, fec23));
    CHECK_ARG(ysf_frame_build_cc_type1(frame, &f, NULL, v49, fec23));
    CHECK_ARG(ysf_frame_build_cc_type1(frame, &f, dch360, NULL, fec23));
    CHECK_ARG(ysf_frame_build_cc_type1(frame, &f, dch360, v49, NULL));
    CHECK_ARG(ysf_frame_build_cc_type2(NULL, &f, dch200, v49));
    CHECK_ARG(ysf_frame_build_cc_type2(frame, NULL, dch200, v49));
    CHECK_ARG(ysf_frame_build_cc_type2(frame, &f, NULL, v49));
    CHECK_ARG(ysf_frame_build_cc_type2(frame, &f, dch200, NULL));
    CHECK_ARG(ysf_frame_build_cc_data_fr(NULL, &f, dch360, dch360));
    CHECK_ARG(ysf_frame_build_cc_data_fr(frame, NULL, dch360, dch360));
    CHECK_ARG(ysf_frame_build_cc_data_fr(frame, &f, NULL, dch360));
    CHECK_ARG(ysf_frame_build_cc_data_fr(frame, &f, dch360, NULL));
    CHECK_ARG(ysf_frame_build_cc_voice_fr(NULL, &f, v88, fec56));
    CHECK_ARG(ysf_frame_build_cc_voice_fr(frame, NULL, v88, fec56));
    CHECK_ARG(ysf_frame_build_cc_voice_fr(frame, &f, NULL, fec56));
    CHECK_ARG(ysf_frame_build_cc_voice_fr(frame, &f, v88, NULL));
    CHECK_ARG(ysf_frame_build_cc_voice_fr_subhdr(NULL, &f, dch360, v88_2, fec56_2));
    CHECK_ARG(ysf_frame_build_cc_voice_fr_subhdr(frame, NULL, dch360, v88_2, fec56_2));
    CHECK_ARG(ysf_frame_build_cc_voice_fr_subhdr(frame, &f, NULL, v88_2, fec56_2));
    CHECK_ARG(ysf_frame_build_cc_voice_fr_subhdr(frame, &f, dch360, NULL, fec56_2));
    CHECK_ARG(ysf_frame_build_cc_voice_fr_subhdr(frame, &f, dch360, v88_2, NULL));

    /* Voice FR builder rejects FN=0/FT=1 (parser calls that the CC0 sub-header). */
    f.fn = 0;
    f.ft = 1;
    CHECK_ARG(ysf_frame_build_cc_voice_fr(frame, &f, v88, fec56));
    f.fi = YSF_FI_HEADER;
    f.ft = 0;
    CHECK(ysf_frame_build_hc(frame, &f, &cs) == YSF_OK);

    /* Parser argument and length guards. */
    CHECK_ARG(ysf_frame_parse(NULL, YSF_FRAME_BITS, &parsed));
    CHECK_ARG(ysf_frame_parse(frame, YSF_FRAME_BITS - 1u, &parsed));
    CHECK_ARG(ysf_frame_parse(frame, YSF_FRAME_BITS + 1u, &parsed));
    CHECK_ARG(ysf_frame_parse(frame, YSF_FRAME_BITS, NULL));
    ysf_bits_to_dibits(frame, YSF_FRAME_SYMBOLS, dibits);
    CHECK_ARG(ysf_frame_parse_dibits(NULL, YSF_FRAME_SYMBOLS, &parsed));
    CHECK_ARG(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS - 1u, &parsed));
    CHECK_ARG(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, NULL));
    CHECK(ysf_frame_parse_dibits(dibits, YSF_FRAME_SYMBOLS, &parsed) == YSF_OK);
    CHECK(parsed.kind == YSF_FRAME_HC);

    /* Wrong frame sync word -> YSF_ERR_SYNC. */
    memcpy(bad, frame, YSF_FRAME_BITS);
    bad[0] ^= 1u;
    CHECK(ysf_fs_bit_errors(bad) == 1u);
    CHECK(ysf_frame_parse(bad, YSF_FRAME_BITS, &parsed) == YSF_ERR_SYNC);
    memcpy(bad, frame, YSF_FRAME_BITS);
    bad[YSF_FS_BITS - 1u] ^= 1u;
    CHECK(ysf_frame_parse(bad, YSF_FRAME_BITS, &parsed) == YSF_ERR_SYNC);

    /* FICH CRC mismatch -> YSF_ERR_FICH_CRC. */
    ysf_fich_fields_pack(&f, info);
    fich_encode_variant(info, 0x0001u, 0, bad_fich);
    memcpy(bad, frame, YSF_FRAME_BITS);
    memcpy(bad + YSF_FS_BITS, bad_fich, YSF_FICH_BITS);
    CHECK(ysf_fich_decode(bad + YSF_FS_BITS, &parsed.fich) == YSF_ERR_FICH_CRC);
    CHECK(ysf_frame_parse(bad, YSF_FRAME_BITS, &parsed) == YSF_ERR_FICH_CRC);

    /* FICH Golay word with 4 bit errors -> YSF_ERR_UNCORRECTABLE. */
    fich_encode_variant(info, 0u, 1, bad_fich);
    memcpy(bad, frame, YSF_FRAME_BITS);
    memcpy(bad + YSF_FS_BITS, bad_fich, YSF_FICH_BITS);
    CHECK(ysf_frame_parse(bad, YSF_FRAME_BITS, &parsed) == YSF_ERR_UNCORRECTABLE);

    /* DCH CRC failure does not reject HC; dch_ok[0]=0, dch_ok[1]=1. */
    {
        uint8_t dch1[YSF_DCH360_DATA_BITS], coded[YSF_DCH360_CODED_BITS];
        uint8_t decoded[YSF_DCH360_DATA_BITS];
        dch160_two_calls(dch1, "ALL", "W1AW");
        dch360_encode_bad_crc(dch1, coded);
        CHECK(ysf_dch360_decode(coded, decoded) == YSF_ERR_DCH_CRC);
        memcpy(bad, frame, YSF_FRAME_BITS);
        for (i = 0; i < 5u; i++) {
            memcpy(bad + PAYLOAD_OFFSET + i * 144u, coded + i * 72u, 72u);
        }
        CHECK(ysf_frame_parse(bad, YSF_FRAME_BITS, &parsed) == YSF_OK);
        CHECK(parsed.kind == YSF_FRAME_HC && parsed.dch_units == 2u);
        CHECK(parsed.dch_ok[0] == 0u && parsed.dch_ok[1] == 1u);
        CHECK(parsed.cs.valid_mask == YSF_CSD_MASK_CSD2);
        CHECK(field_is(parsed.cs.downlink, YSF_CSD_CALL_BYTES, "K1ABC"));
        CHECK(field_is(parsed.cs.uplink, YSF_CSD_CALL_BYTES, "N0CALL"));
        CHECK(bits_equal(parsed.dch_data[0], dch1, YSF_DCH360_DATA_BITS));
    }

    /* Bit packing/unpacking helper round-trip used by host integrations. */
    {
        uint8_t bits[16], packed[2], unpacked[16];
        for (k = 0; k < 16u; k++) bits[k] = (uint8_t)((k * 5u + 1u) & 1u);
        ysf_bits_pack(bits, 16u, packed);
        ysf_bits_unpack(packed, 16u, unpacked);
        CHECK(bits_equal(bits, unpacked, 16u));
    }
    printf("  NULL/length guards=ARG, FS=SYNC, FICH CRC/FICH Golay rejected, "
           "DCH CRC reported per unit\n");
    section_end();
}

int main(void)
{
    printf("YSF DN host payload loop | opaque AMBE+2 49-bit voice payloads (no vocoder)\n");
    printf("engine: core/ysf (MIT clean-room); YSF voice pending HF6853 vocoder tap or licensed external module\n");

    test_wide_type1_stream();
    test_narrow_type2_stream();
    test_type2_voice_protection();
    test_guards_and_rejections();

    printf("\n=== SUMMARY ===\n");
    printf("frames built: %u, frames parsed: %u\n", g_frames_built,
           g_frames_parsed);
    printf("checks: %u, failures: %u\n", g_checks, g_failures);
    printf("RESULT: %s\n", g_failures == 0u ? "PASS" : "FAIL");
    return (g_failures == 0u) ? 0 : 1;
}

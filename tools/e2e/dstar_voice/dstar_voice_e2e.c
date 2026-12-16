/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The RadioFoundry Authors
 *
 * Host-only D-STAR voice-loop end-to-end prototype.
 *
 * PCM (8 kHz, 20 ms blocks) -> in-tree MBE2400 encoder -> 72-bit D-STAR
 * voice frames -> core/dstar TX bitstream builder (header, resync, slow
 * data, termination) -> core/dstar RX parser -> 72-bit recovered voice
 * frames -> in-tree MBE2400 decoder -> PCM sanity checks.
 *
 * This test links the existing in-tree sources directly; it does not copy
 * or modify them, and it adds no external vocoder code or tables.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dstar.h"
#include "mbe2400.h"
#include "mbe_est.h"

#define PI 3.14159265358979323846

#define SAMPLE_RATE 8000
#define FRAME_SAMPLES MBE_FRAME_LEN /* 160 samples = 20 ms */
#define N_FRAMES 43                 /* resync at frames 0, 21 and 42 */
#define N_SAMPLES (N_FRAMES * FRAME_SAMPLES)
#define TX_BITS_EXPECTED                                                       \
    (DSTAR_BITSYNC_BITS + DSTAR_FRAMESYNC_BITS + DSTAR_HEADER_CODED_BITS +     \
     (size_t)N_FRAMES * DSTAR_FRAME_BITS + DSTAR_TERMINATION_BITS)
#define TX_CAPACITY 8192u

static int failures;
static int checks;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            failures++;                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

/* Separate encoder and decoder rigs, mirroring tests/host/mbe2400Test.c. */
typedef struct {
    mbe2400_state_t enc_state;
    mbe2400_state_t dec_state;
    mbe_est_state_t est;
    mbe_params_t enc_params;
    mbe_params_t dec_params;
    int32_t enc_buf[MBE_BUF_WORDS];
    int32_t dec_buf[MBE_BUF_WORDS];
    mbe_state_t synth_state;
    mbe_frame_t prev;
    mbe_frame_t cur;
    mbe2400_enc_mem_t enc;
    mbe2400_mem_t dec;
} codec_rig_t;

static void codec_rig_init(codec_rig_t *rig)
{
    memset(rig, 0, sizeof(*rig));
    rig->enc =
        (mbe2400_enc_mem_t){ &rig->enc_state, &rig->est, &rig->enc_params,
                             rig->enc_buf };
    rig->dec = (mbe2400_mem_t){ &rig->dec_state, &rig->dec_params,
                                { &rig->synth_state, &rig->prev, &rig->cur,
                                  rig->dec_buf } };
    mbe2400_enc_init(&rig->enc);
    mbe2400_dec_init(&rig->dec);
}

/*
 * Deterministic synthetic voiced vowel-like signal: a slowly gliding harmonic
 * source shaped by two formants and a slow amplitude envelope.  It is not a
 * speech corpus; it only gives the encoder a structured 8 kHz test signal
 * with changing pitch and energy in every 20 ms block.
 */
static void generate_pcm(int16_t *pcm, size_t n_samples)
{
    double phase = 0.0;

    for (size_t n = 0; n < n_samples; n++) {
        double t = (double)n / (double)SAMPLE_RATE;
        double f0 = 125.0 + 8.0 * sin(2.0 * PI * 0.5 * t);
        double se = sin(PI * 2.0 * t);

        double env = 0.35 + 0.65 * se * se;
        double v = 0.0;

        phase += 2.0 * PI * f0 / (double)SAMPLE_RATE;
        for (int l = 1; l <= 24; l++) {
            double f = (double)l * f0;
            double formant;

            if (f >= 3600.0) {
                break;
            }
            formant = 1.0 + 4.0 * exp(-pow((f - 520.0) / 180.0, 2.0)) +
                      2.5 * exp(-pow((f - 1450.0) / 260.0, 2.0));
            v += formant * sin((double)l * phase) / pow((double)l, 0.65);
        }
        v = 14000.0 * env * v / 6.5;
        if (v > 30000.0) {
            v = 30000.0;
        }
        if (v < -30000.0) {
            v = -30000.0;
        }
        pcm[n] = (int16_t)lrint(v);
    }
}

static uint8_t frame_bit(const uint8_t bytes[MBE2400_BYTES], unsigned bit)
{
    return (uint8_t)((bytes[bit >> 3] >> (bit & 7u)) & 1u);
}

static double pcm_rms(const int16_t *pcm, size_t start, size_t count)
{
    double sum = 0.0;

    for (size_t i = 0; i < count; i++) {
        double v = (double)pcm[start + i];

        sum += v * v;
    }
    return sqrt(sum / (double)count);
}

static void test_roundtrip(void)
{
    static int16_t pcm_in[N_SAMPLES];
    static int16_t pcm_out[N_SAMPLES];
    static uint8_t encoded[N_FRAMES * MBE2400_BYTES];
    static dstar_tx_frame tx_frames[N_FRAMES];
    static dstar_frame rx_frames[N_FRAMES];
    static uint8_t tx_bits[TX_CAPACITY];
    codec_rig_t rig;
    dstar_header hdr_in;
    dstar_header hdr_out;
    dstar_tx_config txcfg;
    dstar_rx_config rxcfg;
    uint8_t hdr_info[DSTAR_HEADER_INFO_BYTES];
    uint16_t expected_fcs;
    dstar_parse_info info;
    dstar_status st;
    size_t required = 0;
    size_t n_bits = 0;

    /* ---- 1. Test signal: 43 blocks of 160 samples at 8 kHz. ---- */
    generate_pcm(pcm_in, N_SAMPLES);
    for (size_t f = 0; f < N_FRAMES; f++) {
        double rms = pcm_rms(pcm_in, f * FRAME_SAMPLES, FRAME_SAMPLES);

        CHECK(rms > 200.0, "input block %zu is nearly silent (rms %.1f)", f,
              rms);
    }

    /* ---- 2. Encode each 20 ms block with the in-tree MBE2400 encoder. ---- */
    codec_rig_init(&rig);
    for (size_t f = 0; f < N_FRAMES; f++) {
        uint8_t *fr = encoded + f * MBE2400_BYTES;
        uint16_t fields[MBE2400_FIELDS];
        uint8_t errs;
        size_t a;

        mbe2400_enc_frame(&rig.enc, pcm_in + f * FRAME_SAMPLES, fr);
        errs = mbe2400_frame_unpack(fr, fields);
        CHECK(errs == 0, "frame %zu: encoded frame failed FEC (errs 0x%02x)",
              f, errs);
        CHECK(fields[0] < MBE2400_PITCHES, "frame %zu: pitch code %u", f,
              fields[0]);

        for (a = 0; a < DSTAR_VOICE_BITS; a++) {
            tx_frames[f].voice[a] = frame_bit(fr, (unsigned)a);
        }
        /* Slow data is ignored by the builder in resync slots. */
        tx_frames[f].data[0] = (uint8_t)(0x40u + f);
        tx_frames[f].data[1] = (uint8_t)(0xA0u ^ (uint8_t)f);
        tx_frames[f].data[2] = (uint8_t)(0x5Au + 3u * f);
    }

    /* ---- 3. Build a complete D-STAR DV transmission with core/dstar. ---- */
    dstar_header_init(&hdr_in);
    hdr_in.flags[0] = DSTAR_FLAG1_REPEATER;
    hdr_in.flags[1] = 0u;
    hdr_in.flags[2] = 0u;
    strcpy(hdr_in.rpt2, "K1ABC G");
    strcpy(hdr_in.rpt1, "W1AW C");
    strcpy(hdr_in.ur, "CQCQCQ");
    strcpy(hdr_in.my, "N0CALL");
    strcpy(hdr_in.my2, "7");
    dstar_header_pack(&hdr_in, hdr_info);
    expected_fcs = (uint16_t)((uint16_t)hdr_info[39] |
                              ((uint16_t)hdr_info[40] << 8));
    CHECK(expected_fcs == dstar_pfcs_crc16(hdr_info, 39u),
          "packed header P_FCS is not CRC-CCITT of the first 39 octets");

    dstar_tx_config_default(&txcfg);
    CHECK(txcfg.polarity == DSTAR_POLARITY_NORMAL, "unexpected TX polarity");
    CHECK(txcfg.preamble_bits == 64u, "unexpected TX preamble length %zu",
          txcfg.preamble_bits);
    CHECK(txcfg.resync_variant == DSTAR_RESYNC_NONE ||
              txcfg.resync_variant == DSTAR_RESYNC_JARL,
          "unexpected TX resync variant %d", (int)txcfg.resync_variant);

    st = dstar_tx_required_bits(&txcfg, N_FRAMES, &required);
    CHECK(st == DSTAR_OK, "required bits failed: %s",
          dstar_status_string(st));
    CHECK(required == TX_BITS_EXPECTED, "required bits %zu, expected %zu",
          required, (size_t)TX_BITS_EXPECTED);
    CHECK(required <= sizeof(tx_bits), "TX buffer too small");

    memset(tx_bits, 0xEE, sizeof(tx_bits));
    n_bits = 0;
    st = dstar_tx_build_transmission(&hdr_in, tx_frames, N_FRAMES, &txcfg,
                                     tx_bits, sizeof(tx_bits), &n_bits);
    CHECK(st == DSTAR_OK, "TX build failed: %s", dstar_status_string(st));
    CHECK(n_bits == TX_BITS_EXPECTED, "TX built %zu bits, expected %zu", n_bits,
          (size_t)TX_BITS_EXPECTED);

    /* Raw TX framing facts: preamble, sync, header block, termination. */
    for (size_t i = 0; i < DSTAR_BITSYNC_BITS; i++) {
        CHECK(tx_bits[i] == (uint8_t)((i & 1u) == 0u ? 1u : 0u),
              "preamble bit %zu wrong", i);
    }
    CHECK(dstar_bits_to_word_msb(tx_bits + DSTAR_BITSYNC_BITS,
                                 DSTAR_FRAMESYNC_BITS) ==
              DSTAR_FRAMESYNC_WORD,
          "frame sync word missing");
    {
        static const uint8_t slow_mask[3] = { DSTAR_SLOW_SCRAMBLE_BYTE0,
                                              DSTAR_SLOW_SCRAMBLE_BYTE1,
                                              DSTAR_SLOW_SCRAMBLE_BYTE2 };
        const size_t frame_base = DSTAR_HEADER_OPENING_BITS;
        const size_t term_base =
            frame_base + (size_t)N_FRAMES * DSTAR_FRAME_BITS;

        for (size_t f = 0; f < N_FRAMES; f++) {
            const size_t fb = frame_base + f * DSTAR_FRAME_BITS;
            size_t a;

            for (a = 0; a < DSTAR_VOICE_BITS; a++) {
                CHECK(tx_bits[fb + a] == frame_bit(encoded + f * MBE2400_BYTES,
                                                   (unsigned)a),
                      "TX frame %zu voice bit %zu differs from codec bits", f,
                      a);
            }
            if (f % DSTAR_RESYNC_INTERVAL_FRAMES == 0u) {
                CHECK(dstar_bits_to_word_msb(
                          tx_bits + fb + DSTAR_VOICE_BITS,
                          DSTAR_RESYNC_BITS) == DSTAR_RESYNC_WORD,
                      "TX frame %zu resync word missing", f);
            } else {
                uint8_t on_air[3];

                dstar_bits_to_bytes_lsb(tx_bits + fb + DSTAR_VOICE_BITS,
                                        DSTAR_DATA_BITS, on_air);
                for (a = 0; a < 3; a++) {
                    CHECK(on_air[a] ==
                              (uint8_t)(tx_frames[f].data[a] ^ slow_mask[a]),
                          "TX frame %zu slow data %zu not scrambled", f, a);
                }
            }
        }
        for (size_t i = 0; i < DSTAR_TERMINATION_BITSYNC_BITS; i++) {
            CHECK(tx_bits[term_base + i] ==
                      (uint8_t)((i & 1u) == 0u ? 1u : 0u),
                  "termination bitsync bit %zu wrong", i);
        }
        CHECK(dstar_bits_to_word_msb(
                  tx_bits + term_base + DSTAR_TERMINATION_BITSYNC_BITS,
                  DSTAR_FRAMESYNC_BITS) == DSTAR_TERMINATION_SYNC_WORD,
              "termination sync word wrong");
        CHECK(tx_bits[term_base + DSTAR_TERMINATION_BITS - 1u] == 0u,
              "termination tail bit not zero");
    }

    /* ---- 4. Receive via the one-shot core/dstar RX API. ---- */
    dstar_rx_config_default(&rxcfg);
    memset(&hdr_out, 0, sizeof(hdr_out));
    memset(rx_frames, 0, sizeof(rx_frames));
    memset(&info, 0, sizeof(info));
    st = dstar_parse_transmission(tx_bits, n_bits, &rxcfg, &hdr_out, rx_frames,
                                  N_FRAMES, &info);
    CHECK(st == DSTAR_OK, "RX parse failed: %s", dstar_status_string(st));
    CHECK(info.header_valid == 1u, "RX header not valid");
    CHECK(info.termination_seen == 1u, "RX termination not seen");
    CHECK(info.final_state == DSTAR_RX_DONE, "RX final state %u",
          (unsigned)info.final_state);
    CHECK(info.frames_total == N_FRAMES, "RX frames_total %u, expected %u",
          info.frames_total, (unsigned)N_FRAMES);
    CHECK(info.frames_stored == N_FRAMES, "RX frames_stored %u, expected %u",
          info.frames_stored, (unsigned)N_FRAMES);
    CHECK(info.resync_total == 3u, "RX resync_total %u, expected 3",
          info.resync_total);
    CHECK(info.resync_missing == 0u, "RX resync_missing %u",
          info.resync_missing);
    CHECK(info.header_errors == 0u, "RX header_errors %u",
          info.header_errors);
    CHECK(info.other_sync_errors == 0u, "RX other_sync_errors %u",
          info.other_sync_errors);
    CHECK(info.bits_consumed == (uint32_t)n_bits,
          "RX bits_consumed %u, expected %zu", info.bits_consumed, n_bits);
    CHECK(info.status == DSTAR_OK, "RX info status %d", (int)info.status);

    /* Header: flags, callsigns, P_FCS/CRC all recovered. */
    CHECK(hdr_out.crc_ok == 1u, "RX header CRC not valid");
    CHECK(memcmp(hdr_out.flags, hdr_in.flags, sizeof(hdr_in.flags)) == 0,
          "RX header flags differ");
    CHECK(strcmp(hdr_out.rpt2, "K1ABC G") == 0, "RX rpt2 '%s'", hdr_out.rpt2);
    CHECK(strcmp(hdr_out.rpt1, "W1AW C") == 0, "RX rpt1 '%s'", hdr_out.rpt1);
    CHECK(strcmp(hdr_out.ur, "CQCQCQ") == 0, "RX ur '%s'", hdr_out.ur);
    CHECK(strcmp(hdr_out.my, "N0CALL") == 0, "RX my '%s'", hdr_out.my);
    CHECK(strcmp(hdr_out.my2, "7") == 0, "RX my2 '%s'", hdr_out.my2);
    CHECK(hdr_out.p_fcs == expected_fcs,
          "RX P_FCS 0x%04X, expected 0x%04X", hdr_out.p_fcs, expected_fcs);
    CHECK(memcmp(hdr_out.raw, hdr_info, sizeof(hdr_info)) == 0,
          "RX unpacked 41-octet header differs from packed header");
    CHECK(dstar_header_is_repeater(&hdr_out), "RX repeater flag lost");
    CHECK(!dstar_header_is_data(&hdr_out), "RX header flagged as data");
    CHECK(rx_frames[0].start_bit == DSTAR_HEADER_OPENING_BITS,
          "first frame starts at %u", rx_frames[0].start_bit);

    /* Recovered frames: voice, resync cadence, slow data, termination. */
    {
        static const uint8_t slow_mask[3] = { DSTAR_SLOW_SCRAMBLE_BYTE0,
                                              DSTAR_SLOW_SCRAMBLE_BYTE1,
                                              DSTAR_SLOW_SCRAMBLE_BYTE2 };
        static const uint8_t jarl_packed[3] = { 0x55u, 0x2Du, 0x16u };
        size_t resyncs = 0;

        for (size_t f = 0; f < N_FRAMES; f++) {
            const dstar_frame *fr = &rx_frames[f];
            const uint8_t *enc = encoded + f * MBE2400_BYTES;
            uint8_t raw_bytes[3];
            size_t a;

            CHECK(fr->index == (uint32_t)f, "frame %zu index %u", f,
                  fr->index);
            CHECK(fr->start_bit ==
                      DSTAR_HEADER_OPENING_BITS + (uint32_t)(f * 96u),
                  "frame %zu start_bit %u", f, fr->start_bit);
            CHECK(memcmp(fr->voice_bytes, enc, MBE2400_BYTES) == 0,
                  "frame %zu recovered voice bytes differ from codec output", f);
            for (a = 0; a < DSTAR_VOICE_BITS; a++) {
                CHECK(fr->voice[a] == frame_bit(enc, (unsigned)a),
                      "frame %zu voice bit %zu differs", f, a);
            }
            dstar_bits_to_bytes_lsb(fr->data_raw, DSTAR_DATA_BITS, raw_bytes);

            if (f % DSTAR_RESYNC_INTERVAL_FRAMES == 0u) {
                resyncs++;
                CHECK(fr->is_resync == 1u, "frame %zu: resync not flagged", f);
                CHECK(fr->resync_expected == 1u,
                      "frame %zu: resync not expected", f);
                CHECK(fr->resync_variant == (uint8_t)DSTAR_RESYNC_JARL,
                      "frame %zu: resync variant %u", f, fr->resync_variant);
                CHECK(fr->data_valid == 0u,
                      "frame %zu: resync marked as slow data", f);
                CHECK(memcmp(fr->data_bytes, jarl_packed, 3) == 0,
                      "frame %zu: resync bytes %02X %02X %02X", f,
                      fr->data_bytes[0], fr->data_bytes[1],
                      fr->data_bytes[2]);
            } else {
                CHECK(fr->is_resync == 0u, "frame %zu: spurious resync", f);
                CHECK(fr->resync_expected == 0u,
                      "frame %zu: unexpected resync expectation", f);
                CHECK(fr->data_valid == 1u,
                      "frame %zu: slow data not valid", f);
                CHECK(memcmp(fr->data_bytes, tx_frames[f].data, 3) == 0,
                      "frame %zu: slow data differs", f);
                for (a = 0; a < 3; a++) {
                    CHECK(raw_bytes[a] ==
                              (uint8_t)(tx_frames[f].data[a] ^ slow_mask[a]),
                          "frame %zu: raw slow data byte %zu wrong", f, a);
                }
            }
        }
        CHECK(resyncs == 3u, "saw %zu resync frames, expected 3", resyncs);
        CHECK(rx_frames[N_FRAMES - 1u].index == N_FRAMES - 1u,
              "last frame index %u", rx_frames[N_FRAMES - 1u].index);
    }

    /* ---- 5. Also drive the streaming RX API bit by bit. ---- */
    {
        dstar_rx rx;
        uint32_t ev_header = 0, ev_frame = 0, ev_resync = 0, ev_term = 0,
                 ev_error = 0;

        memset(&rx, 0, sizeof(rx));
        st = dstar_rx_init(&rx, &rxcfg);
        CHECK(st == DSTAR_OK, "streaming RX init failed: %s",
              dstar_status_string(st));
        for (size_t i = 0; i < n_bits; i++) {
            dstar_event ev = dstar_rx_push_bit(&rx, tx_bits[i]);

            switch (ev) {
            case DSTAR_EVT_HEADER:
                ev_header++;
                CHECK(rx.header_valid == 1u, "stream header not valid");
                CHECK(strcmp(rx.header.my, "N0CALL") == 0,
                      "stream header MY '%s'", rx.header.my);
                CHECK(strcmp(rx.header.ur, "CQCQCQ") == 0,
                      "stream header UR '%s'", rx.header.ur);
                break;
            case DSTAR_EVT_FRAME:
            case DSTAR_EVT_RESYNC: {
                uint32_t idx = rx.frame.index;

                if (ev == DSTAR_EVT_FRAME) {
                    ev_frame++;
                } else {
                    ev_resync++;
                }
                CHECK(idx < N_FRAMES, "stream frame index %u", idx);
                if (idx < N_FRAMES) {
                    CHECK(memcmp(rx.frame.voice_bytes,
                                 rx_frames[idx].voice_bytes,
                                 MBE2400_BYTES) == 0,
                          "stream frame %u voice differs from one-shot", idx);
                    CHECK(rx.frame.is_resync ==
                              rx_frames[idx].is_resync,
                          "stream frame %u resync flag differs", idx);
                    if (rx_frames[idx].data_valid) {
                        CHECK(memcmp(rx.frame.data_bytes,
                                     rx_frames[idx].data_bytes,
                                     3) == 0,
                              "stream frame %u data differs", idx);
                    }
                }
                break;
            }
            case DSTAR_EVT_TERMINATION:
                ev_term++;
                break;
            case DSTAR_EVT_ERROR:
                ev_error++;
                break;
            case DSTAR_EVT_NONE:
            default:
                break;
            }
        }
        CHECK(ev_header == 1u, "stream header events %u", ev_header);
        CHECK(ev_frame == N_FRAMES - 3u, "stream frame events %u, expected %u",
              ev_frame, (unsigned)(N_FRAMES - 3u));
        CHECK(ev_resync == 3u, "stream resync events %u", ev_resync);
        CHECK(ev_term == 1u, "stream termination events %u", ev_term);
        CHECK(ev_error == 0u, "stream error events %u", ev_error);
        CHECK(rx.frames_decoded == N_FRAMES, "stream frames_decoded %u",
              rx.frames_decoded);
        CHECK(rx.resync_frames == 3u, "stream resync_frames %u",
              rx.resync_frames);
        CHECK(rx.resync_missing == 0u, "stream resync_missing %u",
              rx.resync_missing);
        CHECK(rx.header_errors == 0u, "stream header_errors %u",
              rx.header_errors);
        CHECK(rx.termination_seen == 1u, "stream termination_seen %u",
              rx.termination_seen);
        CHECK(rx.state == DSTAR_RX_DONE, "stream final state %d",
              (int)rx.state);
    }

    /* ---- 6. Decode recovered voice frames with in-tree MBE2400 decoder. ---- */
    for (size_t f = 0; f < N_FRAMES; f++) {
        uint8_t errs = 0xFFu;
        int run = mbe2400_dec_frame(&rig.dec, rx_frames[f].voice_bytes, &errs,
                                    pcm_out + f * FRAME_SAMPLES);

        CHECK(run == 0, "frame %zu: decoder reported %d bad frame(s)", f, run);
        CHECK(errs == 0u, "frame %zu: decoder FEC errors 0x%02x", f, errs);
    }
    CHECK(memcmp(&rig.enc_state, &rig.dec_state, sizeof(rig.enc_state)) == 0,
          "encoder/decoder MBE2400 prediction states diverged");

    /* ---- 7. PCM energy and correlation sanity over the loop. ---- */
    {
        /* Skip the first two frames to let the codec filters settle. */
        const size_t skip = 2u * FRAME_SAMPLES;
        const size_t count = N_SAMPLES - skip;
        double rms_in = pcm_rms(pcm_in, skip, count);
        double rms_out = pcm_rms(pcm_out, skip, count);
        double energy_db = 20.0 * log10(rms_out / rms_in);
        double best_corr = -2.0;
        int best_lag = -1;
        double env_corr;
        double env_in[N_FRAMES];
        double env_out[N_FRAMES];

        CHECK(rms_in > 500.0, "input active RMS %.2f too low", rms_in);
        CHECK(rms_out > 500.0, "output active RMS %.2f too low", rms_out);

        /* Waveform normalised cross-correlation over lags 0..40 ms. */
        for (int lag = 0; lag <= 320; lag++) {
            size_t base = skip;
            size_t avail = N_SAMPLES - base - (size_t)lag;
            double xy = 0.0, xx = 0.0, yy = 0.0;

            for (size_t i = 0; i < avail; i++) {
                double x = (double)pcm_in[base + i];
                double y = (double)pcm_out[base + i + (size_t)lag];

                xy += x * y;
                xx += x * x;
                yy += y * y;
            }
            if (xx > 0.0 && yy > 0.0) {
                double c = xy / sqrt(xx * yy);

                if (c > best_corr) {
                    best_corr = c;
                    best_lag = lag;
                }
            }
        }

        /* Correlation of per-frame RMS envelopes, allowing codec delay. */
        {
            double best = -2.0;
            int best_env_lag = 0;

            for (size_t f = 0; f < N_FRAMES; f++) {
                env_in[f] =
                    pcm_rms(pcm_in, f * FRAME_SAMPLES, FRAME_SAMPLES);
                env_out[f] =
                    pcm_rms(pcm_out, f * FRAME_SAMPLES, FRAME_SAMPLES);
            }
            for (int lag = 0; lag <= 3; lag++) {
                const size_t first = 2u; /* skip codec startup frames */
                size_t n = N_FRAMES - first - (size_t)lag;
                double mi = 0.0, mo = 0.0, num = 0.0, di = 0.0, do_ = 0.0;

                for (size_t f = 0; f < n; f++) {
                    mi += env_in[first + f];
                    mo += env_out[first + f + (size_t)lag];
                }
                mi /= (double)n;
                mo /= (double)n;
                for (size_t f = 0; f < n; f++) {
                    double a = env_in[first + f] - mi;
                    double b = env_out[first + f + (size_t)lag] - mo;

                    num += a * b;
                    di += a * a;
                    do_ += b * b;
                }
                if (di > 0.0 && do_ > 0.0) {
                    double c = num / sqrt(di * do_);

                    if (c > best) {
                        best = c;
                        best_env_lag = lag;
                    }
                }
            }
            env_corr = best;
            printf("# PCM frame-RMS envelope correlation: %.3f at lag %d frames\n",
                   env_corr, best_env_lag);
        }

        printf("# PCM: %u frames (%zu samples, %.0f ms) at 8 kHz\n",
               (unsigned)N_FRAMES, (size_t)N_SAMPLES,
               1000.0 * (double)N_SAMPLES / (double)SAMPLE_RATE);
        printf("# PCM active RMS: in %.1f, out %.1f, level %+.2f dB\n", rms_in,
               rms_out, energy_db);
        printf("# PCM waveform correlation: %.3f at lag %d samples\n", best_corr,
               best_lag);

        CHECK(fabs(energy_db) < 2.0, "PCM energy differs by %+.2f dB",
              energy_db);
        CHECK(best_corr > 0.5,
              "PCM waveform correlation %.3f too low (lag %d)", best_corr,
              best_lag);
        CHECK(env_corr > 0.9, "PCM frame-RMS envelope correlation %.3f too low",
              env_corr);
    }
}

int main(void)
{
    test_roundtrip();
    printf("# %s: %d checks, %d failures\n", failures ? "FAILED" : "PASSED",
           checks, failures);
    return failures != 0 ? 1 : 0;
}

/*
 * m17_voice_loop.c - Host-only M17 Stream Mode + Codec 2 3200 voice-loop test.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The RadioFoundry Authors
 *
 * Boundary:
 *   - core/m17 (MIT) is compiled unmodified from ../../../core/m17/m17.c.
 *   - Codec 2 1.3.0 (LGPL-2.1) is an external, separately built dependency;
 *     no Codec 2 source is copied into this directory or the repository.
 *
 * Flow:
 *   8 kHz PCM (40 ms / 320-sample blocks)
 *     -> Codec 2 3200 encoder (2 x 20 ms / 160-sample / 64-bit native frames)
 *     -> 16-byte M17 Stream payloads
 *     -> core/m17 TX builder (preamble + LSF + Stream frames + EoT)
 *     -> core/m17 RX Stream session (LSF install + Stream frames)
 *     -> 16-byte payloads -> Codec 2 3200 decoder -> 320-sample PCM blocks
 *     -> non-silent, payload-transparency and correlation sanity checks.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "codec2.h"
#include "m17.h"

#define TEST_FRAMES 8u
#define SAMPLE_RATE 8000u
#define BLOCK_SAMPLES 320u /* 40 ms at 8 kHz */
#define C2_FRAME_SAMPLES 160 /* Codec 2 3200 native frame: 20 ms */
#define C2_FRAME_BYTES 8 /* 64 bits */
#define C2_FRAMES_PER_BLOCK (BLOCK_SAMPLES / C2_FRAME_SAMPLES)
#define PAYLOAD_BYTES M17_STREAM_PAYLOAD_BYTES
#define TOTAL_SAMPLES (TEST_FRAMES * BLOCK_SAMPLES)

#define TX_START_SEQ 0x7FFDu
#define TX_PREAMBLE_SYMBOLS M17_TX_DEFAULT_PREAMBLE_SYMBOLS
/* Preamble + LSF + TEST_FRAMES Stream frames + EoT. */
#define TX_TOTAL_SYMBOLS (M17_FRAME_SYMBOLS * (TEST_FRAMES + 3u))
#define TX_TOTAL_BYTES (M17_FRAME_BYTES * (TEST_FRAMES + 3u))
#define LSF_OFFSET M17_FRAME_BYTES
#define STREAM_OFFSET (2u * M17_FRAME_BYTES)
#define EOT_OFFSET (M17_FRAME_BYTES * (TEST_FRAMES + 2u))

#define PI 3.14159265358979323846

/* Sanity thresholds for the synthetic voiced signal.  These are loose
 * sanity gates, not a speech-quality score (see README limitations). */
#define SIGNAL_TARGET_RMS 5000.0
#define MIN_BLOCK_RMS 500.0
#define MIN_ENV_CORR 0.80
#define MIN_ENV20_CORR 0.75
#define MIN_WAVE_CORR 0.15
#define MIN_RMS_RATIO 0.50
#define MAX_RMS_RATIO 2.00
#define TOTAL_RATIO_MIN 0.65
#define TOTAL_RATIO_MAX 1.50

static unsigned g_checks;
static unsigned g_failures;

static void check_result(int ok, const char *expr, int line)
{
    g_checks++;
    if (!ok) {
        g_failures++;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(cond) check_result((cond) ? 1 : 0, #cond, __LINE__)

static double block_rms(const int16_t *pcm, size_t n)
{
    double sum = 0.0;
    size_t i;

    if (n == 0)
        return 0.0;
    for (i = 0; i < n; i++)
        sum += (double)pcm[i] * (double)pcm[i];
    return sqrt(sum / (double)n);
}

static double block_peak(const int16_t *pcm, size_t n)
{
    double peak = 0.0;
    size_t i;

    for (i = 0; i < n; i++) {
        double a = fabs((double)pcm[i]);
        if (a > peak)
            peak = a;
    }
    return peak;
}

static double pearson(const double *a, const double *b, size_t n)
{
    double ma = 0.0, mb = 0.0, cov = 0.0, va = 0.0, vb = 0.0;
    size_t i;

    if (n < 2)
        return 0.0;
    for (i = 0; i < n; i++) {
        ma += a[i];
        mb += b[i];
    }
    ma /= (double)n;
    mb /= (double)n;
    for (i = 0; i < n; i++) {
        double da = a[i] - ma;
        double db = b[i] - mb;
        cov += da * db;
        va += da * da;
        vb += db * db;
    }
    if (va <= 0.0 || vb <= 0.0)
        return 0.0;
    return cov / sqrt(va * vb);
}

/* Normalized zero-lag Pearson correlation of two int16 PCM blocks. */
static double waveform_corr(const int16_t *x, const int16_t *y, size_t n)
{
    double sx = 0.0, sy = 0.0, sxx = 0.0, syy = 0.0, sxy = 0.0;
    double vx, vy, cov;
    size_t i;

    if (n < 2)
        return 0.0;
    for (i = 0; i < n; i++) {
        double a = (double)x[i];
        double b = (double)y[i];
        sx += a;
        sy += b;
        sxx += a * a;
        syy += b * b;
        sxy += a * b;
    }
    vx = sxx - (sx * sx) / (double)n;
    vy = syy - (sy * sy) / (double)n;
    cov = sxy - (sx * sy) / (double)n;
    if (vx <= 0.0 || vy <= 0.0)
        return 0.0;
    return cov / sqrt(vx * vy);
}

/* Best normalized correlation of x[i] against y[i + lag] over overlapping
 * samples for lag in [-max_lag, +max_lag]. */
static double best_lag_corr(const int16_t *x, const int16_t *y, size_t n,
                            int max_lag, int *best_lag)
{
    double best = -2.0;
    int bl = 0;
    int lag;

    for (lag = -max_lag; lag <= max_lag; lag++) {
        size_t x0 = (lag < 0) ? (size_t)(-lag) : 0u;
        size_t y0 = (lag > 0) ? (size_t)lag : 0u;
        size_t count = n - x0 - y0;
        double c;

        if (count < 2)
            continue;
        c = waveform_corr(x + x0, y + y0, count);
        if (c > best) {
            best = c;
            bl = lag;
        }
    }
    if (best_lag)
        *best_lag = bl;
    return best;
}

/*
 * Deterministic synthetic voiced signal: per-40 ms-block fundamental, two
 * formant-like resonances and a smooth block RMS envelope.  The envelope
 * changes gradually (rather than alternating step levels) because Codec 2
 * 3200 interpolates energy across its 20 ms frames.
 */
static void generate_signal(int16_t *pcm)
{
    static const double f0[TEST_FRAMES] = {115.0, 125.0, 140.0, 155.0,
                                           165.0, 150.0, 135.0, 120.0};
    static const double env[TEST_FRAMES] = {0.25, 0.40, 0.60, 0.85,
                                            1.00, 0.80, 0.55, 0.35};
    static const double formant1[TEST_FRAMES] = {600.0, 550.0, 500.0, 650.0,
                                                 700.0, 750.0, 650.0, 600.0};
    static const double formant2[TEST_FRAMES] = {1100.0, 1250.0, 1400.0,
                                                 1550.0, 1350.0, 1200.0,
                                                 1500.0, 1300.0};
    double block[BLOCK_SAMPLES];
    size_t n;
    size_t i;

    for (n = 0; n < TEST_FRAMES; n++) {
        double energy = 0.0;
        double scale;
        int h;

        for (i = 0; i < BLOCK_SAMPLES; i++) {
            double t = (double)(n * BLOCK_SAMPLES + i) / (double)SAMPLE_RATE;
            double v = 0.0;

            for (h = 1; (double)h * f0[n] <= 3600.0; h++) {
                double f = (double)h * f0[n];
                double d1 = (f - formant1[n]) / 170.0;
                double d2 = (f - formant2[n]) / 240.0;
                double gain = 0.05 + exp(-0.5 * d1 * d1) +
                              0.55 * exp(-0.5 * d2 * d2);
                v += gain *
                     sin(2.0 * PI * f * t + 0.3 * (double)h * (double)h);
            }
            block[i] = v;
            energy += v * v;
        }

        scale = (energy > 0.0)
                    ? (env[n] * SIGNAL_TARGET_RMS) /
                          sqrt(energy / (double)BLOCK_SAMPLES)
                    : 0.0;
        for (i = 0; i < BLOCK_SAMPLES; i++) {
            double s = block[i] * scale;
            if (s > 32767.0)
                s = 32767.0;
            if (s < -32768.0)
                s = -32768.0;
            pcm[n * BLOCK_SAMPLES + i] = (int16_t)lrint(s);
        }
    }
}

static void encode_payloads(struct CODEC2 *enc,
                            const int16_t *pcm,
                            uint8_t payloads[TEST_FRAMES][PAYLOAD_BYTES])
{
    size_t i, k, j;

    for (i = 0; i < TEST_FRAMES; i++) {
        for (k = 0; k < C2_FRAMES_PER_BLOCK; k++) {
            short frame[C2_FRAME_SAMPLES];
            unsigned char bits[C2_FRAME_BYTES];

            for (j = 0; j < C2_FRAME_SAMPLES; j++)
                frame[j] = (short)pcm[i * BLOCK_SAMPLES +
                                     k * C2_FRAME_SAMPLES + j];
            codec2_encode(enc, bits, frame);
            memcpy(&payloads[i][k * C2_FRAME_BYTES], bits, C2_FRAME_BYTES);
        }
    }
}

static void decode_payloads(struct CODEC2 *dec,
                            const uint8_t payloads[TEST_FRAMES][PAYLOAD_BYTES],
                            int16_t *pcm)
{
    size_t i, k, j;

    for (i = 0; i < TEST_FRAMES; i++) {
        for (k = 0; k < C2_FRAMES_PER_BLOCK; k++) {
            unsigned char bits[C2_FRAME_BYTES];
            short frame[C2_FRAME_SAMPLES];

            memcpy(bits, &payloads[i][k * C2_FRAME_BYTES], C2_FRAME_BYTES);
            codec2_decode(dec, frame, bits);
            for (j = 0; j < C2_FRAME_SAMPLES; j++)
                pcm[i * BLOCK_SAMPLES + k * C2_FRAME_SAMPLES + j] =
                    (int16_t)frame[j];
        }
    }
}

int main(void)
{
    /* 13 text bytes + NUL, padded to the 14-byte M17 META field. */
    static const uint8_t meta[14] = "M17 VOICE E2E";
    int16_t pcm_in[TOTAL_SAMPLES];
    int16_t pcm_base[TOTAL_SAMPLES];
    int16_t pcm_rx[TOTAL_SAMPLES];
    uint8_t payloads[TEST_FRAMES][PAYLOAD_BYTES];
    uint8_t rx_payloads[TEST_FRAMES][PAYLOAD_BYTES];
    uint8_t tx_bytes[TX_TOTAL_BYTES];
    int8_t tx_symbols[TX_TOTAL_SYMBOLS];
    uint8_t repacked[TX_TOTAL_BYTES];
    struct CODEC2 *enc = NULL;
    struct CODEC2 *dec_base = NULL;
    struct CODEC2 *dec_rx = NULL;
    m17_lsf_t lsf;
    m17_type_t type;
    m17_type_t checked_type;
    m17_tx_config_t cfg;
    size_t sym_count = 0, byte_count = 0, sym_len = 0, byte_len = 0;
    size_t i, j;
    int st;

    /* --- Codec 2 3200 encoder / decoder setup ---------------------------- */
    enc = codec2_create(CODEC2_MODE_3200);
    dec_base = codec2_create(CODEC2_MODE_3200);
    dec_rx = codec2_create(CODEC2_MODE_3200);
    CHECK(enc != NULL);
    CHECK(dec_base != NULL);
    CHECK(dec_rx != NULL);
    if (enc == NULL || dec_base == NULL || dec_rx == NULL) {
        fprintf(stderr, "codec2_create(CODEC2_MODE_3200) failed\n");
        codec2_destroy(enc);
        codec2_destroy(dec_base);
        codec2_destroy(dec_rx);
        return 1;
    }

    CHECK(codec2_samples_per_frame(enc) == C2_FRAME_SAMPLES);
    CHECK(codec2_bits_per_frame(enc) == 64);
    CHECK(codec2_bytes_per_frame(enc) == C2_FRAME_BYTES);
    CHECK(C2_FRAMES_PER_BLOCK * C2_FRAME_BYTES == PAYLOAD_BYTES);

    /* --- PCM generation -> Codec 2 3200 -> 16-byte M17 payloads ---------- */
    generate_signal(pcm_in);
    encode_payloads(enc, pcm_in, payloads);
    decode_payloads(dec_base, payloads, pcm_base);

    /* --- M17 TX: LSF + TEST_FRAMES Stream frames + EoT via the TX API ---- */
    memset(&lsf, 0, sizeof(lsf));
    CHECK(m17_address_encode("N0CALL", lsf.dst) == M17_OK);
    CHECK(m17_address_encode("W1AW", lsf.src) == M17_OK);
    memcpy(lsf.meta, meta, sizeof(lsf.meta));

    memset(&type, 0, sizeof(type));
    type.stream_mode = true;
    type.data_type = M17_DATA_VOICE;
    type.enc_type = M17_ENC_NONE;
    type.enc_subtype = M17_META_TEXT;
    type.meta_type = M17_META_TEXT;
    type.can = 0;
    type.signed_stream = false;
    type.reserved_bits = 0;
    lsf.type = m17_type_encode(&type);
    lsf.crc = 0; /* recomputed by the LSF / TX encoders */

    memset(&checked_type, 0, sizeof(checked_type));
    CHECK(m17_lsf_check_stream(&lsf, &checked_type) == M17_OK);
    CHECK(checked_type.stream_mode);
    CHECK(checked_type.data_type == M17_DATA_VOICE);
    CHECK(checked_type.enc_type == M17_ENC_NONE);

    memset(&cfg, 0, sizeof(cfg));
    cfg.lsf = &lsf;
    cfg.payloads = &payloads[0][0];
    cfg.frame_count = TEST_FRAMES;
    cfg.start_seq = TX_START_SEQ;
    cfg.end_of_stream = true;
    cfg.preamble_symbols = 0; /* default 192 symbols */
    CHECK(TX_START_SEQ <= 0x7FFFu);

    CHECK(m17_tx_symbol_count(&cfg, &sym_count) == M17_OK);
    CHECK(sym_count == TX_TOTAL_SYMBOLS);
    CHECK(m17_tx_byte_count(&cfg, &byte_count) == M17_OK);
    CHECK(byte_count == TX_TOTAL_BYTES);
    CHECK(m17_tx_build_symbols(&cfg, tx_symbols, TX_TOTAL_SYMBOLS,
                               &sym_len) == M17_OK);
    CHECK(sym_len == TX_TOTAL_SYMBOLS);
    CHECK(m17_tx_build_bytes(&cfg, tx_bytes, TX_TOTAL_BYTES, &byte_len) ==
          M17_OK);
    CHECK(byte_len == TX_TOTAL_BYTES);

    /* --- TX framing sanity ------------------------------------------------ */
    CHECK(m17_preamble_validate(tx_symbols, TX_PREAMBLE_SYMBOLS,
                                M17_FRAME_LSF) == M17_OK);
    CHECK(m17_eot_validate(tx_symbols + TX_TOTAL_SYMBOLS - M17_EOT_SYMBOLS));

    {
        int preamble_bytes_ok = 1;
        int eot_bytes_ok = 1;
        int stream_sync_ok = 1;
        int pack_ok = 1;

        for (i = 0; i < M17_FRAME_BYTES; i++)
            if (tx_bytes[i] != 0x77u)
                preamble_bytes_ok = 0;
        CHECK(preamble_bytes_ok);

        CHECK(tx_bytes[LSF_OFFSET] == 0x55u &&
              tx_bytes[LSF_OFFSET + 1] == 0xF7u);

        for (i = 0; i < TEST_FRAMES; i++) {
            size_t off = STREAM_OFFSET + i * M17_FRAME_BYTES;
            if (tx_bytes[off] != 0xFFu || tx_bytes[off + 1] != 0x5Du)
                stream_sync_ok = 0;
        }
        CHECK(stream_sync_ok);

        for (i = 0; i < 24u; i++) {
            if (tx_bytes[EOT_OFFSET + 2u * i] != 0x55u ||
                tx_bytes[EOT_OFFSET + 2u * i + 1u] != 0x5Du)
                eot_bytes_ok = 0;
        }
        CHECK(eot_bytes_ok);

        /* Hard-symbol output and packed-byte output must be identical. */
        for (i = 0; i < TX_TOTAL_SYMBOLS; i += 4u) {
            uint8_t b = 0;
            for (j = 0; j < 4u; j++) {
                uint8_t d = m17_symbol_to_dibit(tx_symbols[i + j]);
                if (d > 3u)
                    pack_ok = 0;
                b = (uint8_t)((b << 2) | (d & 3u));
            }
            repacked[i / 4u] = b;
        }
        CHECK(pack_ok);
        CHECK(memcmp(repacked, tx_bytes, TX_TOTAL_BYTES) == 0);
    }

    /* --- M17 RX: LSF frame decode + session setup ------------------------- */
    {
        m17_lsf_t lsf_rx;
        m17_type_t rx_type;
        char dst_text[10];
        char src_text[10];

        memset(&lsf_rx, 0, sizeof(lsf_rx));
        memset(&rx_type, 0, sizeof(rx_type));
        CHECK(m17_lsf_frame_decode_stream(tx_bytes + LSF_OFFSET, &lsf_rx,
                                          &rx_type) == M17_OK);
        CHECK(memcmp(lsf_rx.dst, lsf.dst, 6) == 0);
        CHECK(memcmp(lsf_rx.src, lsf.src, 6) == 0);
        CHECK(lsf_rx.type == lsf.type);
        CHECK(memcmp(lsf_rx.meta, lsf.meta, sizeof(lsf.meta)) == 0);
        CHECK(rx_type.stream_mode);
        CHECK(rx_type.data_type == M17_DATA_VOICE);
        CHECK(rx_type.enc_type == M17_ENC_NONE);
        CHECK(rx_type.meta_type == M17_META_TEXT);
        CHECK(rx_type.can == 0);
        CHECK(!rx_type.signed_stream);

        memset(dst_text, 0, sizeof(dst_text));
        memset(src_text, 0, sizeof(src_text));
        CHECK(m17_address_decode(lsf_rx.dst, dst_text) == M17_OK);
        CHECK(m17_address_decode(lsf_rx.src, src_text) == M17_OK);
        CHECK(strcmp(dst_text, "N0CALL") == 0);
        CHECK(strcmp(src_text, "W1AW") == 0);

        /* --- M17 RX: Stream session (direct LSF) ------------------------- */
        m17_stream_rx_t rx;
        m17_stream_event_t ev;

        m17_stream_rx_init(&rx);
        CHECK(!rx.active && !rx.have_lsf);
        CHECK(m17_stream_rx_set_lsf(&rx, &lsf_rx) == M17_OK);
        CHECK(rx.active && rx.have_lsf && rx.lsf_supported &&
              !rx.lsf_from_late_entry);
        CHECK(rx.frames_received == 0 && rx.frames_decoded == 0 &&
              rx.frames_delivered == 0);

        memset(rx_payloads, 0, sizeof(rx_payloads));
        for (i = 0; i < TEST_FRAMES; i++) {
            const uint8_t *frame = tx_bytes + STREAM_OFFSET +
                                   i * M17_FRAME_BYTES;
            bool final = (i == TEST_FRAMES - 1u);
            uint16_t expect_seq =
                (uint16_t)((TX_START_SEQ + (uint16_t)i) & 0x7FFFu);
            uint16_t expect_fn =
                (uint16_t)(expect_seq | (final ? 0x8000u : 0u));

            memset(&ev, 0, sizeof(ev));
            st = m17_stream_rx_frame(&rx, frame, &ev);
            if (st != M17_OK || ev.status != M17_OK) {
                fprintf(stderr,
                        "  frame %zu: rx status=%d (%s) event status=%d\n",
                        i, st, m17_strerror(st), ev.status);
            }
            CHECK(st == M17_OK);
            CHECK(ev.sync_seen);
            CHECK(ev.frame_decoded);
            CHECK(ev.payload_valid);
            CHECK(ev.status == M17_OK);
            CHECK(ev.lsf_known);
            CHECK(ev.lsf_supported);
            CHECK(!ev.lsf_from_late_entry);
            CHECK(ev.seq == expect_seq);
            CHECK(ev.fn == expect_fn);
            CHECK(ev.end_of_stream == final);
            CHECK(ev.lich_cnt == (uint16_t)(i % 6u));
            CHECK(!ev.gap_detected);
            CHECK(ev.missed_frames == 0);
            CHECK(ev.lich_errors_total == 0);
            CHECK(memcmp(ev.payload, payloads[i], PAYLOAD_BYTES) == 0);
            memcpy(rx_payloads[i], ev.payload, PAYLOAD_BYTES);

            if (!final) {
                CHECK(rx.active && rx.have_lsf && rx.lsf_supported);
                CHECK(rx.frames_received == (uint32_t)(i + 1u));
                CHECK(rx.frames_decoded == (uint32_t)(i + 1u));
                CHECK(rx.frames_delivered == (uint32_t)(i + 1u));
            } else {
                /* End-of-stream releases the final payload, then resets. */
                CHECK(!rx.active && !rx.have_lsf);
                CHECK(rx.frames_received == 0);
                CHECK(rx.frames_decoded == 0);
                CHECK(rx.frames_delivered == 0);
            }
        }
        CHECK(memcmp(rx_payloads, payloads, sizeof(rx_payloads)) == 0);
    }

    /* --- Late-entry path: rebuild LSF from the TX LICH chunks ------------- */
    {
        m17_stream_rx_t rx_le;
        m17_stream_event_t ev;
        unsigned le_delivered = 0;
        unsigned le_late_events = 0;

        m17_stream_rx_init(&rx_le);
        for (i = 0; i < TEST_FRAMES; i++) {
            const uint8_t *frame = tx_bytes + STREAM_OFFSET +
                                   i * M17_FRAME_BYTES;
            bool final = (i == TEST_FRAMES - 1u);

            memset(&ev, 0, sizeof(ev));
            st = m17_stream_rx_frame(&rx_le, frame, &ev);
            if (i < 5u) {
                /* LICH_CNT 0..4: LSF still incomplete, payload withheld. */
                CHECK(st == M17_ERR_LATE_ENTRY);
                CHECK(ev.status == M17_ERR_LATE_ENTRY);
                CHECK(ev.sync_seen);
                CHECK(ev.frame_decoded);
                CHECK(!ev.payload_valid);
                CHECK(!ev.lsf_known);
            } else {
                /* Frame 5 carries LICH_CNT 5 and completes the six-chunk
                 * LSF; frames 5..7 are then delivered from late entry. */
                CHECK(st == M17_OK);
                CHECK(ev.status == M17_OK);
                CHECK(ev.sync_seen);
                CHECK(ev.frame_decoded);
                CHECK(ev.payload_valid);
                CHECK(ev.lsf_known);
                CHECK(ev.lsf_supported);
                CHECK(ev.lsf_from_late_entry);
                CHECK(ev.lich_cnt == (uint16_t)(i % 6u));
                CHECK(ev.end_of_stream == final);
                CHECK(memcmp(ev.payload, payloads[i], PAYLOAD_BYTES) == 0);
                le_late_events++;
                le_delivered++;
            }
        }
        CHECK(le_late_events == TEST_FRAMES - 5u);
        CHECK(le_delivered == TEST_FRAMES - 5u);
        /* Final frame had FN bit 15 set, so the session is now reset. */
        CHECK(!rx_le.active && !rx_le.have_lsf);
    }

    /* --- Codec 2 decode of the M17-received payloads ---------------------- */
    decode_payloads(dec_rx, rx_payloads, pcm_rx);
    /* M17 transport is transparent to the 128-bit Codec 2 payloads.  The
     * decoded PCM is checked statistically below: Codec 2 uses a process-
     * global PRNG for unvoiced phase synthesis, so two decode passes of the
     * same payloads are not guaranteed to be bit-identical. */
    CHECK(memcmp(rx_payloads, payloads, sizeof(rx_payloads)) == 0);

    /* --- Non-silent and correlation sanity metrics ------------------------ */
    {
        double in_rms[TEST_FRAMES];
        double base_rms[TEST_FRAMES];
        double rx_rms[TEST_FRAMES];
        double in_rms20[2u * TEST_FRAMES];
        double rx_rms20[2u * TEST_FRAMES];
        double wave_corr_block[TEST_FRAMES];
        double env_corr, env_corr20, base_env_corr;
        double wave_corr0, best_corr, base_wave_corr;
        double total_in, total_base, total_rx, ratio;
        double mean_rx = 0.0;
        double min_rms = 1e30, max_rms = 0.0;
        double min_ratio = 1e30, max_ratio = 0.0;
        int best_lag = 0;
        int all_non_silent = 1;
        int ratio_ok = 1;
        int total_ratio_ok = 1;

        for (i = 0; i < TEST_FRAMES; i++) {
            in_rms[i] = block_rms(pcm_in + i * BLOCK_SAMPLES, BLOCK_SAMPLES);
            base_rms[i] = block_rms(pcm_base + i * BLOCK_SAMPLES,
                                    BLOCK_SAMPLES);
            rx_rms[i] = block_rms(pcm_rx + i * BLOCK_SAMPLES, BLOCK_SAMPLES);
            in_rms20[2u * i] =
                block_rms(pcm_in + i * BLOCK_SAMPLES, C2_FRAME_SAMPLES);
            in_rms20[2u * i + 1u] = block_rms(
                pcm_in + i * BLOCK_SAMPLES + C2_FRAME_SAMPLES,
                C2_FRAME_SAMPLES);
            rx_rms20[2u * i] =
                block_rms(pcm_rx + i * BLOCK_SAMPLES, C2_FRAME_SAMPLES);
            rx_rms20[2u * i + 1u] = block_rms(
                pcm_rx + i * BLOCK_SAMPLES + C2_FRAME_SAMPLES,
                C2_FRAME_SAMPLES);
            wave_corr_block[i] = waveform_corr(pcm_in + i * BLOCK_SAMPLES,
                                               pcm_rx + i * BLOCK_SAMPLES,
                                               BLOCK_SAMPLES);
            mean_rx += rx_rms[i];
            if (rx_rms[i] < MIN_BLOCK_RMS)
                all_non_silent = 0;
            if (rx_rms[i] < min_rms)
                min_rms = rx_rms[i];
            if (rx_rms[i] > max_rms)
                max_rms = rx_rms[i];
            {
                double r = (in_rms[i] > 0.0) ? rx_rms[i] / in_rms[i] : 0.0;
                if (r < min_ratio)
                    min_ratio = r;
                if (r > max_ratio)
                    max_ratio = r;
                if (r < MIN_RMS_RATIO || r > MAX_RMS_RATIO)
                    ratio_ok = 0;
            }
        }
        mean_rx /= (double)TEST_FRAMES;

        env_corr = pearson(in_rms, rx_rms, TEST_FRAMES);
        env_corr20 = pearson(in_rms20, rx_rms20, 2u * TEST_FRAMES);
        base_env_corr = pearson(in_rms, base_rms, TEST_FRAMES);
        wave_corr0 = waveform_corr(pcm_in, pcm_rx, TOTAL_SAMPLES);
        base_wave_corr = waveform_corr(pcm_in, pcm_base, TOTAL_SAMPLES);
        best_corr = best_lag_corr(pcm_in, pcm_rx, TOTAL_SAMPLES, BLOCK_SAMPLES,
                                  &best_lag);
        total_in = block_rms(pcm_in, TOTAL_SAMPLES);
        total_base = block_rms(pcm_base, TOTAL_SAMPLES);
        total_rx = block_rms(pcm_rx, TOTAL_SAMPLES);
        ratio = (total_in > 0.0) ? total_rx / total_in : 0.0;
        if (ratio < TOTAL_RATIO_MIN || ratio > TOTAL_RATIO_MAX)
            total_ratio_ok = 0;

        printf("M17 voice loop: Codec 2 3200, %u frames x 40 ms = %u ms, "
               "%zu samples @ 8 kHz\n",
               (unsigned)TEST_FRAMES, (unsigned)(TEST_FRAMES * 40u),
               (size_t)TOTAL_SAMPLES);
        printf("Codec 2 native frame: %d samples / %d bits (%d bytes); "
               "%u native frames per M17 payload\n",
               C2_FRAME_SAMPLES, 64, C2_FRAME_BYTES,
               (unsigned)C2_FRAMES_PER_BLOCK);
        printf("M17 TX: %zu bytes / %zu hard symbols "
               "(preamble %u + LSF %u + %u Stream + EoT %u)\n",
               byte_len, sym_len, (unsigned)TX_PREAMBLE_SYMBOLS,
               (unsigned)M17_FRAME_SYMBOLS,
               (unsigned)(TEST_FRAMES * M17_FRAME_SYMBOLS),
               (unsigned)M17_EOT_SYMBOLS);
        printf("\n"
               "Frame  Seq     InRMS     RxRMS   Ratio  WaveCorr  InPeak\n");
        for (i = 0; i < TEST_FRAMES; i++) {
            uint16_t seq = (uint16_t)((TX_START_SEQ + (uint16_t)i) & 0x7FFFu);
            printf("  %zu    0x%04X  %7.1f  %7.1f  %6.3f  %+8.3f  %6.0f\n", i,
                   (unsigned)seq, in_rms[i], rx_rms[i], rx_rms[i] / in_rms[i],
                   wave_corr_block[i],
                   block_peak(pcm_in + i * BLOCK_SAMPLES, BLOCK_SAMPLES));
        }
        printf("\nRX block RMS: min %.1f, max %.1f, mean %.1f; "
               "total in %.1f, base %.1f, rx %.1f; total ratio %.3f\n",
               min_rms, max_rms, mean_rx, total_in, total_base, total_rx,
               ratio);
        printf("Block RMS ratio range: %.3f .. %.3f\n", min_ratio, max_ratio);
        printf("Frame-envelope Pearson correlation (input vs rx): "
               "40 ms blocks %.4f, 20 ms Codec 2 frames %.4f "
               "(direct-Codec 2 baseline 40 ms %.4f)\n",
               env_corr, env_corr20, base_env_corr);
        printf("Waveform Pearson correlation (input vs rx): zero-lag %.4f "
               "(baseline %.4f), best-lag %.4f at lag %+d samples "
               "(%+.1f ms)\n",
               wave_corr0, base_wave_corr, best_corr, best_lag,
               1000.0 * (double)best_lag / (double)SAMPLE_RATE);

        CHECK(all_non_silent);
        CHECK(ratio_ok);
        CHECK(total_ratio_ok);
        CHECK(env_corr >= MIN_ENV_CORR);
        CHECK(env_corr20 >= MIN_ENV20_CORR);
        CHECK(best_corr >= MIN_WAVE_CORR);
    }

    /* --- TX builder guards: capacity and Stream TYPE policy --------------- */
    {
        size_t short_len = 0;
        m17_lsf_t bad_lsf = lsf;
        m17_type_t bad_type = type;

        CHECK(m17_tx_build_bytes(&cfg, tx_bytes, TX_TOTAL_BYTES - 1u,
                                 &short_len) == M17_ERR_RANGE);
        CHECK(m17_tx_build_symbols(&cfg, tx_symbols, TX_TOTAL_SYMBOLS - 1u,
                                   &short_len) == M17_ERR_RANGE);

        bad_type.stream_mode = false; /* Packet mode is rejected */
        bad_lsf.type = m17_type_encode(&bad_type);
        cfg.lsf = &bad_lsf;
        CHECK(m17_tx_build_symbols(&cfg, tx_symbols, TX_TOTAL_SYMBOLS,
                                   &short_len) == M17_ERR_PACKET_MODE);

        bad_type.stream_mode = true;
        bad_type.enc_type = M17_ENC_AES; /* encrypted Stream is rejected */
        bad_lsf.type = m17_type_encode(&bad_type);
        CHECK(m17_tx_build_symbols(&cfg, tx_symbols, TX_TOTAL_SYMBOLS,
                                   &short_len) == M17_ERR_ENCRYPTED);
    }

    codec2_destroy(enc);
    codec2_destroy(dec_base);
    codec2_destroy(dec_rx);

    if (g_failures != 0) {
        printf("\nFAILED: %u checks, %u failures\n", g_checks, g_failures);
        return 1;
    }
    printf("\nPASS: %u checks, 0 failures\n", g_checks);
    return 0;
}

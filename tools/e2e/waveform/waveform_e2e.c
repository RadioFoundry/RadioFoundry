/*
 * waveform_e2e.c - Host-only TX/RX waveform-layer prototype for HF6853 cave work.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The RadioFoundry Authors
 *
 * Clean-room basis:
 *   docs/spec/clean-room/m17.md        (4FSK 4800 sym/s, RRC alpha=0.5, +/-0.8/2.4 kHz)
 *   docs/spec/clean-room/ysf.md        (C4FM 4800 sym/s, RRC alpha=0.2, wide/narrow levels)
 *   docs/spec/clean-room/dstar.md      (GMSK 4800 bit/s, h=0.5, BT~0.5, 1=positive dev)
 *   docs/spec/rt4d-multimode-tx.md     (TX design: RRC 4FSK and GMSK shaped waveforms)
 *   docs/spec/rt4d-multimode-e2e-plan.md (soft discriminator path, 4-bit samples)
 *
 * This is a host signal-processing model only. It is NOT a patched HF6853 image,
 * does not emit RF, and is not RF/hardware validation. No GPL/Lyra code or tables
 * are used; the only external dependency is libm.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846

#define FS_HZ          24000.0
#define SPS            5                 /* 24 kSa/s / 4800 sym/s */
#define SYM_RATE_HZ    4800.0

#define MAX_SYMS       4096
#define MAX_SAMPLES    32768
#define MAX_TAPS       65
#define GMSK_PAD       8                 /* padding symbols on each TX edge */

#define M17_DEV_UNIT_HZ          800.0  /* symbols +/-1,+/-3 -> +/-0.8,+/-2.4 kHz */
#define YSF_WIDE_DEV_UNIT_HZ     900.0  /* +/-0.9,+/-2.7 kHz */
#define YSF_NARROW_DEV_UNIT_HZ   450.0  /* +/-0.45,+/-1.35 kHz */
#define DSTAR_PEAK_DEV_HZ       1200.0  /* h=0.5, 4800 bit/s, NRZ +/-1 -> +/-1200 Hz */
#define DSTAR_SOFT_FULLSCALE_HZ 2400.0  /* 4-bit signed code +/-7 maps to +/-2400 Hz */

static int g_pass;
static int g_fail;

#define CHECK(cond, ...) do {                                             \
        if (cond) { g_pass++; printf("  PASS "); }                        \
        else      { g_fail++; printf("  FAIL "); }                        \
        printf(__VA_ARGS__); printf("\n");                                \
    } while (0)

/* Static scratch buffers keep the footprint obvious and avoid heap use. */
static double buf_tx[MAX_SAMPLES];
static double buf_i[MAX_SAMPLES];
static double buf_q[MAX_SAMPLES];
static double buf_est[MAX_SAMPLES];
static double buf_work[MAX_SAMPLES];
static double buf_y[MAX_SAMPLES];
static double buf_qd[MAX_SAMPLES];
static int8_t qbuf[MAX_SAMPLES];

static int8_t g_syms[MAX_SYMS];
static int8_t g_orig[MAX_SYMS];
static int8_t g_out_syms[MAX_SYMS];
static double g_soft[MAX_SYMS];
static uint8_t g_bits_a[2304];
static uint8_t g_bits_b[2304];
static uint8_t g_bits_c[2304];
static double g_soft_a[2304];
static double g_soft_b[2304];

/* ------------------------------------------------------------------------- */
/* Deterministic RNG and AWGN                                                */
/* ------------------------------------------------------------------------- */
static uint64_t g_rng = 0x9E3779B97F4A7C15ULL;

static void rng_seed(uint64_t s)
{
    g_rng = s ? s : 1u;
}

static uint64_t rng_next(void)
{
    uint64_t x = g_rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rng = x;
    return x * 2685821657736338717ULL;
}

static double rng_uniform(void)
{
    return ((double)(rng_next() >> 11) + 0.5) * (1.0 / 9007199254740992.0);
}

static double rng_gauss(void)
{
    double u1 = rng_uniform();
    double u2 = rng_uniform();
    return sqrt(-2.0 * log(u1)) * cos(2.0 * PI * u2);
}

static void add_awgn_hz(double *x, int n, double sigma_hz)
{
    for (int i = 0; i < n; i++)
        x[i] += sigma_hz * rng_gauss();
}

/* ------------------------------------------------------------------------- */
/* Symbol / dibit mapping matching the clean-room engines                    */
/* ------------------------------------------------------------------------- */
/* M17: 00->+1, 01->+3, 10->-1, 11->-3 (dibit MSB first). */
static int8_t m17_dibit_to_symbol(unsigned dibit)
{
    static const int8_t table[4] = { 1, 3, -1, -3 };
    return table[dibit & 3u];
}

/* YSF C4FM [YDS Table 3-1]: 00->+1, 01->+3, 10->-1, 11->-3. */
static int8_t ysf_dibit_to_symbol(unsigned dibit)
{
    static const int8_t table[4] = { 1, 3, -1, -3 };
    return table[dibit & 3u];
}

static void fill_random_syms(int8_t *syms, int n, int ysf)
{
    for (int i = 0; i < n; i++) {
        unsigned d = (unsigned)(rng_next() & 3u);
        syms[i] = ysf ? ysf_dibit_to_symbol(d) : m17_dibit_to_symbol(d);
    }
}

/* ------------------------------------------------------------------------- */
/* RRC pulse shaping (M17 / YSF)                                             */
/* ------------------------------------------------------------------------- */
typedef struct {
    double alpha;
    int sps;
    int ntaps;
    int center;
    double taps[MAX_TAPS];
    double energy;      /* sum taps^2, matched-filter normalisation */
} rrc_t;

static void rrc_init(rrc_t *f, double alpha, int sps, int half_syms)
{
    f->alpha = alpha;
    f->sps = sps;
    f->ntaps = 2 * half_syms * sps + 1;
    f->center = (f->ntaps - 1) / 2;
    double sum = 0.0;
    double energy = 0.0;

    for (int i = 0; i < f->ntaps; i++) {
        double t = (double)(i - f->center) / (double)sps; /* symbol periods */
        double v;
        if (fabs(t) < 1e-12) {
            v = 1.0 - alpha + 4.0 * alpha / PI;
        } else if (fabs(fabs(4.0 * alpha * t) - 1.0) < 1e-9) {
            double tt = 1.0 / (4.0 * alpha);
            v = (alpha / sqrt(2.0)) *
                ((1.0 + 2.0 / PI) * sin(PI * tt) +
                 (1.0 - 2.0 / PI) * cos(PI * tt));
        } else {
            double a = PI * t;
            v = (sin(a * (1.0 - alpha)) +
                 4.0 * alpha * t * cos(a * (1.0 + alpha))) /
                (a * (1.0 - (4.0 * alpha * t) * (4.0 * alpha * t)));
        }
        f->taps[i] = v;
        sum += v;
    }
    /* Normalise so a constant symbol stream gives unit gain (deviation). */
    for (int i = 0; i < f->ntaps; i++) {
        f->taps[i] /= sum;
        energy += f->taps[i] * f->taps[i];
    }
    f->energy = energy;
}

static int fir_conv(const double *x, int nx, const double *h, int nh, double *y)
{
    int ny = nx + nh - 1;
    for (int n = 0; n < ny; n++) {
        double acc = 0.0;
        int jmin = n - (nx - 1);
        int jmax = n;
        if (jmin < 0) jmin = 0;
        if (jmax >= nh) jmax = nh - 1;
        for (int j = jmin; j <= jmax; j++)
            acc += h[j] * x[n - j];
        y[n] = acc;
    }
    return ny;
}

/* Impulse-upsampled 4FSK frequency-deviation waveform (Hz). */
static int rrc4fsk_mod(const int8_t *syms, int ns, const rrc_t *f,
                       double dev_unit_hz, double *out)
{
    int len = (ns - 1) * f->sps + f->ntaps;
    for (int i = 0; i < len; i++) out[i] = 0.0;
    for (int k = 0; k < ns; k++) {
        double a = (double)syms[k] * dev_unit_hz;
        int base = k * f->sps;
        for (int j = 0; j < f->ntaps; j++)
            out[base + j] += a * f->taps[j];
    }
    return len;
}

static int8_t slice4(double hz, double dev_unit_hz)
{
    double u = hz / dev_unit_hz;
    if (u < -2.0) return -3;
    if (u < 0.0) return -1;
    if (u < 2.0) return 1;
    return 3;
}

/* Known-timing matched filter + 4-level slicer. */
static void rrc4fsk_rx(const double *x, int nx, int ns, const rrc_t *f,
                       double dev_unit_hz, int8_t *out_syms, double *out_soft)
{
    (void)fir_conv(x, nx, f->taps, f->ntaps, buf_y);
    for (int k = 0; k < ns; k++) {
        int idx = k * f->sps + 2 * f->center;
        double v = buf_y[idx] / f->energy;
        if (out_soft) out_soft[k] = v;
        out_syms[k] = slice4(v, dev_unit_hz);
    }
}

/* ------------------------------------------------------------------------- */
/* GMSK Gaussian frequency shaping (D-STAR)                                  */
/* ------------------------------------------------------------------------- */
typedef struct {
    double bt;
    int sps;
    int ntaps;
    int center;
    double taps[MAX_TAPS];
    double energy;
} gmsk_t;

static void gmsk_init(gmsk_t *g, double bt, int sps, int half_syms)
{
    g->bt = bt;
    g->sps = sps;
    g->ntaps = 2 * half_syms * sps + 1;
    g->center = (g->ntaps - 1) / 2;
    double sum = 0.0;
    double energy = 0.0;

    /* Gaussian impulse response h(t) ~ exp(-2 pi^2 B^2 t^2 / ln 2),
       B = BT/T; evaluated in symbol periods tau = t/T. */
    for (int i = 0; i < g->ntaps; i++) {
        double tau = (double)(i - g->center) / (double)sps;
        double v = exp(-2.0 * PI * PI * bt * bt * tau * tau / log(2.0));
        g->taps[i] = v;
        sum += v;
    }
    for (int i = 0; i < g->ntaps; i++) {
        g->taps[i] /= sum;
        energy += g->taps[i] * g->taps[i];
    }
    g->energy = energy;
}

static int gmsk_modulate(const uint8_t *bits, int nbits, const gmsk_t *g,
                         double peak_dev_hz, double *freq,
                         double *i_out, double *q_out)
{
    static double nrz[MAX_SAMPLES];
    int total_bits = nbits + 2 * GMSK_PAD;
    int nrz_len = total_bits * g->sps;

    for (int b = 0; b < total_bits; b++) {
        uint8_t bit;
        if (b < GMSK_PAD)
            bit = (uint8_t)(b & 1);
        else if (b >= GMSK_PAD + nbits)
            bit = (uint8_t)(b & 1);
        else
            bit = bits[b - GMSK_PAD] ? 1u : 0u;
        double v = bit ? 1.0 : -1.0;
        for (int j = 0; j < g->sps; j++)
            nrz[b * g->sps + j] = v;
    }

    int len = fir_conv(nrz, nrz_len, g->taps, g->ntaps, freq);
    for (int n = 0; n < len; n++) freq[n] *= peak_dev_hz;

    /* phase[n] = phase[n-1] + 2 pi f[n]/fs, so the discriminator between
       n-1 and n recovers f[n] with the same sample indexing. */
    double phase = 0.0;
    for (int n = 0; n < len; n++) {
        if (n > 0) phase += 2.0 * PI * freq[n] / FS_HZ;
        i_out[n] = cos(phase);
        q_out[n] = sin(phase);
    }
    return len;
}

/* Quadrature FM discriminator: atan2 of cross/dot I/Q products. */
static void gmsk_discriminator(const double *i_in, const double *q_in, int n,
                               double *freq_est)
{
    freq_est[0] = 0.0;
    for (int k = 1; k < n; k++) {
        double cross = q_in[k] * i_in[k - 1] - i_in[k] * q_in[k - 1];
        double dot = i_in[k] * i_in[k - 1] + q_in[k] * q_in[k - 1];
        freq_est[k] = atan2(cross, dot) * FS_HZ / (2.0 * PI);
    }
}

static void gmsk_mf_rx_float(const double *freq, int n, const gmsk_t *g,
                             int nbits, double *soft, uint8_t *bits)
{
    (void)fir_conv(freq, n, g->taps, g->ntaps, buf_y);
    for (int i = 0; i < nbits; i++) {
        int b = GMSK_PAD + i;
        int idx = b * g->sps + (g->sps - 1) / 2 + 2 * g->center;
        soft[i] = buf_y[idx];   /* sample-domain Gaussian has unit DC gain */
        bits[i] = soft[i] > 0.0 ? 1u : 0u;
    }
}

/* 4-bit signed (two's complement, -8..+7) soft discriminator sample. */
static int8_t quantize_soft4(double hz)
{
    long v = lround(hz * 7.0 / DSTAR_SOFT_FULLSCALE_HZ);
    if (v > 7) v = 7;
    if (v < -8) v = -8;
    return (int8_t)v;
}

static void gmsk_quantize(const double *freq, int n, int8_t *q)
{
    for (int k = 0; k < n; k++) q[k] = quantize_soft4(freq[k]);
}

/* Host-side RX from 4-bit soft discriminator samples: Gaussian matched filter
   and known-timing sign slicer. soft/bits are in LSB units, sign is what matters. */
static void gmsk_mf_rx_quantized(const int8_t *q, int n, const gmsk_t *g,
                                 int nbits, double *soft, uint8_t *bits)
{
    for (int k = 0; k < n; k++) buf_qd[k] = (double)q[k];
    (void)fir_conv(buf_qd, n, g->taps, g->ntaps, buf_y);
    for (int i = 0; i < nbits; i++) {
        int b = GMSK_PAD + i;
        int idx = b * g->sps + (g->sps - 1) / 2 + 2 * g->center;
        soft[i] = buf_y[idx];
        bits[i] = soft[i] > 0.0 ? 1u : 0u;
    }
}

/* ------------------------------------------------------------------------- */
/* Helpers: occupied-bandwidth sanity, error counting                         */
/* ------------------------------------------------------------------------- */
static double sum_taps(const double *h, int n)
{
    double s = 0.0;
    for (int i = 0; i < n; i++) s += h[i];
    return s;
}

static double max_sym_diff(const double *h, int n)
{
    double m = 0.0;
    for (int i = 0; i < n; i++) {
        double d = fabs(h[i] - h[n - 1 - i]);
        if (d > m) m = d;
    }
    return m;
}

/* Hann-windowed DFT power fraction below fmax (plus 2 bins for main lobe). */
static double band_power_fraction(const double *x, int n, double fmax_hz)
{
    static double ctab[2048];
    static double stab[2048];
    static double wtab[2048];
    double total = 0.0, inband = 0.0;
    double df = FS_HZ / (double)n;

    for (int i = 0; i < n; i++) {
        double a = 2.0 * PI * (double)i / (double)n;
        ctab[i] = cos(a);
        stab[i] = sin(a);
        wtab[i] = 0.5 - 0.5 * ctab[i];
    }
    for (int k = 0; k <= n / 2; k++) {
        double re = 0.0, im = 0.0;
        for (int i = 0; i < n; i++) {
            double v = x[i] * wtab[i];
            long idx = ((long)k * (long)i) % n;
            re += v * ctab[idx];
            im -= v * stab[idx];
        }
        double p = re * re + im * im;
        double weight = (k == 0 || k == n / 2) ? 1.0 : 2.0;
        total += weight * p;
        if ((double)k * df <= fmax_hz + 2.0 * df)
            inband += weight * p;
    }
    return total > 0.0 ? inband / total : 0.0;
}

static int count_sym_errors(const int8_t *a, const int8_t *b, int n)
{
    int e = 0;
    for (int i = 0; i < n; i++) if (a[i] != b[i]) e++;
    return e;
}

static int count_bit_errors(const uint8_t *a, const uint8_t *b, int n)
{
    int e = 0;
    for (int i = 0; i < n; i++) if ((a[i] != 0) != (b[i] != 0)) e++;
    return e;
}

static double max_abs_diff(const double *a, const double *b, int n)
{
    double m = 0.0;
    for (int i = 0; i < n; i++) {
        double d = fabs(a[i] - b[i]);
        if (d > m) m = d;
    }
    return m;
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                     */
/* ------------------------------------------------------------------------- */
static void test_rrc_properties_and_bandwidth(void)
{
    printf("\n[1] RRC tap properties and occupied-bandwidth sanity\n");
    rrc_t m17, ysf;
    rrc_init(&m17, 0.5, SPS, 4);
    rrc_init(&ysf, 0.2, SPS, 5);

    CHECK(m17.ntaps == 41 && ysf.ntaps == 51,
          "RRC taps: %d (alpha=0.5) / %d (alpha=0.2) at %d sps, small-footprint FIR",
          m17.ntaps, ysf.ntaps, SPS);
    CHECK(fabs(sum_taps(m17.taps, m17.ntaps) - 1.0) < 1e-12 &&
          fabs(sum_taps(ysf.taps, ysf.ntaps) - 1.0) < 1e-12,
          "RRC DC gain unity after normalisation (alpha=0.5 energy=%.4f, alpha=0.2 energy=%.4f)",
          m17.energy, ysf.energy);
    CHECK(max_sym_diff(m17.taps, m17.ntaps) < 1e-12 &&
          max_sym_diff(ysf.taps, ysf.ntaps) < 1e-12,
          "RRC taps symmetric (max asym %.3g / %.3g)",
          max_sym_diff(m17.taps, m17.ntaps), max_sym_diff(ysf.taps, ysf.ntaps));

    rng_seed(0xB0B40001ULL);
    int ns = 1600;
    fill_random_syms(g_syms, ns, 0);
    (void)rrc4fsk_mod(g_syms, ns, &m17, M17_DEV_UNIT_HZ, buf_tx);
    double f_m17 = band_power_fraction(buf_tx + 1500, 2048, 3600.0);
    double f_m17_ch = band_power_fraction(buf_tx + 1500, 2048, 4500.0);
    double f_m17_2880 = band_power_fraction(buf_tx + 1500, 2048, 2880.0);
    CHECK(f_m17 > 0.995 && f_m17_ch > 0.999,
          "M17 RRC alpha=0.5 spectrum: %.4f within +/-3600 Hz, %.5f within 9 kHz channel",
          f_m17, f_m17_ch);

    rng_seed(0xB0B40002ULL);
    fill_random_syms(g_syms, ns, 1);
    (void)rrc4fsk_mod(g_syms, ns, &ysf, YSF_WIDE_DEV_UNIT_HZ, buf_tx);
    double f_ysf = band_power_fraction(buf_tx + 1500, 2048, 2880.0);
    CHECK(f_ysf > 0.995,
          "YSF RRC alpha=0.2 spectrum: %.4f within +/-2880 Hz", f_ysf);

    /* alpha=0.2 is narrower: visibly more energy inside +/-2880 Hz than alpha=0.5. */
    CHECK(f_m17_2880 < f_ysf - 0.01,
          "alpha=0.5 vs alpha=0.2 bandwidth ordering: %.4f vs %.4f within +/-2880 Hz",
          f_m17_2880, f_ysf);
}

static void test_m17_4fsk(void)
{
    printf("\n[2] M17 RRC 4FSK (4800 sym/s, alpha=0.5, +/-0.8/2.4 kHz)\n");
    rrc_t rrc;
    rrc_init(&rrc, 0.5, SPS, 4);

    int8_t b4[4];
    for (int j = 0; j < 4; j++) {
        unsigned d = (0xB4u >> (6 - 2 * j)) & 3u;
        b4[j] = m17_dibit_to_symbol(d);
    }
    const int8_t b4_exp[4] = { -1, -3, 3, 1 };
    CHECK(memcmp(b4, b4_exp, sizeof(b4)) == 0,
          "M17 mapping byte 0xB4 -> symbols (-1,-3,+3,+1) and dibit table 00/01/10/11=+1/+3/-1/-3");

    /* Polarity/level consistency: explicit +/-3,+/-1 sequence. */
    for (int r = 0; r < 4; r++) {
        g_orig[r * 4 + 0] = 3;
        g_orig[r * 4 + 1] = 1;
        g_orig[r * 4 + 2] = -1;
        g_orig[r * 4 + 3] = -3;
    }
    int ns = 16;
    int tx_len = rrc4fsk_mod(g_orig, ns, &rrc, M17_DEV_UNIT_HZ, buf_tx);
    rrc4fsk_rx(buf_tx, tx_len, ns, &rrc, M17_DEV_UNIT_HZ, g_out_syms, g_soft);
    double level_err = 0.0;
    for (int k = 0; k < ns; k++) {
        double e = fabs(g_soft[k] - (double)g_orig[k] * M17_DEV_UNIT_HZ);
        if (e > level_err) level_err = e;
    }
    CHECK(count_sym_errors(g_orig, g_out_syms, ns) == 0 &&
          level_err < 0.02 * M17_DEV_UNIT_HZ,
          "Polarity/levels +3,+1,-1,-3 -> +2400,+800,-800,-2400 Hz (max level error %.3f Hz)",
          level_err);

    /* Deterministic random stream, noise-free. */
    ns = 1500;
    rng_seed(0x4D3137001ULL);
    fill_random_syms(g_orig, ns, 0);
    tx_len = rrc4fsk_mod(g_orig, ns, &rrc, M17_DEV_UNIT_HZ, buf_tx);
    rrc4fsk_rx(buf_tx, tx_len, ns, &rrc, M17_DEV_UNIT_HZ, g_out_syms, g_soft);
    int se = count_sym_errors(g_orig, g_out_syms, ns);
    double soft_err = 0.0;
    for (int k = 0; k < ns; k++) {
        double e = fabs(g_soft[k] - (double)g_orig[k] * M17_DEV_UNIT_HZ);
        if (e > soft_err) soft_err = e;
    }
    CHECK(se == 0 && soft_err < 0.02 * M17_DEV_UNIT_HZ,
          "Noise-free 1500-symbol round-trip: %d symbol errors, max level error %.3f Hz",
          se, soft_err);
    int levels_seen = 0;
    int seen[4] = { 0, 0, 0, 0 };
    for (int k = 0; k < ns; k++) {
        int idx = g_out_syms[k] == 3 ? 0 : g_out_syms[k] == 1 ? 1 :
                  g_out_syms[k] == -1 ? 2 : 3;
        if (!seen[idx]) { seen[idx] = 1; levels_seen++; }
    }
    CHECK(levels_seen == 4, "All four 4FSK levels observed after slicing");

    /* Modest AWGN: high SNR must be error-free, 20 dB must degrade gracefully. */
    double p_sig = 5.0 * M17_DEV_UNIT_HZ * M17_DEV_UNIT_HZ;
    rng_seed(0x4D3137002ULL);
    fill_random_syms(g_orig, ns, 0);
    tx_len = rrc4fsk_mod(g_orig, ns, &rrc, M17_DEV_UNIT_HZ, buf_tx);
    rng_seed(0xA11CE001ULL);
    add_awgn_hz(buf_tx, tx_len, sqrt(p_sig / pow(10.0, 28.0 / 10.0)));
    rrc4fsk_rx(buf_tx, tx_len, ns, &rrc, M17_DEV_UNIT_HZ, g_out_syms, NULL);
    int se_hi = count_sym_errors(g_orig, g_out_syms, ns);
    CHECK(se_hi == 0, "AWGN 28 dB SNR: %d symbol errors in %d symbols", se_hi, ns);

    tx_len = rrc4fsk_mod(g_orig, ns, &rrc, M17_DEV_UNIT_HZ, buf_tx);
    rng_seed(0xA11CE002ULL);
    add_awgn_hz(buf_tx, tx_len, sqrt(p_sig / pow(10.0, 20.0 / 10.0)));
    rrc4fsk_rx(buf_tx, tx_len, ns, &rrc, M17_DEV_UNIT_HZ, g_out_syms, NULL);
    int se_lo = count_sym_errors(g_orig, g_out_syms, ns);
    double ser_lo = (double)se_lo / (double)ns;
    CHECK(ser_lo < 0.10,
          "AWGN 20 dB SNR (modest margin): %d symbol errors, SER %.4f (< 0.10)",
          se_lo, ser_lo);
}

static void test_ysf_4fsk(void)
{
    printf("\n[3] YSF C4FM (4800 sym/s, alpha=0.2, wide/narrow levels)\n");
    rrc_t rrc;
    rrc_init(&rrc, 0.2, SPS, 5);

    /* Spec FS 40-bit 0xD471C9634D -> documented 20-symbol vector. */
    const int8_t fs_exp[20] = {
        -3, 3, 3, 1, 3, -3, 1, 3, -3, 1, -1, 3, 3, -1, 1, -3, 3, 1, -3, 3
    };
    uint64_t fs = 0xD471C9634DULL;
    for (int i = 0; i < 20; i++) {
        unsigned hi = (unsigned)((fs >> (39 - 2 * i)) & 1u);
        unsigned lo = (unsigned)((fs >> (38 - 2 * i)) & 1u);
        g_syms[i] = ysf_dibit_to_symbol((hi << 1) | lo);
    }
    CHECK(memcmp(g_syms, fs_exp, 20) == 0,
          "YSF FS 0xD471C9634D -> 20-symbol vector from clean-room spec matches");

    const double devs[2] = { YSF_WIDE_DEV_UNIT_HZ, YSF_NARROW_DEV_UNIT_HZ };
    const char *names[2] = { "wide (+/-0.9/2.7 kHz)", "narrow (+/-0.45/1.35 kHz)" };
    int ns = 1500;

    for (int m = 0; m < 2; m++) {
        rng_seed(m == 0 ? 0x59530001ULL : 0x59530002ULL);
        fill_random_syms(g_orig, ns, 1);
        int tx_len = rrc4fsk_mod(g_orig, ns, &rrc, devs[m], buf_tx);
        rrc4fsk_rx(buf_tx, tx_len, ns, &rrc, devs[m], g_out_syms, g_soft);
        int se = count_sym_errors(g_orig, g_out_syms, ns);
        double soft_err = 0.0;
        for (int k = 0; k < ns; k++) {
            double e = fabs(g_soft[k] - (double)g_orig[k] * devs[m]);
            if (e > soft_err) soft_err = e;
        }
        CHECK(se == 0 && soft_err < 0.05 * devs[m],
              "YSF %s noise-free 1500 symbols: %d errors, max level error %.3f Hz",
              names[m], se, soft_err);

        double p_sig = 5.0 * devs[m] * devs[m];
        tx_len = rrc4fsk_mod(g_orig, ns, &rrc, devs[m], buf_tx);
        rng_seed(m == 0 ? 0xA11CE101ULL : 0xA11CE102ULL);
        add_awgn_hz(buf_tx, tx_len, sqrt(p_sig / pow(10.0, 28.0 / 10.0)));
        rrc4fsk_rx(buf_tx, tx_len, ns, &rrc, devs[m], g_out_syms, NULL);
        int se_hi = count_sym_errors(g_orig, g_out_syms, ns);
        CHECK(se_hi == 0, "YSF %s AWGN 28 dB: %d symbol errors", names[m], se_hi);
    }

    /* Lower-SNR graceful-degradation check on the wide deviation set. */
    rng_seed(0x59530003ULL);
    fill_random_syms(g_orig, ns, 1);
    int tx_len = rrc4fsk_mod(g_orig, ns, &rrc, YSF_WIDE_DEV_UNIT_HZ, buf_tx);
    double p_sig = 5.0 * YSF_WIDE_DEV_UNIT_HZ * YSF_WIDE_DEV_UNIT_HZ;
    rng_seed(0xA11CE103ULL);
    add_awgn_hz(buf_tx, tx_len, sqrt(p_sig / pow(10.0, 20.0 / 10.0)));
    rrc4fsk_rx(buf_tx, tx_len, ns, &rrc, YSF_WIDE_DEV_UNIT_HZ, g_out_syms, NULL);
    int se_lo = count_sym_errors(g_orig, g_out_syms, ns);
    double ser_lo = (double)se_lo / (double)ns;
    CHECK(ser_lo < 0.10,
          "YSF wide AWGN 20 dB SNR: %d symbol errors, SER %.4f (< 0.10)",
          se_lo, ser_lo);
}

static void test_dstar_gmsk(void)
{
    printf("\n[4] D-STAR GMSK (4800 bit/s, h=0.5, BT~0.5, 1=positive deviation)\n");
    gmsk_t gm;
    gmsk_init(&gm, 0.5, SPS, 3);

    CHECK(gm.ntaps == 31 &&
          fabs(sum_taps(gm.taps, gm.ntaps) - 1.0) < 1e-12 &&
          max_sym_diff(gm.taps, gm.ntaps) < 1e-12,
          "Gaussian filter: %d taps, sum=%.12f, symmetric (energy=%.4f)",
          gm.ntaps, sum_taps(gm.taps, gm.ntaps), gm.energy);
    int pos = 1, peak = gm.center;
    for (int i = 0; i < gm.ntaps; i++) {
        if (gm.taps[i] <= 0.0) pos = 0;
        if (gm.taps[i] > gm.taps[peak]) peak = i;
    }
    CHECK(pos && peak == gm.center, "Gaussian taps positive and peak at centre tap %d", peak);

    /* Polarity test: constant all-ones vs all-zeros around a padded centre. */
    int pn = 24;
    for (int i = 0; i < pn; i++) { g_bits_a[i] = 1; g_bits_b[i] = 0; }
    int li = gmsk_modulate(g_bits_a, pn, &gm, DSTAR_PEAK_DEV_HZ, buf_tx, buf_i, buf_q);
    gmsk_discriminator(buf_i, buf_q, li, buf_est);
    int idx_mid = (GMSK_PAD + 12) * SPS + (SPS - 1) / 2 + gm.center;
    double f1_tx = buf_tx[idx_mid], f1_est = buf_est[idx_mid];
    int ll = gmsk_modulate(g_bits_b, pn, &gm, DSTAR_PEAK_DEV_HZ, buf_tx, buf_i, buf_q);
    gmsk_discriminator(buf_i, buf_q, ll, buf_est);
    double f0_tx = buf_tx[idx_mid], f0_est = buf_est[idx_mid];
    gmsk_mf_rx_float(buf_est, ll, &gm, pn, g_soft_a, g_bits_c);
    int zeros_ok = count_bit_errors(g_bits_b, g_bits_c, pn) == 0;
    (void)gmsk_modulate(g_bits_a, pn, &gm, DSTAR_PEAK_DEV_HZ, buf_tx, buf_i, buf_q);
    gmsk_discriminator(buf_i, buf_q, li, buf_est);
    gmsk_mf_rx_float(buf_est, li, &gm, pn, g_soft_a, g_bits_c);
    int ones_ok = count_bit_errors(g_bits_a, g_bits_c, pn) == 0;
    CHECK(f1_tx > 1190.0 && f1_est > 1190.0 && f0_tx < -1190.0 && f0_est < -1190.0 &&
          ones_ok && zeros_ok,
          "Bit polarity: 1 -> %+.1f Hz TX/%+.1f Hz RX, 0 -> %+.1f Hz TX/%+.1f Hz RX; all bits recovered",
          f1_tx, f1_est, f0_tx, f0_est);

    /* D-STAR opening bits: 64 alternating (starting 1) + frame sync 0x7650. */
    int nstd = 79;
    for (int i = 0; i < 64; i++) g_bits_a[i] = (uint8_t)((i & 1) ? 0 : 1);
    for (int i = 0; i < 15; i++)
        g_bits_a[64 + i] = (uint8_t)((0x7650u >> (14 - i)) & 1u);
    li = gmsk_modulate(g_bits_a, nstd, &gm, DSTAR_PEAK_DEV_HZ, buf_tx, buf_i, buf_q);
    gmsk_discriminator(buf_i, buf_q, li, buf_est);
    double disc_err = max_abs_diff(buf_tx, buf_est, li);
    CHECK(disc_err < 0.05,
          "Quadrature discriminator recovers TX frequency waveform (max error %.4g Hz over %d samples)",
          disc_err, li);
    gmsk_mf_rx_float(buf_est, li, &gm, nstd, g_soft_a, g_bits_b);
    int be_std = count_bit_errors(g_bits_a, g_bits_b, nstd);
    CHECK(be_std == 0,
          "Preamble(64 alternating)+frame sync 0x7650: %d bit errors via discriminator+MF+slice",
          be_std);

    /* Larger deterministic random payload, noise-free, float and 4-bit soft. */
    int nbits = 1500;
    rng_seed(0xD57A2001ULL);
    for (int i = 0; i < nbits; i++) g_bits_a[i] = (uint8_t)(rng_next() & 1u);
    li = gmsk_modulate(g_bits_a, nbits, &gm, DSTAR_PEAK_DEV_HZ, buf_tx, buf_i, buf_q);
    gmsk_discriminator(buf_i, buf_q, li, buf_est);
    gmsk_mf_rx_float(buf_est, li, &gm, nbits, g_soft_a, g_bits_b);
    int be_float = count_bit_errors(g_bits_a, g_bits_b, nbits);
    CHECK(be_float == 0,
          "Noise-free %d random bits (float discriminator/MF): %d bit errors",
          nbits, be_float);

    gmsk_quantize(buf_est, li, qbuf);
    int qmin = 127, qmax = -128, qmaxabs = 0, qnz = 0;
    for (int k = 0; k < li; k++) {
        int v = qbuf[k];
        if (v < qmin) qmin = v;
        if (v > qmax) qmax = v;
        if (abs(v) > qmaxabs) qmaxabs = abs(v);
        if (v != 0) qnz++;
    }
    CHECK(qmin >= -8 && qmax <= 7 && qmaxabs >= 3 && qnz > 0,
          "4-bit signed soft quantization at 24 kSa/s: range [%d,%d], max |q|=%d, nonzero %d/%d",
          qmin, qmax, qmaxabs, qnz, li);
    gmsk_mf_rx_quantized(qbuf, li, &gm, nbits, g_soft_b, g_bits_c);
    int be_quant = count_bit_errors(g_bits_a, g_bits_c, nbits);
    CHECK(be_quant == 0,
          "Noise-free round-trip through 4-bit soft discriminator samples: %d bit errors",
          be_quant);

    /* Modest AWGN added to discriminator output (host baseband noise model). */
    double sigma_hi = DSTAR_PEAK_DEV_HZ / pow(10.0, 10.0 / 20.0);
    memcpy(buf_work, buf_est, (size_t)li * sizeof(double));
    rng_seed(0xA11CE201ULL);
    add_awgn_hz(buf_work, li, sigma_hi);
    gmsk_mf_rx_float(buf_work, li, &gm, nbits, g_soft_a, g_bits_b);
    int be_hi_f = count_bit_errors(g_bits_a, g_bits_b, nbits);
    gmsk_quantize(buf_work, li, qbuf);
    gmsk_mf_rx_quantized(qbuf, li, &gm, nbits, g_soft_b, g_bits_c);
    int be_hi_q = count_bit_errors(g_bits_a, g_bits_c, nbits);
    CHECK(be_hi_f == 0 && be_hi_q == 0,
          "AWGN 10 dB SNR: float %d bit errors, 4-bit soft %d bit errors in %d bits",
          be_hi_f, be_hi_q, nbits);

    double sigma_lo = DSTAR_PEAK_DEV_HZ;
    memcpy(buf_work, buf_est, (size_t)li * sizeof(double));
    rng_seed(0xA11CE202ULL);
    add_awgn_hz(buf_work, li, sigma_lo);
    gmsk_mf_rx_float(buf_work, li, &gm, nbits, g_soft_a, g_bits_b);
    int be_lo_f = count_bit_errors(g_bits_a, g_bits_b, nbits);
    gmsk_quantize(buf_work, li, qbuf);
    gmsk_mf_rx_quantized(qbuf, li, &gm, nbits, g_soft_b, g_bits_c);
    int be_lo_q = count_bit_errors(g_bits_a, g_bits_c, nbits);
    double ber_f = (double)be_lo_f / (double)nbits;
    double ber_q = (double)be_lo_q / (double)nbits;
    CHECK(ber_f < 0.08 && ber_q < 0.12,
          "AWGN 0 dB SNR: float BER %.4f (%d errors), 4-bit soft BER %.4f (%d errors)",
          ber_f, be_lo_f, ber_q, be_lo_q);
}

int main(void)
{
    printf("Host-only TX/RX waveform prototype (fs=%.0f Hz, %d sps, 4800 sym/s)\n",
           FS_HZ, SPS);
    printf("NOT a patched HF6853 image and NOT RF/hardware validation.\n");

    test_rrc_properties_and_bandwidth();
    test_m17_4fsk();
    test_ysf_4fsk();
    test_dstar_gmsk();

    printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

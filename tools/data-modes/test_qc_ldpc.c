/*
 * SPDX-License-Identifier: MIT
 * test_qc_ldpc.c - host verification and AWGN waterfall for qc_ldpc
 *
 * Original test code for the RadioFoundry RT-4D host prototype.
 * Everything here is synthetic (our own matrices, PRNG and channel model).
 */
#include "qc_ldpc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_SNR_POINTS 16
#define MAX_ERR_POS 512

typedef struct {
    uint64_t s;
} rng_t;

static uint64_t rng_next(rng_t *r)
{
    uint64_t z = (r->s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static double rng_uniform(rng_t *r)
{
    /* (0,1) with 53 bits of resolution. */
    return (((rng_next(r) >> 11) + 0.5) * (1.0 / 9007199254740992.0));
}

static double rng_gauss(rng_t *r)
{
    double u1 = rng_uniform(r);
    double u2 = rng_uniform(r);
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586476925286766559 * u2);
}

static void random_bits(rng_t *r, uint8_t *bits, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        bits[i] = (uint8_t)(rng_next(r) >> 63);
    }
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}

static int check_syndrome(const qc_ldpc_code *code, const uint8_t *cw)
{
    int r, e;
    for (r = 0; r < code->m; r++) {
        uint8_t s = 0;
        for (e = code->row_ptr[r]; e < code->row_ptr[r + 1]; e++) {
            s ^= (uint8_t)(cw[code->col_idx[e]] & 1u);
        }
        if (s) return -1;
    }
    return 0;
}

static qc_ldpc_rate_t other_rate(int idx)
{
    return idx == 0 ? QC_LDPC_RATE_1_2 : QC_LDPC_RATE_3_4;
}

static const char *rate_name(qc_ldpc_rate_t rate)
{
    return rate == QC_LDPC_RATE_1_2 ? "1/2" : "3/4";
}

static qc_ldpc_config_t make_config(qc_ldpc_rate_t rate, int max_iter,
                                    int norm_scale_q8, int norm_offset)
{
    qc_ldpc_config_t cfg;
    cfg.rate = rate;
    cfg.max_iter = max_iter;
    cfg.norm_scale_q8 = norm_scale_q8;
    cfg.norm_offset = norm_offset;
    return cfg;
}

static int run_noiseless_test(qc_ldpc_code *code, rng_t *rng, int trials)
{
    uint8_t msg[QC_LDPC_MAX_K], cw[QC_LDPC_N], dec[QC_LDPC_N];
    int8_t llr[QC_LDPC_N];
    int t, fails = 0, sys_fails = 0, enc_syndrome_fails = 0;
    long iter_sum = 0;
    int max_iter_seen = 0;

    for (t = 0; t < trials; t++) {
        qc_ldpc_result_t res;
        random_bits(rng, msg, code->k);
        if (qc_ldpc_encode(code, msg, cw) != 0) { fails++; continue; }
        if (memcmp(msg, cw, (size_t)code->k) != 0) sys_fails++;
        if (check_syndrome(code, cw) != 0) enc_syndrome_fails++;
        qc_ldpc_bits_to_llr(cw, llr, code->n, 48);
        res = qc_ldpc_decode(code, llr, dec, code->max_iter);
        iter_sum += res.iterations;
        if (res.iterations > max_iter_seen) max_iter_seen = res.iterations;
        if (!res.converged || memcmp(cw, dec, (size_t)code->n) != 0) fails++;
    }
    printf("rate %s noiseless: %d trials, decode_fail=%d systematic_fail=%d "
           "encode_syndrome_fail=%d avg_iter=%.2f max_iter=%d\n",
           rate_name((qc_ldpc_rate_t)code->rate), trials, fails, sys_fails,
           enc_syndrome_fails,
           trials ? (double)iter_sum / trials : 0.0, max_iter_seen);
    return (fails || sys_fails || enc_syndrome_fails) ? -1 : 0;
}

static int run_error_injection(qc_ldpc_code *code, rng_t *rng, int trials,
                               int8_t hard_mag)
{
    static const int err_counts[] = { 1, 2, 3, 4, 8, 16, 32 };
    int ei, failed = 0;

    printf("rate %s error injection (random distinct bit flips, hard LLR +/-%d, "
           "%d trials each):\n", rate_name((qc_ldpc_rate_t)code->rate),
           (int)hard_mag, trials);
    printf("  errors  corrected  correction_rate\n");
    for (ei = 0; ei < (int)(sizeof(err_counts) / sizeof(err_counts[0])); ei++) {
        int e = err_counts[ei];
        int t, ok = 0;
        for (t = 0; t < trials; t++) {
            uint8_t msg[QC_LDPC_MAX_K], cw[QC_LDPC_N], rx[QC_LDPC_N];
            uint8_t dec[QC_LDPC_N];
            int8_t llr[QC_LDPC_N];
            int pos[MAX_ERR_POS];
            int chosen = 0, i, j;
            qc_ldpc_result_t res;

            random_bits(rng, msg, code->k);
            (void)qc_ldpc_encode(code, msg, cw);
            memcpy(rx, cw, (size_t)code->n);
            for (i = 0; i < e; i++) {
                int p;
                int duplicate;
                do {
                    p = (int)(rng_next(rng) % (uint64_t)code->n);
                    duplicate = 0;
                    for (j = 0; j < chosen; j++) {
                        if (pos[j] == p) { duplicate = 1; break; }
                    }
                } while (duplicate);
                pos[chosen++] = p;
                rx[p] ^= 1u;
            }
            qc_ldpc_bits_to_llr(rx, llr, code->n, hard_mag);
            res = qc_ldpc_decode(code, llr, dec, code->max_iter);
            if (res.converged && memcmp(dec, cw, (size_t)code->n) == 0) ok++;
        }
        printf("  %6d  %9d  %13.4f\n", e, ok, trials ? (double)ok / trials : 0.0);
        if (e <= 2 && ok != trials) failed = 1;
    }
    return failed ? -1 : 0;
}

typedef struct {
    int blocks;
    long bit_errors;
    long frame_errors;
    long iter_sum;
    int converged;
    double time_sec;
} awgn_stats_t;

static int parse_snr_list(const char *text, double *snr, int max_n)
{
    char *copy, *tok, *save = NULL;
    int n = 0;
    copy = (char *)malloc(strlen(text) + 1);
    if (!copy) return -1;
    strcpy(copy, text);
    for (tok = strtok_r(copy, ",", &save); tok;
         tok = strtok_r(NULL, ",", &save)) {
        if (n >= max_n) break;
        snr[n++] = atof(tok);
    }
    free(copy);
    return n;
}

static void run_awgn_point(qc_ldpc_code *code, rng_t *rng, double snr_db,
                           int blocks, double llr_scale, int8_t hard_mag,
                           double rate, awgn_stats_t *soft,
                           awgn_stats_t *hard)
{
    uint8_t msg[QC_LDPC_MAX_K], cw[QC_LDPC_N];
    uint8_t rx_hard[QC_LDPC_N], dec[QC_LDPC_N];
    int8_t soft_llr[QC_LDPC_N], hard_llr[QC_LDPC_N];
    double ebno_lin = pow(10.0, snr_db / 10.0);
    double sigma2 = 1.0 / (2.0 * rate * ebno_lin);
    double sigma = sqrt(sigma2);
    double t_soft = 0.0, t_hard = 0.0;
    int b, i;

    memset(soft, 0, sizeof(*soft));
    memset(hard, 0, sizeof(*hard));
    soft->blocks = blocks;
    hard->blocks = blocks;

    for (b = 0; b < blocks; b++) {
        qc_ldpc_result_t rs, rh;
        double t0;

        random_bits(rng, msg, code->k);
        (void)qc_ldpc_encode(code, msg, cw);
        for (i = 0; i < code->n; i++) {
            double x = cw[i] ? -1.0 : 1.0;
            double y = x + sigma * rng_gauss(rng);
            double llr = qc_ldpc_bpsk_llr(y, sigma2);
            soft_llr[i] = qc_ldpc_llr_quantize(llr, llr_scale);
            rx_hard[i] = (y < 0.0) ? 1u : 0u;
            hard_llr[i] = rx_hard[i] ? (int8_t)(-hard_mag) : hard_mag;
        }

        t0 = now_sec();
        rs = qc_ldpc_decode(code, soft_llr, dec, code->max_iter);
        t_soft += now_sec() - t0;
        soft->iter_sum += rs.iterations;
        soft->converged += rs.converged;
        {
            int frame_bad = 0;
            for (i = 0; i < code->n; i++) {
                int bad = ((dec[i] & 1u) != cw[i]);
                soft->bit_errors += bad;
                frame_bad |= bad;
            }
            soft->frame_errors += frame_bad;
        }

        t0 = now_sec();
        rh = qc_ldpc_decode(code, hard_llr, dec, code->max_iter);
        t_hard += now_sec() - t0;
        hard->iter_sum += rh.iterations;
        hard->converged += rh.converged;
        {
            int frame_bad = 0;
            for (i = 0; i < code->n; i++) {
                int bad = ((dec[i] & 1u) != cw[i]);
                hard->bit_errors += bad;
                frame_bad |= bad;
            }
            hard->frame_errors += frame_bad;
        }
    }
    soft->time_sec = t_soft;
    hard->time_sec = t_hard;
}

static void print_awgn_header(qc_ldpc_rate_t rate, int blocks, double llr_scale,
                              const qc_ldpc_code *code)
{
    printf("\nrate %s AWGN waterfall: %d blocks/point, soft LLR scale=%.2f, "
           "max_iter=%d, norm_scale_q8=%d, norm_offset=%d\n",
           rate_name(rate), blocks, llr_scale, code->max_iter,
           code->norm_scale_q8, code->norm_offset);
    printf("  Eb/N0   input    BER        FER      avg_iter  conv%%   decode_us/blk\n");
}

static void print_awgn_row(double snr_db, const char *label,
                           const awgn_stats_t *s)
{
    double bits = (double)s->blocks * QC_LDPC_N;
    printf("  %6.2f  %-5s  %.3e  %.4e  %7.2f  %6.1f  %8.1f\n",
           snr_db, label,
           bits > 0.0 ? (double)s->bit_errors / bits : 0.0,
           s->blocks > 0 ? (double)s->frame_errors / s->blocks : 0.0,
           s->blocks > 0 ? (double)s->iter_sum / s->blocks : 0.0,
           s->blocks > 0 ? 100.0 * s->converged / s->blocks : 0.0,
           s->blocks > 0 ? 1e6 * s->time_sec / s->blocks : 0.0);
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [--blocks N] [--trials N] [--err-trials N]\n"
            "          [--seed N] [--max-iter N] [--llr-scale F]\n"
            "          [--norm-scale-q8 N] [--offset N] [--hard-mag N]\n"
            "          [--rate 1/2|3/4|all] [--snr-half LIST] [--snr-34 LIST]\n",
            prog);
}

int main(int argc, char **argv)
{
    static qc_ldpc_code code_half, code_34;
    int blocks = 1000;
    int trials = 1000;
    int err_trials = 500;
    uint64_t seed = 0x52543444ULL; /* "RT4D" */
    int max_iter = QC_LDPC_DEFAULT_MAX_ITER;
    int norm_scale_q8 = QC_LDPC_DEFAULT_NORM_SCALE_Q8;
    int norm_offset = QC_LDPC_DEFAULT_NORM_OFFSET;
    int hard_mag = 64;
    double llr_scale = 8.0;
    const char *rate_sel = "all";
    double snr_half[MAX_SNR_POINTS] = { 1.0, 1.5, 2.0, 2.5, 3.0,
                                        3.5, 4.0, 4.5, 5.0 };
    double snr_34[MAX_SNR_POINTS] = { 2.0, 2.5, 3.0, 3.5, 4.0,
                                      4.5, 5.0, 5.5, 6.0 };
    int n_half = 9, n_34 = 9;
    int i, do_half, do_34, failures = 0;
    rng_t rng;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--blocks") == 0 && i + 1 < argc) {
            blocks = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--trials") == 0 && i + 1 < argc) {
            trials = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--err-trials") == 0 && i + 1 < argc) {
            err_trials = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--max-iter") == 0 && i + 1 < argc) {
            max_iter = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--llr-scale") == 0 && i + 1 < argc) {
            llr_scale = atof(argv[++i]);
        } else if (strcmp(argv[i], "--norm-scale-q8") == 0 && i + 1 < argc) {
            norm_scale_q8 = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--offset") == 0 && i + 1 < argc) {
            norm_offset = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--hard-mag") == 0 && i + 1 < argc) {
            hard_mag = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
            rate_sel = argv[++i];
        } else if (strcmp(argv[i], "--snr-half") == 0 && i + 1 < argc) {
            n_half = parse_snr_list(argv[++i], snr_half, MAX_SNR_POINTS);
        } else if (strcmp(argv[i], "--snr-34") == 0 && i + 1 < argc) {
            n_34 = parse_snr_list(argv[++i], snr_34, MAX_SNR_POINTS);
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (blocks < 1 || trials < 1 || err_trials < 1 || n_half < 1 || n_34 < 1) {
        usage(argv[0]);
        return 2;
    }
    if (hard_mag < 0) hard_mag = -hard_mag;
    if (hard_mag > QC_LDPC_LLR_MAX) hard_mag = QC_LDPC_LLR_MAX;

    do_half = (strcmp(rate_sel, "all") == 0 || strcmp(rate_sel, "1/2") == 0);
    do_34 = (strcmp(rate_sel, "all") == 0 || strcmp(rate_sel, "3/4") == 0);
    if (!do_half && !do_34) { usage(argv[0]); return 2; }

    if (do_half) {
        qc_ldpc_config_t cfg = make_config(QC_LDPC_RATE_1_2, max_iter,
                                           norm_scale_q8, norm_offset);
        if (qc_ldpc_init(&code_half, &cfg) != 0) {
            fprintf(stderr, "init failed for rate 1/2\n");
            return 1;
        }
    }
    if (do_34) {
        qc_ldpc_config_t cfg = make_config(QC_LDPC_RATE_3_4, max_iter,
                                           norm_scale_q8, norm_offset);
        if (qc_ldpc_init(&code_34, &cfg) != 0) {
            fprintf(stderr, "init failed for rate 3/4\n");
            return 1;
        }
    }

    printf("qc_ldpc host test: Z=32, N=512, max_iter=%d, norm_scale_q8=%d, "
           "offset=%d, llr_scale=%.2f\n", max_iter, norm_scale_q8,
           norm_offset, llr_scale);

    for (i = 0; i < 2; i++) {
        qc_ldpc_rate_t rate = other_rate(i);
        qc_ldpc_code *code;
        double *snr;
        int n_snr;
        int j;

        if (rate == QC_LDPC_RATE_1_2) {
            if (!do_half) continue;
            code = &code_half; snr = snr_half; n_snr = n_half;
        } else {
            if (!do_34) continue;
            code = &code_34; snr = snr_34; n_snr = n_34;
        }
        rng.s = seed ^ ((rate == QC_LDPC_RATE_1_2) ? 0x1111ULL : 0x2222ULL);
        if (run_noiseless_test(code, &rng, trials) != 0) failures++;
        rng.s = seed ^ ((rate == QC_LDPC_RATE_1_2) ? 0x3333ULL : 0x4444ULL);
        if (run_error_injection(code, &rng, err_trials, (int8_t)hard_mag) != 0)
            failures++;

        print_awgn_header(rate, blocks, llr_scale, code);
        rng.s = seed ^ ((rate == QC_LDPC_RATE_1_2) ? 0x5555ULL : 0x6666ULL);
        for (j = 0; j < n_snr; j++) {
            awgn_stats_t soft, hard;
            double rate_f = (double)code->k / (double)code->n;
            run_awgn_point(code, &rng, snr[j], blocks, llr_scale,
                           (int8_t)hard_mag, rate_f, &soft, &hard);
            print_awgn_row(snr[j], "soft", &soft);
            print_awgn_row(snr[j], "hard", &hard);
        }
    }

    if (failures) {
        printf("\nRESULT: %d noiseless failure group(s)\n", failures);
        return 1;
    }
    printf("\nRESULT: noiseless encode/decode checks passed\n");
    return 0;
}

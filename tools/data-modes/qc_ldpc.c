/*
 * SPDX-License-Identifier: MIT
 * qc_ldpc.c - clean-room short-block QC-LDPC encoder / layered min-sum decoder
 *
 * Original implementation for the RadioFoundry RT-4D host prototype.
 * See README.md and qc_ldpc_matrices.h for construction and provenance.
 */
#include "qc_ldpc.h"
#include "qc_ldpc_matrices.h"

#include <string.h>

#define QC_AUG_WORDS 8  /* N=512 bits = 8 uint64 words for [P | A] */

static int8_t sat8(int v)
{
    if (v > QC_LDPC_LLR_MAX) return QC_LDPC_LLR_MAX;
    if (v < -QC_LDPC_LLR_MAX) return -QC_LDPC_LLR_MAX;
    return (int8_t)v;
}

static int16_t sat_post(int v)
{
    /* Wide enough to keep soft information, narrow enough to avoid overflow. */
    if (v > 2047) return 2047;
    if (v < -2047) return -2047;
    return (int16_t)v;
}

static int normalize_magnitude(int mag, int scale_q8, int offset)
{
    int v = (mag * scale_q8 + 128) >> 8;
    v -= offset;
    if (v < 0) v = 0;
    if (v > QC_LDPC_LLR_MAX) v = QC_LDPC_LLR_MAX;
    return v;
}

int qc_ldpc_init(qc_ldpc_code *code, const qc_ldpc_config_t *cfg)
{
    uint64_t aug[QC_LDPC_MAX_M][QC_AUG_WORDS];
    int e;
    int r, c, i, j, w;

    if (!code || !cfg) return -1;
    memset(code, 0, sizeof(*code));

    code->rate = (int)cfg->rate;
    if (cfg->rate == QC_LDPC_RATE_1_2) {
        code->mb = 8; code->nb = 16; code->kb = 8;
        code->k = 256; code->m = 256; code->mwords = 4;
        memcpy(code->base, qc_ldpc_base_1_2, sizeof(qc_ldpc_base_1_2));
    } else if (cfg->rate == QC_LDPC_RATE_3_4) {
        code->mb = 4; code->nb = 16; code->kb = 12;
        code->k = 384; code->m = 128; code->mwords = 2;
        memcpy(code->base, qc_ldpc_base_3_4,
               sizeof(qc_ldpc_base_3_4));
    } else {
        return -1;
    }
    code->n = QC_LDPC_N;
    code->max_iter = (cfg->max_iter > 0) ? cfg->max_iter
                                          : QC_LDPC_DEFAULT_MAX_ITER;
    code->norm_scale_q8 = (cfg->norm_scale_q8 > 0) ? cfg->norm_scale_q8
                                                   : QC_LDPC_DEFAULT_NORM_SCALE_Q8;
    code->norm_offset = (cfg->norm_offset > 0) ? cfg->norm_offset : 0;
    if (code->norm_scale_q8 > 256) code->norm_scale_q8 = 256;

    /* Lift the base matrix: block (br,bc) with shift s connects lifted check
     * br*Z + t to lifted variable bc*Z + ((t + s) mod Z). */
    e = 0;
    for (r = 0; r < code->mb; r++) {
        for (i = 0; i < QC_LDPC_Z; i++) {
            int lifted_row = r * QC_LDPC_Z + i;
            code->row_ptr[lifted_row] = (uint16_t)e;
            for (c = 0; c < code->nb; c++) {
                int s = code->base[r][c];
                if (s < 0) continue;
                if (e >= QC_LDPC_MAX_E) return -1;
                code->col_idx[e++] = (uint16_t)(c * QC_LDPC_Z +
                                                ((i + s) % QC_LDPC_Z));
            }
        }
    }
    code->row_ptr[code->m] = (uint16_t)e;

    /* Build augmented matrix [P | A], P = parity columns, A = info columns. */
    memset(aug, 0, sizeof(aug));
    for (r = 0; r < code->m; r++) {
        int start = code->row_ptr[r];
        int end = code->row_ptr[r + 1];
        for (e = start; e < end; e++) {
            c = code->col_idx[e];
            int pos = (c < code->k) ? (code->m + c) : (c - code->k);
            aug[r][pos >> 6] |= (uint64_t)1 << (pos & 63);
        }
    }

    /* Gauss-Jordan over GF(2): reduce P to identity, leaving P^-1 A. */
    for (c = 0; c < code->m; c++) {
        int pivot = -1;
        for (r = c; r < code->m; r++) {
            if ((aug[r][c >> 6] >> (c & 63)) & 1ULL) {
                pivot = r;
                break;
            }
        }
        if (pivot < 0) return -1;   /* singular parity part */
        if (pivot != c) {
            for (w = 0; w < QC_AUG_WORDS; w++) {
                uint64_t tmp = aug[c][w];
                aug[c][w] = aug[pivot][w];
                aug[pivot][w] = tmp;
            }
        }
        for (r = 0; r < code->m; r++) {
            if (r == c) continue;
            if (((aug[r][c >> 6] >> (c & 63)) & 1ULL) == 0) continue;
            for (w = 0; w < QC_AUG_WORDS; w++) {
                aug[r][w] ^= aug[c][w];
            }
        }
    }

    /* Transpose X = P^-1 A (m x k) into encoder rows (k rows of m parity bits). */
    for (i = 0; i < code->k; i++) {
        int pos = code->m + i;
        int bit_word = pos >> 6;
        uint64_t bit_mask = (uint64_t)1 << (pos & 63);
        for (j = 0; j < code->m; j++) {
            if (aug[j][bit_word] & bit_mask) {
                code->enc_rows[i * QC_LDPC_MAX_MWORDS + (j >> 6)] |=
                    (uint64_t)1 << (j & 63);
            }
        }
    }
    return 0;
}

int qc_ldpc_encode(const qc_ldpc_code *code, const uint8_t *msg,
                   uint8_t *codeword)
{
    uint64_t parity[QC_LDPC_MAX_MWORDS];
    int i, j, w;

    if (!code || !msg || !codeword) return -1;
    memmove(codeword, msg, (size_t)code->k);
    memset(parity, 0, sizeof(parity));
    for (i = 0; i < code->k; i++) {
        if ((codeword[i] & 1u) == 0) continue;
        const uint64_t *row = &code->enc_rows[i * QC_LDPC_MAX_MWORDS];
        for (w = 0; w < code->mwords; w++) {
            parity[w] ^= row[w];
        }
    }
    for (j = 0; j < code->m; j++) {
        codeword[code->k + j] =
            (uint8_t)((parity[j >> 6] >> (j & 63)) & 1ULL);
    }
    return 0;
}

qc_ldpc_result_t qc_ldpc_decode(qc_ldpc_code *code, const int8_t *llr,
                                uint8_t *hard_out, int max_iter)
{
    qc_ldpc_result_t result = { 0, 0 };
    int iter, r, c, e, k;

    if (!code || !llr || !hard_out) return result;
    if (max_iter <= 0) max_iter = code->max_iter;

    for (c = 0; c < code->n; c++) {
        int v = llr[c];
        if (v < -QC_LDPC_LLR_MAX) v = -QC_LDPC_LLR_MAX;
        if (v > QC_LDPC_LLR_MAX) v = QC_LDPC_LLR_MAX;
        code->post[c] = (int16_t)v;
    }
    memset(code->c2v, 0, (size_t)code->row_ptr[code->m]);

    for (iter = 1; iter <= max_iter; iter++) {
        int converged = 1;

        for (r = 0; r < code->m; r++) {
            int start = code->row_ptr[r];
            int end = code->row_ptr[r + 1];
            int deg = end - start;
            uint8_t neg[QC_LDPC_MAX_ROW_DEG];
            int sign = 0;
            int min1 = QC_LDPC_LLR_MAX;
            int min2 = QC_LDPC_LLR_MAX;
            int min_idx = -1;
            int norm1, norm2;

            if (deg <= 0 || deg > QC_LDPC_MAX_ROW_DEG) continue;

            /* Variable-to-check messages and first/second minimum. */
            for (k = 0; k < deg; k++) {
                int v = (int)code->post[code->col_idx[start + k]] -
                        (int)code->c2v[start + k];
                int a;
                v = sat8(v);
                neg[k] = (v < 0) ? 1u : 0u;
                sign ^= neg[k];
                a = (v < 0) ? -v : v;
                if (a < min1) {
                    min2 = min1;
                    min1 = a;
                    min_idx = k;
                } else if (a < min2) {
                    min2 = a;
                }
            }

            norm1 = normalize_magnitude(min1, code->norm_scale_q8,
                                        code->norm_offset);
            norm2 = normalize_magnitude(min2, code->norm_scale_q8,
                                        code->norm_offset);

            /* Check-to-variable update and layered posterior update. */
            for (k = 0; k < deg; k++) {
                e = start + k;
                c = code->col_idx[e];
                int mag = (k == min_idx) ? norm2 : norm1;
                int edge_neg = sign ^ neg[k];
                int new_msg = edge_neg ? -mag : mag;
                int old_msg = code->c2v[e];
                int new_post = (int)code->post[c] + new_msg - old_msg;
                code->post[c] = sat_post(new_post);
                code->c2v[e] = (int8_t)new_msg;
            }
        }

        /* Hard decision and syndrome check once per full iteration. */
        for (c = 0; c < code->n; c++) {
            hard_out[c] = (code->post[c] < 0) ? 1u : 0u;
        }
        for (r = 0; r < code->m && converged; r++) {
            int start = code->row_ptr[r];
            int end = code->row_ptr[r + 1];
            uint8_t synd = 0;
            for (e = start; e < end; e++) {
                synd ^= hard_out[code->col_idx[e]];
            }
            if (synd) converged = 0;
        }
        result.iterations = iter;
        if (converged) {
            result.converged = 1;
            break;
        }
    }
    return result;
}

int8_t qc_ldpc_llr_quantize(double llr, double scale)
{
    double v = llr * scale;
    if (v >= (double)QC_LDPC_LLR_MAX) return QC_LDPC_LLR_MAX;
    if (v <= -(double)QC_LDPC_LLR_MAX) return -QC_LDPC_LLR_MAX;
    return (int8_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
}

void qc_ldpc_bits_to_llr(const uint8_t *bits, int8_t *llr, int n,
                         int8_t magnitude)
{
    int i;
    int mag = magnitude;
    if (mag < 0) mag = -mag;
    if (mag > QC_LDPC_LLR_MAX) mag = QC_LDPC_LLR_MAX;
    for (i = 0; i < n; i++) {
        llr[i] = (bits[i] & 1u) ? (int8_t)(-mag) : (int8_t)mag;
    }
}

void qc_ldpc_llr_to_bits(const int8_t *llr, uint8_t *bits, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        bits[i] = (llr[i] < 0) ? 1u : 0u;
    }
}

double qc_ldpc_bpsk_llr(double received, double noise_variance)
{
    if (noise_variance <= 0.0) return 0.0;
    return 2.0 * received / noise_variance;
}

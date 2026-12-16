/*
 * SPDX-License-Identifier: MIT
 * qc_ldpc.h - clean-room short-block QC-LDPC prototype for RadioFoundry RT-4D
 *
 * Original code written for this prototype.  No GPL or third-party LDPC
 * tables/implementations were used.  This is a host prototype, not a
 * standardized or interoperable mode.
 */
#ifndef QC_LDPC_H
#define QC_LDPC_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QC_LDPC_Z               32
#define QC_LDPC_N               512
#define QC_LDPC_MAX_M           256
#define QC_LDPC_MAX_K           384
#define QC_LDPC_MAX_MB          8
#define QC_LDPC_MAX_NB          16
#define QC_LDPC_MAX_E           2048
#define QC_LDPC_MAX_MWORDS      4     /* 256 parity bits / 64 */
#define QC_LDPC_MAX_ROW_DEG     16    /* one lifted edge per nonzero base column */

#define QC_LDPC_LLR_MAX         127
#define QC_LDPC_DEFAULT_MAX_ITER 24
#define QC_LDPC_DEFAULT_NORM_SCALE_Q8 192   /* 0.75 in Q8.8 */
#define QC_LDPC_DEFAULT_NORM_OFFSET   0

typedef enum {
    QC_LDPC_RATE_1_2 = 0,       /* N=512, K=256, M=256, base 8x16 */
    QC_LDPC_RATE_3_4 = 1        /* N=512, K=384, M=128, base 4x16 */
} qc_ldpc_rate_t;

typedef struct {
    qc_ldpc_rate_t rate;
    int max_iter;          /* <= 0: use QC_LDPC_DEFAULT_MAX_ITER */
    int norm_scale_q8;     /* <= 0: use default 0.75; 256 = 1.0 */
    int norm_offset;       /* >= 0: extra offset after scaling */
} qc_ldpc_config_t;

typedef struct {
    int iterations;        /* full layered iterations performed, 1..max_iter */
    int converged;         /* 1 if the final hard decision satisfies H*c=0 */
} qc_ldpc_result_t;

/*
 * Codec instance.  It holds the small lifted parity-check graph, a packed
 * systematic encoder table, and decoder work arrays.  One instance is not
 * re-entrant; use one instance per concurrent decoder.
 *
 * Memory is intentionally modest for a host prototype (about 22 KiB for the
 * struct), but it has not been optimized for the 48 KiB AT32F423 target.
 */
typedef struct {
    int rate;
    int n, k, m;
    int mb, nb, kb;
    int mwords;            /* 64-bit words in a parity vector: 4 or 2 */
    int max_iter;
    int norm_scale_q8;
    int norm_offset;

    /* Base matrix: -1 = zero block, 0..31 = cyclic shift. */
    int8_t base[QC_LDPC_MAX_MB][QC_LDPC_MAX_NB];

    /* Lifted parity-check matrix in row-compressed form (edge order by row). */
    uint16_t row_ptr[QC_LDPC_MAX_M + 1];
    uint16_t col_idx[QC_LDPC_MAX_E];

    /* Systematic encoder: row i is the parity contribution of message bit i. */
    uint64_t enc_rows[QC_LDPC_MAX_K * QC_LDPC_MAX_MWORDS];

    /* Decoder scratch (check-to-variable messages in int8). */
    int8_t c2v[QC_LDPC_MAX_E];
    int16_t post[QC_LDPC_N];
} qc_ldpc_code;

/* Initialize a codec instance (builds H, checks rank, precomputes encoder).
 * Returns 0 on success, -1 on invalid arguments or a singular H. */
int qc_ldpc_init(qc_ldpc_code *code, const qc_ldpc_config_t *cfg);

/* Systematic encoder: codeword[0..K-1] = message, codeword[K..N-1] = parity.
 * Bits are bytes with values 0/1.  msg and codeword may overlap. */
int qc_ldpc_encode(const qc_ldpc_code *code, const uint8_t *msg,
                   uint8_t *codeword);

/* LLR convention: positive => bit 0, negative => bit 1, int8 [-127, +127].
 * max_iter <= 0 selects code->max_iter.
 * hard_out[N] receives the final hard-decision codeword bits (0/1). */
qc_ldpc_result_t qc_ldpc_decode(qc_ldpc_code *code, const int8_t *llr,
                                uint8_t *hard_out, int max_iter);

/* Bit / LLR helpers. */
int8_t qc_ldpc_llr_quantize(double llr, double scale);
void qc_ldpc_bits_to_llr(const uint8_t *bits, int8_t *llr, int n,
                         int8_t magnitude);
void qc_ldpc_llr_to_bits(const int8_t *llr, uint8_t *bits, int n);
double qc_ldpc_bpsk_llr(double received, double noise_variance);

#ifdef __cplusplus
}
#endif

#endif /* QC_LDPC_H */

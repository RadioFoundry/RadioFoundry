// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SCT baseband's identity queries (Q_SW_VER, Q_PRO_STR, Q_HW_VER, Q_CID_SN, docs/spec/modem-sct.md 8), asked
// through the DMR engine's field slot by the board's modem task without waiting on the answer: one query at a time,
// each step polls for its answer. The software version and SCT_IDENT_WORD are asked once the engine runs (VERSION's
// codec=); the rest only once sct_ident_get has been called for one of them (a diagnostics page), so the slot stays idle in normal use. A query left
// unanswered three times waits for the next pass. The board shares the slot with its own field users (CHIP_REG)
// through its lock (sct_ident_slot_t), so this file makes no RTOS calls
#ifndef SCT_IDENT_H
#define SCT_IDENT_H

#include <stdbool.h>
#include <stdint.h>

#define SCT_FIELD_WAIT_MS	200	// the manual's 40 ms for most fields, with room for a busy modem task
#define SCT_FIELD_TAKE_MS	(2 * SCT_FIELD_WAIT_MS + 50)	// a field user's wait for the slot: longer than a query holds it
#define SCT_IDENT_PREFIX_MAX	8	// the codec= prefix, "<chip>-": "sct3258-"

// SCT_IDENT_WORD: a data memory word the board names (sct_ident_word), its two bytes MSB first, asked with the
// software version
enum { SCT_IDENT_SW, SCT_IDENT_WORD, SCT_IDENT_PRO, SCT_IDENT_HW, SCT_IDENT_CID, SCT_IDENTITY };

// The board's field slot lock: take without waiting (false while another user holds it), give back
typedef struct {
	bool (*take)(void);
	void (*give)(void);
} sct_ident_slot_t;

void sct_ident_init(const char *prefix);	// codec='s chip prefix, "<chip>-", at most SCT_IDENT_PREFIX_MAX
// SCT_IDENT_WORD's address and the value a supported software version holds there (MSB first); without an address
// that answer stays empty
void sct_ident_word(uint16_t addr, uint16_t want);
void sct_ident_step(const sct_ident_slot_t *slot, uint32_t now);	// from the modem task, while the chip runs
// The bytes of answer q at *d and how many (the software version as printable text); -1 none yet. Asking for one
// past SCT_IDENT_WORD starts the queries for the rest
int sct_ident_get(uint8_t q, const uint8_t **d);
const char *sct_ident_codec(void);	// board_t.modem_codec: "<chip>-<software version>", "<chip>-unknown" before
int8_t sct_ident_supported(void);	// SCT_IDENT_WORD against its wanted value: 1 supported, 0 not, -1 not known (yet)
bool sct_ident_version_unsupported(void);	// board_t.modem_version_unsupported: sct_ident_supported() == 0
// sct_dmr_port_t.tx_aux and tx_aux_ok for an SCT3258, and for an SCT3288
extern const uint8_t sct3258_tx_aux[4];
bool sct3258_tx_aux_ok(void);
extern const uint8_t sct3288_tx_aux[4];
bool sct3288_tx_aux_ok(void);

#endif

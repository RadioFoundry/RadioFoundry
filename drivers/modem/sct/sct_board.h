// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An SCT baseband's board side, the same on every radio with one (docs/spec/modem-sct.md 8): the modem task that boots
// the chip, restarts one that stopped answering and polls its link under the engine's lock; the DMR engine's port
// (send, ready, lock, unlock); and the field slot the debug link and the identity queries share. The board gives its link (sct_link_t over its own sct_host_t), its sct_dmr_port_t with the
// four port calls below, and hooks for what only it does.
//
// One baseband a radio: the state is this file's own. RTOS glue, so not in the host tests; the engine, link and
// packet code under it are (drivers/modem/sct).
#ifndef SCT_BOARD_H
#define SCT_BOARD_H

#include <stdbool.h>
#include <stdint.h>
#include "sct_host.h"
#include "sct_link.h"
#include "sct_dmr.h"

typedef struct {
	sct_link_t *link;		// its host does the boot (host.voice, ...)
	const sct_dmr_port_t *port;	// .send, .ready, .lock and .unlock: sct_board_* below, or the board's own over them
	const char *ident;		// the identity's model prefix (sct_ident_init)
	uint16_t ident_word;		// SCT_IDENT_WORD's data memory address (sct_ident_word), 0 for none
	uint16_t ident_word_ok;		// ... its value in a supported software version
	uint32_t boot_timeout_ms;
	bool no_voice_ok;		// SCT_BOOT_NO_VOICE counts as booted: the DMR engine needs none of the voice set-up
	uint8_t poll_ms;		// the task's pass
	// Optional, each pass first, booted or not: true while the board holds the chip itself (another image); the
	// pass ends there
	bool (*own)(void);
	// Optional, each booted pass under the lock: before and after the link's poll
	void (*poll_pre)(void);
	void (*poll_post)(void);
	// Optional, each pass last, booted or not
	void (*each)(void);
} sct_board_t;

// The DMR engine's start (sct_dmr_init with b->port), the locks and the identity. The board then creates the modem
// task, sct_board_task, with its own stack size and priority (make stack-check reads them at the board's xTaskCreate)
void sct_board_init(const sct_board_t *b);
// The modem task: boots the chip, then polls it every b->poll_ms
void sct_board_task(void *arg);

// The DMR engine's port: send drops while the chip boots; ready waits for the first boot's end
bool sct_board_send(const uint8_t *buf, uint16_t len, void *ctx);
bool sct_board_ready(void *ctx);
// The lock the engine sends under (recursive), the link's poll and the boot's switch too. No-ops before the scheduler
void sct_board_lock(void *ctx);
void sct_board_unlock(void *ctx);

// A boot from the modem task (a board's image switch or hook): the engine sees the chip down for its length, the task
// runs at idle priority + 1 meanwhile (the boot is a tight bus loop). True: booted
bool sct_board_boot(void);

bool sct_board_booted(void);
bool sct_board_booting(void);			// the first boot hasn't ended
uint8_t sct_board_boot_result(void);		// sct_boot_result_t

// The debug link's baseband fields: a write sends data as the field (n bytes: a fixed-length field's length, 0 for a
// bare command; any length for a field with a length byte or an ID the length table doesn't know; one for a codec
// register), a query the field's ID alone. Returns the bytes of the answer copied to out (at most cap and
// SCT_DMR_FIELD_MAX), 0 for a write's plain ACK. -1: not booted, a length the field doesn't have, the slot busy,
// refused or no answer in SCT_FIELD_WAIT_MS
int sct_board_field_io(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, bool query, uint8_t *out, uint8_t cap);
// A field of up to 4 bytes, MSB first
bool sct_board_field(uint8_t type, uint8_t id, uint32_t *val, bool write);

// The RF chip's carrier, for the engine's sync search (port.rx_ready while there is one)
void sct_board_carrier(bool carrier);
bool sct_board_synced(void);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA transfer engine (docs/spec/fota.md 7): receives a full image or a delta into the staging area in numbered
// chunks, in any order and any number of times, reports which chunks it has (so a host resumes by sending only the
// missing ones), verifies, builds the image from a delta, writes the install plan and records the install for the
// first stage. One engine for every carrier: a carrier (the debug link's FOTA command on USB, UART or Bluetooth; later
// DMR IP) passes the request bytes in and the reply bytes out and gives the restart. No RTOS, no board: the host tests
// run it on simulated flashes. All little-endian.
//
//   op 0 INFO      -> st, wire, rec_state, rec_value u32, xfer_state, kind, chunk u16, unit u32, full_max u32,
//                     delta_max u32, len u32, have u32, chunks u32, build_seq u32, board[16],
//                     flags (bit 0: unsigned images taken, bit 1: signatures checked), running length u32,
//                     the key slots' algorithms (FOTA_KEY_SLOTS bytes)
//   op 1 START     kind, len u32, sha256[32], then the manifest (fota_manifest_t, 64 bytes; none: an unsigned
//                  image) -> st, chunk u16, chunks u32, have u32 (the same object again resumes)
//   op 2 DATA      idx u32, crc32 u32, bytes -> st, idx u32
//   op 3 STATUS    from u32 -> st, xfer_state, have u32, chunks u32, from u32 (a multiple of 8), bits (bit k of
//                  byte j = chunk from + 8j + k received), as many as fit
//   op 4 VERIFY    -> st (OK: ready to install, BUSY: call again), phase, done u32, total u32
//   op 5 INSTALL   token u32 -> st, why (the carrier's restart refusal)
//   op 6 CANCEL    -> st
//   op 7 SIGN      signature[256] over the SHA-256 of START's manifest -> st; DATA and VERIFY wait for it
#ifndef FOTA_XFER_H
#define FOTA_XFER_H

#include <stdbool.h>
#include <stddef.h>
#include "hal_fota.h"

#define FOTA_WIRE		1u
#define FOTA_CHUNK		256u	// data bytes per DATA request (the last one shorter)
#define FOTA_DATA_HDR		9u	// op, idx, crc32
#ifndef FOTA_XFER_MAX_CHUNKS
#define FOTA_XFER_MAX_CHUNKS	4096u	// the bitmap: 1 MB objects
#endif
#ifndef FOTA_XFER_PROG_MAX
#define FOTA_XFER_PROG_MAX	0u	// the largest program unit of an external image (hal_fota_t.image): its RAM buffer
#endif
#ifndef FOTA_DELTA_BLOCK_MAX
#define FOTA_DELTA_BLOCK_MAX	1024u	// the delta applier's raw block buffer (tools/fota/fota_delta.py BLOCK)
#endif
#ifndef FOTA_CONFIRM_MS
#define FOTA_CONFIRM_MS		10000u	// a new app on trial confirms after running this long
#endif
#define FOTA_VERIFY_MS		200u	// work per VERIFY request when the carrier gives the time

enum { FOTA_OP_INFO, FOTA_OP_START, FOTA_OP_DATA, FOTA_OP_STATUS, FOTA_OP_VERIFY, FOTA_OP_INSTALL, FOTA_OP_CANCEL,
       FOTA_OP_SIGN };
enum { FOTA_KIND_FULL = 0, FOTA_KIND_DELTA = 1 };

// Reply status: the debug link's codes where they mean the same (dl_frame.h), then the engine's own
enum {
	FOTA_X_OK		= 0,
	FOTA_X_BAD_ARG		= 2,	// length, index or CRC wrong: the chunk wasn't taken
	FOTA_X_BUSY		= 3,	// VERIFY: more to do. DATA: not taken yet, the unit before it isn't whole
	FOTA_X_UNAVAILABLE	= 4,	// no staging area
	FOTA_X_REFUSED		= 7,	// not in this state: no transfer, not verified, an install on trial
	FOTA_X_FLASH		= 0x10,	// erase, program or read-back failed
	FOTA_X_HASH		= 0x11,	// the object's SHA-256 isn't the one START gave
	FOTA_X_IMAGE		= 0x12,	// the image isn't for this radio (app header: board, address, length)
	FOTA_X_DELTA		= 0x13,	// the delta is for another image, or corrupt
	FOTA_X_ROOM		= 0x14,	// too big for the staging area
	FOTA_X_BASE		= 0x15,	// the delta was made from an image linked at another address than this app's
	FOTA_X_BATTERY		= 0x16,	// INSTALL: the battery is low; nothing restarts, INSTALL again after a charge
	FOTA_X_SIG		= 0x17,	// the signature, its key or the signed image's hash is wrong
	FOTA_X_OLDER		= 0x18,	// an older build than the running one, without the manifest's downgrade flag
};

enum { FOTA_XS_IDLE, FOTA_XS_RECEIVING, FOTA_XS_VERIFYING, FOTA_XS_READY, FOTA_XS_FAILED };
enum { FOTA_PH_NONE, FOTA_PH_HASH, FOTA_PH_OLD, FOTA_PH_APPLY, FOTA_PH_NEW, FOTA_PH_PLAN, FOTA_PH_DONE,
       FOTA_PH_SIGNED, FOTA_PH_BACKUP };

typedef struct {
	const hal_fota_t *hal;
	const char *board;	// the board id (boards/<id>) a new image's header must carry
	// The carrier's restart after the reply went out: 0 when it will, else its reason (nothing restarts)
	uint8_t (*restart)(uint32_t token);
	// Images without a signature are taken too (CONFIG_FOTA_UNSIGNED); a signed one is checked either way
	bool unsigned_ok;
	// The request came over a link that is off at every start (NULL: none is), and turning that link on: the
	// start after the install turns it on once, so the host that sent the image can watch it start
	bool (*link_off_at_start)(void);
	void (*link_on)(void);
	// Milliseconds from any start (NULL: one step per VERIFY request): VERIFY then works up to FOTA_VERIFY_MS per
	// request, so a slow link costs fewer round trips
	uint32_t (*now_ms)(void);
	// True while the battery is too low to install on (NULL: never): a cut-short install costs a slow recovery
	bool (*battery_low)(void);
	// Undoes restart() when INSTALL fails after it, so nothing restarts without the install's record (NULL: none)
	void (*restart_cancel)(void);
} fota_xfer_cfg_t;

typedef struct {
	uint8_t rec_state, xfer_state, kind, phase, fail;
	uint32_t rec_value, len, have, chunks, done, total;
} fota_xfer_status_t;

void fota_xfer_init(const fota_xfer_cfg_t *cfg);
// One request (op first); the reply into out (at most cap, at least 64 bytes). Returns the reply's length
size_t fota_xfer_handle(const uint8_t *req, size_t len, uint8_t *out, size_t cap);
// Periodically with the time since start: confirms a new app on trial once it ran FOTA_CONFIRM_MS
void fota_xfer_service(uint32_t uptime_ms);
void fota_xfer_status(fota_xfer_status_t *st);
// For a display, from any task, without a flash read: the transfer state (FOTA_XS_*), *pct its received part, *step a
// count that moves with every chunk or verify step, *installing once INSTALL was taken (the restart comes next)
uint8_t fota_xfer_progress(uint8_t *pct, uint32_t *step, bool *installing);

#endif

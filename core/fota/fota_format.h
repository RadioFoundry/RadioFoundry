// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FOTA formats shared by the application, the BL2 and the host tools (docs/spec/fota.md): the app header, the
// staging area's layout, the record log and the install plan. Portable: no RTOS, no board.
#ifndef FOTA_FORMAT_H
#define FOTA_FORMAT_H

#include <stdint.h>

// The app header: a fixed record at this offset from the application's first byte (after the vector table)
#ifndef FOTA_APP_HDR_OFFSET
#define FOTA_APP_HDR_OFFSET	0x400u
#endif
#define FOTA_APP_MAGIC		0x48414652u	// "RFAH"
#define FOTA_APP_HDR_VERSION	1u
#define FOTA_APP_CONFIRMS	0x0001u		// flags: the app confirms after an install (CONFIG_FOTA)
#define FOTA_APP_UNSIGNED	0x0002u		// flags: the app takes unsigned updates (CONFIG_FOTA_UNSIGNED)
#define FOTA_APP_BT_LINK	0x0004u		// flags: the app takes updates over Bluetooth (CONFIG_BT_HOSTLINK)
#define FOTA_STAGE_ABI		1u
#define FOTA_BOARD_LEN		16u

typedef struct {
	uint32_t magic;
	uint16_t version;
	uint16_t size;			// sizeof (fota_app_hdr_t)
	uint32_t app_start;		// link address of the application's first byte
	uint32_t app_end;		// link address of the image's end: length = app_end - app_start
	uint32_t build_seq;		// commit time in seconds: orders builds (downgrade rule)
	uint16_t stage_abi;		// the oldest stage the app works with
	uint16_t flags;			// FOTA_APP_*
	char board[FOTA_BOARD_LEN];	// the board's id (boards/<id>), NUL padded
	uint32_t reserved[2];
} fota_app_hdr_t;

// The staging area, in erase units ("pages")
#define FOTA_PG_REC0		0u	// record log, two pages
#define FOTA_PG_REC1		1u
#define FOTA_PG_PLAN		2u	// the install plan
#define FOTA_PG_SCRATCH		3u	// one page in flight during the swap; while a transfer runs, its progress log
#define FOTA_PG_IMAGE		4u	// the staged image from here (without an external image, hal_fota_t.image)
#define FOTA_PG_META		4u	// the pages an area holds with an external image
#define FOTA_HASH_LEN		16u	// per-page hashes: the first bytes of the page's SHA-256

// Record log: 16-byte entries (one program unit on the flashes with the largest, so an entry is programmed once)
#define FOTA_REC_MAGIC		0x4F52u		// "RO"
typedef enum {
	FOTA_ST_NONE = 0,	// no record
	FOTA_ST_PENDING = 1,	// app: a plan to install
	FOTA_ST_WRITING = 2,	// stage: dry run passed, swapping
	FOTA_ST_TRIAL = 3,	// stage: new app installed, value = starts so far
	FOTA_ST_CONFIRMED = 4,	// app: the new app runs
	FOTA_ST_ROLLBACK = 5,	// stage: swapping back
	FOTA_ST_ROLLED_BACK = 6,	// stage: the old app is back
	FOTA_ST_FAILED = 7,	// stage: value = fota_fail_t, nothing changed or the install stopped
	FOTA_ST_SUPERSEDED = 8,	// stage: the app region holds an image this install didn't write
} fota_state_t;

typedef enum {
	FOTA_FAIL_NONE = 0,
	FOTA_FAIL_PLAN = 1,	// plan unreadable, bad CRC or out of bounds
	FOTA_FAIL_HEADER = 2,	// the staged image's app header: magic, board, address, length
	FOTA_FAIL_DRY_RUN = 3,	// a page doesn't hash as the plan says
	FOTA_FAIL_FLASH = 4,	// erase, program or read-back failed
	FOTA_FAIL_VERIFY = 5,	// the installed image's SHA-256
	FOTA_FAIL_NO_CONFIRM = 6,
	FOTA_FAIL_RECORD = 7,	// the record log couldn't be written
} fota_fail_t;

typedef struct {
	uint16_t magic;
	uint8_t state;		// fota_state_t
	uint8_t flags;		// FOTA_REC_*: carried into each later entry until one sets them
	uint32_t seq;		// increases by one per entry; the highest valid one counts
	uint32_t value;
	uint32_t crc;		// CRC-32 of the first 12 bytes
} fota_rec_t;

#define FOTA_REC_LINK_BACK	0x01u	// the install came over a link that is off at every start: the start after turns it on once

// The install plan, at the start of FOTA_PG_PLAN, followed by the per-page hashes: units x new (the staged image's
// pages), then units x old (the application's pages), FOTA_HASH_LEN each. A copy plan (version 2) then has map_len
// physical block numbers, u16 each: the external image's map (hal_fota_t.image)
#define FOTA_PLAN_MAGIC		0x4C504652u	// "RFPL"
#define FOTA_PLAN_VERSION	1u		// a swap through the area
#define FOTA_PLAN_VERSION_COPY	2u		// a copy from the external image, which keeps the old one for a rollback
#define FOTA_PLAN_CONFIRMS	0x0001u		// the new app confirms (its header says so)
#define FOTA_PLAN_MAP_MAX	32u		// map entries a copy plan may have
#define FOTA_PLAN_UNMAPPED	0xFFFFu		// a map entry for a block never written: reads 0xFF
typedef struct {
	uint32_t magic;
	uint16_t version;
	uint16_t units;		// pages swapped: max(old, new) in unit_size pages
	uint32_t unit_size;	// the erase unit of both the app region and the area
	uint32_t app_addr;	// where the image runs
	uint32_t new_len;	// the new image's bytes from app_addr
	uint32_t flags;		// FOTA_PLAN_*
	uint8_t new_sha[32];	// SHA-256 of the new image's new_len bytes
	uint32_t crc;		// CRC-32 of the hash lists, the map, then the plan with this field 0
	uint8_t map_len;	// copy plans: map entries (the image's blocks 0 ..); 0 in a swap plan
	uint8_t map_shift;	// copy plans: log2 of a map block's bytes
	uint16_t old_block;	// copy plans: the old image's copy starts at image offset old_block << map_shift
} fota_plan_t;

// The transfer's progress log in FOTA_PG_SCRATCH (the stage uses the page only once an install is pending): the object
// first, then one entry per staged page that holds all its chunks, each programmed once. A restart resumes from it
#define FOTA_XLOG_MAGIC		0x4C584652u	// "RFXL"
#define FOTA_XLOG_PAGE		0x5850u		// "PX"
typedef struct {
	uint32_t magic;
	uint8_t kind;		// FOTA_KIND_*
	uint8_t reserved[3];
	uint32_t len;
	uint8_t sha[32];	// START's
	uint32_t crc;		// CRC-32 of the bytes before it
} fota_xlog_hdr_t;

typedef struct {
	uint16_t magic;		// FOTA_XLOG_PAGE
	uint16_t page;		// the area page whose chunks are all staged
	uint32_t reserved[2];
	uint32_t crc;		// CRC-32 of the first 12 bytes
} fota_xlog_page_t;

_Static_assert(sizeof(fota_xlog_hdr_t) == 48, "progress log header is three 16-byte units");
_Static_assert(sizeof(fota_xlog_page_t) == 16, "progress log entry is one 16-byte unit");
_Static_assert(sizeof(fota_app_hdr_t) == 48, "app header is 48 bytes");
_Static_assert(sizeof(fota_rec_t) == 16, "record entry is 16 bytes");
_Static_assert(sizeof(fota_plan_t) == 64, "plan header is 64 bytes");

// The signed manifest (docs/spec/fota.md): START carries it after the object's fields, SIGN its signature over the
// manifest's SHA-256. It names the image the radio must end up with, not the object sent, so one signature serves a
// full image and every delta to it
#define FOTA_MAN_VERSION		1u
#define FOTA_MAN_DOWNGRADE	0x01u		// flags: an older build than the running one may install
#define FOTA_MAN_NO_STAMP	0xFFFFFFFFu
typedef struct {
	uint8_t version;	// FOTA_MAN_VERSION
	uint8_t alg;		// FOTA_ALG_* (fota_keys.h)
	uint8_t slot;		// the key slot that signed
	uint8_t flags;		// FOTA_MAN_*
	uint32_t build_seq;	// the image's (its app header's)
	uint32_t len;		// the image's bytes
	uint32_t stamp;		// the image stamp's offset in the image (docs/spec/image-stamp.md), else FOTA_MAN_NO_STAMP
	char board[FOTA_BOARD_LEN];
	uint8_t sha[32];	// SHA-256 of the image with the stamp's model bytes (16..31 of the record) as zeros
} fota_manifest_t;

_Static_assert(sizeof(fota_manifest_t) == 64, "manifest is 64 bytes");

uint32_t fota_crc32(uint32_t crc, const void *buf, uint32_t len);	// CRC-32 (zlib), crc 0 to start

#endif

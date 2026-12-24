// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FOTA deltas (docs/spec/fota.md 6): the new image from the running app and a patch made by tools/fota/fota_delta.py.
// The patch is a header, the add map, then LZ4 blocks of a copy-with-add stream (varint records of add, extra, seek,
// the add's differences from a prediction as zero and literal runs). Calls, branches and pointers in an add are
// predicted moved by the map, read from the patch in flash. Applied in steps from flash to flash: RAM is one raw block plus a small output
// buffer; records and runs may cross blocks. Portable, no RTOS.
#ifndef FOTA_DELTA_H
#define FOTA_DELTA_H

#include <stdbool.h>
#include "hal_fota.h"
#include "cps/cps_lz4.h"

#define FOTA_DELTA_MAGIC		0x444F4652u	// "RFOD"
#define FOTA_DELTA_VERSION	1u
#define FOTA_DELTA_OUT		256u		// output buffer: a multiple of every flash's program unit
#define FOTA_DELTA_STEP_OUT	4096u		// new bytes per step at most: a long zero run takes several

typedef struct {
	uint32_t magic;
	uint16_t version;
	uint16_t hdr_size;	// sizeof (fota_delta_hdr_t)
	uint32_t old_len;	// the image the patch applies to: its bytes from the app's first byte
	uint32_t new_len;
	uint32_t block;		// raw bytes per LZ4 block (the last one is shorter)
	uint32_t raw_len;	// the whole raw stream
	uint8_t old_sha[32];	// SHA-256 of the old image's old_len bytes
	uint8_t new_sha[32];	// SHA-256 of the result
	uint32_t base;		// the old image's link address: which words are pointers into it
	uint32_t map_n;		// add map entries after the header: old offset, new offset, length (u32 each)
	uint32_t crc;		// CRC-32 (fota_crc32) of the bytes before it
} fota_delta_hdr_t;
_Static_assert(sizeof(fota_delta_hdr_t) == 100, "delta header is 100 bytes");

typedef struct {
	const fota_flash_t *in;	// the patch: in_len bytes from in_off
	uint32_t in_off, in_len;
	const fota_flash_t *old;	// the old image from offset 0
	const fota_flash_t *out;	// the new image from out_off, erased page by page as it grows
	uint32_t out_off, out_max;
	uint8_t *blk;		// one raw block
	uint32_t blk_size;
	fota_delta_hdr_t hdr;
	uint32_t in_pos;	// next compressed byte (from in_off)
	uint32_t raw_pos;	// raw stream bytes decoded
	uint32_t blk_len, blk_pos;	// the decoded block's bytes, the next one to take
	uint32_t out_pos;	// new image bytes done
	uint32_t old_pos;
	uint32_t add;		// add bytes the record's runs have not claimed yet
	uint32_t extra;		// the record's extra length, once its add is done
	uint32_t run;		// bytes left in the current zero, literal or extra run
	uint32_t reg_end;	// the old offset where the add ends
	uint32_t unit_at;	// the predicted unit (an instruction, a word, or old bytes) at this old offset
	uint8_t unit[4];
	uint8_t unit_n;
	uint32_t v;		// a varint so far
	uint8_t v_shift;
	uint8_t st;		// where the stream is (fota_delta.c)
	uint16_t buf_n;
	uint8_t buf[FOTA_DELTA_OUT];
} fota_delta_t;

// Read and check the header against the buffer and the output room; false when the patch can't be applied here
bool fota_delta_begin(fota_delta_t *d);
// One step (a block decoded, up to FOTA_DELTA_STEP_OUT new bytes): 0 more, 1 the image is whole, -1 a corrupt patch or
// a flash error
int fota_delta_step(fota_delta_t *d);

#endif

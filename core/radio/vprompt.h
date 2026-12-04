// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Voice prompts (docs/spec/voice-prompts.md): sentences of phrase IDs spoken from the phrase pack in the data flash.
//
// Threading: vprompt_say from one task (the UI); vprompt_begin, vprompt_stop and vprompt_service in the radio task (the
// producer: it reads the pack's ADPCM bytes from the flash into a ring); vprompt_pull in the board's audio task, as the
// beep engine's sample source (the consumer: it decodes the ring into the speaker block). The ring holds the compressed
// bytes, not PCM: 512 bytes are 128 ms of speech, and RAM is short on the smallest radios.
#ifndef RADIO_VPROMPT_H
#define RADIO_VPROMPT_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
#define VP(id, text) id,
#include "radio/vprompt_phrases.h"
#undef VP
	VP_COUNT
} vprompt_id_t;

#define VPROMPT_SENTENCE_MAX	24	// phrase IDs a sentence holds
#define VPROMPT_HEADER_LEN	32
#define VPROMPT_RING		512u	// ADPCM bytes between the flash and the decoder (a power of two)
#define VPROMPT_GAP_SAMPLES	480u	// 60 ms of silence between phrases
#define VPROMPT_RATE		8000u

// The flash the pack is read from: len bytes at an absolute data flash address
typedef bool (*vprompt_read_fn)(uint32_t addr, void *buf, uint32_t len);
// CRC-32 as storage_crc32 (crc 0 to start)
typedef uint32_t (*vprompt_crc_fn)(uint32_t crc, const void *buf, uint32_t len);

typedef struct {
	uint32_t opens;		// the pack checked and found good
	uint32_t bad;		// opens that found no pack, or one that doesn't check
	uint32_t sentences;	// sentences started
	uint32_t skipped;	// phrases absent from the pack (or past its table)
	uint32_t underruns;	// blocks the ring ran dry in
	uint8_t why;		// the last open's verdict: vprompt_why_t
} vprompt_stats_t;

typedef enum {
	VPROMPT_OK,
	VPROMPT_NO_AREA,	// the board has no voice area
	VPROMPT_NO_PACK,	// nothing there (no magic)
	VPROMPT_BAD_HEADER,	// version, codec, rate or sizes not this firmware's
	VPROMPT_BAD_TABLE,	// the table's CRC doesn't match
	VPROMPT_READ_FAIL,
} vprompt_why_t;

// addr, size: the board's voice area (size 0: none)
void vprompt_init(vprompt_read_fn read, vprompt_crc_fn crc, uint32_t addr, uint32_t size);
// Read and check the pack's header and table (start-up, and after the area was written). True when a pack is there
bool vprompt_open(void);
bool vprompt_present(void);
uint16_t vprompt_count(void);	// phrases in the pack's table

// Any one task: the sentence to speak next (replaces one waiting). The IDs are copied
void vprompt_say(const uint8_t *ids, uint8_t n);
// Radio task: a sentence from vprompt_say waits to start
bool vprompt_waiting(void);
// Radio task: start the waiting sentence (any sentence playing is dropped). False: nothing waits, or no pack
bool vprompt_begin(void);
// Radio task: stop what is playing (PTT, the setting switched off)
void vprompt_stop(void);
// Radio task, every poll: move the next bytes from the flash into the ring
void vprompt_service(void);
// A sentence is still being read from the flash (its playing end is the beep engine's: beep_busy)
bool vprompt_active(void);

// Audio task: add count samples of the sentence to spk at amp (Q15), saturating. False once the sentence has ended
// (the beep engine's sample source, beep_play_source)
bool vprompt_pull(int16_t *spk, unsigned count, int32_t amp_q15);

// Sentence builders: append to ids from at, never past max; return the new length
uint8_t vprompt_put(uint8_t *ids, uint8_t at, uint8_t max, uint8_t id);
uint8_t vprompt_put_digits(uint8_t *ids, uint8_t at, uint8_t max, uint32_t value);
// A frequency in MHz: the whole MHz, "point" and the fraction to 10 Hz without trailing zeros (none for a whole MHz)
uint8_t vprompt_put_mhz(uint8_t *ids, uint8_t at, uint8_t max, uint32_t hz);

void vprompt_get_stats(vprompt_stats_t *out);

#endif

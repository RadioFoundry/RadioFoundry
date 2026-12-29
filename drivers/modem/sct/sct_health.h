// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Whether an SCT baseband still answers, and when to restart it (docs/spec/modem-sct.md 11). A chip that booted can
// stop answering later: every request then times out, the radio can't transmit DMR and plays nothing, and the boot's
// result still says it runs. The engine reports each answer and each request left unanswered; a run of
// SCT_HEALTH_MISSES unanswered requests, or a mode change the chip didn't take, is a fault. The board's modem task
// then restarts the chip (its reset line and the boot) when sct_health_due says so, outside a transmission, and
// reports how that went. Tries back off: at once, then after 1 s, 5 s and every 30 s, so a chip that stays dead
// costs a boot's time only twice a minute.
//
// No RTOS calls and no waits: the host tests drive it with any clock.
#ifndef SCT_HEALTH_H
#define SCT_HEALTH_H

#include <stdint.h>
#include <stdbool.h>

#define SCT_HEALTH_MISSES	3	// unanswered requests in a row that make a fault
#define SCT_HEALTH_SOON_MS	2000u	// sct_health_due_soon: the longest wait after a restart (a boot takes about 3 s)
#define SCT_HEALTH_SOON_TRIES	6	// ... for this many restarts in a row, about 30 s; then the back-off's waits
#define SCT_HEALTH_STABLE_MS	60000u	// healthy this long after a restart: the next fault's tries start at once again

typedef enum {
	SCT_FAULT_NONE,
	SCT_FAULT_SILENT,	// SCT_HEALTH_MISSES requests in a row unanswered
	SCT_FAULT_MODE,		// a mode change (the DMR start, analog) not taken
	SCT_FAULT_BOOT,		// the last restart's boot failed
	SCT_FAULT_STREAM,	// the PCM stream stalled SCT_HEALTH_MISSES times in a row: other answers don't end it
} sct_fault_t;

typedef struct {
	uint8_t fault;		// sct_fault_t: SCT_FAULT_NONE while the chip answers
	uint8_t misses;		// unanswered requests since the last answer
	uint8_t tries;		// restarts tried, the back-off's step
	bool restarted;		// a restart tried since this fault was found
	uint8_t under;		// the fault a stream fault took the place of: back when the stream's fault ends
	bool closed;		// the last fault ended with the stream's close: the next one keeps its restart time
	uint32_t faults;	// faults found
	uint32_t recovers;	// restarts after which the chip answered again
	uint32_t next_ms;	// the next restart's time
	uint32_t ok_ms;		// when the last fault ended
	uint32_t tried_ms;	// when the last restart ended
} sct_health_t;

void sct_health_init(sct_health_t *h);
// The chip answered a request (mode: and that request changed the mode, such as the DMR start). Ends a fault, except
// a mode fault, which only a mode change taken ends
void sct_health_answer(sct_health_t *h, bool mode, uint32_t now_ms);
// A request went unanswered in its time
void sct_health_miss(sct_health_t *h, uint32_t now_ms);
// The chip refused or ignored a mode change: a fault at once
void sct_health_fail(sct_health_t *h, sct_fault_t why, uint32_t now_ms);
// A stream fault ends: the stream's audio came back (heard) or the stream closed. The fault it took the place of comes
// back (a mode or boot fault, or a silent one unless heard), so a chip that answers the rest is not restarted in
// another mode. After a close, a fault soon after keeps the restart time the ended one had
void sct_health_stream_end(sct_health_t *h, bool heard, uint32_t now_ms);
// A restart is due: a fault, its back-off over. The caller adds its own conditions (not while transmitting). A fault
// within SCT_HEALTH_STABLE_MS of the last one's end goes on with that one's back-off: a chip that boots and then fails
// again at once is not restarted in a loop
bool sct_health_due(const sct_health_t *h, uint32_t now_ms);
// sct_health_due, but no more than SCT_HEALTH_SOON_MS after the last restart for the first SCT_HEALTH_SOON_TRIES
// restarts, a failed boot excepted: for a fault that silences what the user hears, such as P25, NXDN or YSF voice
bool sct_health_due_soon(const sct_health_t *h, uint32_t now_ms);
// The board restarted the chip: booted says whether its boot went through. The fault stays until the chip answers
// (sct_health_answer); a failed boot is a fault of its own. A restart that ends a fault counts in recovers
void sct_health_tried(sct_health_t *h, bool booted, uint32_t now_ms);
// The name of a fault for the debug link: "ok", "silent", "mode", "boot", "stream"
const char *sct_fault_name(uint8_t fault);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SCT baseband health (sct_health.h)
#include <string.h>
#include "sct_health.h"

// The wait before each restart after the first, which goes at once: the last one repeats
static const uint32_t backoff_ms[] = { 0, 1000, 5000, 30000 };

static uint32_t backoff(uint8_t tries)
{
	uint8_t last = (uint8_t)(sizeof(backoff_ms) / sizeof(backoff_ms[0]) - 1u);

	return backoff_ms[tries < last ? tries : last];
}

static void found(sct_health_t *h, sct_fault_t why, uint32_t now_ms)
{
	if (h->fault == SCT_FAULT_NONE) {
		h->faults++;
		h->restarted = false;
		if (h->tries != 0 && (uint32_t)(now_ms - h->ok_ms) < SCT_HEALTH_STABLE_MS) {
			// Back again soon after a restart: its back-off goes on. After the stream's close the restart owed
			// stays when it was, so a stream that reopens often can't put it off for good
			if (!h->closed) {
				h->next_ms = now_ms + backoff(h->tries);
			}
		} else {
			h->tries = 0;
			h->next_ms = now_ms;
		}
	}
	if (why == SCT_FAULT_STREAM) {
		if (h->fault != SCT_FAULT_STREAM) {
			h->under = h->fault;	// given back when the stream's fault ends (sct_health_stream_end)
			h->fault = (uint8_t)why;
		}
	} else if (h->fault == SCT_FAULT_NONE || why != SCT_FAULT_SILENT) {
		h->fault = (uint8_t)why;	// misses don't turn a mode fault into one any answer ends
		h->under = SCT_FAULT_NONE;
	} else if (h->fault == SCT_FAULT_STREAM && h->under == SCT_FAULT_NONE) {
		h->under = SCT_FAULT_SILENT;
	}
}

void sct_health_init(sct_health_t *h)
{
	memset(h, 0, sizeof(*h));
}

void sct_health_answer(sct_health_t *h, bool mode, uint32_t now_ms)
{
	h->misses = 0;
	if (h->fault == SCT_FAULT_STREAM && h->under == SCT_FAULT_SILENT) {
		h->under = SCT_FAULT_NONE;	// not silent after all
	}
	if (h->fault == SCT_FAULT_NONE || ((h->fault == SCT_FAULT_MODE || h->fault == SCT_FAULT_STREAM) && !mode)) {
		return;		// a refused mode change ends only when a mode change is taken, a stalled stream with the stream
	}
	if (h->restarted) {
		h->recovers++;		// answered after a restart: that restart worked
	}
	h->fault = SCT_FAULT_NONE;
	h->under = SCT_FAULT_NONE;
	h->ok_ms = now_ms;
	h->closed = false;
}

void sct_health_miss(sct_health_t *h, uint32_t now_ms)
{
	if (h->misses < 0xFFu) {
		h->misses++;
	}
	if (h->misses >= SCT_HEALTH_MISSES) {
		found(h, SCT_FAULT_SILENT, now_ms);
	}
}

void sct_health_fail(sct_health_t *h, sct_fault_t why, uint32_t now_ms)
{
	found(h, why, now_ms);
}

void sct_health_stream_end(sct_health_t *h, bool heard, uint32_t now_ms)
{
	if (h->fault == SCT_FAULT_STREAM) {
		h->fault = h->under;
		h->under = SCT_FAULT_NONE;
		if (h->fault == SCT_FAULT_NONE) {
			if (heard && h->restarted) {
				h->recovers++;
			}
			h->ok_ms = now_ms;
			h->closed = !heard;
		}
	}
	if (heard) {
		sct_health_answer(h, false, now_ms);
	}
}

bool sct_health_due(const sct_health_t *h, uint32_t now_ms)
{
	return h->fault != SCT_FAULT_NONE && (int32_t)(now_ms - h->next_ms) >= 0;
}

bool sct_health_due_soon(const sct_health_t *h, uint32_t now_ms)
{
	// A chip that doesn't boot, or keeps failing, gets the back-off's waits: no reset loop
	return sct_health_due(h, now_ms) ||
	       (h->fault != SCT_FAULT_NONE && h->fault != SCT_FAULT_BOOT && h->tries < SCT_HEALTH_SOON_TRIES &&
		(h->tries == 0 || (uint32_t)(now_ms - h->tried_ms) >= SCT_HEALTH_SOON_MS));
}

void sct_health_tried(sct_health_t *h, bool booted, uint32_t now_ms)
{
	h->tried_ms = now_ms;
	if (h->tries < 0xFFu) {
		h->tries++;
	}
	h->misses = 0;
	h->restarted = true;
	h->closed = false;
	h->next_ms = now_ms + backoff(h->tries);
	if (!booted) {
		h->fault = SCT_FAULT_BOOT;
		h->under = SCT_FAULT_NONE;
	}
}

const char *sct_fault_name(uint8_t fault)
{
	static const char *const names[] = { "ok", "silent", "mode", "boot", "stream" };

	return fault < sizeof(names) / sizeof(names[0]) ? names[fault] : "?";
}

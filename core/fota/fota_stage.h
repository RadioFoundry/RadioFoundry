// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The first stage's install logic (docs/spec/fota.md 5): read the record, install a pending plan by swapping the app's
// pages with the staged ones through a scratch page, or by copying them from an external image that also holds the old
// one, count trial starts, put the old app back when the new one never confirms.
// Progress is read from flash (page hashes), so any power cut resumes by running this again. Portable: the stage's
// platform port gives the flashes; the host tests give a simulated one.
#ifndef FOTA_STAGE_H
#define FOTA_STAGE_H

// The install kinds a stage carries: a board's stage builds the one its staging uses (the other's plans are refused),
// the host tests both
#ifndef FOTA_STAGE_SWAP
#define FOTA_STAGE_SWAP	1
#endif
#ifndef FOTA_STAGE_COPY
#define FOTA_STAGE_COPY	1
#endif

#include <stdbool.h>
#include "hal_fota.h"
#include "fota/fota_format.h"

typedef struct {
	const fota_flash_t *app;		// the app region: offset 0 is app_addr
	const fota_flash_t *area;	// the staging area
	uint8_t *buf;			// one page (the area's erase unit)
	void (*feed)(void);		// the watchdog, NULL for none
	const char *board;		// the board id a staged image must carry
	uint32_t app_addr;
	// The external image's flash, read only, by physical address: called only when a copy plan needs it, so a normal
	// start never touches the chip. NULL, or a NULL return: no chip answers
	const fota_flash_t *(*image)(void);
	// May be NULL: an install (back false) or a rollback (back true) is about to place page done of total (the
	// stage's screen)
	void (*progress)(uint32_t done, uint32_t total, bool back);
	// May be NULL: the battery is too flat to begin an install, which stays pending for a later start while the running
	// app starts. An install under way and a rollback go on: without them the radio may have no working app to start
	bool (*battery_low)(void);
} fota_stage_io_t;

// Runs at every reset before the app starts; returns the record state it leaves (fota_state_t)
uint8_t fota_stage_run(const fota_stage_io_t *io);

#endif

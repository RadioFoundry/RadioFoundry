// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA record log (docs/spec/fota.md 4): append-only 16-byte entries in the staging area's first two pages. The
// newest valid entry counts; a torn entry fails its CRC and the one before it counts. Shared by the app and the stage.
#ifndef FOTA_RECORD_H
#define FOTA_RECORD_H

#include <stdbool.h>
#include "hal_fota.h"
#include "fota/fota_format.h"

#define FOTA_LOG_FULL	UINT32_MAX	// free_off of a full page (0 is the first page's first slot)

typedef struct {
	fota_rec_t last;		// the newest valid entry; state FOTA_ST_NONE when there is none
	uint8_t page;		// its page (FOTA_PG_REC0 or FOTA_PG_REC1)
	uint32_t free_off[2];	// per page: the first erased slot after the last used one (area offset), or full
	bool torn[2];		// per page: a slot neither valid nor erased, or unreadable
} fota_log_t;

void fota_log_read(const fota_flash_t *f, fota_log_t *log);
// Append an entry, the newest entry's flags kept; moves to the other page when this one is full. False when the flash
// refused
bool fota_log_append(const fota_flash_t *f, fota_log_t *log, uint8_t state, uint32_t value);
// The same with its own flags (FOTA_REC_*)
bool fota_log_append_flags(const fota_flash_t *f, fota_log_t *log, uint8_t state, uint32_t value, uint8_t flags);
// Leave no torn slot behind: a torn page is erased, after the newest entry moved out of it. False when the flash refused
bool fota_log_tidy(const fota_flash_t *f, fota_log_t *log);

#endif

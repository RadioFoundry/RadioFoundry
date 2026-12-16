// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host-testable optional mode-pack load/swap state machine for RT-4D multi-mode profiles.
#ifndef RFOUNDRY_MODE_LOADER_H
#define RFOUNDRY_MODE_LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "mode_pack.h"

typedef struct {
	// Stop/release the current radio engine and flash/audio path before validating/swapping.
	bool (*stop_radio)(void *ctx);
	// Expand the validated pack into the shared execution window and verify it; false = abort/fail.
	bool (*apply_pack)(uint8_t mode, const uint8_t *pack, size_t len, const mode_pack_header_t *hdr, void *ctx);
	// Start the loaded mode engine (or Radio baseline when mode is MODE_PACK_ID_NONE).
	void (*start_radio)(uint8_t mode, void *ctx);
	// Restore the Radio baseline after a failed load/apply.
	void (*fallback_radio)(void *ctx);
	void *ctx;
} mode_loader_ops_t;

typedef struct {
	uint8_t active_mode;	// MODE_PACK_ID_NONE = Radio baseline
	bool active_loaded;	// true when active_mode is a pack that was loaded successfully
	uint16_t api_version;
	uint32_t max_uncompressed;
	uint32_t loads_ok;
	uint32_t load_failures;
	uint32_t fallbacks;
	uint32_t defers;
	mode_loader_ops_t ops;
} mode_loader_t;

void mode_loader_init(mode_loader_t *l, const mode_loader_ops_t *ops, uint16_t api_version,
		      uint32_t max_uncompressed);
// Load a pack when idle. busy=true (active call/TX) defers without callbacks or changes.
// Re-loading the already active mode is a no-op; invalid packs fall back to Radio baseline.
mode_pack_error_t mode_loader_load(mode_loader_t *l, uint8_t mode, const uint8_t *pack, size_t len, bool busy);
// Return to the Radio baseline (e.g. user leaves a mode or detune); stops/falls back through callbacks.
void mode_loader_unload(mode_loader_t *l);

#endif /* RFOUNDRY_MODE_LOADER_H */

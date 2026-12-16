// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Radio mode profile selection for RT-4D multi-mode support:
//   AUTO (default): detect/switch between all modes (Radio 1 + Radio 2)
//   RADIO1: resident baseline only (FM, DMR, P25 Phase 1, NXDN)
//   RADIO2: optional extended modes only (M17, YSF, D-STAR)
// Host-testable, no RTOS/flash/UI dependencies. See docs/spec/rt4d-multimode-profiles.md.
#ifndef RFOUNDRY_MODE_PROFILE_H
#define RFOUNDRY_MODE_PROFILE_H

#include <stdbool.h>
#include <stdint.h>

#include "mode_pack.h"

// Stored values. 0 = AUTO keeps older settings records (zero-filled) on the previous
// detect-all behavior; the valid range also fits the UI's mode dialog row order.
#define MODE_PROFILE_AUTO	0u
#define MODE_PROFILE_RADIO1	1u
#define MODE_PROFILE_RADIO2	2u
#define MODE_PROFILE_COUNT	3u

// True only for one of the stored profile values.
bool mode_profile_valid(uint8_t profile);
// Invalid stored values fall back to AUTO.
uint8_t mode_profile_normalize(uint8_t profile);
// Baseline modes: FM/AM, DMR, P25 Phase 1, NXDN (resident Radio baseline).
bool mode_profile_allows_baseline(uint8_t profile);
// Extended optional modes: M17, YSF, D-STAR (Radio mode 2 packs/detectors).
bool mode_profile_allows_extended(uint8_t profile);
// True when this profile allows the given optional pack/mode ID (M17/YSF/D-STAR).
bool mode_profile_allows_pack(uint8_t profile, uint8_t pack_id);

#endif /* RFOUNDRY_MODE_PROFILE_H */

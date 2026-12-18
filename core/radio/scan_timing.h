// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The board's retune settle time, shared by the scan engine and the spectrum analyzer without pulling in the codeplug.
#ifndef RADIO_SCAN_TIMING_H
#define RADIO_SCAN_TIMING_H

#ifndef SCAN_SETTLE_MS			// a board define overrides it (radio_sm.h, the scan timing)
#define SCAN_SETTLE_MS		50	// readings right after a retune belong to the last stop
#endif

#endif

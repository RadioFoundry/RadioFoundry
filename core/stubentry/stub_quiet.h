// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's outputs put to rest just before the jump to the RAM monitor (docs/spec/stub-entry.md). The monitor never
// touches the RF chips or the audio, so whatever they are doing at the jump lasts its whole session.
#ifndef STUB_QUIET_H
#define STUB_QUIET_H

#include "board.h"

// The transmitter to receive, then every audio path muted (the receiver, the second receiver, the broadcast
// receiver), then the board's stub_entering. Pins and flags only, no bus traffic: the entry has to work in a bad state
void stub_quiet(const board_t *b);

#endif

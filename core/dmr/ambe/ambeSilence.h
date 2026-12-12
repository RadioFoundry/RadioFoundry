// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#pragma once

// AMBE+2 silence in modem payload order.
#define DMR_AMBE_SILENCE_FRAME 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B
#define DMR_AMBE_SILENCE_BURST DMR_AMBE_SILENCE_FRAME, DMR_AMBE_SILENCE_FRAME, DMR_AMBE_SILENCE_FRAME

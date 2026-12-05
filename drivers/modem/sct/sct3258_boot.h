// SPDX-License-Identifier: BSD-3-Clause-Attribution
// Copyright (c) 2026 Spencer Fowler
// SCT3258 boot block (DMR), for sct_host_t.boot_block. Not MIT: see sct3258_boot.c and
// LICENSES/BSD-3-Clause-Attribution.txt
#ifndef SCT3258_BOOT_H
#define SCT3258_BOOT_H

#include <stdint.h>
#include "sct_host.h"

// Host PCM switch (off at every chip reset): write the word with MEMORY_RW, TYPE 0
// (`84 A9 61 00 05 00 3F 7D F4 00 <bits>`). Bit 0: the chip sends the microphone's 160 samples every 20 ms as a TYPE
// 0x20 field 0x00 report (`00 00 A0` and 320 bytes, MSB first). Bit 1: the speaker plays the host's 160-sample blocks
// (TYPE 0 field 0x00, the same layout); the chip asks for each with `20 00 00` and plays silence when none came.
// Both clear: the chip's own audio paths, as without the block
#define SCT3258_PCM_CTL		0x7DF4
#define SCT3258_PCM_MIC		0x01
#define SCT3258_PCM_SPK		0x02

extern const uint8_t sct3258_dmr_boot[SCT_BOOT_BLOCK_BYTES];

#endif

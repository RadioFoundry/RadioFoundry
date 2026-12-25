// SPDX-License-Identifier: BSD-3-Clause-Attribution
// Copyright (c) 2026 Spencer Fowler
// SCT3258 boot block (DMR), for sct_host_t.boot_block. Not MIT: see sct3258_boot.c and
// LICENSES/BSD-3-Clause-Attribution.txt
#ifndef SCT3258_BOOT_H
#define SCT3258_BOOT_H

#include <stdint.h>
#include "sct_host.h"

#define SCT3258_PCM_CTL		0x7DF4
#define SCT3258_PCM_MIC		0x01
#define SCT3258_PCM_SPK		0x02
#define SCT3258_PCM_FRAMES	0x7DF6

extern const uint8_t sct3258_dmr_boot[SCT_BOOT_BLOCK_BYTES];

#endif

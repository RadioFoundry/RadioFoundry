// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef M17_CODEC_PORT_H
#define M17_CODEC_PORT_H

#include "config.h"
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
#include <stdbool.h>
#include <stdint.h>

enum {
	M17_CODEC_HOOK_COS,
	M17_CODEC_HOOK_EXP2,
	M17_CODEC_HOOK_LOG2,
	M17_CODEC_HOOK_RFFT,
	M17_CODEC_HOOK_IRFFT,
	M17_CODEC_HOOK_COUNT
};

extern volatile bool m17_codec_port_profile;
extern uint32_t m17_codec_port_cycles[M17_CODEC_HOOK_COUNT];
extern uint32_t m17_codec_port_calls[M17_CODEC_HOOK_COUNT];

void m17_codec_port_profile_reset(void);
#endif
#endif
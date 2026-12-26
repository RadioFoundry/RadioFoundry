// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for hrc/dmr_glue.h, for md380DiscTest only: the sample clock
#ifndef DISC_STUB_DMR_GLUE_H
#define DISC_STUB_DMR_GLUE_H

#include <stdint.h>

uint32_t hrc_glue_air_now_us(void);

#endif

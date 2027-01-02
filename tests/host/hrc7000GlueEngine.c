// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 slot engine for hrc7000GluePollTest, with each register write a point where a task can preempt it
#include "modem/hrc7000/hrc7000.h"

void glue_test_wr(hrc7000_t *d, uint32_t off, uint32_t v);
#define hrc7000_wr(d, off, v)	glue_test_wr(d, off, v)
#include "../../drivers/modem/hrc7000/hrc7000_dmr.c"

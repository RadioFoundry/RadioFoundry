// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for FreeRTOS.h, for md380DiscTest only: disc_md380.c only checks its buffer
#ifndef DISC_STUB_FREERTOS_H
#define DISC_STUB_FREERTOS_H

#define configASSERT(x)	((void)0)	// the DMA buffer is not at the MCU's addresses here

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FreeRTOS the spectrum sweep's host test needs (spectrumTest.c): one thread, so the critical sections are empty
#ifndef SPECTRUM_STUB_FREERTOS_H
#define SPECTRUM_STUB_FREERTOS_H

#define taskENTER_CRITICAL()	((void)0)
#define taskEXIT_CRITICAL()	((void)0)

#endif

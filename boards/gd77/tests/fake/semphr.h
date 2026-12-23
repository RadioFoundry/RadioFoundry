// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for semphr.h, for gd77RadioTest: the test checks that every take is given back
#ifndef FAKE_SEMPHR_H
#define FAKE_SEMPHR_H

#include <stdint.h>

typedef void *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t s, uint32_t wait);
int xSemaphoreGive(SemaphoreHandle_t s);

#endif

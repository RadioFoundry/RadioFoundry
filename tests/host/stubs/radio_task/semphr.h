// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for semphr.h, for radioTaskTest only
#ifndef RADIO_TASK_STUB_SEMPHR_H
#define RADIO_TASK_STUB_SEMPHR_H

#include "FreeRTOS.h"

typedef void *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);

#endif

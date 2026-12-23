// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for semphr.h, for the dataFlash tests only: one mutex whose depth the test reads
#ifndef DATA_FLASH_STUB_SEMPHR_H
#define DATA_FLASH_STUB_SEMPHR_H

#include "FreeRTOS.h"

SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf);
int xSemaphoreTake(SemaphoreHandle_t m, TickType_t wait);
int xSemaphoreGive(SemaphoreHandle_t m);

#endif

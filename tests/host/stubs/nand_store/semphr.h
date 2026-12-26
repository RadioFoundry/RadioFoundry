// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for semphr.h, for nandStoreTest only: one recursive mutex whose depth the test reads
#ifndef NAND_STORE_STUB_SEMPHR_H
#define NAND_STORE_STUB_SEMPHR_H

#include "FreeRTOS.h"

SemaphoreHandle_t xSemaphoreCreateRecursiveMutexStatic(StaticSemaphore_t *buf);
int xSemaphoreTakeRecursive(SemaphoreHandle_t m, TickType_t wait);
int xSemaphoreGiveRecursive(SemaphoreHandle_t m);

#endif

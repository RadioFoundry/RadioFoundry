// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for FreeRTOS.h, for nandStoreTest only: the types its mutex and scheduler calls use
#ifndef NAND_STORE_STUB_FREERTOS_H
#define NAND_STORE_STUB_FREERTOS_H

#include <stdint.h>

typedef void *SemaphoreHandle_t;
typedef uint32_t TickType_t;
#define portMAX_DELAY	0xFFFFFFFFu

#endif

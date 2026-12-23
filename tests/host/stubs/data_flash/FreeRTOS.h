// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for FreeRTOS.h, for the dataFlash tests only: the types the data flash's mutex uses
#ifndef DATA_FLASH_STUB_FREERTOS_H
#define DATA_FLASH_STUB_FREERTOS_H

#include <stdint.h>

typedef void *SemaphoreHandle_t;
typedef void *TaskHandle_t;
typedef uint32_t TickType_t;
#define portMAX_DELAY	0xFFFFFFFFu

#endif

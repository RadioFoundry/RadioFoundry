// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for FreeRTOS.h, for nandStoreTest only: the types its mutex and scheduler calls use, and those of
// core/app/rtos_static.h
#ifndef NAND_STORE_STUB_FREERTOS_H
#define NAND_STORE_STUB_FREERTOS_H

#include <stdint.h>

typedef void *SemaphoreHandle_t;
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
typedef uint32_t StackType_t;
typedef uint32_t UBaseType_t;
typedef struct { int x; } StaticTask_t;
typedef struct { int x; } StaticQueue_t;
typedef struct { int x; } StaticSemaphore_t;
#define configSTACK_DEPTH_TYPE	uint32_t
typedef uint32_t TickType_t;
#define portMAX_DELAY	0xFFFFFFFFu

#endif

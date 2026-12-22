// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for FreeRTOS.h, for usbSwitchTest only: what drivers/usb calls, on the test's clock, and the types of
// core/app/rtos_static.h
#ifndef USB_STUB_FREERTOS_H
#define USB_STUB_FREERTOS_H

#include <stdint.h>

typedef void *SemaphoreHandle_t;
typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
typedef uint32_t StackType_t;
typedef uint32_t UBaseType_t;
typedef struct { int x; } StaticTask_t;
typedef struct { int x; } StaticQueue_t;
typedef struct { int x; } StaticSemaphore_t;
#define configSTACK_DEPTH_TYPE	uint32_t
#define portMAX_DELAY		0xFFFFFFFFu
#define pdTRUE			1
#define pdPASS			1
#define pdMS_TO_TICKS(ms)	((TickType_t)(ms))

#endif

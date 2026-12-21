// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for task.h, for usbSwitchTest only
#ifndef USB_STUB_TASK_H
#define USB_STUB_TASK_H

#include "FreeRTOS.h"

void vTaskDelay(TickType_t ticks);
TickType_t xTaskGetTickCount(void);
BaseType_t xTaskCreate(void (*task)(void *), const char *name, uint32_t stack, void *arg, int priority, void *handle);

#endif

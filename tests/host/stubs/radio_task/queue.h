// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for queue.h, for radioTaskTest only
#ifndef RADIO_TASK_STUB_QUEUE_H
#define RADIO_TASK_STUB_QUEUE_H

#include "FreeRTOS.h"

typedef void *QueueHandle_t;
QueueHandle_t xQueueCreateStatic(UBaseType_t len, UBaseType_t size, uint8_t *items, StaticQueue_t *buf);
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t wait);
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t wait);
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t q);

#endif

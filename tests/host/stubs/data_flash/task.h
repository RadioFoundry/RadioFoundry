// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for task.h, for the dataFlash tests only: the scheduler always running, one task
#ifndef DATA_FLASH_STUB_TASK_H
#define DATA_FLASH_STUB_TASK_H

#include "FreeRTOS.h"

#define taskSCHEDULER_RUNNING	2
int xTaskGetSchedulerState(void);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
const char *pcTaskGetName(TaskHandle_t t);

#endif

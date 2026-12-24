// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for task.h, for nandStoreTest only: the scheduler always running, and a delay that returns
#ifndef NAND_STORE_STUB_TASK_H
#define NAND_STORE_STUB_TASK_H

#include "FreeRTOS.h"

#define taskSCHEDULER_RUNNING	2
int xTaskGetSchedulerState(void);
void vTaskDelay(TickType_t ticks);

#endif

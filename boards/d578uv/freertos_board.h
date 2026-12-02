// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings this radio changes from platform/gd32f30x/FreeRTOSConfig.h (read before its defaults)
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H

#include "config.h"

#if CONFIG_DMR
// The RTOS heap holds every task stack and queue, and main RAM (96 KB, no CCM) is this radio's limit with DMR on. The
// radio and host tasks' stacks are sized to their deepest chains (board.mk), not the core's defaults: with the core's
// the heap's least free since start was 1712 bytes on the radio, under the 2 KB tests/hil/test_task_stacks.py asks
// for; sized, about 1.1 KB more (the debug link's tasks view, tasks.heap_min_free)
#define configTOTAL_HEAP_SIZE	(22 * 1024)
#endif

#endif

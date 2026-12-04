// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings this radio changes from platform/gd32f30x/FreeRTOSConfig.h (read before its defaults)
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H

#include "config.h"

#if CONFIG_DMR
// The RTOS heap holds every task stack and queue, and main RAM (96 KB, no CCM) is this radio's limit with DMR on. The
// task stacks are sized to their deepest chains (board.mk) and there is no timer task (FreeRTOSConfig.h): at 22 KB
// with P25's vocoder task and larger stacks the heap's least free since start was 1216 bytes on the radio after P25
// calls (the debug link's tasks view, tasks.heap_min_free). The sizing gives back about 2.5 KB, so 20.5 KB keeps about
// 2.3 KB, above the 2 KB tests/hil/test_task_stacks.py asks for
#define configTOTAL_HEAP_SIZE	(20 * 1024 + 512)
#endif

#endif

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
// calls (the debug link's tasks view, tasks.heap_min_free). With the sizing, 20.5 KB + 64 bytes keeps 2.1 KB after P25
// calls, above the 2 KB tests/hil/test_task_stacks.py asks for
#if CONFIG_NXDN_DATA
// Pay for the larger modem task stack without spending the measured heap reserve.
#define configTOTAL_HEAP_SIZE	(20 * 1024 + 704)
#else
#define configTOTAL_HEAP_SIZE	(20 * 1024 + 576)
#endif
#endif

#endif

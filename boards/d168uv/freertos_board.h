// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings this radio changes from platform/gd32f30x/FreeRTOSConfig.h (read before its defaults)
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H

// The tasks take the heap at start: 24 KB left under the 2 KB free tests/hil/test_task_stacks.py asks for
#define configTOTAL_HEAP_SIZE	(26 * 1024)

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings this radio changes from platform/hrc7000/FreeRTOSConfig.h (read before its defaults)
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H

// The RTOS heap holds every task stack and queue. The platform's 40 KB had 11 KB never used here (tasks.heap_min_free),
// and main RAM is this radio's limit: 34 KB keeps 5 KB spare, more than tests/hil/test_task_stacks.py's 2 KB plus a
// zone share send's 1 KB, and lets a CONFIG_NET_USRP=y build fit
#define configTOTAL_HEAP_SIZE	(34 * 1024)

#endif

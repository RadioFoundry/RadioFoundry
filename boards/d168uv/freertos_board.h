// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings this radio changes from platform/gd32f30x/FreeRTOSConfig.h (read before its defaults)
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H

// The tasks take the heap at start, leaving 728 bytes of 26 KB: under the 2 KB tests/hil/test_task_stacks.py asks for,
// and a zone share's 1 KB record (ui_svc_zone_send) failed the allocation, which restarts the radio. SRAM is no limit
// here (224 KB, about 75 KB unused)
#define configTOTAL_HEAP_SIZE	(32 * 1024)

#endif

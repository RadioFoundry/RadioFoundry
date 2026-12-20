// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings this radio changes from platform/stm32u5/FreeRTOSConfig.h (read before its defaults)
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H

// The RTOS heap holds every task stack and queue. The platform's 24 KB left about 4 KB at the least with P25 and NXDN
// on; the air tap's own task (modem_d890uv.c) takes about 2.4 KB more. SRAM is no limit on this radio (768 KB), so
// 32 KB keeps the 2 KB tests/hil/test_task_stacks.py asks for with room. The debug link's tasks view reports the least
// free since start (tasks.heap_min_free)
#define configTOTAL_HEAP_SIZE	(32 * 1024)

#endif

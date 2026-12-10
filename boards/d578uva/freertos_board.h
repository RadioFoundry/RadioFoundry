// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings for the AT-D578UV's Artery builds: the GD32 builds' (boards/d578uv/freertos_board.h). The heap
// there is sized for 96 KB of SRAM; this build has 128 KB (memory.ld) and keeps about the same heap, the rest left to
// features
#ifndef D578UVA_FREERTOS_BOARD_H
#define D578UVA_FREERTOS_BOARD_H

#include "../d578uv/freertos_board.h"

#if CONFIG_DMR && CONFIG_AIR
// P25 and NXDN: the modem task runs the air tap (boards/d578uv/modem_d578uv.c), and zone sharing's 1 KB send fits
// here (config.mk), unlike on the GD32 builds. The task stacks are sized to their chains (board.mk) and there is no
// timer task (FreeRTOSConfig.h), about 2.9 KB less than at 22.75 KB, which kept about 2.2 KB spare beside a zone
// share send: 21 KB keeps about 3.1 KB, above the 2 KB tests/hil/test_task_stacks.py asks for, with 1 KB to spare
// until a radio measures it
#undef configTOTAL_HEAP_SIZE
#if CONFIG_NXDN_DATA
// Pay for the larger modem task stack out of main RAM.
#define configTOTAL_HEAP_SIZE	(21 * 1024 + 128)
#else
#define configTOTAL_HEAP_SIZE	(21 * 1024)
#endif
#elif CONFIG_DMR
// 256 bytes less than the GD32's: this platform's GPS task stack is 320 bytes smaller (platform/at32f43x/gps_uart:
// hardware floating point), so the heap still has about 60 bytes more spare than the GD32 sizing gives this build
#undef configTOTAL_HEAP_SIZE
#define configTOTAL_HEAP_SIZE	(20 * 1024 + 256)
#endif

#endif

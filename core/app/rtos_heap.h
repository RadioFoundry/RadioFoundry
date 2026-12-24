// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RTOS heap's size. Task stacks and kernel objects have memory of their own (app/rtos_static.h); the heap holds
// only buffers a feature takes while it runs and gives back (pvPortMalloc). Each one's size is below, checked against
// its type where it is allocated; the platform's FreeRTOSConfig.h, which includes this, adds its own to RTOS_HEAP_CORE,
// counts them all in RTOS_HEAP_NEED_COUNT and sizes the heap with RTOS_HEAP_SIZE. Only macros: FreeRTOSConfig.h reads
// it before any FreeRTOS type exists
#ifndef RTOS_HEAP_H
#define RTOS_HEAP_H

#include "config.h"

// heap_4's cost of a block: its 8-byte header, the size rounded up to 8
#define RTOS_HEAP_BLOCK(n)		((((n) + 7u) & ~7u) + 8u)
#define RTOS_HEAP_ZONE_SHARE		1024u	// core/ui/ui_svc_zone.c: the record being sent (ZS_RECORD_MAX)
#define RTOS_HEAP_AIR_RAW		1396u	// core/debuglink/debuglink_air.c: a bench session's receive ring
#define RTOS_HEAP_DMR_SOFT		1996u	// core/dmr/fec/dmrSoftComb.h: a combiner the modem glue holds while DMR runs
#define RTOS_HEAP_COUNT_MAX		4u	// the blocks RTOS_HEAP_SIZE is checked for

#define RTOS_HEAP_MAX(a, b)		((a) > (b) ? (a) : (b))
#define RTOS_HEAP_CORE_ZS		(CONFIG_ZONE_SHARE ? RTOS_HEAP_BLOCK(RTOS_HEAP_ZONE_SHARE) : 0u)
#define RTOS_HEAP_CORE_AIR		(CONFIG_AIR_RAW ? RTOS_HEAP_BLOCK(RTOS_HEAP_AIR_RAW) : 0u)
// The core's blocks, all at once: their sum, the largest and how many
#define RTOS_HEAP_CORE			(RTOS_HEAP_CORE_ZS + RTOS_HEAP_CORE_AIR)
#define RTOS_HEAP_CORE_LARGEST		RTOS_HEAP_MAX(RTOS_HEAP_CORE_ZS, RTOS_HEAP_CORE_AIR)
#define RTOS_HEAP_CORE_COUNT		((RTOS_HEAP_CORE_ZS ? 1u : 0u) + (RTOS_HEAP_CORE_AIR ? 1u : 0u))

// The heap for count blocks, at most one of each, that add up to sum, the largest of them largest. Two always fit in
// their sum: with one held, the free bytes are one piece, before it or after it. heap_4 takes the first free block
// that fits, so three or more, freed in another order than they were taken, can leave the free bytes in pieces: each
// block past the second keeps one more of the largest free. Every order of taking and freeing up to four blocks fits
// in this (tests/host/rtosHeapTest.c); one more of the largest alone is short for four. The 32 bytes: heap_4's alignment of the
// array's start and its end marker. Never empty: heap_4 needs an array even where nothing allocates
#define RTOS_HEAP_SIZE(sum, largest, count)	((sum) + ((count) > 2u ? ((count) - 2u) * (largest) : 0u) + 32u)

#endif

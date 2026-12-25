// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The device header the first stage (boot/stage.c) is built with in stageFlowTest.c: the few core registers it touches,
// and a reset and a start of the application that come back to the test
#ifndef STAGE_PLATFORM_H
#define STAGE_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

typedef struct { uint32_t VTOR; } fake_scb_t;
typedef struct { uint32_t CYCCNT, CTRL; } fake_dwt_t;
typedef struct { uint32_t DEMCR; } fake_coredebug_t;
extern fake_scb_t fake_scb;
extern fake_coredebug_t fake_coredebug;
fake_dwt_t *fake_dwt(void);	// each access moves the cycle counter on
void fake_barrier(void);	// back to the test once the vector table is the application's
void fake_reset(void);

#define SCB				(&fake_scb)
#define DWT				(fake_dwt())
#define CoreDebug			(&fake_coredebug)
#define CoreDebug_DEMCR_TRCENA_Msk	(1u << 24)
#define DWT_CTRL_CYCCNTENA_Msk		1u
#define __DSB()				fake_barrier()
#define __ISB()				((void)0)
#define NVIC_SystemReset()		fake_reset()

#define STAGE_RESET_HZ	8000000u
#define STAGE_STUB_RUN	0x20000000u
#define STAGE_STUB_MAX	8192u

static inline bool stage_stub_ok(const uint8_t *img, uint32_t len)
{
	return img != 0 && len != 0;
}

#endif

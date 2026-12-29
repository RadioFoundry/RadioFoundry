// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The output stream (platform.h): TIMER5's update request on DMA1 channel 2, its only channel (GD32F30x user manual
// 10.4.9, Table 10-4). The channel's other requests (UART3_RX, DAC_CH0, TIMER7_CH0) are never enabled here: the
// UART and the DAC run without DMA, and TIMER7 only triggers the ADC stream. The caller runs the timer and sets its
// update DMA request
#include "platform.h"

#define OUT_DMA		DMA1_BASE
#define OUT_CH		2u

void gd32_out_stream_start(volatile uint32_t *reg, const void *buf, uint16_t len, bool wide)
{
	RCU_AHBEN |= RCU_AHBEN_DMA1EN;
	(void)RCU_AHBEN;
	DMA_CHCTL(OUT_DMA, OUT_CH) = 0;
	DMA_INTC(OUT_DMA) = DMA_INTC_ALL(OUT_CH);
	DMA_CHPADDR(OUT_DMA, OUT_CH) = (uint32_t)(uintptr_t)reg;
	DMA_CHMADDR(OUT_DMA, OUT_CH) = (uint32_t)(uintptr_t)buf;
	DMA_CHCNT(OUT_DMA, OUT_CH) = len;
	// A byte or halfword item to a 32-bit register: the DMA writes it zero-extended (the manual's Table 10-1)
	DMA_CHCTL(OUT_DMA, OUT_CH) = DMA_CHCTL_DIR | DMA_CHCTL_MNAGA | DMA_CHCTL_CMEN | DMA_CHCTL_PWIDTH_32 |
		(wide ? DMA_CHCTL_MWIDTH_16 : 0u) | DMA_CHCTL_HTFIE | DMA_CHCTL_FTFIE | DMA_CHCTL_PRIO_HIGH;
	DMA_CHCTL(OUT_DMA, OUT_CH) |= DMA_CHCTL_CHEN;
}

void gd32_out_stream_stop(void)
{
	DMA_CHCTL(OUT_DMA, OUT_CH) = 0;
	DMA_INTC(OUT_DMA) = DMA_INTC_ALL(OUT_CH);
}

uint16_t gd32_out_stream_left(void)
{
	return (uint16_t)DMA_CHCNT(OUT_DMA, OUT_CH);
}

void gd32_out_stream_ack(void)
{
	DMA_INTC(OUT_DMA) = DMA_INTC_ALL(OUT_CH);
}

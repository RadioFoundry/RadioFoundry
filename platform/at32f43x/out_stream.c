// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The output stream (platform.h): TMR6's overflow request on DMA1 channel 3, by the flexible mapping (AT32F435/437
// reference manual 9.4, request 8). Each request moves the next word of a circular buffer to a register, so a
// sample's output takes no interrupt and waits for none. Words on both sides: the manual doesn't say how a narrower
// one is extended. The caller runs the timer with its overflow request on
#include "platform.h"

#define OUT_CH		3u

void at32_out_stream_start(volatile uint32_t *reg, const uint32_t *buf, uint16_t len)
{
	CRM_AHBEN1 |= CRM_AHBEN1_DMA1EN;
	(void)CRM_AHBEN1;
	DMA_CCTRL(DMA1_BASE, OUT_CH) = 0;
	DMA_CLR(DMA1_BASE) = DMA_CLR_ALL(OUT_CH);
	DMA_MUXSEL(DMA1_BASE) = DMA_MUXSEL_TBL_SEL;
	DMA_MUXCCTRL(DMA1_BASE, OUT_CH) = DMA_REQ_TMR6_OVF;
	DMA_CPADDR(DMA1_BASE, OUT_CH) = (uint32_t)(uintptr_t)reg;
	DMA_CMADDR(DMA1_BASE, OUT_CH) = (uint32_t)(uintptr_t)buf;
	DMA_CDTCNT(DMA1_BASE, OUT_CH) = len;
	DMA_CCTRL(DMA1_BASE, OUT_CH) = DMA_CCTRL_DTD | DMA_CCTRL_PWIDTH_32 | DMA_CCTRL_MWIDTH_32 | DMA_CCTRL_MINCM |
		DMA_CCTRL_LM | DMA_CCTRL_CHPL_HIGH;
	DMA_CCTRL(DMA1_BASE, OUT_CH) |= DMA_CCTRL_CHEN;
}

// Plain register writes: safe from any context
void at32_out_stream_stop(void)
{
	if (CRM_AHBEN1 & CRM_AHBEN1_DMA1EN) {
		DMA_CCTRL(DMA1_BASE, OUT_CH) = 0;
		DMA_CLR(DMA1_BASE) = DMA_CLR_ALL(OUT_CH);
	}
}

uint16_t at32_out_stream_left(void)
{
	return (uint16_t)DMA_CDTCNT(DMA1_BASE, OUT_CH);
}

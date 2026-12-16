// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D air interface provider: P25/NXDN symbols over the HF6853 USART3 link.
#ifndef RT4D_AIR_H
#define RT4D_AIR_H

#include "hal_air.h"

extern const hal_air_t rt4d_air;

// Called from the radio task (status poll) to parse HF6853 frames, deliver received symbol chunks and pace TX.
void rt4d_air_service(void);

// Optional tap of received symbol records while an air session is open (VFO auto-detect keeps its sync detector
// fed from the same stream; called synchronously in the radio task, nsyms = 144 at 4800 or 72 at 2400 sym/s).
typedef void (*rt4d_air_rx_tap_fn)(const uint8_t *frame, uint16_t nsyms, void *ctx);
void rt4d_air_set_rx_tap(rt4d_air_rx_tap_fn fn, void *ctx);
// True while an air session is open (provider active for a P25/NXDN channel).
bool rt4d_air_open(void);
// Received symbol records delivered to the air session since boot (diagnostics).
uint32_t rt4d_air_rx_frames(void);

// VFO auto-detect calibration RX stream (B5 opt 6 + BE) outside an air session. No frequency tune here:
// the core's tuned BK4819 receive path supplies the discriminator signal.
bool rt4d_air_calibration_start(bool mode2400);
void rt4d_air_calibration_stop(void);

#endif

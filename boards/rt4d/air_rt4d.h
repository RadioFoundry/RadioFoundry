// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D air interface provider: P25/NXDN symbols over the HF6853 USART3 link.
#ifndef RT4D_AIR_H
#define RT4D_AIR_H

#include "hal_air.h"

extern const hal_air_t rt4d_air;

// Called from the radio task (status poll) to parse HF6853 frames, deliver received symbol chunks and pace TX.
void rt4d_air_service(void);

#endif

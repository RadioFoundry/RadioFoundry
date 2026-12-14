// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D RF side: the BK4819's 3-wire bus on PB9/PB7/PB8 and the audio routing switches.
#ifndef RT4D_RF_H
#define RT4D_RF_H

#include <stdbool.h>
#include "rf/rfbus/rfbus.h"

void rt4d_rf_init(void);
// The BK4819's register bus, for drivers/rf/bk4819
rfbus_t *rt4d_bk4819_bus(void);
// Route the speaker: false = the analog BK4819 path, true = the DMR baseband's (PF8 DIG_ANA_AF_SW, PB10 ANA_SW)
void rt4d_audio_set(bool digital);
void rt4d_rx_audio(void);
void rt4d_af_mute(bool on);

#endif

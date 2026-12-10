// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's state for a BT01 mic running RadioFoundry's mic firmware (ui_bt01_rf.c, CONFIG_BT01_RF)
#ifndef UI_BT01_RF_H
#define UI_BT01_RF_H
#include "radio/radio.h"
void ui_bt01_rf_tick(const radio_view_t *v, uint32_t now);
#endif

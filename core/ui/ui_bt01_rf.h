// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's state for a BT01 mic running RadioFoundry's mic firmware (ui_bt01_rf.c, CONFIG_BT01_RF)
#ifndef UI_BT01_RF_H
#define UI_BT01_RF_H
#include "radio/radio.h"
#include "input/bt_at/bt01_rf.h"
#include "ui_screens.h"
void ui_bt01_rf_tick(const radio_view_t *v, uint32_t now);
// The mic's copy of the settings (ui_menus.c): a row as Settings lists it, and a change from the mic
const ui_item_t *ui_set_row(uint8_t g, uint8_t i, bt01_rf_set_t *r);
bool ui_set_row_put(uint8_t g, uint8_t i, uint8_t id, uint8_t op, int32_t v);
uint8_t ui_set_group_count(void);
uint8_t ui_set_item_count(uint8_t g);
// The mic's pages (ui_menus.c, ui_menus_net.c): Recent's rows and talking to one, the Net screens' words
bool ui_recent_row(uint16_t i, ui_item_t *it);
bool ui_recent_talk(uint16_t i);
void ui_net_mic_text(char *t, size_t cap);	// CONFIG_OTAR (the fork's)
#endif

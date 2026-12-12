// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's state for a BT01 mic running RadioFoundry's mic firmware (ui_bt01_rf.c, CONFIG_BT01_RF)
#ifndef UI_BT01_RF_H
#define UI_BT01_RF_H
#include "radio/radio.h"
#include "input/bt_at/bt01_rf.h"
#include "ui_screens.h"
void ui_bt01_rf_tick(const radio_view_t *v, uint32_t now);
uint32_t ui_bt01_rf_idle_ms(uint32_t idle_ms);	// the UI task's idle wait: shorter while a page's rows go to the mic
// The mic's copy of the settings (ui_menus.c): a row as Settings lists it, and a change from the mic
const ui_item_t *ui_set_row(uint8_t g, uint8_t i, bt01_rf_set_t *r);
bool ui_set_row_put(uint8_t g, uint8_t i, uint8_t id, uint8_t op, int32_t v);
uint8_t ui_set_group_count(void);
uint8_t ui_set_item_count(uint8_t g);
// The mic's pages (ui_menus.c, ui_menus_net.c): Recent's rows and talking to one, the Net screens' words
bool ui_recent_row(uint16_t i, ui_item_t *it);
bool ui_recent_talk(uint16_t i);
void ui_net_mic_text(char *t, size_t cap);	// CONFIG_OTAR (the fork's)
// The mic's view of the radio's menus (ui_app_mic.h): screen scr with arg on top of the stack for a moment, as if
// open (false: not a list, or no room); ui_mic_end puts the radio's own screen back and says where a SELECT between
// them went (GO: a list, *scr / *arg; RADIO: a screen that isn't one, left open on the radio)
enum { UI_MIC_STAY, UI_MIC_GO, UI_MIC_BACK, UI_MIC_HOME, UI_MIC_RADIO };
bool ui_mic_begin(uint8_t scr, uint16_t arg);
uint8_t ui_mic_end(uint8_t *scr, uint16_t *arg);
void ui_mic_focus(uint16_t i);
#endif

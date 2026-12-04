// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the UI has the radio say (docs/spec/voice-prompts.md 4): sentences of phrase IDs built from the radio view and
// handed to ui_svc_say. CONFIG_VOICE_PROMPTS; without it these do nothing
#ifndef UI_SPEAK_H
#define UI_SPEAK_H

#include <stdint.h>
#include <stdbool.h>
#include "radio/radio.h"

// Every UI tick: the channel, zone or VFO frequency changed since the last call. user: a key was pressed just now
// (a change the radio made on its own, a scan stop or dual watch, is not spoken)
void ui_speak_follow(const radio_view_t *v, bool user);
// Speak status: the channel or the VFO's frequency, the mode and on DMR the talk target, the power, the battery
void ui_speak_status(const radio_view_t *v);
// Why the radio can't speak now, NULL if it can: not in this build, no phrase pack loaded, or (on) the setting off.
// The Settings row asks with on false (its own value is the switch)
const char *ui_speak_why_not(bool on);
// The sentence ui_speak_status would say (for tests): its length
uint8_t ui_speak_status_ids(const radio_view_t *v, uint8_t *ids, uint8_t max);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A speaker microphone's protocol on the module's data link (docs/spec/bluetooth.md 8). bt_dev.c owns the
// module, the lock, the send header and the raw log; an accessory protocol gives these functions and nothing else.
// One implementation is built at a time, picked by its switch: bt_spkmic_bt01.c (CONFIG_BT01, drivers/accessory/bt01.h).
// Every call but bt_spkmic_init and bt_spkmic_key runs under the port's lock, in the key scan's task unless noted.
#ifndef BT_SPKMIC_H
#define BT_SPKMIC_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "hal_bt.h"

// A speaker microphone protocol is built: a new one adds its switch here and a bt_spkmic_<name>.c under it
#define BT_SPKMIC	(CONFIG_BT01)

#define BT_SPKMIC_OUT		172u	// the longest payload an implementation sends: the caller's buffer
#define BT_SPKMIC_WAIT_MS	1000u	// a send the module never answered stops holding the next

// At start, before the module runs
void bt_spkmic_init(void);
// A binary payload from the tunnel (bt_t mic_bin): the first kept bytes of len
void bt_spkmic_payload(const uint8_t *p, uint16_t kept, uint16_t len);
// Each poll: on false when the module is off, not set up or has no device linked (the session ends). True while the
// microphone holds PTT
bool bt_spkmic_tick(bool on, uint32_t now);
// The next payload due into out (BT_SPKMIC_OUT bytes), 0 none. send_wait: the module hasn't answered the last send
uint16_t bt_spkmic_next(bool send_wait, const char *module_ver, uint32_t now, uint8_t *out);
// The key the microphone holds, in the radio's key numbering, 0 none. Any task: single byte reads, no lock
uint8_t bt_spkmic_key(void);
// hal_bt_t.mic_view, mic_setting and mic_zone (hal_bt.h), from the core's task
void bt_spkmic_view(const hal_bt_mic_view_t *v);
uint8_t bt_spkmic_setting(uint8_t *value);
void bt_spkmic_zone(uint8_t index, const char *name, uint8_t size);
// The radio is turning off: a linked microphone is told to turn off too (hal_bt_t.mic_off)
void bt_spkmic_off(void);
// The hands-free path changed (bt_dev.h BT_ROUTE_*): received audio to the microphone or not
void bt_spkmic_audio(uint8_t route);
// hal_bt_t.mic_fix, from the core's task
void bt_spkmic_fix(const hal_bt_mic_fix_t *f);
#if CONFIG_BT01_RF
// hal_bt_t.mic_rf_frame and mic_rf_take (hal_bt.h), from the core's task
void bt_spkmic_rf_frame(const uint8_t *f, uint16_t n);
uint16_t bt_spkmic_rf_take(uint32_t *arg);
bool bt_spkmic_rf_free(void);	// the last frame has gone (a flag read: no lock)
// The microphone's own volume, 0 off or 1-BT01_RF_VOL_MAX (bt01_rf.h 7B); -1 none said: the radio's knobs. Any task:
// a single byte, no lock
int8_t bt_spkmic_volume(void);
// Band B's in a dual watch (7B): its own, or band A's (an older mic, or none said). The same rules
int8_t bt_spkmic_volume_b(void);
#endif

#endif

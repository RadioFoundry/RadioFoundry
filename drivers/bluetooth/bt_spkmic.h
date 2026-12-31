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

#define BT_SPKMIC_ID_OPEN	0x01u	// a microphone's opening starts with it (bt_state.h bt_data_end)
#define BT_SPKMIC_OUT		172u	// the longest payload an implementation sends: the caller's buffer
#define BT_SPKMIC_WAIT_MS	1000u	// a send the module never answered stops holding the next

// At start, before the module runs
void bt_spkmic_init(void);
// A binary payload from the tunnel (bt_t mic_bin): the first kept bytes of len, only from a device
// that may use PTT and keys. An opening that came before it might is given once it may, as its id alone
void bt_spkmic_payload(const uint8_t *p, uint16_t kept, uint16_t len);
// Each poll: on false when the module is off, not set up or has no microphone linked (the session ends). may false while
// the data link may not use PTT and keys: PTT and the key are let go, and the session goes on after it. hold: may is
// false only until the core judges a device that just linked (bt_link_pending): a PTT held since it last might stays
// held until it is let go, nothing else acts. True while the microphone holds PTT
bool bt_spkmic_tick(bool on, bool may, bool hold, uint32_t now);
// Bytes were lost, a release may be among them: PTT and the key are let go at once, so a press read after the loss
// still counts. From the parser too (bt_dev_byte), under the lock
void bt_spkmic_lost(void);
// The next payload due into out (BT_SPKMIC_OUT bytes), 0 none. send_wait: the module hasn't answered the last send
uint16_t bt_spkmic_next(bool send_wait, const char *module_ver, uint32_t now, uint8_t *out);
// The key the microphone holds, in the radio's key numbering, 0 none. Any task: single byte reads, no lock
uint8_t bt_spkmic_key(void);
// hal_bt_t.mic_view, mic_setting and mic_zone (hal_bt.h), from the core's task
void bt_spkmic_view(const hal_bt_mic_view_t *v);
uint8_t bt_spkmic_setting(uint8_t *value);
void bt_spkmic_zone(uint8_t index, const char *name, uint8_t size);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Bluetooth (docs/spec/bluetooth.md): the board's module (board.bt) and what the core keeps of it, the paired list (in
// the codeplug settings area, CODEPLUG_KEY_BT_PEER) and the user's settings (settings_t bt_off, bt_flags). The UI uses
// this, never board.bt directly. The service runs on the housekeeping task (bt_tick); the UI reads from its own task,
// the module's commands only queue (the board's key scan sends them), and the UI's changes to the paired list are a
// storage job (storage_job_post): true once queued, false while another job waits
#ifndef RFOUNDRY_BT_H
#define RFOUNDRY_BT_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "hal_bt.h"

#define BT_PAIRED_MAX		8u	// devices the paired list keeps (its key family has room for 16)

// settings_t bt_flags (settings-store.md): the levels stored as (level + 3) % 5, so a record from before reads the
// default level 2
#define BT_FLAG_MIC_SHIFT	0
#define BT_FLAG_SPK_SHIFT	3
#define BT_FLAG_LEVEL_MASK	0x07u
#define BT_FLAG_PTT_TOGGLE	0x40u	// a PTT button press toggles transmit
#define BT_FLAG_LOCAL_SPK	0x80u	// the radio's speaker plays too with a headset linked

static inline uint8_t bt_flag_level(uint8_t flags, uint8_t shift)
{
	uint8_t v = (uint8_t)((flags >> shift) & BT_FLAG_LEVEL_MASK);
	return v < HAL_BT_GAIN_LEVELS ? (uint8_t)((v + 2u) % HAL_BT_GAIN_LEVELS) : HAL_BT_GAIN_DEFAULT;
}

static inline uint8_t bt_flag_set_level(uint8_t flags, uint8_t shift, uint8_t level)
{
	if (level >= HAL_BT_GAIN_LEVELS) {
		level = HAL_BT_GAIN_DEFAULT;
	}
	uint8_t v = (uint8_t)((level + 3u) % HAL_BT_GAIN_LEVELS);
	return (uint8_t)((flags & ~(BT_FLAG_LEVEL_MASK << shift)) | (v << shift));
}

// A module is there and answered
bool bt_present(void);
// The module is a serial bridge only (hal_bt_t serial_only): no scan, pairing, name or PIN
bool bt_serial_only(void);
// The module can't do cap (HAL_BT_CAP_*, hal_bt_t.lacks); false without a module
bool bt_lacks(uint8_t cap);
// Its state (zeroed, HAL_BT_ABSENT, without one)
void bt_status(hal_bt_status_t *st);
// The devices the last scan found, the ones linked now, and the paired list, from entry first on; each returns how
// many went to out
uint8_t bt_found(hal_bt_peer_t *out, uint8_t first, uint8_t max);
uint8_t bt_linked(hal_bt_peer_t *out, uint8_t first, uint8_t max);
uint8_t bt_paired(hal_bt_peer_t *out, uint8_t first, uint8_t max);
bool bt_is_paired(const uint8_t addr[6]);
// The user searches or connects: a device that links within 2 minutes is the user's (no question)
bool bt_scan(bool ptt_button);
bool bt_connect(const hal_bt_peer_t *p);
// A paired device's choices: what it may do (HAL_BT_USE_*) and BT_PEER_AUTO; in effect at once if linked
bool bt_set_uses(const uint8_t addr[6], uint8_t uses, uint8_t flags);
// A device linked that the user didn't pair: true while it waits for the user's answer, the device into p
bool bt_pair_request(hal_bt_peer_t *p);
// The answer: accepted, it goes on the paired list with its kind's choices; refused, it gets nothing until the next
// search or start, and its link ends unless that would end another device's
bool bt_pair_answer(bool accept);
// A kind's choices for a newly paired device
uint8_t bt_kind_uses(uint8_t kind);
uint8_t bt_kind_flags(uint8_t kind);
// What a kind can do at all (HAL_BT_USE_*): the choices a menu offers
uint8_t bt_kind_can(uint8_t kind);
bool bt_disconnect(const hal_bt_peer_t *p);	// NULL: every link
// True when ending p's link ends no other device's (the module ends every classic link at once)
bool bt_ends_alone(const hal_bt_peer_t *p);
// Off the paired list and allowed nothing; its link ends only when that ends no other device's
bool bt_forget(const hal_bt_peer_t *p);
// Every device off the paired list, and every link ended
bool bt_forget_all(void);
bool bt_set_name(const char *name);
bool bt_set_pin(const char *pin);
// The settings to the module (at start-up and after each change)
void bt_apply(void);
// The host link over the serial link (CONFIG_BT_HOSTLINK): off at every start, the user turns it on
bool bt_host_link(void);
void bt_set_host_link(bool on);
// From the housekeeping task, about once a second: the settings to the module at the first, then each linked device gets what
// the user allowed it (a new one is asked about: bt_pair_request), and the devices with Auto connect are linked once
// the module comes on
void bt_tick(void);
#if CONFIG_BT01
#include "radio/radio.h"
// From the UI task, each pass: what a linked speaker microphone shows (hal_bt_mic_view_t), from the radio's view
// brightness: the radio's, percent. Returns the brightness the microphone's menu set, percent; 0 none
uint8_t bt_mic_view(const radio_view_t *v, uint8_t brightness);
// A dual watch (CONFIG_DUAL_WATCH): band side (0 A, 1 B) is the view's, other the other band's channel; NULL other: no
// watch. Before bt_mic_view. And the band the microphone's band key picked, taken once: 0 A, 1 B, 0xFF none
void bt_mic_dual(uint8_t side, const hal_bt_mic_side_t *other);
uint8_t bt_mic_band_take(void);
// Settings > Connections > Bluetooth > Mic powers radio: a linked speaker microphone that turns off turns the radio
// off (true once it asked: the start-up task powers off), and the radio turning off tells it (bt_mic_power_off,
// from the power-off path, before the supply goes)
bool bt_mic_power_off_due(void);
void bt_mic_power_off(void);
// The same setting from the board's standby: the Bluetooth module stays powered and the microphone coming back on
// (its link to the module) wakes the radio, as the stock firmware does
bool bt_mic_wakes(void);
#if CONFIG_BT01_RF
// A microphone running RadioFoundry's mic firmware (hal_bt_t.mic_rf_frame, mic_rf_take): a frame for it, and what it
// asked, 0 none. From the UI task
void bt_mic_rf_frame(const uint8_t *f, uint16_t n);
uint16_t bt_mic_rf_take(uint32_t *arg);
bool bt_mic_rf_free(void);	// the last frame has gone to the mic (a list's next row waits for it)
#endif
#endif

// hal_bt_peer_t flags of a paired device
#define BT_PEER_AUTO		0x80u	// linked by the radio when the module comes on

// The paired list's record (codeplug-settings.md 3): kind (BT_PEER_REC_FLAGS set), address, the choices (uses and
// BT_PEER_AUTO), then the name's bytes. A record without the flag (written before the choices) has no choices byte:
// it reads with its kind's. Pure, for the host tests
#define BT_PEER_REC_FLAGS	0x80u
#define BT_PEER_REC_MIN		8u
#define BT_PEER_REC_MAX		(BT_PEER_REC_MIN + HAL_BT_NAME_MAX)
uint8_t bt_peer_pack(const hal_bt_peer_t *p, uint8_t *rec);
bool bt_peer_unpack(const uint8_t *rec, int n, hal_bt_peer_t *p);

#endif

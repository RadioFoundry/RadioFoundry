// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01 speaker microphone (drivers/accessory/bt01.h) as the module's speaker microphone (bt_spkmic.h)
#include "config.h"
#if CONFIG_BT && CONFIG_BT01
#include <string.h>
#include "bt_spkmic.h"
#include "bt_dev.h"
#include "accessory/bt01.h"
#if CONFIG_BT01_RF
#include "accessory/bt01_rf.h"
#endif
#include "hal_time.h"

// The radio's version in block 02, which the mic shows (ours under Mic > About as "Radio ..."): this build's commit, as
// the boot screen and Settings > About show it, so a user can tell what the radio runs from the mic as well
#ifndef RFOUNDRY_GIT
#define RFOUNDRY_GIT "unknown"
#endif
static const char radio_ver[] = RFOUNDRY_GIT;

_Static_assert(BT01_OUT <= BT_SPKMIC_OUT, "the BT01's longest payload fits the caller's buffer");

static bt01_t mic;			// the microphone's session
static hal_bt_mic_view_t view;		// what it shows, the core's copy
static bt01_zone_t zone = { .index = BT01_NO_ZONE };	// another zone for its zone list, the core's answer
static hal_bt_mic_fix_t fix = { .alt_m = INT32_MIN, .utc_hms = 0xFFFFFFFFu, .speed_kmh = 0xFFFFu };	// its clock and GPS page

#if CONFIG_BT01_RF
// RadioFoundry's mic firmware on it (bt01_rf.h): its requests, and the core's latest frame for it
static bt01_rf_link_t rf;
static uint8_t rf_out[BT01_RF_INFO_LEN];
static bool rf_due;		// rf_out waits to go
_Static_assert(BT01_RF_INFO_LEN <= BT_SPKMIC_OUT, "a frame for RadioFoundry's mic firmware fits the caller's buffer");
#endif

void bt_spkmic_init(void)
{
	bt01_init(&mic);
#if CONFIG_BT01_RF
	bt01_rf_reset(&rf);
#endif
}

void bt_spkmic_payload(const uint8_t *p, uint16_t kept, uint16_t len)
{
#if CONFIG_BT01_RF
	uint8_t a1, a2;
	if (kept != 0u && bt01_rf_request(&rf, p, kept, len, &a1, &a2)) {
		bt01_answer(&mic, p[0], a1);
		mic.ack_arg2 = a2;
		bt01_ours(&mic);	// only our firmware sends these
		mic.fresh = true;
		return;
	}
	if (kept != 0u && p[0] == BT01_ID_OPEN) {
		bt01_rf_reset(&rf);	// a new link: its hello says again
		rf_due = false;
	}
#endif
	bt01_payload(&mic, p, kept, len);
}

bool bt_spkmic_tick(bool on, uint32_t now)
{
	if (!on && mic.linked) {
		bt01_down(&mic);	// no module or no link to tell
	}
#if CONFIG_BT01_RF
	if (!on) {
		bt01_rf_reset(&rf);
		rf_due = false;
	}
#endif
	(void)bt01_tick(&mic, now);
	return mic.ptt;
}

// noinline: its locals, the header and the send are never on the key scan's stack together (bt_dev.c mic_send)
__attribute__((noinline)) uint16_t bt_spkmic_next(bool send_wait, const char *module_ver, uint32_t now, uint8_t *out)
{
	if (send_wait && (uint16_t)((uint16_t)now - mic.sent_ms) < BT_SPKMIC_WAIT_MS) {
		return 0;	// the module answers each send (OK, ERR when busy); one at a time
	}
	(void)module_ver;	// the Bluetooth module's own version is not the radio's
	uint16_t n = bt01_next(&mic, &view, radio_ver, &zone, &fix, now, out);
#if CONFIG_BT01_RF
	if (n == 0u && rf_due && rf.rf) {
		// the core's frame for our mic firmware, its sum its last byte, between the BT01's own payloads
		rf_due = false;
		memcpy(out, rf_out, BT01_RF_INFO_LEN);
		mic.sent_ms = (uint16_t)now;
		n = BT01_RF_INFO_LEN;
	}
#endif
	return n;
}

uint8_t bt_spkmic_key(void)
{
	return mic.key;
}

void bt_spkmic_view(const hal_bt_mic_view_t *v)
{
	if (memcmp(&view, v, sizeof(*v)) != 0) {
		if (view.zones != v->zones || view.zone != v->zone) {
			zone.index = BT01_NO_ZONE;	// the codeplug or the zone changed
		}
		bt01_view(&mic, &view, v);
		view = *v;
		bt01_zone_shown(&mic, v);
	}
}

uint8_t bt_spkmic_setting(uint8_t *value)
{
	uint8_t what = HAL_BT_MIC_SET_NONE;
	if (mic.acts != 0u) {
		what = bt01_setting(&mic.act, value, view.zone_size, view.pos);
	} else if ((*value = bt01_ask_zone(&mic, &view, &zone)) != BT01_NO_ZONE) {
		what = HAL_BT_MIC_ASK_ZONE;
	}
	if (what == HAL_BT_MIC_SET_ZONE)
		bt01_zone_picked(&mic, *value, &view, hal_millis());
	if (what == HAL_BT_MIC_SET_BACKLIGHT)
		view.backlight = *value;	// already what the microphone shows: no push for it
	if (what == HAL_BT_MIC_SET_CHANNEL && view.pos == *value + 1u)
		bt01_changed(&mic, BT01_P_CHANNEL);	// no change to come: the microphone still waits for the record
	mic.acts = 0;
	return what;
}

void bt_spkmic_zone(uint8_t index, const char *name, uint8_t size)
{
	memset(zone.name, 0, sizeof(zone.name));
	if (name != NULL) {
		memcpy(zone.name, name, sizeof(zone.name));
	}
	zone.size = name != NULL ? size : 0u;
	zone.index = index;
}

void bt_spkmic_off(void)
{
	bt01_power_off(&mic);
}

void bt_spkmic_audio(uint8_t route)
{
	bt01_speaker(&mic, route == BT_ROUTE_RX);
}

void bt_spkmic_fix(const hal_bt_mic_fix_t *f)
{
	if (((fix.gps ^ f->gps) & (HAL_BT_MIC_GPS_ON | HAL_BT_MIC_GPS_FIX)) != 0u) {
		bt01_changed(&mic, 0);	// the status push carries the GPS state
	}
	fix = *f;
}
#if CONFIG_BT01_RF
void bt_spkmic_rf_frame(const uint8_t *f, uint16_t n)
{
	if (n != BT01_RF_INFO_LEN || !rf.rf) {
		return;
	}
	memcpy(rf_out, f, n);	// the latest wins: one not sent yet is stale
	rf_due = true;
}

bool bt_spkmic_rf_free(void)
{
	return !*(volatile const bool *)&rf_due;
}

uint16_t bt_spkmic_rf_take(uint32_t *arg)
{
	uint16_t w = rf.want;
	*arg = rf.arg;
	rf.want = 0;
	return w;
}

int8_t bt_spkmic_volume(void)
{
	return *(volatile const int8_t *)&rf.vol;
}

int8_t bt_spkmic_volume_b(void)
{
	int8_t b = *(volatile const int8_t *)&rf.vol_b;
	return b >= 0 ? b : bt_spkmic_volume();
}
#endif
#endif

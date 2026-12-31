// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01 speaker microphone (drivers/accessory/bt01.h) as the module's speaker microphone (bt_spkmic.h)
#include "config.h"
#if CONFIG_BT && CONFIG_BT01
#include <string.h>
#include "bt_spkmic.h"
#include "accessory/bt01.h"
#include "hal_time.h"

_Static_assert(BT01_OUT <= BT_SPKMIC_OUT, "the BT01's longest payload fits the caller's buffer");
_Static_assert(BT01_ID_OPEN == BT_SPKMIC_ID_OPEN, "the opening's id");

static bt01_t mic;			// the microphone's session
static hal_bt_mic_view_t view;		// what it shows, the core's copy
static bt01_zone_t zone = { .index = BT01_NO_ZONE };	// another zone for its zone list, the core's answer

void bt_spkmic_init(void)
{
	bt01_init(&mic);
}

void bt_spkmic_payload(const uint8_t *p, uint16_t kept, uint16_t len)
{
	bt01_payload(&mic, p, kept, len);
}

static bool kept;	// PTT held since the microphone last might

void bt_spkmic_lost(void)
{
	bt01_release(&mic);
	kept = false;	// a press read after the loss is a new one
}

bool bt_spkmic_tick(bool on, bool may, bool hold, uint32_t now)
{
	if (!on && mic.linked) {
		bt01_down(&mic);	// no module or no link to tell
	}
	kept = mic.ptt && (may || (hold && kept));
	if (!may) {
		if (!kept) {
			bt01_release(&mic);
		}
		mic.key = 0;
		mic.acts = 0;
	}
	(void)bt01_tick(&mic, now);
	return mic.ptt;
}

// noinline: its locals, the header and the send are never on the key scan's stack together (bt_dev.c mic_send)
__attribute__((noinline)) uint16_t bt_spkmic_next(bool send_wait, const char *module_ver, uint32_t now, uint8_t *out)
{
	if (send_wait && (uint16_t)((uint16_t)now - mic.sent_ms) < BT_SPKMIC_WAIT_MS) {
		return 0;	// the module answers each send (OK, ERR when busy); one at a time
	}
	return bt01_next(&mic, &view, module_ver, &zone, now, out);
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
		bt01_changed(&mic, bt01_diff(&view, v));
		view = *v;
		bt01_zone_shown(&mic, v);
	}
}

uint8_t bt_spkmic_setting(uint8_t *value)
{
	uint8_t what = HAL_BT_MIC_SET_NONE;
	if (mic.acts != 0u) {
		what = bt01_setting(&mic.act, value, view.zone_size);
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
#endif

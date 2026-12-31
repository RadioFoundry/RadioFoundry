// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What each Bluetooth device kind may and can do (see bt.h). Pure, apart from bt.c so the UI simulator links the same
#include "config.h"
#if CONFIG_BT
#include "bt/bt.h"

uint8_t bt_kind_uses(uint8_t kind)
{
	switch (kind) {
	case HAL_BT_KIND_PTT: return HAL_BT_USE_PTT;
	case HAL_BT_KIND_HEADSET:
	case HAL_BT_KIND_MIC: return HAL_BT_USE_AUDIO | HAL_BT_USE_PTT;
	case HAL_BT_KIND_CAR:
	case HAL_BT_KIND_HEADPHONES: return HAL_BT_USE_AUDIO;
	case HAL_BT_KIND_PHONE: return HAL_BT_USE_PTT;	// an app's PTT; the host link only when the user allows it
	default: return 0;
	}
}

uint8_t bt_kind_can(uint8_t kind)
{
	switch (kind) {
	case HAL_BT_KIND_PTT: return HAL_BT_USE_PTT;
	case HAL_BT_KIND_HEADSET:
	case HAL_BT_KIND_CAR:
	case HAL_BT_KIND_HEADPHONES:
	case HAL_BT_KIND_MIC: return HAL_BT_USE_AUDIO | HAL_BT_USE_PTT;
	case HAL_BT_KIND_PHONE: return HAL_BT_USE_PTT | HAL_BT_USE_HOST;
	default: return HAL_BT_USE_PTT | HAL_BT_USE_HOST;	// unknown: never the audio (the driver routes none to it)
	}
}

uint8_t bt_kind_flags(uint8_t kind)
{
	return kind == HAL_BT_KIND_PHONE || kind == HAL_BT_KIND_OTHER ? 0u : BT_PEER_AUTO;
}
#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for TinyUSB's device/usbd_pvt.h, for usbSwitchTest only
#include "tusb.h"

void usbd_defer_func(void (*func)(void *), void *param, bool in_isr);

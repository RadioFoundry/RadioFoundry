// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Private to the Quick settings storage job and the radio's codeplug reload.
// Both access this under storage_lock(), the same lock as the channel write.
#ifndef RADIO_DUAL_POWER_H
#define RADIO_DUAL_POWER_H

#include <stdint.h>

void radio_dual_power_saved(uint16_t channel);

#endif

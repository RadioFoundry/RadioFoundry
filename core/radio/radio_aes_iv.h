// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The IV seeds P25 and NXDN AES calls start from (crypto/aes_iv64.h; docs/spec/settings-store.md, the AES IV
// reservation). One sequence for the radio, whichever mode sends: seeds are reserved a block of calls at a time, and
// the end of the block is saved before any of them is used, so a restart never sends a seed again. Radio task only
#ifndef RFOUNDRY_RADIO_AES_IV_H
#define RFOUNDRY_RADIO_AES_IV_H

#include "config.h"
#include "settings/settings.h"

#if SETTINGS_AES_IV_SEED
#include <stdbool.h>
#include <stdint.h>
#include "crypto/aes256.h"

// The transmit key of the channel that sends AES now, for the first seed of a radio that has none saved
typedef bool (*radio_aes_iv_key_t)(uint8_t key[AES256_KEY_BYTES]);

// At start: the saved end of the reservation (0: none yet)
void radio_aes_iv_start(uint64_t saved);
// Between transmissions: key is the source of the transmit key while a channel sends AES, NULL when none does. Saves
// the reservation's end, and repairs it after a settings restore
void radio_aes_iv_poll(uint32_t now_ms, radio_aes_iv_key_t key);
// The next reserved seed, at a call's start: 0 while none is ready (the reservation not saved yet)
uint64_t radio_aes_iv_take(void);
// Whether a seed is ready to take (PTT on an AES channel waits for one)
bool radio_aes_iv_ready(void);
#endif

#endif

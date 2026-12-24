// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The public keys a FOTA manifest's signature is checked against (docs/spec/fota.md): slot 0 the release key, slot 1
// the spare that a release signed with slot 0 can bring in when the release key changes. A build may name its own
// list (make FOTA_KEYS=<file.c>, written by tools/fota/fota_sign.py pubkey)
#ifndef FOTA_KEYS_H
#define FOTA_KEYS_H

#include <stdint.h>
#include "support/rsa_verify.h"

#define FOTA_KEY_SLOTS	2u

enum { FOTA_ALG_NONE = 0, FOTA_ALG_RSA2048 = 1 };

typedef struct {
	uint8_t alg;			// FOTA_ALG_*; NONE: an empty slot
	uint8_t n[RSA2048_BYTES];	// RSA modulus, big-endian (exponent 65537)
} fota_key_t;

extern const fota_key_t fota_keys[FOTA_KEY_SLOTS];

#endif

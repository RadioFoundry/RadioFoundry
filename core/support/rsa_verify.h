// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RSA-2048 signature check, public exponent 65537, PKCS#1 v1.5 with SHA-256 (RFC 8017 8.2.2), such as an update
// manifest's. Verify only, no secrets, so nothing needs constant time. Portable C.
#ifndef RSA_VERIFY_H
#define RSA_VERIFY_H

#include <stdbool.h>
#include <stdint.h>

#define RSA2048_BYTES	256u
#define RSA2048_WORDS	(RSA2048_BYTES / 4u)
#define RSA2048_WORK	(3u * RSA2048_WORDS + 2u)	// words of scratch the check needs

// True when sig (big-endian) is n's (big-endian modulus) signature over the SHA-256 digest hash. work: RSA2048_WORK
// words the caller lends (no stack of that size on a small task)
bool rsa2048_verify(const uint8_t n[RSA2048_BYTES], const uint8_t sig[RSA2048_BYTES], const uint8_t hash[32],
		    uint32_t *work);

#endif

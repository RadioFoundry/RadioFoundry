// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D data privacy: AES-256 for DMR SMS and KISS/data payloads.
//
// The HF6853's own SMS path is clear on the stock firmware. This layer seals the payload in the MCU before it
// reaches the baseband, so a channel with a key never puts plaintext on air. AES-256-CTR gives confidentiality and
// AES-256-CMAC (encrypt-then-MAC over the header and ciphertext) gives integrity; both use the encrypt-only
// AES-256 in core/dmr/dmrAes.c, so there is no second crypto implementation.
//
// Wire layout (all multi-byte fields big-endian):
//   0     version (1)
//   1     key index (1-based, the codeplug record)
//   2     algorithm (DMR_AES_ALG_AES256)
//   3..10 nonce (8 bytes, random per message)
//   11..  ciphertext (same length as the plaintext)
//   end-8 tag (8 bytes, CMAC truncated)
//
// Keys are derived from the 32-byte codeplug key with a two-block AES-256 KDF, so the CTR and CMAC keys differ.
#ifndef RT4D_DATA_CRYPTO_H
#define RT4D_DATA_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RT4D_DATA_VER		1u
#define RT4D_DATA_OVERHEAD	19u	// 3 header + 8 nonce + 8 tag
#define RT4D_DATA_TAG_BYTES	8u
#define RT4D_DATA_NONCE_BYTES	8u

// Seal `len` bytes from `in`. `out` must hold len + RT4D_DATA_OVERHEAD. Returns the sealed length, 0 on overflow.
size_t rt4d_data_seal(uint8_t *out, size_t cap, const uint8_t key[32], uint8_t key_index,
		      const uint8_t nonce[RT4D_DATA_NONCE_BYTES], const uint8_t *in, size_t len);

// Open a sealed frame. Returns false for a bad version, algorithm, length or tag (the tag is checked in constant
// time). `out` must hold len - RT4D_DATA_OVERHEAD bytes; out_len receives the plaintext length.
bool rt4d_data_open(uint8_t *out, size_t cap, const uint8_t key[32], const uint8_t *in, size_t len,
		    size_t *out_len);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The CJK glyph face over TFTP (docs/spec/tftp.md 5.3): cjkfont.bin, the flash face image tools/cjkfont.py
// --out-bin writes (core/ui/cjk_font.h): a 32-byte header, then count glyphs of CJK_FONT_BYTES bytes indexed by
// code point. Written straight into the map's cjk_font area, no staging: the header's sector is erased first, the
// records are programmed as they arrive and read back, and the header is programmed last, so a transfer that stops
// leaves the built-in table alone, never a half face. CONFIG_TFTP + CONFIG_CJK_FONT_FLASH.
#ifndef RFOUNDRY_TFTP_CJKFONT_H
#define RFOUNDRY_TFTP_CJKFONT_H

#include <stdint.h>
#include <stdbool.h>
#include "net/tftp.h"

extern const tftp_file_t tftp_cjkfont_file;

#endif

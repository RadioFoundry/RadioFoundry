// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The image stamp: a record in the image that an installer fills before it writes the image, for a fact about the radio
// that neither the radio nor the build can know, such as which model a unit sold under several names is (docs/spec/
// image-stamp.md). Built as blank; the installers find it by its magic (release.py records its offset in the manifest)
// and keep a radio's stamp across updates by VERSION model=.
#ifndef IMAGE_STAMP_H
#define IMAGE_STAMP_H

#include <stdbool.h>
#include <stdint.h>

#define IMAGE_STAMP_MAGIC	"RFoundryStmp"	// 12 bytes, no NUL in the record
#define IMAGE_STAMP_VERSION	1u
#define IMAGE_STAMP_MODEL_MAX	16u		// with its NUL

typedef struct {
	char magic[12];
	uint8_t version;
	uint8_t reserved[3];			// 0
	char model[IMAGE_STAMP_MODEL_MAX];	// NUL ended, printable ASCII; "" or erased (0xFF) none
} image_stamp_t;

// VERSION model=: the stamped model, "" when the image carries none (or a malformed one)
const char *image_stamp_model(void);
// Where that model came from: "stamp", "kept" (the board's model word) or "found"; NULL with none. A FOTA host makes
// its delta from the image as the radio holds it, stamped only for "stamp"
const char *image_stamp_model_from(void);
// The model a person reads (the splash, About): the stamped one, else board.name
const char *image_stamp_display(void);
// For board.model_found: whether [from, end) holds text, given with each byte one higher than it is, so the image
// that looks never holds the text itself (an older, longer image's tail past this one's end would match)
bool image_stamp_find(const uint8_t *from, const uint8_t *end, const char *plus1);

#endif

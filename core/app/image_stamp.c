// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The image stamp (image_stamp.h)
#include <stdbool.h>
#include "app/image_stamp.h"
#include "board.h"

_Static_assert(sizeof(image_stamp_t) == 32, "the stamp is 32 bytes (docs/spec/image-stamp.md)");

// Blank as built. used: no code reads it but through the volatile pointer, so the compiler can't fold its blank model
__attribute__((used)) const image_stamp_t image_stamp = {
	.magic = { 'R', 'F', 'o', 'u', 'n', 'd', 'r', 'y', 'S', 't', 'm', 'p' },
	.version = IMAGE_STAMP_VERSION,
};

static char model[IMAGE_STAMP_MODEL_MAX];

bool image_stamp_find(const uint8_t *from, const uint8_t *end, const char *plus1)
{
	for (const uint8_t *p = from; p < end; p++) {
		uint32_t i = 0;
		while (plus1[i] != '\0' && p + i < end && p[i] == (uint8_t)(plus1[i] - 1)) {
			i++;
		}
		if (plus1[i] == '\0') {
			return true;
		}
	}
	return false;
}

// Printable ASCII, NUL ended within the field: copied to model. False leaves model as it was
static bool take(const volatile char *src)
{
	char m[IMAGE_STAMP_MODEL_MAX];
	for (uint32_t i = 0; i < IMAGE_STAMP_MODEL_MAX; i++) {
		m[i] = src[i];
		if (m[i] == '\0') {
			for (uint32_t j = 0; j <= i; j++) {
				model[j] = m[j];
			}
			return i > 0;
		}
		if (m[i] < 0x20 || m[i] > 0x7E) {
			return false;
		}
	}
	return false;
}
// Where model came from, set by the first image_stamp_model: 0 before it
enum { FROM_UNREAD, FROM_STAMP, FROM_KEPT, FROM_FOUND, FROM_NONE };
static uint8_t from;

// The found model (in model) into the board's model word, so it stays when the flash it was found in is overwritten (a
// FOTA stage). Only into an erased word: a flash word is programmed once
static void keep(void)
{
	if (board.model_word == NULL || board.model_program == NULL) {
		return;
	}
	uint8_t w[IMAGE_STAMP_MODEL_MAX] = { 0 };
	for (uint32_t i = 0; i < IMAGE_STAMP_MODEL_MAX; i++) {
		if (board.model_word[i] != 0xFFu) {
			return;
		}
	}
	for (uint32_t i = 0; i + 1u < IMAGE_STAMP_MODEL_MAX && model[i] != '\0'; i++) {
		w[i] = (uint8_t)model[i];
	}
	(void)board.model_program(board.model_word, w);
}

const char *image_stamp_model(void)
{
	if (from == FROM_UNREAD) {
		const volatile image_stamp_t *s = &image_stamp;
		// The stamped model, else the one kept in the model word, else what the radio finds itself (kept then)
		if (s->version == IMAGE_STAMP_VERSION && take(s->model)) {
			from = FROM_STAMP;
		} else if (board.model_word != NULL && take((const volatile char *)board.model_word)) {
			from = FROM_KEPT;
		} else {
			const char *f = board.model_found != NULL ? board.model_found() : NULL;
			if (f == NULL || !take(f)) {
				model[0] = '\0';
				from = FROM_NONE;
			} else {
				keep();
				from = FROM_FOUND;
			}
		}
	}
	return model;
}

const char *image_stamp_model_from(void)
{
	static const char *const name[] = { "stamp", "kept", "found" };
	(void)image_stamp_model();
	return from >= FROM_STAMP && from <= FROM_FOUND ? name[from - FROM_STAMP] : NULL;
}

const char *image_stamp_display(void)
{
	const char *m = image_stamp_model();
	return m[0] != '\0' ? m : board.name;
}

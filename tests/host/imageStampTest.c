// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The image stamp (core/app/image_stamp.c): the leftover scan finds text given one byte high, at the edges and not past
// the end, and a blank stamp takes the model the board finds, asked once, and keeps it in the board's model word
#include <stdio.h>
#include <string.h>
#include "app/image_stamp.h"
#include "board.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static unsigned asked;

static const char *found(void)
{
	asked++;
	return "XY-100";
}

#ifdef KEPT
static uint8_t word[16] = "AB-1";	// kept by an earlier start
#else
static uint8_t word[16] = { [0 ... 15] = 0xFF };
#endif
static uint8_t programs;

static bool program(const volatile uint8_t *w, const uint8_t src[16])
{
	programs++;
	memcpy((void *)(uintptr_t)w, src, 16);
	return true;
}

const board_t board = { .name = "AT-TEST", .model_found = found, .model_word = word, .model_program = program };

int main(void)
{
	static const uint8_t flash[] = "\xff\xff" "xxXY_100yy" "\xff" "XY_10";
	const uint8_t *end = flash + sizeof flash - 1;
	CHECK(image_stamp_find(flash, end, "YZ`211"));			// XY_100
	CHECK(image_stamp_find(flash + 4, flash + 10, "YZ`211"));	// exactly the span
	CHECK(!image_stamp_find(flash + 5, end, "YZ`211"));		// starts past it; the tail is cut short
	CHECK(!image_stamp_find(flash + 4, flash + 9, "YZ`211"));	// the end cuts it
	CHECK(!image_stamp_find(flash, end, "XY_100"));			// the text as it is never matches
	CHECK(!image_stamp_find(flash, flash, "YZ`211"));

#ifdef KEPT
	CHECK(strcmp(image_stamp_model(), "AB-1") == 0 && asked == 0 && programs == 0);	// the word, no search
	CHECK(strcmp(image_stamp_model_from(), "kept") == 0);
#else
	CHECK(strcmp(image_stamp_model(), "XY-100") == 0 && asked == 1);	// the build's stamp is blank
	CHECK(strcmp(image_stamp_model_from(), "found") == 0 && asked == 1);
	CHECK(strcmp(image_stamp_display(), "XY-100") == 0 && asked == 1);	// asked once
	// The found model is kept in the board's model word, NUL padded, once
	CHECK(programs == 1 && memcmp(word, "XY-100\0\0\0\0\0\0\0\0\0\0", 16) == 0);
#endif
	if (failures == 0) {
		printf("imageStampTest: all passed\n");
	}
	return failures != 0;
}

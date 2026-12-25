// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Speaker outputs besides the body speaker (core/radio/speaker_out.c, docs/spec/radio-features.md 4.2a): the set is
// masked to the ones the board says it has and handed to hal_radio_t.speaker_select; a radio without the hook has
// no outputs and nothing is called, so a setting stored on another radio does nothing here
#include <stdio.h>
#include "radio/speaker_out.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static hal_radio_t radio;
const board_t board = { .radio = &radio };

static int hook_calls;
static uint8_t hook_outputs;

static void hook(uint8_t outputs)
{
	hook_calls++;
	hook_outputs = outputs;
}

int main(void)
{
	// A radio with only its own speaker: no outputs to offer, so the setting has no row and nothing is handed on
	CHECK(speaker_out_available() == 0);
	CHECK(radio_speaker_out() == 0);
	radio_set_speaker_out(SPK_OUT_HANDSET);
	CHECK(hook_calls == 0 && radio_speaker_out() == 0);

	// The hook alone is not enough: a board that names no outputs still offers none
	radio.speaker_select = hook;
	CHECK(speaker_out_available() == 0);
	radio_set_speaker_out(SPK_OUT_HANDSET);
	CHECK(hook_calls == 0 && radio_speaker_out() == 0);

	// A board with the hand mic speaker
	radio.speaker_outputs = SPK_OUT_HANDSET;
	CHECK(speaker_out_available() == SPK_OUT_HANDSET);

	// On: the board is told, and the set is readable back
	radio_set_speaker_out(SPK_OUT_HANDSET);
	CHECK(hook_calls == 1 && hook_outputs == SPK_OUT_HANDSET);
	CHECK(radio_speaker_out() == SPK_OUT_HANDSET);

	// Off again: the board hears 0, not nothing. The body speaker keeps playing either way (it is never in the set)
	radio_set_speaker_out(0);
	CHECK(hook_calls == 2 && hook_outputs == 0 && radio_speaker_out() == 0);

	// Bits this radio doesn't have are dropped: a settings record written on a radio with more outputs, or a newer
	// firmware's, never switches on something this board can't drive
	radio_set_speaker_out(0xFF);
	CHECK(hook_calls == 3 && hook_outputs == SPK_OUT_HANDSET);
	CHECK(radio_speaker_out() == SPK_OUT_HANDSET);

	// The same set again still reaches the board: every start applies the settings, and the board drives its pins
	// from its own speaker path, so a repeat is what puts them back after a mode change
	radio_set_speaker_out(SPK_OUT_HANDSET);
	CHECK(hook_calls == 4 && hook_outputs == SPK_OUT_HANDSET);

	if (failures) {
		printf("speakerOutTest: %d failures\n", failures);
		return 1;
	}
	printf("speakerOutTest: all passed\n");
	return 0;
}

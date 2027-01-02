// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT-D578UV's microphone key lines, backlight levels and speaker amplifier (front_io.h):
// the hand microphone speaker's bit, every line combination, the percent to register byte map at its edges, every amplifier input
#include <stdio.h>
#include "front_io.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void test_mic(void)
{
	CHECK(mic_key_decode(false, false) == MIC_KEY_NONE);	// both lines high: no microphone, or nothing pressed
	CHECK(mic_key_decode(false, true) == MIC_KEY_PTT);
	CHECK(mic_key_decode(true, false) == MIC_KEY_UP);
	CHECK(mic_key_decode(true, true) == MIC_KEY_DOWN);
}

static void test_mic_speaker(void)
{
	CHECK(MIC_SPK_BIT == 0x0010u && MIC_SPK_SEL_A == 0x0080u);	// chip 1's output bits 4 and 7
	CHECK(MIC_SPK_BITS == 0x0090u);
	// Receive, on: connected (bit 4 low) and on side A's route (bit 7 high)
	CHECK(mic_speaker_out(false, true) == MIC_SPK_SEL_A);
	// Off, receiving or transmitting: bit 4 high, the route bit low; transmitting beats the setting
	CHECK(mic_speaker_out(false, false) == MIC_SPK_BIT && mic_speaker_out(true, true) == MIC_SPK_BIT);
	// Only the two bits are ever driven
	CHECK((mic_speaker_out(false, true) & ~MIC_SPK_BITS) == 0 && (mic_speaker_out(true, false) & ~MIC_SPK_BITS) == 0);
}

// The PA5 device: a level sent before registers 9, 3 and F are set is lost
static uint8_t aux_regs[16] = { [AUX_BACKLIGHT] = 0x55 };
static uint8_t aux_seen;

static void aux_chip(uint8_t addr, uint8_t val)
{
	aux_seen |= addr == 0x9u ? 1u : addr == 0x3u ? 2u : addr == 0xFu ? 4u : 0u;
	if (addr != AUX_BACKLIGHT || aux_seen == 7u) {
		aux_regs[addr & 0xFu] = val;
	}
}

static void test_aux_start(void)
{
	aux_start(aux_chip);				// dark until the panel is set up
	CHECK(aux_seen == 7u && aux_regs[AUX_BACKLIGHT] == 0);
	CHECK(aux_regs[0x3] == 0xFF && aux_regs[0xF] == 0xFF);
	aux_chip(AUX_BACKLIGHT, backlight_code(100));	// the start picture's level
	CHECK(aux_regs[AUX_BACKLIGHT] == 0xFF);
}

static void test_backlight(void)
{
	CHECK(backlight_code(0) == 0);
	CHECK(backlight_code(1) == 0x38);
	CHECK(backlight_code(10) == 0x38);
	CHECK(backlight_code(20) == 0x38);
	CHECK(backlight_code(21) == 0x3D);
	CHECK(backlight_code(40) == 0x3D);
	CHECK(backlight_code(50) == 0x42);
	CHECK(backlight_code(70) == 0x4B);
	CHECK(backlight_code(80) == 0x4B);
	CHECK(backlight_code(81) == 0xFF);
	CHECK(backlight_code(100) == 0xFF);
	CHECK(backlight_code(255) == 0xFF);
	// Never darker as the percent rises, and never off above 0
	for (unsigned p = 1; p <= 100; p++) {
		CHECK(backlight_code((uint8_t)p) >= backlight_code((uint8_t)(p - 1)));
		CHECK(backlight_code((uint8_t)p) != 0);
	}
}

static void test_amp(void)
{
	CHECK(!spk_amp_off(false, true, true));		// receiving, something plays, knob up: on
	CHECK(spk_amp_off(false, false, true));		// nothing plays: off, so no hiss with the squelch shut
	CHECK(spk_amp_off(false, true, false));		// the knob at 0
	CHECK(spk_amp_off(true, true, true));		// transmitting
	CHECK(spk_amp_off(true, false, false));
}

static void test_hang(void)
{
	enum { BEEP_MS = 400, RX_MS = 300 };
	spk_hang_t h = { .beep_ms = BEEP_MS, .rx_ms = RX_MS };
	CHECK(!spk_hang(&h, false, false, true, 1000));		// never on: stays off
	CHECK(spk_hang(&h, true, true, true, 1000));		// a beep
	CHECK(spk_hang(&h, false, false, true, 1100));		// beep over: the hang starts
	CHECK(spk_hang(&h, false, false, true, 1100 + BEEP_MS - 1));
	CHECK(!spk_hang(&h, false, false, true, 1100 + BEEP_MS));	// run out
	CHECK(!h.on && !h.hanging);
	// A second beep inside the hang keeps it on and starts the hang again from its end
	CHECK(spk_hang(&h, true, true, true, 2000));
	CHECK(spk_hang(&h, false, false, true, 2050));
	CHECK(spk_hang(&h, true, true, true, 2300));
	CHECK(spk_hang(&h, false, false, true, 2350));
	CHECK(spk_hang(&h, false, false, true, 2350 + BEEP_MS - 1));
	CHECK(!spk_hang(&h, false, false, true, 2350 + BEEP_MS));
	// Received audio: the shorter hang
	CHECK(spk_hang(&h, true, false, true, 3000));
	CHECK(spk_hang(&h, false, false, true, 3500));
	CHECK(!spk_hang(&h, false, false, true, 3500 + RX_MS));
	// Transmitting or the volume at 0: off at once, no hang
	CHECK(spk_hang(&h, true, true, true, 4000));
	CHECK(!spk_hang(&h, false, false, false, 4001));
	CHECK(!h.on);
	// The clock wrapping inside a hang
	CHECK(spk_hang(&h, true, false, true, 0xFFFFFF00u));
	CHECK(spk_hang(&h, false, false, true, 0xFFFFFF80u));
	CHECK(spk_hang(&h, false, false, true, 0x00000010u));
	CHECK(!spk_hang(&h, false, false, true, 0xFFFFFF80u + RX_MS + 1u));
	// No hang (the radio's SPK_HANG_BEEP_MS, SPK_HANG_RX_MS): off as the sound ends
	spk_hang_t z = { .beep_ms = SPK_HANG_BEEP_MS, .rx_ms = SPK_HANG_RX_MS };
	CHECK(spk_hang(&z, true, true, true, 5000));
	CHECK(!spk_hang(&z, false, false, true, 5001) && !z.on);
	CHECK(spk_hang(&z, true, false, true, 5100));
	CHECK(!spk_hang(&z, false, false, true, 5100) && !z.on);
}

int main(void)
{
	test_mic();
	test_mic_speaker();
	test_aux_start();
	test_backlight();
	test_amp();
	test_hang();
	if (failures) {
		printf("d578uvFrontIoTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("d578uvFrontIoTest: all passed\n");
	return 0;
}

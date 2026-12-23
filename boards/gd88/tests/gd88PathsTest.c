// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SoC A's audio routing (boards/gd88/paths_gd88.c) against a recorded serial chain. The chain is the board's analog
// crosspoint: bit 4 of bytes 2-5 connects the microphone to one transmit audio input (byte 2 FM A, 4 DMR A). The
// microphone's path follows A's mode, is held through a transmission (DMR transmitted silence while the path was
// cleared at key-up), changes make-before-break, and a transmission never writes bytes 6 and 7 (the A/B repeat's
// cross-feed). PTC18 stays low while the broadcast tuner is powered (high resets the tuner), the chain's amplifier
// bit drives the speaker then. Built against a host stand-in for the platform header (hostplat/)
#include <stdio.h>
#include <string.h>
#include "../paths_gd88.c"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

uint32_t host_io_diplex0, host_io_diplex2, host_dac_data_b, host_dac_pd_ctrl;
static int8_t level[128];
static uint64_t chain;
static unsigned shifts;
static bool mic_gap;		// a shifted word with no microphone path (after the first)

void hrc_pin_out(uint8_t pin, bool on) { level[pin & 0x7F] = on; }
void hrc_pin_in(uint8_t pin) { (void)pin; }
void hrc_pin_write(uint8_t pin, bool on) { level[pin & 0x7F] = on; }
void hrc_pin_force(uint8_t pin, bool on) { level[pin & 0x7F] = on; }
uint32_t hal_millis(void) { return 0; }
void gd88_chain_init(void) { chain = 0; shifts = 0; mic_gap = false; }

#define MIC_BITS	((1ull << 20) | (1ull << 28) | (1ull << 36) | (1ull << 44))
#define FM_A		(1ull << 20)
#define DMR_A		(1ull << 36)
#define REPEAT_BYTES	0xFFFF000000000000ull

void gd88_chain_set(uint8_t b, bool on)
{
	uint64_t v = on ? (chain | (1ull << b)) : (chain & ~(1ull << b));
	if (v != chain) {
		chain = v;
		if (shifts++ > 0 && (chain & MIC_BITS) == 0) {
			mic_gap = true;
		}
	}
}

int main(void)
{
	// Start-up: one path, A's FM (the mode before the first tune)
	gd88_path_init();
	CHECK((chain & MIC_BITS) == FM_A);
	CHECK(level[PIN_TX_RX & 0x7F] == 0);

	// A tuned to DMR: the DMR path only
	gd88_path_rx(461137500u, true, true);
	CHECK((chain & MIC_BITS) == DMR_A);

	// A DMR transmission, burst by burst: PTB2 follows the bursts, the chain never changes
	for (int burst = 0; burst < 3; burst++) {
		unsigned before = shifts;
		gd88_path_rx_front_off();
		CHECK(level[PIN_TX_RX & 0x7F] == 1);
		CHECK((chain & MIC_BITS) == DMR_A);
		gd88_path_tx_off();
		gd88_path_rx(461137500u, true, true);
		CHECK(level[PIN_TX_RX & 0x7F] == 0);
		CHECK(shifts == before);
	}
	CHECK((chain & REPEAT_BYTES) == 0);

	// B taking the speaker doesn't move the microphone
	gd88_audio_b(true, false);
	CHECK((chain & MIC_BITS) == DMR_A);
	gd88_audio_b(false, false);

	// The receiver stopped keeps the last mode's path: a transmission may follow
	gd88_path_rx(461137500u, false, false);
	CHECK((chain & MIC_BITS) == DMR_A);

	// FM: the FM path, held through the transmission
	gd88_path_rx(146520000u, true, false);
	CHECK((chain & MIC_BITS) == FM_A);
	gd88_path_rx_front_off();
	CHECK((chain & MIC_BITS) == FM_A);
	gd88_path_tx_off();
	CHECK((chain & MIC_BITS) == FM_A);
	CHECK((chain & REPEAT_BYTES) == 0);

	// Every mode change kept a path connected
	CHECK(!mic_gap);

	// The broadcast tuner: PTC18 low while it is powered, the amplifier on by the chain's bit alone
	#define AMP_BITS	((1ull << BIT_AMP) | (1ull << (8u + BIT_AMP)))
	gd88_path_speaker(true, false, false);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1);
	gd88_bcast_power(true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0);
	CHECK((chain & AMP_BITS) == AMP_BITS);
	gd88_path_speaker(false, false, false);
	gd88_audio_bcast(true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0);
	CHECK((chain & AMP_BITS) == AMP_BITS && (chain & (1ull << BIT_BCAST)) != 0);
	gd88_audio_bcast(false);
	gd88_path_speaker(true, false, false);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0);
	gd88_bcast_power(false);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1);
	gd88_path_speaker(false, false, false);
	gd88_path_service(1000);		// past AMP_OFF_MS

	// Only the modem's samples (a beep): the route at once, the amplifier at their first sound, which a second
	// route call (the stream's block) doesn't take back
	gd88_path_speaker(true, true, true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0 && (chain & AMP_BITS) == 0);
	CHECK((chain & (1ull << src_bit(true, VFO_A))) != 0);
	gd88_path_sound(true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1 && (chain & AMP_BITS) == AMP_BITS);
	gd88_path_speaker(true, true, true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1);
	// Played out: the amplifier off at once, the route still up (its closing then is silent); a second sound
	gd88_path_sound(false);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0 && (chain & AMP_BITS) == 0 && !amp_off_pending);
	CHECK((chain & (1ull << src_bit(true, VFO_A))) != 0);
	gd88_path_sound(true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1);
	gd88_path_speaker(false, true, true);
	gd88_path_service(2000);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0);
	// A sound with the route off, then the route: the amplifier still waits for one
	gd88_path_sound(true);
	gd88_path_speaker(true, true, true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0);
	// The squelch opens meanwhile: on at once, and the samples' quiet doesn't turn it off
	gd88_path_speaker(true, true, false);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1);
	gd88_path_sound(false);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1);

	// Held on for a transmission after its tone: neither the tone's end nor the route turns the amplifier off, until
	// the hold ends. A hold with it off turns nothing on; volume 0 still mutes
	gd88_path_speaker(false, false, false);
	gd88_path_service(3000);
	gd88_path_hold(true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0);
	gd88_path_speaker(true, true, true);
	gd88_path_sound(true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1);
	gd88_path_sound(false);
	gd88_path_speaker(false, true, true);
	gd88_path_service(4000);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 1);
	gd88_path_hold(false);
	gd88_path_service(5000);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0);
	gd88_path_speaker(true, true, true);
	gd88_path_sound(true);
	gd88_path_hold(true);
	gd88_path_mute(true);
	CHECK(level[PIN_SPK_AMP & 0x7F] == 0);
	gd88_path_mute(false);
	gd88_path_hold(false);

	if (failures) {
		printf("gd88PathsTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("gd88PathsTest: ok\n");
	return 0;
}

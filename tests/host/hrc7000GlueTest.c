// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 modem glue's lock masks the modem interrupts but doesn't keep other tasks out. The radio task enters or
// leaves DMR, or turns FM receive audio on or off, at each simulated task switch of a task reading the modem counters.
// Inside the lock the sources stay masked, and once both tasks are done they are masked as the change alone leaves them
// (docs/spec/modem-hrc7000.md 3.2)
#include "hrc7000GlueHarness.h"

static void (*change)(void);
static unsigned points, fire_at;
static bool fired, fired_locked;

static void preempt(void)
{
	if (fired || ++points != fire_at) {
		return;
	}
	fired = true;
	fired_locked = lock_depth > 0;
	change();
}

static void half(void) { }
static void fm_audio_on(void) { hrc_dmr_fm_rx_hook(half); }
static void fm_audio_off(void) { hrc_dmr_fm_rx_hook(NULL); }
static void nothing(void) { }
static void dmr_with_fm_audio(void) { fm_audio_on(); hrc_dmr_enter(); }

static void sweep(const char *name, void (*before)(void), void (*what)(void), uint32_t want)
{
	char line[40];
	unsigned in_lock = 0;

	glue_reset();
	before();
	what();
	CHECK(modem_masked() == want, "%s alone: masked %08X, not %08X", name, (unsigned)modem_masked(), (unsigned)want);

	for (uint8_t i = 0; i < HRC_DMR_DIAG_LINES; i++) {
		for (fire_at = 1; ; fire_at++) {
			glue_reset();
			before();
			points = 0;
			fired = false;
			change = what;
			at_point = preempt;
			hrc_dmr_stats_line(i, line, sizeof line);
			at_point = NULL;
			if (!fired) {
				break;		// past this line's last point
			}
			in_lock += fired_locked;
			CHECK(lock_depth == 0, "%s, line %u, point %u: lock held", name, i, fire_at);
			CHECK(modem_masked() == want, "%s, line %u, point %u%s: masked %08X, not %08X", name, i, fire_at,
			      fired_locked ? " (locked)" : "", (unsigned)modem_masked(), (unsigned)want);
		}
	}
	CHECK(in_lock > 0, "%s never ran inside the lock: the sweep tests nothing", name);
}

int main(void)
{
	const uint32_t sys = 1u << IRQ_MODEM_SYS;	// FM receive audio's source

	sweep("enter DMR", nothing, hrc_dmr_enter, 0);
	sweep("leave DMR", hrc_dmr_enter, hrc_dmr_leave, MODEM_ALL);
	sweep("leave DMR with FM receive audio on", dmr_with_fm_audio, hrc_dmr_leave, MODEM_ALL & ~sys);
	sweep("FM receive audio on", nothing, fm_audio_on, MODEM_ALL & ~sys);
	sweep("FM receive audio off", fm_audio_on, fm_audio_off, MODEM_ALL);
	sweep("FM receive audio off in DMR", dmr_with_fm_audio, fm_audio_off, 0);
	if (failures) {
		printf("hrc7000GlueTest: %d failures\n", failures);
		return 1;
	}
	printf("hrc7000GlueTest: all passed\n");
	return 0;
}

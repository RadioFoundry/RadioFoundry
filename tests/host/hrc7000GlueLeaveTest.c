// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Leaving DMR on the HR_C7000 while the modem task finds a lost interrupt: its recovery unmasks the modem sources while
// DMR runs, and must not do so once DMR is being left. The modem task runs at each simulated task switch of
// hrc_dmr_leave, with a transmission stalled, and the sources must end masked
#include "hrc7000GlueHarness.h"

static unsigned points, fire_at;
static bool fired;

static void preempt(void)
{
	if (fired || ++points != fire_at) {
		return;
	}
	fired = true;
	modem_task_pass();
}

static void stalled_transmission(void)
{
	static const dmr_config_t cfg = { .cc = 1, .own_id = 1 };

	glue_reset();
	hrc_dmr_enter();
	hrc_dmr.start(&cfg, NULL, NULL);
	hrc_dmr.tx_begin(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE);
	now += 210000u;
}

int main(void)
{
	// The preempting pass does recover while DMR runs: without this the sweep below tests nothing
	stalled_transmission();
	hrc_modem_irqs_mask();
	modem_task_pass();
	CHECK(modem_masked() == 0, "in DMR: not recovered, masked %08X", (unsigned)modem_masked());
	hrc_dmr_leave();
	modem_task_pass();	// gives back the soft combiner the pass took, which the next glue_reset would leak

	for (fire_at = 1; ; fire_at++) {
		stalled_transmission();
		points = 0;
		fired = false;
		at_point = preempt;
		hrc_dmr_leave();
		at_point = NULL;
		if (!fired) {
			break;
		}
		CHECK(modem_masked() == MODEM_ALL, "left at point %u: masked %08X", fire_at, (unsigned)modem_masked());
		modem_task_pass();
		CHECK(modem_masked() == MODEM_ALL, "after point %u: masked %08X", fire_at, (unsigned)modem_masked());
	}
	CHECK(fire_at > 1, "no task switch in hrc_dmr_leave: the sweep tests nothing");
	if (failures) {
		printf("hrc7000GlueLeaveTest: %d failures\n", failures);
		return 1;
	}
	printf("hrc7000GlueLeaveTest: all passed\n");
	return 0;
}

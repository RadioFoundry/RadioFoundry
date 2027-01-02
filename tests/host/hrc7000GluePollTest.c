// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 modem task's 10 ms poll against a task inside the engine: the poll has the higher priority and the lock
// doesn't keep it out. The modem task runs at each simulated task switch and register write of a key-up and of a
// release, and each must end as it does undisturbed (docs/spec/modem-hrc7000.md 3.3)
#include "hrc7000GlueHarness.h"

void glue_test_wr(hrc7000_t *d, uint32_t off, uint32_t v);
void glue_test_wr(hrc7000_t *d, uint32_t off, uint32_t v)
{
	if (off == C7_SYS_INTERP_CLEAR) {
		d->regs[C7_SYS_INTERP_LIST / 4u] &= ~v;
	} else {
		d->regs[off / 4u] = v;
	}
	task_point();
}

static unsigned points, fire_at, tx_done;
static bool fired, fired_locked;

static void preempt(void)
{
	if (fired || ++points != fire_at) {
		return;
	}
	fired = true;
	fired_locked = lock_depth > 0;
	modem_task_pass();
}

static void on_event(const dmr_event_t *e, void *ctx)
{
	(void)ctx;
	tx_done += e->kind == DMR_EV_TX_DONE;
}

static void dmr_start(void)
{
	static const dmr_config_t cfg = { .cc = 1, .own_id = 1 };

	glue_reset();
	hrc_dmr_enter();
	hrc_dmr.start(&cfg, on_event, NULL);
	modem_task_pass();
	tx_done = 0;
}

static bool key_up(void)
{
	return hrc_dmr.tx_begin(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE);
}

// A key-up when a receiver restart is due: the restart's registers mustn't land among the key-up's
static void test_key_up(void)
{
	uint32_t layer2 = 0;
	unsigned in_lock = 0;

	for (fire_at = 0; ; fire_at++) {	// 0: undisturbed
		dmr_start();
		eng.resync_pending = true;
		eng.t_resync = now;
		now += 2000000u;
		points = 0;
		fired = false;
		at_point = preempt;
		bool ok = key_up();
		at_point = NULL;
		if (fire_at == 0) {
			layer2 = regs[C7_LAYER2_CONTROL / 4u];
		} else if (!fired) {
			break;
		}
		in_lock += fired_locked;
		CHECK(ok && hrc_dmr.is_transmitting(), "key-up, point %u: not transmitting", fire_at);
		CHECK(regs[C7_LAYER2_CONTROL / 4u] == layer2, "key-up, point %u: LAYER2_CONTROL %02X, not %02X", fire_at,
		      (unsigned)regs[C7_LAYER2_CONTROL / 4u], (unsigned)layer2);
	}
	CHECK(in_lock > 0, "key-up: the poll never ran inside the lock, the sweep tests nothing");
}

// A release with nothing sent when the stall watchdog is due: both end the transmission, one TX_DONE
static void test_release(void)
{
	unsigned in_lock = 0;

	for (fire_at = 0; ; fire_at++) {
		dmr_start();
		key_up();
		now += 210000u;
		points = 0;
		fired = false;
		at_point = preempt;
		hrc_dmr.tx_end();
		at_point = NULL;
		if (fire_at != 0 && !fired) {
			break;
		}
		in_lock += fired_locked;
		modem_task_pass();	// the events
		CHECK(tx_done == 1, "release, point %u: %u TX_DONE", fire_at, tx_done);
		CHECK(!hrc_dmr.is_transmitting(), "release, point %u: still transmitting", fire_at);
	}
	CHECK(in_lock > 0, "release: the poll never ran inside the lock, the sweep tests nothing");
}

// The poll put off by the lock isn't lost: the next pass ends the stalled transmission
static void test_watchdog_after_lock(void)
{
	dmr_start();
	key_up();
	now += 210000u;
	lock(NULL);
	modem_task_pass();
	CHECK(eng.st.stalls == 0, "the watchdog ran inside the lock");
	unlock(NULL);
	modem_task_pass();
	CHECK(eng.st.stalls == 1 && tx_done == 1, "after the lock: %u stalls, %u TX_DONE", (unsigned)eng.st.stalls, tx_done);
	CHECK(modem_masked() == 0, "after the lock: masked %08X", (unsigned)modem_masked());
}

int main(void)
{
	test_key_up();
	test_release();
	test_watchdog_after_lock();
	if (failures) {
		printf("hrc7000GluePollTest: %d failures\n", failures);
		return 1;
	}
	printf("hrc7000GluePollTest: all passed\n");
	return 0;
}

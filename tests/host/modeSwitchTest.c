// SPDX-License-Identifier: MIT
// Host integration test for mode profile + pack policy + loader state machine:
// Radio 1 keeps the baseline; Radio 2 and Auto load/swap M17/YSF/D-STAR packs when idle,
// defer while busy, and fall back to Radio baseline on validation/apply failure.
#include <stdio.h>
#include <string.h>
#include "mode/mode_loader.h"
#include "mode/mode_pack.h"
#include "mode/mode_profile.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

typedef struct {
	int stops, applies, starts, fallbacks;
	bool apply_ok;
	uint8_t last_start;
} fake_t;

static bool f_stop(void *ctx) { ((fake_t *)ctx)->stops++; return true; }
static bool f_apply(uint8_t mode, const uint8_t *p, size_t n, const mode_pack_header_t *h, void *ctx)
{
	(void)mode; (void)p; (void)n; (void)h;
	fake_t *f = ctx;
	f->applies++;
	return f->apply_ok;
}
static void f_start(uint8_t mode, void *ctx) { fake_t *f = ctx; f->starts++; f->last_start = mode; }
static void f_fallback(void *ctx) { ((fake_t *)ctx)->fallbacks++; }

static size_t make_pack(uint8_t *buf, size_t cap, uint8_t mode, uint16_t api)
{
	static const uint8_t payload[] = "mode-pack-payload";
	memset(buf, 0, cap);
	mode_pack_header_t h = {
		.version = MODE_PACK_VERSION, .api_version = api, .mode_id = mode,
		.uncompressed_len = 2048, .compressed_len = sizeof payload - 1u,
		.crc32 = mode_pack_crc32(payload, sizeof payload - 1u),
	};
	CHECK(mode_pack_header_encode(buf, &h));
	memcpy(buf + MODE_PACK_HEADER_SIZE, payload, sizeof payload - 1u);
	return MODE_PACK_HEADER_SIZE + sizeof payload - 1u;
}

// Profile-aware detect action: only extended packs participate; Radio 1 ignores them.
static mode_pack_action_t detect_action(uint8_t profile, mode_pack_policy_t policy, uint32_t installed,
					uint32_t enabled, uint8_t pack, bool busy)
{
	if (!mode_profile_allows_pack(profile, pack))
		return MODE_PACK_ACT_NONE;
	return mode_pack_detect_action(policy, installed, enabled, pack, busy);
}

int main(void)
{
	const uint32_t all = MODE_PACK_BIT(MODE_PACK_ID_M17) | MODE_PACK_BIT(MODE_PACK_ID_YSF) |
			     MODE_PACK_BIT(MODE_PACK_ID_DSTAR);
	uint8_t m17[128], ysf[128], dstar[128];
	size_t nm = make_pack(m17, sizeof m17, MODE_PACK_ID_M17, 7);
	size_t ny = make_pack(ysf, sizeof ysf, MODE_PACK_ID_YSF, 7);
	size_t nd = make_pack(dstar, sizeof dstar, MODE_PACK_ID_DSTAR, 7);
	fake_t f = { .apply_ok = true };
	mode_loader_ops_t ops = { .stop_radio = f_stop, .apply_pack = f_apply, .start_radio = f_start,
				  .fallback_radio = f_fallback, .ctx = &f };
	mode_loader_t l;
	mode_loader_init(&l, &ops, 7, 4096);

	// Radio 1: extended detections produce no action even with packs installed/auto policy.
	CHECK(detect_action(MODE_PROFILE_RADIO1, MODE_PACK_POLICY_AUTO, all, all, MODE_PACK_ID_M17, false) ==
	      MODE_PACK_ACT_NONE);
	CHECK(detect_action(MODE_PROFILE_RADIO1, MODE_PACK_POLICY_PROMPT, all, all, MODE_PACK_ID_YSF, false) ==
	      MODE_PACK_ACT_NONE);
	CHECK(l.active_mode == MODE_PACK_ID_NONE);

	// Auto + Prompt: detected YSF asks first, green-OK confirmation loads.
	CHECK(detect_action(MODE_PROFILE_AUTO, MODE_PACK_POLICY_PROMPT, all, all, MODE_PACK_ID_YSF, false) ==
	      MODE_PACK_ACT_PROMPT);
	CHECK(mode_pack_confirm_action(MODE_PACK_POLICY_PROMPT, all, all, MODE_PACK_ID_YSF, false) ==
	      MODE_PACK_ACT_LOAD);
	CHECK(mode_loader_load(&l, MODE_PACK_ID_YSF, ysf, ny, false) == MODE_PACK_OK);
	CHECK(l.active_mode == MODE_PACK_ID_YSF && f.last_start == MODE_PACK_ID_YSF && f.starts == 1);

	// Busy call/TX: auto action defers; loader refuses without stopping/swapping.
	CHECK(detect_action(MODE_PROFILE_RADIO2, MODE_PACK_POLICY_AUTO, all, all, MODE_PACK_ID_M17, true) ==
	      MODE_PACK_ACT_DEFER);
	CHECK(mode_loader_load(&l, MODE_PACK_ID_M17, m17, nm, true) == MODE_PACK_ERR_BUSY);
	CHECK(l.active_mode == MODE_PACK_ID_YSF && l.defers == 1 && f.stops == 1 && f.applies == 1);

	// Radio 2 idle: M17 swaps in; D-STAR swaps next with the validated pack.
	CHECK(detect_action(MODE_PROFILE_RADIO2, MODE_PACK_POLICY_AUTO, all, all, MODE_PACK_ID_M17, false) ==
	      MODE_PACK_ACT_LOAD);
	CHECK(mode_loader_load(&l, MODE_PACK_ID_M17, m17, nm, false) == MODE_PACK_OK);
	CHECK(l.active_mode == MODE_PACK_ID_M17 && f.last_start == MODE_PACK_ID_M17);
	CHECK(mode_loader_load(&l, MODE_PACK_ID_DSTAR, dstar, nd, false) == MODE_PACK_OK);
	CHECK(l.active_mode == MODE_PACK_ID_DSTAR && f.last_start == MODE_PACK_ID_DSTAR);

	// Corrupt/wrong pack while idle: fall back to Radio baseline, never a partial pack.
	uint8_t bad[128];
	memcpy(bad, m17, nm);
	bad[MODE_PACK_HEADER_SIZE] ^= 0x40u;
	CHECK(mode_loader_load(&l, MODE_PACK_ID_M17, bad, nm, false) == MODE_PACK_ERR_CRC);
	CHECK(l.active_mode == MODE_PACK_ID_NONE && !l.active_loaded && f.fallbacks == 1);
	CHECK(detect_action(MODE_PROFILE_RADIO2, MODE_PACK_POLICY_AUTO, all, all, MODE_PACK_ID_YSF, false) ==
	      MODE_PACK_ACT_LOAD);
	CHECK(mode_loader_load(&l, MODE_PACK_ID_YSF, ysf, ny, false) == MODE_PACK_OK);

	// Selected-modes-only: disable YSF, enable M17; YSF detection ignored and not loadable.
	const uint32_t enabled = MODE_PACK_BIT(MODE_PACK_ID_M17);
	CHECK(detect_action(MODE_PROFILE_RADIO2, MODE_PACK_POLICY_SELECTED, all, enabled, MODE_PACK_ID_YSF, false) ==
	      MODE_PACK_ACT_NONE);
	CHECK(detect_action(MODE_PROFILE_RADIO2, MODE_PACK_POLICY_SELECTED, all, enabled, MODE_PACK_ID_M17, false) ==
	      MODE_PACK_ACT_LOAD);
	CHECK(mode_pack_channel_action(MODE_PACK_POLICY_SELECTED, all, enabled, MODE_PACK_ID_DSTAR, false) ==
	      MODE_PACK_ACT_UNAVAILABLE);

	// Radio mode switch back to Radio 1 unloads the active pack through the loader (Radio baseline).
	mode_loader_unload(&l);
	CHECK(l.active_mode == MODE_PACK_ID_NONE && f.fallbacks == 2);
	printf("modeSwitchTest: ok\n");
	return 0;
}

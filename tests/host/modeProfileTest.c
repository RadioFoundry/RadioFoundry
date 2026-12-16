// SPDX-License-Identifier: MIT
// Host tests for the Radio mode profile selector (core/mode/mode_profile.c).
#include <stdio.h>
#include "mode/mode_profile.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

int main(void)
{
	// Stored values: 0 AUTO (old records), 1 RADIO1, 2 RADIO2; anything else -> AUTO.
	CHECK(MODE_PROFILE_AUTO == 0 && MODE_PROFILE_RADIO1 == 1 && MODE_PROFILE_RADIO2 == 2);
	CHECK(mode_profile_valid(MODE_PROFILE_AUTO) && mode_profile_valid(MODE_PROFILE_RADIO1) &&
	      mode_profile_valid(MODE_PROFILE_RADIO2));
	CHECK(!mode_profile_valid(3) && !mode_profile_valid(0xFFu));
	CHECK(mode_profile_normalize(0) == MODE_PROFILE_AUTO);
	CHECK(mode_profile_normalize(MODE_PROFILE_RADIO1) == MODE_PROFILE_RADIO1);
	CHECK(mode_profile_normalize(MODE_PROFILE_RADIO2) == MODE_PROFILE_RADIO2);
	CHECK(mode_profile_normalize(3) == MODE_PROFILE_AUTO && mode_profile_normalize(0xFFu) == MODE_PROFILE_AUTO);

	// AUTO allows both classes; RADIO1 baseline only; RADIO2 extended only.
	CHECK(mode_profile_allows_baseline(MODE_PROFILE_AUTO) && mode_profile_allows_extended(MODE_PROFILE_AUTO));
	CHECK(mode_profile_allows_baseline(MODE_PROFILE_RADIO1) && !mode_profile_allows_extended(MODE_PROFILE_RADIO1));
	CHECK(!mode_profile_allows_baseline(MODE_PROFILE_RADIO2) && mode_profile_allows_extended(MODE_PROFILE_RADIO2));

	// Invalid values behave as AUTO.
	CHECK(mode_profile_allows_baseline(9) && mode_profile_allows_extended(9));

	// Optional pack IDs: allowed in AUTO/RADIO2, never in RADIO1; invalid IDs always false.
	CHECK(!mode_profile_allows_pack(MODE_PROFILE_RADIO1, MODE_PACK_ID_M17));
	CHECK(!mode_profile_allows_pack(MODE_PROFILE_RADIO1, MODE_PACK_ID_YSF));
	CHECK(!mode_profile_allows_pack(MODE_PROFILE_RADIO1, MODE_PACK_ID_DSTAR));
	CHECK(mode_profile_allows_pack(MODE_PROFILE_RADIO2, MODE_PACK_ID_M17));
	CHECK(mode_profile_allows_pack(MODE_PROFILE_RADIO2, MODE_PACK_ID_YSF));
	CHECK(mode_profile_allows_pack(MODE_PROFILE_RADIO2, MODE_PACK_ID_DSTAR));
	CHECK(mode_profile_allows_pack(MODE_PROFILE_AUTO, MODE_PACK_ID_M17));
	CHECK(!mode_profile_allows_pack(MODE_PROFILE_AUTO, MODE_PACK_ID_NONE));
	CHECK(!mode_profile_allows_pack(MODE_PROFILE_AUTO, 9));
	printf("modeProfileTest: ok\n");
	return 0;
}

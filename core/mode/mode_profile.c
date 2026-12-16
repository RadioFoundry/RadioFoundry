// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "mode_profile.h"

bool mode_profile_valid(uint8_t profile)
{
	return profile < MODE_PROFILE_COUNT;
}

uint8_t mode_profile_normalize(uint8_t profile)
{
	return profile < MODE_PROFILE_COUNT ? profile : MODE_PROFILE_AUTO;
}

bool mode_profile_allows_baseline(uint8_t profile)
{
	profile = mode_profile_normalize(profile);
	return profile != MODE_PROFILE_RADIO2;
}

bool mode_profile_allows_extended(uint8_t profile)
{
	profile = mode_profile_normalize(profile);
	return profile != MODE_PROFILE_RADIO1;
}

bool mode_profile_allows_pack(uint8_t profile, uint8_t pack_id)
{
	if (pack_id < MODE_PACK_ID_M17 || pack_id > MODE_PACK_MAX_ID) {
		return false;
	}
	return mode_profile_allows_extended(profile);
}

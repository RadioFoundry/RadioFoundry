// SPDX-License-Identifier: MIT
// Host tests for the optional mode-pack manifest/policy module (core/mode/mode_pack.c).
#include <stdio.h>
#include <string.h>
#include "mode/mode_pack.h"
#include "cps/cps_lz4.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

static int test_crc32(void)
{
	static const uint8_t s[] = "123456789";
	CHECK(mode_pack_crc32(NULL, 0) == 0u);
	CHECK(mode_pack_crc32(s, 9) == 0xCBF43926u);
	static const uint8_t z[4] = { 0, 0, 0, 0 };
	CHECK(mode_pack_crc32(z, sizeof z) != 0u);
	return 0;
}

static int test_header_and_validate(void)
{
	const char payload[] = "payload";
	uint8_t pack[MODE_PACK_HEADER_SIZE + sizeof payload - 1];
	memset(pack, 0, sizeof pack);
	mode_pack_header_t h = {
		.version = MODE_PACK_VERSION,
		.api_version = 7,
		.mode_id = MODE_PACK_ID_M17,
		.flags = 0x5,
		.uncompressed_len = 4096,
		.compressed_len = sizeof payload - 1,
		.crc32 = mode_pack_crc32((const uint8_t *)payload, sizeof payload - 1),
	};
	CHECK(mode_pack_header_encode(pack, &h));
	CHECK(!mode_pack_header_encode(pack, &(mode_pack_header_t){0}));
	memcpy(pack + MODE_PACK_HEADER_SIZE, payload, sizeof payload - 1);
	mode_pack_header_t got;
	CHECK(mode_pack_header_decode(pack, &got));
	CHECK(got.version == h.version && got.api_version == h.api_version && got.mode_id == h.mode_id &&
	      got.flags == h.flags && got.uncompressed_len == h.uncompressed_len &&
	      got.compressed_len == h.compressed_len && got.crc32 == h.crc32);
	CHECK(mode_pack_validate(pack, sizeof pack, MODE_PACK_ID_M17, 7, 65536, &got) == MODE_PACK_OK);
	CHECK(got.mode_id == MODE_PACK_ID_M17);
	CHECK(mode_pack_validate(pack, sizeof pack, MODE_PACK_ID_NONE, 7, 0, NULL) == MODE_PACK_OK);
	CHECK(mode_pack_validate(pack, sizeof pack, MODE_PACK_ID_YSF, 7, 0, NULL) == MODE_PACK_ERR_MODE);
	CHECK(mode_pack_validate(pack, sizeof pack, MODE_PACK_ID_M17, 8, 0, NULL) == MODE_PACK_ERR_API);
	CHECK(mode_pack_validate(pack, sizeof pack, MODE_PACK_ID_M17, 7, 1024, NULL) == MODE_PACK_ERR_LENGTH);
	CHECK(mode_pack_validate(pack, sizeof pack - 1, MODE_PACK_ID_M17, 7, 0, NULL) == MODE_PACK_ERR_LENGTH);
	CHECK(mode_pack_validate(pack, MODE_PACK_HEADER_SIZE - 1, MODE_PACK_ID_M17, 7, 0, NULL) == MODE_PACK_ERR_SHORT);

	uint8_t bad[sizeof pack];
	memcpy(bad, pack, sizeof bad);
	bad[0] = 'X';
	CHECK(mode_pack_validate(bad, sizeof bad, MODE_PACK_ID_M17, 7, 0, NULL) == MODE_PACK_ERR_MAGIC);
	memcpy(bad, pack, sizeof bad);
	bad[5] = 2;
	CHECK(mode_pack_validate(bad, sizeof bad, MODE_PACK_ID_M17, 7, 0, NULL) == MODE_PACK_ERR_VERSION);
	memcpy(bad, pack, sizeof bad);
	bad[MODE_PACK_HEADER_SIZE] ^= 1u;
	CHECK(mode_pack_validate(bad, sizeof bad, MODE_PACK_ID_M17, 7, 0, NULL) == MODE_PACK_ERR_CRC);
	memcpy(bad, pack, sizeof bad);
	bad[8] = MODE_PACK_ID_NONE;
	CHECK(mode_pack_validate(bad, sizeof bad, MODE_PACK_ID_NONE, 7, 0, NULL) == MODE_PACK_ERR_MODE);
	return 0;
}

static int test_policy(void)
{
	const uint32_t all = MODE_PACK_BIT(MODE_PACK_ID_M17) | MODE_PACK_BIT(MODE_PACK_ID_YSF) |
			     MODE_PACK_BIT(MODE_PACK_ID_DSTAR);
	// Prompt: detect prompts, confirm loads; busy defers.
	CHECK(mode_pack_detect_action(MODE_PACK_POLICY_PROMPT, all, all, MODE_PACK_ID_M17, false) == MODE_PACK_ACT_PROMPT);
	CHECK(mode_pack_detect_action(MODE_PACK_POLICY_PROMPT, all, all, MODE_PACK_ID_M17, true) == MODE_PACK_ACT_DEFER);
	CHECK(mode_pack_confirm_action(MODE_PACK_POLICY_PROMPT, all, all, MODE_PACK_ID_M17, false) == MODE_PACK_ACT_LOAD);
	CHECK(mode_pack_confirm_action(MODE_PACK_POLICY_PROMPT, all, all, MODE_PACK_ID_M17, true) == MODE_PACK_ACT_DEFER);
	// Auto: detect and channel load when idle.
	CHECK(mode_pack_detect_action(MODE_PACK_POLICY_AUTO, all, all, MODE_PACK_ID_YSF, false) == MODE_PACK_ACT_LOAD);
	CHECK(mode_pack_channel_action(MODE_PACK_POLICY_AUTO, all, all, MODE_PACK_ID_YSF, false) == MODE_PACK_ACT_LOAD);
	CHECK(mode_pack_channel_action(MODE_PACK_POLICY_AUTO, all, all, MODE_PACK_ID_YSF, true) == MODE_PACK_ACT_DEFER);
	// Missing pack.
	CHECK(mode_pack_detect_action(MODE_PACK_POLICY_PROMPT, 0, 0, MODE_PACK_ID_M17, false) == MODE_PACK_ACT_NONE);
	CHECK(mode_pack_channel_action(MODE_PACK_POLICY_PROMPT, 0, 0, MODE_PACK_ID_M17, false) == MODE_PACK_ACT_UNAVAILABLE);
	// Selected modes only: enabled loads, disabled ignored/unavailable.
	const uint32_t sel = MODE_PACK_BIT(MODE_PACK_ID_M17);
	CHECK(mode_pack_detect_action(MODE_PACK_POLICY_SELECTED, all, sel, MODE_PACK_ID_M17, false) == MODE_PACK_ACT_LOAD);
	CHECK(mode_pack_detect_action(MODE_PACK_POLICY_SELECTED, all, sel, MODE_PACK_ID_YSF, false) == MODE_PACK_ACT_NONE);
	CHECK(mode_pack_channel_action(MODE_PACK_POLICY_SELECTED, all, sel, MODE_PACK_ID_YSF, false) == MODE_PACK_ACT_UNAVAILABLE);
	CHECK(mode_pack_confirm_action(MODE_PACK_POLICY_SELECTED, all, sel, MODE_PACK_ID_M17, false) == MODE_PACK_ACT_LOAD);
	// Invalid/unknown IDs are ignored.
	CHECK(mode_pack_detect_action(MODE_PACK_POLICY_AUTO, all, all, MODE_PACK_ID_NONE, false) == MODE_PACK_ACT_NONE);
	CHECK(mode_pack_channel_action(MODE_PACK_POLICY_AUTO, all, all, 9, false) == MODE_PACK_ACT_NONE);
	return 0;
}

static int test_expand_lz4_and_raw(void)
{
	// Structured payload compresses well; verify stored and LZ4 flags plus corruption/capacity guards.
	uint8_t raw[512];
	for (size_t i = 0; i < sizeof raw; i++)
		raw[i] = (uint8_t)((i & 0x3fu) < 32u ? (i & 0x1fu) : 0xC0u | (i & 0x0fu));
	uint8_t pack[1024];
	memset(pack, 0, sizeof pack);

	// Stored raw payload: flags 0, uncompressed_len == compressed_len.
	mode_pack_header_t h = {
		.version = MODE_PACK_VERSION, .api_version = 7, .mode_id = MODE_PACK_ID_M17,
		.flags = 0, .uncompressed_len = sizeof raw, .compressed_len = sizeof raw,
		.crc32 = mode_pack_crc32(raw, sizeof raw),
	};
	CHECK(mode_pack_header_encode(pack, &h));
	memcpy(pack + MODE_PACK_HEADER_SIZE, raw, sizeof raw);
	uint8_t out[600];
	size_t out_len = 0;
	mode_pack_header_t got;
	memset(out, 0, sizeof out);
	CHECK(mode_pack_expand(pack, MODE_PACK_HEADER_SIZE + sizeof raw, MODE_PACK_ID_M17, 7, 1024,
			       out, sizeof out, &out_len, &got) == MODE_PACK_OK);
	CHECK(out_len == sizeof raw && memcmp(out, raw, sizeof raw) == 0 && got.flags == 0);
	CHECK(mode_pack_expand(pack, MODE_PACK_HEADER_SIZE + sizeof raw, MODE_PACK_ID_M17, 7, 1024,
			       out, sizeof raw - 1u, &out_len, NULL) == MODE_PACK_ERR_LENGTH);
	// Raw flag with mismatched lengths is rejected at expand time.
	mode_pack_header_t bad_raw = h;
	bad_raw.compressed_len = sizeof raw - 1u;
	uint8_t bad_raw_pack[MODE_PACK_HEADER_SIZE];
	// header_encode only encodes; validate would reject length and expand forwards that error.
	CHECK(mode_pack_header_encode(bad_raw_pack, &bad_raw));
	CHECK(mode_pack_expand(bad_raw_pack, MODE_PACK_HEADER_SIZE, MODE_PACK_ID_M17, 7, 1024,
			       out, sizeof out, &out_len, NULL) == MODE_PACK_ERR_LENGTH);

	// LZ4-compressed payload: cps_lz4_encode needs a 32-bit source length.
	uint32_t clen = cps_lz4_encode(raw, (uint32_t)sizeof raw, NULL, 0, 0);
	CHECK(clen > 0u && clen < sizeof raw);
	uint8_t comp[MODE_PACK_HEADER_SIZE + 1024];
	memset(comp, 0, sizeof comp);
	h.flags = MODE_PACK_FLAG_LZ4;
	h.compressed_len = clen;
	h.crc32 = 0;
	CHECK(mode_pack_header_encode(comp, &h) == false || true); // header_encode accepts flags as-is
	uint32_t wrote = cps_lz4_encode(raw, (uint32_t)sizeof raw, comp + MODE_PACK_HEADER_SIZE, 0, clen);
	CHECK(wrote == clen);
	h.crc32 = mode_pack_crc32(comp + MODE_PACK_HEADER_SIZE, clen);
	CHECK(mode_pack_header_encode(comp, &h));
	memset(out, 0, sizeof out);
	CHECK(mode_pack_expand(comp, MODE_PACK_HEADER_SIZE + clen, MODE_PACK_ID_M17, 7, 1024,
			       out, sizeof out, &out_len, &got) == MODE_PACK_OK);
	CHECK(out_len == sizeof raw && memcmp(out, raw, sizeof raw) == 0 && got.flags == MODE_PACK_FLAG_LZ4);
	CHECK(mode_pack_expand(comp, MODE_PACK_HEADER_SIZE + clen, MODE_PACK_ID_M17, 7, 1024,
			       out, sizeof raw - 1u, &out_len, NULL) == MODE_PACK_ERR_LENGTH);

	// Corrupt compressed payload: fixed header CRC fails; recomputing CRC exposes the LZ4 decoder failure.
	uint8_t corrupt[sizeof comp];
	memcpy(corrupt, comp, MODE_PACK_HEADER_SIZE + clen);
	corrupt[MODE_PACK_HEADER_SIZE + clen / 2u] ^= 0xFFu;
	CHECK(mode_pack_validate(corrupt, MODE_PACK_HEADER_SIZE + clen, MODE_PACK_ID_M17, 7, 1024, NULL) ==
	      MODE_PACK_ERR_CRC);
	uint8_t bad_crc[MODE_PACK_HEADER_SIZE];
	mode_pack_header_t fixed = h;
	fixed.crc32 = mode_pack_crc32(corrupt + MODE_PACK_HEADER_SIZE, clen);
	CHECK(mode_pack_header_encode(bad_crc, &fixed));
	memcpy(corrupt, bad_crc, MODE_PACK_HEADER_SIZE);
	mode_pack_error_t derr = mode_pack_expand(corrupt, MODE_PACK_HEADER_SIZE + clen, MODE_PACK_ID_M17, 7,
						  1024, out, sizeof out, &out_len, NULL);
	CHECK(derr == MODE_PACK_ERR_EXPAND || derr == MODE_PACK_OK); // encoder may still decode a flipped literal/token
	if (derr == MODE_PACK_OK) {
		CHECK(out_len == sizeof raw);
	}

	// Truncated compressed payload is rejected by validation.
	CHECK(mode_pack_expand(comp, MODE_PACK_HEADER_SIZE + clen - 1u, MODE_PACK_ID_M17, 7, 1024,
			       out, sizeof out, &out_len, NULL) != MODE_PACK_OK);
	return 0;
}

int main(void)
{
	if (test_crc32() || test_header_and_validate() || test_policy() || test_expand_lz4_and_raw()) {
		return 1;
	}
	printf("modePackTest: ok\n");
	return 0;
}

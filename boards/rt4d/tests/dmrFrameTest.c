// SPDX-License-Identifier: MIT
// Host test for the RT-4D DMR frame builders (docs/spec/rt4d-dmr.md).
//   cc -DRT4D_HOST_TEST -I boards/rt4d tests/host/dmrFrameTest.c boards/rt4d/dmr_rt4d.c \
//      boards/rt4d/baseband_rt4d.c -o /tmp/dmrFrameTest && /tmp/dmrFrameTest
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "baseband_rt4d.h"
#include "dmr_rt4d.h"

static void check_frame(const uint8_t *f, uint16_t len, uint8_t cmd, uint8_t b2, uint8_t b3,
			const uint8_t *want, uint16_t want_len)
{
	uint8_t got_cmd, got_b2, got_b3;
	const uint8_t *payload;
	uint16_t plen;

	assert(len == (uint16_t)(want_len + RT4D_BB_OVERHEAD));
	assert(f[0] == RT4D_BB_START);
	assert(f[len - 1] == RT4D_BB_END);
	assert(rt4d_baseband_parse(f, len, &got_cmd, &got_b2, &got_b3, &payload, &plen));
	assert(got_cmd == cmd && got_b2 == b2 && got_b3 == b3 && plen == want_len);
	assert(memcmp(payload, want, want_len) == 0);
}

int main(void)
{
	uint8_t f[192];
	uint16_t n;

	// 0x82: the channel frame. Frequencies are Hz on the wire.
	rt4d_dmr_channel_t ch = {
		.power = 1, .cc = 1, .slot = 0,
		.tx_hz = 446006250u, .rx_hz = 446006250u,
		.bw = 1, .has_offset = false, .offset_hz = 0u,
		.flag17 = 0, .tg_low = 9u,
	};
	n = rt4d_dmr_build_channel(f, sizeof(f), &ch);
	uint8_t want[20] = {
		2, 1, 0,
		0x1A, 0x95, 0x83, 0xEA,		// 446006250
		0x1A, 0x95, 0x83, 0xEA,
		1,
		0xAA, 0xAA, 0xAA, 0xAA,
		0, 0, 0, 9,
	};
	check_frame(f, n, 0x82, 1, 1, want, sizeof(want));

	// 0x06: tune, mode + BE32.
	n = rt4d_dmr_build_tune(f, sizeof(f), 1, 446006250u, 1);
	uint8_t want_tune[5] = { 1, 0x1A, 0x95, 0x83, 0xEA };
	check_frame(f, n, 0x06, 1, 1, want_tune, sizeof(want_tune));

	// 0x0A: raw tune.
	n = rt4d_dmr_build_raw_tune(f, sizeof(f), 0, 0x12345678u);
	uint8_t want_raw[5] = { 0, 0x12, 0x34, 0x56, 0x78 };
	check_frame(f, n, 0x0A, 1, 1, want_raw, sizeof(want_raw));

	// 0x57: two bytes.
	n = rt4d_dmr_build_key(f, sizeof(f), 3, 7);
	uint8_t want_key[2] = { 3, 7 };
	check_frame(f, n, 0x57, 1, 1, want_key, sizeof(want_key));

	// 0x81: upload an AES-256 key (1-based index 3, wire type 5, 32 bytes of material).
	uint8_t material[32];
	for (uint8_t i = 0; i < 32u; i++) {
		material[i] = (uint8_t)(0xA0u + i);
	}
	n = rt4d_dmr_build_key_load(f, sizeof(f), 3, RT4D_DMR_KEY_AES256, material, sizeof(material));
	uint8_t want_load[34];
	want_load[0] = 3;
	want_load[1] = RT4D_DMR_KEY_AES256;
	memcpy(want_load + 2, material, sizeof(material));
	check_frame(f, n, 0x81, 1, 1, want_load, sizeof(want_load));

	// 0x81 clear: index 0, wire type 0, 2-byte payload [0, 0]. This is what a clear channel
	// sends so it cannot inherit the previous channel's key.
	n = rt4d_dmr_build_key_load(f, sizeof(f), 0, 0, NULL, 0);
	uint8_t want_clear[2] = { 0, 0 };
	check_frame(f, n, 0x81, 1, 1, want_clear, sizeof(want_clear));

	// The wire codes are the stock's, not the codeplug record type (0/1/2).
	assert(RT4D_DMR_KEY_ARC == 1u && RT4D_DMR_KEY_AES128 == 4u && RT4D_DMR_KEY_AES256 == 5u);

	// 0x25: one byte, the mode-enter first command.
	n = rt4d_dmr_build_simple(f, sizeof(f), 0x25, 1);
	uint8_t want_simple[1] = { 1 };
	check_frame(f, n, 0x25, 1, 1, want_simple, sizeof(want_simple));

	// 0x05: RSSI/noise query; frozen contract vector (matches hf6853 mock/rt4d_v52).
	n = rt4d_dmr_build_rssi(f, sizeof(f), 3);
	{
		const uint8_t want_rssi[] = { 0x68, 0x05, 0x01, 0x01, 0x93, 0xE8, 0x00, 0x01, 0x03, 0x10 };
		assert(n == sizeof(want_rssi) && memcmp(f, want_rssi, n) == 0);
	}

	// 0x62: monitor set (enabled, rx_call); frozen contract vectors.
	n = rt4d_dmr_build_monitor(f, sizeof(f), true, false);
	{
		const uint8_t want_mon_on[] = { 0x68, 0x62, 0x01, 0x01, 0x85, 0x9A, 0x00, 0x02, 0x01, 0x00, 0x10 };
		assert(n == sizeof(want_mon_on) && memcmp(f, want_mon_on, n) == 0);
	}
	n = rt4d_dmr_build_monitor(f, sizeof(f), false, true);
	{
		const uint8_t want_mon_off[] = { 0x68, 0x62, 0x01, 0x01, 0x86, 0x99, 0x00, 0x02, 0x00, 0x01, 0x10 };
		assert(n == sizeof(want_mon_off) && memcmp(f, want_mon_off, n) == 0);
	}

	// Runtime wrappers need the USART3 baseband; on the host they fail cleanly.
	{
		uint8_t tone[RT4D_AUDIO_PLAYBACK_MAX];
		memset(tone, 0xFF, sizeof(tone));
		assert(!rt4d_dmr_rssi_query(3));
		assert(!rt4d_dmr_monitor(true, false));
		assert(!rt4d_dmr_audio_send(tone, sizeof(tone)));
		assert(!rt4d_dmr_audio_send(NULL, 1));
	}

	// 0x07: call setup, 150-byte payload (mode + BE32 + 145-byte record).
	uint8_t rec[145];
	memset(rec, 0x5A, sizeof(rec));
	n = rt4d_dmr_build_call(f, sizeof(f), 1, 0x01020304u, rec);
	assert(n == 159u);
	uint8_t got_cmd, got_b2, got_b3;
	const uint8_t *payload;
	uint16_t plen;
	assert(rt4d_baseband_parse(f, n, &got_cmd, &got_b2, &got_b3, &payload, &plen));
	assert(got_cmd == 0x07 && plen == 150u);
	assert(payload[0] == 1 && payload[1] == 1 && payload[4] == 4 && payload[5] == 0x5A);

	// 0x07 mode 9: SMS / short data, [9, BE32(dest), text].
	const uint8_t sms[] = "Hello DMR";
	n = rt4d_dmr_build_sms(f, sizeof(f), 0x01020304u, sms, (uint16_t)(sizeof(sms) - 1u));
	uint8_t want_sms[5 + sizeof(sms) - 1u];
	want_sms[0] = RT4D_DMR_SMS_MODE;
	want_sms[1] = 1; want_sms[2] = 2; want_sms[3] = 3; want_sms[4] = 4;
	memcpy(want_sms + 5, sms, sizeof(sms) - 1u);
	check_frame(f, n, 0x07, 1, 1, want_sms, sizeof(want_sms));

	// SMS follows the channel key policy (clear with no key, encrypted with AES-256). On the host
	// there is no baseband, so the send itself fails; the builder above checked the frame.
	assert(rt4d_dmr_active_key_type() == 0u);
	assert(!rt4d_dmr_sms(0x01020304u, sms, (uint16_t)(sizeof(sms) - 1u)));
	assert(!rt4d_dmr_key_clear());	// no baseband on the host
	assert(rt4d_dmr_active_key_type() == 0u);

	puts("dmrFrameTest: ok");
	return 0;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host test for the RT-4D on-chip receive simulator frame generator (sim_rt4d.c).
#include <stdio.h>
#include <string.h>

#include "sim_rt4d.h"
#include "sim_vectors.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: " #c " ", __FILE__, __LINE__); printf("" __VA_ARGS__); printf("\n"); } } while (0)

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static bool is_tap_frame(const uint8_t *f, uint16_t len, uint8_t *d1, uint16_t *plen)
{
	if (len < 8u || f[0] != 0x5Fu || f[1] != 0x5Fu || f[len - 2u] != 0x55u || f[len - 1u] != 0xAAu) {
		return false;
	}
	uint16_t n = get16(f + 2);
	if (n + 6u != len) {
		return false;
	}
	*d1 = f[5];
	*plen = (uint16_t)(n - 2u);
	return true;
}

static void test_p25_audio_and_timing(void)
{
	uint8_t buf[128];
	uint8_t d1 = 0;
	uint16_t plen = 0;
	uint32_t sf, af, faults;

	rt4d_sim_start(RT4D_SIM_P25, RT4D_SIM_FLAG_AUDIO);
	CHECK(rt4d_sim_active() && rt4d_sim_mode() == RT4D_SIM_P25, "P25 active");
	uint16_t n = rt4d_sim_frame(1000, buf, sizeof(buf));
	CHECK(is_tap_frame(buf, n, &d1, &plen), "first frame is a valid 5F5F frame (n=%u)", n);
	CHECK(d1 == 0x06u && plen == 36u && n == 44u, "D1 06 symbol frame len=%u d1=%02x plen=%u", n, d1, plen);
	CHECK(memcmp(buf + 6, sim_p25_dibits, 36) == 0, "P25 payload matches the packed dibit vector");

	// Same millisecond: no second symbol frame, but the 10 ms audio frame is due only after 10 ms.
	CHECK(rt4d_sim_frame(1000, buf, sizeof(buf)) == 0u, "no duplicate frame in the same ms");
	CHECK(rt4d_sim_frame(1009, buf, sizeof(buf)) == 0u, "audio not due before 10 ms");
	n = rt4d_sim_frame(1010, buf, sizeof(buf));
	CHECK(is_tap_frame(buf, n, &d1, &plen), "audio frame valid 5F5F (n=%u)", n);
	CHECK(d1 == 0x08u && plen == 80u && n == 88u, "D1 08 audio frame len=%u d1=%02x plen=%u", n, d1, plen);
	CHECK(buf[6] == 0xFFu && buf[85] == 0xFFu, "silence mu-law payload");
	n = rt4d_sim_frame(1030, buf, sizeof(buf));
	CHECK(is_tap_frame(buf, n, &d1, &plen) && d1 == 0x06u, "second symbol frame at 30 ms");
	CHECK(memcmp(buf + 6, sim_p25_dibits + 36, 36) == 0, "stream advances by 36 bytes");
	rt4d_sim_get_stats(&sf, &af, &faults);
	CHECK(sf == 2u && af == 1u && faults == 0u, "stats sym=%u audio=%u faults=%u", sf, af, faults);
	rt4d_sim_stop();
	CHECK(!rt4d_sim_active() && rt4d_sim_frame(2000, buf, sizeof(buf)) == 0u, "stopped emits nothing");
}

static void test_nxdn_rates(void)
{
	uint8_t buf[128];
	uint8_t d1 = 0;
	uint16_t plen = 0;

	rt4d_sim_start(RT4D_SIM_NXDN96, 0u);
	uint16_t n = rt4d_sim_frame(0, buf, sizeof(buf));
	CHECK(is_tap_frame(buf, n, &d1, &plen) && d1 == 0x06u && plen == 36u, "NXDN96 frame");
	CHECK(memcmp(buf + 6, sim_nxdn96_dibits, 36) == 0, "NXDN96 vector bytes");
	rt4d_sim_stop();

	rt4d_sim_start(RT4D_SIM_NXDN48, 0u);
	n = rt4d_sim_frame(0, buf, sizeof(buf));
	CHECK(is_tap_frame(buf, n, &d1, &plen) && d1 == 0x06u && plen == 36u, "NXDN48 frame");
	CHECK(memcmp(buf + 6, sim_nxdn48_dibits, 18) == 0, "NXDN48 72 symbols in first 18 bytes");
	CHECK(buf[6 + 18] == 0x00u && buf[6 + 35] == 0x00u, "NXDN48 unused half zeroed");
	rt4d_sim_stop();
}

static void test_dmr_noise_and_stress(void)
{
	uint8_t buf[128];
	uint8_t d1 = 0;
	uint16_t plen = 0;
	uint32_t sf, af, faults;

	rt4d_sim_start(RT4D_SIM_DMR, 0u);
	uint16_t n = rt4d_sim_frame(0, buf, sizeof(buf));
	CHECK(is_tap_frame(buf, n, &d1, &plen) && d1 == 0x06u && plen == 36u, "DMR frame");
	// Sync 0x755FD7DF75F7 written at symbol 54: first dibit bits are 01 (bits 7:6 of byte 13 = 0x40 nibble).
	uint8_t s0 = (uint8_t)((buf[6 + (54 >> 2)] >> (6u - 2u * (54 & 3u))) & 3u);
	uint8_t s1 = (uint8_t)((buf[6 + (55 >> 2)] >> (6u - 2u * (55 & 3u))) & 3u);
	CHECK(s0 == 1u && s1 == 3u, "DMR sync first dibits %u,%u", s0, s1);
	rt4d_sim_stop();

	// Stress: malformed frames every 16th frame, counted as faults.
	rt4d_sim_start(RT4D_SIM_P25, RT4D_SIM_FLAG_STRESS);
	uint32_t t = 0;
	int bad = 0, good = 0;
	for (int i = 0; i < 20; i++) {
		n = rt4d_sim_frame(t, buf, sizeof(buf));
		t += 30;
		CHECK(n > 0u, "frame emitted %d", i);
		if (is_tap_frame(buf, n, &d1, &plen) && plen == 36u) {
			good++;
		} else {
			bad++;
		}
	}
	CHECK(bad == 1 && good == 19, "stress malformed count bad=%d good=%d", bad, good);
	rt4d_sim_get_stats(&sf, &af, &faults);
	CHECK(sf == 20u && faults == 1u, "stress stats sym=%u faults=%u", sf, faults);
	rt4d_sim_stop();

	// Burst: emits at 7 ms cadence instead of 30 ms.
	rt4d_sim_start(RT4D_SIM_P25, RT4D_SIM_FLAG_BURST);
	int burst = 0;
	for (t = 0; t <= 28; t += 7) {
		if (rt4d_sim_frame(t, buf, sizeof(buf)) > 0u) {
			burst++;
		}
	}
	CHECK(burst == 5, "burst frames in 0..28 ms: %d", burst);
	rt4d_sim_stop();

	// Noise: raw unframed bytes.
	rt4d_sim_start(RT4D_SIM_NOISE, 0u);
	n = rt4d_sim_frame(0, buf, sizeof(buf));
	CHECK(n == 32u, "noise bytes %u", n);
	rt4d_sim_stop();
}

static void test_aes_flag(void)
{
	uint8_t buf[128];
	uint8_t d1 = 0;
	uint16_t plen = 0;

	rt4d_sim_start(RT4D_SIM_P25, RT4D_SIM_FLAG_AES);
	uint16_t n = rt4d_sim_frame(0, buf, sizeof(buf));
	CHECK(is_tap_frame(buf, n, &d1, &plen) && d1 == 0x06u && plen == 36u, "P25 AES frame");
	CHECK(memcmp(buf + 6, sim_p25_aes_dibits, 36) == 0, "P25 AES vector selected");
	rt4d_sim_stop();
	rt4d_sim_start(RT4D_SIM_NXDN96, RT4D_SIM_FLAG_AES);
	n = rt4d_sim_frame(0, buf, sizeof(buf));
	CHECK(is_tap_frame(buf, n, &d1, &plen) && d1 == 0x06u && plen == 36u, "NXDN96 AES frame");
	CHECK(memcmp(buf + 6, sim_nxdn96_aes_dibits, 36) == 0, "NXDN96 AES vector selected");
	rt4d_sim_stop();
}

int main(void)
{
	test_p25_audio_and_timing();
	test_nxdn_rates();
	test_dmr_noise_and_stress();
	test_aes_flag();
	printf("rt4dSimTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}

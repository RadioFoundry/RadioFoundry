// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app/audio_job.h"
#include "m17_codec_port.h"
#include "debuglink/debuglink_m17_bench.h"
#include "debuglink/dl_frame.h"
#include "hal_time.h"
#include "m17/m17_bench.h"
#include "m17/m17Voice.h"
#include "radio/radio.h"
#include "task.h"

static const char EXPECTED_VIEW_PREFIX[] =
	"c2.dec_cycles=5\nc2.dec_crc=0xa64ba7a2\nc2.audio_free=68\n"
	#ifdef C2FX_NO_ENCODER
	"c2.scratch=4504\nc2.dec_bytes=412\nc2.enc=0\n";
#else
	"c2.scratch=5392\nc2.dec_bytes=412\nc2.enc=1\n";
#endif

static const char *const PROFILE_KEYS[] = {
	"c2.dec_mean=", "c2.prof_total=", "c2.probe_cycles=", "c2.cos_cycles=", "c2.cos_calls=",
	"c2.exp2_cycles=", "c2.exp2_calls=", "c2.log2_cycles=", "c2.log2_calls=", "c2.rfft_cycles=",
	"c2.rfft_calls=", "c2.irfft_cycles=", "c2.irfft_calls=",
};

static uint32_t cycles;
static unsigned reads;
static uint32_t now;
static uint8_t flags;
static bool audio_scheduled;
static unsigned audio_wakes, audio_jobs;
static struct {
	c2fx_dec_t dec;
#ifndef C2FX_NO_ENCODER
	c2fx_enc_t enc;
#endif
} state;
#define dec state.dec
#ifndef C2FX_NO_ENCODER
#define ENC (&state.enc)
#else
#define ENC NULL
#endif
static c2fx_scratch_t *scratch;
static int16_t pcm[C2FX_FRAME_LEN];
static int16_t first_frame_pcm[C2FX_FRAME_LEN];
static bool check_calibration;
static unsigned suspends, resumes, critical_enters, critical_exits;
static unsigned yields, yields_suspended;	// vTaskDelay calls, and those made with the scheduler held
static unsigned held;				// vTaskSuspendAll depth
#ifndef C2FX_NO_ENCODER
#define TIMED_ENCODES 50u	// each with the scheduler held
#else
#define TIMED_ENCODES 0u
#endif

void m17VoiceGetCounts(m17_voice_counts_t *out)
{
	memset(out, 0, sizeof *out);
}

// The view's set mic gain (radio/mic_gain.c)
int radio_mic_pcm_db(void)
{
	return 18;
}

// The first suspend is the calibration decode (dec_nosched): its PCM must be the first frame's. The encoder's timed
// encodes suspend too (review 111 finding 3)
void vTaskSuspendAll(void)
{
	held++;
	if (check_calibration) {
		if (suspends == 0)
			memset(pcm, 0, sizeof pcm);
		suspends++;
	}
}

int xTaskResumeAll(void)
{
	held--;
	if (check_calibration) {
		if (resumes == 0 && memcmp(pcm, first_frame_pcm, sizeof pcm) != 0)
			abort();
		resumes++;
	}
	return 0;
}

void vTaskDelay(TickType_t ticks)
{
	if (ticks == 0)
		abort();
	yields++;
	if (held != 0)
		yields_suspended++;
}

void test_enter_critical(void)
{
	if (check_calibration) {
		critical_enters++;
		memset(pcm, 0, sizeof pcm);
	}
}

void test_exit_critical(void)
{
	if (check_calibration) {
		if (memcmp(pcm, first_frame_pcm, sizeof pcm) != 0)
			abort();
		critical_exits++;
	}
}

// The 64th read lands inside the timed plain decodes (their 100 reads come first), so the longest decode is 5 cycles
uint32_t hal_cycles(void)
{
	cycles += ++reads == 64 ? 5 : 1;
	return cycles;
}

uint32_t hal_millis(void)
{
	return now;
}

static void bench_audio_job(void)
{
	audio_jobs++;
	debuglink_m17_bench_audio(&dec, ENC, scratch, pcm);
}

void xTaskNotifyGive(TaskHandle_t task)
{
	audio_wakes++;
}

void hal_delay_ms(uint32_t ms)
{
	now += ms;
	if (audio_scheduled) {
		audio_scheduled = false;
		if (!debuglink_m17_bench_armed() || !audio_job_submit(NULL, bench_audio_job) ||
		    audio_job_submit(NULL, bench_audio_job))
			abort();
		audio_job_service();
		audio_job_service();	// the pending job was consumed
	}
}

unsigned uxTaskGetStackHighWaterMark(void *task)
{
	return 17;
}

void radio_get_view(radio_view_t *view)
{
	*view = (radio_view_t){ .m17.flags = flags };
}

static const char *view_line(const char *view, const char *key)
{
	const char *line = strstr(view, key);

	if (line == NULL)
		return NULL;
	line += strlen(key);
	return line;
}

static bool view_has_keys(const char *view)
{
	for (size_t i = 0; i < sizeof(PROFILE_KEYS) / sizeof(PROFILE_KEYS[0]); i++) {
		if (strstr(view, PROFILE_KEYS[i]) == NULL)
			return false;
	}
	return true;
}

static bool measurements_match(void)
{
	m17_bench_result_t result;

	if (!m17_bench_run(&dec, ENC, scratch, pcm, &result) || result.dec_crc != 0xa64ba7a2u ||
	    result.dec_cycles != 5 || result.audio_free != 68 || reads < 100) {
		fprintf(stderr, "m17BenchTest: PCM CRC %08" PRIx32 ", max cycles %" PRIu32 ", reads %u\n",
			result.dec_crc, result.dec_cycles, reads);
		return false;
	}
	#ifndef C2FX_NO_ENCODER
	if (result.enc_frame_hi != 0x00000943u || result.enc_frame_lo != 0x9ce42108u ||
	    result.enc_cycles != 1 || result.enc_mean != 1)
		return false;
	for (unsigned i = 0; i < C2FX_FRAME_LEN; i++)
		if (pcm[i] != 0)
			return false;
#endif
	unsigned reads_before = reads;

	if (m17_bench_run(&dec, ENC, NULL, pcm, &result) || result.dec_crc != 0 || result.dec_cycles != 0 ||
	    result.audio_free != 0 || reads != reads_before) {
		fprintf(stderr, "m17BenchTest: missing scratch was not refused\n");
		return false;
	}
	return true;
}

static bool command_completes(void)
{
	char buf[512];
	dl_text_t text;

	if (debuglink_m17_bench_run() != DL_ST_REFUSED)
		return false;
	flags = RADIO_M17_ON;
	if (debuglink_m17_bench_run() != DL_ST_UNAVAILABLE)
		return false;
	flags |= RADIO_M17_VOICE_MEM;
	if (debuglink_m17_bench_run() != DL_ST_REFUSED || debuglink_m17_bench_audio(&dec, ENC, scratch, pcm))
		return false;

	audio_scheduled = true;
	reads = 0;
	if (debuglink_m17_bench_run() != DL_ST_OK || reads < 100 || audio_wakes != 1 || audio_jobs != 1)
		return false;
	dl_text_init(&text, buf, sizeof buf);
	debuglink_m17_bench_view(&text);
	return !text.full && strncmp(buf, EXPECTED_VIEW_PREFIX, sizeof(EXPECTED_VIEW_PREFIX) - 1) == 0;
}

static bool profile_checks(void)
{
	char buf[512];
	dl_text_t text;
	m17_bench_result_t result;
	uint32_t calls[M17_CODEC_HOOK_COUNT];
	uint32_t hook_sum;

	dl_text_init(&text, buf, sizeof buf);
	debuglink_m17_bench_view(&text);
	if (text.full || !view_has_keys(buf))
		return false;

	if (!m17_bench_run(&dec, ENC, scratch, pcm, &result))
		return false;
	if (result.rfft_calls == 0 || result.cos_calls == 0)
		return false;
	hook_sum = result.cos_cycles + result.exp2_cycles + result.log2_cycles + result.rfft_cycles +
		   result.irfft_cycles;
	if (hook_sum > result.prof_total)
		return false;
	if (m17_codec_port_profile)
		return false;

	uint32_t hook_cycles[M17_CODEC_HOOK_COUNT];

	for (unsigned i = 0; i < M17_CODEC_HOOK_COUNT; i++) {
		calls[i] = m17_codec_port_calls[i];
		hook_cycles[i] = m17_codec_port_cycles[i];
	}
	c2fx_decode(&dec, (const uint8_t[]){ 0xc8, 0xa0, 0x61, 0x72, 0x94, 0xac, 0xe7, 0x19 }, pcm, scratch);
	for (unsigned i = 0; i < M17_CODEC_HOOK_COUNT; i++) {
		if (m17_codec_port_calls[i] != calls[i] || m17_codec_port_cycles[i] != hook_cycles[i])
			return false;
	}
	const char *rfft_calls = view_line(buf, "c2.rfft_calls=");
	const char *cos_calls = view_line(buf, "c2.cos_calls=");
	const char *prof_total = view_line(buf, "c2.prof_total=");

	if (rfft_calls == NULL || cos_calls == NULL || prof_total == NULL)
		return false;
	if (strtoul(rfft_calls, NULL, 10) == 0 || strtoul(cos_calls, NULL, 10) == 0)
		return false;
	return strtoul(prof_total, NULL, 10) >= hook_sum;
}

static bool calibration_checks(void)
{
	static const uint8_t frame[C2FX_BITS_BYTES] = { 0xc8, 0xa0, 0x61, 0x72, 0x94, 0xac, 0xe7, 0x19 };
	char buf[512];
	dl_text_t text;
	m17_bench_result_t result;

	// The previous checks verify the CRC of this frame decoded from fresh state.
	c2fx_dec_init(&dec);
	c2fx_decode(&dec, frame, first_frame_pcm, scratch);
	check_calibration = true;
	bool ran = m17_bench_run(&dec, ENC, scratch, pcm, &result);
	check_calibration = false;
	if (!ran || result.dec_crc != 0xa64ba7a2u ||
	    suspends != 1 + TIMED_ENCODES || resumes != 1 + TIMED_ENCODES || critical_enters != 1 || critical_exits != 1 ||
	    result.loop_cycles != 1 || result.dec_nosched != 1 || result.dec_masked != 1 ||
	    m17_bench_loop_sink != 0x3988c820u)
		return false;

	dl_text_init(&text, buf, sizeof buf);
	debuglink_m17_bench_view(&text);
	const char *line = strstr(buf, "c2.irfft_calls=");
	const char *end = line != NULL ? strchr(line, '\n') : NULL;

	if (text.full || end == NULL || end[1] != '\0')
		return false;
	dl_text_init(&text, buf, sizeof buf);
	debuglink_m17_cal_view(&text);
	return !text.full &&
	       strstr(buf, "m17v.tx_encoded=0\nm17v.tx_dropped=0\nm17v.tx_underruns=0\n") != NULL &&
	       strstr(buf, "m17v.mic_pcm_db=18\nm17v.tx_mic_low_db=-\n") != NULL &&
	       strncmp(buf, "c2.loop_cycles=1\nc2.dec_nosched=1\nc2.dec_masked=1\n",
		       sizeof("c2.loop_cycles=1\nc2.dec_nosched=1\nc2.dec_masked=1\n") - 1) == 0 &&
#ifndef C2FX_NO_ENCODER
	       strstr(buf, "c2.enc_cycles=1\nc2.enc_mean=1\nc2.enc_frame=000009439ce42108\n") != NULL;
#else
	       strstr(buf, "c2.enc_cycles=0\nc2.enc_mean=0\nc2.enc_frame=0000000000000000\n") != NULL;
#endif
}

// The bench sleeps between its codec calls, so the UI and idle tasks run and the hang check is fed (review 111
// finding 3): at least one yield per timed codec call (50 plain and 10 profile decodes, the two calibration decodes,
// the timed encodes), none with the scheduler held
static bool bench_yields(void)
{
	m17_bench_result_t result;
	unsigned want = 50u + 10u + 2u + TIMED_ENCODES;

	yields = yields_suspended = 0;
	if (!m17_bench_run(&dec, ENC, scratch, pcm, &result) || yields < want || yields_suspended != 0 || held != 0) {
		fprintf(stderr, "m17BenchTest: %u yields (want %u), %u with the scheduler held\n", yields, want,
			yields_suspended);
		return false;
	}
	return true;
}

int main(void)
{
	scratch = malloc(sizeof *scratch);
	if (scratch == NULL)
		return 1;
	reads = 0;
	bool passed = measurements_match() && command_completes() && profile_checks();
	passed = passed && calibration_checks() && bench_yields();
	free(scratch);
	if (!passed) {
		fputs("m17BenchTest: bench check failed\n", stderr);
		return 1;
	}
	puts("m17BenchTest: PCM CRC a64ba7a2, 50 timed decodes, missing scratch refused, command and view passed");
	puts("m17BenchTest: bit-exact calibration decodes, balanced RTOS calls, loop result 3988c820, separate view keys passed");
	puts("m17BenchTest: a yield after every timed codec call, encodes timed with the scheduler held");
	return 0;
}

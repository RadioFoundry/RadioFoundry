// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DSP seam: c2fx built with our kernels (core/mbe, -DC2FX_EXTERNAL_DSP) must give the CRCs the pinned release
// ships for its own kernels, decoding (vectors/expected_crc.txt) and encoding (vectors/expected_enc_crc.txt). The
// values are read from the pin, so they follow it
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c2fx.h"

#define DEC_VECTOR	"chirp_80_400hz.c2"
#define ENC_PCM		"test_transmission.pcm"
#define MAX_FRAMES	600

static uint32_t crc32_bytes(uint32_t crc, const uint8_t *p, size_t n)
{
	while (n-- > 0) {
		crc ^= *p++;
		for (int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
	}
	return crc;
}

static uint32_t pcm_crc32(uint32_t crc, const int16_t pcm[C2FX_FRAME_LEN])
{
	uint8_t le[2 * C2FX_FRAME_LEN];

	for (int i = 0; i < C2FX_FRAME_LEN; i++) {
		le[2 * i] = (uint8_t)((uint16_t)pcm[i] & 0xffu);
		le[2 * i + 1] = (uint8_t)((uint16_t)pcm[i] >> 8);
	}
	return crc32_bytes(crc, le, sizeof le);
}

// The CRC and frame count the pin's list gives a file: "<name> <frames> <crc>"
static int expected(const char *list, const char *name, unsigned *frames, uint32_t *crc)
{
	char path[512], line[256], file[128];
	FILE *f;

	snprintf(path, sizeof path, "%s/vectors/%s", SEAM_DIR, list);
	f = fopen(path, "r");
	if (f == NULL) {
		fprintf(stderr, "c2fxSeamTest: cannot read %s\n", path);
		return 0;
	}
	while (fgets(line, sizeof line, f) != NULL) {
		if (sscanf(line, "%127s %u %" SCNx32, file, frames, crc) == 3 && strcmp(file, name) == 0) {
			fclose(f);
			return 1;
		}
	}
	fclose(f);
	fprintf(stderr, "c2fxSeamTest: %s has no entry for %s\n", path, name);
	return 0;
}

static long read_all(const char *path, void *buf, size_t max)
{
	FILE *f = fopen(path, "rb");
	size_t n;

	if (f == NULL) {
		fprintf(stderr, "c2fxSeamTest: cannot read %s\n", path);
		return -1;
	}
	n = fread(buf, 1, max, f);
	if (fgetc(f) != EOF) {
		fprintf(stderr, "c2fxSeamTest: %s is larger than the test's buffer\n", path);
		n = 0;
	}
	fclose(f);
	return (long)n;
}

static c2fx_scratch_t scratch;

// Decode the vector, then one lost frame (the NULL path must return)
static int seam_decode(void)
{
	static uint8_t bits[MAX_FRAMES][C2FX_BITS_BYTES];
	char path[512];
	unsigned frames;
	uint32_t want;
	c2fx_dec_t dec;
	int16_t pcm[C2FX_FRAME_LEN];

	if (!expected("expected_crc.txt", DEC_VECTOR, &frames, &want))
		return 0;
	snprintf(path, sizeof path, "%s/vectors/%s", SEAM_DIR, DEC_VECTOR);
	if (read_all(path, bits, sizeof bits) != (long)frames * C2FX_BITS_BYTES) {
		fprintf(stderr, "c2fxSeamTest: %s is not %u frames\n", path, frames);
		return 0;
	}
	c2fx_dec_init(&dec);
	uint32_t crc = UINT32_MAX;
	for (unsigned i = 0; i < frames; i++) {
		c2fx_decode(&dec, bits[i], pcm, &scratch);
		crc = pcm_crc32(crc, pcm);
	}
	crc = ~crc;
	c2fx_decode(&dec, NULL, pcm, &scratch);
	if (crc != want) {
		fprintf(stderr, "c2fxSeamTest: %s PCM CRC %08" PRIx32 ", expected %08" PRIx32 "\n", DEC_VECTOR, crc, want);
		return 0;
	}
	printf("c2fxSeamTest: %s, %u frames, PCM CRC %08" PRIx32 "\n", DEC_VECTOR, frames, crc);
	return 1;
}

// Encode the speech file as the pin's list does: drop the first frame returned, flush with one zero block
static int seam_encode(void)
{
	static int16_t pcm[MAX_FRAMES * C2FX_FRAME_LEN];
	char path[512];
	unsigned frames;
	uint32_t want;
	c2fx_enc_t enc;
	uint8_t bits[C2FX_BITS_BYTES];
	int16_t zero[C2FX_FRAME_LEN] = { 0 };

	if (!expected("expected_enc_crc.txt", ENC_PCM, &frames, &want))
		return 0;
	snprintf(path, sizeof path, "%s/tests/data/voice/%s", SEAM_DIR, ENC_PCM);
	if (read_all(path, pcm, sizeof pcm) != (long)frames * C2FX_FRAME_LEN * 2) {
		fprintf(stderr, "c2fxSeamTest: %s is not %u blocks\n", path, frames);
		return 0;
	}
	c2fx_enc_init(&enc);
	uint32_t crc = UINT32_MAX;
	for (unsigned i = 0; i <= frames; i++) {
		c2fx_encode(&enc, i < frames ? &pcm[i * C2FX_FRAME_LEN] : zero, bits, &scratch);
		if (i != 0)
			crc = crc32_bytes(crc, bits, sizeof bits);
	}
	crc = ~crc;
	if (crc != want) {
		fprintf(stderr, "c2fxSeamTest: %s frame CRC %08" PRIx32 ", expected %08" PRIx32 "\n", ENC_PCM, crc, want);
		return 0;
	}
	printf("c2fxSeamTest: %s, %u frames, encoded CRC %08" PRIx32 "\n", ENC_PCM, frames, crc);
	return 1;
}

int main(void)
{
	int ok = seam_decode();

	ok &= seam_encode();
	if (strcmp(c2fx_version(), C2FX_VERSION_STRING) != 0) {
		fprintf(stderr, "c2fxSeamTest: c2fx_version() %s, header %s\n", c2fx_version(), C2FX_VERSION_STRING);
		ok = 0;
	}
	return ok ? 0 : 1;
}

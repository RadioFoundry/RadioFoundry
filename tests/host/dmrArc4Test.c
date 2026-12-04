// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host tests for DMR ARC4 voice encryption (core/dmr/dmrArc4.c and its branch of the hook in core/dmr/dmrAes.c,
 * docs/spec/dmr-voice.md 5.2)
 *
 *   make -C tests/host run-arc4
 */

#include <stdio.h>
#include <string.h>
#include "dmr/dmrAes.h"
#include "dmr/dmrArc4.h"
#include "dmr/ambe/ambeFec.h"
#include "dmr/call/dmr_call.h"

static int failures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// The throwaway test key of the captured call (key ID 0x63), published with it
static const uint8_t KEY[DMR_ARC4_KEY_BYTES] = { 0xB4, 0x39, 0x02, 0xF7, 0x06 };
#define CAP_MI		0xC0DCFFAFu
#define CAP_KEY_ID	0x63

// A plain RC4 for reference, checked against RFC 6229 (the 40-bit key 0x0102030405, keystream octets 0-15 and
// 256-271, the first ones past the skip); the firmware's keystream is then checked against it under key || MI
static void rc4_ref(const uint8_t *k, unsigned klen, uint8_t *out, unsigned n)
{
	uint8_t s[256];
	unsigned i, j = 0;

	for (i = 0; i < 256; i++)
		s[i] = (uint8_t)i;
	for (i = 0; i < 256; i++) {
		uint8_t t = s[i];

		j = (j + t + k[i % klen]) & 255u;
		s[i] = s[j];
		s[j] = t;
	}
	i = j = 0;
	for (unsigned m = 0; m < n; m++) {
		i = (i + 1) & 255u;
		uint8_t t = s[i];

		j = (j + t) & 255u;
		s[i] = s[j];
		s[j] = t;
		out[m] = s[(uint8_t)(s[i] + s[j])];
	}
}

static void test_rc4(void)
{
	static const uint8_t at0[16] = { 0xb2, 0x39, 0x63, 0x05, 0xf0, 0x3d, 0xc0, 0x27, 0xcc, 0xc3, 0x52, 0x4a, 0x0a,
					 0x11, 0x18, 0xa8 };
	static const uint8_t at256[16] = { 0x1c, 0xfc, 0xf6, 0x2b, 0x03, 0xed, 0xdb, 0x64, 0x1d, 0x77, 0xdf, 0xcf,
					   0x7f, 0x8d, 0x8c, 0x93 };
	static const uint8_t k[5] = { 1, 2, 3, 4, 5 };
	uint8_t out[272];

	rc4_ref(k, sizeof k, out, sizeof out);
	CHECK(memcmp(out, at0, 16) == 0, "RFC 6229 octets 0-15");
	CHECK(memcmp(&out[256], at256, 16) == 0, "RFC 6229 octets 256-271");

	// The firmware's keystream for burst B of a superframe: octets 256 + 21 .. 256 + 41 of RC4 under key || MI
	uint8_t s[256], ks[DMR_ARC4_BURST_KS_BYTES], want[256 + 42];
	static const uint8_t km[9] = { 0xB4, 0x39, 0x02, 0xF7, 0x06, 0xC0, 0xDC, 0xFF, 0xAF };

	rc4_ref(km, sizeof km, want, sizeof want);
	memset(s, 0x5A, sizeof s);
	dmrArc4BurstKeystream(s, KEY, CAP_MI, 1, ks);
	CHECK(memcmp(ks, &want[256 + 21], sizeof ks) == 0, "burst B keystream");
	unsigned nonzero = 0;

	for (unsigned i = 0; i < sizeof s; i++)
		nonzero += s[i] != 0;
	CHECK(nonzero == 0, "RC4 state wiped");
}

// The MI of each superframe of the captured call: the PI header's, then the ones the decrypted voice confirmed
static void test_mi(void)
{
	static const uint32_t want[] = { 0xC0DCFFAF, 0xCFD4920C, 0x0C11F14A, 0x278BA396, 0xF5BFB5A5, 0xDFAEE341,
					 0xAEFEA115, 0x930D3DA6, 0x6E77AC7E, 0x0DDD33AF, 0x3263F086, 0xE56EB67E,
					 0xA6AFA574, 0xDC759A40 };
	uint32_t w = want[0];

	for (unsigned i = 1; i < sizeof(want) / sizeof(want[0]); i++) {
		w = dmrArc4MiNext(w);
		CHECK(w == want[i], "MI of superframe %u: %08X", i, (unsigned)w);
	}
	CHECK(dmrArc4Mi(CAP_MI, 13) == want[13], "MI of superframe 13 at once");
	CHECK(dmrArc4Mi(CAP_MI, 0) == CAP_MI, "superframe 0 is the PI header's");
}

// A captured ARC4 call of our own from a radio of another make (key ID 0x63, the key above), its first three
// superframes, a burst a row: each frame's 49 parameter bits as received (after the FEC decode, bit 0 most
// significant) and as they decrypt. The first burst is the sender's key-up (silence it held before the call); the
// rest is speech. Superframe 1's MI is the one the PI header's predicts: the late-entry field the sender sent in
// superframe 0 named another (spec 5.2)
static const struct {
	uint64_t ct, pt;
} CAP[18][3] = {
	{ { 0x0CB4C36D8A6B3ULL, 0x0000000000001ULL }, { 0x08BAC095BFA06ULL, 0x0000000000000ULL }, { 0x1783A98BB1BAEULL, 0x0000000000000ULL } },
	{ { 0x159A0958CE24FULL, 0x0592C78D3E164ULL }, { 0x06C3F41B5F119ULL, 0x0BEAABA31B818ULL }, { 0x1273793645F03ULL, 0x167555AAC2EFAULL } },
	{ { 0x10261E70E6D8BULL, 0x1F02CC59288FCULL }, { 0x1D571A8B3DA14ULL, 0x1F02CC0529926ULL }, { 0x091E26AB1DBD6ULL, 0x1F035845288CAULL } },
	{ { 0x021872F3C1713ULL, 0x1F035847E08DBULL }, { 0x14430F299254FULL, 0x1F035845288CAULL }, { 0x135F0FCF9536FULL, 0x1F03590B01812ULL } },
	{ { 0x0407A0C088858ULL, 0x1F03590B0981EULL }, { 0x06ABE2BA81A9DULL, 0x1F03590B09810ULL }, { 0x0B83EB3643977ULL, 0x1F0359030980DULL } },
	{ { 0x07B2F95FD3243ULL, 0x1F035859008D7ULL }, { 0x06594250D5831ULL, 0x1F03581900919ULL }, { 0x19899C934F3EDULL, 0x1F03590B0093AULL } },
	{ { 0x022D860B90A20ULL, 0x1F03590B00933ULL }, { 0x04CFD89522CC8ULL, 0x1F03704B008DEULL }, { 0x108232F880152ULL, 0x1F035869008FCULL } },
	{ { 0x02ADB84BE7B63ULL, 0x1F035869008DAULL }, { 0x1B15BD6A7CBDFULL, 0x1F029D186893BULL }, { 0x073DBABD80C55ULL, 0x1F029D0B00831ULL } },
	{ { 0x109792C4E4FC8ULL, 0x1F035845288CCULL }, { 0x12B4CB6FBB9C8ULL, 0x1F03590520801ULL }, { 0x15C47C151EEF1ULL, 0x1F035847288D9ULL } },
	{ { 0x1D50274F16866ULL, 0x1F02CC47288F9ULL }, { 0x094BCE1EAEE16ULL, 0x1F02CD0528977ULL }, { 0x012E8E0B22E77ULL, 0x1F03590528912ULL } },
	{ { 0x1F4CEA8AD5CA5ULL, 0x1F0358052880DULL }, { 0x1032F24DF92FDULL, 0x1F03580B28816ULL }, { 0x1A5AE507BCC97ULL, 0x1F03590B2881FULL } },
	{ { 0x1374F0F045CE1ULL, 0x1F03590B28817ULL }, { 0x1B592DDD295EEULL, 0x1F0358052880FULL }, { 0x0C3F76C3FACF5ULL, 0x1F03710728914ULL } },
	{ { 0x10EA6DE155AD4ULL, 0x1F0371052891DULL }, { 0x076234AE9E09DULL, 0x1F03B846698F2ULL }, { 0x0480964D41DE9ULL, 0x1F02DA1841833ULL } },
	{ { 0x0A16FCE8F36BEULL, 0x0B4180BA45ACDULL }, { 0x1D00C144F55D5ULL, 0x1543D2250A53DULL }, { 0x0993ACDB43D46ULL, 0x1903936BF8E62ULL } },
	{ { 0x0F1D054090191ULL, 0x16E5803352C67ULL }, { 0x08BB7E770C75CULL, 0x1683804A29A5FULL }, { 0x10B5040FF6506ULL, 0x1684927495974ULL } },
	{ { 0x111381B3A79C1ULL, 0x168799142C9F7ULL }, { 0x00EC15090CF04ULL, 0x1685850A09BE8ULL }, { 0x1A3F6B29C9A0CULL, 0x1683C1C945D21ULL } },
	{ { 0x175AAD5049499ULL, 0x16A38F53C8F0DULL }, { 0x115DED8D3C046ULL, 0x1883CA5B0304EULL }, { 0x08CC2215F337CULL, 0x1883CB8B6422AULL } },
	{ { 0x00C1014E31073ULL, 0x1885636B9444FULL }, { 0x1BC02E30BE625ULL, 0x1883C17800674ULL }, { 0x08D3615E3F863ULL, 0x18A3CA49304A1ULL } },
};

static void bits_of(uint64_t v, uint8_t bits[AMBE_PARAM_BITS])
{
	for (int i = 0; i < AMBE_PARAM_BITS; i++)
		bits[i] = (uint8_t)((v >> (AMBE_PARAM_BITS - 1 - i)) & 1u);
}

static uint64_t frame_bits(const uint8_t *frame)
{
	uint8_t bits[AMBE_PARAM_BITS];
	uint64_t v = 0;

	ambeFecDecode(frame, bits, NULL);
	for (int i = 0; i < AMBE_PARAM_BITS; i++)
		v = (v << 1) | bits[i];
	return v;
}

static void cap_burst(unsigned n, uint8_t v[27])
{
	for (int f = 0; f < 3; f++) {
		uint8_t bits[AMBE_PARAM_BITS];

		bits_of(CAP[n][f].ct, bits);
		ambeFecEncode(bits, &v[f * 9]);
	}
}

static void test_capture(void)
{
	dmrAesState_t st;
	uint8_t key[DMR_AES_KEY_BYTES] = { 0 };

	memcpy(key, KEY, sizeof KEY);
	dmrAesStateInit(&st);
	CHECK(dmrAesSetKey(&st, 0, DMR_ARC4_ALG, CAP_KEY_ID, key), "set key");
	CHECK(dmrAesFindKey(&st, DMR_ARC4_ALG, CAP_KEY_ID) == 0, "find key");
	CHECK(dmrAesFindKey(&st, DMR_AES_ALG_AES256, CAP_KEY_ID) == -1, "an AES call doesn't use the ARC4 key");

	// In order, then each burst on a fresh state (a late entry: the MI stepped from the PI header's)
	for (int pass = 0; pass < 2; pass++) {
		for (unsigned n = 0; n < 18; n++) {
			uint8_t v[27];
			struct dmr_crypt_pos pos = { .alg = DMR_ARC4_ALG, .key_id = CAP_KEY_ID, .mi = CAP_MI,
						     .superframe = n / 6, .voice_index = (uint8_t)(n % 6) };

			if (pass) {
				dmrAesStateInit(&st);
				dmrAesSetKey(&st, 0, DMR_ARC4_ALG, CAP_KEY_ID, key);
			}
			cap_burst(n, v);
			CHECK(dmrAesCallHook(v, &pos, false, &st), "hook");
			for (int f = 0; f < 3; f++) {
				uint64_t b = frame_bits(&v[f * 9]);

				CHECK(b == CAP[n][f].pt, "pass %d burst %u frame %d: %013llX", pass, n, f,
				      (unsigned long long)b);
			}
		}
	}

	// A wrong key or a wrong MI: not the speech
	for (int wrong = 0; wrong < 2; wrong++) {
		uint8_t v[27];
		struct dmr_crypt_pos pos = { .alg = DMR_ARC4_ALG, .key_id = CAP_KEY_ID, .mi = CAP_MI ^ (wrong ? 1u : 0u),
					     .superframe = 1, .voice_index = 0 };

		key[4] ^= (uint8_t)!wrong;
		dmrAesSetKey(&st, 0, DMR_ARC4_ALG, CAP_KEY_ID, key);
		key[4] ^= (uint8_t)!wrong;
		cap_burst(6, v);
		dmrAesCallHook(v, &pos, false, &st);
		CHECK(frame_bits(v) != CAP[6][0].pt, "wrong %s decrypts", wrong ? "MI" : "key");
	}

	// Only the first 5 octets are the key
	uint8_t longer[DMR_AES_KEY_BYTES], v[27];
	struct dmr_crypt_pos pos = { .alg = DMR_ARC4_ALG, .key_id = CAP_KEY_ID, .mi = CAP_MI, .superframe = 0,
				     .voice_index = 1 };

	memset(longer, 0xA5, sizeof longer);
	memcpy(longer, KEY, sizeof KEY);
	dmrAesSetKey(&st, 0, DMR_ARC4_ALG, CAP_KEY_ID, longer);
	cap_burst(1, v);
	dmrAesCallHook(v, &pos, false, &st);
	CHECK(frame_bits(v) == CAP[1][0].pt, "key octets past the fifth are ignored");
	CHECK(st.keys[0].key[DMR_ARC4_KEY_BYTES] == 0, "nothing past the fifth octet kept");
}

// TX then RX, ARC4 and AES in turn on one state: each keystream round-trips, and an ARC4 superframe's late-entry
// field names the next superframe's MI
static void test_roundtrip(void)
{
	static dmrAesSeq_t tx_seq;
	dmrAesState_t st;
	uint8_t key[DMR_AES_KEY_BYTES] = { 0 }, aes[DMR_AES_KEY_BYTES];

	memcpy(key, KEY, sizeof KEY);
	for (int i = 0; i < DMR_AES_KEY_BYTES; i++)
		aes[i] = (uint8_t)(i * 37 + 11);
	dmrAesStateInit(&st);
	dmrAesSeqInit(&tx_seq);
	tx_seq.tx_mi = CAP_MI;
	tx_seq.left = DMR_AES_SF_MAX;
	st.seq = &tx_seq;
	for (unsigned sf = 0; sf < 4; sf++) {
		bool arc4 = sf % 2 == 0;
		uint32_t word[3] = { 0, 0, 0 };

		dmrAesSetKey(&st, 0, arc4 ? DMR_ARC4_ALG : DMR_AES_ALG_AES256, 1, arc4 ? key : aes);
		for (uint8_t i = 0; i < 6; i++) {
			uint8_t clear[27], v[27];
			struct dmr_crypt_pos pos = { .alg = arc4 ? DMR_ARC4_ALG : DMR_AES_ALG_AES256, .key_id = 1,
						     .mi = CAP_MI, .superframe = sf, .voice_index = i };

			for (int f = 0; f < 3; f++) {
				uint8_t bits[AMBE_PARAM_BITS];

				for (int k = 0; k < AMBE_PARAM_BITS; k++)
					bits[k] = (uint8_t)(((k * 5 + f * 3 + i) >> 1) & 1);
				ambeFecEncode(bits, &clear[f * 9]);
			}
			memcpy(v, clear, 27);
			CHECK(dmrAesCallHook(v, &pos, true, &st), "TX hook");
			CHECK(memcmp(v, clear, 27) != 0, "TX changes the burst");
			// The late-entry field: a nibble of each frame's 24-bit Golay word a burst, most significant first
			for (int f = 0; f < 3; f++) {
				const uint8_t *frame = &v[f * 9];
				unsigned nibble = ((frame[8] & 1) << 3) | ((frame[8] & 16) >> 2) | ((frame[7] & 1) << 1) |
						  ((frame[7] & 16) >> 4);

				word[f] |= (uint32_t)nibble << (4 * (5 - i));
			}
			dmrAesCallHook(v, &pos, false, &st);
			for (int j = 0; j < 27; j++) {
				unsigned mask = j % 9 >= 7 ? 0xee : 0xff;

				CHECK(((v[j] ^ clear[j]) & mask) == 0, "round trip superframe %u burst %u byte %d", sf, i, j);
			}
		}
		if (arc4) {
			// The data bits of the three words: the MI's 32 bits, then its 4-bit CRC
			uint32_t mi = ((word[0] >> 12) << 20) | ((word[1] >> 12) << 8) | ((word[2] >> 12) >> 4);

			CHECK(mi == dmrArc4Mi(CAP_MI, sf + 1), "late entry of superframe %u: %08X", sf, (unsigned)mi);
		}
	}
}

int main(void)
{
	test_rc4();
	test_mi();
	test_capture();
	test_roundtrip();
	if (failures)
		printf("dmrArc4Test: %d FAILED\n", failures);
	else
		printf("dmrArc4Test: all passed\n");
	return failures ? 1 : 0;
}

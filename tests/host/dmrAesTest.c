// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host tests for DMR AES-256 voice encryption (core/dmr/dmrAes.c, docs/spec/dmr-voice.md 5.1)
 *
 *   make -C tests/host run-aes
 */

#include <stdio.h>
#include <string.h>
#include "dmr/dmrAes.h"
#include "dmr/dmrPrivacy.h"
#include "dmr/ambe/ambeFec.h"
#include "dmr/call/dmr_call.h"

static int failures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void hex(const char *s, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		unsigned v;

		sscanf(&s[2 * i], "%2x", &v);
		out[i] = (uint8_t)v;
	}
}

// FIPS-197 Appendix C.3
static void test_fips197(void)
{
	uint8_t key[32], pt[16], ct[16], want[16];
	aes256_ctx_t ctx;

	hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", key, 32);
	hex("00112233445566778899aabbccddeeff", pt, 16);
	hex("8ea2b7ca516745bfeafc49904b496089", want, 16);
	aes256Init(&ctx, key);
	aes256Encrypt(&ctx, pt, ct);
	CHECK(memcmp(ct, want, 16) == 0, "FIPS-197 C.3");
}

// FIPS-197 Appendix C.1
static void test_fips197_128(void)
{
	uint8_t key[16], pt[16], ct[16], want[16];
	aes256_ctx_t ctx;

	hex("000102030405060708090a0b0c0d0e0f", key, 16);
	hex("00112233445566778899aabbccddeeff", pt, 16);
	hex("69c4e0d86a7b0430d8cdb78070b4c55a", want, 16);
	aes128Init(&ctx, key);
	aes256Encrypt(&ctx, pt, ct);
	CHECK(memcmp(ct, want, 16) == 0, "FIPS-197 C.1");
	// The same context for AES-256 again: the round count follows the key
	uint8_t k256[32];

	hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", k256, 32);
	hex("8ea2b7ca516745bfeafc49904b496089", want, 16);
	aes256Init(&ctx, k256);
	aes256Encrypt(&ctx, pt, ct);
	CHECK(memcmp(ct, want, 16) == 0, "FIPS-197 C.3 after C.1");
}

// The MI words a reference decoder printed for the PI header MI CD6554E0, measured on air
static void test_mi(void)
{
	static const uint32_t want[] = { 0xCD6554E0, 0x7B451C0A, 0x899C283D, 0x2190A622, 0x82D6E6E1, 0x170A8391,
					 0x91B0B11F, 0x19F0BC4D };
	uint32_t w = want[0];

	for (unsigned i = 1; i < sizeof(want) / sizeof(want[0]); i++) {
		w = dmrAesMiNext(w);
		CHECK(w == want[i], "MI word %u: %08X", i, (unsigned)w);
	}

	uint8_t iv[16], ivw[16];

	dmrAesIv(0xCD6554E0, 2, iv);
	hex("899C283D2190A62282D6E6E1170A8391", ivw, 16);
	CHECK(memcmp(iv, ivw, 16) == 0, "IV of superframe 2");
	// A second black-box decoder trace: the PI header's 32-bit MI expanded to the AES-256 IV.
	dmrAesIv(0x185BEE71, 0, iv);
	hex("185BEE71F2583A20C39B97538A68A1F8", ivw, 16);
	CHECK(memcmp(iv, ivw, 16) == 0, "short ALG sender's IV");
}

// A captured AES-256 test call of our own (key ID 1, a throwaway test key we set, MI CD6554E0), the talker silent: 28
// voice bursts as received after the PI header (A of superframe 0 first), as other radios send it. Every frame from
// burst C on decrypts to a near-silence codeword (its first 5 bits set; about 1 in 32 by chance); the first two bursts
// are the sender's key-up frames. FNV1A is over all 84 decrypted frames (7 bytes each, the 49 bits right-aligned, LSB first),
// computed by an independent implementation whose output matched a reference decoder's bit for bit
static const char *BCAP1[] = {
	"9d1c20fffa9a8ab79ef8a066ac9a92cff7fc7fab6034708c9c9a16",
	"d26745b66d73513747bb8173b07990637428a30bf6d707baafc903",
	"d7527c532b57b58e1ab1860a361505fca4d7ec16d8aaad1018c3ca",
	"bb95d062bb0995084e9b2fb2f34f90f5fb3823eaafef190e164f1f",
	"33efd973ce00372cccfb37470609b1825d8b2abde6409e1a65a180",
	"84402cb2d6e174fc88b16949fee6f548ec437b66966e417dd98469",
	"09f9f50ada22820e272d23e18377c380a41371aee41b80534d7da6",
	"2843f7ea241634346dcd3a15f0e0466c818cf9ddbf733b7f9fb6f5",
	"0792f2e48768acd84d772df53d22b2e8e041092d39dc92b7db3b6e",
	"23be01b327bbaaffab3d7536e6726b9531404de17df0592c44411e",
	"63473631d54e4d6d1370a737d20165c34cb41750f7ad253afe83a0",
	"fdcd2882ad5f4ee438ae1243c5da5092aa9e2964052ba97043a637",
	"4f02859ec919c9cb8a9521612e6631e8cc407bc9e2170f753acfa0",
	"58278c1dea7f7936a6caff26c867af5ea1edb6dc95c8fe981f432a",
	"d8b18f56aedfeb1ce99287b0cf0ef57fc7fa38fd086c10ef452ac8",
	"3b99cc29763500feef8f7d91760f6dfe077eb1aa2ca67c2bbd5ec5",
	"d641b0166e421d4d24fa382d144bf8b5bb239237f4b828da716b0d",
	"c0574edc2ee469c9ce1d346b3ec6c94b05bfcbdc0db62448063a30",
	"b6b15c207f675f062143d52918cf7c9ba356df6cbf42abae6d0f53",
	"422797af149e4dade2e818a0033525bbc1113529994e5240f696e4",
	"fdbad48e9a2011bcb55a27be4cfd1f6e63900084a6b78f486b79fa",
	"7c0d1bb7b9b42d1090603fc309ada2a02e68b6d8a163773ebefc93",
	"d4ec187961486686e45c3fc10ebcef2cdbb07f1b056701c49720c0",
	"c0c802ef630dd009c82cd3460fd8a31b3678414e01d764df457584",
	"c5433bde55b3fe3e688535422ee9acc729873130d8fc617b21fe23",
	"dcf11f45c0170c79180b455185b6822e64439c4c444b2cff29588c",
	"32b24532706f2d8aa607a8bbb55ecbe6fb2042f8f705b47dedc577",
	"d0493fb05e5b5393f940af88fbaf1368356aa4d4ab204dd85de052"
};
static const char *KEY_A = "15168A8DF27104730488F2BB1E351641F2E1BEC86901EBCB6E01778B64301E2D";
#define FNV1A	0xBB8C46718CBBEF0DULL

static uint64_t frame_bits(const uint8_t *frame)
{
	uint8_t bits[AMBE_PARAM_BITS];
	uint64_t v = 0;

	ambeFecDecode(frame, bits, NULL);
	for (int i = 0; i < AMBE_PARAM_BITS; i++)
		v = (v << 1) | bits[i];
	return v;
}

static void test_capture(void)
{
	dmrAesState_t st;
	uint8_t key[32];
	unsigned silent = 0;
	uint64_t fnv = 0xcbf29ce484222325ULL;

	hex(KEY_A, key, 32);
	dmrAesStateInit(&st);
	CHECK(!dmrAesHasKeys(&st), "empty keyring");
	CHECK(!dmrAesSetKey(&st, DMR_AES_KEY_SLOTS, DMR_AES_ALG_AES256, 1, key), "bad slot");
	CHECK(!dmrAesSetKey(&st, 0, 0x23, 1, key), "bad algorithm");
	CHECK(dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 1, key), "set key");
	CHECK(dmrAesHasKeys(&st) && dmrAesFindKey(&st, DMR_AES_ALG_AES256, 1) == 0, "find key");
	CHECK(dmrAesFindKey(&st, DMR_AES_ALG_AES256, 2) == -1, "other key ID");

	for (unsigned n = 0; n < sizeof(BCAP1) / sizeof(BCAP1[0]); n++) {
		uint8_t v[27];
		struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES256, .key_id = 1, .mi = 0xCD6554E0,
					     .superframe = n / 6, .voice_index = (uint8_t)(n % 6) };

		hex(BCAP1[n], v, 27);
		CHECK(dmrAesCallHook(v, &pos, false, &st), "hook");
		// Some senders put the short ALG value in the PI header. It must select the same provisioned AES key
		// and produce the captured plaintext, without accepting arbitrary algorithms or another key ID.
		uint8_t short_alg[27];
		hex(BCAP1[n], short_alg, 27);
		pos.alg = 0x05;
		CHECK(dmrAesCallHook(short_alg, &pos, false, &st), "short ALG RX hook");
		CHECK(memcmp(v, short_alg, sizeof v) == 0, "short ALG plaintext burst %u", n);
		pos.key_id = 2;
		CHECK(!dmrAesCallHook(short_alg, &pos, false, &st), "short ALG wrong key ID");
		pos.key_id = 1;
		pos.alg = 0x45;
		CHECK(!dmrAesCallHook(short_alg, &pos, false, &st), "unrecognized ALG is not an alias");
		for (int f = 0; f < 3; f++) {
			uint64_t b = frame_bits(&v[f * 9]);

			bool quiet = (b >> 44) == 0x1F;

			CHECK(n < 2 || quiet, "burst %u frame %d: %014llX", n, f, (unsigned long long)b);
			silent += quiet;
			for (int i = 0; i < 7; i++)
				fnv = (fnv ^ ((b >> (8 * i)) & 0xFF)) * 0x100000001b3ULL;
		}
	}
	CHECK(silent == 79, "silent frames %u", silent);
	CHECK(fnv == FNV1A, "decrypted frames %016llX", (unsigned long long)fnv);

	// A wrong key: no silence
	key[0] ^= 1;
	dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 1, key);
	key[0] ^= 1;
	silent = 0;
	for (unsigned n = 0; n < sizeof(BCAP1) / sizeof(BCAP1[0]); n++) {
		uint8_t w[27];
		struct dmr_crypt_pos p = { .alg = DMR_AES_ALG_AES256, .key_id = 1, .mi = 0xCD6554E0, .superframe = n / 6,
					   .voice_index = (uint8_t)(n % 6) };

		hex(BCAP1[n], w, 27);
		dmrAesCallHook(w, &p, false, &st);
		for (int f = 0; f < 3; f++)
			silent += (frame_bits(&w[f * 9]) >> 44) == 0x1F;
	}
	CHECK(silent < 10, "wrong key: %u silent frames", silent);

	// No key for that key ID: not played
	uint8_t v[27];
	struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES256, .key_id = 7, .mi = 1, .superframe = 0 };

	hex(BCAP1[0], v, 27);
	CHECK(!dmrAesCallHook(v, &pos, false, &st), "unknown key ID");
	CHECK(dmrAesSetKey(&st, 0, 0, 0, NULL) && !dmrAesHasKeys(&st), "clear key");
}

// An over in progress on a sequence, for the hook's TX side: MI mi, every position up to DMR_AES_SF_MAX reserved
static dmrAesSeq_t tx_seq;

static void tx_over(dmrAesState_t *st, uint32_t mi)
{
	dmrAesSeqInit(&tx_seq);
	tx_seq.tx_mi = mi;
	tx_seq.left = DMR_AES_SF_MAX;
	st->seq = &tx_seq;
}

// TX then RX: the keystream round-trips through the FEC encode
static void test_roundtrip(void)
{
	dmrAesState_t st;
	uint8_t key[32];

	hex(KEY_A, key, 32);
	dmrAesStateInit(&st);
	dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 1, key);
	tx_over(&st, 0x12345678);
	uint8_t untouched[27] = { 0 }, wrong_alg[27] = { 0 };
	struct dmr_crypt_pos short_tx = { .alg = 0x05, .key_id = 1, .mi = 0x12345678 };
	CHECK(!dmrAesCallHook(wrong_alg, &short_tx, true, &st), "short ALG is RX only");
	CHECK(memcmp(wrong_alg, untouched, sizeof wrong_alg) == 0, "unsupported TX leaves voice intact");
	for (uint8_t i = 0; i < 6; i++) {
		uint8_t clear[27], v[27];
		struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES256, .key_id = 1, .mi = 0x12345678, .superframe = 3,
					     .voice_index = i };

		for (int f = 0; f < 3; f++) {
			uint8_t bits[AMBE_PARAM_BITS];

			for (int k = 0; k < AMBE_PARAM_BITS; k++)
				bits[k] = (uint8_t)(((k * 7 + f * 3 + i) >> 2) & 1);
			ambeFecEncode(bits, &clear[f * 9]);
		}
		memcpy(v, clear, 27);
		dmrAesCallHook(v, &pos, true, &st);
		CHECK(memcmp(v, clear, 27) != 0, "TX changes the burst");
		dmrAesCallHook(v, &pos, false, &st);
		// Embedded MI replaces four uncoded speech bits per frame.
		for (int j = 0; j < 27; j++) {
			unsigned mask = j % 9 >= 7 ? 0xee : 0xff;
			CHECK(((v[j] ^ clear[j]) & mask) == 0, "round trip burst %u byte %d", i, j);
		}
	}
}

// Flip code word bit n (0-23 C0, 24-46 C1) of frame f of a burst, on air
static void flip_seq(uint8_t v[27], int f, uint8_t n)
{
	uint8_t a = ambeAirBitOfSeq(n);

	v[f * 9 + (a >> 3)] ^= (uint8_t)(0x80u >> (a & 7));
}

// RX decrypt keeps what the channel did: a corrected frame reaches the voice layer with its bit errors (counted there,
// same voice), and a frame whose C0 failed stays as received, so it is counted bad and concealed, never re-encoded as
// a good frame of wrong voice
static void test_rx_errors(void)
{
	dmrAesState_t st;
	uint8_t key[32];
	uint8_t clear[27], v[27], rx[27];
	uint8_t want[3][AMBE_PARAM_BITS];
	struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES256, .key_id = 1, .mi = 0x12345678, .superframe = 1,
				     .voice_index = 2 };

	hex(KEY_A, key, 32);
	dmrAesStateInit(&st);
	dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 1, key);
	tx_over(&st, 0x12345678);
	for (int f = 0; f < 3; f++) {
		for (int k = 0; k < AMBE_PARAM_BITS; k++)
			want[f][k] = (uint8_t)(((k * 5 + f * 11) >> 1) & 1);
		ambeFecEncode(want[f], &clear[f * 9]);
	}
	memcpy(v, clear, 27);
	dmrAesCallHook(v, &pos, true, &st);
	memcpy(rx, v, 27);
	flip_seq(rx, 0, 3);	// frame 0: two C0 errors and one C1
	flip_seq(rx, 0, 17);
	flip_seq(rx, 0, 30);
	flip_seq(rx, 1, 1);	// frame 1: four C0 errors, uncorrectable
	flip_seq(rx, 1, 5);
	flip_seq(rx, 1, 9);
	flip_seq(rx, 1, 13);
	memcpy(v, rx, 27);
	dmrAesCallHook(v, &pos, false, &st);

	uint8_t bits[AMBE_PARAM_BITS];
	ambe_fec_result_t r;

	ambeFecDecode(&v[0], bits, &r);
	CHECK(!r.c0_failed && r.errors == 3, "corrected frame: 3 errors counted after decrypt (got %u)", r.errors);
	CHECK(memcmp(bits, want[0], 45) == 0, "corrected frame: the clear voice");	// 4 bits carry the MI
	CHECK(memcmp(&v[9], &rx[9], 9) == 0, "failed frame: left as received");
	ambeFecDecode(&v[9], bits, &r);
	CHECK(r.c0_failed, "failed frame: still fails downstream");
	ambeFecDecode(&v[18], bits, &r);
	CHECK(!r.c0_failed && r.errors == 0 && memcmp(bits, want[2], 45) == 0, "clean frame: clean clear voice");
}

// Twelve signaling bits per burst from two SDR recordings and superframe 1 of BCAP1.
static void test_tx_late_entry(void)
{
	static const struct {
		uint32_t mi, sf;
		uint16_t burst[6];
	} captures[] = {
		{ 0xDEA24DE5, 6, { 0xD2E, 0x1E9, 0x8CC, 0x302, 0x5BC, 0xB7A } },
		{ 0x9941001C, 4, { 0xB29, 0xC69, 0x373, 0xBFA, 0x37A, 0xFE9 } },
		{ 0xCD6554E0, 1, { 0x8C3, 0x92D, 0x983, 0xB36, 0xE42, 0x44C } },
	};
	dmrAesState_t st;
	uint8_t key[32];

	hex(KEY_A, key, 32);
	dmrAesStateInit(&st);
	dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 1, key);
	for (unsigned c = 0; c < sizeof(captures) / sizeof(captures[0]); c++) {
		struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES256, .key_id = 1, .mi = captures[c].mi,
					     .superframe = captures[c].sf };
		tx_over(&st, captures[c].mi);
		for (uint8_t i = 0; i < 6; i++) {
			pos.voice_index = i;
			for (unsigned pattern = 0; pattern < 2; pattern++) {
				uint8_t v[27];
				uint16_t signaling = 0;
				memset(v, pattern ? 0xff : 0, sizeof(v));
				CHECK(dmrAesCallHook(v, &pos, true, &st), "TX hook");
				for (int f = 0; f < 3; f++) {
					const uint8_t *frame = &v[f * 9];
					unsigned nibble = ((frame[8] & 1) << 3) | ((frame[8] & 16) >> 2) |
							  ((frame[7] & 1) << 1) | ((frame[7] & 16) >> 4);
					signaling = (uint16_t)((signaling << 4) | nibble);
				}
				CHECK(signaling == captures[c].burst[i], "late-entry call %u burst %u: %03X", c, i, signaling);
			}
		}
	}
}

// Our TX against the captured call: decrypted, then encrypted again by our TX path with the same key and MI, it
// reproduces the capture except for three signaling bits in its first burst (spec 5.1, open points)
static void test_tx_matches_capture(void)
{
	dmrAesState_t st;
	uint8_t key[32];
	unsigned same = 0, n_bursts = sizeof(BCAP1) / sizeof(BCAP1[0]);

	hex(KEY_A, key, 32);
	dmrAesStateInit(&st);
	dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 1, key);
	tx_over(&st, 0xCD6554E0);
	for (unsigned n = 0; n < n_bursts; n++) {
		uint8_t air[27], v[27];
		struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES256, .key_id = 1, .mi = 0xCD6554E0,
					     .superframe = n / 6, .voice_index = (uint8_t)(n % 6) };

		hex(BCAP1[n], air, 27);
		memcpy(v, air, 27);
		dmrAesCallHook(v, &pos, false, &st);
		dmrAesCallHook(v, &pos, true, &st);
		if (n == 0) {
			// The second and third frame nibbles in the capture are 7/5. The PI predicts 5/0.
			air[9 + 7] ^= 1;
			air[18 + 8] ^= 0x10;
			air[18 + 7] ^= 0x10;
		}
		same += memcmp(v, air, 27) == 0;
	}
	CHECK(same == n_bursts, "%u of %u bursts as captured", same, n_bursts);
}

// The TX key
static void test_tx_key(void)
{
	dmrAesState_t st;
	uint8_t key[32], alg = 0, key_id = 0;

	hex(KEY_A, key, 32);
	dmrAesStateInit(&st);
	CHECK(!dmrAesTxKey(&st, &alg, &key_id), "no TX key");
	CHECK(!dmrAesSetTx(&st, 0), "empty slot");
	CHECK(!dmrAesSetTx(&st, 1), "bad slot");
	dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 7, key);
	CHECK(dmrAesSetTx(&st, 0) && dmrAesTxKey(&st, &alg, &key_id) && alg == 0x25 && key_id == 7, "TX key");
	dmrAesSetKey(&st, 0, 0, 0, NULL);
	CHECK(!dmrAesTxKey(&st, &alg, &key_id), "TX key cleared with its slot");
	CHECK(dmrAesSetTx(&st, -1), "TX clear");
}

// One LFSR step, written out again: shift left, the new LSB the parity of state & 0x80200003
static uint32_t lfsr_step(uint32_t s)
{
	uint32_t t = s & 0x80200003u;

	t ^= t >> 16;
	t ^= t >> 8;
	t ^= t >> 4;
	t ^= t >> 2;
	t ^= t >> 1;
	return (s << 1) | (t & 1u);
}

// 32x32 matrices over GF(2), by columns: m[j] = M e_j
static uint32_t mat_vec(const uint32_t m[32], uint32_t v)
{
	uint32_t r = 0;

	for (int j = 0; j < 32; j++)
		if (v >> j & 1u)
			r ^= m[j];
	return r;
}

static void mat_mul(const uint32_t a[32], const uint32_t b[32], uint32_t out[32])
{
	uint32_t r[32];

	for (int j = 0; j < 32; j++)
		r[j] = mat_vec(a, b[j]);
	memcpy(out, r, sizeof(r));
}

static bool mat_pow_is_identity(const uint32_t m[32], uint64_t e)
{
	uint32_t r[32], b[32];

	for (int j = 0; j < 32; j++)
		r[j] = 1u << j;
	memcpy(b, m, sizeof(b));
	for (; e != 0; e >>= 1) {
		if (e & 1u)
			mat_mul(r, b, r);
		mat_mul(b, b, b);
	}
	for (int j = 0; j < 32; j++)
		if (r[j] != 1u << j)
			return false;
	return true;
}

// The sequence: its period is 2^32 - 1 (a nonzero word comes back only after every other), words and IVs agree,
// the seed is per radio, and positions are used only inside a saved reservation
static void test_mi_sequence(void)
{
	// The LFSR's period, from its step matrix: M^(2^32-1) = I and no M^((2^32-1)/p) is, p each prime factor. A word
	// is 32 steps, and gcd(32, 2^32-1) = 1, so the words have the same period
	uint32_t m[32];
	const uint64_t n = 0xFFFFFFFFull;
	static const uint32_t primes[] = { 3, 5, 17, 257, 65537 };

	for (int j = 0; j < 32; j++)
		m[j] = lfsr_step(1u << j);
	CHECK(mat_pow_is_identity(m, n), "period divides 2^32-1");
	for (unsigned k = 0; k < sizeof(primes) / sizeof(primes[0]); k++)
		CHECK(!mat_pow_is_identity(m, n / primes[k]), "period not (2^32-1)/%u", (unsigned)primes[k]);
	uint32_t s = 0xCD6554E0;

	for (int k = 0; k < 32; k++)
		s = lfsr_step(s);
	CHECK(s == dmrAesMiNext(0xCD6554E0), "a word is 32 steps");

	// Superframe sf's IV starts at word sf
	uint8_t iv[16];

	dmrAesIv(0x12345678, 37, iv);
	uint32_t w = ((uint32_t)iv[0] << 24) | ((uint32_t)iv[1] << 16) | ((uint32_t)iv[2] << 8) | iv[3];
	CHECK(w == dmrAesSeqAdvance(0x12345678, 37), "IV word 0");

	// Two radios, the same key, the same uptime at their first key-up: different starts (UID and own ID)
	uint8_t key[32];
	const uint32_t uid_a[3] = { 0x11111111, 0x22222222, 0x33333333 }, uid_b[3] = { 0x11111111, 0x22222222, 0x33333334 };

	hex(KEY_A, key, 32);
	uint32_t sa = dmrAesSeqSeed(key, uid_a, 2620001, 23456), sb = dmrAesSeqSeed(key, uid_b, 2620001, 23456);
	uint32_t sc = dmrAesSeqSeed(key, uid_a, 2620002, 23456), sd = dmrAesSeqSeed(key, uid_a, 2620001, 23457);

	CHECK(sa != 0 && sa != sb && sa != sc && sa != sd, "seeds %08X %08X %08X %08X", (unsigned)sa, (unsigned)sb,
	      (unsigned)sc, (unsigned)sd);
	CHECK(sa == dmrAesSeqSeed(key, uid_a, 2620001, 23456), "seed is a function of its inputs");

	// No position, no reservation: no MI. A reservation asked for and saved: the overs walk the sequence
	dmrAesState_t st;
	dmrAesSeq_t q;

	dmrAesStateInit(&st);
	dmrAesSeqInit(&q);
	st.seq = &q;
	dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 1, key);
	dmrAesSetTx(&st, 0);
	CHECK(dmrAesNewMi(1000, &st) == 0, "no position");
	CHECK(dmrAesSeqReserve(&q) == 0, "nothing to reserve from");
	q.next = sa;
	CHECK(dmrAesNewMi(1000, &st) == 0, "no reservation");
	dmrAesSeqSettle(&q);
	uint32_t r = dmrAesSeqReserve(&q);

	CHECK(r == dmrAesSeqAdvance(sa, DMR_AES_SEQ_RESERVE) && dmrAesSeqReserve(&q) == 0, "reservation");
	CHECK(dmrAesNewMi(1000, &st) == 0, "reservation not saved yet");
	dmrAesSeqSettle(&q);
	dmrAesSeqReserved(&q, r + 1);
	CHECK(q.left == 0 && q.end == 0, "another value saved: not this reservation");
	dmrAesSeqReserved(&q, r);
	CHECK(q.left == DMR_AES_SEQ_RESERVE && q.end == r, "reserved");

	// Over 1: three superframes, the third cut short after burst B
	uint32_t mi1 = dmrAesNewMi(1000, &st);
	uint8_t v[27] = { 0 };
	struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES256, .key_id = 1, .mi = mi1 };

	CHECK(mi1 == sa, "the first over starts at the seed");
	for (unsigned b = 0; b < 14; b++) {
		pos.superframe = b / 6;
		pos.voice_index = (uint8_t)(b % 6);
		CHECK(dmrAesCallHook(v, &pos, true, &st), "TX burst %u", b);
	}
	// Another MI, or a superframe past the bound: refused, never encrypted under it
	pos.mi = mi1 + 1;
	CHECK(!dmrAesCallHook(v, &pos, true, &st), "TX under another MI");
	pos.mi = mi1;
	pos.superframe = DMR_AES_SF_MAX;
	CHECK(!dmrAesCallHook(v, &pos, true, &st), "TX past DMR_AES_SF_MAX");
	CHECK(!dmrAesCallHook(v, &pos, false, &st), "RX past DMR_AES_SF_MAX");
	uint32_t mi2 = dmrAesNewMi(2000, &st);

	CHECK(mi2 == dmrAesSeqAdvance(mi1, 3) && q.left == DMR_AES_SEQ_RESERVE - 3, "over 2 follows over 1");
	// Over 2's first IV is none over 1 used
	uint8_t iv2[16];

	dmrAesIv(mi2, 0, iv2);
	for (uint32_t sf = 0; sf < 3; sf++) {
		dmrAesIv(mi1, sf, iv);
		CHECK(memcmp(iv, iv2, 16) != 0, "over 2 reuses superframe %u's IV", (unsigned)sf);
	}
	// Over 2 is not sent (tx_begin refused): nothing used, over 3 has the same MI
	CHECK(dmrAesNewMi(3000, &st) == mi2, "an over never sent uses nothing");

	// A position past the reservation is refused mid-over; what was sent up to there counts
	q.left = 2;
	pos.mi = mi2;
	pos.superframe = 1;
	pos.voice_index = 0;
	CHECK(dmrAesCallHook(v, &pos, true, &st), "TX inside the reservation");
	pos.superframe = 2;
	CHECK(!dmrAesCallHook(v, &pos, true, &st), "TX past the reservation");
	CHECK(dmrAesNewMi(4000, &st) == 0 && q.left == 0 && q.next == dmrAesSeqAdvance(mi2, 2), "reservation used up");

	// A renewal made during an over: the positions that over used come off it
	dmrAesSeqInit(&q);
	q.next = sa;
	q.left = DMR_AES_SEQ_LOW - 1u;
	r = dmrAesSeqReserve(&q);
	CHECK(r == dmrAesSeqAdvance(sa, DMR_AES_SEQ_RESERVE), "renewal");
	mi1 = dmrAesNewMi(5000, &st);
	pos.mi = mi1;
	pos.superframe = 9;
	CHECK(dmrAesCallHook(v, &pos, true, &st), "TX while saving");
	dmrAesSeqSettle(&q);
	dmrAesSeqReserved(&q, r);
	CHECK(q.next == dmrAesSeqAdvance(sa, 10) && q.left == DMR_AES_SEQ_RESERVE - 10u, "renewal less what was used");

	// A restart: on from the saved reservation, nothing usable until the next one is saved
	dmrAesSeqStart(&q, r);
	CHECK(q.next == r && q.end == r && q.left == 0 && dmrAesNewMi(6000, &st) == 0, "restart");
	CHECK(dmrAesSeqReserve(&q) == dmrAesSeqAdvance(r, DMR_AES_SEQ_RESERVE), "restart reserves past the saved one");

	// The zero state never leaves zero: never a seed
	CHECK(dmrAesMiNext(0) == 0, "zero is fixed");

	// Clearing the keys wipes them and keeps the sequence
	dmrAesClearKeys(&st);
	CHECK(st.seq == &q && !dmrAesHasKeys(&st) && st.tx_slot == -1 && st.aes_slot == -1, "keys cleared");
	static const uint8_t zero[DMR_AES_KEY_BYTES];

	CHECK(memcmp(st.keys[0].key, zero, sizeof(zero)) == 0, "key wiped");
}

// A captured AES-128 test call of our own from a radio of another make (algorithm 0x24, key ID 0x62, a throwaway
// key published with it, MI F51D2701), its first three superframes: each frame's 49 parameter bits as received
// (after the FEC decode, bit 0 most significant) and as they decrypt. The scheme is 5.1's with a 16-octet key: the
// same IV words, OFB, skip and per-frame layout. The first burst is the sender's key-up
static const char *KEY_128 = "64EE897F9A16607DA56344041D0B716C";
static const struct {
	uint64_t ct, pt;
} CAP128[18][3] = {
	{ { 0x06B9F1E05918FULL, 0x0000000000002ULL }, { 0x173B2D6CAEE3FULL, 0x0000000000005ULL }, { 0x0A95D6EE44F4CULL, 0x0000000000000ULL } },
	{ { 0x0DA2840B58AC3ULL, 0x0CF349A151269ULL }, { 0x0CEB74E0AE1E7ULL, 0x1E5FBE0337CD0ULL }, { 0x076D5752AD507ULL, 0x094DAD0AF23C5ULL } },
	{ { 0x08CA8475DA9ABULL, 0x1F043AD0D585FULL }, { 0x0689F298067F7ULL, 0x1F0434D19485AULL }, { 0x173EBDB0EA362ULL, 0x1F0338D0D5850ULL } },
	{ { 0x1C42959921E71ULL, 0x1F0434D0D0858ULL }, { 0x1350C82285D8AULL, 0x1F043450D08D3ULL }, { 0x0951B60BC43BFULL, 0x0782FD1B1EC2BULL } },
	{ { 0x0107096575D25ULL, 0x1F0222D2318A6ULL }, { 0x08B15A810F05FULL, 0x1F0222D2088A5ULL }, { 0x18AA32AD6D2CEULL, 0x1F0222D2008AEULL } },
	{ { 0x0CB81FCC4D385ULL, 0x1F0222D23086DULL }, { 0x00C867FECBF43ULL, 0x1F0222D2088A2ULL }, { 0x0E64BF77BACA0ULL, 0x1F0222C988890ULL } },
	{ { 0x1043CBE09BEFBULL, 0x1F0222D208897ULL }, { 0x1A4C3C049929AULL, 0x1F02229200913ULL }, { 0x062393565C2F8ULL, 0x1F0222D000860ULL } },
	{ { 0x18063814B70EFULL, 0x1F0222D000860ULL }, { 0x10177A6EEDC23ULL, 0x1F0222C380873ULL }, { 0x0543D6C06B3B1ULL, 0x1F0222C380870ULL } },
	{ { 0x1A4176DB4AE5CULL, 0x1F0222C200876ULL }, { 0x08308605107BEULL, 0x1F0222E3808F8ULL }, { 0x0A042EFBEE0BEULL, 0x1F022293B091CULL } },
	{ { 0x134CF2476255AULL, 0x1F0222D380865ULL }, { 0x0A9746659AA26ULL, 0x1F0222D200871ULL }, { 0x1B65B82B0255FULL, 0x1F0222F2009F2ULL } },
	{ { 0x03DE3FA377EB3ULL, 0x1F0222F8099F5ULL }, { 0x02141E5990E91ULL, 0x1CE5E3425E47BULL }, { 0x189C5510AA994ULL, 0x1CE18F40D452AULL } },
	{ { 0x1942B35EF41DEULL, 0x1D0118E3C14DBULL }, { 0x061B5AA87289FULL, 0x1D033B0120E53ULL }, { 0x0D03B7E79CE43ULL, 0x1D014B4B8DF62ULL } },
	{ { 0x0605592BEBFB0ULL, 0x1D00BE7019E16ULL }, { 0x054FB9C1D07D3ULL, 0x1F06B496C883BULL }, { 0x0EB8A6CF9E9F1ULL, 0x1F05692BF1984ULL } },
	{ { 0x1B16998DB809BULL, 0x1F05692B0998EULL }, { 0x07CEDA6308917ULL, 0x1F044C950991FULL }, { 0x06A954E3EEF91ULL, 0x1F045ED50881EULL } },
	{ { 0x04A5358210761ULL, 0x1F045F39F0987ULL }, { 0x19B19A6B33899ULL, 0x1F025E990190AULL }, { 0x03D03CAFC2842ULL, 0x1F024C990190DULL } },
	{ { 0x1B052BB146180ULL, 0x1F047095C0910ULL }, { 0x0278B10A3933AULL, 0x1F02709BC1918ULL }, { 0x1E625ABEEAABAULL, 0x1F027095C190AULL } },
	{ { 0x1242501028E57ULL, 0x1F02709BC191BULL }, { 0x0EB4977843007ULL, 0x1F027099C190BULL }, { 0x0445C1483B7FCULL, 0x1F027135C198DULL } },
	{ { 0x0DBCE71D37864ULL, 0x1F031C99C190FULL }, { 0x1EDD26FA24C23ULL, 0x1F024C95C183EULL }, { 0x0953D1571C741ULL, 0x1F025499C182AULL } },
};

static void test_capture_aes128(void)
{
	dmrAesState_t st;
	uint8_t key[32] = { 0 };

	hex(KEY_128, key, 16);
	dmrAesStateInit(&st);
	CHECK(dmrAesKeyBytes(DMR_AES_ALG_AES128) == 16 && dmrAesKeyBytes(0x23) == 0, "key lengths");
	CHECK(dmrAesSetKey(&st, 0, DMR_AES_ALG_AES128, 0x62, key), "set key");
	CHECK(dmrAesFindKey(&st, DMR_AES_ALG_AES256, 0x62) == -1, "an AES-256 call doesn't use the AES-128 key");
	for (int pass = 0; pass < 2; pass++) {
		for (unsigned n = 0; n < 18; n++) {
			uint8_t v[27];
			struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES128, .key_id = 0x62, .mi = 0xF51D2701,
						     .superframe = n / 6, .voice_index = (uint8_t)(n % 6) };

			if (pass) {
				dmrAesStateInit(&st);
				dmrAesSetKey(&st, 0, DMR_AES_ALG_AES128, 0x62, key);
			}
			for (int f = 0; f < 3; f++) {
				uint8_t bits[AMBE_PARAM_BITS];

				for (int i = 0; i < AMBE_PARAM_BITS; i++)
					bits[i] = (uint8_t)((CAP128[n][f].ct >> (AMBE_PARAM_BITS - 1 - i)) & 1u);
				ambeFecEncode(bits, &v[f * 9]);
			}
			CHECK(dmrAesCallHook(v, &pos, false, &st), "hook");
			for (int f = 0; f < 3; f++) {
				uint64_t b = frame_bits(&v[f * 9]);

				CHECK(b == CAP128[n][f].pt, "AES-128 pass %d burst %u frame %d: %013llX", pass, n, f,
				      (unsigned long long)b);
			}
		}
	}
	// The same key as AES-256 (zero padded) is another cipher: not the speech
	uint8_t v[27];
	struct dmr_crypt_pos pos = { .alg = DMR_AES_ALG_AES256, .key_id = 0x62, .mi = 0xF51D2701, .superframe = 1 };

	dmrAesSetKey(&st, 0, DMR_AES_ALG_AES256, 0x62, key);
	for (int f = 0; f < 3; f++) {
		uint8_t bits[AMBE_PARAM_BITS];

		for (int i = 0; i < AMBE_PARAM_BITS; i++)
			bits[i] = (uint8_t)((CAP128[6][f].ct >> (AMBE_PARAM_BITS - 1 - i)) & 1u);
		ambeFecEncode(bits, &v[f * 9]);
	}
	dmrAesCallHook(v, &pos, false, &st);
	CHECK(frame_bits(v) != CAP128[6][0].pt, "AES-256 under the AES-128 key decrypts");
}

int main(void)
{
	test_fips197();
	test_fips197_128();
	test_capture_aes128();
	test_mi();
	test_capture();
	test_roundtrip();
	test_rx_errors();
	test_tx_matches_capture();
	test_tx_late_entry();
	test_tx_key();
	test_mi_sequence();
	if (failures)
		printf("dmrAesTest: %d FAILED\n", failures);
	else
		printf("dmrAesTest: all passed\n");
	return failures ? 1 : 0;
}

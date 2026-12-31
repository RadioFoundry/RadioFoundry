// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * DMR FEC from ETSI TS 102 361-1 annex B, see dmrFec.h. Written from the standard.
 */

#include <stddef.h>
#include <string.h>
#include "config.h"
#include "dmr/fec/dmrFec.h"

// --- Burst bit access ---

static inline int burstBit(const uint8_t *burst, int n)
{
	return (burst[n / 8] >> (7 - (n % 8))) & 1;
}

static inline void burstSetBit(uint8_t *burst, int n, int value)
{
	uint8_t m = (uint8_t)(0x80u >> (n % 8));

	if (value)
	{
		burst[n / 8] |= m;
	}
	else
	{
		burst[n / 8] &= (uint8_t)~m;
	}
}

// The 196 info bits sit either side of the 68 bits of slot type and sync
static inline int infoToBurstBit(int i)
{
	return (i < 98) ? i : (i + 68);
}

// --- Hamming codes ---
//
// Each code is given by the syndrome its data bits produce (the columns of the parity check matrix): bit 3 of a column
// is parity bit 0, bit 0 is parity bit 3. A parity bit's own column is the single bit for it.

// B.3.5 Hamming(15,11,3):
//   p0 = d0+d1+d2+d3+d5+d7+d8, p1 = d1+d2+d3+d4+d6+d8+d9, p2 = d2+d3+d4+d5+d7+d9+d10, p3 = d0+d1+d2+d4+d6+d7+d10
static const uint8_t H15113_COLUMNS[11] RFOUNDRY_CPU_DATA = { 0x9, 0xD, 0xF, 0xE, 0x7, 0xA, 0x5, 0xB, 0xC, 0x6, 0x3 };

// B.3.4 Hamming(13,9,3):
//   p0 = d0+d1+d3+d5+d6, p1 = d0+d1+d2+d4+d6+d7, p2 = d0+d1+d2+d3+d5+d7+d8, p3 = d0+d2+d4+d5+d8
static const uint8_t H1393_COLUMNS[9] RFOUNDRY_CPU_DATA = { 0xF, 0xE, 0x7, 0xA, 0x5, 0xB, 0xC, 0x6, 0x3 };

static uint16_t hammingEncode(uint16_t data, const uint8_t *columns, int dataBits)
{
	uint8_t parity = 0;

	for (int i = 0; i < dataBits; i++)
	{
		if ((data >> (dataBits - 1 - i)) & 1)
		{
			parity ^= columns[i];
		}
	}
	return (uint16_t)((data << 4) | parity);
}

// The codeword bit (0 = the first) a nonzero syndrome points to, or -1 when it matches no single bit
static int hammingErrorBit(uint8_t syndrome, const uint8_t *columns, int dataBits)
{
	for (int j = 0; j < 4; j++)
	{
		if (syndrome == (0x8 >> j))
		{
			return dataBits + j;
		}
	}
	for (int i = 0; i < dataBits; i++)
	{
		if (syndrome == columns[i])
		{
			return i;
		}
	}
	return -1;
}

static bool hammingCorrect(uint16_t *codeword, const uint8_t *columns, int dataBits)
{
	uint16_t cw = *codeword;
	uint8_t syndrome = (uint8_t)((hammingEncode(cw >> 4, columns, dataBits) ^ cw) & 0x0F);

	if (syndrome == 0)
	{
		return true;
	}
	int bit = hammingErrorBit(syndrome, columns, dataBits);

	if (bit < 0)
	{
		return false;
	}
	*codeword = cw ^ (uint16_t)(1u << (dataBits + 3 - bit));
	return true;
}

uint16_t dmrFecHamming15113Encode(uint16_t data)
{
	return hammingEncode(data & 0x7FF, H15113_COLUMNS, 11);
}

uint16_t dmrFecHamming1393Encode(uint16_t data)
{
	return hammingEncode(data & 0x1FF, H1393_COLUMNS, 9);
}

bool dmrFecHamming15113Correct(uint16_t *codeword)
{
	return hammingCorrect(codeword, H15113_COLUMNS, 11);
}

bool dmrFecHamming1393Correct(uint16_t *codeword)
{
	return hammingCorrect(codeword, H1393_COLUMNS, 9);
}

// --- BPTC(196,96) ---
//
// The code matrix is index 0 (reserved R(3)) and then 13 rows of 15: row r is indices 1 + 15r .. 15 + 15r. Rows 0-8
// carry 11 data bits and 4 Hamming(15,11,3) parity bits each; row 0's first three data bits are R(2..0), always 0.
// Rows 9-12 are the Hamming(13,9,3) parity of each of the 15 columns. Matrix index k goes out as info bit
// (k * 181) mod 196.

#define BPTC_BITS			196
#define BPTC_ROWS			13
#define BPTC_COLS			15
#define BPTC_DATA_ROWS		9

static inline int matrixIndex(int row, int col)
{
	return 1 + (row * BPTC_COLS) + col;
}

static inline int interleave(int k)
{
	return (k * 181) % BPTC_BITS;
}

// Payload bit n's place in the matrix: row 0 columns 3-10, then rows 1-8 columns 0-10
static int payloadToMatrix(int n)
{
	if (n < 8)
	{
		return matrixIndex(0, n + 3);
	}
	n -= 8;
	return matrixIndex(1 + (n / 11), n % 11);
}

static uint16_t getRow(const uint8_t *m, int row)
{
	uint16_t v = 0;

	for (int c = 0; c < BPTC_COLS; c++)
	{
		v = (uint16_t)((v << 1) | m[matrixIndex(row, c)]);
	}
	return v;
}

static void putRow(uint8_t *m, int row, uint16_t v)
{
	for (int c = 0; c < BPTC_COLS; c++)
	{
		m[matrixIndex(row, c)] = (v >> (BPTC_COLS - 1 - c)) & 1;
	}
}

static uint16_t getColumn(const uint8_t *m, int col)
{
	uint16_t v = 0;

	for (int r = 0; r < BPTC_ROWS; r++)
	{
		v = (uint16_t)((v << 1) | m[matrixIndex(r, col)]);
	}
	return v;
}

static void putColumn(uint8_t *m, int col, uint16_t v)
{
	for (int r = 0; r < BPTC_ROWS; r++)
	{
		m[matrixIndex(r, col)] = (v >> (BPTC_ROWS - 1 - r)) & 1;
	}
}

void dmrFecBptcEncode(const uint8_t *payload, uint8_t *burst)
{
	dmrFecBptcEncodeR(payload, 0, burst);
}

void dmrFecBptcEncodeR(const uint8_t *payload, uint8_t rbits, uint8_t *burst)
{
	uint8_t m[BPTC_BITS];

	memset(m, 0, sizeof(m));
	for (int k = 0; k < 4; k++)
	{
		m[k] = (rbits >> (3 - k)) & 1;	// R(3) alone ahead of row 0, R(2)-R(0) in its first three columns
	}
	for (int n = 0; n < 96; n++)
	{
		m[payloadToMatrix(n)] = (payload[n / 8] >> (7 - (n % 8))) & 1;
	}

	for (int r = 0; r < BPTC_DATA_ROWS; r++)
	{
		putRow(m, r, dmrFecHamming15113Encode((uint16_t)(getRow(m, r) >> 4)));
	}
	for (int c = 0; c < BPTC_COLS; c++)
	{
		putColumn(m, c, dmrFecHamming1393Encode((uint16_t)(getColumn(m, c) >> 4)));
	}

	for (int k = 0; k < BPTC_BITS; k++)
	{
		burstSetBit(burst, infoToBurstBit(interleave(k)), m[k]);
	}
}

// A Hamming(15,11,3) codeword's syndrome four bits at a time (the codeword's bits 0-3 are its last four): the XOR of
// the columns (H15113_COLUMNS, and the parity bits' own) of the bits set in each nibble
static const uint8_t ROW_SYNDROME[4][16] RFOUNDRY_CPU_DATA = {
	{ 0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x8, 0x9, 0xA, 0xB, 0xC, 0xD, 0xE, 0xF },
	{ 0x0, 0x3, 0x6, 0x5, 0xC, 0xF, 0xA, 0x9, 0xB, 0x8, 0xD, 0xE, 0x7, 0x4, 0x1, 0x2 },
	{ 0x0, 0x5, 0xA, 0xF, 0x7, 0x2, 0xD, 0x8, 0xE, 0xB, 0x4, 0x1, 0x9, 0xC, 0x3, 0x6 },
	{ 0x0, 0xF, 0xD, 0x2, 0x9, 0x6, 0x4, 0xB, 0x0, 0xF, 0xD, 0x2, 0x9, 0x6, 0x4, 0xB }
};

int dmrFecBptcDecodeRows(uint16_t *rows, uint8_t *payload)
{
	int corrected = 0;
	bool clean = false;

	// Columns, then rows, until both are clean or nothing more can be fixed
	for (int pass = 0; (pass < 4) && !clean; pass++)
	{
		bool changed = false;

		clean = true;
		// Every column's syndrome at once: bit 3 - k of column c's is bit 14 - c of syn[k], its parity row against the
		// sum of the data rows it covers (the p0-p3 sums of H1393_COLUMNS, written out: a loop over the table costs
		// several times as much)
		uint16_t d01 = rows[0] ^ rows[1];
		uint16_t syn[4] = {
			(uint16_t)(rows[9] ^ d01 ^ rows[3] ^ rows[5] ^ rows[6]),
			(uint16_t)(rows[10] ^ d01 ^ rows[2] ^ rows[4] ^ rows[6] ^ rows[7]),
			(uint16_t)(rows[11] ^ d01 ^ rows[2] ^ rows[3] ^ rows[5] ^ rows[7] ^ rows[8]),
			(uint16_t)(rows[12] ^ rows[0] ^ rows[2] ^ rows[4] ^ rows[5] ^ rows[8]),
		};
		uint16_t any = syn[0] | syn[1] | syn[2] | syn[3];
		for (int c = 0; c < BPTC_COLS; c++)
		{
			int at = BPTC_COLS - 1 - c;

			if (!((any >> at) & 1))
			{
				continue;
			}
			uint8_t sy = 0;

			for (int k = 0; k < 4; k++)
			{
				sy = (uint8_t)(sy | (((syn[k] >> at) & 1) << (3 - k)));
			}
			int r = hammingErrorBit(sy, H1393_COLUMNS, 9);

			if (r < 0)
			{
				clean = false;
			}
			else
			{
				rows[r] ^= (uint16_t)(1u << at);
				corrected++;
				changed = true;
			}
		}
		// The column parity rows are sums of data rows, so row codewords too: all 13 rows are checked
		for (int r = 0; r < BPTC_ROWS; r++)
		{
			uint16_t v = rows[r];
			uint8_t sy = (uint8_t)(ROW_SYNDROME[0][v & 0xF] ^ ROW_SYNDROME[1][(v >> 4) & 0xF] ^
					       ROW_SYNDROME[2][(v >> 8) & 0xF] ^ ROW_SYNDROME[3][v >> 12]);

			if (sy == 0)
			{
				continue;
			}
			int bit = hammingErrorBit(sy, H15113_COLUMNS, 11);

			if (bit < 0)
			{
				clean = false;
			}
			else
			{
				rows[r] = v ^ (uint16_t)(1u << (14 - bit));
				corrected++;
				changed = true;
			}
		}
		if (changed)
		{
			clean = false;// check again after the fixes
		}
	}

	// Row 0 columns 3-10, then rows 1-8 columns 0-10
	uint32_t acc = (rows[0] >> 4) & 0xFFu;
	int have = 8, out = 0;

	for (int r = 1; r <= 8; r++)
	{
		acc = (acc << 11) | (uint32_t)(rows[r] >> 4);
		have += 11;
		while (have >= 8)
		{
			have -= 8;
			payload[out++] = (uint8_t)(acc >> have);
		}
	}
	return clean ? corrected : -1;
}

int dmrFecBptcDecode(const uint8_t *burst, uint8_t *payload)
{
	return dmrFecBptcDecodeR(burst, payload, NULL);
}

int dmrFecBptcDecodeR(const uint8_t *burst, uint8_t *payload, uint8_t *rbits)
{
	uint16_t rows[BPTC_ROWS];
	uint32_t v = 0;
	unsigned r = 0, c = 0;

	// Matrix bits 1-195 in order (bit 0 is R(3)), each from its burst bit; a row is stored when its 15 columns are in
	for (unsigned k = 1, i = 181; k < BPTC_BITS; k++, i += 181)
	{
		if (i >= BPTC_BITS)
		{
			i -= BPTC_BITS;
		}
		unsigned n = (i < 98) ? i : i + 68;	// infoToBurstBit

		v = (v << 1) | ((burst[n >> 3] >> (7 - (n & 7))) & 1u);
		if (++c == BPTC_COLS)
		{
			rows[r++] = (uint16_t)v;
			v = 0;
			c = 0;
		}
	}
	int corrected = dmrFecBptcDecodeRows(rows, payload);

	if (rbits != NULL)
	{
		*rbits = (uint8_t)(((burst[0] >> 7) << 3) | (rows[0] >> 12));	// R(3) is burst bit 0, not in any codeword
	}
	return corrected;
}

// --- Golay(20,8) ---
//
// The cyclic Golay(23,12) code (generator x^11 + x^10 + x^6 + x^5 + x^4 + x^2 + 1) shortened to 8 data bits, plus an
// overall even parity bit: data, 11 cyclic parity bits, the even parity bit. Minimum distance 8.

#define GOLAY23_GENERATOR	0xC75u

static uint32_t golay23Parity(uint32_t data)
{
	uint32_t r = data << 11;

	for (int b = 22; b >= 11; b--)
	{
		if (r & (1u << b))
		{
			r ^= GOLAY23_GENERATOR << (b - 11);
		}
	}
	return r & 0x7FFu;
}

static int popcount32(uint32_t v)
{
	int n = 0;

	while (v)
	{
		v &= v - 1;
		n++;
	}
	return n;
}

uint32_t dmrFecGolay2087Encode(uint8_t data)
{
	uint32_t cw = ((uint32_t)data << 11) | golay23Parity(data);

	return (cw << 1) | (uint32_t)(popcount32(cw) & 1);
}

int dmrFecGolay2087Decode(uint32_t codeword, uint8_t *data)
{
	int best = 21, bestData = 0;

	codeword &= 0xFFFFFu;
	for (int d = 0; d < 256; d++)
	{
		int dist = popcount32(dmrFecGolay2087Encode((uint8_t)d) ^ codeword);

		if (dist < best)
		{
			best = dist;
			bestData = d;
		}
	}
	*data = (uint8_t)bestData;
	return (best <= 3) ? best : -1;
}

// --- QR(16,7,6) (B.3.2) ---
//
// The cyclic quadratic residue code QR(17,9,5) (generator x^8 + x^5 + x^4 + x^3 + 1) shortened to 7 data bits, plus an
// overall even parity bit: data, 8 cyclic parity bits, the even parity bit. Minimum distance 6.

#define QR17_GENERATOR		0x139u

static uint16_t qr17Parity(uint16_t data)
{
	uint32_t r = (uint32_t)data << 8;

	for (int b = 14; b >= 8; b--)
	{
		if (r & (1u << b))
		{
			r ^= QR17_GENERATOR << (b - 8);
		}
	}
	return (uint16_t)(r & 0xFFu);
}

uint16_t dmrFecQr1676Encode(uint8_t data)
{
	uint32_t cw = ((uint32_t)(data & 0x7F) << 8) | qr17Parity(data & 0x7F);

	return (uint16_t)((cw << 1) | (uint32_t)(popcount32(cw) & 1));
}

int dmrFecQr1676Decode(uint16_t codeword, uint8_t *data)
{
	int best = 17, bestData = 0;

	for (int d = 0; d < 128; d++)
	{
		int dist = popcount32((uint32_t)(dmrFecQr1676Encode((uint8_t)d) ^ codeword));

		if (dist < best)
		{
			best = dist;
			bestData = d;
		}
	}
	*data = (uint8_t)bestData;
	return (best <= 2) ? best : -1;
}

uint16_t dmrFecEmbEncode(uint8_t colorCode, bool pi, uint8_t lcss)
{
	return dmrFecQr1676Encode((uint8_t)(((colorCode & 0x0F) << 3) | (pi ? 0x04 : 0) | (lcss & 0x03)));
}

int dmrFecEmbDecode(uint16_t emb, uint8_t *colorCode, bool *pi, uint8_t *lcss)
{
	uint8_t d;
	int errors = dmrFecQr1676Decode(emb, &d);

	*colorCode = d >> 3;
	*pi = (d & 0x04) != 0;
	*lcss = d & 0x03;
	return errors;
}

// --- Slot type ---

#define SLOT_TYPE_FIRST		98		// bits 98-107: codeword bits 19-10
#define SLOT_TYPE_SECOND	156		// bits 156-165: codeword bits 9-0

void dmrFecSlotTypeEncode(uint8_t colorCode, uint8_t dataType, uint8_t *burst)
{
	uint32_t cw = dmrFecGolay2087Encode((uint8_t)(((colorCode & 0x0F) << 4) | (dataType & 0x0F)));

	for (int i = 0; i < 10; i++)
	{
		burstSetBit(burst, SLOT_TYPE_FIRST + i, (cw >> (19 - i)) & 1);
		burstSetBit(burst, SLOT_TYPE_SECOND + i, (cw >> (9 - i)) & 1);
	}
}

bool dmrFecSlotTypeDecode(const uint8_t *burst, uint8_t *colorCode, uint8_t *dataType)
{
	uint32_t cw = 0;
	uint8_t d;

	for (int i = 0; i < 10; i++)
	{
		cw = (cw << 1) | (uint32_t)burstBit(burst, SLOT_TYPE_FIRST + i);
	}
	for (int i = 0; i < 10; i++)
	{
		cw = (cw << 1) | (uint32_t)burstBit(burst, SLOT_TYPE_SECOND + i);
	}

	int errors = dmrFecGolay2087Decode(cw, &d);

	*colorCode = d >> 4;
	*dataType = d & 0x0F;
	return errors >= 0;
}

// --- Reverse channel (ETSI TS 102 361-1 9.1.5, B.2.2.2, B.3.13) ---

#define RC_CRC_MASK	0x7Au	// table B.21
#define RC_CRC_POLY	0xA7u	// G7(x) = x^7 + x^5 + x^2 + x + 1

// F7(x) = x^7 M(x) mod G7(x), M(x) the 4-bit command; no inversion, initial remainder 0
static uint8_t rcCrc7(uint8_t command)
{
	uint16_t r = (uint16_t)((command & 0x0Fu) << 7);

	for (int b = 10; b >= 7; b--)
	{
		if (r & (1u << b))
		{
			r ^= (uint16_t)(RC_CRC_POLY << (b - 7));
		}
	}
	return (uint8_t)(r & 0x7Fu);
}

uint16_t dmrFecRcInfo(uint8_t command)
{
	command &= 0x0Fu;
	return (uint16_t)((command << 7) | (rcCrc7(command) ^ RC_CRC_MASK));
}

int dmrFecRcInfoDecode(uint16_t info)
{
	uint8_t command = (uint8_t)((info >> 7) & 0x0Fu);

	return ((info & 0x7FFu) == dmrFecRcInfo(command)) ? command : -1;
}

// 11 bits as the embedded field of a single burst (B.2.2, table B.16): a row of the Hamming (16,11,4) code, the
// (15,11,3) code's bits and an even parity bit, and below each of its bits a copy (odd 0, single burst BPTC) or the
// complement (odd 1, reverse channel). Matrix index 2j is the row's bit j, 2j+1 the one below it; it goes out at Index x
// 17 mod 32 (B.3)
static uint32_t singleBurstField(uint16_t info, uint32_t odd)
{
	uint16_t h15 = dmrFecHamming15113Encode(info);
	uint16_t row = (uint16_t)((h15 << 1) | (popcount32(h15) & 1));
	uint32_t field = 0;

	for (int i = 0; i < 32; i++)
	{
		uint32_t bit = (row >> (15 - i / 2)) & 1u;

		field |= (bit ^ (odd & (uint32_t)i)) << (31 - ((i * 17) % 32));
	}
	return field;
}

uint32_t dmrFecRcEncode(uint8_t command)
{
	return singleBurstField(dmrFecRcInfo(command), 1);
}

uint32_t dmrFecPrivacyField(uint8_t alg, uint8_t keyId)
{
	return singleBurstField((uint16_t)(((uint16_t)keyId << 3) | (alg & 0x07u)), 0);
}

bool dmrFecPrivacyFieldOfHeader(uint8_t kind, const uint8_t *payload, uint8_t len, uint8_t field[4])
{
	uint32_t f = 0;

	if (kind > 2)	// a PI header names the call's key, a voice LC header or terminator ends the last call's
		return false;
	if (kind == 0 && len >= 3 && payload[1] == 0x10)
		f = dmrFecPrivacyField(payload[0], payload[2]);
	for (int i = 0; i < 4; i++)
		field[i] = (uint8_t)(f >> (24 - 8 * i));
	return true;
}

uint16_t dmrFecPrivacyFieldInfo(uint32_t field)
{
	uint16_t info = 0;

	for (int j = 0; j < 11; j++)
		info = (uint16_t)((info << 1) | ((field >> (31 - ((2 * j * 17) % 32))) & 1u));
	return info;
}

// 16 codewords at least 12 bits apart: the nearest within 3, so noise is seldom taken for a command. A field whose EMB
// says RC too is taken with more errors, marked weak: up to 6, where a field isn't yet nearer to another command. Or
// its EMB may have 4 with a whole RC, unless it decodes as another one (6 apart at least) or is as near to a rival
// (rcRival): another call's voice burst, whose LC fragment can be near a command superframe after superframe, or
// another site's RC
#define RC_ERRORS		3
#define RC_EMB_ERRORS		2
#define RC_WEAK_ERRORS		6
#define RC_WEAK_EMB_ERRORS	4

// The EMBs an RC field of our color code is told from where it is in doubt: another color code's RC (PI 1, LCSS 00)
// and our color code's others, the voice bursts the outbound carries (PI 0, or LCSS 01-11). i = 0..DMR_RC_RIVALS - 1
#define DMR_RC_RIVALS	22u
static uint16_t rcRival(uint8_t colorCode, uint8_t i)
{
	if (i < 15u)
	{
		return dmrFecEmbEncode((uint8_t)((colorCode + 1u + i) & 0x0Fu), true, 0);
	}
	i = (uint8_t)(i - 15u);
	i = (uint8_t)(i + (i >= 4u));	// past our own (PI 1, LCSS 00)
	return dmrFecEmbEncode(colorCode, (i & 4u) != 0, i & 3u);
}

// The nearest command and its distance, 32 when two are as near
static int rcNearest(uint32_t field, uint8_t *command)
{
	int best = 33;
	bool tie = false;

	for (uint8_t c = 0; c < 16; c++)
	{
		int dist = popcount32(dmrFecRcEncode(c) ^ field);

		if (dist < best)
		{
			best = dist;
			*command = c;
			tie = false;
		}
		else if (dist == best)
		{
			tie = true;
		}
	}
	return tie ? 32 : best;
}

int dmrFecRcDecode(uint32_t field, uint8_t *command)
{
	int errors = rcNearest(field, command);

	return (errors <= RC_ERRORS) ? errors : -1;
}

void dmrFecRcField(uint8_t colorCode, uint8_t command, uint8_t field[6])
{
	uint16_t emb = dmrFecEmbEncode(colorCode, true, 0);
	uint32_t rc = dmrFecRcEncode(command);

	field[0] = (uint8_t)(emb >> 8);
	field[1] = (uint8_t)(rc >> 24);
	field[2] = (uint8_t)(rc >> 16);
	field[3] = (uint8_t)(rc >> 8);
	field[4] = (uint8_t)rc;
	field[5] = (uint8_t)emb;
}

int dmrFecRcFromField(const uint8_t *field, uint8_t colorCode, uint8_t *command, bool *weak)
{
	uint16_t emb = (uint16_t)((field[0] << 8) | field[5]);
	uint32_t rc = ((uint32_t)field[1] << 24) | ((uint32_t)field[2] << 16) | ((uint32_t)field[3] << 8) | field[4];
	int embErrors = popcount32((uint32_t)(emb ^ dmrFecEmbEncode(colorCode, true, 0)));
	int rcErrors = rcNearest(rc, command);
	uint8_t cc, lcss;
	bool pi;

	// Weak in the EMB or in the RC, not both: past those, any EMB 3 bits off could carry a fragment 6 off a command
	if (embErrors > RC_WEAK_EMB_ERRORS || rcErrors > RC_WEAK_ERRORS ||
	    (embErrors > RC_EMB_ERRORS && rcErrors > RC_ERRORS) ||
	    (embErrors > RC_EMB_ERRORS && dmrFecEmbDecode(emb, &cc, &pi, &lcss) >= 0))
	{
		return -1;
	}
	// Nor as near to a rival: one 3 bits from both (another site's cease, a voice burst whose LC repeats each
	// superframe) could pass again and again
	for (uint8_t i = 0; embErrors > RC_EMB_ERRORS && i < DMR_RC_RIVALS; i++)
	{
		if (popcount32((uint32_t)(emb ^ rcRival(colorCode & 0x0Fu, i))) <= embErrors)
		{
			return -1;
		}
	}
	*weak = embErrors > RC_EMB_ERRORS || rcErrors > RC_ERRORS;
	return embErrors + rcErrors;
}

void dmrFecFieldSymbols(const uint8_t *field, int8_t *sym)
{
	for (int i = 0; i < 24; i++)
	{
		uint8_t dibit = (field[i >> 2] >> (6 - 2 * (i & 3))) & 3u;
		int8_t v = (dibit & 1u) ? 3 : 1;

		sym[i] = (dibit & 2u) ? (int8_t)-v : v;
	}
}

// The squared error between the symbols and a field's, the field sampled late quarter symbols after 1 symbol early (a
// mix of each symbol and the next one), over the field's symbols from..to - 1 (with the next)
static int ceaseError(const int8_t *sym, const int8_t *x, int late, int from, int to)
{
	int part = late & 3;
	const int8_t *y = &sym[DMR_CEASE_LATE + 1 - (late >> 2)];
	int error = 0;

	for (int i = from; i < to; i++)
	{
		int d = 4 * y[i] - DMR_SYMBOL_SOFT * ((4 - part) * x[i] + part * x[i + 1]);

		error += d * d;
	}
	return error;
}

// ceaseError over the RC symbols (4-19), given up once it reaches limit: the timing search, in the TX interrupt on the
// HR_C7000, mostly tries timings far off
static int ceaseLimited(const int8_t *sym, const int8_t *x, int late, int limit)
{
	int part = late & 3;
	const int8_t *y = &sym[DMR_CEASE_LATE + 1 - (late >> 2)];
	int error = 0;

	for (int i = 4; i < 19 && error < limit; i++)
	{
		int d = 4 * y[i] - DMR_SYMBOL_SOFT * ((4 - part) * x[i] + part * x[i + 1]);

		error += d * d;
	}
	return error;
}

// The part of ceaseError that the EMB symbols (0-3, 20-23) are in
static int embError(const int8_t *sym, const int8_t *x, int late)
{
	return ceaseError(sym, x, late, 0, 4) + ceaseError(sym, x, late, 19, 23);
}

// Our color code's cease command or request, from 3 quarter symbols early to DMR_CEASE_LATE symbols late. The timing
// and the command are the RC symbols' best fit (4-19, the same under any EMB); there the field is ours when its
// squared error is small and no rival EMB (rcRival), nor ours with the other command, fits as well. The RC part of
// the error is the same for any EMB, so a rival costs only its EMB symbols. Measured errors were up to 42 * 256 for an
// RC and 160 * 256 or more for any other field
bool dmrFecCeaseFromSymbols(const int8_t *sym, uint8_t colorCode, uint8_t *command)
{
	uint8_t cc = colorCode & 0x0Fu, field[2][6];
	int best = 60 * 256, bestLate = 0, rcPart[2];	// the RC part alone over the limit: no cease
	int8_t x[24];

	for (uint8_t k = 0; k < 2; k++)
	{
		dmrFecRcField(cc, (uint8_t)(DMR_RC_CEASE + k), field[k]);
		dmrFecFieldSymbols(field[k], x);
		for (int late = 1; late <= 4 * (DMR_CEASE_LATE + 1); late++)
		{
			int error = ceaseLimited(sym, x, late, best);

			if (error < best)
			{
				best = error;
				bestLate = late;
				*command = (uint8_t)(DMR_RC_CEASE + k);
			}
		}
	}
	if (bestLate == 0)
	{
		return false;
	}
	for (uint8_t k = 0; k < 2; k++)
	{
		dmrFecFieldSymbols(field[k], x);
		rcPart[k] = ceaseError(sym, x, bestLate, 4, 19);
	}
	uint8_t ours = (uint8_t)(*command - DMR_RC_CEASE);

	dmrFecFieldSymbols(field[ours], x);
	best = rcPart[ours] + embError(sym, x, bestLate);
	if (best - ceaseError(sym, x, bestLate, 0, 1) >= 60 * 256)	// as measured, without the first symbol
	{
		return false;
	}
	for (uint8_t k = 0; k < 2; k++)
	{
		for (uint8_t i = 0; i <= DMR_RC_RIVALS; i++)
		{
			if (i == DMR_RC_RIVALS && k == ours)
			{
				continue;	// ours
			}
			uint16_t emb = i < DMR_RC_RIVALS ? rcRival(cc, i) : dmrFecEmbEncode(cc, true, 0);

			field[k][0] = (uint8_t)(emb >> 8);
			field[k][5] = (uint8_t)emb;
			dmrFecFieldSymbols(field[k], x);
			if (rcPart[k] + embError(sym, x, bestLate) <= best)
			{
				return false;	// nearer, or as near: then the symbols looked at can't tell them apart
			}
		}
	}
	return true;
}

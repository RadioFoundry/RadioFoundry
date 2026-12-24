// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT-D578UV's frequency plans outside the RF chips (rf_plan.h): the air band LO on
// either side and its VCO sub-band at the radio's limits; the PA5 trims' tables from the factory defaults, and
// lookups worked out apart from the code, rising and falling tables, at the cells' edges and outside the bands
#include <stdio.h>
#include <string.h>
#include "rf_plan.h"
#include "model_line.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void test_am_lo(void)
{
	CHECK(am_lo_hz(118000000u, true) == 88750000u);
	CHECK(am_lo_hz(118000000u, false) == 147250000u);
	// The air band's ends with the LO below: sub-band 5 under 85 MHz, 4 above
	CHECK(am_lo_subband(am_lo_hz(108000000u, true)) == 5u);
	CHECK(am_lo_subband(am_lo_hz(114250000u, true)) == 4u);	// LO exactly 85 MHz
	CHECK(am_lo_subband(am_lo_hz(114249990u, true)) == 5u);
	CHECK(am_lo_subband(am_lo_hz(136975000u, true)) == 4u);
	// Above the signal: 4 up to 140 MHz, 3 from there
	CHECK(am_lo_subband(am_lo_hz(110750000u, false)) == 3u);	// LO exactly 140 MHz
	CHECK(am_lo_subband(am_lo_hz(110000000u, false)) == 4u);
	CHECK(am_lo_subband(am_lo_hz(136975000u, false)) == 3u);
}

static void check_table(trim_shape_t sh, const uint8_t p[3], const uint8_t *want, uint8_t n)
{
	for (uint8_t i = 0; i < n; i++) {
		CHECK(trim_cell(sh, p, i) == want[i]);
	}
}

// The factory defaults' tables
static void test_trim_tables(void)
{
	static const uint8_t ua[3] = { 0x1E, 0x87, 0xFF }, uc[3] = { 0x1E, 0x91, 0xFF };
	static const uint8_t v[3] = { 0x03, 0x87, 0xFF }, am[3] = { 0x41, 0x6E, 0xB4 };
	static const uint8_t ua_t[13] = { 0x1E, 0x2F, 0x40, 0x51, 0x62, 0x73, 0x87, 0x9B, 0xAF, 0xC3, 0xD7, 0xEB, 0xFF };
	static const uint8_t uc_t[13] = { 0x1E, 0x31, 0x44, 0x57, 0x6A, 0x7D, 0x91, 0xA3, 0xB5, 0xC7, 0xD9, 0xEB, 0xFF };
	static const uint8_t v_t[45] = {
		0x03, 0x06, 0x09, 0x0C, 0x0F, 0x12, 0x15, 0x18, 0x1B, 0x1E, 0x21, 0x24, 0x27, 0x2A, 0x2D, 0x30, 0x33, 0x36,
		0x39, 0x3C, 0x3F, 0x42, 0x45, 0x48, 0x4B, 0x4E, 0x51, 0x54, 0x57, 0x5A, 0x5D, 0x60, 0x63, 0x66, 0x69, 0x6C,
		0x6F, 0x72, 0x87, 0xF5, 0xF7, 0xF9, 0xFB, 0xFD, 0xFF,
	};
	static const uint8_t am_t[38] = {
		0x41, 0x43, 0x45, 0x47, 0x49, 0x4B, 0x4D, 0x4F, 0x51, 0x53, 0x55, 0x57, 0x59, 0x5B, 0x5D, 0x5F, 0x61, 0x63,
		0x65, 0x6E, 0x81, 0x84, 0x87, 0x8A, 0x8D, 0x90, 0x93, 0x96, 0x99, 0x9C, 0x9F, 0xA2, 0xA5, 0xA8, 0xAB, 0xAE,
		0xB1, 0xB4,
	};
	check_table(TRIM_UHF, ua, ua_t, 13);
	check_table(TRIM_UHF, uc, uc_t, 13);
	check_table(TRIM_VHF, v, v_t, 45);
	check_table(TRIM_AM, am, am_t, 38);
}

static void test_trim_lookup(void)
{
	static const struct {
		char kind;	// U UHF, V VHF 136 MHz cells, H VHF 220 MHz cells, A air band
		uint8_t p[3];
		uint32_t f;	// 10 Hz units
		uint8_t want;
	} c[] = {
		{ 'U', { 0x1E, 0x87, 0xFF }, 43537500u, 0x59 }, { 'U', { 0x1E, 0x87, 0xFF }, 46250000u, 0x8B },
		{ 'U', { 0x1E, 0x87, 0xFF }, 40000000u, 0x1E }, { 'U', { 0x1E, 0x87, 0xFF }, 51999990u, 0xFD },
		{ 'U', { 0x1E, 0x87, 0xFF }, 30000010u, 0xFF },	// below 400 MHz: the index wraps, the last cell
		{ 'U', { 0xFF, 0x87, 0x1E }, 40450000u, 0x90 },	// falling: no interpolation down
		{ 'U', { 0xFF, 0x87, 0x1E }, 44000000u, 0xAF }, { 'U', { 0xFF, 0x87, 0x1E }, 47530000u, 0x07 },
		{ 'V', { 0x03, 0x87, 0xFF }, 13600000u, 0x03 }, { 'V', { 0x03, 0x87, 0xFF }, 14552500u, 0x1F },
		{ 'V', { 0x03, 0x87, 0xFF }, 17395000u, 0x78 }, { 'V', { 0x03, 0x87, 0xFF }, 17400000u, 0x87 },
		{ 'V', { 0x03, 0x87, 0xFF }, 15000000u, 0x2D },
		{ 'H', { 0x03, 0x87, 0xFF }, 22000000u, 0xF5 }, { 'H', { 0x03, 0x87, 0xFF }, 22255000u, 0xFA },
		{ 'H', { 0x03, 0x87, 0xFF }, 22500000u, 0xFF },
		{ 'A', { 0x41, 0x6E, 0xB4 }, 10800000u, 0x41 }, { 'A', { 0x41, 0x6E, 0xB4 }, 11835000u, 0x55 },
		{ 'A', { 0x41, 0x6E, 0xB4 }, 12700000u, 0x6E }, { 'A', { 0x41, 0x6E, 0xB4 }, 13697500u, 0x99 },
		{ 'A', { 0x41, 0x6E, 0xB4 }, 14550000u, 0xB4 },
		{ 'A', { 0xB4, 0x30, 0x10 }, 11005000u, 0xA8 }, { 'A', { 0xB4, 0x30, 0x10 }, 13333000u, 0xB5 },
	};
	for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
		uint8_t v = c[i].kind == 'A' ? trim_am(c[i].p, c[i].f) : trim_lookup(c[i].p, c[i].f, c[i].kind == 'H');
		if (v != c[i].want) {
			printf("case %u: %c %lu got 0x%02X want 0x%02X\n", (unsigned)i, c[i].kind, (unsigned long)c[i].f, v,
			       c[i].want);
		}
		CHECK(v == c[i].want);
	}
}

static void test_trim_tx(void)
{
	CHECK(trim_tx(F10(435), 0, 0x96, 0x91) == 0x78);
	CHECK(trim_tx(F10(435), 1, 0x96, 0x91) == 0x78);
	CHECK(trim_tx(F10(435), 2, 0x96, 0x91) == 0x82);
	CHECK(trim_tx(F10(435), 3, 0x96, 0x91) == 0x96);
	CHECK(trim_tx(F10(300), 3, 0x96, 0x91) == 0x96);	// 300 MHz is UHF here
	CHECK(trim_tx(F10(145), 2, 0x96, 0x91) == 0x78);
	CHECK(trim_tx(F10(145), 3, 0x96, 0x91) == 0x91);
}

// The drives at 446.050 and 146.535 MHz from those frequencies' factory values
static void test_pa_drive(void)
{
	CHECK(pa_drive(0, 24) == 384);
	CHECK(pa_drive(1, 89) == 1424);
	CHECK(pa_drive(2, 140) == 2240);
	CHECK(pa_drive(3, 185) == 2960);
	CHECK(pa_drive(0, 23) == 368);
	CHECK(pa_drive(1, 65) == 1040);
	CHECK(pa_drive(2, 100) == 1600);
	CHECK(pa_drive(3, 156) == 2496);
	CHECK(pa_drive(0, 38) == 608);		// 400 MHz: the factory's Low there, unscaled
	CHECK(pa_drive(0, 0) == 0);		// no calibration: no transmission
	CHECK(pa_drive(2, 0) == 0);
	CHECK(pa_drive(4, 100) == 0);
}

// The DMR modulator's gain from a radio's calibration (word 0x0DAC; VHF points 0x176B 0x122A 0x0E20, UHF 0x0804
// 0x06F8 0x062B), worked out apart from the code: falling segments round down, 220 MHz on the VHF block's last segment,
// below the first point the first value
static void test_mod_gain(void)
{
	static const uint16_t vhf[3] = { 0x176Bu, 0x122Au, 0x0E20u }, uhf[3] = { 0x0804u, 0x06F8u, 0x062Bu };
	CHECK(mod_gain_at(0x0DACu, vhf, false, 137000000u) == 10612u);	// point 5959
	CHECK(mod_gain_at(0x0DACu, vhf, false, 174000000u) == 8281u);	// the middle point itself
	CHECK(mod_gain_at(0x0DACu, vhf, false, 223700000u) == 6510u);	// point 3656
	CHECK(mod_gain_at(0x0DACu, uhf, true, 400025000u) == 3623u);
	CHECK(mod_gain_at(0x0DACu, uhf, true, 440000000u) == 3307u);	// point 1873
	CHECK(mod_gain_at(0x0DACu, uhf, true, 461562500u) == 3142u);
	CHECK(mod_gain_at(0x0DACu, uhf, true, 479975000u) == 3035u);	// 479 MHz: point 1719
	CHECK(mod_gain_at(0x0DACu, uhf, true, 130000000u) == 3623u);	// below the first point
}

static void test_pa_220(void)
{
	static const uint8_t low_flat[6] = { 0x2A, 0x2A, 0x2A, 0x2A, 0x2A, 0x2A }, mid_flat[6] = { 0x48, 0x48, 0x48, 0x48, 0x48, 0x48 };
	static const uint8_t low_cal[6] = { 0x26, 0x27, 0x27, 0x28, 0x29, 0x29 }, zero[6] = { 0 };
	CHECK(!pa_220_calibrated(low_flat, mid_flat));	// a radio without the 220 band (the bench unit's rows)
	CHECK(pa_220_calibrated(low_cal, mid_flat));
	CHECK(pa_220_calibrated(low_flat, low_cal));
	CHECK(!pa_220_calibrated(low_cal, zero));
	CHECK(!pa_220_calibrated(zero, zero));
}

static d578uv_model_t find(const char *text, uint32_t n, char name[D578UV_NAME_MAX])
{
	return d578uv_model_find((const uint8_t *)text, n, name);
}

static void test_model(void)
{
	char name[D578UV_NAME_MAX];
	// The four names, among the words around them
	static const char std[] = "UPDATE\0END\0D578UV\0V100", std_a[] = "END\0D578UVA\0V100";
	static const char plus[] = "END\0D578UV2\0V100", plus_a[] = "END\000578UV2A\0V100";
	CHECK(find(std, sizeof(std), name) == D578UV_MODEL_STANDARD && !strcmp(name, "D578UV"));
	CHECK(find(std_a, sizeof(std_a), name) == D578UV_MODEL_STANDARD && !strcmp(name, "D578UVA"));
	CHECK(find(plus, sizeof(plus), name) == D578UV_MODEL_PLUS && !strcmp(name, "D578UV2"));
	CHECK(find(plus_a, sizeof(plus_a), name) == D578UV_MODEL_PLUS && !strcmp(name, "578UV2A"));
	// The name run straight into its version, as an AT32 PLUS's update mode has it (read on one radio)
	static const char plus_av[] = "END\000578UV2AV100\0NEWEROM", std_av[] = "END\000578UVAV100\0";
	CHECK(find(plus_av, sizeof(plus_av), name) == D578UV_MODEL_PLUS && !strcmp(name, "578UV2A"));
	CHECK(find(std_av, sizeof(std_av), name) == D578UV_MODEL_STANDARD && !strcmp(name, "578UVA"));
	static const char std_dav[] = "END\0D578UVAV100\0";	// the standard AT32 models' name (the update mode answers D578UVA)
	CHECK(find(std_dav, sizeof(std_dav), name) == D578UV_MODEL_STANDARD && !strcmp(name, "D578UVA"));
	CHECK(find("D578UVV", 7, name) == D578UV_MODEL_UNKNOWN);
	CHECK(find("D578UVVX\0", 9, name) == D578UV_MODEL_UNKNOWN);
	// None: erased flash, a longer word, a name cut off by the end
	static const uint8_t erased[16] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
	CHECK(d578uv_model_find(erased, sizeof(erased), name) == D578UV_MODEL_UNKNOWN && name[0] == '\0');
	CHECK(find("D578UV3\0", 9, name) == D578UV_MODEL_UNKNOWN);
	CHECK(find("D578UV2", 7, name) == D578UV_MODEL_UNKNOWN);
	CHECK(find("D578UV", 6, name) == D578UV_MODEL_UNKNOWN);
	CHECK(find("", 0, name) == D578UV_MODEL_UNKNOWN);
	// Text that only ends like a name: none, and the real name after it still counts
	CHECK(find("AT-D578UV\0", 11, name) == D578UV_MODEL_UNKNOWN && name[0] == '\0');
	CHECK(find("AT D578UV\0", 11, name) == D578UV_MODEL_UNKNOWN);
	CHECK(find("XD578UV2\0", 10, name) == D578UV_MODEL_UNKNOWN && find("AT578UV2A\0", 11, name) == D578UV_MODEL_UNKNOWN);
	static const char after[] = "AT-D578UV\0END\0D578UV2\0V100";
	CHECK(find(after, sizeof(after), name) == D578UV_MODEL_PLUS && !strcmp(name, "D578UV2"));
	// Names of both models, either order: none; two of one model: the first
	static const char both[] = "D578UV\0D578UV2\0", both_r[] = "\000578UV2AV100\0D578UVA\0", same[] = "D578UV2\000578UV2A\0";
	CHECK(find(both, sizeof(both), name) == D578UV_MODEL_UNKNOWN && !strcmp(name, "??"));
	CHECK(find(both_r, sizeof(both_r), name) == D578UV_MODEL_UNKNOWN && !strcmp(name, "??"));
	CHECK(find(same, sizeof(same), name) == D578UV_MODEL_PLUS && !strcmp(name, "D578UV2"));
	// A longer word first, then the name
	CHECK(find("D578UVX\0D578UV2\0", 17, name) == D578UV_MODEL_PLUS);
}

// Every model by transceiver and LO class: { model, transceiver wx, LO wx, revision 3, side A, side B }
static void test_if(void)
{
	static const struct {
		d578uv_model_t model;
		bool trx, lo, rev3;
		uint32_t a, b;
	} t[] = {
		{ D578UV_MODEL_PLUS, false, false, false, 49950000u, 46350000u },
		{ D578UV_MODEL_PLUS, false, true, false, 49950000u, 46350000u },
		{ D578UV_MODEL_PLUS, true, true, false, 49950000u, 46350000u },
		{ D578UV_MODEL_PLUS, true, true, true, 49950000u, 49650000u },
		{ D578UV_MODEL_STANDARD, false, false, false, 38850000u, 38550000u },
		{ D578UV_MODEL_STANDARD, false, true, false, 38850000u, 38550000u },
		{ D578UV_MODEL_STANDARD, true, true, false, 49950000u, 46350000u },
		{ D578UV_MODEL_STANDARD, true, false, true, 49950000u, 49650000u },
		// No name: by the RF chips' classes
		{ D578UV_MODEL_UNKNOWN, false, false, false, 38850000u, 38550000u },
		{ D578UV_MODEL_UNKNOWN, false, true, false, 49950000u, 46350000u },
		{ D578UV_MODEL_UNKNOWN, true, true, true, 49950000u, 49650000u },
	};
	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		d578uv_model_t m = side_model(t[i].model, t[i].trx, t[i].lo);
		CHECK(rx_if_hz(m, 0, t[i].trx, t[i].rev3) == t[i].a);
		CHECK(rx_if_hz(m, 1, t[i].trx, t[i].rev3) == t[i].b);
		// A QA4818N's values go with its IF: sub-band 6 and 0x29AA on side A at 49.95 MHz, else 7 and 0x26AC
		if (!t[i].trx) {
			d578uv_qa_set_t q = qa_set(m, 0, 446000000u, true);
			bool high = t[i].a == IF_A_HIGH_HZ;
			CHECK(q.if_subband == (high ? 6 : 7) && q.r49 == (high ? 0x29AA : 0x26AC));
		}
	}
	// A revision 3 reading without a WX4818N on the side (a stale or bus value) changes nothing
	CHECK(rx_if_hz(D578UV_MODEL_PLUS, 1, false, true) == 46350000u);
}

static void test_qa_set(void)
{
	static const d578uv_model_t others[] = { D578UV_MODEL_UNKNOWN, D578UV_MODEL_STANDARD };
	for (unsigned i = 0; i < 4u; i++) {
		d578uv_qa_set_t s = qa_set(others[i & 1u], (uint8_t)(i >> 1), 446000000u, i & 1u);
		CHECK(s.r49 == 0x26AC && s.r13 == 0x0396 && s.r13_digital == 0x0375 && s.if_subband == 7);
	}
	d578uv_qa_set_t a = qa_set(D578UV_MODEL_PLUS, 0, 446000000u, false), b = qa_set(D578UV_MODEL_PLUS, 1, 446000000u, false);
	CHECK(a.r49 == 0x29AA && a.r13 == 0x0396 && a.r13_digital == 0x0375 && a.if_subband == 6);
	CHECK(b.r49 == 0x29AA && b.if_subband == 7);
	// The AT32's 0x13, split at 400 MHz on an analog channel
	a = qa_set(D578UV_MODEL_PLUS, 0, 399999999u, true);
	b = qa_set(D578UV_MODEL_PLUS, 1, 400000000u, true);
	CHECK(a.r13 == 0x0396 && a.r13_digital == 0x0376 && a.if_subband == 6);
	CHECK(b.r13 == 0x0376 && b.r13_digital == 0x0376 && b.if_subband == 7);
}

static void test_model_line(void)
{
	char b[D578UV_MODEL_LINE_MAX];
	d578uv_model_text(b, sizeof(b), "578UV2A", IF_A_HIGH_HZ, IF_B_HIGH_HZ);
	CHECK(!strcmp(b, "578UV2A IF 49.95/46.35"));
	d578uv_model_text(b, sizeof(b), "", IF_A_HZ, IF_B_HZ);
	CHECK(!strcmp(b, "? IF 38.85/38.55"));
	// The longest name with every IF there is: nothing cut, and room for the longest name there can be
	d578uv_model_text(b, sizeof(b), "D578UVA", IF_A_HIGH_HZ, IF_B_REV3_HZ);
	CHECK(!strcmp(b, "D578UVA IF 49.95/49.65"));
	CHECK(sizeof("D578UVA") == D578UV_NAME_MAX && strlen(b) < sizeof(b));
	d578uv_model_text(b, sizeof(b), "D578UVA", 49050000u, 46050000u);	// two decimals, a leading zero kept
	CHECK(!strcmp(b, "D578UVA IF 49.05/46.05"));
}

int main(void)
{
	test_qa_set();
	test_model_line();
	test_model();
	test_if();
	test_pa_220();
	test_am_lo();
	test_mod_gain();
	test_trim_tables();
	test_trim_lookup();
	test_trim_tx();
	test_pa_drive();
	if (failures) {
		printf("d578uvRfPlanTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("d578uvRfPlanTest: all passed\n");
	return 0;
}

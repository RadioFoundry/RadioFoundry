// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV radio: FM receive and transmit on WX4818N chip 0, the main receiver and the transmitter. Chip 1, the
// second receiver, is set up and then left off. Both chips sit on one 3-wire bus (PB3 clock, PB4 data, PB5 / PD3
// enables) with the WX4818N class's address format. A frame (about 50 us) runs with interrupts off, so the TX-active
// line's interrupt can write the chip in the transmit stage.
//
// Chip 0 receives on the channel frequency itself (no IF). A channel set runs: the transmitter off, the path switches
// to their idle state, the receive path words, the frequency, the bandwidth word, the band table by frequency and mode,
// the UHF band-pass voltage, then the receive range and run (wx4818n_rx_on_direct). The tables, the band-pass voltage
// and the RSSI scale are to be checked on the radio. Not written yet: the crystal trim from the calibration (its
// formula is not known; the channel is off by the crystal's error until then) and the calibrated 0x49 and 0x5C.
//
// FM transmit at UHF (tx()): the TX gate (PE1), the PA level (DAC channel 0, from the calibration) and the PA enable
// (PA15), in that order at the key-up, all off again at the key-down. Below 300 MHz and DMR transmit are refused (not
// written yet). PA15 and PE1 are held low and the PA DAC at 0 from init on.
//
// The factory calibration (NAND 0x04F00000, a spare copy at 0x04F40000) gives the battery reading's offset now; its
// PA, deviation and band-pass tables are for the transmit stage.
//
// Air band AM (CONFIG_AM_RX) is a superhet into the KTMicro AM/FM receiver on the I2C bus: chip 1 runs as the LO 29.25
// MHz below the signal (am_plan.h) with its front-end tracking code from the calibration, the receiver demodulates AM
// at that IF, and chip 0 is off. Broadcast FM (CONFIG_BCAST_FM, d890uv_bcast) is the same receiver in its FM mode on
// its own input, chip 0 left on its channel. Chip 1's lines 5, 7 and 4 pick the receiver's input (5 high while it
// is used; 7 and 4 high for AM, 4 low for FM), and the receiver sleeps when neither uses it; going from one to the
// other keeps it awake. Its audio reaches the speaker with chip 1's lines 1 and 2 and PC7 low, at a fixed level: the
// level device sets the loudness, as in every mode.
#include "d890uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"
#if CONFIG_BT
#include "bluetooth/bt_dev.h"
#endif
#include "bus/i2c_gpio/i2c_gpio.h"
#include "rf/rfbus/rfbus.h"
#include "rf/wx4818n/wx4818n.h"
#include "audio/line_tones/line_tones.h"
#include "rf/rssi_cal/rssi_cal.h"
#include "radio/pa_sweep.h"
#include "radio/apc_ramp.h"
#if CONFIG_AIR
#include "air/air_tap.h"
#endif
#if D890UV_TAP_TX
#include "audio/sample_tap/sample_tap.h"
#include "audio/line_tap/line_tap.h"
#endif
#if CONFIG_DTMF
#include "hal_dtmf.h"
#endif
#define KT_USED		(CONFIG_AM_RX || CONFIG_BCAST_FM)	// the KTMicro receiver
#if KT_USED
#include "bcast/ktamfm/ktamfm.h"
#endif
#if CONFIG_AM_RX
#include "am_plan.h"
#endif
#if CONFIG_DEBUGLINK
#include "debuglink/dl_fmt.h"
#endif

#define N_OF(t)		(sizeof(t) / sizeof((t)[0]))
#define MHZ_300		300000000u
#define INIT_HZ		436108040u	// where a chip sits until its first channel

// The analog path switch states (PA1, PE0, PD2, PD1, PD0). The radio's default is state 5. PD1 takes PB9's PWM into
// the modulator (a tone on PB9 is heard off air in states 2 and 3, not in 0, 1, 4 or 5). PD1 with PD0 also take the
// baseband's modulation there: a DMR call is decoded off air in states 3, 6 and 7, none of its voice bursts in 0, 5 or
// with PE0 alone. State 6 is the one that also connects the microphone.
// PE0 low connects the microphone to the baseband's microphone input (PD0 low; state 6, and lines 0x00, 0x04, 0x10,
// 0x14): voice there reads 20-390 rms of 32768 in its 8 kHz samples, at idle and in a DMR call alike. PE0 high leaves
// the input quiet (rms 2-6, states 0, 1, 2, 5 and 7); PE0 low with PD0 high gives full-scale white noise (states 3 and 4). A plug in the accessory
// jack cuts the microphone off in every state. FM voice goes the DMR way too: the microphone into the baseband, its
// codec's line output into the modulator (state 6, d890uv_modem_fm_tx); no state connects the microphone directly
static const uint8_t mux_states[8] = { 0x0C, 0x1C, 0x0A, 0x03, 0x01, 0x0C, 0x02, 0x0B };
#define MUX_DEFAULT	5u
#define MUX_DMR_RX	5u	// DMR receive: the default, the baseband's microphone input connected
#define MUX_DMR_TX	6u	// DMR and air transmit: the baseband's modulation and PB9 in, the microphone connected (PE0 low, PD1)
#define MUX_TX_TAP	2u	// PB9 alone into the modulator, the microphone off the baseband (PE0 high): APRS's tones and FM's tones

// ---- The RF bus ----

// A transfer masks what the RTOS masks (tasks and the interrupts that may call it), not every interrupt: a register
// takes tens of microseconds, past a tick of the sample tap's timer (priority 3, 15.6 us at 64 kHz), and a status
// poll's reads every 25 ms then cost the tap one sample in eighty. The interrupts above the mask never use the bus
uint32_t d890uv_rf_lock(void)
{
	uint32_t basepri = __get_BASEPRI();
	__set_BASEPRI_MAX(configMAX_SYSCALL_INTERRUPT_PRIORITY);
	__DSB();
	__ISB();
	return basepri;
}

void d890uv_rf_unlock(uint32_t basepri)
{
	__set_BASEPRI(basepri);
}

static void rf_cs0(bool level) { mcu_pin_write(PIN_RF_CS0, level); }
static void rf_cs1(bool level) { mcu_pin_write(PIN_RF_CS1, level); }
static void rf_clk(bool level) { mcu_pin_write(PIN_RF_SCLK, level); }

static void rf_data_out(bool level)
{
	mcu_pin_out(PIN_RF_SDIO, level, false);
}

static void rf_data_release(void)
{
	mcu_pin_in(PIN_RF_SDIO, MCU_PULL_UP);
}

static bool rf_data_in(void)
{
	return mcu_pin_read(PIN_RF_SDIO);
}

#define RF_PINS(sel) { .cs = sel, .clk = rf_clk, .data_out = rf_data_out, .data_release = rf_data_release, \
		      .data_in = rf_data_in, .delay_us = hal_delay_us, .crit_enter = d890uv_rf_lock, .crit_exit = d890uv_rf_unlock, \
		      .delay_ms = hal_delay_ms, .fast = false }
static const rfbus_3w_pins_t pins_chip[2] = { RF_PINS(rf_cs0), RF_PINS(rf_cs1) };
static rfbus_3w_t bus[2];
static wx4818n_t wx[2];
static bool chip_ok[2];

// ---- The chips' init: 0x50 and 0x58 (the driver's), the 0x40 steps, the transceiver words, one 0x47 value on every
// revision, the band table, the end words ----

#define STEPS_40 { 0x40, 0x70E6 }, { 0x40, 0x60FF }, { 0x40, 0x50F4 }, { 0x40, 0x40E8 }, { 0x40, 0x30DC }, \
		 { 0x40, 0x20CD }, { 0x40, 0x10C3 }, { 0x40, 0x00B9 }
// 0x44 low nibble: the receive voice gain, about 0.5 dB a step. FM matches the digital modes; wide sits lower for
// its doubled deviation
#define R44_RX		0x1490u
#define R44_FM_NARROW	0x149Fu
#define R44_FM_WIDE	0x1491u
#define TRX_PRE { 0x41, 0x711A }, { 0x42, 0x4A61 }, { 0x44, R44_RX }, { 0x45, 0x8874 }, { 0x46, 0x006E }
static const rfbus_regval_t trx_pre[] = { STEPS_40, TRX_PRE };
#define R30_SETUP	0x5F6Bu	// 0x30: the setup word, and FM receive by width
#define R30_FM_NARROW	0x5F77u
#define R30_FM_WIDE	0x5F7Fu
static const rfbus_regval_t trx_post[] = {
	{ 0x49, 0x0050 }, { 0x49, 0x1078 }, { 0x49, 0x7034 }, { 0x49, 0xB0CC }, { 0x4D, 0x0000 }, { 0x57, 0xA008 },
	{ 0x5C, 0x0001 }, { 0x5D, 0x8611 }, { 0x5E, 0x0768 }, { 0x5F, 0x0768 }, { 0x60, 0x0300 }, { 0x2A, 0x1081 },
	{ 0x30, R30_SETUP },
};
static const rfbus_regval_t trx_end[] = { { 0x19, 0x0381 }, { 0x59, 0x221C }, { 0x29, 0x1090 }, { 0x56, 0x0000 },
					  { 0x3C, 0x00FC }, { 0x12, 0x20D8 }, { 0x13, 0x00EE } };

// The receive band tables: eight 0x53 words, then 0x42, 0x43 and 0x49, by band (300 MHz) and by whether the channel
// is digital or narrow (sel)
#define B53(a, b, c, d, e, f, g, h) { 0x53, a }, { 0x53, b }, { 0x53, c }, { 0x53, d }, { 0x53, e }, { 0x53, f }, \
				   { 0x53, g }, { 0x53, h }
#define B53_SEL	B53(0x777D, 0x677C, 0x56BB, 0x46BF, 0x34BC, 0x247B, 0x1279, 0x0076)
static const rfbus_regval_t band_uhf_sel[] = { B53_SEL, { 0x42, 0x46A1 }, { 0x43, 0x1A4A }, { 0x49, 0x7036 } };
static const rfbus_regval_t band_uhf[] = { B53(0x773F, 0x673F, 0x567F, 0x463D, 0x363A, 0x2637, 0x1634, 0x00F0),
					   { 0x42, 0x46A1 }, { 0x43, 0x1F4F }, { 0x49, 0x706A } };
static const rfbus_regval_t band_vhf_sel[] = { B53_SEL, { 0x42, 0x46A1 }, { 0x43, 0x1A4A }, { 0x49, 0x7036 },
					       { 0x49, 0x7051 } };
static const rfbus_regval_t band_vhf[] = { B53(0x773F, 0x673F, 0x567F, 0x467F, 0x363A, 0x263A, 0x1634, 0x00F0),
					   { 0x42, 0x46A1 }, { 0x43, 0x1F4F }, { 0x49, 0x706A } };

static void band_tables(wx4818n_t *c, uint32_t hz, bool sel)
{
	if (hz >= MHZ_300) {
		if (sel) {
			rfbus_write_table(c->bus, band_uhf_sel, N_OF(band_uhf_sel));
		} else {
			rfbus_write_table(c->bus, band_uhf, N_OF(band_uhf));
		}
	} else if (sel) {
		rfbus_write_table(c->bus, band_vhf_sel, N_OF(band_vhf_sel));
	} else {
		rfbus_write_table(c->bus, band_vhf, N_OF(band_vhf));
	}
}

// 0x5B from the calibration's code x (bits 2:0 to 15:13, bit 3 to bit 12); the code is not located yet, so 0
static uint16_t r5b(uint8_t x)
{
	return (uint16_t)(((x & 7u) << 13) | ((x & 8u) << 9) | 0x85u);
}

static void chip_init(uint8_t i)
{
	wx4818n_t *c = &wx[i];
	wx4818n_init_t t = { trx_pre, N_OF(trx_pre), 0x27FE, 0x27FE, trx_post, N_OF(trx_post) };
	(void)wx4818n_init(c, &t);
	wx4818n_tune(c, INIT_HZ);
	band_tables(c, INIT_HZ, false);
	rfbus_write_table(c->bus, trx_end, N_OF(trx_end));
	rfbus_write(c->bus, 0x5B, r5b(0));
}

// ---- Calibration ----

#define CAL_MAIN_LEN	0x2Au
#define CAL_BPF		0x18u	// three 16-bit band-pass anchors: 400, 460 and 520 MHz
#define CAL_BATT_OFF	0x26u	// battery offset, 10 mV units around 100
static uint8_t cal_main[CAL_MAIN_LEN];
static bool cal_valid;

// The UHF receive band-pass voltage (DAC channel 1): 13 points 10 MHz apart from 400 MHz, built from three
// calibrated anchors (400, 460, 520 MHz) by straight lines, the step between two anchors a sixth of their difference
#define BPF_POINTS	13u
#define BPF_BASE_HZ	400000000u
#define BPF_STEP_HZ	10000000u
static const uint16_t bpf_default[3] = { 0x1E, 0x87, 0xFF };
static uint16_t bpf[BPF_POINTS];

static void bpf_build(const uint16_t anchor[3])
{
	for (uint32_t seg = 0; seg < 2u; seg++) {
		int8_t step = (int8_t)(((int32_t)anchor[seg + 1u] - (int32_t)anchor[seg]) / 6);
		bpf[seg * 6u] = anchor[seg];
		for (uint32_t i = 1; i < 6u; i++) {
			bpf[seg * 6u + i] = (uint16_t)(bpf[seg * 6u + i - 1u] + step);
		}
	}
	bpf[12] = anchor[2];
}

// The point for hz, between two points by the whole MHz; from the last point up (and below 400 MHz) the last
static uint16_t bpf_value(uint32_t hz)
{
	if (hz < BPF_BASE_HZ) {
		return bpf[BPF_POINTS - 1u];
	}
	uint32_t idx = (hz - BPF_BASE_HZ) / BPF_STEP_HZ;
	if (idx >= BPF_POINTS - 1u) {
		return bpf[BPF_POINTS - 1u];
	}
	uint32_t mhz = (hz - BPF_BASE_HZ) % BPF_STEP_HZ / 1000000u;
	return (uint16_t)((int32_t)bpf[idx] + ((int32_t)bpf[idx + 1u] - (int32_t)bpf[idx]) * (int32_t)mhz / 10);
}

// The VHF front end's tuning code (0x5C bits 11:4), in receive and transmit below 300 MHz: 45 points from three
// calibrated anchors (136, 174 and 225 MHz) in block 1. 136-174 MHz one point per MHz, the step a 38th of the first
// two anchors' difference; 220-225 MHz one per MHz down from the third anchor, the step a sixth of the last two's
#define CAL_VHF		0x100u
#define CAL_VHF_CODE	0x1Eu
#define VC_POINTS	45u
#define VC_174		38u
#define VC_220		39u
static const uint16_t vc_default[3] = { 15, 160, 247 };
static uint8_t vcode[VC_POINTS];

static void vcode_build(const uint16_t a[3])
{
	int32_t step = ((int32_t)a[1] - (int32_t)a[0]) / 38;
	vcode[0] = (uint8_t)a[0];
	for (uint32_t i = 1; i < VC_174; i++) {
		vcode[i] = (uint8_t)(vcode[i - 1u] + step);
	}
	vcode[VC_174] = (uint8_t)a[1];
	vcode[VC_POINTS - 1u] = (uint8_t)a[2];
	step = ((int32_t)a[2] - (int32_t)a[1]) / 6;
	for (uint32_t i = VC_POINTS - 2u; i >= VC_220; i--) {
		vcode[i] = (uint8_t)(vcode[i + 1u] - step);
	}
}

// The code for hz below 300 MHz: between two points by the 100 kHz digit; 174-200 MHz the 174 MHz point, from
// 225 MHz the last
static uint8_t vcode_value(uint32_t hz)
{
	uint32_t base = hz < 200000000u ? 136000000u : 220000000u;
	uint32_t first = hz < 200000000u ? 0u : VC_220;
	uint32_t last = hz < 200000000u ? VC_174 : VC_POINTS - 1u;
	if (hz < base) {
		return vcode[first];
	}
	uint32_t i = first + (hz - base) / 1000000u;
	if (i >= last) {
		return vcode[last];
	}
	uint32_t tenth = (hz - base) / 100000u % 10u;
	return (uint8_t)((int32_t)vcode[i] + ((int32_t)vcode[i + 1u] - (int32_t)vcode[i]) * (int32_t)tenth / 10);
}

// 0x5C: the VHF tuning code in bits 11:4 below 300 MHz, 0 at UHF
static uint16_t r5c(uint32_t hz)
{
	return (uint16_t)(0x1000u | (hz < MHZ_300 ? (uint32_t)vcode_value(hz) << 4 : 0u));
}

static bool cal_try(uint32_t base)
{
	if (!nand_store_read_any(base, cal_main, sizeof cal_main, NULL)) {
		return false;
	}
	for (uint32_t i = 0; i < sizeof cal_main; i++) {
		if (cal_main[i] != 0xFFu) {
			return true;
		}
	}
	return false;
}

// Transmit: block 0 holds the PA base values for the four levels (one byte each from +2, set at the reference point),
// the UHF TX drive (0x31) and the sub-audio levels. Per level a table of PA offsets by frequency, 0x100 apart: 121
// points 1 MHz apart from 400 MHz, the reference at 440 MHz. PA DAC = table[point] + base[level] - table[reference].
// VHF the same from block 1 (bases from +2, the drive at +6, 220 MHz's at +8) and tables from 0x1000: 45 points, 136-175
// MHz one per MHz (the reference at 145 MHz), then 220-224 MHz from point 39, where only the lowest level is used
#define CAL_PA_BASE	0x02u
#define CAL_DRIVE_UHF	0x06u
#define CAL_TONE_CTCSS	0x0Cu
#define CAL_TONE_DCS	0x0Eu
#define PA_LEVELS	4u
#define PA_UHF		0xC00u
#define PA_UHF_N	121u
#define PA_UHF_REF	40u
#define PA_DAC_SHIFT	4u	// the 8-bit value in the 12-bit DAC's top bits
#define PA_VHF		0x1000u
#define PA_VHF_N	45u
#define PA_VHF_REF	9u
#define PA_VHF_220	39u
#define CAL_DRIVE_VHF	0x06u	// in block 1
#define CAL_DRIVE_220	0x08u
#define CAL_VHF_LEN	0x0Au
static uint8_t pa_uhf[PA_LEVELS][PA_UHF_N];
static uint8_t pa_vhf[PA_LEVELS][PA_VHF_N];
static uint8_t cal_vhf[CAL_VHF_LEN];		// block 1's first bytes: the VHF PA bases and drives
static bool pa_vhf_valid;
static bool pa_valid;

static uint16_t cal16(const uint8_t *b, uint32_t off)
{
	return (uint16_t)(b[off] | b[off + 1u] << 8);
}

static bool pa_load(uint32_t base)
{
	for (uint32_t l = 0; l < PA_LEVELS; l++) {
		if (!nand_store_read_any(base + PA_UHF + l * 0x100u, pa_uhf[l], PA_UHF_N, NULL)) {
			return false;
		}
	}
	pa_vhf_valid = pa_uhf[0][PA_UHF_REF] != 0xFFu;	// the UHF tables decide; VHF's own check below
	for (uint32_t l = 0; l < PA_LEVELS && pa_vhf_valid; l++) {
		pa_vhf_valid = nand_store_read_any(base + PA_VHF + l * 0x100u, pa_vhf[l], PA_VHF_N, NULL);
	}
	pa_vhf_valid = pa_vhf_valid && pa_vhf[0][PA_VHF_REF] != 0xFFu &&
		       nand_store_read_any(base + CAL_VHF, cal_vhf, sizeof cal_vhf, NULL) && cal_vhf[CAL_PA_BASE] != 0xFFu;
	return pa_uhf[0][PA_UHF_REF] != 0xFFu;
}

// The crystal trim: the calibration's first word, 2000 = none, a step 1 / 46080012 of the frequency
#define CAL_TRIM	0x00u
#define TRIM_ZERO	2000
#define TRIM_DEN	46080012u

static uint32_t trimmed(uint32_t hz)
{
	if (!cal_valid) {
		return hz;
	}
	int32_t d = (int32_t)cal16(cal_main, CAL_TRIM) - TRIM_ZERO;
	uint32_t step = (uint32_t)((uint64_t)hz * (uint32_t)(d < 0 ? -d : d) / TRIM_DEN);
	return d < 0 ? hz - step : hz + step;
}

#define PA_DAC_MAX	4095u	// the DAC's 12 bits
// The PA drive set over the debug link for the next transmission (power calibration; hal_radio_t.tx_drive), 0 = the
// level's. Any task sets it; tx_off clears it
static volatile uint16_t drive_override;
// An FM transmission's top level drive at its frequency (hal_radio_t.tx_drive_top), 0 otherwise
static volatile uint16_t fm_top;
// The PA DAC an FM transmission holds now: the key-down ramps from it
static volatile uint16_t fm_dac;

// Ramps start at this part of the bottom level's drive, just under the PA's knee, so the ramp time is spent where the
// drive moves the output
#define PA_BASE_PART(d)	((uint16_t)((uint32_t)(d) * 3u / 4u))
// An FM transmission's ramp start (PA_BASE_PART at its frequency)
static uint16_t fm_base;

// The FM key-up and key-down ramp of the PA DAC (apc_ramp.h): 0 to fm_base in PA_TAIL_STEPS, then fm_base to the
// target in PA_RAMP_STEPS; key-down runs it backwards, so the PA never switches at the knee's drive
#define PA_TAIL_STEPS	50u
#define PA_RAMP_STEPS	250u
#define PA_RAMP_STEP_US	10u

static void pa_ramp(uint16_t target, bool up)
{
	uint16_t base = fm_base < target ? fm_base : 0u;
	for (uint16_t k = 0; k <= PA_TAIL_STEPS + PA_RAMP_STEPS; k++) {
		uint16_t i = up ? k : (uint16_t)(PA_TAIL_STEPS + PA_RAMP_STEPS - k);
		uint16_t v = i < PA_TAIL_STEPS ? apc_ramp_level(base, i, PA_TAIL_STEPS)
			: (uint16_t)(base + apc_ramp_level((uint16_t)(target - base), (uint16_t)(i - PA_TAIL_STEPS), PA_RAMP_STEPS));
		mcu_dac_write(DAC_PA, v);
		hal_delay_us(PA_RAMP_STEP_US);
	}
}

// The PA DAC for hz at a level, 0 where the calibration has no point for hz
static uint16_t pa_dac(uint32_t hz, uint8_t level)
{
	if (!pa_valid) {
		return 0;
	}
	if (level >= PA_LEVELS) {
		level = PA_LEVELS - 1u;
	}
	const uint8_t *t, *base;
	uint32_t i, ref;
	if (hz >= MHZ_300) {
		if (hz < 400000000u || (i = (hz - 400000000u) / 1000000u) >= PA_UHF_N) {
			return 0;
		}
		t = pa_uhf[level];
		base = cal_main;
		ref = PA_UHF_REF;
	} else {
		if (!pa_vhf_valid) {
			return 0;
		}
		if (hz >= 136000000u && hz < 175000000u) {
			i = (hz - 136000000u) / 1000000u;
		} else if (hz >= 220000000u && hz < 225000000u) {
			i = PA_VHF_220 + (hz - 220000000u) / 1000000u;
			level = 0;
		} else {
			return 0;
		}
		t = pa_vhf[level];
		base = cal_vhf;
		ref = PA_VHF_REF;
	}
	int32_t v = (int32_t)t[i] + base[CAL_PA_BASE + level] - t[ref];
	if (v <= 0 || v > 0xFF) {
		return 0;
	}
	return (uint16_t)((uint32_t)v << PA_DAC_SHIFT);
}

#if CONFIG_AM_RX
// The air band block: the floor of the receiver's 0xEC reading (the squelch), the first S-meter step of its 0xEA
// reading, and the tracking code's three points (16-bit, 108, 127 and 145 MHz)
#define CAL_AM		0x200u
#define CAL_AM_CARRIER	0x00u
#define CAL_AM_LEVEL	0x01u
#define CAL_AM_TRACK	0x04u
#define CAL_AM_LEN	0x0Au
static uint8_t cal_am[CAL_AM_LEN];
static uint8_t am_track[3];
static bool am_cal_valid;

static void cal_am_load(uint32_t base)
{
	am_cal_valid = base != 0u && nand_store_read_any(base + CAL_AM, cal_am, sizeof cal_am, NULL) &&
		       cal_am[CAL_AM_CARRIER] != 0xFFu && cal16(cal_am, CAL_AM_TRACK) != 0xFFFFu;
	for (uint32_t i = 0; i < 3u; i++) {
		am_track[i] = (uint8_t)cal16(cal_am, CAL_AM_TRACK + 2u * i);
	}
}
#endif

static void cal_load(void)
{
	uint32_t cal_base = cal_try(D890UV_NAND_CAL_A) ? D890UV_NAND_CAL_A
			    : cal_try(D890UV_NAND_CAL_B) ? D890UV_NAND_CAL_B : 0u;
	cal_valid = cal_base != 0u;
	pa_valid = cal_valid && (pa_load(D890UV_NAND_CAL_A) || pa_load(D890UV_NAND_CAL_B));
	uint16_t anchor[3] = { bpf_default[0], bpf_default[1], bpf_default[2] };
	if (cal_valid) {
		d890uv_battery_offset((int16_t)(((int16_t)cal_main[CAL_BATT_OFF] - 100) * 10));
		for (uint32_t i = 0; i < 3u; i++) {
			anchor[i] = (uint16_t)(cal_main[CAL_BPF + 2u * i] | cal_main[CAL_BPF + 2u * i + 1u] << 8);
		}
	}
	bpf_build(anchor);
	uint8_t v[6];
	uint16_t va[3] = { vc_default[0], vc_default[1], vc_default[2] };
	if (cal_valid && nand_store_read_any(cal_base + CAL_VHF + CAL_VHF_CODE, v, sizeof v, NULL) &&
	    cal16(v, 0) != 0xFFFFu) {
		for (uint32_t i = 0; i < 3u; i++) {
			va[i] = cal16(v, 2u * i);
		}
	}
	vcode_build(va);
#if CONFIG_AM_RX
	cal_am_load(cal_base);
#endif
}

// ---- Outputs: LEDs, path switches, the transmitter held off ----

void d890uv_rf_safe(void)
{
	fm_top = 0u;		// before the PA goes off: a PA drive sweep's write after this is undone (pa_sweep_gate)
#if CONFIG_AIR
	line_tap_pa_cancel();	// first: a pending PA turn-on can't follow this
#endif
#if D890UV_TAP_TX
	sample_tap_tx_stop();	// before the PA: PB9 at its center, no samples into a transmitter being switched off
#endif
	GPIOA->BSRR = (uint32_t)MASK_OF(PIN_PA_ENABLE) << 16;
	GPIOE->BSRR = (uint32_t)MASK_OF(PIN_TX_GATE) << 16;
	if (mcu_dac_clocked()) {
		mcu_dac_write(DAC_PA, 0);
	}
}

void board_rf_safe(void)
{
	d890uv_rf_safe();
}

void d890uv_leds_off(void)
{
	mcu_pin_write(PIN_LED_RED, false);
	mcu_pin_write(PIN_LED_E3, false);
	mcu_pin_write(PIN_LED_E4, false);
}

// Red PE5, green PE4, blue PE3
void d890uv_led(uint8_t which, bool on)
{
	if (which == LED_RED) {
		mcu_pin_write(PIN_LED_RED, on);
	} else if (which == LED_GREEN) {
		mcu_pin_write(PIN_LED_E4, on);
	} else {
		mcu_pin_write(PIN_LED_E3, on);
	}
}

// A Bluetooth hands-free path (d890uv_bt_route): PA1 takes the option board's audio, in every state, and the speaker
// plays only with local set. Written from the input task, read here
static volatile uint8_t bt_path;	// BT_ROUTE_*, 0 none
static volatile bool bt_local;
static uint8_t mux_now = MUX_DEFAULT;

static void mux_set(uint8_t state)
{
	uint8_t v = mux_states[state];
	mux_now = state;
	mcu_pin_write(PIN_MUX_A1, (v & 0x10u) != 0 || bt_path != 0u);
	mcu_pin_write(PIN_MUX_E0, (v & 0x08u) != 0);
	mcu_pin_write(PIN_MUX_D2, (v & 0x04u) != 0);
	mcu_pin_write(PIN_MUX_D1, (v & 0x02u) != 0);
	mcu_pin_write(PIN_MUX_D0, (v & 0x01u) != 0);
}

// ---- The speaker level device (7-bit 0x2E on the I2C pins): one byte at register 0, 0 = silent ----

#define VOL_ADDR	0x2Eu
// The level code for each of 16 knob steps, step 0 silent
static const uint8_t vol_codes[16] = { 0x00, 0x01, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
				       0x09, 0x0A, 0x0C, 0x0E, 0x10, 0x12, 0x14, 0x16 };

static void i2c_scl(bool high) { mcu_pin_write(PIN_I2C_SCL, high); }
// SDA is released to the input's pull-up and driven only low
static void i2c_sda(bool high)
{
	if (high) {
		mcu_pin_in(PIN_I2C_SDA, MCU_PULL_UP);
	} else {
		mcu_pin_out(PIN_I2C_SDA, false, false);
	}
}
static bool i2c_sda_in(void) { return mcu_pin_read(PIN_I2C_SDA); }

static const i2c_gpio_t i2c = {
	.scl = i2c_scl, .sda = i2c_sda, .sda_in = i2c_sda_in, .delay_us = hal_delay_us, .half_us = 5,
};

static void level_write(uint8_t percent)
{
	uint8_t step = percent == 0 ? 0 : (uint8_t)(1u + (uint32_t)(percent > 100 ? 100 : percent - 1u) * 15u / 100u);
	const uint8_t msg[2] = { 0, vol_codes[step] };
	(void)i2c_gpio_write(&i2c, VOL_ADDR, msg, sizeof(msg));
}

static bool beeping;		// beep_tone(): a beep holds the speaker and the level device
static uint8_t vol_pct;		// the receiver's level, set again after a beep

static bool spk_amp(void);

static void volume(uint8_t percent)
{
	vol_pct = percent;
	mcu_pin_write(PIN_SPK_AMP, spk_amp());
	if (!beeping) {
		level_write(percent);
	}
}

#if KT_USED
// ---- The KTMicro receiver on the same bus ----

#define KT_TRIES	3u	// tries for a refused address
#define KT_LEVEL	0x1Du	// the receiver's level while it plays, in AM and FM; the level device sets the loudness

static ktamfm_t kt;
static bool kt_present;			// the receiver answered at init
static uint8_t kt_level_out = 0xFFu;	// the receiver's level as written; 0xFF unknown
static bool kt_path;			// chip 1's line 1 and PC7 low: the speaker takes the receiver's audio
static uint8_t kt_r1, kt_r2;		// the last readings, for the view: AM 0xEA and 0xEC, FM signal and SNR

static bool kt_read(uint8_t reg, uint8_t *val)
{
	for (uint32_t i = 0; i < KT_TRIES; i++) {
		if (i2c_gpio_write_read(&i2c, KTAMFM_I2C_ADDR, &reg, 1, val, 1)) {
			return true;
		}
	}
	return false;
}

static bool kt_write(uint8_t reg, uint8_t val)
{
	uint8_t b[2] = { reg, val };
	for (uint32_t i = 0; i < KT_TRIES; i++) {
		if (i2c_gpio_write(&i2c, KTAMFM_I2C_ADDR, b, sizeof(b))) {
			return true;
		}
	}
	return false;
}

// The receiver's waits (50 ms the longest) sleep once the scheduler runs; init's spin
static void kt_delay(uint32_t us)
{
	if (us >= 1000u && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		vTaskDelay(pdMS_TO_TICKS((us + 999u) / 1000u));
	} else {
		hal_delay_us(us);
	}
}

static const ktamfm_bus_t kt_bus = { .read = kt_read, .write = kt_write, .delay_us = kt_delay };
#endif

// ---- hal_radio_t ----

static radio_mode_t mode;
#if CONFIG_DMR
static void burst_init(void);
#endif
static bool tuned;
static uint32_t rx_hz;		// the receiver's channel while tuned
static radio_bw_t rx_bw;	// the last rx() settings, which tx_off() goes back to
static subtone_t rx_tone;
static bool rx_tone_set;

#if CONFIG_AM_RX
static bool am_on;		// rx_am() took the channel: chip 1 is the LO, chip 0 off, the receiver in AM
#define AM_ON		am_on
static bool am_leave(bool sleep);
#else
#define AM_ON		false
#define am_leave(sleep)	false
#endif
#if CONFIG_BCAST_FM
static bool bc_on;		// the core powered the broadcast receiver: the receiver is in FM
static bool bc_audio;		// the core plays it
static bool bc_silent;		// the core's broadcast volume is 0
#define BC_ON		bc_on
#define BC_HEARD	(bc_on && bc_audio && !bc_silent)
#if CONFIG_AM_RX
static void bc_restore(void);
#endif
#else
#define BC_ON		false
#define BC_HEARD	false
#endif
#define KT_ROUTE	(AM_ON || BC_ON)	// the speaker's source is the KTMicro receiver

// RSSI correction, measured on the SDR bench with the front end tuned (0x5C, the band-pass voltage) and a calibrated
// source: linear within 0.5 dB from -110 to -65 dBm on both bands. 220 MHz not measured: the 174 MHz value carried up
static const rssi_cal_t rssi_cal[] = {
	{ 136, -9 }, { 146, -12 }, { 155, -13 }, { 164, -10 }, { 174, -11 },
	{ 400, -13 }, { 420, -15 }, { 440, -14 }, { 460, -13 }, { 480, -12 },
};
static tone_type_t rx_tone_type;	// passed on to the chip as a wx4818n_tone_t
_Static_assert(TONE_NONE == (int)WX4818N_TONE_NONE && TONE_CTCSS == (int)WX4818N_TONE_CTCSS &&
	       TONE_DCS == (int)WX4818N_TONE_DCS && TONE_DCS_INV == (int)WX4818N_TONE_DCS_INV,
	       "the core's tone types match the chip's");

// Chip 0's GPIO lines, one per 0x52 write (value | line << 12 | 0x40): the receive band path sets lines 0 and 4 high and
// 6 and 7 low at UHF, the other way round at VHF; line 3 goes high at UHF at the key-up
#define R52(line, on)	(uint16_t)(((on) ? 1u : 0u) | (line) << 12 | 0x40u)

#if CONFIG_GPS
// The GPS module's supply: chip 1's output 6, high = on. The GPS task may ask before the chips are set up: init()
// writes what was asked last
#define R52_GPS		6u
static bool gps_power, gps_line_ready;	// under the bus lock

void d890uv_gps_power(bool on)
{
	d890uv_bus_lock();
	gps_power = on;
	if (gps_line_ready) {
		rfbus_write(wx[1].bus, 0x52, R52(R52_GPS, on));
	}
	d890uv_bus_unlock();
}
#endif

static void init(void)
{
	mcu_pin_out(PIN_PA_ENABLE, false, false);
	mcu_pin_out(PIN_TX_GATE, false, false);
	mcu_pin_in(PIN_TX_ACTIVE, MCU_PULL_DOWN);
#if CONFIG_DMR
	burst_init();
#endif
	mcu_dac_init(DAC_PA);
	mcu_dac_init(DAC_BPF);
	mcu_pin_out(PIN_LED_RED, false, false);
	mcu_pin_out(PIN_LED_E3, false, false);
	mcu_pin_out(PIN_LED_E4, false, false);
	mcu_pin_out(PIN_MUX_A1, false, false);
	mcu_pin_out(PIN_MUX_E0, false, false);
	mcu_pin_out(PIN_MUX_D2, false, false);
	mcu_pin_out(PIN_MUX_D1, false, false);
	mcu_pin_out(PIN_MUX_D0, false, false);
	mux_set(MUX_DEFAULT);
	mcu_pin_out(PIN_SPK_AMP, false, false);
	mcu_pin_out(PIN_I2C_SCL, true, false);
	i2c_sda(true);
	i2c_gpio_recover(&i2c);
	volume(0);
#if KT_USED
	// The receiver in standby until AM or broadcast FM takes it
	ktamfm_attach(&kt, &kt_bus);
	kt_present = ktamfm_probe(&kt);
	if (kt_present) {
		(void)ktamfm_sleep(&kt);
	}
#endif
	mcu_pin_out(PIN_RF_CS0, true, false);
	mcu_pin_out(PIN_RF_CS1, true, false);
	mcu_pin_out(PIN_RF_SCLK, false, false);
	cal_load();
	for (uint8_t i = 0; i < 2u; i++) {
		rfbus_3w_attach_lsb(&bus[i], &pins_chip[i]);
		chip_ok[i] = wx4818n_probe(&bus[i].bus, 3);
		wx4818n_attach(&wx[i], &bus[i].bus, false);
		if (chip_ok[i]) {
			chip_init(i);
			wx4818n_audio_out(&wx[i], false);	// silent until audio() opens chip 0's
		}
	}
	// Chip 1's line 0 picks the receiver whose audio reaches the ADC tap on PC0: low chip 0's (high, its state from
	// power-on, chip 1's, which stays off)
	if (chip_ok[1]) {
		rfbus_write(wx[1].bus, 0x52, R52(0u, false));
#if CONFIG_GPS
		d890uv_bus_lock();
		gps_line_ready = true;
		d890uv_gps_power(gps_power);
		d890uv_bus_unlock();
#endif
	}
}

static void set_mode(radio_mode_t m)
{
	(void)am_leave(true);
	mode = m;
}

static bool in_band(uint32_t hz)
{
	for (uint8_t i = 0; i < board.band_count; i++) {
		if (hz >= board.bands[i].lo_hz && hz <= board.bands[i].hi_hz) {
			return true;
		}
	}
	return false;
}



static bool to_baseband(void)
{
	return mode == RADIO_MODE_DMR;
}

static void band_lines(wx4818n_t *c, bool uhf)
{
	rfbus_write(c->bus, 0x52, R52(0u, uhf));
	rfbus_write(c->bus, 0x52, R52(6u, !uhf));
	rfbus_write(c->bus, 0x52, R52(7u, !uhf));
	rfbus_write(c->bus, 0x52, R52(4u, uhf));
	// Line 1 steers the receiver's audio: low into the baseband's input (DMR), high away from it
	rfbus_write(c->bus, 0x52, R52(1u, !to_baseband()));
}

// A key-up lowers the band's receive line (line 0 UHF, line 6 VHF): high, the transmitter puts out no carrier.
// band_lines() raises it again when the receiver is tuned
static void tx_lines(wx4818n_t *c, bool uhf)
{
	rfbus_write(c->bus, 0x52, R52(uhf ? 0u : 6u, false));
}

static void audio_route(void);

// A host audio session (USRP) reads FM from PC0, whose ADC range ends near 0.6 kHz deviation under FM's matched words.
// The digital receive words with 0x30 bit 4 clear take it 21.6 dB lower, linear past 5 kHz. The speaker gets the same
// drop, which is fine: a host session and the speaker never play together
#if CONFIG_NET_USRP
static volatile bool host_level;	// set by the stream task
static bool host_level_set;		// what the chip has: the radio task writes the words (status)
#else
#define host_level	false
#endif
#define R30_FM_HOST_OFF	0x0010u

static void fm_rx_words(wx4818n_t *c, bool wide)
{
	bool h = host_level;	// one value for all three words
#if CONFIG_NET_USRP
	host_level_set = h;
#endif
	rfbus_write(c->bus, 0x48, h ? WX4818N_R48_WIDE : WX4818N_R48_NARROW);
	wx4818n_enables(c, (wide ? R30_FM_WIDE : R30_FM_NARROW) & (h ? ~R30_FM_HOST_OFF : 0xFFFFu));
	rfbus_write(c->bus, 0x44, h ? R44_RX : wide ? R44_FM_WIDE : R44_FM_NARROW);
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *t)
{
	(void)am_leave(true);
	if (!chip_ok[0] || !in_band(hz)) {
		return false;
	}
	bool digital = mode == RADIO_MODE_DMR;
	bool wide = bw == RADIO_BW_25K && !digital;
	wx4818n_t *c = &wx[0];
	rx_tone_type = digital || t == NULL ? TONE_NONE : (tone_type_t)t->type;
	d890uv_rf_safe();
	wx4818n_run(c, WX4818N_RUN_OFF);
	mux_set(digital ? MUX_DMR_RX : MUX_DEFAULT);
	wx4818n_path(c, false, digital);
	wx4818n_mode(c, digital);
	wx4818n_tune(c, trimmed(hz));
	// FM keeps 0x082E on both widths: 0x30 picks the receive bandwidth. The expander stays off: senders without a
	// compressor (most) lost their quiet syllables to it. P25 and NXDN keep the words their demodulator levels were
	// set against
	bool fm = mode == RADIO_MODE_FM;
	if (fm) {
		fm_rx_words(c, wide);
	} else {
		rfbus_write(c->bus, 0x48, digital || wide ? WX4818N_R48_DIGITAL : WX4818N_R48_NARROW);
		wx4818n_enables(c, R30_SETUP);
		rfbus_write(c->bus, 0x44, R44_RX);
	}
	wx4818n_compander(c, false, false);
	// FM takes the full band set on both bandwidths; the narrow set (0x43 0x1A4A, 0x49 0x7036) is a narrow digital
	// channel's
	band_tables(c, hz, digital);
	band_lines(c, hz >= MHZ_300);
	mcu_dac_write(DAC_BPF, (uint16_t)(bpf_value(hz) << PA_DAC_SHIFT));
	if (hz < MHZ_300) {
		rfbus_write(c->bus, WX4818N_REG_OUT, r5c(hz));
	}
	wx4818n_rx_tone(c, (wx4818n_tone_t)rx_tone_type, t != NULL ? t->value : 0);
	// Direct conversion: the spectrum is never reversed, so DMR takes the normal polarity on both bands
	rfbus_write(c->bus, 0x29, WX4818N_POL_NORMAL);
	wx4818n_rx_on_direct(c, hz);
	tuned = true;
	rx_hz = hz;
	rx_bw = bw;
	rx_tone_set = t != NULL;
	if (t != NULL) {
		rx_tone = *t;
	}
	audio_route();
	return true;
}

// FM transmit on chip 0: the transmitter off, the microphone's path, frequency, bandwidth word, band table, the
// microphone words, drive and sub-audio level, the output stage, the tone, the key-up (VCO range, 0x2B, 0x56 = 2), the
// band line (chip GPIO 3: high at UHF), then the TX gate, the PA level and the PA enable
static void beep_tone(uint16_t hz, uint8_t level);
static void audio(bool on);

#define MUX_TX_MIC	6u	// FM voice: the baseband's line output (the microphone through its codec) in
// FM voice: the microphone's input words by bandwidth (0x10; 0x11 and 0x18 the same for both), the hardware's own.
// A wide channel also opens the compander pair (0x1A/0x1B) and doubles the sub-audio level; the bandwidth word
// (0x48) stays
#define R10_MIC_NARROW	0xA3A3u
#define R10_MIC_WIDE	0xA391u
#define R11_MIC		0x0000u
#define R18_MIC		0x0068u
// An air transmission: PB9 into the modulator with the line words (WX4818N_R1x_LINE) from the key-up; drive two
// coarse steps up (the line stays linear)
#define AIR_DRIVE_STEP	0x0200u
// The drive's low byte above calibration that evens the sidebands (mask E) and the symbol levels
#define AIR_DRIVE_FINE	110u
#define R19_TX		0x03A5u		// the analog mode's 0x19 with bit 2 set
static bool keyed;
#if CONFIG_APRS_RX
// The option board decodes chip 0's audio output. Full deviation tones read as noise long enough to close the squelch
// inside a packet, so while APRS receive runs the output stays on and only the amplifier follows the squelch
static bool aprs_open;
#else
#define aprs_open	false
#endif
static bool tx_line;		// keyed with PB9 into the modulator (MUX_TX_TAP): APRS's tones, an air session
static bool tx_wide;		// an FM transmission on a 25 kHz channel: the wide compander pair for the microphone
static bool tx_dcs;		// the transmission's tone is DCS: tx_tail() sends the turn-off
static uint16_t tx_lvl;		// its sub-audio level
static uint16_t tx_drive;	// its calibrated drive (0x31)

#if CONFIG_DMR
// ---- DMR: the PA per burst ----
// The baseband's burst line (PD6, high while a burst is on the air, EXTI 6, both edges) starts each burst. The line
// rises BURST_LEAD_US before the first symbol and falls shortly after the last, so a PA switched by the edges
// alone starts outside the 1.25 ms guard with a hard step. TIM7 ticks every BURST_STEP_US from the rise and ramps the
// PA DAC (apc_ramp.h) up inside the guard ahead of the first symbol and down after the last; the fall only cuts a
// burst that ends early (key-down). Chip 0 stays keyed for the whole call, its output stage (0x5C) off between bursts:
// TIM5, started at each rise, turns it off after the down ramp and on again ahead of the next burst (a burst every
// 60 ms). TIM5 sits under the RF bus lock's mask, so its writes never split a task's transfer
#define BURST_LINE		(1u << 6)
#define BURST_IRQ_PRIORITY	3
#define BURST_TIM		7u
#define BURST_STEP_US		10u
#define BURST_LEAD_US		1800u	// burst line rise to the first symbol
#define BURST_SYMBOLS_US	27500u	// first symbol to the end of the last
#define BURST_UP_US		800u	// ramp up
#define BURST_UP_DELAY_US	350u	// rise to the ramp's start; early, as the PA output lags the drive
#define BURST_DOWN_US		1100u	// ramp down, from the end of the last symbol
#define BURST_TAIL_US		500u	// then the ramps' start to 0 before the PA switches off: a switch at that drive
					// splatters at the low levels
#define BURST_UP_START		(BURST_UP_DELAY_US / BURST_STEP_US)
#define BURST_UP_STEPS		(BURST_UP_US / BURST_STEP_US)
#define BURST_DOWN_START	((BURST_LEAD_US + BURST_SYMBOLS_US) / BURST_STEP_US)
#define BURST_DOWN_STEPS	(BURST_DOWN_US / BURST_STEP_US)
#define BURST_TAIL_STEPS	(BURST_TAIL_US / BURST_STEP_US)
#define GAP_TIM			5u
#define GAP_IRQ_PRIORITY	(configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY + 1)
#define GAP_PERIOD_US		60000u	// one burst every two slots
#define GAP_ON_LEAD_US		500u	// the output stage on this long ahead of the next rise
#define GAP_OFF_AT_US		((BURST_DOWN_START + BURST_DOWN_STEPS + BURST_TAIL_STEPS) * BURST_STEP_US + 50u)
#define GAP_T			MCU_TIM(GAP_TIM)
static volatile bool burst_keyed;	// from the key-up until tx_off(): a late edge can only switch the PA off
static volatile uint16_t burst_dac;
static volatile uint16_t burst_base;	// the ramps' start (PA_BASE_PART), under burst_dac
static volatile uint32_t burst_edges;	// level changes seen, never reset (the modem's burst_edges)
static volatile uint32_t burst_count;	// rising edges while keyed
static volatile uint32_t burst_key_ms;	// the key-up's time, for d890uv_dmr_keyed_ms()
static volatile bool burst_level;
static uint16_t burst_tick;		// TIM7 ticks since the burst line rose
static uint16_t burst_down;		// the tick the ramp down starts at
static uint16_t burst_skip;		// down ramp steps skipped: a burst cut short enters the ramp part way
static uint16_t burst_now;		// the PA DAC written last
static volatile uint16_t gap_out;	// chip 0's 0x5C while a burst is on the air; 0 = no gap switching
static volatile bool gap_want_on;	// what TIM5 last asked of the output stage
static bool gap_is_on;			// what chip 0's output stage is now (TIM5 only)

#define BURST_T			MCU_TIM(BURST_TIM)

static void burst_gate(bool on)
{
	if (on) {
		GPIOE->BSRR = (uint32_t)MASK_OF(PIN_TX_GATE);
		GPIOA->BSRR = (uint32_t)MASK_OF(PIN_PA_ENABLE);
	} else {
		GPIOA->BSRR = (uint32_t)MASK_OF(PIN_PA_ENABLE) << 16;
		GPIOE->BSRR = (uint32_t)MASK_OF(PIN_TX_GATE) << 16;
	}
}

static void burst_dac_set(uint16_t v)
{
	burst_now = v;
	mcu_dac_write(DAC_PA, v);
}

// The drive at step i of an n-step ramp from burst_base to burst_dac
static uint16_t burst_ramp(uint16_t i, uint16_t n)
{
	return (uint16_t)(burst_base + apc_ramp_level((uint16_t)(burst_dac - burst_base), i, n));
}

static void burst_tim_stop(void)
{
	MCU_TIM_CR1(BURST_T) &= ~MCU_TIM_CR1_CEN;
	MCU_TIM_SR(BURST_T) = 0;
	NVIC_ClearPendingIRQ(MCU_TIM7_IRQn);
}

// The PA off at once: key-down, a disarm, a burst line that fell outside a ramp
static void burst_cut(void)
{
	burst_tim_stop();
	burst_gate(false);
	if (mcu_dac_clocked()) {
		burst_dac_set(0);
	}
}

void MCU_TIM7_HANDLER(void);
void MCU_TIM7_HANDLER(void)
{
	MCU_TIM_SR(BURST_T) = 0;
	uint16_t t = ++burst_tick;

	if (t < BURST_UP_START) {
		return;
	}
	if (t < burst_down) {
		if (t <= BURST_UP_START + BURST_UP_STEPS) {
			burst_dac_set(burst_ramp((uint16_t)(t - BURST_UP_START), BURST_UP_STEPS));
		}
		return;
	}
	uint16_t i = (uint16_t)(t - burst_down + burst_skip);
	if (i < BURST_DOWN_STEPS) {
		burst_dac_set(burst_ramp((uint16_t)(BURST_DOWN_STEPS - i), BURST_DOWN_STEPS));
		return;
	}
	i = (uint16_t)(i - BURST_DOWN_STEPS);
	if (i < BURST_TAIL_STEPS) {
		burst_dac_set(apc_ramp_level(burst_base, (uint16_t)(BURST_TAIL_STEPS - i), BURST_TAIL_STEPS));
		return;
	}
	burst_cut();
}

static void burst_start(void)
{
	burst_tick = 0;
	burst_down = BURST_DOWN_START;
	burst_skip = 0;
	burst_dac_set(0);
	burst_gate(true);
	MCU_TIM_CNT(BURST_T) = 0;
	MCU_TIM_SR(BURST_T) = 0;
	MCU_TIM_CR1(BURST_T) |= MCU_TIM_CR1_CEN;
}

// The line fell: a burst cut short (key-down) ramps down from where it is now; one that ran its length is already
// ramping down on the timer, past the line
static void burst_fall(void)
{
	if (!(MCU_TIM_CR1(BURST_T) & MCU_TIM_CR1_CEN)) {
		burst_cut();
		return;
	}
	if (burst_now == 0u) {
		burst_cut();
	} else if (burst_tick + 1u < burst_down) {
		// Enter the down ramp at the first step at or under the level on air, so the PA never steps up
		uint16_t i = 0;
		while (i < BURST_DOWN_STEPS && burst_ramp((uint16_t)(BURST_DOWN_STEPS - i), BURST_DOWN_STEPS) > burst_now) {
			i++;
		}
		burst_down = (uint16_t)(burst_tick + 1u);
		burst_skip = i;
	}
}

// TIM5: CC1 = the burst is over (output off), update = the next one is near (output on). Also pended by each rise
void MCU_TIM5_HANDLER(void);
void MCU_TIM5_HANDLER(void)
{
	uint32_t sr = MCU_TIM_SR(GAP_T);
	MCU_TIM_SR(GAP_T) = 0;
	if (sr & MCU_TIM_SR_CC1IF) {
		gap_want_on = false;
	}
	if (sr & MCU_TIM_SR_UIF) {
		gap_want_on = true;
	}
	bool on = gap_want_on;
	if (burst_keyed && gap_out != 0u && on != gap_is_on) {
		rfbus_write(wx[0].bus, WX4818N_REG_OUT, on ? gap_out : 0u);
		gap_is_on = on;
	}
}

static void gap_start(void)
{
	MCU_TIM_CR1(GAP_T) &= ~MCU_TIM_CR1_CEN;
	MCU_TIM_CNT(GAP_T) = 0;
	MCU_TIM_SR(GAP_T) = 0;
	MCU_TIM_CR1(GAP_T) |= MCU_TIM_CR1_CEN;
	// Always pended: a TIM5 handler this edge preempted may still write the output off after it
	gap_want_on = true;
	NVIC_SetPendingIRQ(MCU_TIM5_IRQn);
}

static void gap_stop(void)
{
	MCU_TIM_CR1(GAP_T) &= ~MCU_TIM_CR1_CEN;
	MCU_TIM_SR(GAP_T) = 0;
	NVIC_ClearPendingIRQ(MCU_TIM5_IRQn);
}

void EXTI6_IRQHandler(void);
void EXTI6_IRQHandler(void)
{
	mcu_exti_clear(BURST_LINE);
	bool level = mcu_pin_read(PIN_TX_ACTIVE);

	if (level != burst_level) {
		burst_level = level;
		burst_edges++;
	}
	if (level && burst_keyed) {
		burst_count++;
		burst_start();
		gap_start();
	} else if (!level && burst_keyed) {
		burst_fall();
	} else {
		burst_cut();
	}
}

static void burst_init(void)
{
	mcu_exti_route(GPIOD, 6);
	mcu_exti_disable(BURST_LINE);
	mcu_exti_both_edges(BURST_LINE);
	mcu_exti_clear(BURST_LINE);
	NVIC_SetPriority(MCU_EXTI_IRQn(6), BURST_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_EXTI_IRQn(6));
	mcu_tim_clock_on(BURST_TIM);
	MCU_TIM_CR1(BURST_T) = MCU_TIM_CR1_URS;
	MCU_TIM_PSC(BURST_T) = u5_pclk_hz() / 1000000u - 1u;
	MCU_TIM_ARR(BURST_T) = BURST_STEP_US - 1u;
	MCU_TIM_EGR(BURST_T) = MCU_TIM_EGR_UG;	// load the prescaler now
	MCU_TIM_SR(BURST_T) = 0;
	MCU_TIM_DIER(BURST_T) = MCU_TIM_DIER_UIE;
	NVIC_SetPriority(MCU_TIM7_IRQn, BURST_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_TIM7_IRQn);
	mcu_tim_clock_on(GAP_TIM);
	MCU_TIM_CR1(GAP_T) = MCU_TIM_CR1_URS | MCU_TIM_CR1_OPM;
	MCU_TIM_PSC(GAP_T) = u5_pclk_hz() / 1000000u - 1u;
	MCU_TIM_ARR(GAP_T) = GAP_PERIOD_US - GAP_ON_LEAD_US;
	MCU_TIM_CCR1(GAP_T) = GAP_OFF_AT_US;
	MCU_TIM_EGR(GAP_T) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(GAP_T) = 0;
	MCU_TIM_DIER(GAP_T) = MCU_TIM_DIER_UIE | MCU_TIM_DIER_CC1IE;
	NVIC_SetPriority(MCU_TIM5_IRQn, GAP_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_TIM5_IRQn);
}

static void burst_arm(uint16_t dac, uint16_t base, uint16_t out)
{
	burst_dac = dac;
	burst_base = base < dac ? base : 0u;
	gap_out = out;
	gap_is_on = true;
	gap_want_on = true;
	mcu_exti_clear(BURST_LINE);
	__disable_irq();
	burst_level = mcu_pin_read(PIN_TX_ACTIVE);
	burst_keyed = true;
	burst_key_ms = hal_millis();
	mcu_exti_enable(BURST_LINE);
	__enable_irq();
}

uint32_t d890uv_dmr_keyed_ms(void)
{
	return burst_keyed ? hal_millis() - burst_key_ms + 1u : 0u;
}

// Only an armed burst cuts the PA: an FM transmission's key-down ramps it down after this
static void burst_disarm(void)
{
	bool armed = burst_keyed;
	burst_keyed = false;
	__DSB();
	mcu_exti_disable(BURST_LINE);
	mcu_exti_clear(BURST_LINE);
	if (armed) {
		burst_cut();
	}
	gap_stop();
}

uint32_t d890uv_burst_edges(void)
{
	return burst_edges;
}

uint32_t d890uv_burst_count(void)
{
	return burst_count;
}

#define R10_DMR_TX	0xA094u
#define R11_DMR_TX	0x043Eu
// The drive (0x31) for DMR: its low byte trims the outer deviation to the nominal 1944 Hz, per band (one step is about
// 7 Hz at UHF). At nominal the 12.5 kHz adjacent-channel power sits at about -60.5 dBc, at the limit
#define R31_DMR_TX_UHF	0x145Au
#define R31_DMR_TX_VHF	0x1460u

static uint32_t dmr_tx_hz;	// the last dmr_tx, for dmr_wake_listen to key again with
static uint16_t dmr_tx_dac;
static bool dmr_listen_first;	// dmr_wake_listen(true) before tx(): the next DMR tx() only arms
static bool dmr_armed;		// that tx() armed: dmr_wake_listen(false) keys, tx_off() has nothing to undo

// Chip 0 keyed in its digital set (no tone, no compander) for the call; the PA is the bursts'
static bool dmr_tx(uint32_t hz, uint16_t dac)
{
	wx4818n_t *c = &wx[0];

	dmr_tx_hz = hz;
	dmr_tx_dac = dac;
	dmr_armed = false;

	if (beeping) {
		beep_tone(0, 0);
	}
	audio(false);
	burst_disarm();
	d890uv_rf_safe();
	wx4818n_run(c, WX4818N_RUN_OFF);
	tx_lines(c, hz >= MHZ_300);
	mux_set(MUX_DMR_TX);
	wx4818n_path(c, true, true);
	wx4818n_mode(c, true);
	wx4818n_tune(c, trimmed(hz));
	rfbus_write(c->bus, 0x48, WX4818N_R48_DIGITAL);
	band_tables(c, hz, true);
	// The baseband's modulation comes in on the microphone input: 0x11's low bits are its level (a step is about
	// 15 % of the deviation; 0x043E with the 0x31 drive sets the outer symbols). The digital receive words (0x10 0xA3E0,
	// 0x11 0) silence it
	rfbus_write(c->bus, 0x10, R10_DMR_TX);
	rfbus_write(c->bus, 0x11, R11_DMR_TX);
	rfbus_write(c->bus, WX4818N_REG_DRIVE, hz >= MHZ_300 ? R31_DMR_TX_UHF : R31_DMR_TX_VHF);
	wx4818n_compander(c, false, true);
	rfbus_write(c->bus, WX4818N_REG_OUT, r5c(hz));
	wx4818n_tx_tone(c, WX4818N_TONE_NONE, 0, 0);
	wx4818n_tx_on(c, hz, true);
	rfbus_write(c->bus, 0x52, R52(3u, hz >= MHZ_300));
	keyed = true;
	tuned = false;
	burst_arm(dac, PA_BASE_PART(pa_dac(hz, 0)), r5c(hz));
	return true;
}
#endif

// The line input holds an air transmission's carrier this far low once settled; the synthesizer goes up as much
#define AIR_TX_SHIFT_HZ	610u

static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *t)
{
	if (!chip_ok[0] || !board_in_band(hz, true)) {
		return false;
	}
#if !CONFIG_DMR
	if (mode == RADIO_MODE_DMR) {
		return false;
	}
#endif
	bool uhf = hz >= MHZ_300;
	uint16_t dac = pa_dac(hz, power);
	if (dac == 0) {
		return false;	// no calibration for hz
	}
	if (drive_override != 0u) {
		dac = drive_override;
	}
#if CONFIG_AIR
	// P25 and NXDN: an air session's transmission goes out in FM, the soft modem's samples on PB9 (tap_d890uv.c)
	bool air = mode == RADIO_MODE_DMR && air_tap_is_open();
#else
	bool air = false;
#endif
#if CONFIG_DMR
	if (mode == RADIO_MODE_DMR && !air) {
		bool listen_first = dmr_listen_first;	// for this tx() only

		dmr_listen_first = false;
		if (listen_first) {	// still receiving: the first burst keys (dmr_wake_listen)
			dmr_tx_hz = hz;
			dmr_tx_dac = dac;
			dmr_armed = true;
			return true;
		}
		return dmr_tx(hz, dac);
	}
#endif
	if (beeping) {
		beep_tone(0, 0);
	}
	tuned = false;		// rx() sets the receiver up again; APRS receive's audio stays off until then (audio_route)
	audio(false);
	if (air) {
		// The DMR mode keeps chip 0's audio output on for the baseband (audio_route). Keyed, that output feeds back
		// into the modulator: a steady tone near 2.1 kHz at full deviation, the symbols lost. rx() turns it on again
		wx4818n_audio_out(&wx[0], false);
	}
	// An air transmission takes the wide word: the narrow one limits the deviation near 2.5 kHz, below a C4FM
	// signal's peaks
	bool wide = bw == RADIO_BW_25K || air;
	wx4818n_t *c = &wx[0];
	wx4818n_tone_t tone = t != NULL && !air ? (wx4818n_tone_t)t->type : WX4818N_TONE_NONE;
	// The factory's words sit in two blocks here: the chip's shared pick takes them as one table
	const uint16_t words[WX4818N_CAL_VALID] = {
		[WX4818N_CAL_DRIVE_UHF] = cal16(cal_main, CAL_DRIVE_UHF), [WX4818N_CAL_DRIVE_VHF] = cal16(cal_vhf, CAL_DRIVE_VHF),
		[WX4818N_CAL_DRIVE_220] = cal16(cal_vhf, CAL_DRIVE_220), [WX4818N_CAL_CTCSS] = cal16(cal_main, CAL_TONE_CTCSS),
		[WX4818N_CAL_DCS] = cal16(cal_main, CAL_TONE_DCS),
	};
	uint16_t drive, lvl;

	// The narrow channel's sub-audio level on both widths: the wide 0x48 word doubles it with the voice (396 Hz of
	// CTCSS at 12.5 kHz, 793 at 25)
	wx4818n_tx_words(words, hz, tone != WX4818N_TONE_CTCSS, false, &drive, &lvl);
	d890uv_rf_safe();
	wx4818n_run(c, WX4818N_RUN_OFF);
	tx_lines(c, uhf);
	// An air session's encoder needs the microphone, which only state 6 connects (d890uv_modem_air_tx)
	mux_set(air ? MUX_DMR_TX : MUX_TX_MIC);
	tx_line = air;
	wx4818n_path(c, true, false);
	wx4818n_mode(c, false);
	wx4818n_tune(c, trimmed(hz) + (air ? AIR_TX_SHIFT_HZ : 0u));
	// An air session's C4FM and NXDN peaks need the digital word. FM's wide word doubles all it sends, the tones and
	// the sub-audio too
	rfbus_write(c->bus, 0x48, air ? WX4818N_R48_DIGITAL : wide ? WX4818N_R48_WIDE : WX4818N_R48_NARROW);
	band_tables(c, hz, false);
	wx4818n_compander(c, wide && !air, true);
	rfbus_write(c->bus, 0x10, air ? WX4818N_R10_LINE : wide ? R10_MIC_WIDE : R10_MIC_NARROW);
	rfbus_write(c->bus, 0x11, air ? WX4818N_R11_LINE : R11_MIC);
	rfbus_write(c->bus, 0x18, air ? WX4818N_R18_LINE : R18_MIC);
	uint16_t air_drive = drive > 0xFFFFu - AIR_DRIVE_STEP ? (uint16_t)(0xFF00u | (drive & 0x00FFu)) :
								(uint16_t)(drive + AIR_DRIVE_STEP);	// saturate, never wrap
	uint16_t fine = (uint16_t)((air_drive & 0x00FFu) + AIR_DRIVE_FINE);

	air_drive = (uint16_t)((air_drive & 0xFF00u) | (fine > 0xFFu ? 0xFFu : fine));
	wx4818n_tx_drive(c, air && drive != 0 ? air_drive : drive, lvl);
	rfbus_write(c->bus, 0x19, R19_TX);
	rfbus_write(c->bus, WX4818N_REG_OUT, r5c(hz));
	tx_wide = wide && !air;
	tx_dcs = tone == WX4818N_TONE_DCS || tone == WX4818N_TONE_DCS_INV;
	tx_lvl = lvl;
	tx_drive = drive;
	wx4818n_tx_tone(c, tone, t != NULL && !air ? t->value : 0, lvl);
	wx4818n_tx_on(c, hz, false);
	rfbus_write(c->bus, 0x52, R52(3u, uhf));
	mcu_pin_write(PIN_TX_GATE, true);
#if CONFIG_AIR
	if (air) {
		(void)d890uv_modem_air_tx(true);
		line_tap_pa_arm(dac);	// dark while the line input settles (line_tap.h)
	} else
#endif
	{
		fm_base = PA_BASE_PART(pa_dac(hz, 0));
		mcu_dac_write(DAC_PA, 0u);
		mcu_pin_write(PIN_PA_ENABLE, true);
		pa_ramp(dac, true);
		fm_dac = dac;
		fm_top = pa_dac(hz, PA_LEVELS - 1u);	// after the ramp: a PA drive sweep's first write isn't overwritten
#if CONFIG_DMR	// the microphone reaches the modulator only through the baseband: without it FM sends no voice
		(void)d890uv_modem_fm_tx(true);	// last as at every key-up: nothing on air before the PA
#endif
	}
	keyed = true;
	return true;
}

// The PA off first, then the TX gate and the chip's transmitter, then the receiver on the last rx() settings
static void tx_off(void)
{
#if CONFIG_DMR
	burst_disarm();
	dmr_listen_first = false;
	if (dmr_armed && !keyed) {
		dmr_armed = false;	// never keyed: the receiver is as rx() left it
		drive_override = 0u;
		return;
	}
	dmr_armed = false;
#endif
	fm_top = 0u;		// before the ramp: a PA drive sweep's write can't land behind it (pa_sweep_gate)
#if CONFIG_AIR
	if (keyed && tx_line) {
		(void)d890uv_modem_air_tx(false);
	}
#endif
	if (keyed && fm_dac != 0u) {
#if CONFIG_DMR
		(void)d890uv_modem_fm_tx(false);
#endif
		pa_ramp(fm_dac, false);	// the PA down before the switches: no hard cut on air
	}
	fm_dac = 0u;
	d890uv_rf_safe();
	bool was_keyed = keyed;

	if (keyed && chip_ok[0]) {
		wx4818n_run(&wx[0], WX4818N_RUN_OFF);
		mux_set(MUX_DEFAULT);
	}
	keyed = false;
	tx_line = false;
	drive_override = 0u;
#if CONFIG_NET_USRP
	d890uv_inject_end();
#endif
	// Back to receive as the interface says: a stack-only transmission (a data reply) gets no rx() from the core
	if (was_keyed && rx_hz != 0) {
		rx(rx_hz, rx_bw, rx_tone_set ? &rx_tone : NULL);
	}
}

#if CONFIG_DMR
// hal_radio_t.dmr_wake_listen: chip 0 stays on the transmit frequency from dmr_tx on, so between wake-up bursts the
// radio could not hear the repeater answer
static void dmr_wake_listen(bool listen)
{
	if (!listen && dmr_listen_first) {
		dmr_listen_first = false;	// the key-up was refused before tx() (dmr_call_key_refused): nothing to key
		return;
	}
	if (listen && !keyed && !dmr_armed) {
		dmr_listen_first = true;	// before tx() (dmr_call_key_listening): that tx() only arms
		return;
	}
	if (listen && !keyed) {
		return;	// armed, still receiving
	}
	if (listen) {
		// The PA's down ramp runs on past the burst line's fall (TIM7, until burst_cut): the CSBK's end stays on the air
		uint32_t t0 = hal_micros();

		while ((mcu_pin_read(PIN_TX_ACTIVE) || (MCU_TIM_CR1(BURST_T) & MCU_TIM_CR1_CEN)) && hal_micros() - t0 < 7000u)
			;
		tx_off();
	} else {
		(void)dmr_tx(dmr_tx_hz, dmr_tx_dac);
	}
}
#endif

#if CONFIG_APRS || CONFIG_DTMF || CONFIG_FM_TX_TONES || CONFIG_NET_USRP
// APRS's tones (hal_afsk.h, tap_d890uv.c) and FM transmit's: PB9 into the modulator instead of the microphone, on an
// FM transmission
bool d890uv_line_in(bool on)
{
	if (!keyed || mode != RADIO_MODE_FM) {
		return !on;
	}
	mux_set(on ? MUX_TX_TAP : MUX_TX_MIC);
	// The chip's input gain with it: off air, a 1750 Hz tone at peak 100 deviated 636 Hz under the microphone's words
	// and 1.84 kHz under the line words. 0x10 keeps the line word to the over's end: its gain settles over hundreds
	// of ms, so the wide microphone word between DTMF digits held each next 150 ms digit near 890 Hz instead of 1440.
	// 0x19 stays the transmit word (bit 2 set from the key-up)
	static const wx4818n_line_t line = { 0 };
	wx4818n_line_in(&wx[0], on, &line);
	// PB9's tones through the narrow pair on any channel: the wide pair compressed DTMF to about 880 Hz at 25 kHz
	wx4818n_compander(&wx[0], !on && tx_wide, true);
	if (!on) {
		wx4818n_tx_drive(&wx[0], tx_drive, tx_lvl);	// a d890uv_line_boost() ends with the line
	}
	tx_line = on;
	return true;
}

// APRS's tones: one coarse drive step up while PB9 is in (AFSK_AMP_NOMINAL is measured with it), on a 12.5 kHz channel:
// at 25 kHz the wide 0x48 word gives as much
#define LINE_BOOST_STEP	0x0100u
void d890uv_line_boost(bool on)
{
	if (keyed && tx_line && tx_drive != 0 && !tx_wide) {
		wx4818n_tx_drive(&wx[0], on ? (uint16_t)(tx_drive + LINE_BOOST_STEP) : tx_drive, tx_lvl);
	}
}
#endif

#if CONFIG_APRS_RX || CONFIG_AIR || CONFIG_NET_USRP
bool d890uv_rx_ok(radio_mode_t m)
{
	return tuned && !keyed && mode == m;
}
#endif

#if CONFIG_NET_USRP
void d890uv_rx_host_level(bool on)
{
	host_level = on;	// the radio task writes the words at its next status poll or retune
}
#endif

#if CONFIG_AIR
bool d890uv_digital(void)
{
	return mode == RADIO_MODE_DMR;
}

bool d890uv_air_keyed(void)
{
	return keyed && tx_line && mode == RADIO_MODE_DMR;
}

// An air key-up's PA, once the line input settled (mask E) and samples flow (line_tap.h)
void d890uv_pa_on(uint16_t dac)
{
	mcu_dac_write(DAC_PA, dac);
	mcu_pin_write(PIN_PA_ENABLE, true);
}
#endif

#if CONFIG_SUBTONE
#define DCS_TURNOFF_DHZ	1344u	// 134.4 Hz, in the tone's Hz x 10

// The DCS turn-off (hal_radio_t.tx_tail): the sub-audio generator from the code to a 134.4 Hz tone at the DCS level,
// the microphone muted (PTT is up); off: no sub-audio, still keyed. tx_off() ends the transmission as always
static bool tx_tail(bool on)
{
	if (!keyed || !tx_dcs) {
		return false;
	}
	wx4818n_t *c = &wx[0];
	if (on) {
		rfbus_write(c->bus, 0x10, 0);	// the microphone off
		wx4818n_tx_tone(c, WX4818N_TONE_CTCSS, DCS_TURNOFF_DHZ, tx_lvl);
	} else {
		wx4818n_tx_tone(c, WX4818N_TONE_NONE, 0, 0);
	}
	return true;
}
#endif

#if CONFIG_DTMF || CONFIG_FM_TX_TONES
// FM transmit's tones (line_tones.h): PB9 alone into the modulator (the microphone off), the tones from the sample
// tap. The peaks in duty steps (128 full scale): one tone at 73; DTMF's low group at 39/63 of the high group's, a
// twist of about 4.2 dB. 73 puts a 1750 Hz tone near 1.5 kHz of deviation (linear in the peak)
static const line_tones_t line_tones = {
	.line_in = d890uv_line_in,
	.play = line_tap_tones,
	.stop = line_tap_stop,
	.tone_amp = 73,
	.dtmf_low = 39,
	.dtmf_high = 63,
};
#endif

#if CONFIG_FM_TX_TONES
// The 1750 Hz burst, the roger beep: any tone hz; 0 the microphone back
static bool tx_tone(uint16_t hz)
{
	return keyed && mode == RADIO_MODE_FM && line_tones_tone(&line_tones, hz);
}

// A silent carrier between the marks: the tone at peak 0, its phase kept, the microphone still off
static bool tx_tone_key(bool down)
{
	return keyed && mode == RADIO_MODE_FM && line_tones_key(&line_tones, down);
}
#endif

#if CONFIG_DTMF
// DTMF: the pair from PB9. A new digit only changes the pair; 0 the microphone back
static bool tx_dtmf(char digit)
{
	return keyed && mode == RADIO_MODE_FM && line_tones_dtmf(&line_tones, digit);
}
#endif

static bool rx_audio;
static bool spk_muted;	// speaker_mute(): the amplifier off, the audio path on

#if KT_USED
// ---- The KTMicro receiver: level, speaker path and standby ----

// Plays while AM's squelch is open or the core plays the broadcast; muted for a beep and while keyed
static void kt_level(void)
{
	if (!kt.ready) {
		return;
	}
	bool heard = ((AM_ON && rx_audio) || BC_HEARD) && !beeping && !keyed;
	uint8_t want = heard ? KT_LEVEL : KTAMFM_VOL_MUTE;
	if (want != kt_level_out) {
		kt_level_out = ktamfm_volume(&kt, want) ? want : 0xFFu;	// a refused write is tried again
	}
}

// The speaker's path: chip 1's line 1 and PC7 low while the receiver is the source, back high (PC7 released, as
// before) after
static void kt_route(void)
{
	bool on = KT_ROUTE;
	if (on != kt_path && chip_ok[1]) {
		rfbus_write(wx[1].bus, 0x52, R52(1u, !on));
		if (on) {
			mcu_pin_out(PIN_PATH_C7, false, false);
		} else {
			mcu_pin_analog(PIN_PATH_C7);
		}
		kt_path = on;
	}
	kt_level();
}

// Set up once, ending muted
static bool kt_init(void)
{
	bool was = kt.ready;
	if (!ktamfm_init(&kt)) {
		return false;
	}
	if (!was) {
		kt_level_out = KTAMFM_VOL_MUTE;
	}
	return true;
}

// Neither AM nor broadcast FM uses the receiver: chip 1's line 5 low, the receiver in standby
static void kt_release(void)
{
	if (chip_ok[1]) {
		rfbus_write(wx[1].bus, 0x52, R52(5u, false));
	}
	(void)ktamfm_sleep(&kt);
	kt_level_out = 0xFFu;
}
#endif

#if CONFIG_AM_RX
// The RSSI shown at the calibrated first S-meter step, 1 dB per count of the receiver's 0xEA reading above it: the
// receiver's figure behind another radio's mixer, not yet measured here
#define AM_LEVEL1_DBM	(-82)

// The squelch value from the 0xEC reading against its calibrated floor (am_noise); the RSSI from 0xEA, none below its
// first step
static void am_status(radio_status_t *st)
{
	ktamfm_status_t k;
	bool got = ktamfm_status(&kt, &k);
	if (got) {
		kt_r1 = k.level;
		kt_r2 = k.carrier;
	}
	bool present = got && k.level >= cal_am[CAL_AM_LEVEL];
	st->rssi_dbm = present ? (int16_t)(AM_LEVEL1_DBM + (int)k.level - (int)cal_am[CAL_AM_LEVEL]) : -160;
	st->noise = got ? am_noise(k.carrier, cal_am[CAL_AM_CARRIER]) : UINT8_MAX;
	st->carrier = got && k.carrier > cal_am[CAL_AM_CARRIER];
	st->tone_ok = true;
}
#endif

static void status(radio_status_t *st)
{
#if CONFIG_AM_RX
	if (am_on) {
		am_status(st);
		return;
	}
#endif
#if CONFIG_NET_USRP
	// A host audio session's start or end, on this task: the stream task never writes the chip
	if (host_level_set != host_level && chip_ok[0] && tuned && !keyed && mode == RADIO_MODE_FM) {
		fm_rx_words(&wx[0], rx_bw == RADIO_BW_25K);
	}
#endif
	if (!chip_ok[0] || !tuned) {
		st->rssi_dbm = -160;
		st->noise = UINT8_MAX;
		st->carrier = false;
		st->tone_ok = true;
		return;
	}
	wx4818n_status_t s;
	wx4818n_status(&wx[0], &s);
	st->rssi_dbm = (int16_t)(wx4818n_rssi_dbm(s.rssi) + rssi_cal_db(rssi_cal, N_OF(rssi_cal), rx_hz));
	// FM: the reading on the core's scale. DMR keeps it raw: its curve isn't measured, and the carrier below reads it
	st->noise = mode == RADIO_MODE_FM ? wx4818n_noise_db(rx_hz, s.noise) : s.noise;
	st->carrier = s.carrier;
#if CONFIG_DMR
	if (mode == RADIO_MODE_DMR) {
		st->carrier = wx4818n_dmr_carrier(&s);
		// It starts the baseband's sync search, and its loss ends a call the baseband plays (modem-sct.md 3)
		d890uv_modem_carrier(st->carrier);
	}
#endif
	st->tone_ok = rx_tone_type == TONE_NONE || wx4818n_tone_heard((wx4818n_tone_t)rx_tone_type, s.flags);
}

// Speaker path: chip 0's audio output and the amplifier on PC12; the analog path switches stay in their default state.
// The chip's output is muted with the squelch shut, and during a beep, so a beep never carries the receiver's audio

static uint8_t spk_line = 0xFFu;	// chip 1 line 2 as last written (0xFF: not yet)

static bool spk_amp(void)
{
	// The level device still passes some audio at 0: the amplifier off makes it silent
	return ((rx_audio || (BC_HEARD && !keyed)) && !spk_muted && vol_pct != 0u && (bt_path == 0u || bt_local)) || beeping;
}

static void audio_route(void)
{
	// Chip 1's line 2 picks the speaker's source: high chip 0's audio (FM), low the baseband's voice alone (and the
	// KTMicro receiver's). Left high in DMR, the speaker plays the raw 4FSK hiss under the voice
	uint8_t line = to_baseband() || KT_ROUTE ? 0u : 1u;
	if (chip_ok[1] && line != spk_line) {
		rfbus_write(wx[1].bus, 0x52, R52(2u, line));
		spk_line = line;
	}
	if (chip_ok[0]) {
		// DMR: the demodulated signal feeds the baseband's input, so the output stays on; the amplifier mutes
		wx4818n_audio_out(&wx[0], to_baseband() || ((rx_audio || (aprs_open && tuned)) && !beeping && !AM_ON));
	}
#if KT_USED
	kt_route();
#endif
	mcu_pin_write(PIN_SPK_AMP, spk_amp());
}

static void audio(bool on)
{
	rx_audio = on;
	audio_route();
}

#if CONFIG_AM_RX
// ---- Air band AM: chip 1 as the LO, the KTMicro receiver at the IF ----

#define R5C_C1_IDLE	0x0001u		// chip 1's 0x5C from init, back after AM
#define R5C_LO		0x0002u		// chip 1's 0x5C while the LO starts, before the tracking code
#define R5C_C0_AM	0x1000u		// chip 0's 0x5C while chip 1 receives

// Entry: chip 1 off and its sub-audio idle, the receiver's input lines, the receiver set up in AM at the IF, chip 1's
// LO on, chip 0 off, then the tracking code. A retune inside AM moves only chip 1. The calibration's floors are needed
// for the squelch
static bool rx_am(uint32_t hz, radio_bw_t bw)
{
	(void)bw;	// the receiver's AM filter is its own
	if (hz < AM_LO_HZ || hz >= AM_HI_HZ || !kt_present || !am_cal_valid || !chip_ok[1] || keyed) {
		return false;
	}
	wx4818n_t *c1 = &wx[1];
	uint32_t lo = trimmed(am_lo_hz(hz));
	if (!am_on) {
		wx4818n_run(c1, WX4818N_RUN_OFF);
		rfbus_write(c1->bus, 0x16, 0x0000);
		rfbus_write(c1->bus, WX4818N_REG_SUB_RESET, 0x0A0F);
		rfbus_write(c1->bus, 0x52, R52(5u, true));
		rfbus_write(c1->bus, 0x52, R52(7u, true));
		rfbus_write(c1->bus, 0x52, R52(4u, true));
		if (!kt_init() || !ktamfm_am(&kt) || !ktamfm_tune_am(&kt, AM_IF_HZ / 1000u)) {
#if CONFIG_BCAST_FM
			if (bc_on) {
				bc_restore();	// broadcast FM plays on as before
				return false;
			}
#endif
			kt_release();
			return false;
		}
		d890uv_rf_safe();
		mux_set(MUX_DEFAULT);
		wx4818n_tune(c1, lo);
		rfbus_write(c1->bus, WX4818N_REG_OUT, R5C_LO);
		wx4818n_run(c1, WX4818N_RUN_LO);
		if (chip_ok[0]) {
			wx4818n_run(&wx[0], WX4818N_RUN_OFF);
		}
		am_on = true;
		tuned = false;
	} else {
		wx4818n_tune(c1, lo);
		wx4818n_restart(c1, WX4818N_RUN_LO);
	}
	rfbus_write(c1->bus, WX4818N_REG_OUT, am_track_word(am_track, hz));
	if (chip_ok[0]) {
		rfbus_write(wx[0].bus, WX4818N_REG_OUT, R5C_C0_AM);
	}
	rx_tone_type = TONE_NONE;
	audio_route();
	return true;
}

// Chip 1 off and the receiver's input line 5 low; the receiver to standby unless broadcast FM takes it next (sleep
// false). Lines 7 and 4 stay high: nothing else uses them. True when AM was on
static bool am_leave(bool sleep)
{
	if (!am_on) {
		return false;
	}
	am_on = false;
	wx4818n_run(&wx[1], WX4818N_RUN_OFF);
	rfbus_write(wx[1].bus, WX4818N_REG_OUT, R5C_C1_IDLE);
	if (sleep) {
		kt_release();
	} else {
		rfbus_write(wx[1].bus, 0x52, R52(5u, false));
	}
	audio_route();
	return true;
}
#endif

#if CONFIG_BCAST_FM
// ---- Broadcast FM: the KTMicro receiver's FM mode (hal_bcast.h) ----

#define BC_LO_KHZ	76000u	// the receiver's range on this radio, 50 kHz grid
#define BC_HI_KHZ	108000u
static uint32_t bc_khz;		// the last frequency tuned

// On: taken back from AM first (chip 0 back on its channel), then the receiver's FM input (line 5 high, line 4 low),
// set up once, FM mode, the last frequency, muted until audio(true). Off: muted and in standby, unless AM took the
// receiver since
static bool bc_power(bool on)
{
	if (!on) {
		bool was = bc_on;
		bc_on = bc_audio = false;
		if (was && !AM_ON) {
			kt_release();
		}
		audio_route();
		return true;
	}
	if (!kt_present || !chip_ok[1]) {
		return false;
	}
	if (am_leave(false) && rx_hz != 0) {
		(void)rx(rx_hz, rx_bw, rx_tone_set ? &rx_tone : NULL);
	}
	rfbus_write(wx[1].bus, 0x52, R52(5u, true));
	rfbus_write(wx[1].bus, 0x52, R52(4u, false));
	if (bc_khz == 0) {
		bc_khz = BC_LO_KHZ;
	}
	if (!kt_init() || !ktamfm_fm(&kt) || !ktamfm_tune_fm(&kt, bc_khz)) {
		kt_release();
		return false;
	}
	bc_on = true;
	bc_audio = false;
	audio_route();
	return true;
}

#if CONFIG_AM_RX
// Back from an AM entry that failed part way: the receiver's FM input (line 4 low) and FM mode at the last frequency
static void bc_restore(void)
{
	rfbus_write(wx[1].bus, 0x52, R52(4u, false));
	(void)(ktamfm_fm(&kt) && ktamfm_tune_fm(&kt, bc_khz));	// refused: the broadcast status reads fail
	audio_route();
}
#endif

static bool bc_tune(uint32_t khz)
{
	if (!bc_on || khz < BC_LO_KHZ || khz > BC_HI_KHZ || !ktamfm_tune_fm(&kt, khz)) {
		return false;
	}
	bc_khz = khz;
	return true;
}

// The receiver's seek isn't used: a scan steps the frequency
static bool bc_seek(bool up)
{
	(void)up;
	return false;
}

// The level device follows the radio's volume as in every mode: the receiver stays at its fixed level, muted at 0
static void bc_volume(uint8_t level)
{
	bc_silent = level == 0;
	audio_route();
}

// No tune-done or stereo reading is known: a tune counts as done at once, mono. station is the receiver's own test
// (the caller debounces it), rssi its 0xE6 reading
static bool bc_status(bcast_status_t *st)
{
	ktamfm_fm_status_t f;
	if (!bc_on || !ktamfm_fm_status(&kt, &f)) {
		return false;
	}
	kt_r1 = f.rssi;
	kt_r2 = f.snr;
	st->khz = bc_khz;
	st->tuning = false;
	st->seek_failed = false;
	st->stereo = false;
	st->station = f.station;
	st->rssi = f.rssi;
	return true;
}

static void bc_audio_on(bool on)
{
	bc_audio = on && bc_on;
	audio_route();
}

const hal_bcast_t d890uv_bcast = {
	.lo_khz = BC_LO_KHZ,
	.hi_khz = BC_HI_KHZ,
	.grid_khz = KTAMFM_FM_STEP_KHZ,
	.power = bc_power,
	.tune = bc_tune,
	.seek = bc_seek,
	.volume = bc_volume,
	.status = bc_status,
	.audio = bc_audio_on,
};
#endif

#if CONFIG_DEBUGLINK
void d890uv_kt_view(char *buf, uint8_t len)
{
#if KT_USED
	dl_fmt(buf, len, "kt=%s,%s,%u,%02x,%u,%u", kt_present ? "ok" : "no", AM_ON ? "am" : BC_ON ? "fm" : "off",
	       (unsigned)kt.ready, kt_level_out, kt_r1, kt_r2);
#else
	dl_fmt(buf, len, "kt=off");
#endif
}
#endif

#if CONFIG_BT
uint8_t d890uv_bt_radio_audio(void)
{
	return keyed ? BT_RADIO_TX : rx_audio ? BT_RADIO_RX : BT_RADIO_IDLE;
}

// From the input task: two pins, in a critical section so the radio task's own writes of them see the new path
void d890uv_bt_route(uint8_t path, bool local)
{
	taskENTER_CRITICAL();
	bt_path = path;
	bt_local = local;
	mcu_pin_write(PIN_MUX_A1, (mux_states[mux_now] & 0x10u) != 0 || path != 0u);
	mcu_pin_write(PIN_SPK_AMP, spk_amp());
	taskEXIT_CRITICAL();
}
#endif

#if CONFIG_APRS_RX
// Mute APRS audio: the amplifier only. The option board's decoder hears chip 0's output, which audio() keeps on
static void speaker_mute(bool mute)
{
	spk_muted = mute;
	audio_route();
}

void d890uv_aprs_open(bool on)
{
	aprs_open = on;
	audio_route();
}
#endif

// Beeps (hal_radio_t.beep_tone): a square wave from TIM4 CH4 on PB9 joins the receiver's audio ahead of the level
// device, which sets its loudness. A tone's silent lead (beep_lead_ms) powers the amplifier ahead of the tone: it
// needs about 60 ms to come up (heard on the radio: none at 0 ms, a clipped tone at 30, a tail at 120 and more)
#define TONE_TIM	4u
#define TONE_CH		4u
#define TONE_AF		2u
#define TONE_STEPS	100u
#define BEEP_LEAD_MS	60u

static void beep_tone(uint16_t hz, uint8_t level)
{
	// PB9 carrying the transmit line (APRS's or FM's tones, voice, the air path): the beep stays off the pin and
	// TIM4, which would cut the line's samples. A beep that started before keeps only its speaker side
	bool taken = d890uv_tone_pin_taken();
	if (taken && !beeping) {
		return;
	}
	if ((hz == 0 || level == 0) && !taken) {
		mcu_pin_analog(PIN_TONE);	// idle: high impedance, nothing on the audio line
	}
	if (hz == 0) {
		if (beeping) {
			beeping = false;
			level_write(vol_pct);
			audio_route();
		}
		return;
	}
	if (!beeping) {
		beeping = true;
		audio_route();
	}
	if (level != 0 && !taken && mcu_pwm_init(TONE_TIM, TONE_CH, hz, TONE_STEPS)) {
		level_write(level);
		mcu_pwm_set(TONE_TIM, TONE_CH, TONE_STEPS / 2u);
		mcu_pin_af(PIN_TONE, TONE_AF, false);
	}
}

// board.chip_reg: the two WX4818Ns, chips 0 and 1
bool d890uv_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	if (chip > 1u || page != 0 || !chip_ok[chip]) {
		return false;
	}
	*val = wx4818n_reg(&wx[chip], reg, (uint16_t)*val, write);
	return true;
}

static uint16_t tx_drive_level(uint32_t hz, uint8_t level)
{
	return pa_dac(hz, level);
}

static bool tx_drive_set(uint16_t drive)
{
	if (drive > PA_DAC_MAX) {
		return false;
	}
	drive_override = drive;
	return true;
}

// The PA drive sweep (radio/pa_sweep.h): the PA DAC at once during an FM transmission; the drive stays where the
// sweep leaves it until the transmission ends
static uint16_t tx_drive_top(void)
{
	return fm_top;
}

static bool sweep_write(uint16_t drive)
{
	mcu_dac_write(DAC_PA, drive);
	fm_dac = drive;
	return true;
}

static bool tx_drive_now(uint16_t drive)
{
	return pa_sweep_gate(&fm_top, drive, PA_DAC_MAX, sweep_write);
}

const hal_radio_t d890uv_radio = {
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
#if CONFIG_DMR
	.dmr_wake_listen = dmr_wake_listen,
#endif
	.tx_drive_level = tx_drive_level,
	.tx_drive = tx_drive_set,
	.tx_drive_top = tx_drive_top,
	.tx_drive_now = tx_drive_now,
#if CONFIG_SUBTONE
	.tx_tail = tx_tail,
#endif
#if CONFIG_FM_TX_TONES
	.tx_tone = tx_tone,
	.tx_tone_key = tx_tone_key,
#endif
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
	.status = status,
	.audio = audio,
#if CONFIG_AM_RX
	.rx_am = rx_am,
#endif
#if CONFIG_APRS_RX
	.speaker_mute = speaker_mute,
#endif
	.volume = volume,
	.beep_tone = beep_tone,
#if CONFIG_DMR
	.mic_gain = d890uv_modem_mic_gain,
#endif
	.beep_lead_ms = BEEP_LEAD_MS,
	.dmr_tx_deaf = true,	// chip 0 stays in transmit for the whole keying (dmr_tx)
};

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D168UV radio on the WX4818N (3-wire bus: PB3 clock, PB4 data, PB5 enable, the WX4818N class's address
// format). Transmit: the chip keyed on the channel, then the TX path enables (PC4, PE6) and the PA level (DAC on PA4)
// from the factory calibration; DMR switches the PA per burst on the baseband's burst line (PD5).
//
// The chip receives on the channel frequency itself (no IF). A channel set runs: the receiver off, the receive path
// words, the frequency, the bandwidth word, the band table by frequency, the band lines (chip GPIOs), the receive
// filter's tuning voltage (DAC channel 1, PA5), then the receive range and run (wx4818n_rx_on_direct). The crystal
// trim and the filter voltages come from the factory calibration (cal_d168uv.c).
//
// The chip's GPIO 3 is low with the receive audio open, high otherwise. PA7 powers the speaker amplifier.
#include "d168uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#if CONFIG_DTMF
#include "hal_dtmf.h"
#endif
#include "FreeRTOS.h"
#if CONFIG_DMR
#include "modem/sct/sct_board.h"
#include "modem/sct/sct_key_listen.h"
#endif
#include "rf/rfbus/rfbus.h"
#include "rf/wx4818n/wx4818n.h"
#include "radio/ref_trim.h"
#if CONFIG_AIR
#include "air/air_tap.h"
#endif
#include "audio/line_tones/line_tones.h"
#include "audio/line_tap/line_tap.h"
#include "bus/i2c_gpio/i2c_gpio.h"
#if CONFIG_BCAST_FM
#include "bcast/rda5807m/rda5807m_hal.h"
#endif

#define N_OF(t)		(sizeof(t) / sizeof((t)[0]))
#define MHZ_300		300000000u
#define INIT_HZ		435125000u	// where the chip sits until its first channel
#define DAC_PA		0u
#define DAC_FILTER	1u

// ---- The RF bus ----

// A transfer masks what the RTOS masks: the radio task's and the host task's (chip_reg) accesses never interleave.
// Also the air key-up PA's lock (line_tap.h)
uint32_t d168uv_rf_lock(void)
{
	return portSET_INTERRUPT_MASK_FROM_ISR();
}

void d168uv_rf_unlock(uint32_t saved)
{
	portCLEAR_INTERRUPT_MASK_FROM_ISR(saved);
}
#define rf_lock		d168uv_rf_lock
#define rf_unlock	d168uv_rf_unlock

static void rf_cs(bool level) { mcu_pin_write(PIN_RF_CS, level); }
static void rf_clk(bool level) { mcu_pin_write(PIN_RF_SCLK, level); }
static void rf_data_out(bool level) { mcu_pin_out(PIN_RF_SDIO, level, false); }
static void rf_data_release(void) { mcu_pin_in(PIN_RF_SDIO, MCU_PULL_UP); }
static bool rf_data_in(void) { return mcu_pin_read(PIN_RF_SDIO); }

static const rfbus_3w_pins_t rf_pins = {
	.cs = rf_cs, .clk = rf_clk, .data_out = rf_data_out, .data_release = rf_data_release, .data_in = rf_data_in,
	.delay_us = hal_delay_us, .crit_enter = rf_lock, .crit_exit = rf_unlock, .delay_ms = hal_delay_ms, .fast = false,
};
static rfbus_3w_t bus;
static wx4818n_t wx;
static bool chip_ok;

// ---- The chip's init: 0x50 and 0x58 (the driver's), the 0x40 steps, the UHF band table, the transceiver words, no
// 0x47, then the end words ----

#define B53(a, b, c, d, e, f, g, h) { 0x53, a }, { 0x53, b }, { 0x53, c }, { 0x53, d }, { 0x53, e }, { 0x53, f }, \
				   { 0x53, g }, { 0x53, h }
// The receive band tables: eight 0x53 words, then 0x42, 0x43 and 0x49, by band (VHF below 200 MHz)
#define BAND_UHF B53(0x773F, 0x673F, 0x56FF, 0x467D, 0x367A, 0x2677, 0x1475, 0x00F0), \
		 { 0x42, 0x56A1 }, { 0x43, 0x1F4F }, { 0x49, 0x7066 }
#define BAND_VHF B53(0x773F, 0x673F, 0x567F, 0x463D, 0x363A, 0x263A, 0x1634, 0x00F0), \
		 { 0x42, 0x46A1 }, { 0x43, 0x1F4F }, { 0x49, 0x706A }
static const rfbus_regval_t band_uhf[] = { BAND_UHF };
static const rfbus_regval_t band_vhf[] = { BAND_VHF };

static const rfbus_regval_t init_pre[] = {
	{ 0x40, 0x70E6 }, { 0x40, 0x60FF }, { 0x40, 0x50F4 }, { 0x40, 0x40E8 }, { 0x40, 0x30DC }, { 0x40, 0x20CD },
	{ 0x40, 0x10C3 }, { 0x40, 0x00B9 }, BAND_UHF,
	{ 0x52, 0x0040 }, { 0x5B, 0xB085 }, { 0x41, 0x710F }, { 0x44, 0x1490 }, { 0x45, 0x8874 }, { 0x46, 0x00F1 },
};
static const rfbus_regval_t init_post[] = {
	{ 0x49, 0x0050 }, { 0x49, 0x1078 }, { 0x49, 0x706A }, { 0x49, 0xB0CC }, { 0x4D, 0x0000 }, { 0x57, 0xA008 },
	{ 0x5C, 0x0001 }, { 0x5D, 0x8611 }, { 0x5E, 0x0768 }, { 0x5F, 0x0768 }, { 0x60, 0x0300 }, { 0x2A, 0x1081 },
	{ 0x30, 0x5F6B },
};
static const rfbus_regval_t init_end[] = { { 0x19, 0x0381 }, { 0x48, 0x9826 }, { 0x59, 0x2204 }, { 0x29, 0x1090 },
					   { 0x56, 0x0000 }, { 0x3C, 0x00FC } };

// FM receive words beside the shared path's: the audio input words, the 0x32 trim
#define R10_RX		0xA3A3u
#define R11_RX		0x041Au
#define R32_RX		0x0622u
#define R30_FM		0x5F6Bu	// the block enables (the init's)
// FM receive's last words, after the band table's
static const rfbus_regval_t fm_rx_end[] = { { 0x49, 0x008C }, { 0x5C, 0x0000 }, { 0x58, 0xF1F0 }, { 0x5F, 0x0569 },
					    { 0x60, 0x0309 }, { 0x56, 0x0001 } };
// DMR receive: the baseband's 4FSK input words, the digital bandwidth word, the enables
#define R10_DMR		0xA3E0u
#define R11_DMR		0x0000u
#define R48_DMR		0x09FEu	// this radio's digital receive word, one bit off WX4818N_R48_DIGITAL
#define R30_DMR		0x5F75u

// The chip's GPIO lines: 0 the LO range (low), 3 the audio gate, 4 the VHF receive path, 5 the UHF transmit path, 7
// the UHF receive path
#define GPIO_LO		0u
#define GPIO_AUDIO	3u
#define GPIO_RX_VHF	4u
#define GPIO_TX_UHF	5u
#define GPIO_GPS	6u	// the GPS module's supply
#define GPIO_RX_UHF	7u

static void band_tables(uint32_t hz)
{
	if (hz < 200000000u) {
		rfbus_write_table(wx.bus, band_vhf, N_OF(band_vhf));
	} else {
		rfbus_write_table(wx.bus, band_uhf, N_OF(band_uhf));
	}
}

// The GPS supply (d168uv_gps_power) as last asked, written once the chip is set up: the GPS task and the radio's
// both write the chip's GPIO lines, so the shadow changes under the bus lock
static bool gps_power;
static bool chip_ready;

static void chip_init(void)
{
	wx4818n_init_t t = { init_pre, N_OF(init_pre), 0, 0, init_post, N_OF(init_post) };
	(void)wx4818n_init(&wx, &t);
	wx4818n_path(&wx, false, false);
	rfbus_write_table(wx.bus, init_end, N_OF(init_end));
	wx4818n_tune(&wx, INIT_HZ);
	// Every GPIO line written once: the band paths off, the audio gate shut, the GPS supply as last asked
	uint32_t s = rf_lock();
	for (uint8_t i = 1; i <= 7u; i++) {
		wx4818n_gpio(&wx, i, i == GPIO_AUDIO || (i == GPIO_GPS && gps_power));
	}
	chip_ready = true;
	rf_unlock(s);
}

// One chip GPIO line from the radio's side, under the bus lock as the GPS supply's (above)
static void gpio(uint8_t idx, bool on)
{
	uint32_t s = rf_lock();
	wx4818n_gpio(&wx, idx, on);
	rf_unlock(s);
}

#if CONFIG_GPS
void d168uv_gps_power(bool on)
{
	uint32_t s = rf_lock();
	gps_power = on;
	if (chip_ready) {
		wx4818n_gpio(&wx, GPIO_GPS, on);
	}
	rf_unlock(s);
}
#endif

// ---- Outputs: LEDs, the transmitter held off ----

void d168uv_rf_safe(void)
{
#if CONFIG_AIR
	line_tap_pa_cancel();	// first: a pending PA turn-on can't follow this
#endif
	mcu_pin_out(PIN_TX_EN_C4, false, false);
	mcu_pin_out(PIN_TX_EN_E6, false, false);
	if (mcu_dac_clocked()) {
		mcu_dac_write(DAC_PA, 0);
	} else {
		mcu_pin_out(PIN_PA_DAC, false, false);
	}
}

void board_rf_safe(void)
{
	d168uv_rf_safe();
}

void d168uv_leds_off(void)
{
	mcu_pin_write(PIN_LED_RED, false);
	mcu_pin_write(PIN_LED_GREEN, false);
	mcu_pin_write(PIN_LED_BLUE, false);
}

void d168uv_led(uint8_t which, bool on)
{
	if (which == LED_RED) {
		mcu_pin_write(PIN_LED_RED, on);
	} else if (which == LED_GREEN) {
		mcu_pin_write(PIN_LED_GREEN, on);
	} else {
		mcu_pin_write(PIN_LED_BLUE, on);
	}
}

// ---- hal_radio_t ----

static radio_mode_t mode;
static bool asleep;		// rx_sleep(true): the chip stopped until rx_sleep(false) or the next set-up
static bool tuned;
static bool rx_audio;
static tone_type_t rx_tone_type;	// passed on to the chip as a wx4818n_tone_t
_Static_assert(TONE_NONE == (int)WX4818N_TONE_NONE && TONE_CTCSS == (int)WX4818N_TONE_CTCSS &&
	       TONE_DCS == (int)WX4818N_TONE_DCS && TONE_DCS_INV == (int)WX4818N_TONE_DCS_INV,
	       "the core's tone types match the chip's");

static void cal_load(void);
#if CONFIG_DMR
static void burst_init(void);
#endif

#if CONFIG_BCAST_FM
static void bcast_init(void);	// below, with its bus
#endif

static void init(void)
{
	mcu_pin_out(PIN_LED_RED, false, false);
	mcu_pin_out(PIN_LED_GREEN, false, false);
	mcu_pin_out(PIN_LED_BLUE, false, false);
	mcu_pin_out(PIN_SPK_AMP, false, false);
	mcu_pin_out(PIN_SPK_SEL_E0, false, false);
	mcu_pin_out(PIN_SPK_SEL_C12, false, false);
	mcu_pin_out(PIN_MIC_EN, false, false);
#if CONFIG_DMR
	burst_init();
#endif
	mcu_dac_init(DAC_PA);
	mcu_dac_init(DAC_FILTER);
	mcu_dac_write(DAC_PA, 0);
	cal_load();
	mcu_pin_out(PIN_RF_CS, true, false);
	mcu_pin_out(PIN_RF_SCLK, false, false);
	rfbus_3w_attach_lsb(&bus, &rf_pins);
	chip_ok = wx4818n_probe(&bus.bus, 51);
	wx4818n_attach(&wx, &bus.bus, false);
	if (chip_ok) {
		chip_init();
	}
#if CONFIG_BCAST_FM
	bcast_init();
#endif
}

static void set_mode(radio_mode_t m)
{
	mode = m;
}

// ---- Calibration ----

// The calibration blocks' fields (u16, little endian): the crystal trim (2000 = none, about 0.022 ppm a step, higher
// is up) and the receive filter's anchors
#define CAL_TRIM	0x00u
#define CAL_PA_BASE	0x02u	// u8 a level (0..3): the PA level at the table's reference point
#define CAL_DRIVE_FM	0x06u	// the FM drive (0x31)
#define CAL_DRIVE_DMR	0x08u	// the DMR drive
#define CAL_TONE_CTCSS	0x0Cu	// the sub-audio levels (UHF block, both bands)
#define CAL_TONE_DCS	0x0Eu
#define CAL_FILTER	0x12u
#define CAL_PA_220	0x1Eu	// u8 in the VHF block: the PA level from 200 to 300 MHz
// The PA tables (u8 a MHz, one a level): UHF 121 points from 400 MHz, reference 440 MHz; VHF 39 points from 136 MHz,
// reference 145 MHz. The PA DAC is 16 x (base + table[f] - table[reference])
#define CAL_PA_UHF	0x300u
#define CAL_PA_UHF_STEP	0x80u
#define CAL_PA_VHF	0x500u
#define CAL_PA_VHF_STEP	0x40u
#define PA_UHF_POINTS	121u
#define PA_UHF_REF	40u
#define PA_VHF_POINTS	39u
#define PA_VHF_REF	9u
#define PA_LEVELS	4u
#define TRIM_NONE	2000u
#define TRIM_DIV	46015500u
#define FILTER_DEFAULT	0x800u
#define FILTER_TOP	0x1000u

static uint16_t trim = TRIM_NONE;
static uint16_t filter_now;
// The receive filter's voltage by band (VHF, UHF): three anchors and the end. VHF: 136, 155 and 174 MHz, flat above.
// UHF: 400, 440 and 480 MHz, then full scale at 520 MHz
static uint16_t filter_pts[2][4] = {
	{ FILTER_DEFAULT, FILTER_DEFAULT, FILTER_DEFAULT, FILTER_DEFAULT },
	{ FILTER_DEFAULT, FILTER_DEFAULT, FILTER_DEFAULT, FILTER_DEFAULT },
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static bool cal_tx;			// the TX fields below were read
static uint8_t cal_blk[2][32];		// VHF, UHF
static uint8_t pa_uhf[PA_LEVELS][PA_UHF_POINTS];
static uint8_t pa_vhf[PA_LEVELS][PA_VHF_POINTS];

static void cal_load(void)
{
	uint8_t (*b)[32] = cal_blk;

	if (!d168uv_cal_read(D168UV_CAL_VHF, b[0], sizeof(b[0])) || !d168uv_cal_read(D168UV_CAL_UHF, b[1], sizeof(b[1])))
		return;
	cal_tx = true;
	for (uint32_t l = 0; l < PA_LEVELS; l++) {
		cal_tx = cal_tx && d168uv_cal_read(CAL_PA_UHF + l * CAL_PA_UHF_STEP, pa_uhf[l], PA_UHF_POINTS) &&
			 d168uv_cal_read(CAL_PA_VHF + l * CAL_PA_VHF_STEP, pa_vhf[l], PA_VHF_POINTS);
	}
	uint16_t t = le16(&b[1][CAL_TRIM]);
	if (t >= TRIM_NONE - 1000u && t <= TRIM_NONE + 1000u)
		trim = t;
	for (int band = 0; band < 2; band++) {
		uint16_t a[3];
		bool ok = true;
		for (int i = 0; i < 3; i++) {
			a[i] = le16(&b[band][CAL_FILTER + 2 * i]);
			ok = ok && a[i] != 0 && a[i] < FILTER_TOP;
		}
		if (!ok)
			continue;
		for (int i = 0; i < 3; i++)
			filter_pts[band][i] = a[i];
		filter_pts[band][3] = band ? FILTER_TOP : a[2];
	}
}

// The user's reference trim (hal_radio_t.ref_trim, radio-features.md 6.1), on top of the crystal trim: every carrier
// is programmed at f x (1 + trim)
static volatile int16_t trim_ppb;

// The frequency the chip is set to for hz, after the crystal trim and the user's
static uint32_t trimmed(uint32_t hz)
{
	uint32_t d = (uint32_t)((uint64_t)(trim > TRIM_NONE ? trim - TRIM_NONE : TRIM_NONE - trim) * hz / TRIM_DIV);
	return ref_trim_tune_hz(trim > TRIM_NONE ? hz + d : hz - d, trim_ppb);
}

#if CONFIG_REF_TRIM
// Taken at the next tune, so the chip's bus stays the radio task's: true asks the core for one
static bool ref_trim(int16_t ppb)
{
	trim_ppb = ppb;
	return true;
}
#endif

// The PA DAC for hz at power (0..3); 0: no calibration there
uint16_t d168uv_tx_dac(uint32_t hz, uint8_t power)
{
	if (!cal_tx || power >= PA_LEVELS) {
		return 0;
	}
	int32_t v;
	if (hz < 200000000u) {
		uint32_t i = hz < 136000000u ? 0u : (hz - 136000000u) / 1000000u;
		i = i < PA_VHF_POINTS ? i : PA_VHF_POINTS - 1u;
		v = (int32_t)cal_blk[0][CAL_PA_BASE + power] + pa_vhf[power][i] - pa_vhf[power][PA_VHF_REF];
	} else if (hz < MHZ_300) {
		v = cal_blk[0][CAL_PA_220];
	} else {
		uint32_t i = hz < 400000000u ? 0u : (hz - 400000000u) / 1000000u;
		i = i < PA_UHF_POINTS ? i : PA_UHF_POINTS - 1u;
		v = (int32_t)cal_blk[1][CAL_PA_BASE + power] + pa_uhf[power][i] - pa_uhf[power][PA_UHF_REF];
	}
	// A blank calibration (0xFF) or a level off the DAC's scale isn't one
	if (v <= 0 || v > 0xFF || cal_blk[0][CAL_PA_BASE + power] == 0xFFu || cal_blk[1][CAL_PA_BASE + power] == 0xFFu) {
		return 0;
	}
	return (uint16_t)(v << 4);
}

// A drive or tone level from the calibration: blank (0xFFFF) or zero is none
static uint16_t cal_word(int band, uint32_t off)
{
	uint16_t w = le16(&cal_blk[band][off]);
	return w == 0xFFFFu ? 0u : (uint16_t)(w & 0x0FFFu);
}

// A filter table point: seg points between anchors, each step the anchors' difference over seg (rounded to zero)
static int32_t filter_point(const uint16_t *a, uint32_t seg, uint32_t i)
{
	uint32_t k = i / seg;
	if (k >= 3)
		return a[3];
	return a[k] + ((int32_t)a[k + 1] - a[k]) / (int32_t)seg * (int32_t)(i % seg);
}

// The filter voltage for hz: VHF points 1 MHz apart, UHF 10 MHz apart, each interpolated in tenths
static uint16_t filter_dac(uint32_t hz)
{
	bool uhf = hz >= MHZ_300;
	uint32_t lo = uhf ? 400000000u : 136000000u, unit = uhf ? 10000000u : 1000000u;
	const uint16_t *a = filter_pts[uhf];
	uint32_t seg = uhf ? 4u : 19u;
	if (hz < lo)
		return a[0];
	uint32_t i = (hz - lo) / unit, tenth = (hz - lo) % unit / (unit / 10u);
	int32_t p = filter_point(a, seg, i), q = filter_point(a, seg, i + 1);
	return (uint16_t)(p + (q - p) * (int32_t)tenth / 10);
}

static void audio_route(void);
static bool amp_hold;	// the amplifier on until the radio task's next pass after the receive audio closes (audio())
static uint8_t amp_users;	// D168UV_AMP_* bits: why audio_route() has the amplifier on
static void beep_tone(uint16_t hz, uint8_t level);
#if CONFIG_DTMF || CONFIG_FM_TX_TONES
static const line_tones_t line_tones;
#endif
static bool beeping;	// beep_tone(): a tone holds the speaker
#if CONFIG_BCAST_FM
static bool bcast_on;	// the broadcast receiver plays (rda5807m_hal's audio_path)
#else
#define bcast_on false
#endif
static bool spk_muted;	// Mute APRS audio (speaker_mute): the amplifier off, the receive path on for the decoder
static uint32_t rx_hz;		// the last rx() settings, which tx_off() goes back to
static radio_bw_t rx_bw;
static subtone_t rx_tone;
static bool rx_tone_set;

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *t)
{
	bool wide = bw == RADIO_BW_25K;
	if (!chip_ok || !board_in_band(hz, false)) {
		return false;
	}
	rx_hz = hz;
	rx_bw = bw;
	asleep = false;
	rx_tone_set = t != NULL;
	if (t != NULL) {
		rx_tone = *t;
	}
	bool dmr = mode == RADIO_MODE_DMR;
#if CONFIG_DMR
	d168uv_modem_analog(!dmr, wide);	// FM's audio passes through the baseband in its analog mode
#endif
	bool uhf = hz >= MHZ_300;
	rx_tone_type = t == NULL ? TONE_NONE : (tone_type_t)t->type;
	d168uv_rf_safe();
	wx4818n_run(&wx, WX4818N_RUN_OFF);
	wx4818n_path(&wx, false, dmr);
	rfbus_write(wx.bus, 0x32, R32_RX);
	rfbus_write(wx.bus, 0x10, dmr ? R10_DMR : R10_RX);
	rfbus_write(wx.bus, 0x11, dmr ? R11_DMR : R11_RX);
	wx4818n_mode(&wx, dmr);
	wx4818n_tune(&wx, trimmed(hz));
	rfbus_write(wx.bus, 0x48, dmr ? R48_DMR : wide ? WX4818N_R48_WIDE : WX4818N_R48_NARROW);
	rfbus_write(wx.bus, 0x30, dmr ? R30_DMR : R30_FM);
	wx4818n_compander(&wx, false, false);
	band_tables(hz);
	if (!dmr) {
		rfbus_write_table(wx.bus, fm_rx_end, N_OF(fm_rx_end));
	}
	gpio(GPIO_LO, false);
	gpio(GPIO_TX_UHF, false);
	gpio(GPIO_RX_VHF, !uhf);
	gpio(GPIO_RX_UHF, uhf);
	filter_now = filter_dac(hz);
	mcu_dac_write(DAC_FILTER, filter_now);
	wx4818n_rx_tone(&wx, (wx4818n_tone_t)rx_tone_type, t != NULL ? t->value : 0);
	rfbus_write(wx.bus, 0x29, WX4818N_POL_NORMAL);
	wx4818n_rx_on_direct(&wx, hz);
	tuned = true;
	audio_route();
	return true;
}

// ---- Transmit ----

#define R10_TX		0xA3A3u		// the microphone's words
#define R11_TX		0x0000u
#define R30_TX		0x5F00u		// FM voice: demodulator and AF out off, the modulator takes the baseband's line out
#define R10_DMR_TX	0xA3E0u		// DMR: the baseband modulates
#define R11_DMR_TX	0x0000u
#if CONFIG_AIR || CONFIG_APRS || CONFIG_DTMF || CONFIG_FM_TX_TONES
// PB9 into the modulator (an air transmission, FM's tones, APRS), the chip's line words (wx4818n_line_in), and with
// them 0x30: the line input needs the receive word's audio blocks. Off, 0x10 goes back to the microphone's word
static const wx4818n_line_t line = { .mic_word = R10_TX, .r30_line = R30_FM, .r30_mic = R30_TX };
#endif
#if CONFIG_AIR
// An air transmission (P25, NXDN): the wide digital word (the narrow one limits the deviation below a C4FM signal's
// peaks), the drive two coarse steps up with the line at half its level (linear past 4.5 kHz peaks) and its low byte
// raised to even the sidebands, the PA dark while the line settles
#define AIR_DRIVE_STEP	0x0200u
#define AIR_DRIVE_FINE	110u
static bool air_keyed;		// keyed for an air session: PB9 alone into the modulator
#endif
#define TX_SETTLE_MS	10u		// the chip keyed, before the PA
static bool keyed;
static bool tx_dcs;		// the FM transmission's tone is DCS: tx_tail() sends the turn-off

// Before every receive/transmit change: the VOX word and the audio mux's
static void path_reset(void)
{
	rfbus_write(wx.bus, 0x16, 0x0000);
	rfbus_write(wx.bus, 0x3F, 0x3232);
}

// The chip's side of a key-up, analog or digital: the TX path, mode, frequency, words, drive, tone and run
static void chip_tx(uint32_t hz, bool dmr, uint16_t drive, wx4818n_tone_t tone, uint16_t value, uint16_t lvl)
{
	d168uv_rf_safe();
	wx4818n_run(&wx, WX4818N_RUN_OFF);
	path_reset();
	gpio(GPIO_AUDIO, false);	// low: the mic reaches the baseband
	wx4818n_path(&wx, true, dmr);
	wx4818n_mode(&wx, dmr);
	wx4818n_tune(&wx, trimmed(hz));
	rfbus_write(wx.bus, 0x10, dmr ? R10_DMR_TX : R10_TX);
	rfbus_write(wx.bus, 0x11, dmr ? R11_DMR_TX : R11_TX);
	wx4818n_compander(&wx, false, true);
	wx4818n_tx_drive(&wx, drive, lvl);
	wx4818n_tx_tone(&wx, tone, value, lvl);
	wx4818n_tx_on(&wx, hz, dmr);
	gpio(GPIO_TX_UHF, hz >= MHZ_300);
}

#if CONFIG_DMR
// ---- DMR: the PA per burst ----
// The baseband's burst line (PD5, high while a burst is on the air) switches the PA: at the rise both TX enables and
// the DAC level, at the fall all off. The chip stays keyed for the whole call
static volatile bool burst_keyed;	// from the key-up until tx_off(): a late edge can only switch the PA off
static volatile uint16_t burst_dac;
static volatile uint32_t burst_count;
static volatile uint32_t burst_edges;	// level changes while armed, never reset (the modem's burst_edges)
static volatile bool burst_level;

static void burst_pa(bool on)
{
	mcu_pin_write(PIN_TX_EN_C4, on);
	mcu_pin_write(PIN_TX_EN_E6, on);
	if (mcu_dac_clocked()) {
		mcu_dac_write(DAC_PA, on ? burst_dac : 0u);
	}
}

void d168uv_burst_irq(void)
{
	mcu_exti_clear(D168UV_BURST_LINE);
	// Disarmed, the line still latches edges, and the knob's interrupt calls here for them: the PA is then FM's or an
	// air session's, not the bursts'
	if (!burst_keyed) {
		return;
	}
	bool level = mcu_pin_read(PIN_TX_ACTIVE);

	if (level != burst_level) {
		burst_level = level;
		burst_edges++;
		if (level) {
			burst_count++;
		}
	}
	burst_pa(level);
}

uint32_t d168uv_burst_count(void)
{
	return burst_count;
}

uint32_t d168uv_burst_edges(void)
{
	return burst_edges;
}

static void burst_init(void)
{
	mcu_pin_in(PIN_TX_ACTIVE, MCU_PULL_DOWN);
	mcu_exti_route(GPIOD, 5);
	mcu_exti_disable(D168UV_BURST_LINE);
	mcu_exti_both_edges(D168UV_BURST_LINE);
	mcu_exti_clear(D168UV_BURST_LINE);	// the shared EXTI 5-9 interrupt is enabled by the input's init
}

static void burst_arm(uint16_t dac)
{
	burst_dac = dac;
	mcu_exti_clear(D168UV_BURST_LINE);
	uint32_t s = rf_lock();
	burst_level = false;	// the line was ignored while disarmed: a burst on now counts as its rise (below)
	burst_keyed = true;
	mcu_exti_enable(D168UV_BURST_LINE);
	rf_unlock(s);
	if (mcu_pin_read(PIN_TX_ACTIVE)) {
		d168uv_burst_irq();	// a burst already on: its rise came before the arm
	}
}

static void burst_disarm(void)
{
	burst_keyed = false;
	mcu_exti_disable(D168UV_BURST_LINE);
	mcu_exti_clear(D168UV_BURST_LINE);
	burst_pa(false);
}

static key_listen_t key_listen;	// when dmr_wake_listen keys and when it receives
static uint32_t dmr_hz;		// the last DMR tx(), for dmr_wake_listen to key again with
static uint16_t dmr_drive;
static uint16_t dmr_dac;

static void dmr_key(void)
{
	keyed = true;
	amp_hold = false;
	audio_route();		// the speaker off
	mcu_pin_write(PIN_MIC_EN, true);
	tuned = false;		// rx() sets the receiver up again
	burst_disarm();
	chip_tx(dmr_hz, true, dmr_drive, WX4818N_TONE_NONE, 0, 0);
	burst_arm(dmr_dac);
}
#endif

static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *t)
{
	(void)bw;	// the microphone's words are the same at both bandwidths
#if CONFIG_DMR
	bool listen_first = key_listen_tx(&key_listen);	// for this tx() only, refused or not
#endif
	if (!chip_ok || !board_in_band(hz, true)) {
		return false;
	}
	uint16_t dac = d168uv_tx_dac(hz, power);
#if CONFIG_AIR
	// P25 and NXDN: an air session's transmission goes out in FM, the soft modem's samples on PB9 (tap_d168uv.c)
	bool air = mode == RADIO_MODE_DMR && air_tap_is_open();
#else
	bool air = false;
#endif
	bool dmr = mode == RADIO_MODE_DMR && !air;
	uint16_t drive = cal_word(hz < 200000000u ? 0 : 1, dmr ? CAL_DRIVE_DMR : CAL_DRIVE_FM);
	if (dac == 0 || drive == 0) {
		return false;	// no calibration for hz
	}
#if CONFIG_DMR
	if (!dmr && !air && !sct_board_booted()) {
		return false;	// the microphone reaches the modulator through the baseband
	}
#endif
#if !CONFIG_DMR
	if (dmr) {
		return false;
	}
#endif
	if (beeping) {
		beep_tone(0, 0);
	}
#if CONFIG_DMR
	if (dmr) {
		dmr_hz = hz;
		dmr_drive = drive;
		dmr_dac = dac;
		if (listen_first) {	// still receiving: the first burst keys (dmr_wake_listen)
			key_listen_arm(&key_listen);
		} else {
			dmr_key();
		}
		return true;
	}
#endif
	keyed = true;
	amp_hold = false;
	audio_route();		// the speaker off
	mcu_pin_write(PIN_MIC_EN, true);
	tuned = false;		// rx() sets the receiver up again
#if CONFIG_AIR
	if (air) {
		// PD1 low: PB9's path into the modulator (high takes the microphone's)
		mcu_pin_write(PIN_MIC_EN, false);
		uint16_t d = drive > 0xFFFFu - AIR_DRIVE_STEP ? (uint16_t)(0xFF00u | (drive & 0x00FFu)) :
							      (uint16_t)(drive + AIR_DRIVE_STEP);
		uint16_t fine = (uint16_t)((d & 0x00FFu) + AIR_DRIVE_FINE);

		d = (uint16_t)((d & 0xFF00u) | (fine > 0xFFu ? 0xFFu : fine));
		chip_tx(hz, false, d, WX4818N_TONE_NONE, 0, 0);
		rfbus_write(wx.bus, 0x48, WX4818N_R48_DIGITAL);
		wx4818n_line_in(&wx, true, &line);
		air_keyed = true;
		mcu_pin_write(PIN_TX_EN_C4, true);
		line_tap_pa_arm(dac);	// dark while the line input settles (line_tap.h)
		return true;
	}
#endif
	wx4818n_tone_t tone = t != NULL ? (wx4818n_tone_t)t->type : WX4818N_TONE_NONE;
	uint16_t lvl = tone == WX4818N_TONE_NONE ? 0u : cal_word(1, tone == WX4818N_TONE_CTCSS ? CAL_TONE_CTCSS : CAL_TONE_DCS);
	tx_dcs = !dmr && (tone == WX4818N_TONE_DCS || tone == WX4818N_TONE_DCS_INV);
	chip_tx(hz, false, drive, tone, t != NULL ? t->value : 0, lvl);
	rfbus_write(wx.bus, 0x30, R30_TX);
#if CONFIG_DMR
	if (!d168uv_modem_analog_tx(true)) {
		(void)d168uv_modem_analog_tx(true);	// a lost answer: once more, or the over goes out silent
	}
#endif
	mcu_pin_write(PIN_TX_EN_C4, true);
	hal_delay_ms(TX_SETTLE_MS);
	mcu_dac_write(DAC_PA, dac);
	mcu_pin_write(PIN_TX_EN_E6, true);
	return true;
}

static void tx_off(void)
{
#if CONFIG_DMR
	bool armed = key_listen.armed;

	key_listen_end(&key_listen);
	burst_disarm();
	if (armed && !keyed) {
		return;		// never keyed, or receiving after a wake-up burst: the receiver is as rx() left it
	}
#endif
	d168uv_rf_safe();
#if CONFIG_DTMF || CONFIG_FM_TX_TONES
	line_tones_off(&line_tones);	// PB9 off and the chip's words back while still keyed
#endif
	bool was_keyed = keyed;
#if CONFIG_AIR
	air_keyed = false;
#endif
	mcu_pin_write(PIN_MIC_EN, false);
#if CONFIG_DMR
	if (keyed && mode != RADIO_MODE_DMR) {
		(void)d168uv_modem_analog_tx(false);
	}
#endif
	if (chip_ok) {
		wx4818n_tx_drive(&wx, 0, 0);
		wx4818n_tx_tone(&wx, WX4818N_TONE_NONE, 0, 0);
		wx4818n_run(&wx, WX4818N_RUN_OFF);
		gpio(GPIO_TX_UHF, false);
		path_reset();
	}
	keyed = false;
	tuned = false;
	audio_route();
	// Back to receive as the interface says: a stack-only transmission (a data reply) gets no rx() from the core
	if (was_keyed && rx_hz != 0) {
		(void)rx(rx_hz, rx_bw, rx_tone_set ? &rx_tone : NULL);
	}
}

#if CONFIG_DMR
#define BURST_END_MS	30u	// a burst's length: the longest wait for the last one's end

// hal_radio_t.dmr_wake_listen: the chip stays on the transmit frequency from tx() on, so between wake-up bursts the
// radio could not hear the repeater answer
static void dmr_wake_listen(bool listen)
{
	switch (key_listen_set(&key_listen, keyed, listen)) {
	case KEY_LISTEN_RECEIVE:
		for (uint32_t i = 0; i < BURST_END_MS && mcu_pin_read(PIN_TX_ACTIVE); i++) {
			hal_delay_ms(1);
		}
		tx_off();
		key_listen_arm(&key_listen);	// after tx_off(), which ends a pending key-up
		break;
	case KEY_LISTEN_KEY:
		dmr_key();
		break;
	case KEY_LISTEN_NONE:
		break;
	}
}
#endif

// Power saving (hal_radio_t.rx_sleep), FM only: the chip stopped as before a transmission, the whole receive set-up
// again to wake
static void rx_sleep(bool sleep)
{
	if (mode != RADIO_MODE_FM || keyed || !chip_ok || rx_hz == 0 || sleep == asleep) {
		return;
	}
	if (sleep) {
		d168uv_rf_safe();
		wx4818n_run(&wx, WX4818N_RUN_OFF);
		tuned = false;		// status() reports nothing heard
		asleep = true;
		amp_hold = false;	// no status() while asleep
		audio_route();
	} else {
		(void)rx(rx_hz, rx_bw, rx_tone_set ? &rx_tone : NULL);
	}
}

// The hold's end: the radio task's next status pass, and the paths that skip it (a key-up, power saving, the stub)
void d168uv_amp_release(void)
{
	if (amp_hold) {
		amp_hold = false;
		audio_route();
	}
}

static void status(radio_status_t *st)
{
	d168uv_amp_release();
	if (!chip_ok || !tuned) {
		st->rssi_dbm = -160;
		st->noise = UINT8_MAX;
		st->carrier = false;
		st->tone_ok = true;
		return;
	}
#if CONFIG_DMR
	d168uv_modem_analog_step();	// the baseband's analog set-up, once the chip runs (the radio task's poll may wait)
#endif
	wx4818n_status_t s;
	wx4818n_status(&wx, &s);
	st->rssi_dbm = wx4818n_rssi_dbm(s.rssi);
	st->noise = s.noise;
	st->carrier = s.carrier;
#if CONFIG_DMR
	if (mode == RADIO_MODE_DMR) {
		st->carrier = wx4818n_dmr_carrier(&s);
		// It starts the baseband's sync search, and its loss ends a call the baseband plays (modem-sct.md 3)
		d168uv_modem_carrier(st->carrier);
	}
#endif
	st->tone_ok = rx_tone_type == TONE_NONE || wx4818n_tone_heard((wx4818n_tone_t)rx_tone_type, s.flags);
}

static void audio_route(void)
{
	bool on = ((rx_audio || bcast_on) && !keyed) || beeping;	// beeping while keyed: DMR's permit (beep_tone())
	bool hold = amp_hold && !keyed;

	if (chip_ok) {
		gpio(GPIO_AUDIO, !rx_audio && !keyed);
	}
	// A tone takes the speaker from the receive audio: the source select has one input at a time
	mcu_pin_write(PIN_SPK_SEL_C12, false);
	// The tone and the broadcast receiver share the source with both lines low
	mcu_pin_write(PIN_SPK_SEL_E0, on && rx_audio && !beeping && !bcast_on);
	amp_users = (uint8_t)((rx_audio && !keyed && !spk_muted ? D168UV_AMP_RX : 0u) | (beeping ? D168UV_AMP_BEEP : 0u) |
			      (bcast_on && !keyed ? D168UV_AMP_BCAST : 0u) | (hold ? D168UV_AMP_HOLD : 0u));
	mcu_pin_write(PIN_SPK_AMP, amp_users != 0);
}

uint8_t d168uv_amp_users(void) { return amp_users; }

// Beeps (hal_radio_t.beep_tone): a square wave from TIM4 CH4 on PB9 into the speaker's audio line. The level sets
// the duty: the tone's fundamental goes as sin(pi * duty), so half the steps is full and fewer are quieter. A tone's
// silent lead powers the amplifier ahead of the tone
#define TONE_TIM	4u
#define TONE_CH		4u
#define TONE_STEPS	200u
#define BEEP_LEAD_MS	60u

static bool tx_air(void)
{
#if CONFIG_AIR
	return air_keyed;
#else
	return false;
#endif
}

static void beep_tone(uint16_t hz, uint8_t level)
{
	// Keyed in DMR, the transmitter waits for its first burst: the talk permit plays then (CAP_BEEP_NOT_ON_AIR's hold).
	// In FM and an air session PB9 carries the transmit tones and the samples, so no beep
	if (keyed && (mode != RADIO_MODE_DMR || tx_air())) {
		beeping = false;
		return;
	}
	if (hz == 0 || level == 0) {
		mcu_pin_analog(PIN_TONE);	// idle: high impedance, nothing on the audio line
	}
	if ((hz != 0) != beeping) {
		beeping = hz != 0;
		audio_route();
	}
	if (hz != 0 && level != 0 && mcu_pwm_init(TONE_TIM, TONE_CH, hz, TONE_STEPS)) {
		mcu_pwm_set(TONE_TIM, TONE_CH, (uint16_t)((level > 100u ? 100u : level) * (TONE_STEPS / 2u) / 100u));
		mcu_pin_af(PIN_TONE, 0, false);
	}
}

static void audio(bool on)
{
	// Closing, the amplifier stays on past the radio task's next pass (status()): cut at once after a DMR call, it
	// thumps in the speaker at any volume
	amp_hold = !on && (amp_users & D168UV_AMP_RX) != 0;	// only an amplifier the receive audio had on
	rx_audio = on;
	audio_route();
}

#if CONFIG_APRS_RX
// Mute APRS audio: the amplifier only. The decoder reads the receive audio behind the gate and the source select:
// closed, its input sits at full scale and no frame decodes
static void speaker_mute(bool mute)
{
	spk_muted = mute;
	audio_route();
}
#endif

#if CONFIG_AIR
bool d168uv_air_keyed(void)
{
	return keyed && air_keyed;
}

// An air key-up's PA, once the line input settled and samples flow (line_tap.h)
void d168uv_pa_on(uint16_t dac)
{
	mcu_dac_write(DAC_PA, dac);
	mcu_pin_write(PIN_TX_EN_E6, true);
}
#endif

uint16_t d168uv_rx_trim(void) { return trim; }
uint16_t d168uv_rx_filter(void) { return filter_now; }
bool d168uv_rx_audio(void) { return rx_audio; }
bool d168uv_rx_in(radio_mode_t m) { return tuned && !keyed && mode == m; }
bool d168uv_rx_digital(void) { return tuned && mode == RADIO_MODE_DMR; }

#if CONFIG_APRS || CONFIG_DTMF || CONFIG_FM_TX_TONES
// PB9's samples into the modulator in place of the microphone (the chip's line input), keyed in FM only. The
// microphone's supply goes off with it, so only PB9 reaches the chip
bool d168uv_line_in(bool on)
{
	if (!keyed || mode != RADIO_MODE_FM) {
		return !on;
	}
	mcu_pin_write(PIN_MIC_EN, !on);
	wx4818n_line_in(&wx, on, &line);
	return true;
}
#endif

#if CONFIG_DTMF || CONFIG_FM_TX_TONES
// FM transmit's tones (line_tones.h): PB9 alone into the modulator (the microphone off), the tones from the sample
// tap. Peaks in duty steps, about 25 Hz of deviation a step at 12.5 kHz: one tone near 1.4 kHz, DTMF's pair near
// 1.05 kHz together with the high tone a little louder, as the receivers' de-emphasis takes more off it
static const line_tones_t line_tones = {
	.line_in = d168uv_line_in,
	.play = line_tap_tones,
	.stop = line_tap_stop,
	.tone_amp = 56,
	.dtmf_low = 18,
	.dtmf_high = 24,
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

#if CONFIG_SUBTONE
#define DCS_TURNOFF_DHZ	1344u	// 134.4 Hz, in the tone's Hz x 10

// The DCS turn-off (hal_radio_t.tx_tail): the sub-audio generator from the code to a 134.4 Hz tone at the DCS level,
// the microphone off (PTT is up); off: no sub-audio, still keyed. tx_off() ends the transmission as always
static bool tx_tail(bool on)
{
	if (!keyed || mode != RADIO_MODE_FM || !tx_dcs) {
		return false;
	}
	if (on) {
		mcu_pin_write(PIN_MIC_EN, false);
		wx4818n_tx_tone(&wx, WX4818N_TONE_CTCSS, DCS_TURNOFF_DHZ, cal_word(1, CAL_TONE_DCS));
	} else {
		wx4818n_tx_tone(&wx, WX4818N_TONE_NONE, 0, 0);
	}
	return true;
}
#endif
uint16_t d168uv_chip_gpio(void) { return wx.gpio; }

// board.chip_reg: the WX4818N, chip 0
#if CONFIG_BCAST_FM
// The broadcast receiver on PB6 / PB7: SDA is released to the pin's pull-up and driven only low
static void i2c_scl(bool high) { mcu_pin_out(PIN_I2C_SCL, high, false); }
static void i2c_sda(bool high)
{
	if (high) {
		mcu_pin_in(PIN_I2C_SDA, MCU_PULL_UP);
	} else {
		mcu_pin_out(PIN_I2C_SDA, false, false);
	}
}
static bool i2c_sda_in(void) { return mcu_pin_read(PIN_I2C_SDA); }
static const i2c_gpio_t i2c = { .scl = i2c_scl, .sda = i2c_sda, .sda_in = i2c_sda_in, .delay_us = hal_delay_us, .half_us = 5 };

static void bcast_audio(bool on)
{
	bcast_on = on;
	audio_route();
}

// 32.768 kHz crystal, 75 us de-emphasis; the first power-up tunes to the bottom of the band
static const rda5807m_hal_cfg_t bcast_cfg = {
	.bus = &i2c, .delay_ms = hal_delay_ms, .audio_path = bcast_audio, .start_khz = 87500,
};

static void bcast_init(void)
{
	i2c_scl(true);
	i2c_sda(true);
	rda5807m_hal_init(&bcast_cfg);
}
#endif

bool d168uv_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
#if CONFIG_DMR
	if (chip == SCT_BOARD_CHIP || chip == SCT_BOARD_CHIP_OPTION) {
		return sct_board_chip_reg(chip, page, reg, val, write);
	}
#endif
	if (chip != 0 || page != 0 || !chip_ok) {
		return false;
	}
	*val = wx4818n_reg(&wx, reg, (uint16_t)*val, write);
	return true;
}

const hal_radio_t d168uv_radio = {
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
	.status = status,
	.audio = audio,
	.rx_sleep = rx_sleep,
#if CONFIG_REF_TRIM
	.ref_trim = ref_trim,
#endif
#if CONFIG_APRS_RX
	.speaker_mute = speaker_mute,
#endif
#if CONFIG_DMR
	.mic_gain = d168uv_modem_mic_gain,	// the baseband's codec: none without DMR
	.dmr_wake_listen = dmr_wake_listen,
#endif
	.beep_tone = beep_tone,
	.beep_lead_ms = BEEP_LEAD_MS,
	.dmr_tx_deaf = true,	// the RF chip stays in transmit for the whole DMR keying (chip_tx)
#if CONFIG_FM_TX_TONES
	.tx_tone = tx_tone,
	.tx_tone_key = tx_tone_key,
#endif
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
#if CONFIG_SUBTONE
	.tx_tail = tx_tail,
#endif
};

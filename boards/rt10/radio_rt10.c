// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT10 radio: the RF chip on its two-wire bus (hardware-rt10.md 7), an FD6818 or a BK4829 by its ID (rfchip_rt10.c),
// FM receive and transmit. The chip modulates the microphone itself; the PA is keyed through the supply pins and DAC B
// with the factory calibration's level (calibration_rt10.c). TX is refused without a calibration, outside the band, or
// with a tone the chip can't send.
//
// DMR (CONFIG_DMR, hardware-rt10.md 7.1): the FD6818's digital set, the modem on the shared glue (dmr_rt10.c). tx()
// only arms the transmitter; each burst then runs the FM key-up and key-down from the RF task (rt10_burst_on /
// rt10_burst_off)
//
// APRS (CONFIG_APRS_AFSK, hardware-rt10.md 7.2): the tones take DMR's path onto the reference, the modem's FM transmitter
// playing them on MOD1 with the FD6818's microphone off; receive takes the FD6818's FM audio through the modem
#include "rt10.h"
#include "dmr_rt10.h"
#include "config.h"
#include "hal_dtmf.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "radio/apc_ramp.h"
#include "radio/ref_trim.h"
#include "modem/hrc7000/hrc7000.h"
#include "rf/rfbus/rfbus_i2c.h"
#include "rf/bk48xx/bk48xx.h"
#include "rf/bk48xx/bk48xx_id.h"
#include "rfchip_rt10.h"
#if CONFIG_DMR
#include "dmr_glue.h"
#endif
#if CONFIG_APRS_AFSK
#include "hrc_afsk.h"
#include "hrc_board.h"
#include "fm_rx_audio.h"
#endif

#define FD_ADDR7	0x71u	// 0xE2 / 0xE3 on the wire
#define TX_TONE_GAIN	48u	// FM TX tone generator level (0..127)
#define RX_QUIET_MS	150u	// after an FM key-down the chip reads as a carrier for a moment: the squelch stays shut
#define SPK_SWITCH_MS	10u	// the AF gate before the amplifier on, after it off
#define APC_STEPS	180u	// ramp length: 180 steps of 2 us (hardware-rt10.md 5)
#define APC_STEP_US	2u
#define TX_END_US	100u	// key-down: between the PA pins, the receiver's retune and the RX supply
#define CTCSS_MIN_X10	600u
#define CTCSS_MAX_X10	2600u
#define DAC_C_INIT	1762u	// DAC channel C at set-up, as on the other HR_C7000 radios
#define MODEM_MIC_DB	0u	// the modem's ADC gain at set-up; a transmission sets its own
// FM voice through the modem's codec (modem-hrc7000.md 8.4): 11 dB matches the other HR_C7000 radios; the RT10's
// reference runs ~1.21x higher than the formula's nominal slope, so 3 caps 12.5 kHz voice near ~1.8 kHz (~2.1 kHz
// with 342 Hz CTCSS, under 2.5 kHz) and 8 caps 25 kHz voice near ~4.0 kHz (~4.7 kHz with 684 Hz CTCSS, under 5 kHz)
#define FM_MIC_DB	11u
// FM_DEV_COEF b23:16 (hrc7000_t.fm_tx_limit) at 12.5 / 25 kHz: for the microphone, and open for the APRS tones, whose
// level is their own (modem-hrc7000.md 8.4)
#define FM_LIMIT_12K5	3u
#define FM_LIMIT_25K	8u
#define FM_LIMIT_TONES	0x0Fu

static void fd_scl(bool high) { hrc_pin_write(PIN_FD_SCL, high); }
// Open drain: released to the pull-up for a 1
static void fd_sda(bool high)
{
	if (high) {
		hrc_pin_in(PIN_FD_SDA);
	} else {
		hrc_pin_out(PIN_FD_SDA, false);
	}
}
static bool fd_sda_in(void) { return hrc_pin_read(PIN_FD_SDA); }

static const i2c_gpio_t fd_i2c = {
	.scl = fd_scl, .sda = fd_sda, .sda_in = fd_sda_in, .delay_us = hal_delay_us, .half_us = 2,
};
static rfbus_i2c_t fd_bus;
static uint16_t fd_id;
static uint16_t fd_rev;	// register 0x01
static bool fd_ok;		// the chip answered with an FD6818's or a BK4829's ID: the radio is driven
static bool audio_open;
static bool transmitting;
static uint32_t tx_end_ms;	// when the last FM transmission ended (tx_stop): the squelch reads closed for a while
static bool have_rx;
static bool asleep;		// rx_sleep(true): the receiver is off until rx_sleep(false) or the next rx()
static volatile int16_t tuned_ppb;	// the trim the receiver was last set up with (rx_set, a burst's TX off)
static volatile int16_t trim_ppb;	// hal_radio_t.ref_trim: taken at the next tune
static uint32_t rx_hz;
static radio_bw_t rx_bw = RADIO_BW_12K5;
static subtone_t rx_tone;
static rt10_tx_plan_t plan;
static hrc7000_t modem;
static volatile bool pcm_on;	// the modem plays CPU samples (a beep, DMR voice): rt10_speaker_pcm()
static radio_mode_t mode = RADIO_MODE_FM;	// DMR only with CONFIG_DMR
static volatile bool dmr_armed;	// DMR TX armed by tx(): the bursts key the RF
static bool tx_wide;		// the FM transmission is at 25 kHz (the modem's deviation for APRS)
#if CONFIG_DMR
static uint32_t tx_hz;		// the armed transmission's frequency
static void dmr_disarm(void);
#endif
#if CONFIG_APRS_AFSK
static bool afsk_tx;		// APRS tones on the reference (afsk_tx_route)
static bool afsk_stopping;	// tx_stop ends the tones: the voice path isn't restored, the modem goes idle next
static bool aprs_listen;	// APRS takes the FD6818's FM audio through the modem (aprs_listen_route)
static bool afsk_tx_route(bool on);
static void aprs_listen_route(bool on);
static void modem_fm(void);

// PCM amplitude per AFSK level step (level 50 is the nominal 3 kHz peak): the reference's modulation slope, set on the
// SDR bench (hardware-rt10.md 7.2)
static const hrc_afsk_board_t afsk_board = {
	.tx_route = afsk_tx_route, .listen = aprs_listen_route, .amp_per_level = 55,
};
#endif

// The shared PTT line's gate trusts no new press while this is set (drivers/input/sharedptt). DMR TX keys the RF per
// burst while armed, without setting transmitting
bool rt10_radio_transmitting(void)
{
	return transmitting || dmr_armed;
}

void rt10_rf_info(uint16_t *id, uint32_t *nacks)
{
	*id = fd_id;
	*nacks = fd_bus.nacks;
}

uint16_t rt10_rf_rev(void)
{
	return fd_rev;
}

static bool cal_read(uint32_t addr, void *buf, uint32_t len)
{
	return hrc_flash_spi0.read(addr, buf, len);
}

// The modem's DC bias: the TX center byte and the step's modulation byte in RF_MOD_BIAS_CTRL, as on the other HR_C7000
// radios. Its MOD1 level is the TCXO's control voltage, so it sets the frequency of the FD6818 (hardware-rt10.md 4.1);
// unwritten, the radio sat 28 ppm low. Written at start-up and at every receive set-up, for the step's byte
static void write_bias(uint32_t hz)
{
	hrc7000_wr(&modem, C7_RF_MOD_BIAS, hrc7000_mod_bias(rt10_cal_tx_center(), rt10_cal_mod(hz)));
}

static void init(void)
{
	board_rf_safe();
	rt10_cal_load(cal_read);
	// DAC B (the PA control) and C to their pins, as on the other HR_C7000 radios; without it the PA gets
	// no drive
	hrc_modem_analog_init(DAC_C_INIT);
	uint32_t irq = hrc_irq_save();
	IO_DIPLEX2 &= ~IO_DIPLEX2_DAC_C;
	hrc_irq_restore(irq);
	hrc_dac_b_power(false);	// powered only for a transmission
	hrc7000_attach(&modem, (volatile uint32_t *)HRC7000_REG_BASE, (volatile uint8_t *)HRC7000_BUF_BASE);
	hrc7000_power_on_init(&modem, rt10_cal_tx_center(), MODEM_MIC_DB);
	write_bias(RT10_BIAS_DEFAULT_HZ);
	// Before the FD6818 check: board.afsk is hrc_afsk either way, and its receive start calls these hooks
	hrc_board_t hb = { 0 };
#if CONFIG_APRS_AFSK
	hb.aprs = &afsk_board;
#endif
#if CONFIG_DMR
	rt10_dmr_init(&modem, &hb);
#endif
	hrc_board_attach(&modem, &hb);
	hrc_pin_in(PIN_RF_CSS);
	hrc_pin_in(PIN_RF_SQ);
	hrc_pin_out(PIN_FD_SCL, true);
	rfbus_i2c_attach(&fd_bus, &fd_i2c, FD_ADDR7, hal_delay_ms);
	fd_bus.crit_enter = hrc_irq_save;
	fd_bus.crit_exit = hrc_irq_restore;
	bk48xx_id_t id = bk48xx_id_start(&fd_bus.bus, rt10_rf_drives);
	fd_id = id.id;
	fd_rev = id.rev;
	fd_ok = rt10_rf_attach(&fd_bus.bus, fd_id) != RT10_RF_NONE;
	if (!fd_ok) {
		return;
	}
	rt10_rf_init();
}

// The FD6818's AF output: the speaker's audio with the squelch open; in DMR the modem's input, and while APRS listens
// the modem's copy for the demodulator, both whatever the squelch does
static bool af_on(void)
{
#if CONFIG_APRS_AFSK
	if (aprs_listen) {
		return true;
	}
#endif
	return audio_open || mode == RADIO_MODE_DMR;
}

// The speaker (hardware-rt10.md 3): the amplifier (PTB8) is on for an open squelch (audio()) or while the modem plays
// samples (a beep, DMR voice), off while keyed. The FD6818's AF reaches it only through PTB13, high for an open squelch
// alone, so a beep or a call doesn't come with the receiver's noise. The AF passes
// 10 ms before the amplifier turns on and stops 10 ms after it turns off, when the caller may wait (the radio task:
// audio()); the modem's PCM hook switches at once
static bool amp_out, af_out;

static void amp_update(bool may_wait)
{
	bool af = audio_open && !transmitting;
	bool amp = (audio_open || pcm_on) && !transmitting;
	if (!amp && amp_out) {
		hrc_pin_write(PIN_AMP_EN, false);
		amp_out = false;
		if (may_wait && af_out && !af) {
			hal_delay_ms(SPK_SWITCH_MS);
		}
	}
	if (af != af_out) {
		hrc_pin_write(PIN_SPK_FD, af);
		af_out = af;
		if (may_wait && af && amp && !amp_out) {
			hal_delay_ms(SPK_SWITCH_MS);
		}
	}
	if (amp && !amp_out) {
		hrc_pin_write(PIN_AMP_EN, true);
		amp_out = true;
	}
}

#if CONFIG_DMR
void rt10_speaker_pcm(bool on)
{
	if (on != pcm_on) {
		pcm_on = on;
		amp_update(false);
	}
}
#endif

#if CONFIG_DMR && CONFIG_AIR
static bk48xx_air_t air_rx;	// the open session's, kept while the radio is out of DMR mode

// The session opens after the first tune and can span more tunes and mode changes
void rt10_rx_profile(const air_profile_t *p)
{
	air_rx = p == NULL ? BK48XX_AIR_OFF : p->shape == AIR_SHAPE_C4FM ? BK48XX_AIR_C4FM : BK48XX_AIR_OTHER;
	rt10_rf_air(air_rx, !transmitting && !dmr_armed);
}
#endif

static void set_mode(radio_mode_t m)
{
#if CONFIG_DMR
	if (!fd_ok || m == mode) {
		return;
	}
	if (m == RADIO_MODE_DMR) {
		rt10_rf_mode(true);
#if CONFIG_AIR
		rt10_rf_air(air_rx, !transmitting && !dmr_armed);	// back under an open session
#endif
		DAC_DATA_C = rt10_rf_dmr_dac_c();
		rt10_dmr_enter(hrc7000_mod_bias(rt10_cal_tx_center(), rt10_cal_mod(have_rx ? rx_hz : RT10_BIAS_DEFAULT_HZ)),
			       rt10_rf_iq_invert());
		mode = RADIO_MODE_DMR;
	} else {
		dmr_disarm();
		rt10_dmr_leave();
		DAC_DATA_C = DAC_C_INIT;
		rt10_rf_mode(false);
		mode = RADIO_MODE_FM;
#if CONFIG_APRS_AFSK
		modem_fm();	// leaving DMR left the modem idle
#endif
	}
	have_rx = false;	// the next rx() retunes
#else
	(void)m;	// FM only without CONFIG_DMR
#endif
}

static bool tx_stop(void);

// The frequency the synthesizer is set to: the reference trim moves receive and transmit together
static uint32_t synth_hz(uint32_t hz)
{
	return ref_trim_tune_hz(hz, trim_ppb);
}

// keep (the end of a DMR transmission, rt10_dmr_tx_end): the last burst's TX off already set the receiver up; on the
// same channel and trim it stays as it is, since a new set-up would blind it for a reply just after our last burst
static bool rx_set(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone_in, bool keep)
{
	if (!board_in_band(hz, false)) {
		return false;
	}
#if CONFIG_DMR
	dmr_disarm();	// a retune ends DMR TX (the hotspot's rx() disarms too)
#endif
	bool from_tx = tx_stop();
	bool back = keep && mode == RADIO_MODE_DMR && have_rx && hz == rx_hz && !asleep && !from_tx &&
		tuned_ppb == trim_ppb;
	rx_hz = hz;
	rx_bw = bw;
	rx_tone = rx_tone_in != NULL ? *rx_tone_in : (subtone_t){ TONE_NONE, 0 };
	have_rx = true;
	asleep = false;
	if (!fd_ok) {
		return true;
	}
	if (back) {
#if CONFIG_DMR && CONFIG_AIR
		rt10_rf_air(air_rx, true);	// receiving already (back: DMR mode), maybe on the transmission's bandwidth
#endif
		return true;
	}
	tuned_ppb = trim_ppb;
	write_bias(hz);
	rt10_rf_rx(synth_hz(hz), bw == RADIO_BW_25K, &rx_tone, af_on());	// DMR: the digital set's bandwidth
	if (from_tx) {
		hal_delay_us(TX_END_US);	// key-down: the retune, then the RX supply
	}
	hrc_pin_write(PIN_RX_SUPPLY, true);
	return true;
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone_in)
{
	return rx_set(hz, bw, rx_tone_in, false);
}

static void apc_ramp(uint16_t target, bool up)
{
	for (uint16_t i = 0; i <= APC_STEPS; i++) {
		DAC_DATA_B = apc_ramp_level(target, up ? i : (uint16_t)(APC_STEPS - i), APC_STEPS);
		hal_delay_us(APC_STEP_US);
	}
}

static void audio_set(bool on, bool may_wait);

#if CONFIG_DMR
// DMR TX, armed at the key-up (hardware-rt10.md 7.1). The RF stays receiving until the first burst's RF TX interrupt;
// the modem's bias gets the step's modulation byte for the TX frequency, the FD6818 the PA gain
static bool dmr_tx(uint32_t hz, uint8_t power)
{
	rt10_tx_plan_t p;
	if (!fd_ok || !board_in_band(hz, true) || !rt10_cal_tx_plan(hz, power >= 1, &p)) {
		return false;
	}
	dmr_disarm();
	plan = p;
	tx_hz = hz;
	write_bias(hz);
	hrc7000_set_rf_tx_lead(&modem, rt10_dmr_rf_tx_lead(p.on_us));
	rt10_rf_dmr_tx_prepare(p.pa_gain);
	DAC_DATA_B = 0;
	hrc_dac_b_power(true);
	dmr_armed = true;
	hrc_rfburst_arm();
	return true;
}

static void dmr_disarm(void)
{
	if (dmr_armed) {
		hrc_rfburst_disarm();
		dmr_armed = false;
		DAC_DATA_B = 0;
		hrc_dac_b_power(false);
		write_bias(rx_hz);
	}
}

// One burst's TX on (hardware-rt10.md 7.1): the key-up delay, the RX supply off, the FD6818 to
// the TX frequency (its TX AF word first) in its TX state, PA select and TX supply on, DAC B ramped up. The key-up
// delay counts from the RF TX interrupt: the task's wake takes part of it
void rt10_burst_on(hrc_rfburst_wait_fn at, hrc_rfburst_wait_fn wait)
{
	(void)wait;
	at(plan.on_us);
	hrc_pin_write(PIN_RX_SUPPLY, false);
	rt10_rf_burst(synth_hz(tx_hz), true);
	DAC_DATA_B = 0;
	hrc_pin_write(PIN_PA_SELECT, true);
	hrc_pin_write(PIN_TX_SUPPLY, true);
	apc_ramp(plan.dac, true);
}

// The burst's TX off: the hold until its last symbol (none when now), the ramp down, TX supply and PA select off,
// 100 us, the FD6818 back to the receive frequency, 100 us, the RX supply on. The key-down delay
// counts from its RF RX interrupt; the hold to the burst's end takes its place. Returns how late the ramp down
// started, in us
void rt10_burst_off(hrc_rfburst_wait_fn wait)
{
	(void)wait;
	apc_ramp(plan.dac, false);
	DAC_DATA_B = 0;
	hrc_pin_write(PIN_TX_SUPPLY, false);
	hrc_pin_write(PIN_PA_SELECT, false);
	hal_delay_us(TX_END_US);
	rt10_rf_burst(synth_hz(rx_hz), false);
	hal_delay_us(TX_END_US);
	hrc_pin_write(PIN_RX_SUPPLY, true);
	tuned_ppb = trim_ppb;
}
#endif

// The modem in FM: receiving while APRS listens (its FM playback off), else idle. DMR keeps the modem's own state
static void modem_fm(void)
{
	if (mode != RADIO_MODE_FM) {
		return;
	}
#if CONFIG_APRS_AFSK
	hrc_afsk_modem_fm(aprs_listen, rx_bw == RADIO_BW_25K);
#else
	hrc7000_fm_idle(&modem);
#endif
}

// The microphone in an FM transmission: off under the RF chip's tones and the tail
static void fm_mic(bool on)
{
	hrc7000_codec_mute(&modem, !on, false);
}

// FM voice: the microphone goes through the modem's codec, and its FM transmitter modulates the reference as DMR's
// 4FSK does (hardware-rt10.md 5). The sub-audio is the RF chip's
static void fm_voice(void)
{
	modem.fm_tx_limit[0] = FM_LIMIT_12K5;
	modem.fm_tx_limit[1] = FM_LIMIT_25K;
	hrc7000_set_mic_gain(&modem, FM_MIC_DB);
	hrc7000_set_subtone(&modem, true, HRC7000_TONE_NONE, 0);
	fm_mic(true);
	hrc7000_fm_tx(&modem, tx_wide);
}

// The key-up (hardware-rt10.md 5): the TX words while still receiving, speaker off, PA select and
// TX supply low; then the calibration's delay, the RX supply off, the chip to f in its TX state, PA select and TX
// supply on, and DAC B ramped up to the calibration's level. The voice comes from the modem's FM transmitter (fm_voice)
static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone)
{
	if (mode == RADIO_MODE_DMR) {
#if CONFIG_DMR
		return dmr_tx(hz, power);
#else
		return false;
#endif
	}
	subtone_t tone = tx_tone != NULL ? *tx_tone : (subtone_t){ TONE_NONE, 0 };
	if (tone.type == TONE_CTCSS && (tone.value < CTCSS_MIN_X10 || tone.value > CTCSS_MAX_X10)) {
		return false;
	}
	if ((tone.type == TONE_DCS || tone.type == TONE_DCS_INV) && tone.value > 0777u) {
		return false;
	}
	rt10_tx_plan_t p;
	// Power index 1 ("H") is the calibration's high set, "L" its low one
	if (!fd_ok || !board_in_band(hz, true) || !rt10_cal_tx_plan(hz, power >= 1, &p)) {
		return false;
	}
	tx_stop();
	asleep = false;
	plan = p;
	tx_wide = bw == RADIO_BW_25K;	// the RF chip's sub-audio and tones go by band; the modem's voice and APRS by bandwidth
	rt10_rf_tx_prepare(&tone, hz, p.pa_gain);	// AF muted too
	hrc_pin_write(PIN_AMP_EN, false);
	hrc_pin_write(PIN_SPK_FD, false);
	amp_out = false;
	af_out = false;
	hrc_pin_write(PIN_PA_SELECT, false);
	hrc_pin_write(PIN_TX_SUPPLY, false);

	hal_delay_us(p.on_us);
	hrc_pin_write(PIN_RX_SUPPLY, false);
	rt10_rf_tx_tune(synth_hz(hz), tx_wide);
	DAC_DATA_B = 0;
	fm_voice();
	hrc_dac_b_power(true);
	hrc_pin_write(PIN_PA_SELECT, true);
	hrc_pin_write(PIN_TX_SUPPLY, true);
	transmitting = true;
	apc_ramp(p.dac, true);
	return true;
}

// The key-down without the retune: the chip back to RX (still on the TX frequency), the
// calibration's delay, the ramp down, TX supply and PA select off. True when there was a transmission; rx() then
// retunes and turns the RX supply on
static bool tx_stop(void)
{
	if (!transmitting) {
		return false;
	}
#if CONFIG_APRS_AFSK
	if (afsk_tx) {
		afsk_stopping = true;
		hrc_afsk.tx_stop();	// the core stops the tones first; this is the safety net
		afsk_stopping = false;
	}
#endif
	rt10_rf_tx_end();
	fm_mic(true);
	modem_fm();
	hal_delay_us(plan.off_us);
	apc_ramp(plan.dac, false);
	DAC_DATA_B = 0;
	hrc_pin_write(PIN_TX_SUPPLY, false);
	hrc_pin_write(PIN_PA_SELECT, false);
	hrc_dac_b_power(false);
	hal_delay_us(TX_END_US);
	transmitting = false;
	tx_end_ms = hal_millis();
	audio_set(audio_open, false);
	return true;
}

// keep: as in rx_set
static void tx_end(bool keep)
{
#if CONFIG_DMR
	dmr_disarm();	// the RF task finishes the burst it is in; rx_set() then sets the receiver up again
#endif
	if (have_rx) {
		rx_set(rx_hz, rx_bw, &rx_tone, keep);	// stops the transmission first
	} else if (tx_stop()) {
		hrc_pin_write(PIN_RX_SUPPLY, true);
	}
}

static void tx_off(void)
{
	tx_end(false);
}

#if CONFIG_DMR
// hrc_dmr_board_t.tx_end (dmr_rt10.c): the last burst's TX off left the receiver on
void rt10_dmr_tx_end(void)
{
	tx_end(true);
}
#endif

// FM TX tone (1750 Hz burst, roger beep, CW ID): the chip's tone generator instead of the microphone
static bool tx_tone(uint16_t hz)
{
	if (!transmitting) {
		return false;
	}
	fm_mic(hz == 0);
	rt10_rf_tone(hz, TX_TONE_GAIN);
	return true;
}

#if CONFIG_DTMF
static bool tx_dtmf(char digit)
{
	uint16_t low = 0, high = 0;
	if (!transmitting || (digit != 0 && !dtmf_pair(digit, &low, &high))) {
		return false;
	}
	fm_mic(digit == 0);
	rt10_rf_dtmf(low, high);
	return true;
}
#endif

// The sub-audio turn-off tail; the core holds the carrier for it
static bool tx_tail(bool on)
{
	if (!transmitting || !rt10_rf_tx_tail(on)) {
		return false;
	}
	fm_mic(!on);	// PTT is up: the microphone off for the tail
	return true;
}

static bool tx_tone_key(bool down)
{
	if (!transmitting) {
		return false;
	}
	rt10_rf_tone_key(down);
	return true;
}

// Battery save: the chip idle and the receiver's supply off. Waking retunes with the last rx() settings
static void rx_sleep(bool sleep)
{
	if (!fd_ok || transmitting || dmr_armed || !have_rx || sleep == asleep) {
		return;
	}
	if (sleep) {
		rt10_rf_idle();
		hrc_pin_write(PIN_RX_SUPPLY, false);
		asleep = true;
	} else {
		rx(rx_hz, rx_bw, &rx_tone);
	}
}

#if CONFIG_REF_TRIM
// Taken at the next tune, so the chip's bus stays the radio task's: true asks the core for one
static bool ref_trim(int16_t ppb)
{
	trim_ppb = ppb;
	return true;
}
#endif

static void status(radio_status_t *st)
{
	if (!fd_ok || asleep) {
		st->rssi_dbm = -160;
		st->noise = 0;
		st->carrier = false;
		st->tone_ok = false;
		return;
	}
	// The same scale as the BK4819's 0x67: half dB from -160 dBm, at the chip's input
	uint16_t r67, r65;
	bk48xx_read_status(&fd_bus.bus, &r67, &r65);
	st->rssi_dbm = bk48xx_rssi_dbm(r67);
	// The chip's floor (38-44 raw at 902-928 MHz) lifted above the core's squelch levels, as on the other FD6818
	// radios (bk48xx.h): read raw, every level opened on noise
	st->noise = bk48xx_noise(r65);
	if (hal_millis() - tx_end_ms < RX_QUIET_MS) {
		st->noise = 0xFF;	// back in receive the chip reads as a carrier for a moment: no burst of noise at the unkey
	}
	st->carrier = false;
	// The chip's compare (GPIO0) and squelch (GPIO6) lines; the driver clears a held match (hardware-rt10.md 7)
	bool analog = mode != RADIO_MODE_DMR;
	bool gate = rt10_rf_tone_gate(&rx_tone, hrc_pin_read(PIN_RF_SQ), hrc_pin_read(PIN_RF_CSS), analog,
				      analog && !transmitting);
	st->tone_ok = rx_tone.type == TONE_NONE || !analog || gate;
#if CONFIG_SYNTH_LOCK
	// A burst's TX retunes under this poll: only the receive state says anything
	st->unlocked = !transmitting && !dmr_armed && rt10_rf_unlocked();
#endif
}

// may_wait: the radio task's call (hal_radio_t.audio) may take the speaker's 10 ms steps; tx_stop(), on the burst
// path too, doesn't
static void audio_set(bool on, bool may_wait)
{
	audio_open = on;
	if (transmitting) {
		return;		// muted until tx_stop() restores this
	}
	// While DMR TX is armed the RF task owns 0x47 (its TX word in a burst, the digital receive word after it); DMR's
	// AF is never muted, so there is nothing to write here, and a write could land inside a burst
	if (fd_ok && !dmr_armed) {
		rt10_rf_set_af(af_on());
	}
	amp_update(may_wait);
}

static void audio(bool on)
{
	audio_set(on, true);
}

#if CONFIG_APRS_AFSK
// APRS AFSK (hrc_afsk.c): the tones go the way FM voice does (fm_voice), the prompt FIFO in the microphone's place.
// False when the radio isn't transmitting FM
static bool afsk_tx_route(bool on)
{
	if (on && (!transmitting || mode != RADIO_MODE_FM)) {
		return false;
	}
	if (on == afsk_tx) {
		return true;
	}
	afsk_tx = on;
	if (on) {
		fm_mic(true);	// the codec's mute would silence the tones too
		modem.fm_tx_limit[0] = modem.fm_tx_limit[1] = FM_LIMIT_TONES;
		hrc_afsk_modem_tx(true, tx_wide);
	} else {
		hrc_afsk_modem_tx(false, tx_wide);
		if (!afsk_stopping) {
			fm_voice();	// the rest of the transmission: the microphone, as on the other boards
		}
	}
	return true;
}

// APRS receive: the modem in FM receive copies its input, the FD6818's demodulated audio, to the CPU (fm_rx_audio.c).
// The FD6818's AF output stays on with the squelch shut (the amplifier gate keeps the speaker quiet), and the modem's
// own FM playback stays off: the speaker hears the FD6818 directly
static void aprs_listen_route(bool on)
{
	aprs_listen = on;
	if (!transmitting) {	// tx_stop() applies it
		modem_fm();
	}
	if (fd_ok && !transmitting && !dmr_armed) {	// armed: the RF task owns 0x47 (audio_set)
		rt10_rf_set_af(af_on());
	}
}
#endif

// The debug link's CHIP_REG (board.chip_reg): chip 0 is the RF chip (rt10_rf_chip_reg). Bench use: on the FD6818 a
// radio task write between the page selects would land on page 1
bool rt10_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	uint32_t nacks = fd_bus.nacks;
	return fd_ok && rt10_rf_chip_reg(chip, page, reg, val, write) && fd_bus.nacks == nacks;
}

const hal_radio_t rt10_radio = {
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
#if CONFIG_DMR
	.dmr_tx_end = hrc_dmr_tx_end,
#endif
	.status = status,
	.audio = audio,
	.tx_tone = tx_tone,
	.tx_tail = tx_tail,
	.tx_tone_key = tx_tone_key,
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
	.rx_sleep = rx_sleep,
#if CONFIG_REF_TRIM
	.ref_trim = ref_trim,
#endif
};

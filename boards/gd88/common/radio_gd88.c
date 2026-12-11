// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 radio, either SoC: a main transceiver chip and an LO chip on one bit-banged 3-wire bus, the superhet's RX
// paths and analog FM. The same scheme and chip set-up as hardware-db25d.md 4.
//
// Units differ in their RF chips: the main chip is a BK4819, an FD6818 or the 0x7813 part, the LO any of those or an
// AT1141 PLL. The shared superhet layer (rf/superhet/superhet_chips.h) reads each chip's ID and binds its driver; this
// file drives the pair through the superhet ops and adds the wiring, which GPIO does what on each part.
//
// Receive on f: the LO chip synthesizes f + IF (GD88_IF_HZ: 45 MHz on A, 51.55 MHz on B), the main chip receives and
// demodulates at the IF. An AT1141 LO runs low-side, f - IF, from 400 to 440 MHz. On A the LO chip's GPIO4 / GPIO5 also
// select the band's path (GD88_BAND_LO_GPIO). DAC A isn't used.
//
// Analog FM transmit (GD88_TX=1, A only): the main chip is tuned to f and modulates the microphone, the LO chip is
// off. The PA is B's: A sends B the drive from A's page and the page's delays (RX2_TX, before
// every transmission), then raises its TX line PTB2; B keys the PA on that edge and ramps its DAC B, and drops it on
// the falling edge. A never writes DAC B. TX is refused without a valid page, outside the bands, with a tone other
// than CTCSS, or when B doesn't take the drive. DMR transmit runs the same sequence once per burst (gd88_burst_on /
// gd88_burst_off, on the shared RF-burst task), with the drive stepped at the key-up rule's points instead of ramped
// (radio/pa_keyup.h): A plans them and sends B their times after the TX line's edge.
#include "gd88_rf.h"
#include "config.h"
#include "hal_dtmf.h"
#include "radio/radio.h"
#include "radio/radio_squelch.h"
#include "radio/ref_trim.h"
#include "platform.h"
#include "hal_time.h"
#include "rf/rfbus/rfbus.h"
#include "rf/superhet/superhet_chips.h"
#include "modem/hrc7000/hrc7000.h"
#include "audio_pcm.h"
#include "audio/afsk_tonegen/afsk_tonegen.h"
#include "fm_rx_audio.h"
#if CONFIG_DMR && GD88_TX && CONFIG_SFR
#include "rx2/rx2_dmr.h"
#endif
#if CONFIG_DMR && GD88_DMR_TX && GD88_TX
#include "radio/pa_keyup.h"
#endif

// TODO(gd88): unknown, needs a radio: DAC C's role on each SoC. These are hardware-db25d.md's levels. Not receive gain
// or front-end tuning: on A, 0 to 4095 leave the RSSI on VHF and UHF unchanged; a reference
// frequency trim or a transmit-only role is left
#define DAC_C_INIT		1762u			// at init, and 1780 once receive is set up
#define DAC_C_RX		1780u

#define IF_HZ			GD88_IF_HZ
#define LOW_SIDE_FROM_HZ	400000000u	// any LO but a BK4819: f - IF from here to LOW_SIDE_TO_HZ
#define LOW_SIDE_TO_HZ		440000000u
#define UHF_FROM_HZ		280000000u

#ifndef GD88_TX_TONE_GAIN
#define GD88_TX_TONE_GAIN	BK4819_TONE_GAIN_STOCK
#endif
// The main chip's PA gain (0..15) on a part that takes one per transmission (FD6818): FM and DMR take the page's value
// at the calibration point at or below the frequency (gd88_cal_main_pa); a BK4819 the top, its fixed level. The power
// is set by the PA after it (B's DAC B)
#define MAIN_PA_GAIN		GD88_MAIN_PA_MAX
// AFSK at level 50 on a BK4819 main: about 3 kHz peak (aprs.md 5.2) through 0x40's deviation scale
// (bk4819_tone_deviation), not the tone's gain (the voice word gave 4.8 kHz at any gain from 13 to 48). The deviation
// rises about 10 Hz per count from GD88_AFSK_DEV_ZERO (SDR bench, 0x448 to 0x4D9); level 50 adds GD88_AFSK_DEV_SPAN
// (3.0 kHz measured; level 25 2.1 kHz). Never above the voice word (4.8 kHz): level 100 would give 6.8 kHz
#ifndef GD88_AFSK_DEV_SPAN
#define GD88_AFSK_DEV_SPAN	0x129u
#endif
#define GD88_AFSK_DEV_ZERO	0x2FAu
#define GD88_AFSK_DEV_MAX	0x4D0u
// Speaker volume steps 1..RADIO_VOLUME_MAX as one level in dB for both paths: 3 dB a step, GD88_VOL_TOP_DB at the
// top, so step 1 is 45 dB below it. Step 0 is mute. FM: the main chip's AF level (bk4819_set_af_level_db). Beeps and
// DMR voice leave the modem's line out: its DAC gain down to the DAC's floor, then a gain on the samples. The speaker
// amplifier after them is loud: 24 dB down was still loud in a room. Decoded DMR voice is close to full scale:
// measured at the speaker, its level stops following the gain above about +6 dB and the sound distorts from 0 dB up
#ifndef GD88_VOL_TOP_DB
#define GD88_VOL_TOP_DB		0
#endif
// Decoded digital voice (DMR, NXDN, P25) on top of the volume, measured against FM: 1 dB puts all three within about
// 1 dB of narrow FM at 2.5 kHz deviation at the speaker, on A and on B (more was too loud). The gain goes on the
// samples through a peak limiter (hal_radio_t.spk_voice_db, radio/voice_gain.h), so loud peaks stay under full scale
// instead of clipping
#ifndef GD88_VOICE_BOOST_DB
#define GD88_VOICE_BOOST_DB	1
#endif
// FM's level on the same steps: the main chip's AF DAC held at GD88_FM_DAC, its AF gains at vol_db + GD88_FM_TOP_DB.
// Set, before GD88_VOICE_BOOST_DB, so that one speech clip plays about as loud on both at every step, measured at the
// speaker by microphone: DMR decoding to -6 dBFS peaks, FM peaking at 2.5 kHz deviation on a 12.5 kHz channel. At
// DAC 0 and the gains' top FM was 19-20 dB quieter; DAC 2 adds about 15 dB. Step 1 is then the gains' floor
// (BK4819_AF_MIN_DB). A test signal of tones changing every 20 ms is no reference here: the vocoder loses about 13 dB
// on it, about 6 on steady tones
#ifndef GD88_FM_DAC
#define GD88_FM_DAC		2u
#endif
#ifndef GD88_FM_TOP_DB
#define GD88_FM_TOP_DB		0
#endif
// While APRS listens (aprs_listen) the main chip's AF stays on at this level whatever the squelch (lower only at the
// lowest volume steps, GD88_APRS_AF_CUT_DB): the demodulator reads it through the modem's FM copy, and the speaker
// takes the modem's playback of that copy instead
#ifndef GD88_APRS_AF_DB
#define GD88_APRS_AF_DB		(-12)
#endif
// The modem's playback of that copy sits this far above the volume's line out level: the speaker then matches the main
// chip's own AF within 0.5 dB at every step (by microphone)
#ifndef GD88_APRS_PLAY_DB
#define GD88_APRS_PLAY_DB	5
#endif
// Below the line out's floor (HRC7000_DAC_MIN_DB) the playback can't go lower, so the main chip's AF goes down by the
// rest, by up to this much: the demodulator still gets the copy at a level it decodes
#ifndef GD88_APRS_AF_CUT_DB
#define GD88_APRS_AF_CUT_DB	12
#endif
#define TX_RX_OFF_US		50u		// RX paths off, then this long before the transmitter is tuned
#define TX_SETTLE_MS		3u		// the chip's VCO calibration, before the PA is selected
#define TX_SUPPLY_US		200u		// B: PA select, then this long before the TX supply
#define PA_RAMP_US		(GD88_APC_STEPS * GD88_APC_STEP_US)	// B's ramp up or down
#define PA_SLACK_US		200u		// B's task wake-up after the edge, with room
#define TX_END_PATH_US		300u		// PA select off, then this long before the receiver is retuned
#define TX_END_RX_US		200u		// after the RX path is switched on again
#define BIAS_DEFAULT_HZ		450000000u	// the modulation balance's frequency before one is known
#define CTCSS_MIN_X10		600u
#define CTCSS_MAX_X10		2600u

static rfbus_3w_t bus_main, bus_lo;
static superhet_chips_t rf;	// both chips, found and bound at init
static const superhet_main_t *const rf_main = &rf.main;
static hrc7000_t modem;
static bool supported;		// both chips answered as parts this drives
static uint32_t rx_hz;
static radio_bw_t rx_bw = RADIO_BW_12K5;
static subtone_t rx_tone;
static bool have_rx;
static bool asleep;		// rx_sleep(true): the receiver is off until rx_sleep(false) or the next rx()
static bool transmitting;
static bool audio_open;		// what audio() was last asked, restored after a transmission
static bool vol_muted;		// volume step 0: the chip output stays off whatever audio() asks
static int8_t vol_db;		// the level of the current step (vol_level_db)
static uint8_t vol_pct = 50;

static unsigned vol_step(uint8_t percent)
{
	unsigned step = (percent * RADIO_VOLUME_MAX + 50u) / 100u;
	return step > RADIO_VOLUME_MAX ? RADIO_VOLUME_MAX : step;
}

static int vol_level_db(unsigned step)
{
	return hrc7000_volume_db(step, RADIO_VOLUME_MAX, RADIO_VOLUME_MAX, 0) + GD88_VOL_TOP_DB;
}
static bool dmr_armed;		// DMR TX armed by tx(): the bursts key the RF (dmr_gd88.c)
#if GD88_TX || GD88_DMR_TX
static uint16_t tx_off_us;
#endif
#if CONFIG_DMR && GD88_DMR_TX
#if !GD88_TX
static uint16_t tx_on_us;
#endif
static uint32_t tx_hz;
static void dmr_disarm(void);
#endif
#if GD88_TX
// The PA drive set over the debug link for the next transmission (power calibration; hal_radio_t.tx_drive), 0 = the
// level's. Any task sets it; tx_off clears it
static volatile uint16_t drive_override;
// An FM transmission's frequency, delays and highest level drive there (hal_radio_t.tx_drive_top), 0 when not
// transmitting FM: the PA drive sweep
static volatile uint16_t fm_top;
static uint32_t fm_hz;
static uint16_t fm_on_us, fm_off_us;
#endif
#if CONFIG_DMR && GD88_DMR_TX && GD88_TX
// The DMR key-up (radio/pa_keyup.h, docs/spec/pa-keyup.md). B selects the PA and its supply ahead of the rule's
// points, so they are drive writes only, on B: the level's drive at its lead, or a boost and then the drive. B times
// them from the TX line's edge, so the edge has its own fixed time after the RF TX interrupt: later than a late
// interrupt (a few hundred us, dmr_rfburst.c) and the task's wake, which then don't move the points. The earliest
// point sets the RF TX interrupt's lead with the page's TX-on delay (gd88_dmr_key_rf_tx_lead).
// Measured (tools/bench/pa_cal.py), [VHF, UHF], every power level into a dummy load, the dead zone a part of the
// band's zero point (gd88_cal_zero). UHF: the five levels reach -3 dB 0.21-0.25 ms before the first symbol, under
// 0.8 dB over their level. VHF: 0.24-0.28 ms before it; the middle levels overshoot by about 2.3 dB, as they do with
// their drive written alone, and no ease limit helps (the PA's own). The output comes up 0.4 (the lowest level) to
// 1.2 ms (the top) after its drive
#define KEY_EDGE_AT_US		300u
// The earliest point: the modem's longest lead (6.3 ms) has to hold the sequence, the page's longest TX-on delay
// and this
#define KEYUP_MAX_AHEAD_US	3000u
_Static_assert(GD88_DMR_SEQ_US + GD88_CAL_TX_DELAY_MAX_US + KEYUP_MAX_AHEAD_US <=
	       63u * 100u + HRC_RFBURST_SYMBOL_AFTER_LEAD_US, "the earliest key-up point fits the modem's longest lead");
_Static_assert(KEY_EDGE_AT_US + 50u + 200u < GD88_DMR_SEQ_US, "B's sequence after the edge ends before the first point");
static const pa_keyup_cfg_t keyup_cfg[2] = {
	{ .dead_pm = 449, .knee_us = 252, .slope_us = 82, .window_us = 1250, .settle_us = 160, .pa_us = GD88_DMR_DRIVE_US },
	{ .dead_pm = 0, .knee_us = 95, .slope_us = 85, .window_us = GD88_DMR_DRIVE_US, .settle_us = 160,
	  .pa_us = GD88_DMR_DRIVE_US },
};
static pa_keyup_t ku;		// the transmission's, set before the RF task is armed
static uint8_t tx_lead;		// the RF TX interrupt's lead, 100 us steps

// A point us before the first symbol as B's time after the TX line's edge (never 0: that asks for the ramp)
static uint16_t key_at(uint16_t us)
{
	uint32_t at = hrc_rfburst_pa_at_us(tx_lead, us);
	return (uint16_t)(at > KEY_EDGE_AT_US ? at - KEY_EDGE_AT_US : 1u);
}
#endif
#if CONFIG_DMR && GD88_TX && CONFIG_SFR
static bool dmr_remote;		// DMR TX armed on B's transmitter (gd88_dmr_split)
static uint8_t tx_power;
#endif
static radio_mode_t mode = RADIO_MODE_FM;
static uint16_t last_rssi_raw, last_noise_raw;
#if CONFIG_APRS && GD88_TX
static volatile bool afsk_on;	// AFSK tones playing: the chip's bus belongs to the symbol interrupt
static const afsk_tonegen_board_t afsk_board;
#if CONFIG_APRS_RX && CONFIG_DMR
static void aprs_listen(bool on);
#endif
#endif

// ---- 3-wire bus: clock and data shared, one enable per chip ----

static void rf_clk(bool level) { hrc_pin_write(GD88_PIN_RF_CLK, level); }
static void rf_data_out(bool level) { hrc_pin_out(GD88_PIN_RF_DATA, level); }
static void rf_data_release(void) { hrc_pin_in(GD88_PIN_RF_DATA); }
static bool rf_data_in(void) { return hrc_pin_read(GD88_PIN_RF_DATA); }
static void cs_main(bool level) { hrc_pin_write(GD88_PIN_RF_SEN_MAIN, level); }
static void cs_lo(bool level) { hrc_pin_write(GD88_PIN_RF_SEN_LO, level); }

static const rfbus_3w_pins_t pins_main = {
	.cs = cs_main, .clk = rf_clk, .data_out = rf_data_out, .data_release = rf_data_release, .data_in = rf_data_in,
	.delay_us = hal_delay_us, .crit_enter = hrc_irq_save, .crit_exit = hrc_irq_restore, .delay_ms = hal_delay_ms,
};

static const rfbus_3w_pins_t pins_lo = {
	.cs = cs_lo, .clk = rf_clk, .data_out = rf_data_out, .data_release = rf_data_release, .data_in = rf_data_in,
	.delay_us = hal_delay_us, .crit_enter = hrc_irq_save, .crit_exit = hrc_irq_restore, .delay_ms = hal_delay_ms,
};

// An FD6818 main chip's sub-audio compare result (its GPIO0) on the RF status line PTB27
static bool css_line(void) { return hrc_pin_read(GD88_PIN_RF_CSS); }
// Its squelch (GPIO6) on PTB26: a held compare match counts only while it is open (fd6818sh_rx_tone_gate)
static bool sq_line(void) { return hrc_pin_read(GD88_PIN_RF_SQ); }

// The AT1141 LO goes off for a transmission and restarts after it
static const superhet_chips_cfg_t rf_cfg = {
	.bus_main = &bus_main.bus, .bus_lo = &bus_lo.bus, .css_line = css_line, .sq_line = sq_line,
	.at1141_restart = true,
};

#define REG_FD_GLITCH		0x6Au	// an FD6818 family main's glitch count, low byte

static bool main_is_bk4819(void)
{
	return rf.main_kind == SUPERHET_CHIP_BK4819;
}

#if !GD88_TX
// B's main chip's GPIOs, by part: the path to the PA (its own transmitter's output instead of A's), the band (high:
// VHF; A's transmission uses the same one, gd88_a_tx_band) and B's own TX, GPIO3 on every part. An FD6818 family
// part's GPIO0 carries the sub-audio compare result, so its path is GPIO5
#define GPIO_TX			3u
static uint8_t gpio_path, gpio_vhf;

static void main_gpio_map(void)
{
	bool bk = main_is_bk4819();
	gpio_path = bk ? 0u : 5u;
	gpio_vhf = bk ? 1u : 4u;
}
#endif

static superhet_tone_t sh_tone(uint8_t type)
{
	switch (type) {
	case TONE_CTCSS: return SUPERHET_TONE_CTCSS;
	case TONE_DCS: return SUPERHET_TONE_DCS;
	case TONE_DCS_INV: return SUPERHET_TONE_DCS_INV;
	default: return SUPERHET_TONE_NONE;
	}
}

// ---- LO chip ----

static uint32_t lo_hz_for(uint32_t hz)
{
	if (rf.lo_kind != SUPERHET_CHIP_BK4819 && hz >= LOW_SIDE_FROM_HZ && hz <= LOW_SIDE_TO_HZ) {
		return hz - IF_HZ;
	}
	return hz + IF_HZ;
}

// The reference trim (hal_radio_t.ref_trim): both BK4819s run from the TCXO, so the trim retunes them instead of
// moving its control voltage. Receive: the LO at f x (1 + trim) +- IF; the main chip stays on the IF. Transmit: the
// main chip at f x (1 + trim)
static volatile int16_t trim_ppb;
static int16_t tuned_ppb;	// the trim the LO was tuned with: DMR bursts use it too, so TX and RX move together

static uint32_t synth_hz(uint32_t hz)
{
	return ref_trim_tune_hz(hz, tuned_ppb);
}

#if CONFIG_REF_TRIM
// Taken at the next tune, so the RF chips' bus stays the radio task's: true asks the core for one
static bool ref_trim_set(int16_t ppb)
{
	trim_ppb = ppb;
	return true;
}
#endif

static void lo_tune(uint32_t hz)
{
	rf.lo.ops->tune(rf.lo.chip, synth_hz(hz) + lo_hz_for(hz) - hz);
}

#if GD88_TX || GD88_DMR_TX || CONFIG_BATTERY_SAVE
static void lo_off(void)
{
	rf.lo.ops->off(rf.lo.chip);
}
#endif

#if CONFIG_DMR && GD88_DMR_TX
static void lo_resume(void)
{
	rf.lo.ops->resume(rf.lo.chip);
}
#endif

// ---- RF paths ----

// The TX line low (A: B drops the PA on its edge). DAC B is never touched here: on B it is the PA drive, which B's PA
// code owns (a retune of B's receiver while A transmits mustn't cut it)
static void tx_paths_off(void)
{
	gd88_path_tx_off();
}

// The C7000 modem's DC bias at every receive set-up, in FM too: the page's TX center in SIG_CENTER and the two-point
// bias level with the modulation balance in RF_MOD_BIAS_CTRL. It is the voltage on the TCXO's control pin, so it sets
// the frequency of both RF chips
static void write_bias(uint32_t hz)
{
	uint8_t c = gd88_cal_tx_center();
	hrc7000_wr(&modem, C7_SIG_CENTER, hrc7000_sig_center_dc(c));
	hrc7000_wr(&modem, C7_RF_MOD_BIAS, hrc7000_mod_bias_dc(c, gd88_cal_mod(hz)));
}

static void init(void)
{
	hrc_pin_out(GD88_PIN_RF_SEN_MAIN, true);
	hrc_pin_out(GD88_PIN_RF_SEN_LO, true);
	hrc_pin_out(GD88_PIN_RF_CLK, true);
	hrc_pin_in(GD88_PIN_RF_DATA);
	gd88_path_init();
	// The modem's analog set-up with the bias DAC at its init value. DAC B: the PA drive on B (pa_gd88b.c); A doesn't
	// use it
	hrc_modem_analog_init(DAC_C_INIT);
	hrc_dac_b_power(false);
#if CONFIG_DMR && GD88_DMR_TX && GD88_TX
	pa_keyup_init(&keyup_cfg[1], KEYUP_MAX_AHEAD_US, 4095u);	// DAC B's range (B's)
#endif

	// The modem block powered as the DMR glue does, so the reference trim reaches the TCXO in FM builds too
	hrc7000_attach(&modem, (volatile uint32_t *)HRC7000_REG_BASE, (volatile uint8_t *)HRC7000_BUF_BASE);
	vol_db = (int8_t)vol_level_db(vol_step(vol_pct));
	modem.dac_gain = hrc7000_dac_code(vol_db);	// the power-on init writes it
	hrc_audio_pcm_spk_gain(hrc7000_sample_gain_q15(vol_db));
	hrc7000_power_on_init(&modem, gd88_cal_tx_center(), GD88_MIC_GAIN_DB);
	write_bias(BIAS_DEFAULT_HZ);

	rfbus_3w_attach(&bus_main, &pins_main);
	rfbus_3w_attach(&bus_lo, &pins_lo);
#if CONFIG_DMR
	// Before the chip check: the modem's PCM audio (beeps, DMR voice) needs it attached even on a radio whose RF chips
	// aren't driven here. A beep on a NULL modem faulted the radio task at every PTT press (LO chip 0x1100).
	// set_mode(), rx() and tx() still refuse to use DMR or RF on such a radio
	gd88_dmr_init(rf_main, &modem);
#endif
	// A pair with a part not driven here (an RDA1846 main chip, an unknown ID) leaves the radio receive-less
	supported = superhet_chips_init(&rf, &rf_cfg);
	if (!supported) {
		return;
	}
	hrc_pin_in(GD88_PIN_RF_CSS);
	hrc_pin_in(GD88_PIN_RF_SQ);
#if !GD88_TX
	main_gpio_map();
#endif
#if CONFIG_APRS && GD88_TX
	afsk_tonegen_attach(&afsk_board);
#endif
#if CONFIG_APRS_RX && CONFIG_DMR
	hrc_fm_rx_listen_hook(aprs_listen);
#endif
}

static void volume_apply(void);
static void pcm_gain(void);

#if GD88_BAND_LO_GPIO
#define LO_GPIO_UHF		4u
#define LO_GPIO_VHF_BK		1u	// a BK4819 LO
#define LO_GPIO_VHF		5u	// an AT1141 or FD6818 family LO
// The LO chip's GPIO, through the superhet LO ops (both chips drive it)
static void lo_gpio(uint8_t pin, bool high)
{
	superhet_lo_gpio(&rf.lo, pin, high);
}

// The band's path: VHF = the VHF line high, GPIO4 low; UHF the reverse. The VHF line is GPIO1 on a BK4819 LO, GPIO5
// on the other parts
static void lo_band(uint32_t hz)
{
	bool uhf = hz >= UHF_FROM_HZ;
	lo_gpio(LO_GPIO_UHF, uhf);
	lo_gpio(rf.lo_kind == SUPERHET_CHIP_BK4819 ? LO_GPIO_VHF_BK : LO_GPIO_VHF, !uhf);
}
#endif

static volatile bool pcm_on;	// the modem plays CPU samples (a beep, DMR voice): gd88_speaker_pcm()
static bool aprs_on;		// APRS listens in FM: the speaker plays the modem's FM copy (aprs_listen)

// The speaker: on for an open squelch (audio()) or while the modem plays samples, from the modem's line out in DMR
// and for samples, else from the main chip's AF
static void speaker(void)
{
	bool on = (audio_open || pcm_on) && !transmitting;
	uint32_t s = hrc_irq_save();	// also called from the audio task (gd88_speaker_pcm)
	gd88_path_speaker(on, mode == RADIO_MODE_DMR || pcm_on || aprs_on, pcm_on && !audio_open && !aprs_on);
	hrc_irq_restore(s);
}

#if CONFIG_DMR
void gd88_speaker_pcm(bool on)
{
	if (on != pcm_on) {
		pcm_on = on;
#if CONFIG_APRS_RX
		// The modem's FM playback, off for the ring (dmr_gd88.c speaker_pcm()). Only the modem's bit: this runs on
		// the audio task, and the main chip's AF stays on while APRS listens
		if (!on && aprs_on && !transmitting) {
			hrc_fm_rx_play(audio_open && !vol_muted);
		}
#endif
		speaker();
	}
}
#endif

static void set_mode(radio_mode_t m)
{
#if CONFIG_DMR
	if (!supported || m == mode) {
		return;
	}
	if (m == RADIO_MODE_DMR) {
		gd88_dmr_enter(rx_hz);
		mode = RADIO_MODE_DMR;
	} else {
#if GD88_DMR_TX
		dmr_disarm();
#endif
		gd88_dmr_leave();
		mode = RADIO_MODE_FM;
		volume_apply();
	}
	speaker();
	have_rx = false;	// the next rx() retunes
	asleep = false;
#else
	(void)m;	// FM only without CONFIG_DMR
#endif
}

static bool tx_stop(void);

// keep (the end of a DMR transmission, gd88_dmr_tx_end): the last burst's TX off already put the main chip on the IF
// in RX, the LO on and the RX path on (dmr_disarm() has waited for the RF task). On the same channel it stays as it is:
// set up again now, the receiver would miss a reply that comes in the next frame, 30 ms after our last burst
static bool rx_set(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone_in, bool keep)
{
	if (!supported || !board_in_band(hz, false)) {
		return false;
	}
#if CONFIG_DMR && GD88_DMR_TX
	dmr_disarm();	// a retune ends DMR TX
#endif
	bool from_tx = tx_stop();
	bool back = keep && mode == RADIO_MODE_DMR && have_rx && hz == rx_hz && !asleep && !from_tx && tuned_ppb == trim_ppb;
	rx_hz = hz;
	rx_bw = bw;
	rx_tone = rx_tone_in != NULL ? *rx_tone_in : (subtone_t){ TONE_NONE, 0 };
	have_rx = true;
	asleep = false;

	write_bias(hz);
	if (back) {
		return true;
	}
	tuned_ppb = trim_ppb;
	tx_paths_off();
	rf_main->ops->idle(rf_main->chip);
	lo_tune(hz);
	rf_main->ops->to_if(rf_main->chip, IF_HZ);
#if CONFIG_DMR
	if (mode == RADIO_MODE_DMR) {
		gd88_dmr_lo_side(lo_hz_for(hz) > hz);
	}
#endif
	if (mode != RADIO_MODE_DMR) {	// DMR: the bandwidth and sub-audio are the digital set's
		rf_main->ops->bandwidth(rf_main->chip, bw == RADIO_BW_25K);
		superhet_chips_rx_inverted(&rf, lo_hz_for(hz) > hz);
		rf_main->ops->rx_tone(rf_main->chip, sh_tone(rx_tone.type), rx_tone.value);
	}
#if GD88_BAND_LO_GPIO
	lo_band(hz);
#endif
	DAC_DATA_C = DAC_C_RX;
	if (from_tx) {
		hal_delay_us(TX_END_PATH_US);
	}
	gd88_path_rx(hz, true, mode == RADIO_MODE_DMR);
	rf_main->ops->rx(rf_main->chip);
	if (from_tx) {
		hal_delay_us(TX_END_RX_US);
	}
	return true;
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone_in)
{
	return rx_set(hz, bw, rx_tone_in, false);
}

static void audio(bool on);

#if CONFIG_DMR && GD88_DMR_TX
// DMR TX, armed at the key-up. The RF stays receiving until the first burst's RF TX interrupt; the modem's bias gets
// the modulation level for the TX frequency, the main chip the digital TX words (deviation off). With an SFR's split
// on (A), B's transmitter is armed instead: it keys the bursts the modem's caller sends it (core/rx2/rx2_dmr.h)
#if !GD88_TX
// B's own transmitter (main_gpio_map): the path and TX pins high while it transmits, the band set first. On a BK4819
// those are GPIO 0 (0x33 bit 6), GPIO 3 (bit 3) and GPIO 1 (bit 5); on an FD6818 family part GPIO 5, 3 and 4. Per burst like the PA: held high, B's receiver
// hears nothing, and an SFR's repeat needs B's modem to keep the inbound slot timing between bursts. The band is left
// after the burst, as A's transmission leaves it
static uint16_t own_gpio_word;	// the GPIO word as the last burst keyed it (the dmrtx.gpio view key)
static void own_gpio(bool on, uint32_t hz)
{
	if (on) {
		superhet_main_gpio(rf_main, gpio_vhf, hz < UHF_FROM_HZ);
	}
	superhet_main_gpio(rf_main, gpio_path, on);
	superhet_main_gpio(rf_main, GPIO_TX, on);
	if (on) {
		own_gpio_word = superhet_chips_main_gpio_word(&rf);
	}
}

uint16_t gd88_own_gpio_word(void)
{
	return own_gpio_word;
}
#endif

// TX-off wait in a burst: A's TX line falls ahead of the last symbol by B's wake, so B waits none; B's own PA has no
// link to wait for, so it sits out that same lead
#if GD88_TX
#define DMR_OFF_DELAY_US	0u
#else
#define DMR_OFF_DELAY_US	GD88_DMR_OFF_AHEAD_US
#endif

static bool dmr_tx(uint32_t hz, uint8_t power)
{
	gd88_tx_plan_t plan;
	if (!supported || !board_in_band(hz, true) || !gd88_cal_tx_plan(hz, power, &plan)) {
		return false;
	}
	if (dmr_armed) {
		hrc_rfburst_disarm();
	}
#if GD88_TX && CONFIG_SFR
	if (rx2_dmr_main_split()) {
		if (dmr_armed) {
			dmr_armed = false;
			gd88_pa_disarm();
		}
		if (!rx2_dmr_main_arm(hz, power)) {
			return false;
		}
		tx_hz = hz;
		tx_power = power;
		dmr_remote = true;
		return true;
	}
	tx_power = power;
#endif
#if GD88_TX
	uint16_t pa = drive_override != 0u ? drive_override : plan.pa;
	// The key-up against the top level's drive here; the band's zero point is the dead zone's anchor
	gd88_tx_plan_t other;
	uint16_t top = gd88_cal_tx_plan(hz, GD88_POWER_LEVELS - 1u, &other) && other.pa > pa ? other.pa : pa;
	uint16_t ref = gd88_cal_zero(hz);
	pa_keyup_select(&keyup_cfg[hz >= UHF_FROM_HZ ? 1 : 0]);
	ku = pa_keyup_plan(pa, top, ref);
	tx_lead = gd88_dmr_key_rf_tx_lead(ku.boost != 0u ? ku.boost_us : ku.pa_us, plan.on_us);
	const rx2_tx_key_t key = {
		.boost = ku.boost,
		.boost_at_us = ku.boost != 0u ? key_at(ku.boost_us) : 0u,
		.drive_at_us = key_at(ku.boost != 0u ? ku.drive_us : ku.pa_us),
	};
	if (!gd88_pa_arm(hz, pa, plan.on_us, DMR_OFF_DELAY_US, &key)) {
		return false;
	}
#else
	if (!gd88_pa_arm(hz, plan.pa, plan.on_us, DMR_OFF_DELAY_US, NULL)) {
		return false;
	}
	tx_on_us = plan.on_us;
	uint8_t tx_lead = gd88_dmr_own_rf_tx_lead(plan.on_us);
#endif
	tx_off_us = DMR_OFF_DELAY_US;
	tx_hz = hz;
	hrc7000_wr(&modem, C7_RF_MOD_BIAS, hrc7000_mod_bias_dc(gd88_cal_tx_center(), gd88_cal_mod(hz)));
	hrc7000_set_rf_tx_lead(&modem, tx_lead);
	rf_main->ops->dmr_tx_prepare(rf_main->chip, main_is_bk4819() ? MAIN_PA_GAIN : gd88_cal_main_pa(hz));
	dmr_armed = true;
	gd88_dmr_tx_arm();
	return true;
}

static void dmr_disarm(void)
{
	if (dmr_armed) {
		hrc_rfburst_disarm();
		dmr_armed = false;
		gd88_pa_disarm();
	}
#if GD88_TX && CONFIG_SFR
	if (dmr_remote) {
		rx2_dmr_main_arm(0, 0);
		dmr_remote = false;
	}
#endif
}

#if GD88_TX && CONFIG_SFR
bool gd88_dmr_listen(uint32_t *hz, uint8_t *power)
{
	*hz = rx_hz;
	*power = tx_power;
	return mode == RADIO_MODE_DMR && rx_hz != 0;
}

void gd88_dmr_split(bool on)
{
	(void)on;	// dmr_tx reads it
	if (dmr_armed || dmr_remote) {
		uint32_t hz = tx_hz;
		dmr_disarm();
		dmr_tx(hz, tx_power);
	}
}
#endif

#if GD88_TX
// One burst: the TX line high at its time after the RF TX interrupt (B starts its PA sequence: the page's TX-on delay,
// PA select, 200 us, supply, then the drive at the key-up's points, counted from this edge), 50 us, main chip to f and
// the LO off, then until B's last point
void gd88_burst_on(hrc_rfburst_wait_fn at, hrc_rfburst_wait_fn wait)
{
	at(KEY_EDGE_AT_US);
	gd88_path_rx_front_off();
	wait(TX_RX_OFF_US);
	rf_main->ops->burst(rf_main->chip, synth_hz(tx_hz), true);
	lo_off();
	at(hrc_rfburst_pa_at_us(tx_lead, ku.boost != 0u ? ku.drive_us : ku.pa_us));
}

// After a burst, from the task's hold (GD88_DMR_OFF_AHEAD_US before the last symbol): the TX line low (B waits the
// page's TX-off delay and ramps down), that long, 300 us, the main chip back to the IF and the LO on again, 300 us,
// the band's RX path, 200 us
void gd88_burst_off(hrc_rfburst_wait_fn wait)
{
	tx_paths_off();
	wait(tx_off_us + PA_RAMP_US + PA_SLACK_US);
	wait(TX_END_PATH_US);
	rf_main->ops->burst(rf_main->chip, IF_HZ, false);
	lo_resume();
	wait(TX_END_PATH_US);
	gd88_path_rx(rx_hz, true, true);
	wait(TX_END_RX_US);
}
#else
// B's own burst: its path pins to its chip in the TX band and its RX path off, 50 us,
// the chip to f and the LO off, the page's TX-on delay, then its PA: select, 200 us, supply, the ramp
void gd88_burst_on(hrc_rfburst_wait_fn at, hrc_rfburst_wait_fn wait)
{
	(void)at;
	gd88_path_own_tx(true, tx_hz);
	own_gpio(true, tx_hz);
	wait(TX_RX_OFF_US);
	rf_main->ops->burst(rf_main->chip, synth_hz(tx_hz), true);
	lo_off();
	wait(tx_on_us);
	gd88_pa_own(true);
}

// After it, from the task's hold: the page's TX-off delay, the PA down, 300 us, the chip back to the IF and the LO on,
// 300 us, the path pins and the RX path back, 200 us
void gd88_burst_off(hrc_rfburst_wait_fn wait)
{
	wait(tx_off_us);
	gd88_pa_own(false);
	wait(TX_END_PATH_US);
	rf_main->ops->burst(rf_main->chip, IF_HZ, false);
	lo_resume();
	wait(TX_END_PATH_US);
	own_gpio(false, tx_hz);
	gd88_path_own_tx(false, tx_hz);
	gd88_path_rx(rx_hz, true, true);
	wait(TX_END_RX_US);
}
#endif
#endif

static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone)
{
	(void)bw;	// the deviation isn't switched by bandwidth yet: the chip's init value is used
#if GD88_DMR_TX
	if (mode == RADIO_MODE_DMR) {
#if CONFIG_DMR
		return dmr_tx(hz, power);
#else
		return false;
#endif
	}
#endif
#if GD88_TX
	subtone_t tone = tx_tone != NULL ? *tx_tone : (subtone_t){ TONE_NONE, 0 };
	if (tone.type == TONE_CTCSS && (tone.value < CTCSS_MIN_X10 || tone.value > CTCSS_MAX_X10)) {
		return false;
	}
	if ((tone.type == TONE_DCS || tone.type == TONE_DCS_INV) && tone.value > 0777u) {
		return false;
	}
	gd88_tx_plan_t plan;
	if (!supported || !board_in_band(hz, true) || !gd88_cal_tx_plan(hz, power, &plan)) {
		return false;
	}
	tx_stop();
	if (drive_override != 0u) {
		plan.pa = drive_override;
	}
	if (!gd88_pa_arm(hz, plan.pa, plan.on_us, plan.off_us, NULL)) {
		return false;
	}
	tx_off_us = plan.off_us;
	gd88_tx_plan_t top;
	fm_hz = hz;
	fm_on_us = plan.on_us;
	fm_off_us = plan.off_us;
	fm_top = gd88_cal_tx_plan(hz, GD88_POWER_LEVELS - 1u, &top) ? top.pa : 0u;
	// Deviation and sub-audio words while the chip still receives
	rf_main->ops->tx_prepare(rf_main->chip, sh_tone(tone.type), tone.value, hz,
				 main_is_bk4819() ? MAIN_PA_GAIN : gd88_cal_main_pa(hz));

	// Receive audio muted at the chip, then the speaker off
	rf_main->ops->af(rf_main->chip, SUPERHET_AF_MUTE);
	transmitting = true;
	speaker();
	gd88_path_rx_front_off();
	hal_delay_us(TX_RX_OFF_US);
	rf_main->ops->tx_tune(rf_main->chip, synth_hz(hz));
	lo_off();
	hal_delay_ms(TX_SETTLE_MS);
	hal_delay_us(plan.on_us + TX_SUPPLY_US + PA_RAMP_US + PA_SLACK_US);	// B's PA sequence, begun at the edge
	return true;
#else
	// Without GD88_TX (gd88_rf.h): B is a receiver only
	(void)hz;
	(void)power;
	(void)tx_tone;
	return false;
#endif
}

// End of a transmission without going back to receive: the TX line low (B waits the page's delay, ramps the PA down
// and switches it off), that long, then the main chip to its RX state (still on the TX frequency), and B disarmed.
// True when there was one; rx() then retunes
static bool tx_stop(void)
{
	if (!transmitting) {
		return false;
	}
#if GD88_TX
	fm_top = 0u;
	tx_paths_off();
	hal_delay_us(tx_off_us + PA_RAMP_US + PA_SLACK_US);
	rf_main->ops->tx_end(rf_main->chip);
	gd88_pa_disarm();
#endif
	transmitting = false;
	audio(audio_open);
	return true;
}

static void tx_end(bool keep)
{
#if CONFIG_DMR && GD88_DMR_TX
	dmr_disarm();	// the RF task finishes the burst it is in; rx_set() then sets the receiver up again or keeps it
#endif
	if (have_rx) {
		rx_set(rx_hz, rx_bw, &rx_tone, keep);	// stops the transmission first
	} else {
		tx_stop();
	}
}

static void tx_off(void)
{
	tx_end(false);
#if GD88_TX
	drive_override = 0u;
#endif
}

#if GD88_TX
static uint16_t tx_drive_level(uint32_t hz, uint8_t level)
{
	gd88_tx_plan_t plan;
	return supported && gd88_cal_tx_plan(hz, level, &plan) ? plan.pa : 0u;
}

static bool tx_drive(uint16_t drive)
{
	if (drive > 4095u) {	// DAC B is 12 bits
		return false;
	}
	drive_override = drive;
	return true;
}

// The PA drive sweep (radio/pa_sweep.h): B sets the drive at once during A's FM transmission, from the debug link's
// task, without waiting for B's answer (a wait of a few ms would slip the sweep's grid); B's PA stays where the sweep
// leaves it until the transmission ends. Refused by a B without the live drive
static uint16_t tx_drive_top(void)
{
	return fm_top;
}

static bool tx_drive_now(uint16_t drive)
{
	if (fm_top == 0u || drive > 4095u || !gd88_pa_live()) {
		return false;
	}
	return gd88_pa_drive_now(fm_hz, drive, fm_on_us, fm_off_us);
}
#endif

#if CONFIG_DMR && GD88_DMR_TX
// hrc_dmr_board_t.tx_end (dmr_gd88.c): the last burst's TX off left the receiver on
void gd88_dmr_tx_end(void)
{
	tx_end(true);
}
#endif

// FM TX tone (1750 Hz burst, roger beep, CW ID): the chip's tone generator instead of the microphone
static bool tx_tone(uint16_t hz)
{
	if (!transmitting || mode != RADIO_MODE_FM) {
		return false;
	}
	rf_main->ops->tone(rf_main->chip, hz, GD88_TX_TONE_GAIN);
	return true;
}

#if CONFIG_APRS && GD88_TX
// APRS AFSK (afsk_tonegen.h): the main chip's tone generator, retuned at each symbol by timer 4; level 50 is the tone
// burst's level. A BK4819 takes the level on its deviation scale (measured, above). Another part (the FD6818 family)
// has no such scale: the tone's gain is the level, the tone burst's gain at level 50 (untested on the radio: the
// bench unit's main is a BK4819), and a retune writes the tone word and gain again
static uint8_t afsk_gain;

static bool afsk_begin(uint16_t hz, uint8_t level)
{
	if (!transmitting || mode != RADIO_MODE_FM) {
		return false;
	}
	if (main_is_bk4819()) {
		uint32_t scale = GD88_AFSK_DEV_ZERO + (uint32_t)GD88_AFSK_DEV_SPAN * level / 50u;
		bk4819_tone_start(&rf.m.bk, hz, GD88_TX_TONE_GAIN);
		bk4819_tone_deviation(&rf.m.bk, (uint16_t)(scale > GD88_AFSK_DEV_MAX ? GD88_AFSK_DEV_MAX : scale));
	} else {
		uint32_t g = (uint32_t)GD88_TX_TONE_GAIN * level / 50u;
		afsk_gain = (uint8_t)(g > 0x7Fu ? 0x7Fu : g);
		rf_main->ops->tone(rf_main->chip, hz, afsk_gain);
	}
	afsk_on = true;
	return true;
}

static void afsk_tone(uint16_t hz)
{
	if (main_is_bk4819()) {
		bk4819_tone_freq(&rf.m.bk, hz);
	} else {
		rf_main->ops->tone(rf_main->chip, hz, afsk_gain);
	}
}

static void afsk_end(void)
{
	afsk_on = false;
	if (main_is_bk4819()) {
		bk4819_tone_stop(&rf.m.bk);
	} else {
		rf_main->ops->tone(rf_main->chip, 0, 0);
	}
}

static bool afsk_ready(void)
{
	return supported;
}

#if CONFIG_APRS_RX && CONFIG_DMR
// APRS receive (hal_afsk.h): the core listens only while receiving FM on the APRS frequency
static void aprs_listen(bool on)
{
	aprs_on = on && mode == RADIO_MODE_FM;
	hrc_fm_rx_copy(aprs_on, rx_bw == RADIO_BW_25K);
	if (supported && !transmitting) {
		volume_apply();	// the chip's fixed level and AF on, the modem's playback at the squelch
	}
	pcm_gain();
	speaker();
}
#endif

// The tone generator for transmit, the modem's FM receive copy for receive
const hal_afsk_t gd88_afsk = { AFSK_TONEGEN_TX, HRC_FM_RX_AFSK, .rx_ungated = true };

static const afsk_tonegen_board_t afsk_board = {
	.begin = afsk_begin, .tone = afsk_tone, .end = afsk_end,
	.timer_start = hrc_symbol_timer_start, .timer_stop = hrc_symbol_timer_stop, .ready = afsk_ready,
};
#endif

#if CONFIG_DTMF
// DTMF (radio-features.md 3.7): the main chip's two tone generators. Dropped at the end of the transmission like a tone
static bool tx_dtmf(char digit)
{
	uint16_t low = 0, high = 0;
	if (!transmitting || mode != RADIO_MODE_FM || (digit != 0 && !dtmf_pair(digit, &low, &high))) {
		return false;
	}
	rf_main->ops->dtmf(rf_main->chip, low, high);
	return true;
}
#endif

// The DCS turn-off tail; the core holds the carrier for it
static bool tx_tail(bool on)
{
	if (!transmitting || mode != RADIO_MODE_FM) {
		return false;
	}
	return rf_main->ops->tail(rf_main->chip, on);
}

static bool tx_tone_key(bool down)
{
	if (!transmitting || mode != RADIO_MODE_FM || !rf_main->ops->tone_on(rf_main->chip)) {
		return false;
	}
	rf_main->ops->tone_key(rf_main->chip, down);
	return true;
}

static void status(radio_status_t *st)
{
	if (!supported || asleep) {
		st->rssi_dbm = -160;
		st->noise = UINT8_MAX;		// all noise: 0 reads as a quiet channel, the squelch opens and the screen says receiving
		st->carrier = false;
		st->tone_ok = false;
		return;
	}
#if CONFIG_APRS && GD88_TX
	if (afsk_on) {
		// The AFSK interrupt owns the bus: the last reading
		st->rssi_dbm = bk4819_rssi_dbm(last_rssi_raw);
		st->noise = (uint8_t)(last_noise_raw & 0x7Fu);
		st->carrier = false;
		st->tone_ok = false;
		return;
	}
#endif
	// 0x0C only where the sub-audio check reads it: a BK4819 with a tone set
	uint16_t r0c = 0;
	bool css = rx_tone.type != TONE_NONE && main_is_bk4819();
	superhet_chips_status(&rf, &last_rssi_raw, &last_noise_raw, css ? &r0c : NULL);
	st->rssi_dbm = bk4819_rssi_dbm(last_rssi_raw);	// at the main chip's input, the front end's gain not taken out
	if (main_is_bk4819()) {
		st->noise = (uint8_t)(last_noise_raw & 0x7Fu);
	} else {
		st->noise = gd88_fd_squelch_noise(rx_hz, last_rssi_raw, last_noise_raw, rfbus_read(rf_cfg.bus_main, REG_FD_GLITCH),
				rx_bw == RADIO_BW_25K);
	}
	st->carrier = false;
	// may_clear: an FD6818 main's held match is cleared by writing its receive sub-audio set again, in analog receive only
	st->tone_ok = superhet_chips_tone_heard(&rf, r0c, sh_tone(rx_tone.type), mode != RADIO_MODE_DMR && !transmitting);
}

// The noise reading on a fully quieted channel, about the same on both SoCs' chips (**HW**: 9-18 on any bench carrier)
#define NOISE_QUIET		15u
// A's reading with no signal (**HW**: 79-81), the scale the squelch levels are judged on for this radio
#define NOISE_NONE		80u

radio_squelch_read_t gd88_radio_squelch_read(uint8_t level, uint8_t noise_none)
{
	if (!supported || !have_rx || transmitting) {
		return radio_squelch_read(level, 255, false);
	}
	radio_status_t st;
	status(&st);
	uint32_t n = st.noise;
	// The rescale is a BK4819's: an FD6818 family main's value is on the squelch's scale already
	if (main_is_bk4819() && noise_none > NOISE_QUIET && noise_none < NOISE_NONE && n > NOISE_QUIET) {
		n = NOISE_QUIET + (n - NOISE_QUIET) * (NOISE_NONE - NOISE_QUIET) / (noise_none - NOISE_QUIET);
		if (n > 0x7Fu) {
			n = 0x7Fu;
		}
	}
	return radio_squelch_read(level, (uint8_t)n, st.tone_ok);
}

// FM's AF: the main chip's output follows the squelch and the volume, or, while APRS listens, stays on (the copy needs
// the audio with the squelch closed too) and the modem's playback follows them instead
static void fm_af(void)
{
	bool play = audio_open && !vol_muted;
#if CONFIG_APRS_RX && CONFIG_DMR
	hrc_fm_rx_play(aprs_on && play);
#endif
	rf_main->ops->af(rf_main->chip, aprs_on || play ? SUPERHET_AF_FM : SUPERHET_AF_MUTE);
}

static void audio(bool on)
{
	audio_open = on;
	if (transmitting) {
		return;		// the speaker stays muted until tx_stop() restores this
	}
	if (supported) {
		// In DMR the modem samples the chip's audio whether or not the speaker is on, so the output stays on
		if (mode == RADIO_MODE_DMR) {
			rf_main->ops->af(rf_main->chip, SUPERHET_AF_DMR);
		} else {
			fm_af();
		}
	}
	speaker();
}

// The speaker volume as the chip's AF level. DMR: the chip's output is the modem's input, so it keeps its gain.
// A BK4819 takes the level in dB; another part its own 0..15 gain by step, not matched to the DMR level
static void volume_apply(void)
{
	if (!supported || mode == RADIO_MODE_DMR || transmitting) {
		return;
	}
	if (main_is_bk4819()) {
		int af = vol_db + GD88_FM_TOP_DB;
		if (aprs_on) {
			int under = vol_db + GD88_APRS_PLAY_DB - HRC7000_DAC_MIN_DB;	// < 0: past the line out's floor
			af = GD88_APRS_AF_DB + (under >= 0 ? 0 : under < -GD88_APRS_AF_CUT_DB ? -GD88_APRS_AF_CUT_DB : under);
		}
		bk4819_set_af_level_db(&rf.m.bk, GD88_FM_DAC, af);
	} else {
		// The part's 0..15 level by step (8 while APRS listens) through the op's 2 dB a level
		int g = aprs_on ? 8 : (int)(vol_step(vol_pct) * 15u / RADIO_VOLUME_MAX);
		rf_main->ops->af_db10(rf_main->chip, (int16_t)((g - 15) * 20));
	}
	fm_af();
}

uint8_t gd88_radio_volume(void)
{
	return vol_pct;
}

// The modem's line out: its gain at the volume (plus GD88_APRS_PLAY_DB for the FM playback while APRS listens), the
// samples (beeps, DMR voice) the rest down to the volume, whatever the line out took. The core sets the beeps' level
// (volume_pcm, volume_db10). From the radio task
static void pcm_gain(void)
{
	uint32_t s = hrc_irq_save();
	int dac = vol_db + (aprs_on ? GD88_APRS_PLAY_DB : 0);
	dac = dac < HRC7000_DAC_MIN_DB ? HRC7000_DAC_MIN_DB : dac > HRC7000_DAC_MAX_DB ? HRC7000_DAC_MAX_DB : dac;
	if (modem.regs != NULL) {
		hrc7000_set_dac_gain(&modem, hrc7000_dac_code(dac));	// the init sets it from vol_pct before then
	}
	hrc_audio_pcm_spk_gain(hrc7000_sample_gain_q15(HRC7000_DAC_MIN_DB - (dac - vol_db)));
	hrc_irq_restore(s);
}

// The samples' gain at the speaker for a volume, in tenths of a dB (hal_radio_t.volume_db10)
static int16_t volume_db10(uint8_t percent)
{
	return (int16_t)(vol_level_db(vol_step(percent)) * 10);
}

static void volume(uint8_t percent)
{
	vol_pct = percent;
	unsigned step = vol_step(percent);
	vol_muted = step == 0;
	gd88_path_mute(vol_muted);
	vol_db = (int8_t)vol_level_db(step);
	pcm_gain();
	volume_apply();
}

#if CONFIG_BATTERY_SAVE
// Battery save, FM only: the main chip idle, the LO off and A's receive path dropped, which B also hears (RX2_PATH) and
// switches the shared front end off. Waking retunes with the last rx() settings
static void rx_sleep(bool sleep)
{
	if (!supported || mode != RADIO_MODE_FM || transmitting || !have_rx || sleep == asleep) {
		return;
	}
	if (sleep) {
		rf_main->ops->idle(rf_main->chip);
		lo_off();
		gd88_path_rx(rx_hz, false, false);
		asleep = true;
	} else {
		subtone_t t = rx_tone;
		(void)rx(rx_hz, rx_bw, &t);
	}
}
#endif

// The shared PTT line's gate trusts no new press while this is set (drivers/input/sharedptt). DMR TX keys the RF per
// burst while armed, without setting transmitting; on B's transmitter (remote) the RF is B's, on the same cable
bool gd88_radio_transmitting(void)
{
#if CONFIG_DMR && GD88_TX && CONFIG_SFR
	if (dmr_remote) {
		return true;
	}
#endif
	return transmitting || dmr_armed;
}

void gd88_radio_diag(gd88_radio_diag_t *d)
{
	d->main_id = rf.main_id;
	d->lo_id = rf.lo_id;
	d->main_chip = superhet_chip_name(rf.main_kind);
	d->lo_chip = superhet_chip_name(rf.lo_kind);
	d->rssi_raw = last_rssi_raw;
	d->noise_raw = last_noise_raw;
	d->rf_writes = bus_main.bus.writes + bus_lo.bus.writes;
	d->hz = rx_hz;
	d->transmitting = transmitting || dmr_armed;
	d->supported = supported;
	d->audio_open = audio_open;
	d->pcm_on = pcm_on;
	d->pa_low = GD88_TX && have_rx ? gd88_cal_pa(rx_hz, false) : 0;
	d->pa_high = GD88_TX && have_rx ? gd88_cal_pa(rx_hz, true) : 0;
}

void gd88_radio_chip(bool lo, const char **name, uint16_t *id)
{
	*name = superhet_chip_name(lo ? rf.lo_kind : rf.main_kind);
	*id = lo ? rf.lo_id : rf.main_id;
}

#if !GD88_TX
// A transmits through B (pa_gd88b.c key_on): B's main chip's band GPIO (main_gpio_map; a BK4819's GPIO 1, 0x33 bit 5)
// passes A's VHF signal to the PA, low on UHF; the path GPIO stays low, A's chip and not B's. Written only when it
// changes, and left after the transmission. Without it a VHF key had only a leak, some 70 dB down
void gd88_a_tx_band(bool uhf)
{
	if (supported) {
		superhet_main_gpio(rf_main, gpio_vhf, !uhf);
	}
}
#endif

// The debug link's CHIP_REG (board.chip_reg)
bool gd88_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	return superhet_chips_reg(&rf, chip, page, reg, val, write);
}

// The DMR mic's gain at mic gain step 5 (hal_radio_t.mic_pcm_db): with the codec ADC at GD88_MIC_GAIN_DB, a voice
// that drives FM to its nominal deviation reaches the PCM 12 dB under the test voice's level (voice.tx_mic_level_db
// 51 against 63), the same as the other HR_C7000 radios. Digital gain, so the VOX meter on the same ADC keeps its level
#define GD88_MIC_PCM_DB		12

const hal_radio_t gd88_radio = {
	.mic_pcm_db = GD88_MIC_PCM_DB,
	.spk_voice_db = GD88_VOICE_BOOST_DB,
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
#if GD88_TX
	.tx_drive_level = tx_drive_level,
	.tx_drive = tx_drive,
	.tx_drive_top = tx_drive_top,
	.tx_drive_now = tx_drive_now,
#endif
#if CONFIG_DMR
	.dmr_tx_end = hrc_dmr_tx_end,
#endif
	.status = status,
	.audio = audio,
	.volume = volume,
	.volume_pcm = true,
	.volume_db10 = volume_db10,
#if CONFIG_REF_TRIM
	.ref_trim = ref_trim_set,
#endif
	.tx_tone = tx_tone,
	.tx_tone_key = tx_tone_key,
	.tx_tail = tx_tail,
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
#if CONFIG_BATTERY_SAVE
	.rx_sleep = rx_sleep,
#endif
};

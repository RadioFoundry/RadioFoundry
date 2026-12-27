// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-32UV radio: FD6818 RF transceiver (bit-banged), the HR_C7000 baseband for FM and DMR, LNA / PA selects and the
// PA drive on DAC channel B (docs/spec/hardware-dm32.md 3.8, 8, 9, 11.3; modem-hrc7000.md 4, 5.1, 8).
//
// The FD6818 is also driven from the DMR interrupts (the per-burst TX / RX switch), so every FD6818 frame runs with
// interrupts off (the bus's crit_enter); a frame takes about 50 us.
#include "dm32.h"
#include "config.h"
#include <pins.h>
#include "power_levels.h"
#include "af_bias.h"
#ifdef BOARD_VOLUME_HEADER
#include BOARD_VOLUME_HEADER
#endif
#include "platform.h"
#include "hal_time.h"
#include "rf/fd6818/fd6818.h"
#include "modem/hrc7000/hrc7000.h"
#include "fm_rx_audio.h"
#include "audio_route.h"
#include "hrc_afsk.h"
#include "hrc_board.h"
#include "radio/ref_trim.h"
#include "radio/pa_keyup.h"
#include "radio/pa_sweep.h"


#define UHF_FROM_HZ		DM32_UHF_FROM_HZ	// PA / LNA band split (8.5, power_levels.h)
#define MIC_GAIN_DB		11u		// GCR_ADCL at init (9.1)
// DMR bursts on the shared RF-burst task (dmr_rfburst.h), timed from the RF TX interrupt (hardware-dm32.md 8.5). The PA
// keys up from the power cal table (radio/pa_keyup.h): a drive boost sized for the step, then the
// step's drive. A low step's drive alone took 3-4 ms to full power; with the boost every step is up by the first
// symbol. The boost charges the control before the PA is selected; the FD6818 goes to TX 0.3 ms before the PA: 1.2 ms
// before the first symbol on a simplex channel (two state writes, 0.1 ms). Earlier, the receive loses the end of the
// inbound burst before ours, and an SFR repeater the burst (at 1.8 ms it repeated about half a call). A split
// channel's retune holds the task 1.1-1.4 ms, so it runs before the boost. The lead leaves the task's wake (up to
// 0.42 ms) room before that
#define RF_TX_LEAD		26u		// 100 us steps (RF_CONTROL b13:8)
#define SWITCH_AHEAD_US		300u		// the FD6818 to TX this long before the PA
#define SWITCH_AHEAD_SIMPLEX_MAX_US 1200u	// the simplex switch's longest lead: earlier cuts the inbound burst before ours
#define SWITCH_AHEAD_SPLIT_US	1450u		// the same with the synthesizer's move to the TX frequency, before the boost
#define TASK_WAKE_US		420u		// the RF task's latest wake after the interrupt
// The earliest key-up point: the split's switch still after the task's wake
#define KEYUP_MAX_AHEAD_US	(RF_TX_LEAD * 100u + HRC_RFBURST_SYMBOL_AFTER_LEAD_US - TASK_WAKE_US - SWITCH_AHEAD_SPLIT_US)
// The key-up constants (docs/spec/pa-keyup.md), [VHF, UHF], fitted on the SDR bench at the five levels in watts over
// both bands, edges included (hardware-dm32.md 8.5). No dead zone and no knee: every level boosts to slope / (window -
// settle) of its own drive (1.6 x on UHF, 1.5 x on VHF), at most PA_KEYUP_BOOST_MAX_PCT of the top level's, from
// 1.5 ms to 0.4 ms before the first symbol. The dead zone anchored on the low row put the levels under it on one boost,
// about twice their drive: the two lowest came up 1-3 dB over. The top level is at the cap and creeps its last
// 0.3-0.9 dB over a few ms whatever the boost (a longer one moved it 0.2 dB and put the lower levels 0.5 dB over).
// A boost is at least the lift, a part of the knee (ref: dm32_knee_drive, at the PA's turn-on): 1.6 x the knee left
// the PA dark for the first 8-11 symbols of every burst, and a repeater missed the wake-up. The lift brings the PA up
// by the first symbol, with the loop's overshoot from the turn-on (8.5)
#define KEYUP_BOOST_US		1500u
#define KEYUP_PA_US_VHF		500u
#define KEYUP_PA_US_UHF		900u
#define KEYUP_DRIVE_US_VHF	400u
#define KEYUP_DRIVE_US_UHF	400u
#define KEYUP_SLOPE_US_VHF	1650u	// 1.5 x (KEYUP_BOOST_US - KEYUP_DRIVE_US_VHF): the boost's part of the drive
#define KEYUP_SLOPE_US_UHF	1760u	// 1.6 x (KEYUP_BOOST_US - KEYUP_DRIVE_US_UHF)
#define KEYUP_LIFT_PM_VHF	2150u	// the least boost, 1/1000 of the knee (146 MHz: on time)
#define KEYUP_LIFT_PM_UHF	2150u
_Static_assert(KEYUP_BOOST_US <= KEYUP_MAX_AHEAD_US && KEYUP_PA_US_VHF <= KEYUP_BOOST_US &&
	       KEYUP_PA_US_UHF <= KEYUP_BOOST_US && KEYUP_DRIVE_US_VHF <= KEYUP_BOOST_US &&
	       KEYUP_DRIVE_US_UHF <= KEYUP_BOOST_US,
	       "the key-up's points must come after the split's switch, in order (pa_keyup_valid)");
_Static_assert(SWITCH_AHEAD_US + KEYUP_PA_US_VHF <= SWITCH_AHEAD_SIMPLEX_MAX_US &&
	       SWITCH_AHEAD_US + KEYUP_PA_US_UHF <= SWITCH_AHEAD_SIMPLEX_MAX_US,
	       "the simplex switch to TX must come after the inbound burst before ours");
// A board whose levels aren't set with a wattmeter gives BOARD_POWER_CAL_STEPS, the five levels' steps of the
// calibration's nine (drivers/cal/baofeng), and BOARD_KEYUP_VHF / BOARD_KEYUP_UHF (knee, slope in µs) for its PA with
// the dead zone's key-up. Its PA keys up and down at once: the levels in watts and the ramps of power_levels.h are
// this radio's PA's
#ifdef BOARD_POWER_CAL_STEPS
#define POWER_RAMPS		0
#else
#define POWER_RAMPS		1
#endif
#if CONFIG_DMR
#if !POWER_RAMPS
#define KEYUP_KS_(knee, slope)	.knee_us = (knee), .slope_us = (slope)
#define KEYUP_KS(ks)		KEYUP_KS_(ks)	// expands the pair first
#endif
static const pa_keyup_cfg_t keyup_cfg[2] = {
#if POWER_RAMPS
	{ .dead_pm = 0, .knee_us = 0, .slope_us = KEYUP_SLOPE_US_VHF, .window_us = KEYUP_BOOST_US,
	  .settle_us = KEYUP_DRIVE_US_VHF, .pa_us = KEYUP_PA_US_VHF, .lift_pm = KEYUP_LIFT_PM_VHF },
	{ .dead_pm = 0, .knee_us = 0, .slope_us = KEYUP_SLOPE_US_UHF, .window_us = KEYUP_BOOST_US,
	  .settle_us = KEYUP_DRIVE_US_UHF, .pa_us = KEYUP_PA_US_UHF, .lift_pm = KEYUP_LIFT_PM_UHF },
#else
	{ .dead_pm = 650, KEYUP_KS(BOARD_KEYUP_VHF), .window_us = KEYUP_BOOST_US,
	  .settle_us = KEYUP_DRIVE_US_VHF, .pa_us = KEYUP_PA_US_VHF },
	{ .dead_pm = 793, KEYUP_KS(BOARD_KEYUP_UHF), .window_us = KEYUP_BOOST_US,
	  .settle_us = KEYUP_DRIVE_US_UHF, .pa_us = KEYUP_PA_US_UHF },
#endif
};
#endif
// TX data advance (hrc7000_t.tx_pre_on): the chip's 0.4 ms until the inbound burst's offset against the outbound is
// measured here. The other FD6818 board needed 1.1 ms
#define TX_PRE_ON		4u
// Modem DAC_CONTROL in DMR: both baseband DACs on at full power, as the radio's own firmware writes it (hardware-dm32.md
// 3.8). FM, P25, NXDN and YSF keep the driver's HRC7000_DAC_CONTROL_DEF, which powers DAC B down (dac_control)
#define DAC_CONTROL_DMR	0x80000000u
// FM TX limiter (FM_DEV_COEF b23:16, hrc7000_t.fm_tx_limit) at 12.5 / 25 kHz: for audio through the modem's codec ADC
// (modem-hrc7000.md 8.4). In FM the microphone goes to the FD6818 (PIN_MIC_PATH), whose 0x7D sets its level; these
// values don't seem to limit it (hardware-dm32.md 9)
#define FM_TX_LIMIT_12K5	5u
#define FM_TX_LIMIT_25K		0x0Fu
#define FD_REG_NOISE		0x65u
#define FD_REG_RSSI		0x67u
// Two RF sections (hardware-dm32.md 8.10): the newer one's FD6818 doesn't lock on the default set-up and takes set-up B,
// with these writes on top. Which one the radio has is found at start-up (rf_detect)
#define RF_PROBE_HZ		145000000u	// in band on both sections
#define RF_LOCK_MS		20u		// the probe's wait for the lock bit after the tune
#define FD_REG_CSS_A		0x2Eu		// set-up B: two words by the receive sub-audio type
#define FD_REG_CSS_B		0x2Fu
// Set-up B on this board, on top of the shared tables: 0x7D (b12:8 receive digital gain 9, the low byte the analog
// mic step; the step set-up A's 0xE35E uses), FD6818 GPIO 5 as function 1 (0x33 b9 and b1 clear, 0x34 b7:4), and
// 0x28 b8 set while the FM audio is wanted (rx_gate)
#define FD_REG_7D		0x7Du
#define FD_7D_B			0xE92Cu
#define FD_REG_GPIO_DIR		0x33u
#define FD_REG_GPIO_FN		0x34u
#define FD_GPIO5_DIR		0x0202u
#define FD_GPIO5_FN_MASK	0x00F0u
#define FD_GPIO5_FN		0x0010u
#define FD_REG_RX_GATE		0x28u
#define FD_RX_GATE_CLOSED	0x0A40u
#define FD_RX_GATE_OPEN		0x0B40u
#define C7_RF_MODE_RX_INVERT	(1u << 15)	// HR_C7000 RF_MODE: RX IQ invert, off on the newer section
#define C7_RF_MODE_AF_GAIN	(0xFFu << 16)	// HR_C7000 RF_MODE: AF receive gain
// The classic section's DMR receive levels: the modem's AF receive gain 4.75 (default 2.375), with the FD6818's AF level
// into the modem at 8 from its DMR table (FD6818_DMR_AF_LEVEL). Together they decoded out to 2.5 kHz off
// (hardware-dm32.md 8.10)
#ifndef DM32_DMR_AF_RX_GAIN
#define DM32_DMR_AF_RX_GAIN	0x4C
#endif
_Static_assert(DM32_DMR_AF_RX_GAIN >= 0 && DM32_DMR_AF_RX_GAIN <= 0xFF, "DM32_DMR_AF_RX_GAIN is RF_MODE bits 23:16 (0-255)");
#define C7_AF_GAIN_A		((uint32_t)DM32_DMR_AF_RX_GAIN << 16)
// 1: set-up B takes the classic section's receive copy inverse too, for comparing the two (hardware-dm32.md 8.10)
#ifndef DM32_RF_B_COPY_EQ
#define DM32_RF_B_COPY_EQ	0
#endif
#define C7_AF_GAIN_INIT		(HRC7000_RF_MODE_DEFAULT & C7_RF_MODE_AF_GAIN)	// the start-up gain, put back for FM

static fd6818_t fd;
static rfbus_3w_t fd_bus;
static hrc7000_t modem;
static bool rf_b;		// the newer RF section: FD6818 set-up B (rf_detect)
static bool rf_unlocked;	// neither set-up locked the synthesizer: no transmitting
// The radio receives on FD6818 0x40's band word and sends DMR on its TX word: dmr_r40 is the transmission's
// (fd6818_dmr_tx_cal; 0: none). The first burst writes it, and the band word goes back wherever the LNA comes back on,
// with no retune
static uint16_t dmr_r40;
// The burst sequence's state, one struct so that a function using both loads one address
static volatile struct {
	uint16_t r40;		// the TX word in 0x40, 0 while it holds the band word
	// From a burst's switch to TX to its switch back the LNA stays off. BURST_ENDED: the transmission ended in there, so
	// burst_off turns the LNA on
	enum { BURST_OFF, BURST_ON, BURST_ENDED } burst;
} seq;

static radio_mode_t mode = RADIO_MODE_FM;
#if CONFIG_AIR
static fd6818_air_t air_rx;	// the open session's receive words, kept while the radio is out of DMR mode
#endif
static bool dac_dmr;		// DAC_CONTROL holds DAC_CONTROL_DMR
static uint32_t rx_hz;
static radio_bw_t rx_bw = RADIO_BW_12K5;
static subtone_t rx_tone;
static bool have_rx;
static bool transmitting;
static uint32_t tx_hz;		// TX frequency: the FM tone deviation, the LNA band between DMR bursts
static bool tx_wide;
static volatile bool dmr_keyed;		// DMR transmission on: the burst sequence may key the PA
static volatile bool tx_uhf;
static volatile uint16_t tx_drive;	// DAC B value for the transmission
static volatile uint16_t fm_top;	// an FM transmission's top level drive (hal_radio_t.tx_drive_top), else 0
static pa_keyup_t ku;			// the transmission's DMR key-up, set before the RF task is armed
static uint16_t last_rssi_raw, last_noise_raw;
static bool pcm_on;		// a beep or DMR voice plays through the codec
static bool rx_audio;		// the squelch is open (the radio's audio hook)
#ifdef BOARD_VOLUME_HEADER
static uint8_t vol_step = RADIO_VOLUME_DEFAULT;
static bool vol_muted;
#endif
static bool asleep;		// the receiver is powered down between listen windows (rx_sleep)
static bool aprs_listen;	// APRS takes the HR_C7000's FM audio (aprs_listen_route)
static bool afsk_tx;		// APRS tones play through the prompt FIFO into the modulator (afsk_tx_route)

// A board's own stock audio usages (audio_route.h): BOARD_PATH_PIN_BY_MODE, PTB14 by the mode (FM low, DMR high, never
// by a transmission or a tone) instead of as PTB15's complement; BOARD_FM_AF_GATED, the FD6818's AF output muted in FM
// while a tone plays or the squelch is closed
#ifndef BOARD_PATH_PIN_BY_MODE
#define BOARD_PATH_PIN_BY_MODE	0
#endif
#ifndef BOARD_FM_AF_GATED
#define BOARD_FM_AF_GATED	0
#endif

// A PCM callback may write the FM output only after RF setup has finished.
static volatile bool fm_af_ready;

// The speaker amplifier is on while any user wants it
#define AMP_RADIO	0x01u	// receive audio
#define AMP_PCM		0x02u	// speaker PCM
#define AMP_SIDE	0x40u	// the transmitted tone's sidetone
#define AMP_BCAST	0x04u	// the broadcast receiver (dm32_bcast_audio)
static uint8_t amp_users;	// AMP_* bits (the debug link's board.amp_users)

static void speaker_source(void);
static void rx_gate(void);
static void speaker_pcm(bool on);
static void ring_play(void);
static void amp(uint8_t who, bool on);
static void audio(bool on);
#ifdef BOARD_VOLUME_HEADER
static void vol_apply(void);
#endif
static void tx_tone_side(bool on);

// ---- FD6818 bus ----

static void fd_cs(bool level) { hrc_pin_write(PIN_FD_CS, level); }
static void fd_clk(bool level) { hrc_pin_write(PIN_FD_CLK, level); }
static void fd_data_out(bool level) { hrc_pin_out(PIN_FD_DATA, level); }
static void fd_data_release(void) { hrc_pin_in(PIN_FD_DATA); }
static bool fd_data_in(void) { return hrc_pin_read(PIN_FD_DATA); }

static const rfbus_3w_pins_t fd_bus_pins = {
	.cs = fd_cs,
	.clk = fd_clk,
	.data_out = fd_data_out,
	.data_release = fd_data_release,
	.data_in = fd_data_in,
	.delay_us = hal_delay_us,
	.crit_enter = hrc_irq_save,
	.crit_exit = hrc_irq_restore,
	.delay_ms = hal_delay_ms,
};

// ---- PA, LNA, DAC ----

static void pa_off(void)
{
	DAC_DATA_B = 0;
	hrc_pin_write(PIN_UHF_PA, false);
	hrc_pin_write(PIN_VHF_PA, false);
}

static void lna(uint32_t hz, bool on)
{
	bool uhf = hz >= UHF_FROM_HZ;
	hrc_pin_write(PIN_UHF_LNA, on && uhf);
	hrc_pin_write(PIN_VHF_LNA, on && !uhf);
}

static void pa_select(void)
{
	hrc_pin_write(tx_uhf ? PIN_UHF_PA : PIN_VHF_PA, true);
}

static void pa_key(void)
{
	pa_select();
	DAC_DATA_B = tx_drive;
}

#if POWER_RAMPS
// The FM ramps' knee at the TX frequency (dm32_knee_drive), set at the key-up
static uint16_t ramp_floor;

// DAC B along the ramp between its start (pct of the knee) and tx_drive, with the PA selected: the crawl's steps
// crawl_us apart and the rise's rise_us, ending on the drive (up) or the start (down)
static void pa_ramp(bool up, uint8_t pct, uint16_t crawl, uint16_t crawl_us, uint16_t rise, uint16_t rise_us)
{
	uint16_t n = (uint16_t)(crawl + rise);
	for (uint16_t i = 1u; i <= n; i++) {
		uint16_t j = up ? i : (uint16_t)(n - i);
		DAC_DATA_B = dm32_ramp_level(tx_drive, ramp_floor, pct, j, crawl, rise);
		hal_delay_us((up ? j <= crawl : j < crawl) ? crawl_us : rise_us);	// the step lands in the crawl
	}
}

// FM keys down on the ramp (power_levels.h), so the carrier doesn't splatter (a cut at once put the channel next to it
// 20 dB higher than the key-up's, and a 5 ms ramp 5-15 dB higher than the 10 ms one), then 0 for the PA loop's low-pass
// to settle; the caller then turns the PA off. Every path out of an FM transmission (tx_end, a retune with the PA up)
// comes here before pa_off
#define RAMP_TAIL_US		300u

static void fm_key_down(void)
{
	if (transmitting && mode == RADIO_MODE_FM) {
		pa_ramp(false, DM32_DOWN_END_PCT, DM32_DOWN_CRAWL_STEPS, DM32_DOWN_CRAWL_US, DM32_DOWN_RISE_STEPS,
			DM32_DOWN_RISE_US);
		uint16_t end = dm32_ramp_start(tx_drive, ramp_floor, DM32_DOWN_END_PCT);
		for (uint16_t i = 1u; i <= DM32_DOWN_TAIL_STEPS; i++) {
			DAC_DATA_B = dm32_tail_level(end, i);
			hal_delay_us(DM32_DOWN_TAIL_US);
		}
		hal_delay_us(RAMP_TAIL_US);
	}
}
#else
static void fm_key_down(void)
{
}
#endif

static uint16_t fm_bw_reg(radio_bw_t bw)
{
	return bw == RADIO_BW_25K ? fd.variant->bw_fm_25k : fd.variant->bw_fm_12k5;
}

static hrc7000_tone_t c7_tone(uint8_t type)
{
	switch (type) {
	case TONE_CTCSS: return HRC7000_TONE_CTCSS;
	case TONE_DCS: return HRC7000_TONE_DCS;
	case TONE_DCS_INV: return HRC7000_TONE_DCS_INV;
	default: return HRC7000_TONE_NONE;
	}
}

static fd6818_tone_t fd_tone(uint8_t type)
{
	switch (type) {
	case TONE_CTCSS: return FD6818_TONE_CTCSS;
	case TONE_DCS: return FD6818_TONE_DCS;
	case TONE_DCS_INV: return FD6818_TONE_DCS_INV;
	default: return FD6818_TONE_NONE;
	}
}

static void write_mod_bias(uint32_t hz)
{
	hrc7000_wr(&modem, C7_RF_MOD_BIAS, hrc7000_mod_bias(bf_cal_tx_center(), bf_cal_modcal(hz)));
}

// ---- From the DMR interrupts ----

// The reference trim (hal_radio_t.ref_trim): the FD6818 is programmed f x (1 + trim), at every tune and burst. The
// modem's DC bias stays the factory's tune
static volatile int16_t trim_ppb;

static uint32_t synth_hz(uint32_t hz)
{
	return ref_trim_tune_hz(hz, trim_ppb);
}

#if CONFIG_REF_TRIM
// Taken at the next tune, so the RF chips' bus stays the radio task's: true asks the core for one
static bool ref_trim(int16_t ppb)
{
	trim_ppb = ppb;
	return true;
}
#endif

// The synthesizer to hz (synth_hz), the chip left idle: it also writes 0x40's band word. 0 (a burst's end with no
// receive frequency set yet): it stays
static void fd_tune(uint32_t hz)
{
	if (hz != 0u) {
		fd6818_set_freq(&fd, hz);
	}
	seq.r40 = 0u;
}

#define R40_KEEP	(-1)	// fd_switch: 0x40 stays as it is

// A P25, NXDN or YSF session is open on the DMR set-up. It transmits through the same burst hooks as DMR, and gets none
// of DMR's DAC_CONTROL, 0x40 TX word, muted 0x50 or LNA rule
static bool air_session(void)
{
#if CONFIG_AIR
	return air_rx != FD6818_AIR_OFF;
#else
	return false;
#endif
}

// DAC_CONTROL after a change of mode or session: written only when DMR starts or ends
static void dac_control(void)
{
	bool dmr = mode == RADIO_MODE_DMR && !air_session();
	if (dmr != dac_dmr) {
		dac_dmr = dmr;
		hrc7000_wr(&modem, C7_DAC_CONTROL, dmr ? DAC_CONTROL_DMR : HRC7000_DAC_CONTROL_DEF);
	}
}

// The FD6818 to TX, or back to RX, on hz (a split channel's one synthesizer moves for the burst and back). First, where
// it acts, 0x40 on r40: a TX word or the band word (0), written only when 0x40 holds another one, or R40_KEEP
static void fd_switch(uint32_t hz, bool to_tx, int32_t r40)
{
	hz = synth_hz(hz);
	if ((hz + 5u) / 10u != fd.freq_10hz) {
		fd_tune(hz);	// here, not in fd6818_dmr_burst_at: the TX word goes in after it
	}
	if (r40 >= 0 && r40 != seq.r40) {
		seq.r40 = (uint16_t)r40;
		if (r40 != 0) {
			fd6818_write(&fd, FD6818_REG_BAND_B, (uint16_t)r40);
		} else {
			fd6818_band_word(&fd);
		}
	}
	fd6818_dmr_burst_at(&fd, to_tx, to_tx ? fd.variant->bw_dmr : fd6818_dmr_bw(&fd), hz);
}

// The FD6818 receives already, but 0x40 may hold the TX word (the transmission ended after its burst's TX off): the
// band word and RX entered again through idle, no retune. The burst's own switch to RX has no idle state, and from RX to
// RX is no state entry: 0x40 would not act (gotchas 3.17)
static void rx_band(void)
{
	if (seq.r40 != 0u) {
		seq.r40 = 0u;
		fd6818_set_state(&fd, FD6818_STATE_IDLE);
		fd6818_band_word(&fd);
		fd_switch(rx_hz, false, R40_KEEP);
	}
}

// The LNA off and the FD6818 to TX. In DMR, 0x40's TX word is on simplex one more frame ahead of the PA, the first
// burst only (its time against SWITCH_AHEAD_US is not measured): it is written once, unless the transmission listens
// between its bursts or moves the synthesizer, which put the band word back. Set-up B, and P25, NXDN and YSF on either
// set-up, unmute 0x50's TX audio at every burst; set-up A keeps it muted through a DMR transmission (tx)
static void burst_switch(void)
{
	seq.burst = BURST_ON;	// before the LNA goes off: dmr_tx_done can't turn it on again
	lna(tx_hz, false);
	fd_switch(tx_hz, true, dmr_r40);
	if (rf_b || air_session()) {
		fd6818_tx_audio(&fd, true);
	}
}

// One burst's TX on, from the RF task (dmr_rfburst.h): the key-up's points in time order (the boost, the PA on, the
// drive to the step's), with the switch to TX before the PA, or before them all on a split channel; every
// point from the RF TX interrupt. Without a boost the PA is keyed at its point at the step's drive
static void burst_on(hrc_rfburst_wait_fn at, hrc_rfburst_wait_fn wait)
{
	(void)wait;
	bool boost = dmr_keyed && ku.boost != 0u;
	bool split = tx_hz != rx_hz;
	enum { P_SWITCH, P_BOOST, P_PA, P_DRIVE, P_COUNT };	// on a tie in this order
	// The switch to TX: ahead of the PA, or ahead of every point on a split channel (its retune holds the task)
	uint32_t boost_us = ku.boost_us, pa_us = ku.pa_us;	// the PA never before the boost (pa_keyup.h)
	uint32_t sw = split ? SWITCH_AHEAD_SPLIT_US + (boost ? boost_us : pa_us) : SWITCH_AHEAD_US + pa_us;
	const uint32_t ahead[P_COUNT] = { sw, boost_us, pa_us, ku.drive_us };
	bool done[P_COUNT] = { false, !boost, false, !boost };
	for (;;) {
		int8_t next = -1;
		for (int8_t i = 0; i < P_COUNT; i++) {
			if (!done[i] && (next < 0 || ahead[i] > ahead[next])) {
				next = i;
			}
		}
		if (next < 0) {
			break;
		}
		done[next] = true;
		at(hrc_rfburst_pa_at_us(RF_TX_LEAD, ahead[next]));
		if (next == P_SWITCH) {
			burst_switch();
			continue;
		}
		if (!dmr_keyed) {
			// Disarmed in the sequence: the drive may be at the boost, so the PA goes off now, not at burst_off
			if (boost) {
				pa_off();
			}
			continue;
		}
		switch (next) {
		case P_BOOST:
			DAC_DATA_B = ku.boost;
			break;
		case P_DRIVE:
			DAC_DATA_B = tx_drive;
			break;
		default:
			if (boost) {
				pa_select();	// the drive has its own points
			} else {
				pa_key();
			}
			break;
		}
	}
}

// The burst's TX off, after the task's hold to its last symbol: the drive to 0 and the loop's own fall (power_levels.h),
// then the PA off and the FD6818 back to RX. In P25, NXDN and YSF the LNA comes back on at once; in DMR only when the
// transmission listens between its bursts (an SFR's inbound slot, a repeater's outbound): otherwise the slot engine
// ignores what it hears, and the LNA stays off to the transmission's end, as the radio's own firmware keeps it
// (hardware-dm32.md 8.5). Switched at every burst, its supply step came inside every burst's start. After the last burst
// it comes on here, before the engine has ended the transmission: an answer can start at once, 25 ms before that end
// (modem-hrc7000.md 5.2a). dmr_tx_done has the ends not known here (an abort, a stall): a simplex hotspot stays keyed,
// so no rx_tune follows
static void burst_off(hrc_rfburst_wait_fn wait)
{
	(void)wait;
#if POWER_RAMPS
	DAC_DATA_B = 0;
	wait(DM32_DMR_FALL_US);	// the loop's fall as a sleep: spun here at the top priority, it took 1.3 % of the CPU from the codec
#endif
	pa_off();
	// Asked before the switch, as 0x40's band word goes in before it. No task runs from here to the end (this one has
	// the top priority and doesn't sleep), so an engine that goes idle now has dmr_tx_done run after seq.burst is clear
	bool rx_on = air_session() || !dmr_keyed || seq.burst == BURST_ENDED || hrc_dmr_tx_last_out() ||
		     hrc_dmr_tx_listening();
	fd_switch(rx_hz, false, rx_on ? 0 : R40_KEEP);
	seq.burst = BURST_OFF;
	if (rx_on) {
		lna(rx_hz, true);
	}
}

// hrc_dmr_board_t.tx_done: the radio receives again, though still keyed. The RF task's last burst_off may be done, or
// still to come: it then turns the LNA on, even if the next transmission has begun (it may first wait for a
// repeater's slots). Not keyed, the LNA is rx_tune's or the FM transmitter's
static void dmr_tx_done(void)
{
	uint32_t s = hrc_irq_save();	// against the RF task's next burst_switch
	if (dmr_keyed) {
		if (seq.burst != BURST_OFF) {
			seq.burst = BURST_ENDED;
		} else {
			rx_band();
			lna(rx_hz, true);
		}
	}
	hrc_irq_restore(s);
}

// The fall 300 us after the last symbol's point, inside the guard (hardware-dm32.md 8.5): the drive and the PA cut at
// once at the point left the carrier 5 dB down 0.2 ms before the last symbol's end, and 300 us later the carrier holds
// to the end. The PA select goes off DM32_DMR_FALL_US later, 1.1 ms after the point, inside the mask's 1.5 ms
static const hrc_rfburst_board_t rf_board = { .on = burst_on, .off = burst_off, .off_after_us = DM32_DMR_OFF_AFTER_US };

static void dmr_tx_end(void);

// burst_off() puts the FD6818 back on the RX frequency: the slots between our bursts hear a repeater's outbound
#if CONFIG_AIR && !defined(BOARD_EXTERNAL_DESCRIPTOR)
// The receive copy through this radio's RF chip: flat to about 2.7 kHz, and to 3.2 kHz with this measured inverse
static const int16_t copy_eq[8] = { -711, 2291, -7732, 26366, -3784, 54, 342, -442 };
const hal_baseband_t dm32_copy = HRC_BASEBAND(3200u, copy_eq, 8, 3);
#if !DM32_RF_B_COPY_EQ
// Set-up B's copy isn't measured: flat, not the classic section's inverse (hardware-dm32.md 8.10)
static const hal_baseband_t copy_flat = HRC_BASEBAND(3200u, NULL, 0, 0);
#endif
#endif

#if CONFIG_AIR
// P25 and NXDN share the board's digital mode with DMR. The session opens after the first tune and can span more tunes
// (a trunked call, or the return to receive after transmitting)
static void rx_profile(const air_profile_t *p)
{
	air_rx = p == NULL ? FD6818_AIR_OFF : p->shape == AIR_SHAPE_C4FM ? FD6818_AIR_C4FM : FD6818_AIR_OTHER;
	if (mode == RADIO_MODE_DMR) {
		fd6818_set_air(&fd, air_rx);
		if (have_rx && !transmitting && fd.bw_reg != fd6818_dmr_bw(&fd)) {
			fd6818_set_bandwidth(&fd, fd6818_dmr_bw(&fd));
		}
	}
	dac_control();
}
#endif

#if HRC7000_AIR_PCM
// The transmit path for P25 and NXDN (modem-hrc7000.md 10.3): counts per kHz of deviation by band and profile, and one
// inverse for both bands, Q14 at 24 kHz, symmetric, its gain held above 2.4 kHz. Measured on set-up B; set-up A comes
// out within 1.5 % on UHF with the same numbers (hardware-dm32.md 8.11). The radio's own calibration bytes stay on
static const int16_t tx_eq[] = {
	-107, 277, 140, -167, -348, -281, -32, 227, 331, 224, -22, -257, -339, -220, 34, 281,
	16575,
	281, 34, -220, -339, -257, -22, 224, 331, 227, -32, -281, -348, -167, 140, 277, -107,
};

#define TX_PATH(counts) { .tx_rate_hz = 24000, .tx_hi_hz = 3000, .tx_counts_per_khz = (counts), \
			  .tx_eq = tx_eq, .tx_eq_n = 33, .tx_eq_at = 16 }

static const hal_baseband_t *tx_path(const air_profile_t *p)
{
	static const hal_baseband_t path[3][2] = {	// VHF, UHF
		{ TX_PATH(1487), TX_PATH(1472) },	// P25
		{ TX_PATH(1473), TX_PATH(1478) },	// NXDN at 4800 bit/s
		{ TX_PATH(1491), TX_PATH(1472) },	// NXDN at 9600 bit/s
	};
	return &path[p->shape == AIR_SHAPE_C4FM ? 0 : p->sym_rate == 2400 ? 1 : 2][tx_uhf ? 1 : 0];
}
#endif

// air_verified: P25 (conventional and trunked) and NXDN at both rates checked both ways (hardware-dm32.md 17.3)
#if CONFIG_AIR
#define DMR_BOARD_RX_PROFILE	.rx_profile = rx_profile,
#else
#define DMR_BOARD_RX_PROFILE
#endif
#if HRC7000_AIR_PCM
#define DMR_BOARD_TX_PATH	.tx_path = tx_path,
#else
#define DMR_BOARD_TX_PATH
#endif
#define DMR_BOARD \
	.burst = &rf_board, .tx_end = dmr_tx_end, .tx_done = dmr_tx_done, .listen_split = true, .air_verified = true, \
	DMR_BOARD_RX_PROFILE DMR_BOARD_TX_PATH
static const hrc_dmr_board_t dmr_board = {
	DMR_BOARD
#if CONFIG_AIR && !defined(BOARD_EXTERNAL_DESCRIPTOR)
	.copy = &dm32_copy,
#endif
};
#if CONFIG_AIR && !defined(BOARD_EXTERNAL_DESCRIPTOR) && !DM32_RF_B_COPY_EQ
static const hrc_dmr_board_t dmr_board_b = { DMR_BOARD .copy = &copy_flat };
#endif

// Per-burst keying off (task level): waits for the RF task to finish the burst it is in and leave the RF receiving
static void dmr_disarm(void)
{
	dmr_keyed = false;
#if CONFIG_DMR
	if (hrc_rfburst_armed()) {
		hrc_rfburst_disarm();
	}
#endif
}

#if CONFIG_APRS_AFSK
static bool afsk_tx_route(bool on);
static void aprs_listen_route(bool on);

// PCM amplitude per AFSK level step: 50 (nominal) = 450, about 3.2 kHz peak. The tones go out with the microphone on
// the DMR path (afsk_tx_route), where they come out much hotter than with it on the FM path, with mark about 4 dB
// under space. Bench, 25 kHz: 435 gave 3.1 kHz peak, 725 4.7 kHz; 1450 and up are limited near 5.2 kHz. The mark
// tone is played 1.5 times louder (mark_q12) so both deviate the same (hardware-dm32.md)
#ifndef BOARD_AFSK_AMP_PER_LEVEL
#define BOARD_AFSK_AMP_PER_LEVEL 9
#endif
#ifndef BOARD_AFSK_MARK_Q12
#define BOARD_AFSK_MARK_Q12 6129
#endif
static const hrc_afsk_board_t afsk_board = {
	.tx_route = afsk_tx_route, .listen = aprs_listen_route, .amp_per_level = BOARD_AFSK_AMP_PER_LEVEL,
	.mark_q12 = BOARD_AFSK_MARK_Q12,
	.tap_level = 99,	// SDR bench: 1 kHz at 13800 gave 870 Hz rms
};
#endif

// ---- hal_radio_t ----

// Which RF section the radio has (hardware-dm32.md 8.10): the default set-up, tuned, locks the classic section's
// synthesizer and never the newer one's; set-up B locks both, so the default goes first (fd6818_detect). Neither
// locking leaves the default and blocks transmitting: on the wrong set-up the newer section transmitted 74 MHz off
#ifndef BOARD_FD6818_VARIANT_B
#define BOARD_FD6818_VARIANT_B	fd6818_variant_b_dmr6943
#endif

static void rf_detect(void)
{
	static const fd6818_variant_t *const v[] = { &fd6818_variant_default, &BOARD_FD6818_VARIANT_B };
	uint8_t i = fd6818_detect(&fd, &fd_bus.bus, v, 2, RF_PROBE_HZ, RF_LOCK_MS);
	rf_b = i == 1;
	rf_unlocked = i == 2;
#if RFOUNDRY_RX_SETTLES
	modem.rx_settles = i == 0;	// measured on the default set-up's section only
#endif
	bands_rf_section(rf_b);
	fd6818_set_state(&fd, FD6818_STATE_IDLE);
	if (rf_b) {
		fd6818_write(&fd, FD_REG_7D, FD_7D_B);
		fd6818_write(&fd, FD_REG_GPIO_DIR, (uint16_t)(fd6818_read(&fd, FD_REG_GPIO_DIR) & ~FD_GPIO5_DIR));
		fd6818_write(&fd, FD_REG_GPIO_FN,
			(uint16_t)((fd6818_read(&fd, FD_REG_GPIO_FN) & ~FD_GPIO5_FN_MASK) | FD_GPIO5_FN));
		hrc7000_wr(&modem, C7_RF_MODE, hrc7000_rd(&modem, C7_RF_MODE) & ~C7_RF_MODE_RX_INVERT);
	}
}

static void init(void)
{
	hrc7000_attach(&modem, (volatile uint32_t *)HRC7000_REG_BASE, (volatile uint8_t *)HRC7000_BUF_BASE);
	modem.tx_pre_on = TX_PRE_ON;
	hrc_modem_analog_init(DM32_DAC_C_INIT);
	pa_off();
	lna(0, false);
	hrc7000_power_on_init(&modem, bf_cal_tx_center(), MIC_GAIN_DB);
	modem.fm_tx_limit[0] = FM_TX_LIMIT_12K5;
	modem.fm_tx_limit[1] = FM_TX_LIMIT_25K;
	hrc7000_set_rf_tx_lead(&modem, RF_TX_LEAD);
#if CONFIG_DMR
	pa_keyup_init(&keyup_cfg[1], KEYUP_MAX_AHEAD_US, DAC_MAX);
#endif

	hrc_pin_out(PIN_FD_CS, true);
	hrc_pin_out(PIN_FD_CLK, false);
	rfbus_3w_attach(&fd_bus, &fd_bus_pins);
	if (BOARD_FM_AF_GATED) {
		fm_af_ready = false;
	}
	rf_detect();
	mode = RADIO_MODE_FM;
	if (BOARD_FM_AF_GATED) {
		fm_af_ready = true;
	}

	hrc_board_t hb = { .dmr = &dmr_board, .speaker_pcm = speaker_pcm };
#if CONFIG_AIR && !defined(BOARD_EXTERNAL_DESCRIPTOR) && !DM32_RF_B_COPY_EQ
	if (rf_b) {
		hb.dmr = &dmr_board_b;
	}
#endif
#if CONFIG_APRS_AFSK
	hb.aprs = &afsk_board;
#endif
	hrc_board_attach(&modem, &hb);
}

// Out of the receiver's sleep before anything else touches the FD6818: its 0x37 low-power word would stay otherwise
static void wake(void)
{
	if (asleep) {
		fd6818_rx_sleep(&fd, false, FD6818_MODE_FM);
		asleep = false;
	}
}

// Set-up B's two receive sub-audio words: DCS one pair, CTCSS and no tone the other
static void css_words(bool dcs)
{
	if (rf_b) {
		fd6818_write(&fd, FD_REG_CSS_A, dcs ? 0x9608u : 0x8608u);
		fd6818_write(&fd, FD_REG_CSS_B, dcs ? 0x9890u : 0x1890u);
	}
}

static void set_mode(radio_mode_t m)
{
	wake();
	if (m == mode) {
		return;
	}
	if (BOARD_FM_AF_GATED) {
		fm_af_ready = false;	// the mode table owns 0x47 even if a beep ends during the switch
	}
	if (m == RADIO_MODE_DMR && CONFIG_DMR) {
		fd6818_set_mode(&fd, FD6818_MODE_DMR);	// the FM channel's receive tone off (0x51 would key it on the 4FSK)
		css_words(false);
		hrc_dac_b_power(true);	// FM receive powers DAC B down; DMR needs it (hardware-dm32.md 3.8)
		hrc7000_dmr_enter(&modem, hrc7000_mod_bias(bf_cal_tx_center(), bf_cal_modcal(rx_hz)), MIC_GAIN_DB);
		if (!rf_b) {	// set-up B keeps the board's own DMR table and the default gain
			hrc7000_wr(&modem, C7_RF_MODE, (hrc7000_rd(&modem, C7_RF_MODE) & ~C7_RF_MODE_AF_GAIN) | C7_AF_GAIN_A);
		}
#if CONFIG_AIR
		fd6818_set_air(&fd, air_rx);	// back under an open session
#endif
		mode = RADIO_MODE_DMR;
		dac_control();
		hrc_dmr_enter();
	} else {
		dmr_disarm();
		hrc_dmr_leave();
		pa_off();
		fd6818_set_mode(&fd, FD6818_MODE_FM);
		DAC_DATA_C = dm32_dac_c(false, rf_b, false);
		hrc7000_fm_idle(&modem);
		hrc7000_wr(&modem, C7_RF_MODE, (hrc7000_rd(&modem, C7_RF_MODE) & ~C7_RF_MODE_AF_GAIN) | C7_AF_GAIN_INIT);	// FM as at start-up
		mode = RADIO_MODE_FM;
		dac_control();
		if (BOARD_FM_AF_GATED) {
			fm_af_ready = true;
		}
	}
#ifdef BOARD_VOLUME_HEADER
	vol_apply();		// the mode tables wrote 0x48 back to 0xBBBF
#endif
	have_rx = false;	// the next rx() retunes everything
}

// FM (or DMR) receive, or AM in FM mode: the same set-up, only the FD6818's AF output differs. keep (the end of a DMR
// transmission, dmr_tx_end): the burst switch already put the FD6818 in RX; on the same channel it stays as it is
static bool rx_tune(uint32_t hz, radio_bw_t bw, const subtone_t *tone, bool am, bool keep)
{
	if (!board_in_band(hz, false) || (am && mode != RADIO_MODE_FM)) {
		return false;
	}
	dmr_disarm();	// a retune ends DMR TX (the hotspot's rx() disarms too)
	bool back = keep && mode == RADIO_MODE_DMR && have_rx && hz == rx_hz && !asleep;
	wake();
	fm_key_down();
	pa_off();
	lna(hz, true);
	if (back) {
		// Receiving already, on the transmission's filter: set-up B's burst switch doesn't write 0x43
		if (fd.bw_reg != fd6818_dmr_bw(&fd)) {
			fd6818_set_bandwidth(&fd, fd6818_dmr_bw(&fd));
		}
		rx_band();
	} else if (mode == RADIO_MODE_DMR) {
		DAC_DATA_C = dm32_dac_c(true, rf_b, hz >= UHF_FROM_HZ);
		fd_tune(synth_hz(hz));
		fd6818_set_bandwidth(&fd, fd6818_dmr_bw(&fd));
		fd6818_set_state(&fd, FD6818_STATE_RX);
	} else {
		fd_tune(synth_hz(hz));
#if CONFIG_AM_RX
		fd6818_set_bandwidth(&fd, am ? FD6818_BW_AM : fm_bw_reg(bw));
#else
		(void)am;
		fd6818_set_bandwidth(&fd, fm_bw_reg(bw));
#endif
		fd6818_set_state(&fd, FD6818_STATE_RX);
		hrc_dac_b_power(false);
		hrc7000_fm_rx(&modem, bw == RADIO_BW_25K);
		hrc7000_audio_bits(&modem, 0, C7_AUDIO_FM_PLAY);	// FM plays on the analog path (speaker_source)
		// The FD6818 detects the tone on its own demodulated audio: the C7000's detector gets no audio while the
		// FD6818 plays FM to the speaker (hardware-dm32.md 8.4)
		fd6818_set_rx_tone(&fd, fd_tone(tone != NULL ? tone->type : TONE_NONE), tone != NULL ? tone->value : 0);
		css_words(tone != NULL && (tone->type == TONE_DCS || tone->type == TONE_DCS_INV));
#if CONFIG_AM_RX
		fd6818_set_am(&fd, am);	// every AM tune: full gain again for the new channel; FM: AM off
#endif
#ifdef BOARD_VOLUME_HEADER
		vol_apply();
#endif
	}
	rx_hz = hz;
	rx_bw = bw;
	rx_tone = tone != NULL ? *tone : (subtone_t){ TONE_NONE, 0 };
	have_rx = true;
	transmitting = false;
	rx_gate();
	speaker_source();
	return true;
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *tone)
{
	return rx_tune(hz, bw, tone, false, false);
}

#if CONFIG_AM_RX
// Air band AM (docs/spec/airband-and-broadcast.md 3.3, hardware-dm32.md 8.7): FM receive with the FD6818's AM set-up
// (its narrowest filter, the AF output on the AM demodulator, the gain loop). The speaker plays that output straight,
// as in FM receive (speaker_source); no sub-audio. The 108-136 MHz signal comes in through the VHF LNA
static bool rx_am(uint32_t hz, radio_bw_t bw)
{
	return rx_tune(hz, bw, NULL, true, false);
}
#endif

// Back on the frequency, mode and demodulator the receiver had (after a transmission or the receiver's sleep); keep as
// in rx_tune
static void retune(bool keep)
{
	subtone_t t = rx_tone;
	rx_tune(rx_hz, rx_bw, &t, fd6818_am_on(&fd), keep);
}

// The PA drive set over the debug link for the next transmission (power calibration; hal_radio_t.tx_drive), 0 = the
// level's. Any task sets it; tx_off clears it
static volatile uint16_t drive_override;

// A power level's PA drive at the TX frequency from this radio's own calibration rows (power_levels.h,
// hardware-dm32.md 11.4)
static uint16_t level_drive(uint32_t hz, uint8_t level)
{
#ifdef BOARD_POWER_CAL_STEPS
	static const uint8_t step[5] = BOARD_POWER_CAL_STEPS;
	return bf_cal_power_level(hz, step[level > 4u ? 4u : level]);
#else
	return dm32_level_drive_at(hz, level);
#endif
}

#if CONFIG_DMR
// The key-up drives from the cal table at the TX frequency (radio/pa_keyup.h), before the RF task is armed
static void keyup_plan(uint32_t hz)
{
	uint16_t top = 0u;
	for (uint8_t l = 0u; l < board.power_count; l++) {
		uint16_t v = level_drive(hz, l);
		top = v > top ? v : top;
	}
	pa_keyup_select(&keyup_cfg[hz >= UHF_FROM_HZ ? 1 : 0]);
#if POWER_RAMPS
	// The anchor: the knee (ramp_floor, set by tx() first), at the PA's turn-on, which the lift is a part of
	ku = pa_keyup_plan(tx_drive, top, ramp_floor);
#else
	ku = pa_keyup_plan(tx_drive, top, level_drive(hz, 1));	// the dead zone's anchor: the calibration's low row
#endif
}
#endif

static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tone)
{
	if (!board_in_band(hz, true) || rf_unlocked) {
		return false;
	}
	wake();
	tx_uhf = hz >= UHF_FROM_HZ;
	tx_drive = level_drive(hz, power);
#if POWER_RAMPS
	ramp_floor = dm32_knee_drive(level_drive(hz, 0u));
#endif
	if (drive_override != 0u) {
		tx_drive = drive_override;
	}
#if CONFIG_DMR
	if (mode == RADIO_MODE_DMR) {
		keyup_plan(hz);
	}
#endif
	tx_hz = hz;
	write_mod_bias(hz);
	// DMR keeps listening on the RX frequency until a burst (burst_on retunes per burst); on a split channel the
	// synthesizer on the TX frequency here left the radio deaf to the repeater's downlink
	fd_tune(synth_hz(mode == RADIO_MODE_DMR && have_rx ? rx_hz : hz));
	hrc_dac_b_power(true);
	transmitting = true;
	rx_gate();	// closed before the FD6818 switches to TX
	if (mode == RADIO_MODE_DMR) {
		// 8.5 "Enter DMR TX": the PA select and drive wait for each burst's sequence. Between bursts the radio
		// receives: the FD6818 in RX and the LNA on until the RF task switches to the first burst (burst_on). In TX
		// here, the hotspot, which keys to listen, heard nothing until its first burst
		if (!BOARD_PATH_PIN_BY_MODE) {
			hrc_pin_write(PIN_MIC_PATH, false);
		}
		lna(have_rx ? rx_hz : hz, true);
		fd6818_set_bandwidth(&fd, fd.variant->bw_dmr);
		fd6818_set_state(&fd, FD6818_STATE_RX);
		// DMR only: 0x40's TX word, as the radio's own firmware writes it at digital PTT (hardware-dm32.md 8.3), but
		// from the first burst (burst_switch): a hotspot keys to listen. Without calibration 0x40 keeps its band word
		dmr_r40 = !air_session() && bf_cal_valid() ?
				  fd6818_dmr_tx_cal(&fd, bf_cal_tx_byte(hz, BF_ROW_REG40)) : 0u;
		if (!rf_b && !air_session()) {
			// Set-up A: 0x50's TX audio muted for the whole transmission, as that firmware's digital PTT writes it
			fd6818_tx_audio(&fd, false);
		}
		dmr_keyed = true;
#if CONFIG_DMR
		hrc_rfburst_arm();
#endif
	} else {
		lna(hz, false);
		fd6818_set_rx_tone(&fd, FD6818_TONE_NONE, 0);	// 0x51's enable would add the FD6818's tone to the C7000's
		fd6818_fm_tx_prepare(&fd);
		if (bf_cal_valid()) {
			// The band's calibration byte; without calibration the variant's word stays. The next rx() puts the
			// band word back (fd6818_set_freq)
			fd6818_fm_tx_cal(&fd, bf_cal_tx_byte(hz, BF_ROW_REG40));
		}
		tx_wide = bw == RADIO_BW_25K;
		hrc7000_set_subtone(&modem, true, c7_tone(tone != NULL ? tone->type : TONE_NONE),
			tone != NULL ? tone->value : 0);	// before FM_PTT: the modem takes the DCS code then
		hrc7000_fm_tx(&modem, tx_wide);
		if (!BOARD_PATH_PIN_BY_MODE) {
			hrc_pin_write(PIN_MIC_PATH, true);
		}
		fd6818_set_bandwidth(&fd, fm_bw_reg(bw));
		fd6818_set_state(&fd, FD6818_STATE_TX);
		fd6818_tx_audio(&fd, true);
		if (rf_b) {
			hal_delay_ms(1);
		}
		// Up on the ramp from its start (power_levels.h): a step of the drive came up in 0.09 ms with 2 dB of overshoot
		// where the PA loop is fast (the top of the UHF band)
#if POWER_RAMPS
		pa_select();
		DAC_DATA_B = dm32_ramp_start(tx_drive, ramp_floor, DM32_UP_START_PCT);
		pa_ramp(true, DM32_UP_START_PCT, DM32_UP_CRAWL_STEPS, DM32_UP_CRAWL_US, DM32_UP_RISE_STEPS, DM32_UP_RISE_US);
		fm_top = level_drive(hz, DM32_POWER_LEVELS - 1u);	// after the ramp: a drive sweep may start now
#else
		pa_key();
#endif
	}
	ring_play();
	return true;
}

static void tx_end(bool keep)
{
	dmr_disarm();
	fm_top = 0u;	// before the ramp down: a drive sweep's next write is refused
	fm_key_down();
	pa_off();
	fd6818_tx_audio(&fd, false);
#if CONFIG_APRS_AFSK
	if (afsk_tx) {
		hrc_afsk.tx_stop();	// the core stops the tones first; this is the safety net
	}
#endif
	if (mode == RADIO_MODE_FM) {
		hrc7000_fm_idle(&modem);
	}
	transmitting = false;
	ring_play();
	if (have_rx) {
		retune(keep);
	}
}

static void tx_off(void)
{
	tx_tone_side(false);
	tx_end(false);
	drive_override = 0u;
}

static uint16_t drive_level(uint32_t hz, uint8_t level)
{
	return board_in_band(hz, true) ? level_drive(hz, level) : 0u;
}

static bool drive_set(uint16_t drive)
{
	if (drive > 4095u) {	// DAC B is 12 bits
		return false;
	}
	drive_override = drive;
	return true;
}

// The PA drive sweep (radio/pa_sweep.h): the drive at once during an FM transmission, which stays until the transmission
// ends; the key-down ramps down from it. No timing marker
static uint16_t tx_drive_top(void)
{
	return fm_top;
}

static bool sweep_write(uint16_t drive)
{
	DAC_DATA_B = drive;
	tx_drive = drive;	// the key-down ramps down from the drive on the DAC, not the level's
	return true;
}

static bool tx_drive_now(uint16_t drive)
{
	return pa_sweep_gate(&fm_top, drive, 4095u, sweep_write);
}

// hrc_dmr_board_t.tx_end: the burst switch left the FD6818 receiving
static void dmr_tx_end(void)
{
	tx_end(true);
}

// FM TX tone (1750 Hz burst, roger beep, Morse): the modem's DTMF sender as a single tone (modem-hrc7000.md 8.3).
// hrc7000_fm_idle() at the end of the transmission gives the microphone back
// The DCS turn-off tail, from the modem (modem-hrc7000.md 8.2); the core holds the carrier for it
static bool tx_tail(bool on)
{
	if (!transmitting || mode != RADIO_MODE_FM) {
		return false;
	}
	return hrc7000_tx_tail(&modem, on);
}

static bool tx_tone(uint16_t hz)
{
	if (!transmitting || mode != RADIO_MODE_FM) {
		return false;
	}
	hrc7000_tx_tone(&modem, hz, hrc7000_dtmf_dev(tx_hz, tx_wide));
	return true;
}

// The sidetone: the codec plays the modem's tone, the speaker listens to the codec (speaker_source: not receiving)
static void tx_tone_side(bool on)
{
	if (on && (!transmitting || mode != RADIO_MODE_FM)) {
		return;
	}
	uint32_t s = hrc_irq_save();
	if (on) {
		hrc7000_tx_tone_side(&modem, true);
		amp(AMP_SIDE, true);
	} else {
		amp(AMP_SIDE, false);
		hrc7000_tx_tone_side(&modem, false);
	}
	hrc_irq_restore(s);
}

static bool tx_tone_key(bool down)
{
	if (!transmitting || mode != RADIO_MODE_FM || !modem.tone_on) {
		return false;
	}
	hrc7000_tx_tone_key(&modem, down);
	return true;
}

#if CONFIG_DTMF
// DTMF (radio-features.md 3.7): the same sender with the digit's two tones at the tone deviation
static bool tx_dtmf(char digit)
{
	if (!transmitting || mode != RADIO_MODE_FM) {
		return false;
	}
	return hrc7000_tx_dtmf(&modem, digit, hrc7000_dtmf_dev(tx_hz, tx_wide));
}
#endif

static void status(radio_status_t *st)
{
	uint16_t r67 = fd6818_read(&fd, FD_REG_RSSI);
	uint16_t r65 = fd6818_read(&fd, FD_REG_NOISE);
	uint16_t r0c = fd6818_read(&fd, FD6818_REG_CSS_STATUS);
	last_rssi_raw = fd6818_rssi_raw(r67);
	last_noise_raw = r65 & 0xFFu;
	st->rssi_dbm = fd6818_rssi_dbm(r67);
	st->noise = fd6818_noise_dev(&fd, r65, r0c);	// placed on the core's squelch levels by band (fd6818.h)
#if CONFIG_AM_RX
	(void)fd6818_am_status(&fd, r65, r67, &st->rssi_dbm, &st->noise);	// AM: its own level and squelch value
#endif
	st->carrier = false;
	st->tone_ok = mode != RADIO_MODE_FM || fd6818_tone_found(r0c, fd_tone(rx_tone.type));	// the 0x0C read above
#if CONFIG_SYNTH_LOCK
	st->unlocked = fd.state == FD6818_STATE_RX && (r0c & FD6818_CSS_PLL_LOCK) == 0u;	// idle or TX: says nothing
#endif
}

// The speaker hears one of two sources (PTB15, checked on the radio): 1 = the FD6818's audio output directly (FM
// receive), 0 = the HR_C7000's codec output (beeps, DMR voice). PTB15 = 1 also takes the FD6818's audio off the
// HR_C7000's ADC, so DMR receive finds no sync while it is high. PTB14 is driven as its complement, as on the other
// FD6818 board; during a transmission the TX path owns PTB14 (the microphone route).
//
// While APRS listens the HR_C7000 must hear the FD6818 all the time (its FM receive audio is what the demodulator
// gets, squelch open or not), so PTB15 stays 0 and an open squelch plays FM through the HR_C7000's own FM playback
// (AUDIO_CONTROL b6) and the codec instead
//
// BOARD_FM_AF_GATED: the mute comes before PTB15 turns to the codec, the unmute after it turns to the FD6818
static void speaker_source(void)
{
	dm32_audio_route_t r = dm32_audio_route((dm32_audio_state_t){
		.fm = mode == RADIO_MODE_FM, .transmitting = transmitting, .pcm = pcm_on, .rx_audio = rx_audio,
		.aprs_listen = aprs_listen,
	}, BOARD_PATH_PIN_BY_MODE, BOARD_FM_AF_GATED);
	bool gate = BOARD_FM_AF_GATED && fm_af_ready && !transmitting && fd.bus != NULL;
	if (gate && !r.af_on) {
		fd6818_af_mute(&fd, true);
	}
	hrc_pin_write(PIN_SPK_SOURCE, r.fd6818_spk ? SPK_SOURCE_FD6818 : !SPK_SOURCE_FD6818);
	if (!transmitting) {
		hrc_pin_write(PIN_MIC_PATH, r.path_pin);
	}
	if (gate && r.af_on) {
		fd6818_af_mute(&fd, false);
	}
	if (mode == RADIO_MODE_FM && !transmitting) {
		uint32_t s = hrc_irq_save();	// the AUDIO_CONTROL shadow is shared with the audio task
		hrc7000_audio_bits(&modem, r.fm_play ? C7_AUDIO_FM_PLAY : 0, r.fm_play ? 0 : C7_AUDIO_FM_PLAY);
		hrc_irq_restore(s);
	}
}

#if CONFIG_APRS_AFSK
// APRS listens (hrc_afsk.c): the FD6818's audio stays on the HR_C7000's input, which also plays it to the speaker
static void aprs_listen_route(bool on)
{
	aprs_listen = on;
	rx_gate();	// before the source switch, as in audio()
	uint32_t s = hrc_irq_save();	// dm32_speaker_pcm runs speaker_source from the audio task
	if (rx_audio) {
		amp(AMP_RADIO, false);	// the source changes under an open squelch: no click
	}
#ifdef BOARD_VOLUME_HEADER
	vol_apply();
#endif
	audio(rx_audio);
	hrc_irq_restore(s);
}
#endif

static void amp(uint8_t who, bool on)
{
	uint32_t s = hrc_irq_save();
	amp_users = on ? (uint8_t)(amp_users | who) : (uint8_t)(amp_users & ~who);
	hrc_pin_write(PIN_AMP_EN, amp_users != 0);
	hrc_irq_restore(s);
}

uint8_t dm32_amp_users(void)
{
	return amp_users;
}

// Set-up B's 0x28 receive gate: open while the squelch is open or APRS listens. The APRS demodulator needs the FM
// audio with the squelch closed too, and with Mute APRS audio on the core holds audio() off on the APRS frequency
// (radio_sm.c, aprs_mute_hz). Closed in transmit. Worked out from the state at each change, and again after every FM
// tune: the first FM tune after DMR finds the DMR table's closed word (the FM table doesn't write 0x28), and the tune
// after a transmission finds the gate closed
static void rx_gate(void)
{
	if (rf_b && mode == RADIO_MODE_FM) {
		bool open = !transmitting && (rx_audio || aprs_listen);
		fd6818_write(&fd, FD_REG_RX_GATE, open ? FD_RX_GATE_OPEN : FD_RX_GATE_CLOSED);
	}
}

#ifdef BOARD_VOLUME_HEADER
static void vol_apply(void)
{
	if (fd.bus == NULL || asleep) {
		return;		// wake() and the next tune apply it
	}

	if (mode != RADIO_MODE_FM) {
		return;		// DMR: 0x48 is the level into the HR_C7000's demodulator, the mode table's (DMR voice uses the line out)
	}
	fd6818_write(&fd, 0x48, board_volume_fm(vol_step, aprs_listen));
}

static void volume(uint8_t percent)
{
	unsigned step = (percent * RADIO_VOLUME_MAX + 50u) / 100u;
	if (step > RADIO_VOLUME_MAX) {
		step = RADIO_VOLUME_MAX;
	}
	vol_muted = step == 0;
	vol_step = (uint8_t)step;
	uint8_t code = hrc7000_dac_code(hrc7000_volume_db(step, RADIO_VOLUME_DEFAULT, RADIO_VOLUME_MAX, 12));
	if (fd.bus != NULL) {
		hrc7000_set_dac_gain(&modem, code);
	} else {
		modem.dac_gain = code;	// before init(): its codec set-up writes the kept gain
	}
	vol_apply();
	audio(rx_audio);	// step 0 and back: the amplifier
}

#endif

static void audio(bool on)
{
	rx_audio = on;
	rx_gate();
#ifdef BOARD_VOLUME_HEADER
	on = on && !vol_muted;
#endif
	if (!on) {
		amp(AMP_RADIO, false);	// before the source switch, so the switch doesn't click
	}
	speaker_source();
	if (on) {
		amp(AMP_RADIO, true);
	}
}

// The codec plays the speaker PCM only outside a transmission: the HR_C7000 mixes its ring playback into the TX
// modulator, so a beep during DMR TX (the talk permit tone) put audio on the 4FSK and the bursts it overlapped lost
// their sync (checked on the SDR bench: the voice LC headers sent during the tone didn't decode). In DMR the gate in
// audio_pcm.c holds it off while the engine transmits; armed between bursts, the radio receives and beeps play (the
// talk permit before the first burst). In FM TX the microphone has the modulator
static void ring_play(void)
{
	bool on = (pcm_on && !(transmitting && mode != RADIO_MODE_DMR)) || afsk_tx;
	hrc_audio_pcm_ring(&modem, on);
}

// Speaker PCM (a beep, DMR voice): the codec plays the CPU's samples from the prompt FIFO, the speaker listens to the
// codec, and the amplifier stays on for it whatever the squelch does. The modem's own FM playback is not used
static void speaker_pcm(bool on)
{
	uint32_t s = hrc_irq_save();	// the AUDIO_CONTROL shadow is shared with the audio task
	if (on != pcm_on) {
		pcm_on = on;
		hrc7000_audio_bits(&modem, 0, on ? C7_AUDIO_FM_PLAY : 0);
		ring_play();
		// Off: the amplifier first, so the FD6818's squelched noise doesn't come through as the source switches back
		if (!on) {
			amp(AMP_PCM, false);
		}
		speaker_source();
		if (on) {
			amp(AMP_PCM, true);
		}
	}
	hrc_irq_restore(s);
}

#if CONFIG_APRS_AFSK
// APRS AFSK (hrc_afsk.c): during an FM transmission the prompt FIFO's audio goes to the modulator (the path that put
// beeps on DMR bursts, modem-hrc7000.md 8.4). In FM TX the microphone takes the analog FM path (0x2E = 1), which
// muting the codec's microphone doesn't reach, so the voice rode on the tones (#828). While the tones play the
// microphone goes to the DMR path (0x2E = 0) as well, where the codec mute holds it. The FD6818's own audio input
// stays on: the tones reach the modulator through it. False when the radio isn't transmitting FM
static bool afsk_tx_route(bool on)
{
	if (on && (!transmitting || mode != RADIO_MODE_FM)) {
		return false;
	}
	afsk_tx = on;
	hrc7000_codec_mute(&modem, on, false);
	if (!BOARD_PATH_PIN_BY_MODE) {
		hrc_pin_write(PIN_MIC_PATH, !on);
	}
	ring_play();
	return true;
}
#endif

#if CONFIG_BCAST_FM
// The broadcast receiver's audio (hrc_bcast.h audio_path) needs the amplifier. The core mutes the channel's audio
// while it plays, so the speaker source stays on the codec, which is silent then
void dm32_bcast_audio(bool on)
{
	amp(AMP_BCAST, on);
}
#endif

char dm32_rf_setup(void)
{
	return rf_unlocked ? '-' : rf_b ? 'B' : 'A';
}

void dm32_radio_diag(dm32_radio_diag_t *d)
{
	d->rssi_raw = last_rssi_raw;
	d->noise_raw = last_noise_raw;
	d->fm_noise = hrc7000_fm_noise(&modem);
	d->fd_writes = fd_bus.bus.writes;
	d->rf_setup = rf_unlocked ? '-' : rf_b ? 'B' : 'A';
}

// Receiver battery saving (FM receive only, the radio's own sequence: hardware-dm32.md 8.8): FD6818 idle with its
// low-power 0x37 word and the LNA supply off; waking retunes with rx(). The HR_C7000 keeps its clocks
static void rx_sleep(bool sleep)
{
	if (mode != RADIO_MODE_FM || transmitting || !have_rx || sleep == asleep) {
		return;
	}
	if (sleep) {
		fd6818_rx_sleep(&fd, true, FD6818_MODE_FM);
		lna(rx_hz, false);
		asleep = true;
	} else {
		retune(false);
	}
}

// The debug link's CHIP_REG (board.chip_reg, hardware-dm32.md 8.1): chip 0 is the FD6818
bool dm32_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	return fd6818_chip_reg(&fd, chip, page, reg, val, write);
}

// Digital gain on the mic PCM before the AMBE+2 encoder (hal_radio_t.mic_pcm_db, with the core's limiter). Measured
// off air: speech from this radio's AMBE+2 encoder decoded at -31 dBFS (rms of the loudest 30 % of 100 ms blocks)
// against -18 dBFS for another maker's handheld decoded the same way, while the encoder itself reaches full scale (a
// speech clip on DMR). 12 dB brings normal speech to about that radio's level. Digital rather than the codec's
// analogue gain (GCR_ADCL, 11 dB): that register also feeds the VOX meter and every other use of the mic ADC, and a
// 16-bit PCM at -31 dBFS still has 60 dB and more over its quantization, so the analogue gain buys nothing audible
#define MIC_PCM_DB		12

const hal_radio_t dm32_radio = {
	.mic_pcm_db = MIC_PCM_DB,
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
	.dmr_tx_end = hrc_dmr_tx_end,
	.tx_tone = tx_tone,
	.tx_tail = tx_tail,
	.tx_tone_key = tx_tone_key,
	.tx_tone_side = tx_tone_side,
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
	.rx_sleep = rx_sleep,
#if CONFIG_AM_RX
	.rx_am = rx_am,
#endif
	.status = status,
	.audio = audio,
#ifdef BOARD_VOLUME_HEADER
	.volume = volume,
	.volume_pcm = true,	// the line out gain scales DMR voice and beeps
#endif
#if CONFIG_REF_TRIM
	.ref_trim = ref_trim,
#endif
	.tx_drive_level = drive_level,
	.tx_drive = drive_set,
	.tx_drive_top = tx_drive_top,
	.tx_drive_now = tx_drive_now,
};

// The shared PTT line's gate trusts no new press while this is set (drivers/input/sharedptt)
bool dm32_radio_transmitting(void)
{
	return transmitting;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 radio, FM and DMR receive, FM transmit in a TX=y image: the AT1846S (drivers/rf/at1846s) on its own bus, PA8/PC9 at 0x2E with PE6 low
// (hardware-dm1702.md 15, i2c_dm1702.c), the HR_C6000 on its SPI (c6000_dm1702.c, 15.11), the receive path's band
// enables and the speaker (15.10, 15.12; pins.h). The FM receive state is the stock firmware's (15.12):
//
// - Receive: tuned with the driver's tables, then the band's receive path on (PA2 UHF, PA5 VHF, the other off).
// - Audio: from the AT1846S's own output, not through the HR_C6000 (15.12: the stock firmware keeps the chip's FM audio
//   feed-through 0x36 off in receive). This board's AT1846S audio registers go over the driver's FM table, which
//   leaves filtering and de-emphasis to a modem chip (fm_audio): 0x58, 0x3A with its receive audio field (bits 14-12)
//   at 100, and the RX volume 0x44 in the stock firmware's 16 steps. The HR_C6000 runs the shared driver's power-on init
//   and FM receive set-up, then the stock FM receive values (c6000_fm_rx).
// - Squelch (the core's audio()), in the stock order: open clears the codec inputs (HR_C6000 0xE0), unmutes the
//   AT1846S (0x30 bit 7) and switches the amplifier on (power, 20 ms, unmute); close does the reverse (mute, 10 ms,
//   power off). The AT1846S's 0x7A is set as the stock firmware does at carrier detect and cleared at carrier loss.
// - Transmit (FM): only in an image built with TX=y (board.mk); the default image refuses it, keeps every band receive
//   only (board.c) and never touches the transmit lines (PC4, PC5, PC6, PA4; pins.h). With TX=y the key-up and key-down
//   follow the stock firmware's order (15.14), the PA drive (PA4, DAC1) from the radio's own factory calibration
//   (cal_dm1702.c), read from the stock codeplug's block 0x02 at start-up and never written. No calibration, an erased
//   or implausible one, or a drive above the build's cap: no transmission at all (the stock firmware checks nothing and
//   would key an erased block at full drive). High power with TX_HIGH=y (the default image). CTCSS and DCS on transmit.
// - Beeps: PCM over I2S into the HR_C6000's codec (audio_dm1702.c), its line out to the amplifier.
// - DMR (15.16): set_mode(DMR) puts the AT1846S in the driver's DMR table and the HR_C6000 in the shared
//   driver's DMR set-up with the calibrated modulation pair unscaled, then the stock firmware's 0x34 = 0xA0 and PE15 low
//   (the FM route off), and starts the shared slot engine (platform/stm32f4/hrc/dmr_glue.c) on PC0-PC2. DMR receives on
//   the channel frequency (no offset, 15.16). Transmit is keyed burst by burst (DMR transmit, below); a build without
//   TX refuses every burst. The same keying serves the air interface (P25, NXDN) in the chip's physical layer mode.
// - RSSI: the chip's reading through the conversion measured on another AT1846S radio (hardware-dm1701.md 5.9),
//   uncalibrated here.
#include "dm1702.h"
#include "pins.h"
#include "platform.h"
#include "hal_radio.h"
#include "hal_time.h"
#include "rf/at1846s/at1846s.h"
#include "modem/hrc6000/hrc6000.h"
#include "modem/hrc_common/hrc6000_dmr.h"
#include "hrc/dmr_glue.h"
#include "hrc/i2s_pcm.h"
#if CONFIG_DTMF
#include "hal_dtmf.h"
#endif
#include "cal_dm1702.h"
#if CONFIG_APRS_AFSK
#include "hrc_afsk/hrc_afsk.h"
#endif
#if CONFIG_AIR
#include "modem/hrc_common/hrc6000_air.h"
#endif
#include "radio/ref_trim.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#define VHF_MIN_HZ	136000000u
#define VHF_MAX_HZ	174000000u
#define UHF_MIN_HZ	400000000u
#define UHF_MAX_HZ	470000000u

// The amplifier's switching waits (15.10)
#define AMP_ON_WAIT_MS	20u
#define AMP_OFF_WAIT_MS	10u

// The HR_C6000's microphone gain in its own steps, the shared driver's usual value (nothing transmits here)
#define DMR_MIC_GAIN	7u

// AT1846S FM receive audio (15.10, 15.12)
#define REG_CTRL		0x30u
#define CTRL_MUTE		0x0080u	// set while the squelch is closed
#define REG_FILTERS		0x58u
#define FILTERS_FM		0x8400u	// the AT1846S's own audio filters and de-emphasis
#define FILTERS_FM_TONE		0x8401u	// the same with a receive sub-audio tone
#define REG_RX_AUDIO		0x3Au
#define RX_AUDIO_TONE_BITS	0x001Fu	// the receive tone detection, the driver's (at1846s_set_rx_tone)
#define RX_AUDIO_FM		0x40E0u	// bits 14-12 = 100 (receive audio out), 7-5 set
#define RX_AUDIO_WIDE		0x0400u	// 25 kHz
#define REG_VOLUME		0x44u
#define VOLUME_BASE		0x0A00u
#define REG_7A			0x7Au	// set at carrier detect, bit 15 cleared at carrier loss (15.12)
#define R7A_OPEN		0x8018u

// HR_C6000 codec control 0xE0 (15.12): 0x8B at init; bit 6 (LINEIN1) set while the squelch is closed, bits 6, 5, 2, 1
// (the inputs) cleared while open; bit 3 (LINEOUT2) on while the volume is above 0
#define E0_BASE			0x8Bu
#define E0_LINEIN1		0x40u
#define E0_INPUTS		0x66u
#define E0_LINEOUT2		0x08u

#define C6000_34_DMR		0xA0u	// HR_C6000 0x34 on a DMR channel (15.16; FM: 0x20, 0x30 at 25 kHz)

// Transmit (15.14). The build's switches (board.mk): DM1702_TX keys at all, DM1702_TX_HIGH allows the high power level
#ifndef DM1702_TX
#define DM1702_TX		0
#endif
#ifndef DM1702_TX_HIGH
#define DM1702_TX_HIGH		0
#endif
// The highest PA drive (DAC1, 0-255) this build keys with: well above the calibrated levels of its power level, far
// below full scale, so a calibration value that slipped past the checks can't run the PA flat out
#define TX_DAC_CAP		(DM1702_TX_HIGH ? 160u : 64u)
#define RX_AUDIO_FIELD		0x7000u	// 0x3A bits 14-12: 000 in transmit (15.14)
#define REG_SUB_FREQ		0x4Au	// TX sub-audio (15.14)
#define REG_SUB_SEL		0x4Eu
#define REG_SUB_DEV		0x59u	// voice deviation field 0x40 (bits 15-6), sub-audio deviation bits 5-0
#define SUB_NONE_FREQ		0x157Cu
#define SUB_NONE_SEL		0x26C2u
#define SUB_CTCSS_SEL1		0x20C2u
#define SUB_CTCSS_SEL2		0x26C2u
#define SUB_DCS_SEL1		0x2082u	// 0x4E for DCS, then the driver's value (0x2482 normal, 0x2582 inverted; 15.14)
#define SUB_DEV_BASE		0x1000u
#define REG_TX_CAL		0x11u	// 0x3C17 | the TX calibration value << 5
#define TX_CAL_BASE		0x3C17u
#define FILTERS_TX		0x800Du
#define CTRL_BASE_NARROW	0x4006u
#define CTRL_BASE_WIDE		0x7006u
#define CTRL_TX			0x0040u
#define TX_OFF_WAIT_MS		30u	// PC4 low, then PC5 (15.14)
#define E0_TX			0xC9u	// MCU control, LINEIN1 (the microphone), LINEOUT2, I2S slave: 0x8B with the inputs
					// cleared and LINEIN1 set (15.14)
// FM transmit tones from the AT1846S's tone generator, as the stock firmware's start tone (15.14) and its keyed
// sidetone routines (15.12): tone 1 (0x35) and tone 2 (0x36) in 0.1 Hz, single tone mode on in 0x79 bits 15-14, the
// TX voice select (0x3A bits 14-12) on tone 1 or both, the HR_C6000's FM transmit path (0x60, the microphone) closed.
// Sidetone: the AT1846S loops the tone back (0x57 bit 0) and the HR_C6000 passes FM receive voice to its codec (0x36)
#define REG_TONE1		0x35u
#define REG_TONE2		0x36u
#define REG_TONE_MODE		0x79u
#define TONE_SINGLE		0xC000u
#define REG_LOOPBACK		0x57u
#define LOOPBACK_ON		0x0001u
#define VOICE_TONE1		0x1000u	// 0x3A bits 14-12 = 001
#define VOICE_TONE12		0x3000u	// 011
#define C6000_60_FM_TX		0x80u	// HR_C6000 0x60: the FM transmit path from the codec open
// The tone's deviation, 0x59 bits 15-6: the stock 0x40 gave 3.27 kHz peak (SDR, 1750 Hz), right for 25 kHz, too much
// for 12.5 kHz, where 0x30 gives about 2.45 kHz
#define TONE_DEV_WIDE		0x40u
#define TONE_DEV_NARROW		0x30u
// The ramp's shape: 40 steps rising from 1 to 248, an S-curve (15.14 gives its form, not the table). High power takes
// all of them about 3 us apart, low power the last 25 about 15 us apart
#if DM1702_TX
static const uint8_t ramp_shape[40] = {
	1, 1, 3, 5, 7, 11, 15, 20, 26, 32, 39, 46, 54, 63, 72, 81, 90, 100, 110, 120,
	129, 139, 149, 159, 168, 177, 186, 195, 203, 210, 217, 223, 229, 234, 238, 242, 244, 246, 248, 248,
};
#endif

// The stock firmware's RX volume steps 0-15 (15.10)
static const uint8_t volume_steps[16] = {
	0x00, 0x2B, 0x3D, 0x4E, 0x5E, 0x6E, 0x9D, 0xBD, 0xBE, 0xBF, 0xDE, 0xFC, 0xDF, 0xFD, 0xEF, 0xFF,
};

static bool rf_write(void *ctx, uint8_t reg, uint16_t val)
{
	(void)ctx;
	return dm1702_rf_write(reg, val);
}

static bool rf_read(void *ctx, uint8_t reg, uint16_t *val)
{
	(void)ctx;
	return dm1702_rf_read(reg, val);
}

static const at1846s_bus_t rf_bus = { .write = rf_write, .read = rf_read, .delay_ms = hal_delay_ms, .ctx = NULL };

static struct {
	at1846s_t rf;
	hrc_t modem;
	at1846s_tone_t rx_tone;
	bool rx_uhf;
	bool wide;		// the last rx() was 25 kHz
	bool ready;		// the chip answered its ID at init
	bool open;		// the core's audio(on): the squelch is open
	bool pcm;		// PCM (beeps) is playing through the HR_C6000's codec (audio_dm1702.c)
	uint8_t level;		// the volume the core passed
	bool dmr;		// set_mode(DMR): the chips in DMR and the slot engine running
	bool tx_on;		// keyed (tx() until tx_off())
	bool tx_wide;		// the FM transmission's channel is 25 kHz
	uint16_t tone_hz;	// an FM transmit tone runs (tx_tone, tx_dtmf): its tone 1, else 0
	uint16_t tone_voice;	// its TX voice select (VOICE_TONE1 / VOICE_TONE12)
	uint16_t saved_79;	// AT1846S 0x79 before the tone
	uint16_t saved_59;	// ... and 0x59 (its deviation)
	bool side;		// the tone's sidetone is on (tx_tone_side): the amplifier stays on in transmit
	bool aprs_rx;		// APRS receive runs: the chips in the DMR set-up on the core's FM channel (afsk_rx_start)
	bool rx_valid;		// the last rx() settings, for tx_off()
	bool asleep;		// rx_sleep: the AT1846S idle and the receive path off until the next rx()
	uint32_t rx_hz;
	uint32_t rx_tune_hz;	// what the AT1846S is tuned to for rx_hz: moved by the Freq trim (tune_hz)
	radio_bw_t rx_bw;
	subtone_t rx_sub;
	uint16_t rx_cal11;	// AT1846S 0x11 in receive, restored at key-down
	uint16_t boot_cal11;	// ... as the chip had it after init: what DMR receive gets back (no driver table has it)
	bool cal_ok;
	dm1702_cal_t cal;
	radio_status_t last_status;	// what status() gives while DMR transmits
	dm1702_rf_diag_t diag;
} r;

static void count(bool ok)
{
	if (!ok) {
		r.diag.errors++;
	}
}

static at1846s_tone_t rf_tone(const subtone_t *t, uint16_t *value)
{
	*value = 0;
	if (t == NULL || t->value == 0) {
		return AT1846S_TONE_NONE;
	}
	*value = t->value;
	switch (t->type) {
	case TONE_CTCSS: return AT1846S_TONE_CTCSS;
	case TONE_DCS: return AT1846S_TONE_DCS;
	case TONE_DCS_INV: return AT1846S_TONE_DCS_INV;
	default: return AT1846S_TONE_NONE;
	}
}

// 0..100 % onto the 16 steps: 0 only at the bottom, 15 at the top
static uint8_t volume_step(uint8_t percent)
{
	if (percent == 0) {
		return 0;
	}
	uint32_t step = ((uint32_t)percent * 15u + 99u) / 100u;
	return (uint8_t)(step > 15u ? 15u : step);
}

// This board's AT1846S FM audio registers over the driver's FM table (cached: unchanged values aren't written again)
static void fm_audio(void)
{
	count(at1846s_write(&r.rf, 0, REG_FILTERS, r.rx_tone == AT1846S_TONE_NONE ? FILTERS_FM : FILTERS_FM_TONE));
	count(at1846s_modify(&r.rf, 0, REG_RX_AUDIO, RX_AUDIO_TONE_BITS,
			     (uint16_t)(RX_AUDIO_FM | (r.wide ? RX_AUDIO_WIDE : 0u))));
	count(at1846s_write(&r.rf, 0, REG_VOLUME, (uint16_t)(VOLUME_BASE | volume_steps[volume_step(r.level)])));
}

// The HR_C6000's PCM gain (0x37) from the volume: -31 dB at the bottom of the knob, 0 dB at about 70 %, +12 dB at the
// top, the core's beeps and DMR voice both (hal_radio_t.volume_pcm). This board's FM audio doesn't pass through the
// chip (15.12), so it scales nothing else. The stock firmware leaves 0x37 at 0x00 in FM (15.12), the chip's own
// level, which the knob doesn't move: DMR talkers played from quiet to too loud with it (bench). The top stops at
// +12 dB, not the chip's +31: loud talkers were already loud at 0x00. At 0 the amplifier is off (amp_apply)
#define PCM_DB_MIN	(-31)
#define PCM_DB_MAX	12
static void c6000_gain(void)
{
	int db = r.level == 0 ? 0 : PCM_DB_MIN + (int)r.level * (PCM_DB_MAX - PCM_DB_MIN) / 100;
	count(hrc6000_set_rx_gain(&r.modem, (int8_t)db));
#if CONFIG_DMR
	stm32_i2s_pcm_fifo_gain_db((int8_t)db);	// the same level while the FM copy plays through the prompt FIFO
#endif
}

// The HR_C6000's codec control for the squelch state and the volume
static void c6000_e0(void)
{
	uint8_t e0 = r.open ? (uint8_t)(E0_BASE & ~E0_INPUTS) : (uint8_t)((E0_BASE & ~E0_INPUTS) | E0_LINEIN1);
	if (r.level == 0) {
		e0 &= (uint8_t)~E0_LINEOUT2;
	}
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0xE0, e0));
}

// The stock firmware's HR_C6000 state in FM receive (15.12), over the shared driver's FM receive set-up, with one
// change: 0x10 without its FM bit (7). In FM mode the codec's line out carries only the chip's own FM receive audio,
// so the core's beeps (PCM over I2S) played silent (bench: pops, no tone); the stock firmware's tones take another
// path (15.13). This radio's FM audio doesn't pass through the chip (15.12), so the bit only cost the beeps. 0x6A is
// the stock init value (15.12) and was checked on the radio: beeps sound with it
static void c6000_fm_rx(void)
{
	static const uint8_t rows[][2] = {
		{ 0x10, 0x6A }, { 0x11, 0x80 }, { 0x81, 0x7D }, { 0x60, 0x00 }, { 0x36, 0x00 },
		{ 0x25, 0x0E }, { 0x26, 0x7D }, { 0x27, 0x40 }, { 0x28, 0x7D }, { 0x06, 0x21 }, { 0xE1, 0x0F },
		{ 0xE2, 0x06 }, { 0xE3, 0x52 }, { 0xE4, 0x08 }, { 0xE5, 0x1A },
		// Its I2S to the MCU (15.13): the chip drives CK and WS, running while 0x36 bit 7 is clear
		{ 0x2F, 0x0B }, { 0x30, 0x00 }, { 0x31, 0x17 }, { 0x32, 0x02 }, { 0x33, 0xFF },
	};
	for (uint32_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		count(hrc_write(&r.modem, HRC_PAGE_SYS, rows[i][0], rows[i][1]));
	}
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x34, r.wide ? 0x30u : 0x20u));
	c6000_gain();
	c6000_e0();
}

static void rx_path(bool vhf, bool uhf)
{
	PIN_WRITE(PIN_RX_VHF, vhf);
	PIN_WRITE(PIN_RX_UHF, uhf);
}

static void amp(bool on)
{
	if (on) {
		PIN_WRITE(PIN_AMP_POWER, true);
		hal_delay_ms(AMP_ON_WAIT_MS);
		PIN_WRITE(PIN_AMP_MUTE, false);
	} else {
		PIN_WRITE(PIN_AMP_MUTE, true);
		hal_delay_ms(AMP_OFF_WAIT_MS);
		PIN_WRITE(PIN_AMP_POWER, false);
	}
	r.diag.amp = on;
}

// The speaker serves two requests: the FM squelch (audio(), the radio task) and PCM through the HR_C6000's codec
// (dm1702_speaker_pcm(), the audio task). The amplifier is on for either while the volume is above 0; the lock keeps
// the two tasks' register and pin writes from interleaving
static SemaphoreHandle_t speaker_lock;

static void speaker_take(void)
{
	if (speaker_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTake(speaker_lock, portMAX_DELAY);
	}
}

static void speaker_give(void)
{
	if (speaker_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGive(speaker_lock);
	}
}

static void amp_apply(void)
{
	// No sidetone in plain FM transmit (15.14); a transmit tone's sidetone keeps it on (15.12). In DMR the PCM route
	// decides alone: tx() arms the keying when PTT goes down, but the stack holds the first burst while the talk permit
	// plays (CAP_BEEP_NOT_ON_AIR), and that tone must be heard; on air the core keeps beeps off the route
	bool pcm = r.pcm && (!r.tx_on || r.dmr);
	bool want = (((r.open && !r.aprs_rx) && !r.tx_on) || pcm || r.side) && r.level > 0;
	if (want != r.diag.amp) {
		amp(want);
	}
}

// The squelch state onto the chips and the amplifier, in the stock order (15.12)
static void squelch_apply(void)
{
	if (!r.ready) {
		return;
	}
	if (r.dmr) {
		amp_apply();	// the AT1846S stays unmuted and the codec as the DMR set-up left it (c6000_dmr)
		return;
	}
	if (r.open) {
		uint16_t v = 0;
		if (at1846s_read(&r.rf, 0, REG_7A, &v)) {
			count(at1846s_write(&r.rf, 0, REG_7A, (uint16_t)((v & 0xFF00u) | R7A_OPEN)));
		}
		c6000_e0();
		count(at1846s_modify(&r.rf, 0, REG_CTRL, (uint16_t)~CTRL_MUTE, 0));
		amp_apply();
	} else {
		c6000_e0();
		count(at1846s_modify(&r.rf, 0, REG_CTRL, (uint16_t)~CTRL_MUTE, CTRL_MUTE));
		amp_apply();
		count(at1846s_modify(&r.rf, 0, REG_7A, 0x7FFFu, 0));
	}
}

// hal_audio_t.speaker_pcm (audio_dm1702.c): the codec's line out carries PCM while on. The chip set-up already routes
// its DAC there (0xE2 bit 1) and keeps the line out on while the volume is above 0 (0xE0 bit 3)
void dm1702_speaker_pcm(bool on)
{
	speaker_take();
	if (on != r.pcm) {
		r.pcm = on;
		amp_apply();
	}
	speaker_give();
}

#if DM1702_TX
// The transmit lines idle (15.14): PC4, PC5, PC6 low; PA4 the DAC's channel 1, buffer on, at 0 (the stock set-up)
static void tx_lines_init(void)
{
	stm32_pin_out(PIN_PORT(PIN_TX_SWITCH), PIN_MASK(PIN_TX_SWITCH), false, false);
	stm32_pin_out(PIN_PORT(PIN_TX_ENABLE), PIN_MASK(PIN_TX_ENABLE), false, false);
	stm32_pin_out(PIN_PORT(PIN_TX_UHF), PIN_MASK(PIN_TX_UHF), false, false);
	stm32_pin_analog(PIN_PORT(PIN_PA_DRIVE), PIN_MASK(PIN_PA_DRIVE));
	RCC->APB1ENR |= RCC_APB1ENR_DACEN;
	(void)RCC->APB1ENR;
	DAC->DHR8R1 = 0;
	DAC->CR = DAC_CR_EN1;	// no trigger: a write reaches the output on the next APB1 clock
}

static void pa_drive(uint8_t v)
{
	DAC->DHR8R1 = v;
	r.diag.tx_dac = v;
}

// PA4 up to target in the stock ramp (15.14). A busy wait: safe in the burst switch's interrupt
static void pa_ramp_up(uint8_t target, bool high)
{
	uint32_t first = high ? 0u : 15u, wait_us = high ? 3u : 15u;
	for (uint32_t i = first; i < sizeof(ramp_shape); i++) {
		pa_drive((uint8_t)(((uint32_t)ramp_shape[i] * target + 124u) / 248u));
		hal_delay_us(wait_us);
	}
	pa_drive(target);
}

// The HR_C6000's transmit calibration for a frequency (15.14, 15.16): deviation 0x35, modulation 0x45 / 0x46 (mod),
// bias 0x47 / 0x48, the reference offset 0x02 / 0x04
static void c6000_tx_cal(int band, uint32_t hz, uint8_t mod)
{
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x35, dm1702_cal_dev(&r.cal, band, hz)));
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x45, mod));
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x46, mod));
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x47, (uint8_t)r.cal.bias));
	uint8_t v48 = 0;
	if (hrc_read(&r.modem, HRC_PAGE_SYS, 0x48, &v48)) {
		count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x48, (uint8_t)((v48 & 0xFCu) | (r.cal.bias >> 8))));
	}
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x02, r.cal.offset));
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x04, r.cal.offset));
}
#endif

// The factory calibration: the stock codeplug's block 0x02, the 4 KB sector of the codeplug area whose last byte is its
// ID (11.1, 11.2), read and never written. Any doubt leaves cal_ok false, and nothing transmits
#define CODEPLUG_START		0x001000u
#define CODEPLUG_END		0x0C9000u
static void cal_load(void)
{
	static uint8_t blk[DM1702_CAL_SIZE];
	const char *why = "no block 0x02";
	r.cal_ok = false;
	for (uint32_t a = CODEPLUG_START; a < CODEPLUG_END && board.flash != NULL; a += DM1702_CAL_SIZE) {
		uint8_t id = 0;
		if (!board.flash->read(a + DM1702_CAL_SIZE - 1u, &id, 1) || id != DM1702_CAL_ID) {
			continue;
		}
		r.diag.cal_addr = a;
		why = "read failed";
		if (board.flash->read(a, blk, sizeof blk)) {
			r.cal_ok = dm1702_cal_parse(blk, &r.cal, &why);
		}
		break;
	}
	r.diag.cal_why = r.cal_ok ? NULL : why;
}

#if DM1702_TX && CONFIG_DMR
// DMR transmit (15.16), keyed burst by burst from the modem's RF transmit interrupt (PC2) as the stock firmware does,
// with the AT1846S retuned once per transmission instead of around every burst: the glue's one-synthesizer hooks
// (stm32_hrc_dmr_board_t.tx_prepare, tx_done). Between our bursts the receiver stays off on the TX frequency, so the
// transmission doesn't listen (listen_split false).
//
// - tx() arms (task): the calibration's drive, the HR_C6000's transmit calibration, the AT1846S's receive values kept.
// - tx_prepare (the timeslot interrupt for an aligned start, else under the modem lock): the receive paths off, the
//   AT1846S idle on the TX frequency with its transmit values (0x05, 0x11, 0x58).
// - A burst (dmr_rf_switch, then TIM7): 600 us after PC2 the AT1846S to TX (0x30 bit 6) and PC4, 400 us later the band
//   (PC6) and PC5 and the PA4 ramp; the stock hold after PC2 the ramp down, PC4 and PC5 low, the AT1846S idle again.
//   An unarmed PC2 keys nothing (15.16 hazards: the stock handler keys on any edge).
// - An air interface transmission (P25, NXDN; stm32_hrc_dmr_tx_continuous) keys once the same way and holds the PA,
//   with no drop timer, until the switch back to receive at its end (modem-hrc6000.md 10.3).
// - tx_done (task, under the lock): the AT1846S back on the receive frequency, the receive path on; tx_end (task)
//   rewrites everything from the driver's side (tx_off).
// The AT1846S writes from the interrupts go round the driver (dm1702_rf_isr_write) and are skipped, the burst not
// keyed, while a task-level frame holds the bus; nothing reads the chip while DMR transmits (status())
#define DMR_KEY_RF_US		600u	// PC2 to the AT1846S's TX switch and PC4 (15.16)
#define DMR_KEY_PA_US		400u	// then to PC5, PC6 and the ramp
// The PA held from PC2 to the drop, as the stock firmware's TIM3 (15.16): 32.5 ms at low power, 32 ms at high. A drop
// 30.1 ms after PC2 (the end of the burst on another HR_C6000 board) gave a carrier a hotspot didn't decode (bench)
#define DMR_PA_HOLD_LOW_US	32500u
#define DMR_PA_HOLD_HIGH_US	32000u
#define DMR_RAMP_DOWN_STEPS	20u	// 15.16
#define DMR_RAMP_DOWN_US	10u

enum { BURST_IDLE, BURST_RF, BURST_PA, BURST_DROP, BURST_HELD };

static struct {
	volatile bool armed;		// tx() in DMR, until tx_off()
	volatile bool prepared;		// the AT1846S idle on the TX frequency, the receive paths off
	volatile uint8_t stage;		// TIM7's next step (BURST_*)
	uint8_t drive;
	bool uhf;
	uint16_t hold_us;		// PC2 to the drop
	uint32_t tx_word, rx_word;
	uint16_t tx11, rx05, rx11, rx58, rx30;
	volatile uint32_t keyed, skipped, unarmed;
} d;

static bool isr_w(uint8_t reg, uint16_t val)
{
	return dm1702_rf_isr_write(reg, val);
}

static void burst_timer_init(void)
{
	RCC->APB1ENR |= RCC_APB1ENR_TIM7EN;
	(void)RCC->APB1ENR;
	TIM7->CR1 = 0;
	TIM7->PSC = (uint16_t)(2u * HAL_RCC_GetPCLK1Freq() / 1000000u - 1u);	// 1 MHz
	TIM7->ARR = 0xFFFFu;
	TIM7->EGR = TIM_EGR_UG;
	TIM7->SR = 0;
	TIM7->DIER = TIM_DIER_UIE;
	HAL_NVIC_SetPriority(TIM7_IRQn, 5, 0);	// the modem interrupts' level: neither preempts the other
	HAL_NVIC_EnableIRQ(TIM7_IRQn);
}

static void burst_timer_stop(void)
{
	TIM7->CR1 = 0;
	TIM7->SR = 0;
	d.stage = BURST_IDLE;
}

// The PA down, the AT1846S's transmitter off (interrupt context, or with the modem interrupts masked)
static void burst_drop(bool ramp)
{
	burst_timer_stop();
	uint8_t from = r.diag.tx_dac;
	for (uint32_t i = DMR_RAMP_DOWN_STEPS; ramp && from != 0u && i-- > 0u;) {
		pa_drive((uint8_t)((uint32_t)from * i / DMR_RAMP_DOWN_STEPS));
		hal_delay_us(DMR_RAMP_DOWN_US);
	}
	pa_drive(0);
	PIN_WRITE(PIN_TX_SWITCH, false);
	PIN_WRITE(PIN_TX_ENABLE, false);
	PIN_WRITE(PIN_TX_UHF, false);
	if (d.prepared && !isr_w(REG_CTRL, CTRL_BASE_NARROW)) {
		d.skipped++;
		d.prepared = false;	// the next burst sets the AT1846S up again
	}
}

// stm32_hrc_dmr_board_t.tx_prepare: the AT1846S idle on the TX frequency with its transmit values
static void dmr_prepare(void)
{
	if (!d.armed) {
		return;
	}
	rx_path(false, false);
	d.prepared = isr_w(REG_CTRL, CTRL_BASE_NARROW) && isr_w(0x05, 0x8763u) &&
		     isr_w(0x29, (uint16_t)((d.tx_word >> 16) & 0x3FFFu)) && isr_w(0x2A, (uint16_t)(d.tx_word & 0xFFFFu)) &&
		     isr_w(REG_TX_CAL, d.tx11) && isr_w(REG_FILTERS, FILTERS_TX);
	if (!d.prepared) {
		d.skipped++;
	}
}

// The slot engine's burst switch (stm32_hrc_dmr_board_t.rf_switch, interrupt context). tx: start the burst's key-up
// (TIM7). Else (the timeslot interrupt after the burst) the PA off unless the timer's drop is still to come: the stock
// hold runs past that interrupt. A held air interface key-up ramps down. The receiver comes back at the transmission's
// end (tx_done)
static bool dmr_rf_switch(bool tx)
{
	if (!tx) {
		if (d.stage != BURST_DROP && (d.stage != BURST_IDLE || r.diag.tx_dac != 0u)) {
			burst_drop(d.stage == BURST_HELD);
		}
		return true;
	}
	if (!d.armed) {
		d.unarmed++;
		return false;
	}
	if (!d.prepared) {
		dmr_prepare();
		if (!d.prepared) {
			return false;
		}
	}
	TIM7->CR1 = 0;
	TIM7->CNT = 0;
	TIM7->ARR = DMR_KEY_RF_US - 1u;
	TIM7->SR = 0;
	d.stage = BURST_RF;
	TIM7->CR1 = TIM_CR1_CEN;
	return true;
}

// The burst's steps, timed from PC2. Each update restarts the count, so the next step's wait is set from there
void TIM7_IRQHandler(void)
{
	TIM7->SR = 0;
	switch (d.stage) {
	case BURST_RF:
		if (!d.armed || !isr_w(REG_CTRL, CTRL_BASE_NARROW | CTRL_TX)) {
			d.skipped++;
			if (d.armed && stm32_hrc_dmr_tx_continuous()) {
				return;		// the provider keys once per transmission: try again a step later
			}
			burst_drop(false);
			return;
		}
		PIN_WRITE(PIN_TX_SWITCH, true);
		TIM7->ARR = DMR_KEY_PA_US - 1u;
		d.stage = BURST_PA;
		return;
	case BURST_PA:
		if (!d.armed) {
			burst_drop(false);
			return;
		}
		if (stm32_hrc_dmr_tx_continuous()) {
			TIM7->CR1 = 0;		// held until the switch back to receive
			TIM7->SR = 0;
			d.stage = BURST_HELD;
		} else {
			TIM7->ARR = (uint32_t)d.hold_us - DMR_KEY_RF_US - DMR_KEY_PA_US - 1u;	// set first: the ramp takes 0.4 ms
			d.stage = BURST_DROP;
		}
		PIN_WRITE(PIN_TX_UHF, d.uhf);
		PIN_WRITE(PIN_TX_ENABLE, true);
		pa_ramp_up(d.drive, false);
		d.keyed++;
		return;
	case BURST_DROP:
		burst_drop(true);
		return;
	default:
		burst_timer_stop();
		return;
	}
}

// stm32_hrc_dmr_board_t.tx_done (task, under the modem lock): the AT1846S back on the receive frequency
static bool dmr_tx_done(void)
{
	burst_drop(false);
	d.prepared = false;
	bool ok = isr_w(REG_CTRL, CTRL_BASE_NARROW) && isr_w(0x29, (uint16_t)((d.rx_word >> 16) & 0x3FFFu)) &&
		  isr_w(0x2A, (uint16_t)(d.rx_word & 0xFFFFu)) && isr_w(0x05, d.rx05) && isr_w(REG_TX_CAL, d.rx11) &&
		  isr_w(REG_FILTERS, d.rx58) && isr_w(REG_CTRL, d.rx30);
	if (ok) {
		rx_path(!r.rx_uhf, r.rx_uhf);
	}
	return ok;
}

static void dmr_counters(uint32_t *skipped, uint32_t *unarmed, uint32_t *rx)
{
	*skipped = d.skipped;
	*unarmed = d.unarmed;
	*rx = 0;
}

static void tx_off(void);
#else
// Receive only: a transmit burst is refused, so nothing keys; back to receive needs nothing
static bool dmr_rf_switch(bool tx)
{
	return !tx;
}
#endif

#if CONFIG_AIR
// The HR_C6000's FM copy (modem-hrc6000.md 10.6), the soft modem's input: taken as flat to about 2.75 kHz until its
// response is measured
const hal_baseband_t dm1702_copy = STM32_HRC_BASEBAND(2750u, NULL, 0, 0);
#endif

// The shared DMR glue's view of this board: the modem's interrupt lines on PC0 (timeslot), PC1 (system) and PC2 (RF
// transmit request) (15.16)
static const stm32_hrc_dmr_board_t dmr_board = {
	.int_port = GPIOC,
	.rf_switch = dmr_rf_switch,
#if DM1702_TX && CONFIG_DMR
	.rf_counters = dmr_counters,
	.tx_prepare = dmr_prepare,
	.tx_done = dmr_tx_done,
	.tx_end = tx_off,	// receive set up again from the driver's side
#endif
#if CONFIG_AIR
	.air_verified = true,	// P25 and NXDN 4800 both ways through a hotspot, NXDN 9600 both ways with an SDR (dm1702-bringup.md)
	// NXDN receives through the chip's FM copy (modem-hrc6000.md 10.6). The speaker hangs off the codec's line out,
	// which carries only the chip's FM path in that set-up, so the speaker PCM goes through the prompt tone FIFO then
	// (audio_dm1702.c); no other receive audio reaches the MCU (hardware-dm1702.md 15.18)
	.air_tap = &dm1702_copy,
#endif
};

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone);
#if DM1702_TX && CONFIG_APRS_AFSK
static const stm32_hrc_afsk_board_t afsk_board;
#endif

static void init(void)
{
	// The stock firmware's idle state (15.10): receive path off, amplifier muted and off, FM audio route
	stm32_pin_out(PIN_PORT(PIN_RX_UHF), PIN_MASK(PIN_RX_UHF), false, false);
	stm32_pin_out(PIN_PORT(PIN_RX_VHF), PIN_MASK(PIN_RX_VHF), false, false);
	stm32_pin_out(PIN_PORT(PIN_AMP_MUTE), PIN_MASK(PIN_AMP_MUTE), true, false);
	stm32_pin_out(PIN_PORT(PIN_AMP_POWER), PIN_MASK(PIN_AMP_POWER), false, false);
	stm32_pin_out(PIN_PORT(PIN_AUDIO_FM), PIN_MASK(PIN_AUDIO_FM), true, false);
	stm32_gpio_clock(PIN_PORT(PIN_RX_CARRIER));
	stm32_pin_in(PIN_PORT(PIN_RX_CARRIER), PIN_MASK(PIN_RX_CARRIER), GPIO_PULLUP);
	speaker_lock = xSemaphoreCreateMutex();
#if DM1702_TX
	tx_lines_init();
#if CONFIG_DMR
	burst_timer_init();
#endif
#endif
	cal_load();	// transmit, and DMR's modulation pair
	// The HR_C6000 out of power-down first (15.11): the stock firmware does it before the RF bring-up
	const hrc_bus_t *bus = dm1702_c6000_power_up();

	uint16_t id = 0;
	r.ready = dm1702_rf_read(0x00, &id) && id == 0x1846u;
	r.diag.id = id;
	if (!r.ready) {
		return;	// no chip on the bus: status() reports nothing heard
	}
	at1846s_attach(&r.rf, &rf_bus);
	count(at1846s_init(&r.rf));
	hrc6000_attach(&r.modem, bus);
	count(hrc6000_power_on_init(&r.modem, DMR_MIC_GAIN));
	dm1702_c6000_bus_run();	// the chip's clocks are set up: the configuration port can go faster
#if DM1702_TX && CONFIG_APRS_AFSK
	stm32_hrc_afsk_init(&r.modem, &afsk_board);
#endif
	count(at1846s_init_finish(&r.rf));	// after the modem's init (hardware-dm1701.md 5.2 step 36)
	count(at1846s_read(&r.rf, 0, REG_TX_CAL, &r.boot_cal11));
	count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
	fm_audio();
	count(at1846s_set_state(&r.rf, AT1846S_STATE_IDLE));
	count(hrc6000_set_mode_fm_rx(&r.modem));
	c6000_fm_rx();
	uint8_t v = 0;
	r.diag.c6000_ok = hrc_read(&r.modem, HRC_PAGE_SYS, 0x10, &v) && v == 0x6Au;	// the FM receive state read back
	stm32_hrc_dmr_init(&r.modem, &dmr_board);
}

// The HR_C6000 into DMR (15.16): the shared driver's set-up with the calibrated modulation pair for the frequency, then
// the stock firmware's 0x34 and its 0x26-0x29 block (15.17: one block, FM and DMR alike, where the shared set-up has
// 0x26 = 0xFD). No calibration: 0, which only matters to a transmission, and none is made in DMR
static void c6000_dmr(void)
{
#if CONFIG_DMR
	uint8_t mod = 0;
	int band = r.rx_valid ? dm1702_cal_band(r.rx_hz) : -1;
	if (r.cal_ok && band >= 0) {
		mod = dm1702_cal_mod_dmr(&r.cal, band, r.rx_hz);
	}
	count(hrc6000_dmr_enter(&r.modem, mod, mod, DMR_MIC_GAIN));
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x34, C6000_34_DMR));
	static const uint8_t adc[] = { 0x7D, 0x40, 0x7D, 0x40 };
	count(hrc_write_burst(&r.modem, HRC_PAGE_SYS, 0x26, adc, sizeof adc));
#endif
}

// The chips into the DMR set-up or back to FM, then the channel's receive set-up again
static void set_chips(bool dmr)
{
	if (!r.ready || dmr == r.dmr) {
		return;
	}
	speaker_take();
	r.dmr = dmr;
	if (dmr) {
		PIN_WRITE(PIN_AUDIO_FM, false);
		count(at1846s_set_mode(&r.rf, AT1846S_MODE_DMR));
		c6000_dmr();
		stm32_hrc_dmr_enter();
	} else {
		stm32_hrc_dmr_leave();
		count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
		count(hrc6000_set_mode_fm_rx(&r.modem));
		c6000_fm_rx();
		PIN_WRITE(PIN_AUDIO_FM, true);
	}
	speaker_give();
	if (r.rx_valid) {
		(void)rx(r.rx_hz, r.rx_bw, &r.rx_sub);	// the mode's receive set-up on the channel
	}
}

#if CONFIG_APRS_RX && CONFIG_AIR
static void aprs_rx_end(void);
#else
static void aprs_rx_end(void)
{
}
#endif

static void set_mode(radio_mode_t mode)
{
	bool dmr = CONFIG_DMR && mode == RADIO_MODE_DMR;	// without DMR a DMR channel stays in FM receive
	if (r.aprs_rx) {
		if (!dmr) {
			return;		// still FM to the core: APRS keeps listening
		}
		aprs_rx_end();
	}
	set_chips(dmr);
}

#if CONFIG_REF_TRIM
// The Freq trim (hal_radio_t.ref_trim): the AT1846S tuned off the channel by it, receive and transmit alike, in its
// 62.5 Hz steps. Taken at the next tune, so the RF bus stays the radio task's: true asks the core for one. On this
// radio the DMR carrier through the stock calibration came out about 500 Hz low, outside an MMDVM hotspot's window
// (bench: decoded only with the hotspot listening 500 Hz low)
static volatile int16_t trim_ppb;

static bool ref_trim(int16_t ppb)
{
	trim_ppb = ppb;
	return true;
}
#endif

// The synthesizer frequency for a channel at hz
static uint32_t tune_hz(uint32_t hz)
{
#if CONFIG_REF_TRIM
	return ref_trim_tune_hz(hz, trim_ppb);
#else
	return hz;
#endif
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone)
{
	bool vhf = hz >= VHF_MIN_HZ && hz <= VHF_MAX_HZ;
	bool uhf = hz >= UHF_MIN_HZ && hz <= UHF_MAX_HZ;
	if (!r.ready || !(vhf || uhf)) {
		return false;
	}
	if (r.aprs_rx && hz != r.rx_hz) {
		aprs_rx_end();		// off the APRS frequency: FM again
	}
	uint16_t value;
	bool same = r.rx_valid && hz == r.rx_hz && tune_hz(hz) == r.rx_tune_hz;
	r.rx_valid = true;
	r.asleep = false;
	r.rx_tune_hz = tune_hz(hz);
	r.rx_hz = hz;
	r.rx_bw = bw;
	r.rx_sub = rx_tone != NULL ? *rx_tone : (subtone_t){ TONE_NONE, 0 };
	r.rx_tone = rf_tone(rx_tone, &value);
	r.rx_uhf = uhf;
	r.wide = bw == RADIO_BW_25K;
	r.diag.hz = hz;
	rx_path(false, false);	// off while the synthesizer moves
	if (r.dmr) {
		// 15.16: the 12.5 kHz control value, the frequency as in FM, no sub-audio, never muted (the HR_C6000 takes
		// the baseband from it); the modem searches again on a new channel
		count(at1846s_set_bandwidth(&r.rf, AT1846S_BW_12K5));
		count(at1846s_set_mode(&r.rf, AT1846S_MODE_DMR));
		count(at1846s_set_freq(&r.rf, r.rx_tune_hz, hz));	// no special channels: 0x05 stays 0x8763
		count(at1846s_set_state(&r.rf, AT1846S_STATE_RX));
		rx_path(vhf, uhf);
		if (!same) {
			stm32_hrc_dmr_rx_restart();
		}
		return true;
	}
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x34, r.wide ? 0x30u : 0x20u));
	count(at1846s_set_bandwidth(&r.rf, r.wide ? AT1846S_BW_25K : AT1846S_BW_12K5));
	count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
	count(at1846s_set_freq(&r.rf, r.rx_tune_hz, hz));	// no special channels: 0x05 stays 0x8763
	count(at1846s_set_rx_tone(&r.rf, r.rx_tone, value));	// after the tables, which reset reg 0x3A
	fm_audio();
	count(at1846s_set_state(&r.rf, AT1846S_STATE_RX));
	if (!r.open) {
		count(at1846s_modify(&r.rf, 0, REG_CTRL, (uint16_t)~CTRL_MUTE, CTRL_MUTE));	// muted until the squelch opens
	}
	rx_path(vhf, uhf);
	return true;
}

#if DM1702_TX
// FM key-up in the stock order (15.14). Everything is checked before the first line moves: a refusal touches nothing
static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone)
{
	int band = dm1702_cal_band(hz);
	bool high = DM1702_TX_HIGH && power > 0;
	if (!r.ready || !r.cal_ok || band < 0) {
		return false;
	}
	uint8_t target = dm1702_cal_power(&r.cal, band, high, hz);
	aprs_rx_end();		// a transmission on the APRS frequency: the chips back to FM first
#if CONFIG_DMR
	if (r.dmr) {
		// Arm only: the receiver stays on until the glue's tx_prepare; each burst is keyed from PC2 (dmr_rf_switch)
		uint16_t v05 = 0, v11 = r.boot_cal11, v58 = 0;
		if (target == 0 || target > TX_DAC_CAP || !r.rx_valid || !at1846s_read(&r.rf, 0, 0x05, &v05) ||
		    !at1846s_read(&r.rf, 0, REG_FILTERS, &v58)) {
			return false;
		}
		d.hold_us = (uint16_t)(high ? DMR_PA_HOLD_HIGH_US : DMR_PA_HOLD_LOW_US);
		c6000_tx_cal(band, hz, dm1702_cal_mod_dmr(&r.cal, band, hz));
		d.drive = target;
		d.uhf = band == DM1702_CAL_UHF;
		d.tx_word = at1846s_freq_word(tune_hz(hz));
		d.rx_word = at1846s_freq_word(r.rx_tune_hz);
		d.tx11 = (uint16_t)(TX_CAL_BASE | (uint16_t)r.cal.at11_tx << 5);
		d.rx05 = v05;
		d.rx11 = v11;
		d.rx58 = v58;
		d.rx30 = at1846s_state_value(AT1846S_BW_12K5, AT1846S_STATE_RX);
		d.prepared = false;
		speaker_take();
		r.tx_on = true;
		amp_apply();
		speaker_give();
		r.diag.tx_keys++;
		__DMB();
		d.armed = true;
		stm32_hrc_dmr_tx_prepare();	// a transmission the stack has already begun gets its first burst too
		return true;
	}
#endif
	bool ctcss = tx_tone != NULL && tx_tone->type == TONE_CTCSS && tx_tone->value != 0;
	bool dcs = tx_tone != NULL && (tx_tone->type == TONE_DCS || tx_tone->type == TONE_DCS_INV) && tx_tone->value != 0;
	bool tone_other = tx_tone != NULL && tx_tone->type != TONE_NONE && tx_tone->value != 0 && !ctcss && !dcs;
	if (target == 0 || target > TX_DAC_CAP || tone_other) {
		return false;
	}
	bool uhf = band == DM1702_CAL_UHF, wide = bw == RADIO_BW_25K;
	uint32_t word = at1846s_freq_word(tune_hz(hz));
	uint16_t base = wide ? CTRL_BASE_WIDE : CTRL_BASE_NARROW;
	uint16_t cal11 = 0;
	count(at1846s_read(&r.rf, 0, REG_TX_CAL, &cal11));

	speaker_take();
	r.tx_on = true;
	r.tx_wide = wide;
	r.tone_hz = 0;
	r.side = false;
	r.rx_cal11 = cal11;
	amp_apply();								// 1: amplifier off
	count(at1846s_modify(&r.rf, 0, REG_RX_AUDIO, (uint16_t)~RX_AUDIO_FIELD, 0));	// 2
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x10, 0xEA));			// the FM modulator (0x10 bit 7)
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0xE0, E0_TX));			// 3: the microphone on LINEIN1
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x60, 0x80));			// 4: FM transmit path
	c6000_tx_cal(band, hz, dm1702_cal_mod_fm(&r.cal, band, wide, hz));	// the voice modulation (15.14)
	rx_path(false, false);							// 5
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x34, wide ? 0x30u : 0x20u));	// 6
	PIN_WRITE(PIN_TX_SWITCH, true);						// 7
	PIN_WRITE(PIN_TX_UHF, uhf);						// 8
	PIN_WRITE(PIN_TX_ENABLE, true);
	if (ctcss) {								// 9
		count(at1846s_write(&r.rf, 0, REG_SUB_FREQ, (uint16_t)(tx_tone->value * 10u)));
		count(at1846s_write(&r.rf, 0, 0x4Du, SUB_NONE_FREQ));
		count(at1846s_write_force(&r.rf, 0, REG_SUB_SEL, SUB_CTCSS_SEL1));
		count(at1846s_write_force(&r.rf, 0, REG_SUB_SEL, SUB_CTCSS_SEL2));
	} else if (dcs) {
		// The code word bit reversed into 0x4B / 0x4C, 0x4A the 134.4 Hz of the tail, then 0x4E in two steps
		count(at1846s_write_force(&r.rf, 0, REG_SUB_SEL, SUB_NONE_SEL));
		count(at1846s_set_tx_tone(&r.rf, tx_tone->type == TONE_DCS_INV ? AT1846S_TONE_DCS_INV : AT1846S_TONE_DCS,
					  tx_tone->value));
		uint16_t sel = SUB_NONE_SEL;
		(void)at1846s_read(&r.rf, 0, REG_SUB_SEL, &sel);
		count(at1846s_write_force(&r.rf, 0, REG_SUB_SEL, SUB_DCS_SEL1));
		count(at1846s_write_force(&r.rf, 0, REG_SUB_SEL, sel));
	} else {
		count(at1846s_write(&r.rf, 0, REG_SUB_FREQ, SUB_NONE_FREQ));
		count(at1846s_write(&r.rf, 0, REG_SUB_SEL, SUB_NONE_SEL));
	}
	uint8_t sub_dev = ctcss ? r.cal.sub_dev[0] : dcs ? r.cal.sub_dev[1] : 0u;
	count(at1846s_write(&r.rf, 0, REG_SUB_DEV, (uint16_t)(SUB_DEV_BASE | sub_dev)));	// 10
	count(at1846s_write_force(&r.rf, 0, 0x05, 0x8763));			// 11: the TX tune
	count(at1846s_write_force(&r.rf, 0, 0x29, (uint16_t)((word >> 16) & 0x3FFFu)));
	count(at1846s_write_force(&r.rf, 0, 0x2A, (uint16_t)(word & 0xFFFFu)));
	count(at1846s_write(&r.rf, 0, REG_TX_CAL, (uint16_t)(TX_CAL_BASE | (uint16_t)r.cal.at11_tx << 5)));
	count(at1846s_write(&r.rf, 0, REG_FILTERS, FILTERS_TX));
	count(at1846s_write_force(&r.rf, 0, REG_CTRL, base));
	count(at1846s_write_force(&r.rf, 0, REG_CTRL, (uint16_t)(base | CTRL_TX)));
	pa_ramp_up(target, high);						// 12
	r.diag.tx_keys++;
	speaker_give();
	return true;
}

// The transmit tone off and the microphone back (speaker lock held)
static void tone_stop(void)
{
	if (r.tone_hz == 0) {
		return;
	}
	if (r.side) {
		r.side = false;
		count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x36, 0x00));
		count(at1846s_modify(&r.rf, 0, REG_LOOPBACK, (uint16_t)~LOOPBACK_ON, 0));
		amp_apply();
	}
	count(at1846s_modify(&r.rf, 0, REG_RX_AUDIO, (uint16_t)~RX_AUDIO_FIELD, 0));	// TX voice: nothing of its own
	count(at1846s_write(&r.rf, 0, REG_TONE_MODE, r.saved_79));
	count(at1846s_write(&r.rf, 0, REG_SUB_DEV, r.saved_59));
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x60, C6000_60_FM_TX));	// the microphone again
	r.tone_hz = 0;
}

// An FM transmit tone instead of the microphone: tone 1 at hz, with tone 2 at high when not 0 (DTMF); hz 0 = the
// microphone again. A new tone while one runs only retunes
static bool tone_start(uint16_t hz, uint16_t high)
{
	if (!r.tx_on || r.dmr) {
		return false;
	}
	speaker_take();
	if (hz == 0) {
		tone_stop();
		speaker_give();
		return true;
	}
	if (r.tone_hz == 0) {
		uint16_t v = 0;
		r.saved_79 = at1846s_read(&r.rf, 0, REG_TONE_MODE, &v) ? v : 0;
		v = SUB_DEV_BASE;
		r.saved_59 = at1846s_read(&r.rf, 0, REG_SUB_DEV, &v) ? v : SUB_DEV_BASE;
		uint16_t dev = r.tx_wide ? TONE_DEV_WIDE : TONE_DEV_NARROW;
		count(at1846s_write(&r.rf, 0, REG_SUB_DEV, (uint16_t)((dev << 6) | (r.saved_59 & 0x3Fu))));
		count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x60, 0x00));			// the microphone off the air
	}
	count(at1846s_write(&r.rf, 0, REG_TONE1, (uint16_t)(hz * 10u)));
	if (high != 0) {
		count(at1846s_write(&r.rf, 0, REG_TONE2, (uint16_t)(high * 10u)));
	}
	count(at1846s_write(&r.rf, 0, REG_TONE_MODE, (uint16_t)(r.saved_79 | TONE_SINGLE)));
	r.tone_voice = high != 0 ? VOICE_TONE12 : VOICE_TONE1;
	count(at1846s_modify(&r.rf, 0, REG_RX_AUDIO, (uint16_t)~RX_AUDIO_FIELD, r.tone_voice));
	r.tone_hz = hz;
	speaker_give();
	return true;
}

static bool tx_tone(uint16_t hz)
{
	return tone_start(hz, 0);
}

// Morse keying (the CW ID): key up is a silent carrier (TX voice select 000, the microphone still off the air)
static bool tx_tone_key(bool down)
{
	if (!r.tx_on || r.dmr || r.tone_hz == 0) {
		return false;
	}
	count(at1846s_modify(&r.rf, 0, REG_RX_AUDIO, (uint16_t)~RX_AUDIO_FIELD, down ? r.tone_voice : 0u));
	return true;
}

// The DCS turn-off tail (hal_radio_t.tx_tail): 0x4A's 134.4 Hz as a tone instead of the code, so receivers close their
// squelch before the carrier drops (the driver's at1846s_tx_tail). False without DCS: the core unkeys at once
static bool tx_tail(bool on)
{
	if (!r.tx_on || r.dmr) {
		return false;
	}
	speaker_take();
	bool ok = at1846s_tx_tail(&r.rf, on);
	speaker_give();
	return ok;
}

// The tone on the speaker as well (the stock firmware's keyed sidetone, 15.12)
static void tx_tone_side(bool on)
{
	if (on && (!r.tx_on || r.dmr || r.tone_hz == 0)) {
		return;
	}
	speaker_take();
	if (on != r.side) {
		r.side = on;
		count(at1846s_modify(&r.rf, 0, REG_LOOPBACK, (uint16_t)~LOOPBACK_ON, on ? LOOPBACK_ON : 0u));
		count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x36, on ? 0x02u : 0x00u));
		amp_apply();
	}
	speaker_give();
}

#if CONFIG_APRS_AFSK
// APRS AFSK through the HR_C6000's MOD1 offset (platform/stm32f4/hrc_afsk): the AT1846S's tone generator didn't follow
// retunes faster than about every 100 ms (dm1702-bringup.md), so the MCU makes the tones. The microphone (LINEIN1) is
// off for the packet; the FM modulator keeps running
static bool afsk_begin(void)
{
	if (!r.tx_on || r.dmr) {
		return false;
	}
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0xE0, (uint8_t)(E0_TX & ~E0_LINEIN1)));
	return true;
}

static void afsk_end(void)
{
	if (r.tx_on && !r.dmr) {
		count(hrc_write(&r.modem, HRC_PAGE_SYS, 0xE0, E0_TX));
	}
}

// 50 steps: 2.4 kHz peak deviation off air at level 50 (dm1702-bringup.md, APRS transmit)
static const stm32_hrc_afsk_board_t afsk_board = { .begin = afsk_begin, .end = afsk_end, .nominal_steps = 50 };
#endif



#if CONFIG_DTMF
// DTMF (radio-features.md 3.7): tone 1 the low tone, tone 2 the high one, held until the next digit or 0
static bool tx_dtmf(char digit)
{
	uint16_t low = 0, high = 0;
	if (digit != 0 && !dtmf_pair(digit, &low, &high)) {
		return false;
	}
	return tone_start(low, high);
}
#endif

// FM key-down in the stock order (15.14), then receive on the last rx() settings. In DMR: disarmed, a transmission still
// running dropped, the PA off, and receive set up again with every AT1846S register rewritten (the bursts wrote it
// round the driver)
static void tx_off(void)
{
	if (!r.tx_on) {
		return;
	}
#if CONFIG_DMR
	if (r.dmr) {
		d.armed = false;
		if (stm32_hrc_dmr_tx_active()) {
			stm32_hrc_dmr_tx_drop();
		}
		UBaseType_t mask = portSET_INTERRUPT_MASK_FROM_ISR();
		burst_drop(false);
		d.prepared = false;
		portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
		at1846s_cache_clear(&r.rf);	// every table again: the bursts wrote the chip round the driver
		speaker_take();
		r.tx_on = false;
		speaker_give();
		if (r.rx_valid) {
			r.rx_valid = false;	// a new channel to rx(): every register again
			(void)rx(r.rx_hz, r.rx_bw, &r.rx_sub);
		}
		count(at1846s_write_force(&r.rf, 0, REG_TX_CAL, r.boot_cal11));	// not in the driver's tables (15.14)
		speaker_take();
		amp_apply();
		speaker_give();
		return;
	}
#endif
	speaker_take();
	tone_stop();								// a tone still running: the microphone path back
	pa_drive(0);								// 4: no ramp in FM
	PIN_WRITE(PIN_TX_SWITCH, false);					// 5
	hal_delay_ms(TX_OFF_WAIT_MS);						// 6
	PIN_WRITE(PIN_TX_ENABLE, false);					// 7
	count(at1846s_write_force(&r.rf, 0, REG_CTRL, r.wide ? CTRL_BASE_WIDE : CTRL_BASE_NARROW));	// TX off
	count(at1846s_write(&r.rf, 0, REG_TX_CAL, r.rx_cal11));
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x60, 0x00));			// 9
	count(hrc_write(&r.modem, HRC_PAGE_SYS, 0x10, 0x6A));			// the receive state (c6000_fm_rx)
	r.tx_on = false;
	c6000_e0();
	speaker_give();
	if (r.rx_valid) {							// 8: receive again
		(void)rx(r.rx_hz, r.rx_bw, &r.rx_sub);
	}
	speaker_take();
	amp_apply();
	speaker_give();
}
#else
// This image never transmits: refused before anything is touched (15.10 hazards)
static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone)
{
	(void)hz;
	(void)bw;
	(void)power;
	(void)tx_tone;
	return false;
}

static void tx_off(void)
{
}
#endif

static void status(radio_status_t *st)
{
	uint8_t rssi, noise;
	uint16_t flags;
	r.diag.pb1 = PIN_READ(PIN_RX_CARRIER);
	if (r.dmr && r.tx_on) {	// the bursts write the AT1846S from the interrupts: no bus traffic meanwhile
		*st = r.last_status;
		return;
	}
	if (!r.ready || !at1846s_read_signal(&r.rf, &rssi, &noise) || !at1846s_read_flags(&r.rf, &flags)) {
		st->rssi_dbm = -140;
		st->noise = UINT8_MAX;
		st->carrier = false;
		st->tone_ok = r.rx_tone == AT1846S_TONE_NONE;
		return;
	}
	r.diag.rssi = rssi;
	r.diag.noise = noise;
	r.diag.flags = flags;
	st->rssi_dbm = r.rx_uhf ? (int16_t)(rssi - 151) : (int16_t)(-164 + rssi * 32 / 27);
	st->noise = noise;
	st->carrier = (flags & AT1846S_FLAG_SQ) != 0;
	st->tone_ok = at1846s_tone_match(flags, r.rx_tone);
	r.last_status = *st;
}

// The core opens the speaker when the squelch opens (or on monitor) and closes it after
static void audio(bool on)
{
	speaker_take();
	r.open = on;
	squelch_apply();
	speaker_give();
}

// The knob is read by the MCU (PA0, power_dm1702.c); the core passes its level here, and this hook is also what makes
// the core follow the knob and show its bar
static void volume(uint8_t percent)
{
	speaker_take();
	bool was_zero = r.level == 0;
	r.level = percent;
	// In DMR the AT1846S's 0x44 is the baseband level into the HR_C6000 (the driver's DMR table), not the speaker:
	// an FM volume written there stopped the modem finding sync (bench). The knob still switches the amplifier, and FM
	// gets its volume back at the next rx() (fm_audio)
	if (r.ready) {
		c6000_gain();
	}
	if (r.ready && !r.dmr) {
		count(at1846s_write(&r.rf, 0, REG_VOLUME, (uint16_t)(VOLUME_BASE | volume_steps[volume_step(percent)])));
		if (was_zero != (percent == 0)) {
			c6000_e0();
		}
	}
	amp_apply();
	speaker_give();
}

#if CONFIG_AUDIO_PROBE
// The audio probe's RAM access (audio_dm1702.c): the HR_C6000's 11-bit addressed RAMs through the shared driver
bool dm1702_c6000_ram(uint8_t page, uint16_t addr, uint8_t *buf, uint16_t len, bool write)
{
	return r.ready && hrc_ram(&r.modem, page, addr, buf, len, write);
}
#endif

// FM battery save (hal_radio_t.rx_sleep): the AT1846S idle and the band's receive path (PA2 / PA5) off; waking tunes
// again with the last rx() settings. Not while transmitting, in DMR or while APRS listens (the chips in the DMR set-up)
static void rx_sleep(bool sleep)
{
	if (!r.ready || r.dmr || r.tx_on || !r.rx_valid || r.aprs_rx || sleep == r.asleep) {
		return;
	}
	if (sleep) {
		count(at1846s_set_state(&r.rf, AT1846S_STATE_IDLE));
		rx_path(false, false);
		r.asleep = true;
	} else {
		subtone_t tone = r.rx_sub;
		(void)rx(r.rx_hz, r.rx_bw, &tone);
	}
}

const dm1702_rf_diag_t *dm1702_rf_diag(uint8_t *level)
{
	*level = r.level;
#if DM1702_TX && CONFIG_DMR
	r.diag.dmr_keyed = d.keyed;
	r.diag.dmr_skipped = d.skipped;
	r.diag.dmr_unarmed = d.unarmed;
#endif
	return &r.diag;
}

const hal_radio_t dm1702_radio = {
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
#if DM1702_TX
	.tx_tone = tx_tone,
	.tx_tone_key = tx_tone_key,
	.tx_tone_side = tx_tone_side,
	.tx_tail = tx_tail,
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
#endif
#if CONFIG_DMR
	.dmr_tx_end = stm32_hrc_dmr_tx_end,
#endif
	.status = status,
	.rx_sleep = rx_sleep,
	.audio = audio,
	.volume = volume,
	.volume_pcm = true,	// the HR_C6000's 0x37 scales the PCM path too (c6000_gain)
#if CONFIG_REF_TRIM
	.ref_trim = ref_trim,
#endif
};

#if CONFIG_APRS_RX && CONFIG_AIR
// APRS receive (aprs.md 5.3, the board's own path): in this radio's FM set-up the AT1846S doesn't feed the HR_C6000
// (its FM copy showed only noise under a strong signal, bench), so while APRS listens the chips run the DMR set-up on
// the channel and the copy (dm1702_copy, modem-hrc6000.md 10.6) gives the discriminator at 8 kHz. The core still
// sees FM: set_mode(FM) keeps it, a new frequency, set_mode(DMR) or a key-up ends it first. FM audio is silent
// meanwhile (the speaker's route is the codec's in the DMR set-up, and the squelch no longer turns the amplifier on);
// beeps play through the prompt FIFO
static bool afsk_rx_start(void)
{
	if (!r.ready || r.dmr || r.tx_on || !r.rx_valid || r.aprs_rx) {
		return false;
	}
	r.aprs_rx = true;
	set_chips(true);
	if (!dm1702_copy.rx_start()) {
		aprs_rx_end();
		return false;
	}
	speaker_take();
	amp_apply();
	speaker_give();
	return true;
}

static uint16_t afsk_rx_read(int16_t *buf, uint16_t max)
{
	return r.aprs_rx ? dm1702_copy.rx_read(buf, max) : 0;
}

static void aprs_rx_end(void)
{
	if (!r.aprs_rx) {
		return;
	}
	dm1702_copy.rx_stop();
	r.aprs_rx = false;
	set_chips(false);
	speaker_take();
	amp_apply();
	speaker_give();
}
#endif

#if CONFIG_APRS_AFSK
// The board's APRS AFSK: transmit through the HR_C6000's MOD1 offset, receive through its FM copy
const hal_afsk_t dm1702_afsk = {
#if DM1702_TX
	.tx_start = stm32_hrc_afsk_tx_start,
	.tx_busy = stm32_hrc_afsk_tx_busy,
	.tx_stop = stm32_hrc_afsk_tx_stop,
#endif
#if CONFIG_APRS_RX && CONFIG_AIR
	.rx_rate_hz = HRC6000_AIR_COPY_HZ,
	.rx_start = afsk_rx_start,
	.rx_read = afsk_rx_read,
	.rx_stop = aprs_rx_end,
#endif
};
#endif

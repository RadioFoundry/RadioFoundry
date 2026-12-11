// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 radio: the AT1846S (I2C bus A) with the radio's own register profile, the HR_C6000 (SPI0) as the FM audio chain
// and DMR modem, the RF path lines, DAC0 and the calibration (docs/spec/hardware-gd77.md 5, 8). The structure
// of boards/dm1701/radio_dm1701.c with this radio's wiring.
//
// Switch sequences (rf_gd77.h): receive is TX enable off, drive ramped down, TX path off, tune, the AT1846S to
// receive, the band's RX path on, the receive DAC value. Transmit is the RX path off, tune, the AT1846S to transmit,
// the band's TX path on, TX enable, drive ramped up. In DMR, tx() only arms: the modem's RF TX interrupt keys each
// burst and the RF RX interrupt ends it (gd77_rf_dmr_switch, from dmr_gd77.c), with single AT1846S writes from the
// interrupt that the task-level driver resyncs after the transmission.
//
// Transmit is built only with CONFIG_GD77_TX=y (off by default, boards/gd77/config.mk), and even then tx() refuses
// without a valid calibration point for the frequency (cal_gd77.h). Receive applies the point's AT1846S receive values
// on every retune. Every pin role and value here is unverified on a radio. The RSSI scale is
// boards/dm1701/radio_dm1701.c's.
#include <stddef.h>
#include "gd77.h"
#include "config.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "hal_dtmf.h"
#include "radio/ref_trim.h"
#include "rf/at1846s/at1846s.h"
#include "modem/hrc6000/hrc6000.h"
#include "modem/hrc_common/hrc6000_dmr.h"
#include "rf_gd77.h"
#include "cal_gd77.h"
#include "c6k_gd77.h"
#include "dmr_gd77.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#define AT1846S_ADDR		0x71u	// 7-bit (0xE2 / 0xE3 on the wire)
#define C6K_PWD_HIGH_MS		10u	// the power-down line's high pulse at start-up
#define C6K_PWD_WAIT_MS		10u	// PWD low to the first configuration access (modem-hrc6000.md 1)
#define FM_MIC_GAIN		7u	// 0..31
#define DMR_MIC_GAIN		GD77_MIC_GAIN	// the codec's, as the board's power-on set-up
// Digital gain on the microphone PCM before the encoders (hal_radio_t.mic_pcm_db, with the core's limiter): speech at
// the codec's 0x4F, 12 dB above DMR_MIC_GAIN, measured 1460 RMS over the pauses and 6020 in its loudest 10 ms
#define MIC_PCM_DB		12
#define C6K_MOD_FALLBACK	0x80u	// 4:0x45 / 4:0x46 when the power-on values can't be read

_Static_assert(AT1846S_BW_12K5 == 0 && AT1846S_BW_25K == 1 && GD77_CAL_BWS == 2, "cal_gd77.h bandwidth index");

// The RF path lines by gd77_rf_band_t index (rf_gd77.h)
static const uint8_t rf_line[GD77_LINE_COUNT] = {
	[GD77_LINE_TX_UHF] = PIN_RF_SW1,	// PTE2
	[GD77_LINE_TX_VHF] = PIN_RF_SW2,	// PTE3
	[GD77_LINE_RX_UHF] = PIN_RF_SW3,	// PTC15
	[GD77_LINE_RX_VHF] = PIN_RF_SW4,	// PTC13
};

static struct {
	at1846s_t rf;
	hrc_t modem;
	radio_mode_t mode;
	bool tx_on;			// FM TX keyed, or DMR TX armed
	bool rx_valid, asleep;
	uint32_t rx_hz;
	radio_bw_t rx_bw;
	subtone_t rx_tone;
	at1846s_tonegen_t tone;		// FM TX tone in place of the microphone (tx_tone), and the registers it changed
	volatile bool afsk;		// APRS AFSK running (afsk_gd77.c): its interrupt owns bus A
	uint8_t drive_now;		// DAC0 now, in the 8-bit drive unit
	// HR_C6000 4:0x45 / 4:0x46 for every write of the pair. 4:0x45 has no calibration and keeps the value the chip
	// has after power-on; 4:0x46 starts the same and takes the calibration's value at each transmission
	uint8_t c6k_mod2, c6k_mod1;
	gd77_radio_diag_t diag;
	radio_status_t last_status;	// returned without bus traffic while DMR transmits

	// DMR per-burst keying (shared with the modem interrupts)
	volatile bool dmr_armed;
	volatile bool dmr_keyed;	// the drive is up for a burst
	volatile uint32_t dmr_tx_hz;
	volatile uint8_t dmr_drive;
	volatile bool rf_isr_dirty;	// the interrupt wrote the AT1846S behind the task-level driver
	volatile bool rf_rx_pending;	// a back-to-receive switch was skipped: retry at the next timeslot interrupt
	volatile bool rf_rx_done;	// the interrupt path has put the receiver back since the last burst
	volatile uint8_t rf_page;	// AT1846S page last written to reg 0x7F, 0xFF unknown
	uint32_t rf_skipped, rf_unarmed;
} r = { .rf_page = 0xFF };

static void count(bool ok)
{
	if (!ok) {
		r.diag.rf_errors++;
	}
}

// --- AT1846S bus: 8-bit register address, then 16 bits high byte first ---

static bool rf_write(void *ctx, uint8_t reg, uint16_t val)
{
	(void)ctx;
	uint8_t b[3] = { reg, (uint8_t)(val >> 8), (uint8_t)val };
	if (reg == 0x7F) {
		r.rf_page = 0xFF;	// unknown until the write is through (the interrupt path writes page 0 only)
	}
	bool ok = i2c_a_write(AT1846S_ADDR, b, sizeof b);
	if (ok && reg == 0x7F) {
		r.rf_page = (uint8_t)val;
	}
	return ok;
}

static bool rf_read(void *ctx, uint8_t reg, uint16_t *val)
{
	(void)ctx;
	uint8_t b[2];
	if (!i2c_a_write_read(AT1846S_ADDR, &reg, 1, b, sizeof b)) {
		return false;
	}
	*val = (uint16_t)((b[0] << 8) | b[1]);
	return true;
}

static const at1846s_bus_t rf_bus = { .write = rf_write, .read = rf_read, .delay_ms = hal_delay_ms, .ctx = NULL };

static const hrc_bus_t modem_bus = {
	.transfer = gd77_c6k_transfer,
	.delay_ms = hal_delay_ms,
	.delay_us = hal_delay_us,
	.ctx = NULL,
#if CONFIG_DMR && GD77_VSPI_ON_SPI1
	.voice = gd77_vspi_xfer,	// V_SPI on SPI1 (dmr_gd77.c)
#else
	.voice = NULL,			// page 3 over the configuration port
#endif
};

// --- Helpers ---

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

// DMR runs on the 12.5 kHz profile whatever the channel says
static at1846s_bw_t rf_bw(radio_bw_t bw)
{
	return bw == RADIO_BW_25K && r.mode != RADIO_MODE_DMR ? AT1846S_BW_25K : AT1846S_BW_12K5;
}

static void apply_rx_tone(void)
{
	uint16_t value;
	at1846s_tone_t type = rf_tone(&r.rx_tone, &value);
	count(at1846s_set_rx_tone(&r.rf, type, value));
}

// --- RF path lines and DAC0 ---

static void lines_off(bool tx)
{
	k22f_pin_write(rf_line[tx ? GD77_LINE_TX_UHF : GD77_LINE_RX_UHF], false);
	k22f_pin_write(rf_line[tx ? GD77_LINE_TX_VHF : GD77_LINE_RX_VHF], false);
}

static void drive_set(uint8_t drive)
{
	k22f_dac_write((uint16_t)((uint16_t)drive << GD77_DAC_SHIFT));
	r.drive_now = drive;
}

// Transmitter off, now (hal/board.h, docs/spec/crash-log.md 8): TX enable low, both bands' TX path lines low, the
// drive DAC to 0. Register writes only, for the fault handlers, the crash capture and the jump to the flash stub. The
// GPIO data registers are never clock gated; DAC0 is written only once its clock runs (a gated write faults)
void board_rf_safe(void)
{
	k22f_pin_write(PIN_TX_EN, false);
	lines_off(true);
	if (SIM_SCGC6 & SIM_SCGC6_DAC0) {
		k22f_dac_write(0);
	}
}

// Busy waits of a few tens of microseconds: callable from the modem interrupts
static void ramp(uint8_t drive, bool up)
{
	for (uint8_t k = 1; k <= GD77_RAMP_STEPS; k++) {
		k22f_dac_write(gd77_ramp_value(drive, k, up));
		hal_delay_us(gd77_ramp_wait_us(k, up));
	}
	drive_set(up ? drive : 0);
}

// The reference trim (hal_radio_t.ref_trim; radio-features.md 6.1) by retuning: the AT1846S synthesizer programmed with
// the channel moved by the trim (ref_trim_tune_hz), receive and transmit alike, in steps of its 62.5 Hz resolution. The
// channel's own frequency still picks reg 0x05 and the band. Taken at the next tune; 32-bit, so the burst switch uses it
static volatile int16_t trim_ppb;

static inline uint32_t synth_hz(uint32_t hz)
{
	return CONFIG_REF_TRIM ? ref_trim_tune_hz(hz, trim_ppb) : hz;
}

#if CONFIG_REF_TRIM
static bool ref_trim(int16_t ppb)
{
	trim_ppb = ppb;
	return true;	// the core retunes
}
#endif

// One sequence at task level through the AT1846S driver. chip: the transmit state for GD77_RF_CHIP_TX
typedef struct {
	uint32_t hz;
	gd77_rf_band_t band;
	at1846s_state_t chip_tx;
	uint8_t drive;
} seq_t;

static void run_seq(const uint8_t *seq, uint32_t n, const seq_t *c)
{
	for (uint32_t i = 0; i < n; i++) {
		switch (seq[i]) {
		case GD77_RF_RX_PATH_OFF: lines_off(false); break;
		case GD77_RF_RX_PATH_ON:
			k22f_pin_write(rf_line[c->band.rx_other], false);
			k22f_pin_write(rf_line[c->band.rx_on], true);
			break;
		case GD77_RF_TX_PATH_OFF: lines_off(true); break;
		case GD77_RF_TX_PATH_ON: k22f_pin_write(rf_line[c->band.tx_on], true); break;
		case GD77_RF_TUNE: count(at1846s_set_freq(&r.rf, synth_hz(c->hz), c->hz)); break;
		case GD77_RF_CHIP_TX: count(at1846s_set_state(&r.rf, c->chip_tx)); break;
		case GD77_RF_CHIP_RX: count(at1846s_set_state(&r.rf, AT1846S_STATE_RX)); break;
		case GD77_RF_TX_EN_ON: k22f_pin_write(PIN_TX_EN, true); break;
		case GD77_RF_TX_EN_OFF: k22f_pin_write(PIN_TX_EN, false); break;
		case GD77_RF_RAMP_UP: ramp(c->drive, true); break;
		case GD77_RF_RAMP_DOWN:
			if (r.drive_now != 0) {
				ramp(r.drive_now, false);
			}
			drive_set(0);
			break;
		default: break;
		}
	}
}

#define SEQ(a)	(a), (uint32_t)(sizeof(a) / sizeof((a)[0]))

// --- DMR per-burst RF switching (modem interrupt context) ---

#if CONFIG_DMR
// One AT1846S page 0 register write from a modem interrupt: refused when the chip is on another page or a task-level
// transaction holds the bus. Never touches the task-level driver's cache
static bool rf_isr_write(uint8_t reg, uint16_t val)
{
	if (r.rf_page != 0) {
		return false;
	}
	uint8_t b[3] = { reg, (uint8_t)(val >> 8), (uint8_t)val };
	return i2c_a_write_isr(AT1846S_ADDR, b, sizeof b);
}

static bool rf_isr_tune(uint32_t hz, at1846s_state_t then)
{
	uint32_t word = at1846s_freq_word(synth_hz(hz));
	return rf_isr_write(0x30, at1846s_ctrl_value(&r.rf, AT1846S_BW_12K5, AT1846S_STATE_IDLE)) &&
	       rf_isr_write(0x05, at1846s_r05(r.rf.spur, hz)) &&
	       rf_isr_write(0x29, (uint16_t)((word >> 16) & 0x3FFFu)) &&
	       rf_isr_write(0x2A, (uint16_t)(word & 0xFFFFu)) &&
	       rf_isr_write(0x30, at1846s_ctrl_value(&r.rf, AT1846S_BW_12K5, then));
}

bool gd77_rf_dmr_switch(bool tx)
{
	gd77_rf_band_t rx_band = gd77_rf_band(r.rx_hz);
	if (!tx) {
		if (!r.dmr_keyed && r.rf_rx_done) {
			return true;	// the RF RX interrupt has already ended the burst
		}
		if (r.dmr_keyed) {
			k22f_pin_write(PIN_TX_EN, false);
			ramp(r.drive_now, false);
			lines_off(true);
			r.dmr_keyed = false;
		}
		r.rf_isr_dirty = true;
		if (!rf_isr_tune(r.rx_hz, AT1846S_STATE_RX)) {
			r.rf_rx_pending = true;
			r.rf_skipped++;
			return false;
		}
		k22f_pin_write(rf_line[rx_band.rx_other], false);
		k22f_pin_write(rf_line[rx_band.rx_on], true);
		r.rf_rx_pending = false;
		r.rf_rx_done = true;
		return true;
	}
	if (!r.dmr_armed) {
		r.rf_unarmed++;
		return false;
	}
	gd77_rf_band_t band = gd77_rf_band(r.dmr_tx_hz);
	lines_off(false);
	r.rf_isr_dirty = true;
	r.rf_rx_done = false;
	if (!rf_isr_tune(r.dmr_tx_hz, AT1846S_STATE_DMR_TX)) {
		r.rf_skipped++;
		return false;	// no drive without the AT1846S in transmit
	}
	r.rf_rx_pending = false;
	k22f_pin_write(rf_line[band.tx_on], true);
	k22f_pin_write(PIN_TX_EN, true);
	ramp(r.dmr_drive, true);
	r.dmr_keyed = true;
	return true;
}

void gd77_rf_dmr_service(void)
{
	if (r.rf_rx_pending) {
		(void)gd77_rf_dmr_switch(false);
	}
}

bool gd77_rf_dmr_keyed(void)
{
	return r.dmr_keyed;
}

void gd77_rf_dmr_counters(uint32_t *skipped, uint32_t *unarmed)
{
	*skipped = r.rf_skipped;
	*unarmed = r.rf_unarmed;
}
#endif

// Stop per-burst keying (task level): disarm, drop a transmission still running, drive down
static void dmr_disarm(void)
{
	r.dmr_armed = false;
	if (gd77_dmr_tx_active()) {
		gd77_dmr_tx_drop();
	}
	if (r.dmr_keyed) {
		k22f_pin_write(PIN_TX_EN, false);
		ramp(r.drive_now, false);
		lines_off(true);
		r.dmr_keyed = false;
	}
}

// The AT1846S again as the task-level driver believes it: the interrupts may have retuned it and switched reg 0x30
static void rf_resync(void)
{
	if (!r.rf_isr_dirty) {
		return;
	}
	r.rf_isr_dirty = false;
	r.rf_rx_pending = false;
	if (r.rx_valid) {
		count(at1846s_set_freq(&r.rf, synth_hz(r.rx_hz), r.rx_hz));	// forced writes of 0x30 (idle), 0x05, 0x29, 0x2A
	}
	count(at1846s_set_state(&r.rf, r.rx_valid ? AT1846S_STATE_RX : AT1846S_STATE_IDLE));
}

// --- Bench register access ---

#if CONFIG_DEBUGLINK
// The debug link's CHIP_REG (hardware-gd77.md 14): chip 0 the AT1846S (page 0), chip 1 the HR_C6000 (pages 1 and 4).
// A write bypasses the drivers, whose next set-up of that register overwrites it
bool gd77_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	if (chip == 0 && page == 0 && reg < 0x7Fu && (!write || *val <= 0xFFFFu)) {
		uint16_t v = (uint16_t)*val;
		bool ok = (!write || at1846s_write_force(&r.rf, 0, reg, v)) && at1846s_read(&r.rf, 0, reg, &v);
		*val = v;
		return ok;
	}
	if (chip == 1 && (page == HRC_PAGE_AUX || page == HRC_PAGE_SYS) && (!write || *val <= 0xFFu)) {
		uint8_t v = (uint8_t)*val;
		bool ok = (!write || hrc_write(&r.modem, page, reg, v)) && hrc_read(&r.modem, page, reg, &v);
		*val = v;
		return ok;
	}
	return false;
}
#endif

// --- Speaker ---

// FM receive: the HR_C6000's FM receive set-up, then its modulator back to DMR. FM audio goes from the AT1846S to the
// amplifier without passing through the chip, and in FM mode the chip's line out plays only its own FM audio, so beeps
// and prompts were silent on FM channels; with the chip in DMR mode they play (checked on the radio, 2026-12-06;
// hardware-gd77.md 8)
static void fm_rx_mode(void)
{
	count(hrc6000_set_mode_fm_rx(&r.modem));
	count(hrc6000_fm_rx_pcm(&r.modem));
}

// The speaker serves two requests: the core's FM squelch (audio(), radio task) and PCM (beeps, DMR voice;
// gd77_speaker_pcm(), audio or radio task). The amplifier is on for either. PTC5 routes the AT1846S's audio: high to
// the speaker, low to the HR_C6000, whose demodulator needs it in DMR, and the speaker then plays the codec's line
// out. So it is high only for FM audio: in FM mode while no PCM plays (found on the radio, 2026-12-06;
// hardware-gd77.md 8). A mutex keeps the two callers' writes apart
static bool audio_wanted, pcm_wanted;
static SemaphoreHandle_t speaker_lock;

static void speaker_apply(void)
{
	bool locked = speaker_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if (locked) {
		xSemaphoreTake(speaker_lock, portMAX_DELAY);
	}
	bool pcm = pcm_wanted;
	bool fm = audio_wanted && !pcm;
	count(hrc6000_fm_audio(&r.modem, fm));
	if (pcm) {
		count(gd77_c6k_pcm_out(&r.modem, r.mode == RADIO_MODE_DMR));
	}
	k22f_pin_write(PIN_AUDIO_SEL, r.mode != RADIO_MODE_DMR && !pcm);	// the AT1846S's audio route (PTC5)
	k22f_pin_write(PIN_AUDIO_EN, fm || pcm);	// the speaker amplifier (PTB0)
	k22f_pin_write(PIN_MIC_SEL, r.mode == RADIO_MODE_DMR);	// the microphone: codec or AT1846S (PTC6)
	if (locked) {
		xSemaphoreGive(speaker_lock);
	}
}

static void audio(bool on)
{
	audio_wanted = on;
	speaker_apply();
}

void gd77_speaker_pcm(bool on)
{
	if (on == pcm_wanted) {
		return;
	}
	pcm_wanted = on;
	speaker_apply();
}

// --- hal_radio_t ---

// The HR_C6000 out of power-down: the control line high for 10 ms, then low; the other control line stays high
// (hardware-gd77.md 5.2: which line is reset and which is power-down is unverified)
static void c6k_power_up(void)
{
	k22f_pin_write(PIN_C6K_E0, true);
	k22f_pin_write(PIN_C6K_PWD, true);
	hal_delay_ms(C6K_PWD_HIGH_MS);
	k22f_pin_write(PIN_C6K_PWD, false);
}

static void init(void)
{
	if (speaker_lock == NULL) {
		speaker_lock = xSemaphoreCreateMutex();
	}
	gd77_i2c_a_boot_fast(false);	// the AT1846S is set up from here: bus A at 100 kHz for good
	gd77_i2c_init();
	gd77_c6k_bus_init();
	k22f_pin_write(PIN_TX_EN, false);
	lines_off(true);
	lines_off(false);
	k22f_dac_init();	// DAC0 at 0
	r.drive_now = 0;
	c6k_power_up();
	uint32_t pwd_ms = hal_millis();

	at1846s_attach(&r.rf, &rf_bus);
	at1846s_set_profile(&r.rf, &gd77_at1846s);
	at1846s_set_spurs(&r.rf, &gd77_at1846s_spurs);
	r.diag.rf_ok = at1846s_init(&r.rf);
	count(r.diag.rf_ok);
	count(at1846s_read(&r.rf, 0, 0x00, &r.diag.rf_id));

	while ((uint32_t)(hal_millis() - pwd_ms) < C6K_PWD_WAIT_MS) {
		hal_delay_ms(1);
	}
	hrc6000_attach(&r.modem, &modem_bus);
	// Receive I and Q swapped (4:0x01 bit 6 set, the chip's default). Straight I/Q inverts the 4FSK symbols: a BS
	// data sync then reads as voice sync, and the "more voice sync" seen with it on 2026-12-06 was the repeater's
	// idle bursts. A/B on a VHF repeater 2026-12-07, 4 x 1 min each: swapped 39 data syncs, 25 idle, 8 CSBK, 3 voice
	// sync; straight 0 data syncs, 192 voice sync (hardware-gd77.md 8). UHF not checked yet
	(void)hrc6000_rx_iq_swap(&r.modem, true, false);
	// Transmit symbols straight (4:0x01 bit 7 clear), as the radio's own firmware has it (hardware-gd77.md 8). With the
	// driver's default every symbol went out with the opposite sign
	hrc6000_tx_straight(&r.modem, true);
	r.diag.c6k_ok = hrc6000_power_on_init_clock(&r.modem, DMR_MIC_GAIN, &hrc6000_clock_12m288) &&
			gd77_c6k_board_init(&r.modem);
	count(r.diag.c6k_ok);
	// The modulation pair as the chip came up (nothing above writes it), 0x80 each if it can't be read
	if (!hrc_read(&r.modem, HRC_PAGE_SYS, 0x45, &r.c6k_mod2) || !hrc_read(&r.modem, HRC_PAGE_SYS, 0x46, &r.c6k_mod1)) {
		count(false);
		r.c6k_mod2 = r.c6k_mod1 = C6K_MOD_FALLBACK;
	}
	count(at1846s_init_finish(&r.rf));

	r.mode = RADIO_MODE_FM;
	count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
	fm_rx_mode();
	audio(false);
	gd77_dmr_board_init(&r.modem);
}

#if CONFIG_DMR
// HR_C6000 into DMR (modem-hrc6000.md 3.1), then the slot engine. The modulation pair is the one last written: the
// calibration's 4:0x46 comes with each transmission (tx())
static void dmr_enter(void)
{
	count(hrc6000_dmr_enter(&r.modem, r.c6k_mod2, r.c6k_mod1, DMR_MIC_GAIN));
	count(gd77_c6k_dmr_rx(&r.modem));
	gd77_dmr_enter();
}
#endif

// AT1846S 0x44 low byte: the calibration's receive volume in FM; in DMR the level into the HR_C6000 (rf_gd77.c)
static void rx_volume(uint32_t hz)
{
	if (r.mode == RADIO_MODE_DMR) {
		count(gd77_at1846s_mode(&r.rf, true));
		return;
	}
	gd77_cal_point_t cal;
	(void)gd77_cal_at(hz, &cal);
	count(at1846s_set_rx_volume(&r.rf, cal.rx_dac_gain, cal.rx_volume));
}

static void set_mode(radio_mode_t mode)
{
#if CONFIG_DMR
	radio_mode_t prev = r.mode;
	r.mode = mode;
	if (mode == RADIO_MODE_DMR) {
		count(at1846s_set_mode(&r.rf, AT1846S_MODE_DMR));
		rx_volume(r.rx_hz);
		if (prev != RADIO_MODE_DMR) {
			dmr_enter();
		}
	} else {
		if (prev == RADIO_MODE_DMR) {
			dmr_disarm();
			gd77_dmr_leave();
			rf_resync();
			r.tx_on = false;
		}
		count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
		count(gd77_at1846s_mode(&r.rf, false));
		rx_volume(r.rx_hz);
		if (!r.tx_on) {
			fm_rx_mode();
		}
	}
	apply_rx_tone();
	speaker_apply();	// PTC5 and PTC6 follow the mode
#else
	(void)mode;	// FM only in this build
	r.mode = RADIO_MODE_FM;
#endif
}

// The calibration's receive values for the frequency and bandwidth: the block's, or the fallbacks without one, so
// a band without a valid block doesn't keep the other band's values. The squelch base (sq_open) isn't applied: the
// core's squelch works on RSSI and noise
static void apply_rx_cal(uint32_t hz, at1846s_bw_t bw)
{
	gd77_cal_point_t cal;
	(void)gd77_cal_at(hz, &cal);
	rx_volume(hz);
	count(at1846s_write(&r.rf, 0, 0x48, cal.sq_reg[bw][0]));
	count(at1846s_write(&r.rf, 0, 0x60, cal.sq_reg[bw][1]));
	count(at1846s_write(&r.rf, 0, 0x3F, cal.sq_reg[bw][2]));
}

static void tone_restore(void);

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone)
{
	if (!board_in_band(hz, false)) {
		return false;
	}
	tone_restore();
	bool same = r.rx_valid && hz == r.rx_hz && bw == r.rx_bw;
	if (r.mode == RADIO_MODE_DMR) {
		dmr_disarm();
	}
	// Back from our DMR transmission on the same channel: the burst switch already put the AT1846S in RX on hz and
	// the receive path on (the glue's flag). A retune now (idle, synthesizer words, RX) would hit a reply that comes
	// in the next frame, 30 ms after our last burst
	bool back = gd77_dmr_rf_on_rx() && same && r.mode == RADIO_MODE_DMR && !r.rf_rx_pending && !r.asleep;
	r.asleep = false;
	r.rx_hz = hz;
	r.rx_bw = bw;
	r.rx_tone = rx_tone != NULL ? *rx_tone : (subtone_t){ TONE_NONE, 0 };
	r.rx_valid = true;

	at1846s_bw_t abw = rf_bw(bw);
	count(at1846s_set_bandwidth(&r.rf, abw));
	count(at1846s_set_mode(&r.rf, r.mode == RADIO_MODE_DMR ? AT1846S_MODE_DMR : AT1846S_MODE_FM));
	apply_rx_tone();
	apply_rx_cal(hz, abw);
	seq_t c = { .hz = hz, .band = gd77_rf_band(hz) };
	if (back) {
		static const uint8_t keep[] = {
			GD77_RF_TX_EN_OFF, GD77_RF_RAMP_DOWN, GD77_RF_TX_PATH_OFF, GD77_RF_RX_PATH_ON,
		};
		run_seq(SEQ(keep), &c);	// gd77_rf_rx_seq without the tune and the chip's RX state
	} else {
		run_seq(SEQ(gd77_rf_rx_seq), &c);
	}
	r.rf_isr_dirty = false;
	r.rf_rx_pending = false;

	if (r.mode == RADIO_MODE_FM) {
		fm_rx_mode();
	} else if (!same) {
		// New channel: the receiver searches again. Back from our own transmission on the same channel the engine
		// has already restarted it, or kept a repeater's timing
		gd77_dmr_rx_restart();
	}
	r.tx_on = false;
	return true;
}

#if CONFIG_FM_FLAT
// Flat receive (hal_audio_tap_t fm_rx_flat_*): the discriminator's samples reach the MCU through the HR_C6000, which gets
// them from the AT1846S only in the DMR set-up (rx_volume, PTC5 low). So the board goes to DMR on the channel with the
// slot engine halted under the tap, while the core still sees an FM channel; off puts the FM channel back
bool gd77_flat_rx(bool on)
{
	static radio_bw_t bw;
	static subtone_t tone;
	static bool is_on;
	if (on) {
		if (is_on || r.mode != RADIO_MODE_FM || r.tx_on || !r.rx_valid) {
			return false;
		}
		bw = r.rx_bw;
		tone = r.rx_tone;
		set_mode(RADIO_MODE_DMR);
		is_on = rx(r.rx_hz, RADIO_BW_12K5, NULL) && gd77_tap_start();
		if (is_on) {
			return true;
		}
	} else if (!is_on) {
		return false;
	}
	is_on = false;
	gd77_tap_stop();
	set_mode(RADIO_MODE_FM);
	(void)rx(r.rx_hz, bw, &tone);
	return !on;
}
#endif

#if CONFIG_GD77_TX
// The calibration's transmit values: the AT1846S gains, PA driver current and deviation (the tone deviation for the
// tone being sent), then the HR_C6000 modulation amplitude, bias and offset (the same in FM and DMR)
static void apply_tx_cal(const gd77_cal_point_t *cal, at1846s_bw_t bw, at1846s_tone_t tone)
{
	bool dcs = tone == AT1846S_TONE_DCS || tone == AT1846S_TONE_DCS_INV;
	at1846s_tx_cal_t a = {
		.pa_drv = cal->pa_drv,
		.mic_pga = cal->mic_pga,
		.voice_gain = cal->voice_gain,
		.gain_tx = cal->gain_tx,
		.fm_dev = cal->fm_dev[bw],
		.tone_dev = dcs ? cal->dcs_dev[bw] : cal->ctcss_dev[bw],
	};
	count(at1846s_set_tx_cal(&r.rf, &a));
	r.c6k_mod1 = cal->c6k_mod1;
	count(hrc_set_mod_gain(&r.modem, r.c6k_mod2, r.c6k_mod1));
	count(hrc6000_set_mod_bias(&r.modem, cal->c6k_bias, cal->c6k_offset));
}

// Transmit: refused unless the band allows it and the calibration has the frequency
static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone)
{
	if (!board_in_band(hz, true)) {
		r.diag.tx_refused++;
		return false;
	}
	gd77_cal_point_t cal;
	if (!gd77_cal_at(hz, &cal) || !cal.valid) {
		r.diag.tx_refused++;
		return false;	// never an uncalibrated drive
	}
	if (power >= GD77_CAL_POWER_LEVELS) {
		power = GD77_CAL_POWER_LEVELS - 1u;
	}
	uint8_t drive = cal.power_drive[power];
#if CONFIG_GD77_TX_DRIVE_PCT < 100
	// The bench cap (config.mk): a fraction of the low power drive for any power level
	drive = (uint8_t)(((uint32_t)cal.power_drive[0] * CONFIG_GD77_TX_DRIVE_PCT) / 100u);
#endif

	if (r.mode == RADIO_MODE_DMR) {
		// Arm only: the receiver stays on the RX frequency until our first burst. The per-burst switching
		// writes only the tuning registers, so the values set here hold for every burst
		apply_tx_cal(&cal, rf_bw(bw), AT1846S_TONE_NONE);
		r.dmr_tx_hz = hz;
		r.dmr_drive = drive;
		__DMB();
		r.dmr_armed = true;
		r.tx_on = true;
		return true;
	}

	uint16_t tone_value;
	at1846s_tone_t tone = rf_tone(tx_tone, &tone_value);
	hrc6000_fm_tx_t fm = {
		.uhf = gd77_rf_band(hz).uhf,
		.wide = bw == RADIO_BW_25K,
		.tone = tone == AT1846S_TONE_NONE ? HRC6000_TONE_NONE
			: tone == AT1846S_TONE_CTCSS ? HRC6000_TONE_CTCSS : HRC6000_TONE_DCS,
		.mod2 = r.c6k_mod2,
		.mod1 = cal.c6k_mod1,
		.ref_offset = 0,	// replaced by the calibration's bias and offset below
		.mic_gain = FM_MIC_GAIN,
	};
	count(hrc6000_set_mode_fm_tx(&r.modem, &fm));
	at1846s_bw_t abw = rf_bw(bw);
	count(at1846s_set_bandwidth(&r.rf, abw));
	count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
	count(at1846s_set_tx_tone(&r.rf, tone, tone_value));
	apply_tx_cal(&cal, abw, tone);
	seq_t c = { .hz = hz, .band = gd77_rf_band(hz), .chip_tx = AT1846S_STATE_FM_TX, .drive = drive };
	run_seq(SEQ(gd77_rf_tx_seq), &c);
	r.tx_on = true;
	return true;
}
#else
// Receive-only build: every transmission is refused
static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone)
{
	(void)hz;
	(void)bw;
	(void)power;
	(void)tx_tone;
	r.diag.tx_refused++;
	return false;
}
#endif

static void tx_off(void)
{
	tone_restore();
	if (r.mode == RADIO_MODE_DMR) {
		dmr_disarm();	// after DMR_EV_TX_DONE this only disarms; before it, the transmission is cut
		r.rf_isr_dirty = !r.rx_valid;	// rx() below retunes with forced writes; without it, resync here
		rf_resync();
	}
	k22f_pin_write(PIN_TX_EN, false);
	if (r.drive_now != 0) {
		ramp(r.drive_now, false);
	}
	lines_off(true);
	if (r.rx_valid) {
		subtone_t tone = r.rx_tone;
		(void)rx(r.rx_hz, r.rx_bw, &tone);
		return;
	}
	count(at1846s_set_tx_tone(&r.rf, AT1846S_TONE_NONE, 0));
	count(at1846s_set_state(&r.rf, AT1846S_STATE_IDLE));
	fm_rx_mode();
	r.tx_on = false;
}

// FM TX tones (the 1750 Hz burst, roger beep, Morse, DTMF; radio-features.md 3.7): the AT1846S tone generator as the
// voice source (at1846s_tonegen_start) with the HR_C6000 microphone input muted (4:0xE0 bit 6), as on the other
// AT1846S + HR_C6000 radios. Deviation, reg 0x59 bits 15:6: about 3.1 kHz peak there, for the burst and for a DTMF
// pair together (unverified on this radio: measure on a dummy load with CONFIG_GD77_TX)
#define TONE_DEV	0x1Cu
#define DTMF_DEV	0x1Cu

// Back from an FM TX tone: the microphone as the voice source again, the tone registers as they were
static void tone_restore(void)
{
	if (r.tone.hz == 0) {
		return;
	}
	uint8_t e0;
	count(at1846s_tonegen_stop(&r.rf, &r.tone));
	if (hrc_read(&r.modem, HRC_PAGE_SYS, 0xE0, &e0)) {
		count(hrc_write(&r.modem, HRC_PAGE_SYS, 0xE0, (uint8_t)(e0 | 0x40u)));
	}
}

// Only during FM TX; hz 0 ends the tone
static bool tone_start(uint16_t hz, uint16_t high, uint16_t dev)
{
	if (!r.tx_on || r.mode != RADIO_MODE_FM) {
		return false;
	}
	if (hz == 0) {
		tone_restore();
		return true;
	}
	uint8_t e0;
	if (hrc_read(&r.modem, HRC_PAGE_SYS, 0xE0, &e0)) {
		count(hrc_write(&r.modem, HRC_PAGE_SYS, 0xE0, (uint8_t)(e0 & ~0x40u)));	// microphone muted
	}
	count(at1846s_tonegen_start(&r.rf, &r.tone, hz, high, dev));
	return true;
}

static bool tx_tone(uint16_t hz)
{
	return tone_start(hz, 0, TONE_DEV);
}

#if CONFIG_DTMF
// tone1 the low tone, tone2 the high one. A new digit while one sounds only retunes
static bool tx_dtmf(char digit)
{
	uint16_t low = 0, high = 0;
	if (digit != 0 && !dtmf_pair(digit, &low, &high)) {
		return false;
	}
	return tone_start(low, high, DTMF_DEV);
}
#endif

// Morse keying of the tone: its deviation to 0 for key up, the microphone still muted so the gaps are silent
static bool tx_tone_key(bool down)
{
	if (!r.tx_on || r.mode != RADIO_MODE_FM || r.tone.hz == 0) {
		return false;
	}
	count(at1846s_tonegen_key(&r.rf, &r.tone, down ? TONE_DEV : 0x00u));
	return true;
}

// The DCS turn-off tail (at1846s_tx_tail); the core holds the carrier for it
static bool tx_tail(bool on)
{
	if (!r.tx_on || r.mode != RADIO_MODE_FM) {
		return false;
	}
	return at1846s_tx_tail(&r.rf, on);
}

#if CONFIG_APRS_AFSK && CONFIG_DMR
// APRS AFSK (afsk_gd77.c, docs/spec/aprs.md 5.2): the FM TX tone generator as for tx_tone, at hz with the deviation
// from level (50 = the tone deviation tx_tone uses); then the PIT interrupt retunes tone1 (reg 0x35) every symbol with
// single bus A writes (rf_isr_write: page 0, which the tone generator's writes leave selected)
bool gd77_afsk_begin(uint16_t hz, uint8_t level)
{
	if (!tx_tone(hz)) {
		return false;
	}
	uint32_t dev = (TONE_DEV * level + 25u) / 50u;
	count(at1846s_tonegen_key(&r.rf, &r.tone, (uint16_t)(dev > 0x3FFu ? 0x3FFu : dev)));
	r.afsk = true;
	return true;
}

// From the PIT interrupt: tone1 to hz. False when the write didn't happen
bool gd77_afsk_tone(uint16_t hz)
{
	return r.afsk && rf_isr_write(0x35, (uint16_t)(hz * 10u));
}

void gd77_afsk_end(void)
{
	if (r.afsk) {
		r.afsk = false;
		count(at1846s_write_force(&r.rf, 0, 0x35, (uint16_t)(r.tone.hz * 10u)));	// the interrupt wrote it behind
											// the driver's cache
		tone_restore();
	}
}
#endif

static void status(radio_status_t *st)
{
	if (gd77_dmr_tx_active() || r.afsk) {
		*st = r.last_status;	// keep bus A free for the per-burst switching and the AFSK tone switching
		return;
	}
	uint8_t rssi, noise;
	uint16_t flags, value;
	at1846s_tone_t type = rf_tone(&r.rx_tone, &value);
	if (!at1846s_read_signal(&r.rf, &rssi, &noise) || !at1846s_read_flags(&r.rf, &flags)) {
		count(false);
		st->rssi_dbm = -140;
		st->noise = 255;
		st->carrier = false;
		st->tone_ok = type == AT1846S_TONE_NONE;
		return;
	}
	r.diag.rssi = rssi;
	r.diag.noise = noise;
	st->rssi_dbm = gd77_rf_band(r.rx_hz).uhf ? (int16_t)(rssi - 151) : (int16_t)(-164 + rssi * 32 / 27);
	st->noise = noise;
	st->carrier = (flags & AT1846S_FLAG_SQ) != 0;
	st->tone_ok = at1846s_tone_match(flags, type);
	r.last_status = *st;
}

static void rx_sleep(bool sleep)
{
	if (r.mode != RADIO_MODE_FM || r.tx_on || !r.rx_valid || sleep == r.asleep) {
		return;
	}
	if (sleep) {
		count(at1846s_set_state(&r.rf, AT1846S_STATE_IDLE));
		lines_off(false);
		r.asleep = true;
	} else {
		subtone_t tone = r.rx_tone;
		(void)rx(r.rx_hz, r.rx_bw, &tone);
	}
}

void gd77_radio_diag(gd77_radio_diag_t *d)
{
	*d = r.diag;
	d->drive = r.drive_now;
	d->tx_build = CONFIG_GD77_TX != 0;
}

const hal_radio_t gd77_radio = {
	.mic_pcm_db = MIC_PCM_DB,
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
	.status = status,
	.audio = audio,
	.tx_tone = tx_tone,
	.tx_tone_key = tx_tone_key,
	.tx_tail = tx_tail,
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
	.rx_sleep = rx_sleep,
#if CONFIG_REF_TRIM
	.ref_trim = ref_trim,
#endif
};

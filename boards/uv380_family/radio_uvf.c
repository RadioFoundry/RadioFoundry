// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// UV380 family radio: AT1846S (I2C3) + HR_C6000 (bit-banged config SPI, voice SPI2) + RF path GPIOs + APC DAC +
// calibration. FM receive and transmit (docs/spec/hardware-dm1701.md 4-8, 12; docs/spec/modem-hrc6000.md 3, 8), and the
// RF side of DMR (modem-hrc6000.md 3.1, 4.3; hardware-dm1701.md 5.3, 6): set_mode(DMR) puts both chips in DMR and starts
// the slot engine (platform/stm32f4/hrc/dmr_glue.c); tx() in DMR only arms the per-burst keying (TX frequency and PA drive) and the PA
// then follows the bursts from the modem interrupts through uvf_rf_dmr_switch(), which writes AT1846S reg 0x30
// directly over I2C3 (never through the task-level driver and its cache, which is resynced when DMR TX ends).
// tx_off() in DMR belongs after DMR_EV_TX_DONE; called while a transmission runs it drops it.
//
// TX switching sequence (gotchas 3.5): the TX frequency is written with the receiver off (reg 0x30 idle, then the
// synthesizer words) and the chip goes straight from idle to FM TX, never through RX on. With this sequence the old
// on-air measurement found no offset, so UVF_TX_OFFSET_HZ_* default to 0. Measure the carrier with this exact
// sequence and put the measured correction there; do not copy the +3 kHz of the other sequence.
#include <stddef.h>
#include "config.h"
#include "uvf.h"
#include "pins.h"
#include "hal_time.h"
#include "hal_dtmf.h"
#include "audio/tone_synth/tone_synth.h"
#include "rf/at1846s/at1846s.h"
#include "modem/hrc6000/hrc6000.h"
#include "radio/ref_trim.h"
#include "radio/pa_keyup.h"
#include "radio/pa_sweep.h"
#include "modem/hrc_common/hrc6000_dmr.h"
#include "hrc/hrc_bus.h"
#include "hrc/i2s_pcm.h"
#include "dmr_uvf.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

// Measured TX carrier correction for the sequence above, per bandwidth (Hz, added to the TX frequency)
#define UVF_TX_OFFSET_HZ_12K5	0
#define UVF_TX_OFFSET_HZ_25K		0

#define UVF_POWER_TOP			0xFFu	// power_to_dac: any level past the last is the top one
#define DAC_MAX				4095u

#define UHF_MIN_HZ		300000000u
// The levels at Mic gain step 5 (hrc6000_mic_gain: 3 dB a step), as the init value 0xE4 = 0x27
#define FM_MIC_GAIN		7
#define DMR_MIC_GAIN		7
#define I2C_TRIES		3
#define I2C_TIMEOUT_MS		5
#define C6000_PWD_WAIT_MS	12	// at least 10 ms after PWD low before the first SPI access
#define RF_ISR_I2C_TIMEOUT_MS	2	// one reg 0x30 write from a modem ISR takes about 0.1 ms at 400 kHz
// The RF TX interrupt comes about 1.28 ms before the slot boundary, 2.53 ms before the burst's first symbol. Keyed at
// once, the PA cut the end of the inbound burst an SFR receives in the other slot; 0.6-1.2 ms later all measured the
// same, without a delay frames were lost. So the PA point's default is 1 ms after the interrupt
#define DMR_KEY_INT_AHEAD_US	2530u
#define DMR_KEY_MIN_US		30u	// the key timer's shortest step; closer points run together
// The PA is dropped this long after the RF TX interrupt (gotchas.md 3.4), at the burst's last symbol's end. Left to the
// timeslot interrupt, the carrier fell 1.7 ms after the last symbol, 0.45 ms into the next slot
#define PA_HOLD_US		(DMR_KEY_INT_AHEAD_US + 27500u)
// The earliest key-up point (radio/pa_keyup.h): the timer's first step after the interrupt
#define KEYUP_MAX_AHEAD_US	(DMR_KEY_INT_AHEAD_US - DMR_KEY_MIN_US)
// The key-up constants (docs/spec/pa-keyup.md): every level keyed at its drive 1 ms after the interrupt
static const pa_keyup_cfg_t keyup_cfg = PA_KEYUP_FIXED(DMR_KEY_INT_AHEAD_US - 1000u);

// Voice SPI2 (hardware-dm1701.md 4.3): PB13 SCK, PB14 MISO, PB15 MOSI (AF5), chip select PIN_C6000_VCS
#define VOICE_SPI_PINS		(GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15)


static struct {
	at1846s_t rf;
	hrc_t modem;
	radio_mode_t mode;
	bool tx_on;
	bool rx_valid;
	bool rx_uhf;
	uint32_t rx_hz;
	radio_bw_t rx_bw;
	subtone_t rx_tone;
	uint32_t bus_errors;	// I2C failures and failed chip operations since start (debug)
	uint32_t bus_clears;	// times the AT1846S held SDA and was clocked free (i2c_bus_clear)
	uvf_radio_diag_t diag;
	radio_status_t last_status;	// returned without bus traffic while DMR transmits
	uint16_t tone_hz;		// FM TX tone in place of the microphone (tx_tone), 0 = none
	uint16_t saved_59, saved_79;	// AT1846S tone deviation and tone select before the tone
	uint16_t saved_3a, saved_7a;	// AT1846S voice source (0x3A bits 14:12) and single tone enable before the tone
	bool asleep;			// rx_sleep(true): receiver off
	volatile bool afsk;		// APRS AFSK running (afsk_uvf.c): the TIM6 interrupt owns I2C3
	bool inject;			// FM TX audio from the MCU (fm_tx_inject) instead of the microphone
	volatile int8_t mic_offset_db;	// hal_radio_t.mic_gain: taken at the next FM TX start, DMR entry or DMR TX start

	// DMR per-burst keying (shared with the modem ISRs)
	volatile bool dmr_armed;	// tx() in DMR mode: TX frequency and drive known
	volatile uint32_t dmr_tx_hz;
	volatile uint16_t dmr_tx_r05;	// AT1846S 0x05 for the TX channel (at1846s_r05)
	volatile uint16_t rx_r05;	// and for the RX channel: a split channel can need another word
	volatile uint32_t dmr_drive;
	volatile bool dmr_uhf;
	volatile uint32_t rf_tuned_hz;	// what the AT1846S synthesizer holds, 0 unknown
	volatile uint32_t rx_tune_hz;	// the AT1846S receive frequency: rx_hz plus the DMR receive offset (uvf_dmr_rx_offset_hz)
	volatile bool rf_isr_dirty;	// the ISR wrote the AT1846S behind the task-level driver
	volatile bool rf_rx_pending;	// a back-to-RX write was skipped: retry at the next timeslot interrupt
	volatile uint8_t rf_page;	// AT1846S page last written to reg 0x7F, 0xFF unknown
	volatile int8_t rf_ref;		// calibrated HR_C6000 MOD1 offset (4:0x04) for the RX frequency
	volatile bool rf_direct;	// this burst was keyed without the idle step: 4:0x04 raised, the receiver not retuned
	bool (*sfr_repeats)(void);	// asked at each burst: an SFR repeats now, direct keying allowed (dmr_direct_query)
	volatile bool keyed_direct;	// the last burst went straight from RX (hal_radio_t.dmr_keying)
	volatile uint32_t keyed_n[2];	// bursts keyed through idle [0] and straight from RX [1] since boot
	volatile bool rf_key_pending;	// TIM7 runs this burst's key-up points
	pa_keyup_point_t key_pt[PA_KEYUP_POINTS];	// the transmission's, earliest first, set before it is armed
	pa_keyup_step_t key_st[PA_KEYUP_POINTS_MAX];	// and as TIM7's steps (pa_keyup_steps)
	uint8_t key_ns;
	pa_keyup_t ku;
	volatile uint8_t key_i;		// the next step
	volatile uint16_t key_base_us;	// the point the timer last counted from
	bool key_timed;		// this burst's drop is the timer's
	volatile uint32_t key_apc;	// the drive now: what the PA point keys with
	uint32_t rf_skipped, rf_unarmed, rf_rx_retries;
} r = { .rf_page = 0xFF };

static I2C_HandleTypeDef i2c3;
static DAC_HandleTypeDef dac;

static bool in_isr(void)
{
	return __get_IPSR() != 0;
}

static void count(bool ok)
{
	if (!ok) {
		r.bus_errors++;
	}
}

// --- AT1846S bus: I2C3 (hardware-dm1701.md 5.1) ---

static void i2c_setup(void)
{
	__HAL_RCC_I2C3_CLK_ENABLE();
	stm32_pin_af(PIN_PORT(PIN_I2C3_SCL), PIN_MASK(PIN_I2C3_SCL), GPIO_AF4_I2C3, true, GPIO_PULLUP);
	stm32_pin_af(PIN_PORT(PIN_I2C3_SDA), PIN_MASK(PIN_I2C3_SDA), GPIO_AF4_I2C3, true, GPIO_PULLUP);
	i2c3.Instance = I2C3;
	i2c3.Init.ClockSpeed = 400000;
	i2c3.Init.DutyCycle = I2C_DUTYCYCLE_2;
	i2c3.Init.OwnAddress1 = 0;
	i2c3.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
	i2c3.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
	i2c3.Init.OwnAddress2 = 0;
	i2c3.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
	i2c3.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
	HAL_I2C_Init(&i2c3);
}

// A transfer cut short in the middle of a read leaves the chip driving SDA low until it gets the rest of its clocks.
// The peripheral then sees a busy bus for good, and resetting it changes nothing: every transfer after it fails.
// Clock SCL by hand until the chip lets SDA go (nine pulses end any byte), then a stop (I2C-bus specification, bus
// clear). The lines are released through the pull-ups, never driven high
static void i2c_line(GPIO_TypeDef *port, uint16_t pin, bool high)
{
	if (high) {
		stm32_pin_in(port, pin, GPIO_PULLUP);
	} else {
		stm32_pin_out(port, pin, false, true);
	}
	hal_delay_us(10);
}

static void i2c_bus_clear(void)
{
	i2c_line(PIN_PORT(PIN_I2C3_SDA), PIN_MASK(PIN_I2C3_SDA), true);
	i2c_line(PIN_PORT(PIN_I2C3_SCL), PIN_MASK(PIN_I2C3_SCL), true);
	if (PIN_READ(PIN_I2C3_SDA)) {
		return;		// nothing holds it: the peripheral reset is enough
	}
	r.bus_clears++;
	for (int i = 0; i < 9 && !PIN_READ(PIN_I2C3_SDA); i++) {
		i2c_line(PIN_PORT(PIN_I2C3_SCL), PIN_MASK(PIN_I2C3_SCL), false);
		i2c_line(PIN_PORT(PIN_I2C3_SCL), PIN_MASK(PIN_I2C3_SCL), true);
	}
	i2c_line(PIN_PORT(PIN_I2C3_SCL), PIN_MASK(PIN_I2C3_SCL), false);	// a stop: SDA rises while SCL is high
	i2c_line(PIN_PORT(PIN_I2C3_SDA), PIN_MASK(PIN_I2C3_SDA), false);
	i2c_line(PIN_PORT(PIN_I2C3_SCL), PIN_MASK(PIN_I2C3_SCL), true);
	i2c_line(PIN_PORT(PIN_I2C3_SDA), PIN_MASK(PIN_I2C3_SDA), true);
}

// Task-level transfers from more than one task (the radio task's driver, the debug link's CHIP_REG): one at a time,
// so a retry's peripheral reset never lands in another task's transfer. ISR writes (rf_isr_write) don't take it
static SemaphoreHandle_t i2c_lock;

// One register transfer, the lock held in task context (i2c_xfer). Task context: up to 3 tries 1 ms apart, then the
// bus is cleared and the peripheral reset. ISR context: one try, and none at all while a task transfer owns the bus (skip, never wait)
static bool i2c_xfer_once(uint8_t reg, uint8_t *buf, bool write, bool isr)
{
	int tries = isr ? 1 : I2C_TRIES;
	for (int i = 0; i < tries; i++) {
		if (isr && HAL_I2C_GetState(&i2c3) != HAL_I2C_STATE_READY) {
			return false;
		}
		HAL_StatusTypeDef st = write
			? HAL_I2C_Mem_Write(&i2c3, AT1846S_I2C_ADDR << 1, reg, I2C_MEMADD_SIZE_8BIT, buf, 2, I2C_TIMEOUT_MS)
			: HAL_I2C_Mem_Read(&i2c3, AT1846S_I2C_ADDR << 1, reg, I2C_MEMADD_SIZE_8BIT, buf, 2, I2C_TIMEOUT_MS);
		if (st == HAL_OK) {
			return true;
		}
		if (i + 1 < tries) {
			hal_delay_ms(1);
		}
	}
	r.bus_errors++;
	if (!isr) {
		HAL_I2C_DeInit(&i2c3);
		i2c_bus_clear();
		i2c_setup();
	}
	return false;
}

static bool i2c_xfer(uint8_t reg, uint8_t *buf, bool write)
{
	bool isr = in_isr();
	bool lock = !isr && i2c_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if (lock) {
		xSemaphoreTake(i2c_lock, portMAX_DELAY);
	}
	bool ok = i2c_xfer_once(reg, buf, write, isr);
	if (lock) {
		xSemaphoreGive(i2c_lock);
	}
	return ok;
}

static bool rf_write(void *ctx, uint8_t reg, uint16_t val)
{
	uint8_t buf[2] = { (uint8_t)(val >> 8), (uint8_t)val };
	if (reg == 0x7F) {
		r.rf_page = 0xFF;	// unknown until the write is through (the modem ISRs only write on page 0)
	}
	bool ok = i2c_xfer(reg, buf, true);
	if (ok && reg == 0x7F) {
		r.rf_page = (uint8_t)val;
	}
	return ok;
}

// One AT1846S page 0 register write from a modem ISR (or with them masked): a single try, skipped when a task-level
// transfer owns I2C3 or the chip is on another page. Never touches the task-level driver's cache
static bool rf_isr_write(uint8_t reg, uint16_t val)
{
	if (r.rf_page != 0 || HAL_I2C_GetState(&i2c3) != HAL_I2C_STATE_READY) {
		return false;
	}
	uint8_t buf[2] = { (uint8_t)(val >> 8), (uint8_t)val };
	return HAL_I2C_Mem_Write(&i2c3, AT1846S_I2C_ADDR << 1, reg, I2C_MEMADD_SIZE_8BIT, buf, 2, RF_ISR_I2C_TIMEOUT_MS)
		== HAL_OK;
}

static bool rf_read(void *ctx, uint8_t reg, uint16_t *val)
{
	uint8_t buf[2];
	if (!i2c_xfer(reg, buf, false)) {
		return false;
	}
	*val = (uint16_t)((buf[0] << 8) | buf[1]);
	return true;
}

static const at1846s_bus_t rf_bus = { .write = rf_write, .read = rf_read, .delay_ms = hal_delay_ms, .ctx = NULL };

// --- HR_C6000 bus: bit-banged config SPI on PE2-PE5 (hardware-dm1701.md 4.2) ---

// The configuration port on PE2-PE5 and the voice port on SPI2 (PB13-PB15, AF5, chip select PIN_C6000_VCS): mode 2,
// PCLK1 / 8 = 4.5 MHz. The shared transfers (platform/stm32f4/hrc/hrc_bus.c) mask the modem interrupts around each
static const stm32_hrc_bus_cfg_t modem_cfg = {
	.port = GPIOE,
	.cs = PIN_MASK(PIN_C6000_CS), .clk = PIN_MASK(PIN_C6000_CLK), .mosi = PIN_MASK(PIN_C6000_MOSI),
	.miso = PIN_MASK(PIN_C6000_MISO),
	.voice_spi = SPI2, .voice_br = 2,
	.voice_cs_port = PIN_PORT(PIN_C6000_VCS), .voice_cs = PIN_MASK(PIN_C6000_VCS),
};
static hrc_bus_t modem_bus;

static void voice_spi_setup(void)
{
	stm32_pin_af(GPIOB, VOICE_SPI_PINS, GPIO_AF5_SPI2, false, GPIO_NOPULL);
	stm32_hrc_bus_init(&modem_cfg, &modem_bus);
}

// --- APC DAC and RF path GPIOs (hardware-dm1701.md 6, 7) ---

static void dac_setup(void)
{
	__HAL_RCC_DAC_CLK_ENABLE();
	stm32_pin_analog(PIN_PORT(PIN_APC_DAC), PIN_MASK(PIN_APC_DAC));
	dac.Instance = DAC1;
	HAL_DAC_Init(&dac);
	DAC_ChannelConfTypeDef ch = { .DAC_Trigger = DAC_TRIGGER_NONE, .DAC_OutputBuffer = DAC_OUTPUTBUFFER_ENABLE };
	HAL_DAC_ConfigChannel(&dac, &ch, DAC_CHANNEL_1);
	HAL_DAC_SetValue(&dac, DAC_CHANNEL_1, DAC_ALIGN_12B_R, 0);
	HAL_DAC_Start(&dac, DAC_CHANNEL_1);
}

static void apc_set(uint32_t value)
{
	HAL_DAC_SetValue(&dac, DAC_CHANNEL_1, DAC_ALIGN_12B_R, value > DAC_MAX ? DAC_MAX : value);
}

static void pa_off(void)
{
	PIN_WRITE(PIN_PA_EN2, false);
	PIN_WRITE(PIN_PA_EN1, false);
	PIN_WRITE(PIN_PA_BAND, false);
	apc_set(0);
}

static void rx_supply(bool on, bool uhf)
{
	PIN_WRITE(PIN_RX_UHF_5V, on && uhf);
	PIN_WRITE(PIN_RX_VHF_5V, on && !uhf);
}

// The PA drive set over the debug link for the next transmission (power calibration; hal_radio_t.tx_drive), 0 = the
// level's. Any task sets it; tx_off clears it
static volatile uint16_t drive_override;
// An FM transmission's top level drive at its frequency (hal_radio_t.tx_drive_top), 0 otherwise
static volatile uint16_t fm_top;

// Board power level -> DAC value from the four calibrated curves (power_uvf.h)
static uint32_t power_to_dac(const uvf_cal_point_t *cal, uint8_t level, bool uhf)
{
	const uvf_power_band_t *p = uvf_variant.power5 != NULL ? &uvf_variant.power5[uhf ? 1 : 0] : NULL;
	return uvf_level_drive(cal->power_dac, p, uvf_variant.upper[uhf ? 1 : 0], level);
}

// --- Helpers ---

static const band_t *find_band(uint32_t hz)
{
	for (uint8_t i = 0; i < board_band_count(); i++) {
		if (hz >= board.bands[i].lo_hz && hz <= board.bands[i].hi_hz) {
			return &board.bands[i];
		}
	}
	return NULL;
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

static at1846s_bw_t rf_bw(radio_bw_t bw)
{
	return bw == RADIO_BW_25K ? AT1846S_BW_25K : AT1846S_BW_12K5;
}

static void apply_rx_tone(void)
{
	uint16_t value;
	at1846s_tone_t type = rf_tone(&r.rx_tone, &value);
	count(at1846s_set_rx_tone(&r.rf, type, value));
}

// --- DMR per-burst RF switching (modem-hrc6000.md 4.3, hardware-dm1701.md 6): modem ISR context ---

// Back to RX after a burst. A direct burst comes back the same way: 4:0x04 to the calibrated value and the receiver
// straight on, no idle step (the synthesizer still holds the frequency, and an idle step makes it settle again, which
// cost an SFR the first and last frames of the inbound bursts: SDR bench, 2026-10-19)
static bool rf_to_rx(void)
{
	pa_off();
	r.rf_isr_dirty = true;
	if (r.rf_direct) {
		r.rf_direct = false;
		(void)hrc_write(&r.modem, 4, 0x04, (uint8_t)r.rf_ref);
		rx_supply(true, r.rx_uhf);
		if (rf_isr_write(0x30, at1846s_state_value(rf_bw(r.rx_bw), AT1846S_STATE_RX))) {
			r.rf_rx_pending = false;
			return true;
		}
		r.rf_rx_pending = true;	// the retry takes the idle sequence below
		r.rf_skipped++;
		return false;
	}
	// Through idle: transmitter off first, the RX frequency, then the RX supply and the receiver on. Straight from
	// DMR TX to RX on (one 0x30 write) after an idle-entered burst left the receiver about 3 kHz off (inbound
	// bursts lost, HIL 2026-10-12), and the receiver stayed on the TX frequency where RX != TX
	uint16_t idle = at1846s_state_value(rf_bw(r.rx_bw), AT1846S_STATE_IDLE);
	bool ok = rf_isr_write(0x30, idle);
	if (ok && r.rf_tuned_hz != r.rx_tune_hz) {
		uint32_t word = at1846s_freq_word(r.rx_tune_hz);
		r.rf_tuned_hz = 0;
		ok = (r.dmr_tx_r05 == r.rx_r05 || rf_isr_write(0x05, r.rx_r05))	// the RX channel's mode word back
			&& rf_isr_write(0x29, (uint16_t)((word >> 16) & 0x3FFFu)) && rf_isr_write(0x2A, (uint16_t)(word & 0xFFFFu));
		if (ok) {
			r.rf_tuned_hz = r.rx_tune_hz;
		}
	}
	rx_supply(true, r.rx_uhf);
	if (ok && rf_isr_write(0x30, at1846s_state_value(rf_bw(r.rx_bw), AT1846S_STATE_RX))) {
		r.rf_rx_pending = false;
		return true;
	}
	r.rf_rx_pending = true;
	r.rf_skipped++;
	return false;
}

// Key one burst: the AT1846S to DMR TX, then the PA
static bool rf_key(void)
{
	if (!r.dmr_armed) {
		r.rf_unarmed++;
		return false;
	}
	uint32_t hz = r.dmr_tx_hz;
	r.rf_isr_dirty = true;
	int8_t ref;
	// Direct only for an SFR role: its fixed MOD1 correction left the carrier 178-554 Hz low on two DM-1701s at 433.45
	// MHz (measured on an SDR), enough for a hotspot to reject the call; through idle the carrier is right
	if ((r.sfr_repeats != NULL) && r.sfr_repeats() && !r.rf_rx_pending && hz == r.rx_hz && r.rf_tuned_hz == r.rx_tune_hz &&
	    uvf_direct_tx_ref(hz, r.rf_ref, (int32_t)(r.rx_tune_hz - hz), &ref)) {	// the DMR receive offset
		// Direct (SFR, simplex): the receiver on the TX frequency goes straight to DMR TX, which puts the carrier
		// about 3.07 kHz low; the raised MOD1 offset puts it back (uvf_direct_tx_ref)
		if (!rf_isr_write(0x30, at1846s_state_value(rf_bw(r.rx_bw), AT1846S_STATE_DMR_TX))) {
			r.rf_skipped++;
			return false;
		}
		(void)hrc_write(&r.modem, 4, 0x04, (uint8_t)ref);
		r.rf_direct = true;
		r.keyed_direct = true;
		r.keyed_n[1]++;
		goto pa;
	}
	// Otherwise tune with the receiver off, then straight to TX (gotchas 3.5): a frequency write applies only coming
	// out of idle. The extra writes cost about 0.25 ms per burst
	uint32_t word = at1846s_freq_word(hz);
	r.rf_tuned_hz = 0;
	r.keyed_direct = false;
	r.keyed_n[0]++;
	bool ok = rf_isr_write(0x30, at1846s_state_value(rf_bw(r.rx_bw), AT1846S_STATE_IDLE))
		&& (r.dmr_tx_r05 == r.rx_r05 || rf_isr_write(0x05, r.dmr_tx_r05))	// the TX channel's mode word
		&& rf_isr_write(0x29, (uint16_t)((word >> 16) & 0x3FFFu))
		&& rf_isr_write(0x2A, (uint16_t)(word & 0xFFFFu));
	if (ok) {
		r.rf_tuned_hz = hz;
	}
	ok = ok && rf_isr_write(0x30, at1846s_state_value(rf_bw(r.rx_bw), AT1846S_STATE_DMR_TX));
	if (!ok) {
		r.rf_skipped++;
		return false;	// no RF without the AT1846S in TX: leave the PA off
	}
pa:
	r.rf_rx_pending = false;
	rx_supply(false, false);	// the RX pre-amps off while the PA is up (hardware-dm1701.md 6)
	apc_set(r.key_apc);
	PIN_WRITE(PIN_PA_EN1, true);
	PIN_WRITE(PIN_PA_BAND, r.dmr_uhf);
	PIN_WRITE(PIN_PA_EN2, true);
	return true;
}

// TIM7 at 1 MHz steps through the burst's key-up points, at the modem interrupts' priority (they share I2C3 and never
// preempt each other). It counts on from each point's update, so a point's own work (the PA point's I2C writes take
// 0.1-0.35 ms) doesn't delay the ones after it
static void key_timer_setup(void)
{
	__HAL_RCC_TIM7_CLK_ENABLE();
	TIM7->CR1 = 0;
	TIM7->PSC = (uint16_t)(2u * HAL_RCC_GetPCLK1Freq() / 1000000u - 1u);
	TIM7->ARR = 0xFFFFu;
	TIM7->EGR = TIM_EGR_UG;		// load the prescaler
	TIM7->SR = 0;
	TIM7->DIER = TIM_DIER_UIE;
	HAL_NVIC_SetPriority(TIM7_IRQn, 5, 0);
	HAL_NVIC_EnableIRQ(TIM7_IRQn);
}

static void key_timer_stop(void)
{
	TIM7->CR1 = 0;
	TIM7->SR = 0;
	r.rf_key_pending = false;
}

// One key-up point (radio/pa_keyup.h). false: the PA didn't key, the rest of the burst's points are dropped
static bool key_point(uint8_t kind)
{
	switch (kind) {
	case PA_KEYUP_PT_BOOST:
		r.key_apc = r.ku.boost;
		break;
	case PA_KEYUP_PT_PA:
		if (!rf_key()) {	// disarmed meanwhile: counted unarmed, nothing keyed
			apc_set(0);
			return false;
		}
		return true;
	default:
		r.key_apc = r.ku.drive;
		break;
	}
	apc_set(r.key_apc);
	return true;
}

void TIM7_IRQHandler(void)
{
	TIM7->ARR = 0xFFFFu;	// count on from this update while the points run: a short step must not come round again
	TIM7->SR = 0;
	if (!r.rf_key_pending) {
		TIM7->CR1 = 0;
		return;
	}
	if (r.key_i >= r.key_ns) {	// the burst is over: the PA off; the timeslot interrupt does the rest (rf_to_rx)
		key_timer_stop();
		pa_off();
		return;
	}
	for (;;) {
		uint8_t i = r.key_i;
		for (uint8_t p = i != 0u ? r.key_st[i - 1u].end : 0u; p < r.key_st[i].end; p++) {
			if (!key_point(r.key_pt[p].kind)) {
				key_timer_stop();
				return;
			}
		}
		r.key_i = ++i;
		if (i >= r.key_ns) {
			if (!r.key_timed) {	// keyed once for the whole transmission: its end drops the PA
				key_timer_stop();
				return;
			}
			// The PA drop, PA_HOLD_US after the interrupt
			TIM7->ARR = PA_HOLD_US - (DMR_KEY_INT_AHEAD_US - r.key_base_us) - 1u;
			return;
		}
		// From the last update; a step already due goes now
		uint32_t step = pa_keyup_step_wait(r.key_base_us, r.key_st[i].us, TIM7->CNT, DMR_KEY_MIN_US);
		if (step != 0u) {
			TIM7->ARR = step - 1u;
			r.key_base_us = r.key_st[i].us;
			return;
		}
	}
}

// The RF TX interrupt starts the burst's key-up points and, after them, the PA drop PA_HOLD_US later (not for a split
// duplex BS outbound, keyed once for all its slots; the engine
// counts the burst as keyed from here); the timeslot interrupt more than 20 ms later puts the receiver back, and
// drops the PA if the timer hasn't (points still pending included)
bool uvf_rf_dmr_switch(bool tx)
{
	if (!tx) {
		key_timer_stop();
		return rf_to_rx();
	}
	if (!r.dmr_armed) {
		r.rf_unarmed++;
		return false;
	}
	uint16_t first = r.key_st[0].us;	// no earlier than DMR_KEY_MIN_US after the interrupt
	uint32_t until;
	// a BS outbound or the air interface's continuous transmission keys once: its end drops the PA
	r.key_timed = !stm32_hrc_dmr_bs_boundary_us(&until) && !stm32_hrc_dmr_tx_continuous();
	TIM7->CR1 = 0;
	TIM7->CNT = 0;
	TIM7->ARR = (uint32_t)(DMR_KEY_INT_AHEAD_US - first) - 1u;
	TIM7->SR = 0;
	r.key_i = 0;
	r.key_base_us = first;
	r.key_apc = r.dmr_drive;
	r.rf_key_pending = true;
	TIM7->CR1 = TIM_CR1_CEN;
	return true;
}

void uvf_rf_dmr_service(void)
{
	if (r.rf_rx_pending) {
		r.rf_rx_retries++;
		(void)rf_to_rx();	// the whole sequence again (it clears rf_rx_pending); a key pending stays
	}
}

void uvf_rf_dmr_counters(uint32_t *skipped, uint32_t *unarmed, uint32_t *rx_retries)
{
	*skipped = r.rf_skipped;
	*unarmed = r.rf_unarmed;
	*rx_retries = r.rf_rx_retries;
}

static void dmr_tx_end(void);

#if CONFIG_AIR
// The FM copy through the AT1846S: flat to about 2.75 kHz, and to 3.1 kHz with this measured inverse
static const int16_t copy_eq[8] = { -761, 2381, -8041, 23898, -2859, 1761, -113, 117 };
const hal_baseband_t uvf_copy = STM32_HRC_BASEBAND(3100u, copy_eq, 8, 3);
#endif

// The shared DMR glue's view of this board: the modem's interrupt lines are PC0-PC2
static const stm32_hrc_dmr_board_t dmr_board = {
	.int_port = GPIOC,
	.rf_switch = uvf_rf_dmr_switch,
	.ts_service = uvf_rf_dmr_service,
	.rf_counters = uvf_rf_dmr_counters,
	.tx_end = dmr_tx_end,
#if CONFIG_AIR
	// The AT1846S's DMR set-up gives the HR_C6000 the low-frequency baseband with its audio filters off
	// (hardware-dm1701.md, Air interface)
	.air_tap = &uvf_copy,
#if defined(RFOUNDRY_POWER_10W) && RFOUNDRY_POWER_10W
	// The MD-UV390 Plus 10 W's records with a sync detection don't hold the sync where the driver reads it, so P25
	// lost every unit after the first two (hardware-mduv380.md 3.1): it receives through the FM copy only
	.air_rx_copy = true,
#endif
	// P25 and NXDN checked on air both ways on a radio of the family (hardware-dm1701.md, Air interface): the same
	// chips and code on every one
	.air_verified = true,
#endif
	// rf_to_rx() puts the AT1846S on the RX frequency after every burst and rf_key() back on TX for the next, so the
	// slots between hear the repeater's outbound on a split channel too
	.listen_split = true,
};

// Stop per-burst keying (task level): disarm, drop a transmission still running, PA off
static void dmr_disarm(void)
{
	r.dmr_armed = false;
	key_timer_stop();
	if (stm32_hrc_dmr_tx_active()) {
		stm32_hrc_dmr_tx_drop();
	}
	pa_off();
}

// The AT1846S again as the task-level driver believes it: the modem ISRs may have retuned it and switched reg 0x30
static void rf_resync(void)
{
	if (!r.rf_isr_dirty) {
		return;
	}
	r.rf_isr_dirty = false;
	r.rf_rx_pending = false;
	if (r.rf_direct) {	// a transmission cut during a direct burst: the MOD1 offset back to the calibrated value
		r.rf_direct = false;
		count(hrc_write(&r.modem, 4, 0x04, (uint8_t)r.rf_ref));
	}
	if (r.rx_valid) {
		count(at1846s_set_freq(&r.rf, r.rx_tune_hz, r.rx_hz));	// forced writes of 0x30 (idle), 0x05, 0x29, 0x2A
		r.rf_tuned_hz = r.rx_tune_hz;
	}
	count(at1846s_set_state(&r.rf, r.rx_valid ? AT1846S_STATE_RX : AT1846S_STATE_IDLE));	// forced
}

// The chip in FM receive: its line out plays its own FM audio and no I2S PCM, so a beep goes through its prompt FIFO
// (i2s_pcm.c, modem-hrc6000.md 8). Off before a DMR set-up or a transmission, on after the FM receive rows
static void fifo_fm(bool on)
{
	stm32_i2s_pcm_fm_chip(on ? &r.modem : NULL);
}

// HR_C6000 into DMR (modem-hrc6000.md 3.1) with the DMR modulation pair for the frequency, then the slot engine
static void dmr_enter(void)
{
	uvf_cal_point_t cal;
	uvf_cal_at(r.rx_valid ? r.rx_hz : board.bands[0].lo_hz, &cal);	// on false it fills safe defaults
#if CONFIG_DMR
	count(hrc6000_dmr_enter(&r.modem, cal.dmr_i, cal.dmr_q, hrc6000_mic_gain(DMR_MIC_GAIN, r.mic_offset_db)));
#endif
	stm32_hrc_dmr_enter();
}

// --- hal_radio_t ---

// The speaker serves two requests: the core's FM squelch (audio(), radio task) and DMR voice PCM
// (uvf_speaker_pcm(), from the audio task's block callback or the radio task). The amp is on for either; while
// PCM plays the FM feed-through (4:0x36) is off and the HR_C6000 codec DAC drives the line out. A mutex keeps the two
// callers' register and pin writes from interleaving.
static bool audio_wanted;	// the core wants the FM speaker on
static bool pcm_wanted;		// DMR voice PCM is playing
static bool volume_zero = false;	// knob at the bottom: silent (the lowest gain, -31 dB, is still audible)
static bool fm_muted;		// the core's speaker_mute: FM silent, its feed-through (and APRS's I2S copy) kept
static SemaphoreHandle_t speaker_lock;

// HR_C6000 codec set for PCM playback: DAC to the line out (4:0xE2 bit 1), and in DMR the codec under MCU control
// (4:0xE0 = 0xC9) with the I2S mode bits of 4:0x22 (0x06, as at init and in the 0x86 TX start) kept set
static void pcm_codec_on(void)
{
	uint8_t v;
	if (hrc_read(&r.modem, 4, 0xE2, &v) && (v & 0x02u) == 0) {
		count(hrc_write(&r.modem, 4, 0xE2, (uint8_t)(v | 0x02u)));
	}
	if (r.mode == RADIO_MODE_DMR) {
		count(hrc_write(&r.modem, 4, 0xE0, 0xC9));
		if (hrc_read(&r.modem, 4, 0x22, &v) && (v & 0x06u) != 0x06u) {
			count(hrc_write(&r.modem, 4, 0x22, (uint8_t)(v | 0x06u)));
		}
	}
}

static void speaker_apply(void)
{
	bool locked = speaker_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if (locked) {
		xSemaphoreTake(speaker_lock, portMAX_DELAY);
	}
	bool pcm = pcm_wanted;
	bool fm = audio_wanted && !pcm;
	bool on = ((fm && !fm_muted) || pcm) && !volume_zero;
	// The FM feed-through also gates the FM audio on the I2S stream that APRS receive reads (hardware-dm1701.md
	// 21.3.1), so it follows the core's request, not the knob or the mute: at volume zero or muted only the amp is off
	count(hrc6000_fm_audio(&r.modem, fm));	// FM feed-through only for FM; PCM comes from the codec DAC
	if (on) {
		if (pcm) {
			pcm_codec_on();
		}
		PIN_WRITE(PIN_RX_AUDIO_MUX, true);	// HR_C6000 line out to the amp
		PIN_WRITE(PIN_AMP_EN, true);
		PIN_WRITE(PIN_SPK_MUTE, false);
	} else {
		PIN_WRITE(PIN_SPK_MUTE, true);
		PIN_WRITE(PIN_AMP_EN, false);
	}
	if (locked) {
		xSemaphoreGive(speaker_lock);
	}
}

static void audio(bool on)
{
	audio_wanted = on;
	speaker_apply();
}

static void speaker_mute(bool mute)
{
	fm_muted = mute;
	speaker_apply();
}

#if CONFIG_DMR
// Overrides the fallback in audio_uvf.c (hal_audio_t.speaker_pcm)
void uvf_speaker_pcm(bool on)
{
	if (on == pcm_wanted) {
		return;
	}
	pcm_wanted = on;
	speaker_apply();
}
#endif

static void init(void)
{
	if (speaker_lock == NULL) {
		speaker_lock = xSemaphoreCreateMutex();
	}
	if (i2c_lock == NULL) {
		i2c_lock = xSemaphoreCreateMutex();
	}
	PIN_WRITE(PIN_MIC_POWER, true);		// kept on in RX and TX (4.5: some speaker-mics see false PTT without bias)
	rx_supply(false, false);
	dac_setup();
	pa_off();
	i2c_setup();
	voice_spi_setup();

	PIN_WRITE(PIN_C6000_PWD, false);	// the HR_C6000 wakes while the AT1846S initializes
	uint32_t pwd_ms = hal_millis();

	at1846s_attach(&r.rf, &rf_bus);
	static at1846s_spur_cfg_t spur = { .step_r05 = AT1846S_R05_26M };	// the family's 26 MHz reference
	spur.step_hz = uvf_variant.rf_spur_step_hz;
	spur.spurs = uvf_variant.rf_spurs;
	spur.spurs_n = uvf_variant.rf_spurs_n;
	at1846s_set_spurs(&r.rf, &spur);
	count(at1846s_init(&r.rf));

	while ((uint32_t)(hal_millis() - pwd_ms) < C6000_PWD_WAIT_MS) {
		hal_delay_ms(1);
	}
	hrc6000_attach(&r.modem, &modem_bus);
	count(hrc6000_power_on_init(&r.modem, hrc6000_mic_gain(DMR_MIC_GAIN, r.mic_offset_db)));
	count(at1846s_init_finish(&r.rf));

	r.mode = RADIO_MODE_FM;
	count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
	count(hrc6000_set_mode_fm_rx(&r.modem));
	fifo_fm(true);
	audio(false);
	r.diag.c6000_ok = hrc_read(&r.modem, 4, 0x10, &r.diag.c6000_r10);
	stm32_hrc_dmr_init(&r.modem, &dmr_board);
	key_timer_setup();
#if CONFIG_DMR
	pa_keyup_init(&keyup_cfg, KEYUP_MAX_AHEAD_US, DAC_MAX);
#endif
}

// The AT1846S receive frequency for a channel on hz in the current mode: DMR receives below it (5.13)
static uint32_t rx_tune(uint32_t hz)
{
	return (uint32_t)((int32_t)hz + (r.mode == RADIO_MODE_DMR ? uvf_dmr_rx_offset_hz(hz) : 0));
}

// A receiver still on the other mode's frequency onto rx_tune_hz (set_mode)
static void rx_retune(void)
{
	if (r.rx_valid && !r.tx_on && !r.asleep && r.rf_tuned_hz != r.rx_tune_hz) {
		count(at1846s_set_freq(&r.rf, r.rx_tune_hz, r.rx_hz));
		count(at1846s_set_state(&r.rf, AT1846S_STATE_RX));
		r.rf_tuned_hz = r.rx_tune_hz;
	}
}

static void set_mode(radio_mode_t mode)
{
	radio_mode_t prev = r.mode;
	r.mode = mode;
	fifo_fm(false);
	if (r.rx_valid) {
		r.rx_tune_hz = rx_tune(r.rx_hz);	// the receive offset follows the mode, not only the next rx()
	}
	if (mode == RADIO_MODE_DMR) {
		count(at1846s_set_mode(&r.rf, AT1846S_MODE_DMR));
		if (prev != RADIO_MODE_DMR) {
			dmr_enter();
			rx_retune();
		}
	} else {
		if (prev == RADIO_MODE_DMR) {
			dmr_disarm();
			stm32_hrc_dmr_leave();
			rf_resync();	// retunes only after DMR bursts; rx_retune below otherwise
			r.tx_on = false;
			uvf_backlight_tx(false);
		}
		count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
		rx_retune();
		if (!r.tx_on) {
			count(hrc6000_set_mode_fm_rx(&r.modem));
			fifo_fm(true);
		}
	}
	apply_rx_tone();	// the mode table rewrote reg 0x3A
}

// Back from an FM TX tone (tx_tone): the microphone as the voice source again, the tone registers as they were
static void tone_restore(void)
{
	if (r.tone_hz == 0) {
		return;
	}
	uint8_t e0;
	count(at1846s_modify(&r.rf, 0, 0x3A, 0x8FFF, (uint16_t)(r.saved_3a & 0x7000u)));	// voice source back
	count(at1846s_write(&r.rf, 0, 0x7A, r.saved_7a));
	count(at1846s_write(&r.rf, 0, 0x59, r.saved_59));
	count(at1846s_write(&r.rf, 0, 0x79, r.saved_79));
	if (hrc_read(&r.modem, 4, 0xE0, &e0)) {
		count(hrc_write(&r.modem, 4, 0xE0, (uint8_t)(e0 | 0x40u)));
	}
	r.tone_hz = 0;
}

#if UVF_PWM_AUDIO
#if CONFIG_DTMF
static bool dtmf_on;		// the injection is DTMF's (tx_dtmf); inject_stop ends it
#endif

// FM TX audio from the MCU (hardware-dm1701.md 21.3.1, "PWM audio on PC8"): PWM on PC8 reaches the HR_C6000's
// differential microphone input, so MIC_P / MIC_N (4:0xE0 bits 1-2) go on and the microphone (LINEIN1, bit 6) off.
// The chip's FM chain does the rest as for the microphone: pre-emphasis, limiter, sub-audio tone. The mode tables
// rewrite 0xE0 at the next rx(), which ends the injection (inject_stop)
static void inject_stop(void)
{
	if (!r.inject) {
		return;
	}
	r.inject = false;
#if CONFIG_DTMF
	dtmf_on = false;
#endif
	uvf_pwm_audio(NULL);
	uint8_t e0;
	if (hrc_read(&r.modem, 4, 0xE0, &e0)) {
		count(hrc_write(&r.modem, 4, 0xE0, (uint8_t)((e0 | 0x40u) & ~0x06u)));	// the microphone again
	}
	count(hrc_set_mic_gain(&r.modem, hrc6000_mic_gain(FM_MIC_GAIN, r.mic_offset_db)));	// at the user's level
}

bool uvf_fm_tx_inject(audio_tap_pull_t pull, audio_tap_mode_t mode)
{
	if (pull == NULL) {
		inject_stop();
		return true;
	}
	if (!r.tx_on || r.mode != RADIO_MODE_FM || mode != AUDIO_TAP_VOICE) {
		return false;	// flat (0x34's processing off) isn't offered: the PWM path stops at the codec's 3.5 kHz
	}
	uint8_t e0;
	if (!hrc_read(&r.modem, 4, 0xE0, &e0)) {
		count(false);
		return false;
	}
	uvf_pwm_audio(pull);
	count(hrc_write(&r.modem, 4, 0xE0, (uint8_t)((e0 & ~0x40u) | 0x06u)));
	count(hrc_set_mic_gain(&r.modem, FM_MIC_GAIN));	// the PWM level is scaled for this gain, not the user's Mic gain
	r.inject = true;
	return true;
}
#else
static void inject_stop(void)
{
}
#endif

// The reference trim (hal_radio_t.ref_trim): added to the calibrated HR_C6000 MOD1 offset, which pulls the reference
// oscillator, so receive and transmit move together (uvf_ref_trimmed)
static volatile int16_t trim_ppb;

#if CONFIG_REF_TRIM
// Taken at the next tune, so the RF chips' bus stays the radio task's: true asks the core for one
static bool ref_trim(int16_t ppb)
{
	trim_ppb = ppb;
	return true;
}
#endif

// Enter RX (hardware-dm1701.md 6): PA off first, RX supply for the band, AT1846S to RX, then the HR_C6000. keep (the
// end of a DMR transmission, dmr_tx_end): the burst switch already put the AT1846S in RX; on the same channel (registers
// as the driver's cache has them) its frequency and state stay as they are
static bool rx_set(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone, bool keep)
{
	if (find_band(hz) == NULL) {
		return false;
	}
	bool uhf = hz >= UHF_MIN_HZ;
	bool same = r.rx_valid && hz == r.rx_hz && bw == r.rx_bw;
	if (r.mode == RADIO_MODE_DMR) {
		dmr_disarm();
	}
	uint32_t tune = rx_tune(hz);
	bool back = keep && same && r.mode == RADIO_MODE_DMR && r.rf_tuned_hz == tune &&
		    !r.rf_rx_pending && !r.asleep;
	r.asleep = false;
	tone_restore();
	inject_stop();
	r.rx_hz = hz;
	r.rx_r05 = at1846s_r05(r.rf.spur, hz);
	r.rx_tune_hz = tune;
	r.rx_bw = bw;
	r.rx_tone = rx_tone != NULL ? *rx_tone : (subtone_t){ TONE_NONE, 0 };
	r.rx_uhf = uhf;
	r.rx_valid = true;

	pa_off();
	rx_supply(true, uhf);
	count(at1846s_set_bandwidth(&r.rf, rf_bw(bw)));
	count(at1846s_set_mode(&r.rf, r.mode == RADIO_MODE_DMR ? AT1846S_MODE_DMR : AT1846S_MODE_FM));
	if (!back) {
		count(at1846s_set_freq(&r.rf, tune, hz));
	}
	apply_rx_tone();
	if (!back) {
		count(at1846s_set_state(&r.rf, AT1846S_STATE_RX));
	}
	r.rf_tuned_hz = tune;
	r.rf_isr_dirty = false;
	r.rf_rx_pending = false;

	uvf_cal_point_t cal;
	uvf_cal_at(hz, &cal);	// on false it fills safe defaults
	int8_t ref = uvf_ref_trimmed(cal.ref_offset, trim_ppb);
	count(hrc6000_set_ref_offset(&r.modem, ref, false));
	r.rf_ref = ref;
	r.rf_direct = false;
	if (r.mode == RADIO_MODE_FM) {
		count(hrc6000_set_mode_fm_rx(&r.modem));
		fifo_fm(true);
	} else if (!same) {
		// New channel: the DMR modulation pair for it, and the receiver searches again (5.1). Back from our own
		// transmission on the same channel the engine has already restarted it, or kept a repeater's timing
		count(hrc_set_mod_gain(&r.modem, cal.dmr_i, cal.dmr_q));
		stm32_hrc_dmr_rx_restart();
	}
	r.tx_on = false;
	uvf_backlight_tx(false);
	return true;
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone)
{
	return rx_set(hz, bw, rx_tone, false);
}

// Enter FM TX (hardware-dm1701.md 6): RX supplies off, HR_C6000 FM TX, AT1846S tuned with the receiver off and
// switched straight to TX, APC drive, then PA enable 1, band select, PA enable 2
static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone)
{
	const band_t *band = find_band(hz);
	if (band == NULL || !band->tx) {
		return false;
	}
	// Without calibration at the TX frequency there is no drive that gives a known power: no TX, as on every board.
	// Before fifo_fm: a refusal leaves the receiver's beep path, so the deny tone plays
	uvf_cal_point_t cal;
	if (!uvf_cal_at(hz, &cal) || !cal.valid) {
		return false;
	}
	bool uhf = hz >= UHF_MIN_HZ;
	if (board.power_count > 0 && power >= board.power_count) {
		power = (uint8_t)(board.power_count - 1);
	}
	uint32_t drive = power_to_dac(&cal, power, uhf);
	if (drive_override != 0u) {
		drive = drive_override;
	}
	if (drive == 0u) {
		return false;	// rows too far apart for this level here: no drive gives a known power
	}
	fifo_fm(false);		// keyed: no beep from the speaker into the microphone

	if (r.mode == RADIO_MODE_DMR) {
		// Arm only: the receiver stays on the RX frequency (a repeater's slot timing is followed until our first
		// burst); each burst is keyed from the modem's RF TX interrupt (uvf_rf_dmr_switch)
		int32_t dmr_offset = bw == RADIO_BW_25K ? UVF_TX_OFFSET_HZ_25K : UVF_TX_OFFSET_HZ_12K5;
		count(hrc_set_mod_gain(&r.modem, cal.dmr_i, cal.dmr_q));
		count(hrc_set_mic_gain(&r.modem, hrc6000_mic_gain(DMR_MIC_GAIN, r.mic_offset_db)));
		r.dmr_tx_hz = (uint32_t)((int32_t)hz + dmr_offset);
		r.dmr_tx_r05 = at1846s_r05(r.rf.spur, hz);
		r.dmr_drive = drive;
		r.dmr_uhf = uhf;
		// The burst's key-up points from the cal table at the TX frequency (radio/pa_keyup.h)
		uint16_t top = (uint16_t)power_to_dac(&cal, UVF_POWER_TOP, uhf);
		const pa_keyup_cfg_t *kb = uvf_variant.keyup != NULL ? &uvf_variant.keyup[uhf ? 1 : 0] : &keyup_cfg;
		// The dead zone's anchor: the calibration's low row
		uint16_t ref = cal.power_dac[1];
#if CONFIG_DMR
		pa_keyup_select(kb);
		r.ku = pa_keyup_plan((uint16_t)drive, top, ref);
#else
		r.ku = pa_keyup_drives(kb, (uint16_t)drive, top, ref, DAC_MAX);
#endif
		r.key_ns = pa_keyup_steps(r.key_pt, pa_keyup_points(&r.ku, r.key_pt), DMR_KEY_INT_AHEAD_US, DMR_KEY_MIN_US,
					  r.key_st);
		__DMB();
		r.dmr_armed = true;
		r.tx_on = true;
		uvf_backlight_tx(true);
		return true;
	}

	uint16_t tone_value;
	at1846s_tone_t tone = rf_tone(tx_tone, &tone_value);
	int32_t offset = bw == RADIO_BW_25K ? UVF_TX_OFFSET_HZ_25K : UVF_TX_OFFSET_HZ_12K5;

	rx_supply(false, false);

	hrc6000_fm_tx_t fm = {
		.uhf = uhf,
		.wide = bw == RADIO_BW_25K,
		.tone = tone == AT1846S_TONE_NONE ? HRC6000_TONE_NONE
			: tone == AT1846S_TONE_CTCSS ? HRC6000_TONE_CTCSS : HRC6000_TONE_DCS,
		.mod2 = cal.fm_i,
		.mod1 = cal.fm_q,
		.ref_offset = uvf_ref_trimmed(cal.ref_offset, trim_ppb),
		.mic_gain = hrc6000_mic_gain(FM_MIC_GAIN, r.mic_offset_db),
	};
	count(hrc6000_set_mode_fm_tx(&r.modem, &fm));

	count(at1846s_set_bandwidth(&r.rf, rf_bw(bw)));
	count(at1846s_set_mode(&r.rf, AT1846S_MODE_FM));
	count(at1846s_set_tx_tone(&r.rf, tone, tone_value));
	count(at1846s_set_freq(&r.rf, (uint32_t)((int32_t)hz + offset), hz));
	count(at1846s_set_state(&r.rf, AT1846S_STATE_FM_TX));

	uvf_backlight_tx(true);	// the TX rate before the PA comes on
	fm_top = (uint16_t)power_to_dac(&cal, UVF_POWER_TOP, uhf);
	apc_set(drive);
	PIN_WRITE(PIN_PA_EN1, true);
	PIN_WRITE(PIN_PA_BAND, uhf);
	PIN_WRITE(PIN_PA_EN2, true);
	r.tx_on = true;
	return true;
}

// keep: as in rx_set
// PTT is up for the sub-audio tail: the microphone off, as for a TX tone, until the tail or the transmission ends
static bool tail_mic_off;

static void tail_mic(bool off)
{
	count(hrc_mic(&r.modem, !off));
	tail_mic_off = off;
}

static void tx_end(bool keep)
{
	if (tail_mic_off) {
		tail_mic(false);
	}
	if (r.mode == RADIO_MODE_DMR) {
		dmr_disarm();	// after DMR_EV_TX_DONE this only disarms; before it, the transmission is cut
		r.rf_isr_dirty = !r.rx_valid;	// rx() below retunes with forced writes; without it, resync here
		rf_resync();
	}
	fm_top = 0u;
	pa_off();
	inject_stop();
	if (r.rx_valid) {
		subtone_t tone = r.rx_tone;
		rx_set(r.rx_hz, r.rx_bw, &tone, keep);
		return;
	}
	count(at1846s_set_tx_tone(&r.rf, AT1846S_TONE_NONE, 0));
	count(at1846s_set_state(&r.rf, AT1846S_STATE_IDLE));
	count(hrc6000_set_mode_fm_rx(&r.modem));
	r.tx_on = false;
	fifo_fm(true);	// the chip is in FM receive now, whatever r.mode says, until rx() sets it up
	uvf_backlight_tx(false);
}

static void tx_off(void)
{
	tx_end(false);
	drive_override = 0u;
}

static uint16_t tx_drive_level(uint32_t hz, uint8_t level)
{
	uvf_cal_point_t cal;
	return uvf_cal_at(hz, &cal) && cal.valid ? (uint16_t)power_to_dac(&cal, level, hz >= UHF_MIN_HZ) : 0u;
}

static bool tx_drive(uint16_t drive)
{
	if (drive > DAC_MAX) {
		return false;
	}
	drive_override = drive;
	return true;
}

// The PA drive sweep (radio/pa_sweep.h): the APC DAC at once during an FM transmission; the drive stays where the
// sweep leaves it until the transmission ends
static uint16_t tx_drive_top(void)
{
	return fm_top;
}

static bool sweep_write(uint16_t drive)
{
	apc_set(drive);
	return true;
}

static bool tx_drive_now(uint16_t drive)
{
	return pa_sweep_gate(&fm_top, drive, DAC_MAX, sweep_write);
}

// stm32_hrc_dmr_board_t.tx_end: the burst switch left the AT1846S receiving
static void dmr_tx_end(void)
{
	tx_end(true);
}

static void status(radio_status_t *st)
{
	if (stm32_hrc_dmr_tx_active() || r.afsk) {
		*st = r.last_status;	// keep I2C3 free for the per-burst switching / the AFSK tone switching
		return;
	}
	uint8_t rssi, noise;
	uint16_t flags, value;
	at1846s_tone_t type = rf_tone(&r.rx_tone, &value);
	if (!at1846s_read_signal(&r.rf, &rssi, &noise) || !at1846s_read_flags(&r.rf, &flags)) {
		st->rssi_dbm = -140;
		st->noise = 255;
		st->carrier = false;
		st->tone_ok = type == AT1846S_TONE_NONE;
		return;
	}
	r.diag.rssi = rssi;
	r.diag.noise = noise;
	r.diag.flags = flags;
	// Field calibration constants (hardware-dm1701.md 5.9)
	st->rssi_dbm = r.rx_uhf ? (int16_t)(rssi - 151) : (int16_t)(-164 + rssi * 32 / 27);
	st->noise = noise;
	st->carrier = (flags & AT1846S_FLAG_SQ) != 0;
	st->tone_ok = at1846s_tone_match(flags, type);
	r.last_status = *st;
}

// Soft volume (hardware-dm1701.md 11.2, 17): the knob's 0..100 % maps linearly to -31..+31 HR_C6000 RX gain steps,
// which scale the PCM path (beeps, DMR voice) too
static int volume_gain_step(uint8_t percent)
{
	return (int)percent * 62 / 100 - 31;
}

// The level at the speaker of a fixed PCM tone at each of those gain steps, -31..+31, in tenths of a dB from step 0
// (measured, hardware-dm1701.md 11.2): about 0.77 dB a step over the whole range
static const int16_t rx_gain_db10[63] = {
	-243, -235, -227, -219, -211, -203, -195, -188, -180,
	-172, -164, -156, -148, -141, -133, -125, -117, -109,
	-101, -93, -86, -78, -70, -62, -54, -47, -39,
	-31, -23, -16, -8, 0, 9, 16, 24, 32,
	40, 48, 55, 62, 70, 78, 86, 93, 101,
	108, 116, 123, 131, 139, 146, 154, 162, 169,
	179, 186, 193, 201, 208, 216, 223, 231, 238,
};

static int16_t volume_db10(uint8_t percent)
{
	return rx_gain_db10[volume_gain_step(percent > 100 ? 100 : percent) + 31];
}

static void volume(uint8_t percent)
{
	// At the bottom the amp is off (speaker_apply), so the gain stays at unity: the I2S copy of the FM audio that
	// APRS receive reads is scaled by it too
	int db = percent == 0 ? 0 : volume_gain_step(percent);
	count(hrc6000_set_rx_gain(&r.modem, (int8_t)db));
	if ((percent == 0) != volume_zero) {
		volume_zero = percent == 0;
		speaker_apply();
	}
}

// Tone deviation, reg 0x59 bits 15:6, for the 1750 Hz burst, CW ID and APRS AFSK (at its default level 50): about
// 3.1 kHz peak, about linear in the field. HIL 2026-10-10: 0x40 measured 7.2 kHz peak on air (SDR bench), too wide
#define TONE_DEV	0x1Cu

// DTMF deviation, reg 0x59 bits 15:6, for the two tones together (radio-features.md 3.7)
#define DTMF_DEV	0x1Cu

// FM TX tone (hardware-dm1701.md 5.8): the AT1846S tone generator as the voice source with the HR_C6000 microphone
// input muted (4:0xE0 bit 6 cleared). The AT1846S modulates it as it does its CTCSS (seen on the SDR bench) once
// The DCS turn-off tail (hardware-dm1701.md 5.7); the core holds the carrier for it. The sub-audio selection
// (reg 0x4E), apart from the tone generator tone_start() uses
static bool tx_tail(bool on)
{
	if (!r.tx_on || r.mode != RADIO_MODE_FM) {
		return false;
	}
	if (!at1846s_tx_tail(&r.rf, on)) {
		return false;
	}
	tail_mic(on);
	return true;
}

// voice_sel selects tone1; with voice_sel left at "nothing" the carrier was unmodulated (gotchas 3.10). high != 0:
// tone2 at high as well, voice_sel = both tones (a DTMF pair). Only during FM TX; the next tx() / rx() reapplies the
// mode tables
static bool tone_start(uint16_t hz, uint16_t high, uint16_t dev)
{
	if (!r.tx_on || r.mode != RADIO_MODE_FM) {
		return false;
	}
	if (hz != 0) {
		uint8_t e0;
		bool ok = hrc_read(&r.modem, 4, 0xE0, &e0);
		if (r.tone_hz == 0) {
			uint16_t v;
			r.saved_59 = at1846s_read(&r.rf, 0, 0x59, &v) ? v : 0;
			r.saved_79 = at1846s_read(&r.rf, 0, 0x79, &v) ? v : 0;
			r.saved_3a = at1846s_read(&r.rf, 0, 0x3A, &v) ? v : 0;
			r.saved_7a = at1846s_read(&r.rf, 0, 0x7A, &v) ? v : 0;
		}
		if (ok) {
			count(hrc_write(&r.modem, 4, 0xE0, (uint8_t)(e0 & ~0x40u)));	// microphone muted
		}
		count(at1846s_write(&r.rf, 0, 0x35, (uint16_t)(hz * 10u)));		// tone1 = Hz x 10
		if (high != 0) {
			count(at1846s_write(&r.rf, 0, 0x36, (uint16_t)(high * 10u)));	// tone2 = Hz x 10
		}
		// Single tone mode (0x79 bits 15:14: direct, tone generator; 0x7A bit 14) sends tone1 and tone2 for as
		// long as it is on, where the chip's DTMF mode (0x7A bit 15) would time each digit itself
		count(at1846s_write(&r.rf, 0, 0x79, 0xC000));
		count(at1846s_write(&r.rf, 0, 0x59, (uint16_t)((dev << 6) | (r.saved_59 & 0x3Fu))));	// tone deviation
		count(at1846s_modify(&r.rf, 0, 0x7A, 0xBFFF, 0x4000));			// single tone enable
		// voice_sel, 0x3A bits 14:12 = 001: TX the tone1 frequency, 011: tone1 and tone2 (AT1846S programming guide,
		// TX voice channel select). Bits 6:4 are squelch and sub-audio detect enables, not the voice source: writing
		// the tone there left voice_sel at 000 (TX nothing), an unmodulated carrier
		count(at1846s_modify(&r.rf, 0, 0x3A, 0x8FFF, high != 0 ? 0x3000 : 0x1000));
		r.tone_hz = hz;
	} else {
		tone_restore();
	}
	return true;
}

static bool tx_tone(uint16_t hz)
{
	return tone_start(hz, 0, TONE_DEV);
}

#if CONFIG_DTMF && UVF_PWM_AUDIO
// DTMF (radio-features.md 3.7) as PWM audio (fm_tx_inject): the AT1846S's two-tone generator puts third-order products
// 10 dB under the tones, which decoders refuse (#1705). Peaks per tone in PCM units, the high tone lower because the
// chip's pre-emphasis lifts it
#define DTMF_PCM_LOW	9900
#define DTMF_PCM_HIGH	13100
static dtmf_synth_t dtmf_synth = { .amp_low = DTMF_PCM_LOW, .amp_high = DTMF_PCM_HIGH };

static void dtmf_pull(int16_t *pcm, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		pcm[i] = dtmf_synth_next(&dtmf_synth);
	}
}

// A new digit while one sounds only changes the pair
static bool tx_dtmf(char digit)
{
	uint16_t low = 0, high = 0;
	if (digit == 0) {
		if (dtmf_on) {
			inject_stop();
		}
		return true;
	}
	if (!dtmf_pair(digit, &low, &high) || (r.inject && !dtmf_on)) {
		return false;	// host audio holds the transmitter
	}
	dtmf_synth_set(&dtmf_synth, low, high, AUDIO_RATE_HZ);
	if (!dtmf_on) {
		if (!uvf_fm_tx_inject(dtmf_pull, AUDIO_TAP_VOICE)) {
			return false;
		}
		dtmf_on = true;
	}
	return true;
}
#elif CONFIG_DTMF
// DTMF (radio-features.md 3.7): tone1 the low tone, tone2 the high one. A new digit while one sounds only retunes
static bool tx_dtmf(char digit)
{
	uint16_t low = 0, high = 0;
	if (digit != 0 && !dtmf_pair(digit, &low, &high)) {
		return false;
	}
	return tone_start(low, high, DTMF_DEV);
}
#endif

// Morse keying of the FM TX tone (hardware-dm1701.md 5.8): the tone deviation (reg 0x59 bits 15:6) to 0 for key up,
// back to the tone value for key down. The tone generator stays the voice source and the HR_C6000 microphone input
// stays muted, so the gaps are silent. Unverified on the bench, like tx_tone
static bool tx_tone_key(bool down)
{
	if (!r.tx_on || r.mode != RADIO_MODE_FM || r.tone_hz == 0) {
		return false;
	}
	uint16_t dev = down ? TONE_DEV : 0x00u;
	count(at1846s_write(&r.rf, 0, 0x59, (uint16_t)((dev << 6) | (r.saved_59 & 0x3Fu))));
	return true;
}

#if CONFIG_APRS_AFSK
// APRS AFSK (afsk_uvf.c, docs/spec/aprs.md 5.2): the FM TX tone generator as for tx_tone, at hz with the deviation
// from level (50 = the tone deviation tx_tone uses), then the TIM6 interrupt retunes tone1 (reg 0x35) every symbol
// with single I2C3 writes. status() keeps off I2C3 meanwhile. Unverified on the bench, like tx_tone
bool uvf_afsk_begin(uint16_t hz, uint8_t level)
{
	if (!tx_tone(hz)) {
		return false;
	}
	uint32_t dev = (TONE_DEV * level + 25u) / 50u;
	if (dev > 0x3FFu) {
		dev = 0x3FFu;
	}
	count(at1846s_write(&r.rf, 0, 0x59, (uint16_t)((dev << 6) | (r.saved_59 & 0x3Fu))));
	r.afsk = true;		// the last writes were on page 0, as rf_isr_write needs
	return true;
}

// From the TIM6 interrupt: tone1 to hz. False when the write didn't happen
bool uvf_afsk_tone(uint16_t hz)
{
	return r.afsk && rf_isr_write(0x35, (uint16_t)(hz * 10u));
}

void uvf_afsk_end(void)
{
	if (r.afsk) {
		r.afsk = false;
		count(at1846s_write_force(&r.rf, 0, 0x35, (uint16_t)(r.tone_hz * 10u)));	// the interrupt wrote it behind
											// the driver's cache
		tone_restore();
	}
}
#endif

// Receiver power saving (FM battery save, a trunked system's power save on DMR): the AT1846S idle and the RX supply
// off; waking retunes with rx(). The HR_C6000 keeps running
static void rx_sleep(bool sleep)
{
	if ((r.mode != RADIO_MODE_FM && r.mode != RADIO_MODE_DMR) || r.tx_on || !r.rx_valid || sleep == r.asleep) {
		return;
	}
	if (sleep) {
		count(at1846s_set_state(&r.rf, AT1846S_STATE_IDLE));
		rx_supply(false, false);
		r.asleep = true;
	} else {
		subtone_t tone = r.rx_tone;
		rx(r.rx_hz, r.rx_bw, &tone);
	}
}

// Settings > Mic gain as a dB offset (hal_radio_t.mic_gain): only stored, since any task may call; the next FM TX
// start, DMR entry or DMR TX start writes 0xE4 with it
static void mic_gain(int8_t db)
{
	r.mic_offset_db = db;
}

// SFR only (hal_radio_t.dmr_direct_query): rf_key asks at each burst whether it may key straight from RX
static void dmr_direct_query(bool (*sfr_repeats)(void))
{
	r.sfr_repeats = sfr_repeats;
}

static void dmr_keying(hal_dmr_keying_t *k)
{
	k->last_direct = r.keyed_direct;
	k->direct = r.keyed_n[1];
	k->idle = r.keyed_n[0];
}

const hal_radio_t uvf_radio = {
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
	.dmr_tx_end = stm32_hrc_dmr_tx_end,
	.status = status,
	.audio = audio,
	.speaker_mute = speaker_mute,
	.rx_open = uvf_backlight_rx,	// the backlight's PWM reaches received audio only with a carrier (#544)
	.volume = volume,
	.volume_pcm = true,	// HR_C6000 4:0x37 scales the codec DAC's PCM as well
	.volume_db10 = volume_db10,
	.tx_tone = tx_tone,
	.tx_tail = tx_tail,
	.tx_tone_key = tx_tone_key,
	.rx_sleep_dmr = true,
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
	.rx_sleep = rx_sleep,
#if CONFIG_REF_TRIM
	.ref_trim = ref_trim,
#endif
	.dmr_direct_query = dmr_direct_query,
	.dmr_keying = dmr_keying,
	.tx_drive_level = tx_drive_level,
	.tx_drive = tx_drive,
	.tx_drive_top = tx_drive_top,
	.tx_drive_now = tx_drive_now,
	.mic_gain = mic_gain,
};

void uvf_radio_diag(uvf_radio_diag_t *d)
{
	*d = r.diag;
	d->bus_errors = r.bus_errors;
	d->bus_clears = r.bus_clears;
}

// The debug link's CHIP_REG (board.chip_reg, hardware-dm1701.md 5.12): chip 0 is the AT1846S, page 0, registers
// 0x00-0x7E (0x7F selects the page, which the driver owns); chip 1 is the HR_C6000, pages 1 and 4 (2 and 3 are the
// data and vocoder FIFOs, which a read would drain). Straight on the bus, as the probe's access: a write goes into the
// AT1846S driver's cache, so its own cached writes don't skip the register, but its next set-up overwrites it. From
// the debug link's task: each AT1846S transfer takes the I2C lock (i2c_xfer), and the driver stays on page 0 after
// init, so the page select is a no-op; each HR_C6000 access is one masked transaction
bool uvf_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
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

#if CONFIG_AUDIO_PROBE
// The audio probe's register access (hal_audio_tap_t.modem_reg, audio_uvf.c): one HR_C6000 register, any task.
// Each access is one masked transaction (modem_transfer), so it can't tear a driver's; it can of course change state
// under the driver's feet, which is what the probe is for
bool uvf_modem_reg(uint8_t page, uint8_t reg, uint8_t *val, bool write)
{
	return write ? hrc_write(&r.modem, page, reg, *val) : hrc_read(&r.modem, page, reg, val);
}

// RAM access (hal_audio_tap_t.modem_ram), in 64-byte transactions so interrupts are masked for well under a
// millisecond at a time
bool uvf_modem_ram(uint8_t page, uint16_t addr, uint8_t *buf, uint16_t len, bool write)
{
	bool ok = true;
	while (ok && len > 0) {
		uint16_t n = len > 64u ? 64u : len;
		ok = hrc_ram(&r.modem, page, addr, buf, n, write);
		addr = (uint16_t)(addr + n);
		buf += n;
		len = (uint16_t)(len - n);
	}
	return ok;
}

// A burst write over the config port (hal_audio_tap_t.modem_burst): page 3 goes to the chip's prompt tone FIFO here,
// not through the voice port as the vocoder's frames do
bool uvf_modem_burst(uint8_t page, uint8_t reg, const uint8_t *buf, uint16_t len)
{
	return hrc_write_burst(&r.modem, page, reg, buf, len);
}
#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV DMR baseband: the SCT3258 on its 8-bit host port, bit-banged on GPIO, and
// the SCT driver (drivers/modem/sct) on top, booted with RadioFoundry's own boot block (sct3258_boot.c).
#include <stddef.h>
#include <string.h>
#include "d578uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "modem/sct/sct_host.h"
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_ident.h"
#include "modem/sct/sct3258_boot.h"
#include "rf_plan.h"
#if CONFIG_AIR
#include "air/air_tap.h"
#include "audio/sample_tap/sample_tap.h"
#endif
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#if CONFIG_DMR

// With P25 or NXDN the task also runs the air tap's poll, and the framer and the mode's receive hooks under it: an
// NXDN call's start looks its scrambler key up in the codeplug, down to a NAND read's lock, 1568 bytes at worst (make
// stack-check, the AT32 build). With the overhead and margin, 478 words, 8 bytes to spare
#if CONFIG_AIR
#define MODEM_TASK_STACK	478
#else
#define MODEM_TASK_STACK	288
#endif
// The top one (these platforms run no RTOS timer task): the bus and the modulator's feed can't wait. At the
// vocoder's priority the two shared the CPU a tick at a time, and the start task's storage jobs ran there too, so a
// poll could wait longer than the 30 ms the modulator runs ahead
#define MODEM_TASK_PRIORITY	(configMAX_PRIORITIES - 1)
#define MODEM_POLL_MS		2
// The chip answers about 2.15 s after the boot block (measured at HOBIB on a radio): 2 s gave up just before it
#define BOOT_TIMEOUT_MS		5000
#define BOOT_POLL_MS		10

// The voice set-up, sent after the boot. The codec is a TLV320AIC3204, the vocoder AMBE+2
#define VOICE_CODEC		1
#define VOICE_VOCODER		4
// The calibration block: current copy marked at +CAL_MARKS. The audio bytes start at CAL_AUDIO:
// four codec levels (line out left and right, the right input, the headphone driver), then the digital mode speaker
// and microphone gains (MSB first) at CAL_SPK and CAL_MIC. DMR_OFFSET's 8 bytes sit at CAL_OFFSET
#define CAL_A			0x02F60000u
#define CAL_B			0x02F80000u
#define CAL_MARKS		0x1FFF8u
#define CAL_AUDIO		0x0D2u
#define CAL_SPK			7	// 0x0D9, from CAL_AUDIO
#define CAL_MIC			9	// 0x0DB
#define CAL_OFFSET		0x140u
// No calibration: factory defaults (0x0D7-0x0D8, a demodulator gain, goes unused: 0 is sent)
static const uint8_t cal_audio_default[11] = {
	0x08, 0x04, 0x14, 0x14, 0x00, 0x00, 0x00, 0x05, 0x46, 0x07, 0xD0,
};
static const uint8_t cal_offset_default[8] = { 0x00, 0x82, 0x02, 0xD0, 0x02, 0xD0, 0x02, 0xD0 };
// The codec AGC's maximum gain (page 0 register 0x58, 0.5 dB steps) at the Mic gain setting's middle step: 16 dB.
// Speech stays under the AGC's target, so this is the microphone's gain
#define MIC_GAIN		0x20
#define MIC_GAIN_MAX		0x77

static volatile bool boot_done;		// the boot has ended, either way (modem_task)
static volatile bool booted;	// false again while a restart boots the chip (modem_task)
static sct_boot_result_t boot_result = SCT_BOOT_SILENT;
static SemaphoreHandle_t lock;
static sct_rx_t rx;

// The bus has no wait line: each strobe phase is held STROBE_NS. Measured on a radio: 250 ns runs the boot, the
// packets and the PCM stream clean (a byte read in 0.86 us, a write in 1.3 us); at 100 ns reads still worked but most
// speaker blocks were lost, and about 30 ns got no answer
#define STROBE_NS		250u
#define RESET_RUN_MS		100u	// after RSTN goes high, before the boot block
#define SUPPLY_OFF_MS		300u	// supply and lines held low before the power-up
static inline __attribute__((always_inline)) void settle(void)
{
	mcu_delay_ns(STROBE_NS);
}

// PD8-PD15: outputs only while a write runs; between writes inputs with pull-up
static void data_dir(bool out)
{
	if (out) {
		mcu_port_high_byte_dir(HPI_DATA_PORT, true);
	} else {
		mcu_port_high_byte_pullup(HPI_DATA_PORT);
	}
}

// A write: CS low once for the whole transfer; per byte WR low, then the data, then WR high
// (the chip latches on WR's rise, inferred). No handshake: the boot block's 2048 bytes go out back to back
static bool hpi_write(const uint8_t *buf, uint16_t len, void *ctx)
{
	(void)ctx;
	data_dir(true);
	mcu_pin_write(PIN_HPI_CS, false);
	for (uint16_t i = 0; i < len; i++) {
		uint8_t v = buf[i];

		mcu_pin_write(PIN_HPI_WR, false);
		settle();
		mcu_port_put(HPI_DATA_PORT, (uint16_t)(v << HPI_DATA_SHIFT), (uint16_t)((uint8_t)~v << HPI_DATA_SHIFT));
		settle();
		mcu_pin_write(PIN_HPI_WR, true);
		settle();
	}
	mcu_pin_write(PIN_HPI_CS, true);
	data_dir(false);
	return true;
}

// One byte, CS already low: RD low, the data, RD high
static uint8_t read_byte(void)
{
	mcu_pin_write(PIN_HPI_RD, false);
	settle();
	uint8_t v = (uint8_t)(mcu_port_read(HPI_DATA_PORT) >> HPI_DATA_SHIFT);

	mcu_pin_write(PIN_HPI_RD, true);
	settle();
	return v;
}

// HOBIB low: the chip has a word waiting. Whole words only (16-bit mode). CS stays low across the run, as for a write
// (the chip takes that on a radio, and it saves two pin writes a byte)
static uint16_t hpi_read(uint8_t *buf, uint16_t max, void *ctx)
{
	(void)ctx;
	uint16_t n = 0;

	mcu_pin_write(PIN_HPI_CS, false);
	while (n + 2 <= max && !mcu_pin_read(PIN_HPI_HOBI)) {
		buf[n++] = read_byte();
		buf[n++] = read_byte();
	}
	mcu_pin_write(PIN_HPI_CS, true);
	return n;
}

// The power-up: supply on, strobes idle high, PIO1 driven low (the Intel bus strap), RSTN high 100 ms, low 500 ms (the
// reset), then high again: the chip runs and latches PIO1 (measured on a radio: left low, it never answered)
static void hpi_reset(void *ctx)
{
	(void)ctx;
	// Off first: supply low and every line low, so the chip powers up from cold even after a warm reset of the MCU
	// (the GPIO reset state floats the supply enable and may leave it on)
	mcu_pin_out(PIN_SCT_ENABLE, false, false);
	mcu_pin_out(PIN_HPI_CS, false, false);
	mcu_pin_out(PIN_HPI_WR, false, false);
	mcu_pin_out(PIN_HPI_RD, false, false);
	mcu_pin_out(PIN_HPI_RESET, false, false);
	mcu_pin_out(PIN_HPI_PD1, false, false);
	mcu_pin_out(PIN_HPI_PD7, false, false);
	mcu_pin_out(PIN_SCT_PIO1, false, false);
	mcu_pin_out(PIN_SCT_PC7, false, false);
	mcu_pin_out(PIN_SCT_PC6, false, false);
	data_dir(true);
	mcu_port_put(HPI_DATA_PORT, 0, (uint16_t)(0xFFu << HPI_DATA_SHIFT));
	hal_delay_ms(SUPPLY_OFF_MS);
	data_dir(false);
	mcu_pin_out(PIN_SCT_ENABLE, true, false);
	mcu_pin_out(PIN_HPI_CS, true, false);
	mcu_pin_out(PIN_HPI_WR, true, false);
	mcu_pin_out(PIN_HPI_RD, true, false);
	mcu_pin_out(PIN_HPI_PD1, false, false);
	mcu_pin_out(PIN_HPI_PD7, false, false);
	mcu_pin_out(PIN_SCT_PIO1, false, false);	// the strap: driven low through RSTN's rise selects the Intel bus
	mcu_pin_out(PIN_SCT_PC7, false, false);
	mcu_pin_out(PIN_SCT_PC6, true, false);
	mcu_pin_in(PIN_HPI_HOBI, MCU_PULL_UP);	// an undriven line reads idle, not "a word waiting"
	data_dir(false);
	hal_delay_ms(100);
	mcu_pin_out(PIN_HPI_RESET, true, false);
	hal_delay_ms(100);
	mcu_pin_write(PIN_HPI_RESET, false);
	hal_delay_ms(500);
	mcu_pin_write(PIN_HPI_RESET, true);
	// The chip has latched PIO1: released to the pull-down after the rise; a pull-down alone loses to the chip's
	// side and the strap read Motorola (measured on a radio: no answer)
	mcu_pin_in(PIN_SCT_PIO1, MCU_PULL_DOWN);
	// The chip's ROM gets time to start before the boot block
	hal_delay_ms(RESET_RUN_MS);
}

#define CODEC_HPL		0	// the headphone driver's write in codec_writes
#define CODEC_OUTPUTS		3	// the first writes: the outputs, which rec_mute mutes in the same order
#define CODEC_MIC		3	// then the microphone's gain (d578uv_modem_mic_gain)
#define CODEC_REC		4	// the record path's writes: the outputs and the microphone's gain

// The outputs leading, then the microphone's gain, the right MICPGA and the AGC. The calibration block holds LOL, LOR,
// the right MICPGA, HPL (cal_at)
static sct_codec_write_t codec_writes[] = {
	{ 1, 0x10, 0 },			// HPL (CODEC_HPL)
	{ 1, 0x12, 0 },			// LOL
	{ 1, 0x13, 0 },			// LOR
	{ 0, 0x58, MIC_GAIN },		// CODEC_MIC
	{ 1, 0x3C, 0 },
	{ 1, 0x34, 0x80 },
	{ 0, 0x56, 0x80 | MIC_GAIN },
};

// The digital mode speaker and microphone gains (Q16.11, 2048 = 0 dB), from calibration
static uint8_t spk_gain[2];
static uint8_t mic_gain[2];

// The modulator's gain at the TX frequency, from the calibration (mod_gain_at in rf_plan.h): the gain word at
// +CAL_MOD_WORD and the three points at +CAL_MOD_PTS of each band's block (MSB first). At the chip's default (0 dB) the
// deviation is 1255 Hz at 446 MHz and about 430 Hz at 151 MHz. Without a calibration the band's value measured at
// one frequency: 0x0C60 (+3.8 dB) gives 1941 Hz at 446 MHz, 0x2475 (+13.1 dB) 1944 Hz at 151.5 MHz. Sent as a control
// field before each transmission (tx_fields): in the DMR start it changed nothing
#define CAL_MOD_UHF		0x0C0u
#define CAL_MOD_VHF		0x100u
#define CAL_MOD_PTS		0x0Au
#define CAL_MOD_WORD		0x10u
static uint16_t mod_word[2], mod_pts[2][3];	// VHF, UHF; word 0: no calibration
static const uint16_t mod_gain_default[2] = { 0x2475u, 0x0C60u };
static uint8_t mod_gain[2];

// MODOUT_CONFIG: byte 0 the delay of LOR against LOL in 10.4 us steps, signed; bytes 1-4 fixed. The 4FSK is on LOL,
// and LOL later by 21 steps (0xEB) puts the inbound burst on the repeater's grid with the DAC filter of codec_start.
// Positive values moved it by less than a sample
static const uint8_t modout_config[5] = { 0xEB, 0x10, 0x00, 0x00, 0x00 };

static const sct_field_t tx_fields[] = {
	{ SCT_F_MOD_GAIN, sizeof(mod_gain), mod_gain },
	{ SCT_F_MODOUT_CONFIG, sizeof(modout_config), modout_config },
};

uint16_t d578uv_mod_gain(uint32_t hz)
{
	bool uhf = hz >= D578UV_UHF_FROM_HZ;
	uint16_t g = mod_word[uhf] != 0 ? mod_gain_at(mod_word[uhf], mod_pts[uhf], uhf, hz) : 0;

	return g != 0 ? g : mod_gain_default[uhf];
}

static uint8_t port_tx_fields(const sct_field_t **fields, void *ctx)
{
	(void)ctx;
	// The core keys the RF chips before the modem's transmission begins, so the TX frequency is this one's
	uint16_t g = d578uv_mod_gain(d578uv_tx_hz());

	mod_gain[0] = (uint8_t)(g >> 8);
	mod_gain[1] = (uint8_t)g;
	*fields = tx_fields;
	return sizeof(tx_fields) / sizeof(tx_fields[0]);
}

static const sct_field_t voice_fields[] = {
	{ SCT_F_DIGI_SPK_GAIN, sizeof(spk_gain), spk_gain },
	{ SCT_F_DIGI_MIC_GAIN, sizeof(mic_gain), mic_gain },
};

static const sct_voice_t voice = {
	.codec = VOICE_CODEC,
	.vocoder = VOICE_VOCODER,
	.fields = voice_fields,
	.field_count = sizeof(voice_fields) / sizeof(voice_fields[0]),
	.codec_writes = codec_writes,
	.codec_count = sizeof(codec_writes) / sizeof(codec_writes[0]),
};

static bool cal_current(uint32_t base)
{
	uint8_t m[8];

	if (!d578uv_nand_read(base + CAL_MARKS, m, sizeof(m)))
		return false;
	bool superseded = m[0] == 0xAA && m[1] == 0xAA && m[2] == 0x55 && m[3] == 0x55;
	bool written = m[4] == 0x55 && m[5] == 0x55 && m[6] == 0xAA && m[7] == 0xAA;

	return written && !superseded;
}

// The rest of the DMR start but MODOUT_CONFIG (in tx_fields): DMR_OFFSET from calibration, the
// squelch's fixed levels (no gain adjustment, LNA 2, AGC, OOBE every 80 ms, carrier thresholds 0x1770 / 0x157C for
// digital and analog) and the demodulator's auto calibration
static uint8_t dmr_offset[8];
static const uint8_t sq_level[12] = { 0x00, 0x02, 0x00, 0x3C, 0x17, 0x70, 0x15, 0x7C, 0x17, 0x70, 0x15, 0x7C };
static const uint8_t demod_gain[2] = { 0x00, 0x00 };

static const sct_field_t start_fields[] = {
	{ SCT_F_DMR_OFFSET, sizeof(dmr_offset), dmr_offset },
	{ SCT_F_SQ_LEVEL, sizeof(sq_level), sq_level },
	{ SCT_F_DEMOD_GAIN, sizeof(demod_gain), demod_gain },
};

// The codec's DAC on processing block PRB_P17 (page 0 register 60): interpolation filter C, 13 samples of delay where
// the baseband's own set-up has 18, so 0.41 ms less on the 4FSK's way out. It takes effect
// with the DAC running
static const sct_codec_write_t codec_start[] = { { 0, 0x3C, 17 } };

// At each DMR transmission start: the headphone driver muted (codec_writes[CODEC_HPL] restores it) and the
// microphone's gain
static sct_codec_write_t dmr_tx_writes[2] = { { 1, 0x10, 0x40 }, { 0, 0x58, MIC_GAIN } };

// The ADC muted once the call is ending, left and right (TLV320AIC3204 page 0 register 82, bits 7 and 3)
static const sct_codec_write_t mic_off = { 0, 0x52, 0x88 };
static const sct_codec_write_t mic_on = { 0, 0x52, 0x00 };
// The codec's outputs muted while the encoder runs for a P25 or NXDN transmission: its loop-back plays the encoded
// microphone on them, and with the headphone and line drivers on, that audio went out on top of the transmission (off
// air, about 2 dB more FM audio, most below 2 kHz). With them the microphone's gain. The first CODEC_REC of
// codec_writes restore them
static sct_codec_write_t rec_mute[CODEC_REC] = {
	{ 1, 0x10, 0x40 }, { 1, 0x12, 0x40 }, { 1, 0x13, 0x40 }, { 0, 0x58, MIC_GAIN },
};

#if CONFIG_AIR
// P25 and NXDN transmit on the record path's speaker feed (d578uv_air_spk_pull): the right DAC takes the left
// channel's data (page 0 register 63: 0xD6 -> 0xDA), the line output LOR carries it to chip 0's 4FSK entry. LOR's
// level is the calibrated one (cal_values)
static sct_codec_write_t spk_on[3] = { { 1, 0x13, 0 }, { 0, 0x3F, 0xDA }, { 1, 0x34, 0x80 } };
static const sct_codec_write_t spk_off[3] = { { 1, 0x13, 0x40 }, { 0, 0x3F, 0xD6 }, { 1, 0x34, 0x80 } };
#endif

// The calibrated values: the four codec levels into the first four writes, the digital mode gains, and DMR_OFFSET
static void cal_values(void)
{
	uint8_t v[sizeof(cal_audio_default)];
	uint32_t base = !d578uv_nand_ready() ? 0 : cal_current(CAL_A) ? CAL_A : cal_current(CAL_B) ? CAL_B : 0;

	if (base == 0 || !d578uv_nand_read_any(base + CAL_AUDIO, v, sizeof(v), NULL))
		memcpy(v, cal_audio_default, sizeof(v));
	static const uint8_t cal_at[4] = { 1, 2, 4, 0 };	// codec_writes' index of each calibrated level
	for (int i = 0; i < 4; i++)
		codec_writes[cal_at[i]].value = v[i];
#if CONFIG_AIR
	spk_on[0].value = codec_writes[2].value;
#endif
	memcpy(spk_gain, &v[CAL_SPK], sizeof(spk_gain));
	memcpy(mic_gain, &v[CAL_MIC], sizeof(mic_gain));
	if (base == 0 || !d578uv_nand_read_any(base + CAL_OFFSET, dmr_offset, sizeof(dmr_offset), NULL))
		memcpy(dmr_offset, cal_offset_default, sizeof(dmr_offset));
	for (int b = 0; b < 2; b++) {
		uint8_t m[CAL_MOD_WORD + 2];
		bool ok = base != 0 && d578uv_nand_read_any(base + (b ? CAL_MOD_UHF : CAL_MOD_VHF), m, sizeof(m), NULL);
		mod_word[b] = 0;
		if (!ok)
			continue;
		uint16_t w = (uint16_t)(m[CAL_MOD_WORD] << 8 | m[CAL_MOD_WORD + 1]);
		for (int i = 0; i < 3; i++) {
			uint16_t p = (uint16_t)(m[CAL_MOD_PTS + 2 * i] << 8 | m[CAL_MOD_PTS + 2 * i + 1]);
			if (p == 0 || p == 0xFFFFu)
				ok = false;
			mod_pts[b][i] = p;
		}
		if (ok && w != 0 && w != 0xFFFFu)
			mod_word[b] = w;
	}
}

static const sct_host_t host = {
	.write = hpi_write,
	.read = hpi_read,
	.reset = hpi_reset,
	.delay_ms = hal_delay_ms,
	.now_ms = hal_millis,
	.boot = SCT_BOOT_BLOCK,
	.boot_block = sct3258_dmr_boot,
	.voice = &voice,
};

// The engine has one field slot, so its users take turns: the debug link's CHIP_REG (d578uv_modem_field_bytes) and
// the identity queries (sct_ident.h)
static SemaphoreHandle_t field_mutex;

static bool slot_take(void)
{
	return field_mutex != NULL && xSemaphoreTake(field_mutex, 0) == pdTRUE;
}

static void slot_give(void)
{
	xSemaphoreGive(field_mutex);
}

static const sct_ident_slot_t ident_slot = { slot_take, slot_give };

int d578uv_modem_identity(uint8_t q, const uint8_t **d)
{
	return sct_ident_get(q, d);
}

int8_t d578uv_modem_supported(void)
{
	const uint8_t *w = NULL;

	if (sct_ident_get(SCT_IDENT_WORD, &w) != 2)
		return -1;
	return w[0] == 0xA5 && w[1] == 0x01 ? 1 : 0;
}

bool d578uv_modem_version_unsupported(void)
{
	return d578uv_modem_supported() == 0;
}

static bool port_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	(void)ctx;
	if (!booted)
		return false;	// the chip restarts (modem_task): its bus belongs to the boot
	return sct_host_send(&host, buf, len);
}

static bool port_ready(void *ctx)
{
	(void)ctx;
	// The boot takes seconds and runs in modem_task, so the screen comes up first: the DMR start waits for its result
	while (!boot_done)
		vTaskDelay(pdMS_TO_TICKS(BOOT_POLL_MS));
	return booted;
}

static void port_lock(void *ctx)
{
	(void)ctx;
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
		xSemaphoreTakeRecursive(lock, portMAX_DELAY);
}

static void port_unlock(void *ctx)
{
	(void)ctx;
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
		xSemaphoreGiveRecursive(lock);
}

// DMR_CALL_OPTION and REPORT_FIELD. Byte 0: the chip's own squelch off (bit 6 clear), so the
// board's carrier (d578uv_modem_carrier) and the return to receive below start the sync search; with it on, a lone
// burst soon after a transmission went undecoded. No RF control (the MCU keys the RF chips). Byte 2: four good CACH,
// two LC header repeats. Byte 3: every idle frame, CSBK, LC header and terminator reported. The stack takes a repeater
// as up for 300 ms after its last burst, so with idle frames reported once a repeater's idle outbound never showed as
// up. A byte 3 of 0x44 reports identical LC headers and terminators once, and whether the chip forgets them between
// calls is not known: a second call with the same LC could go unreported. The stack takes repeats as from a burst
// modem. Bit 6 of bytes 1 and 3 and byte 4 are reserved in the Packet Interface document.
// CARRIER_READY 2 (CR_READY below) 14 ms after each transmission. With the burst line's edges the transmission ends
// about 2 ms after the last burst's fall and the receiver is set up about 8 ms after it, so CARRIER_READY goes out
// about 16 ms after the fall. A one-burst reply 62.5 ms after our last burst then decodes; one 32.5 ms after it does
// not
#define CR_READY	2

#if CONFIG_IMBE
// The P25 voice codec on the baseband's PCM stream (sct_dmr_pcm_run): about 8 ms a 20 ms block, too long for the
// modem task's 2 ms poll, so a task of its own just below the modem's: the poll preempts an encode. At the radio
// task's priority the two shared the CPU, and an encode once took 138 ms. The codec's chain is 1152 bytes at worst
// (make stack-check); with the overhead and margin, 372 words, from the RTOS heap at boot (freertos_board.h)
#define VOCODER_TASK_STACK	372
#define VOCODER_TASK_PRIORITY	(MODEM_TASK_PRIORITY - 1)
static TaskHandle_t vocoder;

static void vocoder_task(void *arg)
{
	(void)arg;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		sct_dmr_pcm_run();
	}
}

static void port_pcm_wake(void *ctx)
{
	(void)ctx;
	xTaskNotifyGive(vocoder);
}

static void port_pcm_wait(void *ctx)
{
	(void)ctx;
	while (sct_dmr_pcm_busy())
		vTaskDelay(1);
}
#endif

static const sct_dmr_port_t port = {
	.send = port_send,
	.call_option = { 0x01, 0x40, 0x42, 0x4F, 0x08 },
	.report_field = 0xFF,
	.rx_ready = CR_READY,
	.rx_settle_ms = 14,
	.burst_edges = d578uv_burst_edges,
	.start_fields = start_fields,
	.start_count = sizeof(start_fields) / sizeof(start_fields[0]),
	.codec_tx = dmr_tx_writes,
	.codec_tx_count = sizeof(dmr_tx_writes) / sizeof(dmr_tx_writes[0]),
	.codec_rx = &codec_writes[CODEC_HPL],
	.codec_mic_off = &mic_off,
	.codec_mic_on = &mic_on,
	.codec_rec = rec_mute,
	.codec_rec_end = codec_writes,
	.codec_rec_count = CODEC_REC,
	.codec_start = codec_start,
	.codec_start_count = sizeof(codec_start) / sizeof(codec_start[0]),
	.tx_fields = port_tx_fields,
	.pcm_ctl = SCT3258_PCM_CTL,
#if CONFIG_AIR
	.spk_pull = d578uv_air_spk_pull,
	.spk_codec = spk_on,
	.spk_codec_end = spk_off,
	.spk_codec_count = 3,
#endif
#if CONFIG_IMBE
	.pcm_wake = port_pcm_wake,
	.pcm_wait = port_pcm_wait,
#endif
	.ready = port_ready,
	.lock = port_lock,
	.unlock = port_unlock,
};

static void on_packet(const uint8_t *pkt, uint16_t len, void *ctx)
{
	(void)ctx;
	sct_dmr_packet(pkt, len, hal_millis());
}

#if CONFIG_AIR
void d578uv_modem_lock(void)
{
	port_lock(NULL);
}

void d578uv_modem_unlock(void)
{
	port_unlock(NULL);
}
#endif

static void modem_task(void *arg)
{
	(void)arg;
	boot_result = sct_host_boot(&host, &rx, BOOT_TIMEOUT_MS);
	booted = boot_result == SCT_BOOT_OK;
	boot_done = true;
	if (!booted)
		sct_dmr_restarted(false, hal_millis());	// a fault of its own: restarted like a chip that went silent
	for (;;) {
		// A chip that stopped answering, or whose boot failed, is reset and booted again (docs/spec/modem-sct.md 11).
		// Asked on every pass, booted or not, so a failed restart gets the next one. The engine's lock isn't held:
		// the boot takes seconds, and a call to the engine meanwhile finds booted false
		if (sct_dmr_restart_due(hal_millis())) {
			// Cleared under the lock the engine sends under, so no send is halfway when the boot takes the bus. Only
			// this task reads the bus, so no other task can take the boot's answers
			port_lock(NULL);
			booted = false;
			port_unlock(NULL);
			// The boot block's load is a tight bus loop for seconds: at this task's priority it would starve the
			// radio task, the screen and the debug link
			vTaskPrioritySet(NULL, tskIDLE_PRIORITY + 1);
			boot_result = sct_host_boot(&host, &rx, BOOT_TIMEOUT_MS);
			vTaskPrioritySet(NULL, MODEM_TASK_PRIORITY);
			booted = boot_result == SCT_BOOT_OK;
			sct_dmr_restarted(booted, hal_millis());
		}
		if (booted) {
			port_lock(NULL);
			sct_host_poll(&host, &rx, on_packet, NULL);
			port_unlock(NULL);
			sct_dmr_poll(hal_millis());
			sct_ident_step(&ident_slot, hal_millis());
		}
#if CONFIG_AIR
		air_tap_poll();		// the samples of an open P25 or NXDN session (rxtap_d578uv.c)
#endif
		vTaskDelay(pdMS_TO_TICKS(MODEM_POLL_MS));
	}
}

// A baseband field: a write sends data as the field (n bytes: a fixed-length field's length, 0 for a bare command;
// any length for a field with a length byte, such as CHAN_D's voice frames, or an ID the length table doesn't know),
// a query the field's ID alone. Either returns the bytes of the answer copied to out (at most cap and
// SCT_DMR_FIELD_MAX): a query's value, a raw write's answer report (a data memory read), 0 for a write's plain ACK. -1: not booted, a length the field doesn't have, the slot busy, refused or no answer in
// SCT_FIELD_WAIT_MS
static int field_io(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, bool query, uint8_t *out, uint8_t cap)
{
	uint8_t got = 0;
	int res = -1;

	int flen = sct_field_len(id);

	if (!booted || field_mutex == NULL || (!query && flen >= 0 && flen != n))
		return -1;
	if (xSemaphoreTake(field_mutex, pdMS_TO_TICKS(SCT_FIELD_TAKE_MS)) != pdTRUE)
		return -1;
	if (sct_dmr_field_begin(type, id, data, n, query)) {
		int t;

		for (t = 0; t < SCT_FIELD_WAIT_MS; t += 2) {
			int r = sct_dmr_field_poll(out, cap, &got);

			if (r != 0) {
				res = r < 0 ? -1 : got;
				break;
			}
			vTaskDelay(pdMS_TO_TICKS(2));
		}
		if (t >= SCT_FIELD_WAIT_MS)
			sct_dmr_field_cancel();
	}
	xSemaphoreGive(field_mutex);
	return res;
}

// board.chip_reg_bytes's baseband fields: n > 0 writes, n == 0 queries (field_io)
int d578uv_modem_field_bytes(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, uint8_t *out, uint8_t cap)
{
	return field_io(type, id, data, n, n == 0, out, cap);
}

// board.chip_reg's baseband fields: a field of up to 4 bytes, MSB first
bool d578uv_modem_field(uint8_t type, uint8_t id, uint32_t *val, bool write)
{
	int len = sct_field_len(id);
	uint8_t d[4];

	if (write) {
		if (len < 0 || len > 4 || (len < 4 && (*val >> (8 * len)) != 0))
			return false;
		for (int i = 0; i < len; i++)
			d[i] = (uint8_t)(*val >> (8 * (len - 1 - i)));
		return field_io(type, id, d, (uint8_t)len, false, NULL, 0) == 0;
	}
	int r = field_io(type, id, NULL, 0, true, d, sizeof(d));
	if (r < 0)
		return false;
	*val = 0;
	for (int i = 0; i < r; i++)
		*val = (*val << 8) | d[i];
	return true;
}

// hal_radio_t.mic_gain's digital half: P25, NXDN and DMR take the microphone from the codec. A byte store each, taken
// by the next transmission's codec writes
void d578uv_modem_mic_gain(int8_t db)
{
	int g = MIC_GAIN + 2 * db;
	uint8_t v = (uint8_t)(g < 0 ? 0 : g > MIC_GAIN_MAX ? MIC_GAIN_MAX : g);

	codec_writes[CODEC_MIC].value = v;
	rec_mute[CODEC_MIC].value = v;
	dmr_tx_writes[1].value = v;
}

void d578uv_modem_init(void)
{
	sct_dmr_init(&port);
	cal_values();
	lock = xSemaphoreCreateRecursiveMutex();
	field_mutex = xSemaphoreCreateMutex();
	sct_ident_init("sct3258-");
	sct_ident_word(0x7DF0);
	xTaskCreate(modem_task, "modem", MODEM_TASK_STACK, NULL, MODEM_TASK_PRIORITY, NULL);
#if CONFIG_IMBE
	xTaskCreate(vocoder_task, "vocoder", VOCODER_TASK_STACK, NULL, VOCODER_TASK_PRIORITY, &vocoder);
	configASSERT(vocoder != NULL);	// the heap is sized for every task (freertos_board.h)
#endif
}

// 2, ready with the phase reversed: with the RF chip's DMR AF output (inverted where the LO is above the signal,
// qa4818.h), that is the polarity the baseband gets on both bands. With 1, no call decodes
void d578uv_modem_carrier(bool carrier)
{
	if (booted)
		sct_dmr_carrier(carrier ? CR_READY : 0);
}

bool d578uv_modem_synced(void)
{
	return booted && sct_dmr_synced();
}

bool d578uv_modem_booting(void)
{
	return !boot_done;
}

uint8_t d578uv_modem_boot_result(void)
{
	return (uint8_t)boot_result;
}

#endif

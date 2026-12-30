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
#include "modem/sct/sct_board.h"
#include "modem/sct/sct3258_boot.h"
#include "rf_plan.h"
#if CONFIG_AIR
#include "air/air_tap.h"
#include "audio/sample_tap/sample_tap.h"
#endif
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "app/rtos_static.h"

#if CONFIG_DMR

// With P25 or NXDN the task also runs the air tap's poll, and the framer and the mode's receive hooks under it: an
// NXDN call's start looks its scrambler key up in the codeplug, down to a NAND read's lock, and the framer may search
// its buffer once more inside that: 1712 bytes at worst (make stack-check). With the margin and AT32F43x's FPU port
// overhead (the larger of the two this file builds on), 514 words, 8 bytes to spare. With YSF the check finds a deeper
// chain: a DN voice frame through voice_play_frame's vocoder sink, whose stream start reaches the baseband's PCM path
// (radio_p25.c modem_pcm_start, sct_dmr.c pcm_setup and pcm_switch), 1988 bytes at worst. This board plays the frames
// on the baseband instead (voice_play_modem), but the check can't rule the sink out: 568 words
#if CONFIG_YSF
#define MODEM_TASK_STACK	568
#elif CONFIG_AIR
#define MODEM_TASK_STACK	514
#else
#define MODEM_TASK_STACK	352
#endif
// The top one (these platforms run no RTOS timer task): the bus and the modulator's feed can't wait. At the
// vocoder's priority the two shared the CPU a tick at a time, and the start task's storage jobs ran there too, so a
// poll could wait longer than the 30 ms the modulator runs ahead
#define MODEM_TASK_PRIORITY	(configMAX_PRIORITIES - 1)
#define MODEM_POLL_MS		2
// The chip answers about 2.15 s after the boot block (measured at HOBIB on a radio): 2 s gave up just before it
#define BOOT_TIMEOUT_MS		5000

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
__attribute__((hot)) static bool hpi_write(const uint8_t *buf, uint16_t len, void *ctx)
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
__attribute__((hot)) static uint8_t read_byte(void)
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
__attribute__((hot)) static uint16_t hpi_read(uint8_t *buf, uint16_t max, void *ctx)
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

// Supply off and every line low: before a power-up, and for the standby (power_d578uv.c)
void d578uv_modem_off(void)
{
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
	mcu_pin_in(PIN_HPI_HOBI, MCU_PULL_DOWN);
	data_dir(true);
	mcu_port_put(HPI_DATA_PORT, 0, (uint16_t)(0xFFu << HPI_DATA_SHIFT));
}

// The power-up: supply on, strobes idle high, PIO1 driven low (the Intel bus strap), RSTN high 100 ms, low 500 ms (the
// reset), then high again: the chip runs and latches PIO1 (measured on a radio: left low, it never answered)
static void hpi_reset(void *ctx)
{
	(void)ctx;
	// Off first: supply low and every line low, so the chip powers up from cold even after a warm reset of the MCU
	// (the GPIO reset state floats the supply enable and may leave it on)
	d578uv_modem_off();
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

	if (!nand_store_read(base + CAL_MARKS, m, sizeof(m)))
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

#if CONFIG_SFR
// Full duplex (HAL_VF_REPEAT): the left channel plays the voice heard, the right one carries the modulation. LOL, the
// left's line output, reaches chip 0's 4FSK entry as LOR does: muted, or the voice would go out on top
static const sct_codec_write_t repeat_mute[] = { { 1, 0x12, 0x40 } };
#endif

// The ADC muted once the call is ending, left and right (TLV320AIC3204 page 0 register 82, bits 7 and 3)
static const sct_codec_write_t mic_off = { 0, 0x52, 0x88 };
static const sct_codec_write_t mic_on = { 0, 0x52, 0x00 };
// The codec's outputs muted while the encoder runs for a P25, NXDN or YSF transmission: its loop-back plays the encoded
// microphone on them, and with the headphone and line drivers on, that audio went out on top of the transmission (off
// air, about 2 dB more FM audio, most below 2 kHz). With them the microphone's gain. The first CODEC_REC of
// codec_writes restore them
static sct_codec_write_t rec_mute[CODEC_REC] = {
	{ 1, 0x10, 0x40 }, { 1, 0x12, 0x40 }, { 1, 0x13, 0x40 }, { 0, 0x58, MIC_GAIN },
};

#if CONFIG_AIR
// P25, NXDN and YSF transmit on the record path's speaker feed (d578uv_air_spk_pull): the right DAC takes the left
// channel's data (page 0 register 63: 0xD6 -> 0xDA), the line output LOR carries it to chip 0's 4FSK entry. LOR's
// level is the calibrated one (cal_values)
static sct_codec_write_t spk_on[3] = { { 1, 0x13, 0 }, { 0, 0x3F, 0xDA }, { 1, 0x34, 0x80 } };
static const sct_codec_write_t spk_off[3] = { { 1, 0x13, 0x40 }, { 0, 0x3F, 0xD6 }, { 1, 0x34, 0x80 } };
#endif

// The calibrated values: the four codec levels into the first four writes, the digital mode gains, and DMR_OFFSET
static void cal_values(void)
{
	uint8_t v[sizeof(cal_audio_default)];
	uint32_t base = !nand_store_ready() ? 0 : cal_current(CAL_A) ? CAL_A : cal_current(CAL_B) ? CAL_B : 0;

	if (base == 0 || !nand_store_read_any(base + CAL_AUDIO, v, sizeof(v), NULL))
		memcpy(v, cal_audio_default, sizeof(v));
	static const uint8_t cal_at[4] = { 1, 2, 4, 0 };	// codec_writes' index of each calibrated level
	for (int i = 0; i < 4; i++)
		codec_writes[cal_at[i]].value = v[i];
#if CONFIG_AIR
	spk_on[0].value = codec_writes[2].value;
#endif
	memcpy(spk_gain, &v[CAL_SPK], sizeof(spk_gain));
	memcpy(mic_gain, &v[CAL_MIC], sizeof(mic_gain));
	if (base == 0 || !nand_store_read_any(base + CAL_OFFSET, dmr_offset, sizeof(dmr_offset), NULL))
		memcpy(dmr_offset, cal_offset_default, sizeof(dmr_offset));
	for (int b = 0; b < 2; b++) {
		uint8_t m[CAL_MOD_WORD + 2];
		bool ok = base != 0 && nand_store_read_any(base + (b ? CAL_MOD_UHF : CAL_MOD_VHF), m, sizeof(m), NULL);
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

int d578uv_modem_identity(uint8_t q, const uint8_t **d)
{
	return sct_ident_get(q, d);
}

// The chip's link for the modem task (sct_link.h)
static sct_link_t chip_link = { .host = &host, .rx = &rx };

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
// (make stack-check); with the overhead, margin and 32 bytes to spare, 380 words
#define VOCODER_TASK_STACK	380
#define VOCODER_TASK_PRIORITY	(MODEM_TASK_PRIORITY - 1)
static TaskHandle_t vocoder;

__attribute__((hot)) static void vocoder_task(void *arg)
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
	.send = sct_board_send,
	.call_option = { 0x01, 0x40, 0x42, 0x4F, 0x08 },
	.report_field = 0xFF,
	.rx_ready = CR_READY,
	.rx_settle_ms = 40,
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
#if CONFIG_SFR
	.codec_repeat = repeat_mute,
	.codec_repeat_end = &codec_writes[1],	// LOL back at its calibrated level
	.codec_repeat_count = sizeof(repeat_mute) / sizeof(repeat_mute[0]),
#endif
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
	.ready = sct_board_ready,
	.lock = sct_board_lock,
	.unlock = sct_board_unlock,
};

#if CONFIG_AIR
void d578uv_modem_lock(void)
{
	sct_board_lock(NULL);
}

void d578uv_modem_unlock(void)
{
	sct_board_unlock(NULL);
}
#endif

#if CONFIG_AIR
// Each pass, booted or not: the samples of an open P25, NXDN or YSF session (rxtap_d578uv.c)
__attribute__((hot)) static void air_pass(void)
{
	(void)air_tap_poll();
}
#endif

static const sct_board_t sct = {
	.link = &chip_link,
	.port = &port,
	.ident = "sct3258-",
	.ident_word = 0x7DF0,
	.ident_word_ok = 0xA501,
	.boot_timeout_ms = BOOT_TIMEOUT_MS,
	.poll_ms = MODEM_POLL_MS,
#if CONFIG_AIR
	.each = air_pass,
#endif
};

// board.chip_reg_bytes's baseband fields: n > 0 writes, n == 0 queries (sct_board_field_io)
int d578uv_modem_field_bytes(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, uint8_t *out, uint8_t cap)
{
	return sct_board_field_io(type, id, data, n, n == 0, out, cap);
}

// board.chip_reg's baseband fields: a field of up to 4 bytes, MSB first
bool d578uv_modem_field(uint8_t type, uint8_t id, uint32_t *val, bool write)
{
	return sct_board_field(type, id, val, write);
}

// hal_radio_t.mic_gain's digital half: P25, NXDN, YSF and DMR take the microphone from the codec. A byte store each,
// taken by the next transmission's codec writes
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
	cal_values();
	sct_board_init(&sct);
	RTOS_TASK(sct_board_task, "modem", MODEM_TASK_STACK, NULL, MODEM_TASK_PRIORITY, NULL);
#if CONFIG_IMBE
	RTOS_TASK(vocoder_task, "vocoder", VOCODER_TASK_STACK, NULL, VOCODER_TASK_PRIORITY, &vocoder);
#endif
}

// 2, ready with the phase reversed: with the RF chip's DMR AF output (inverted where the LO is above the signal,
// qa4818.h), that is the polarity the baseband gets on both bands. With 1, no call decodes
void d578uv_modem_carrier(bool carrier)
{
	sct_board_carrier(carrier);
}

#if CONFIG_CROSSBAND
// Crossband repeat between FM and DMR (docs/spec/hardware-anytone.md, "Crossband repeat between FM and DMR"). The codec's left input is the microphone (IN1L);
// the receiver's demodulated signal, the 4FSK in DMR, is on the right one (IN2R). To encode what a receiver hears, the left
// amplifier takes IN2L against IN2R: page 1 registers 52 and 54, 40 kohm each. To send decoded voice, the right DAC takes the
// left channel's data (page 0 register 63), and the line output LOR, which feeds chip 0's 4FSK entry, sets the deviation
static const sct_codec_write_t route_rx[] = { { 1, 0x34, 0x20 }, { 1, 0x36, 0x20 } };
static const sct_codec_write_t route_rx_end[] = { { 1, 0x34, 0x80 }, { 1, 0x36, 0x80 } };

// The voice on its way out is shaped in the right DAC's processing block: PRB_P18 (register 60) is PRB_P17 (codec_start) with
// a compressor. Its first-order filter is the FM pre-emphasis, 750 us: N0 0.54, N1 -0.54 exp(-1 / (8 kHz 750 us)). The
// digital volume (66) lifts a quiet talker by 18 dB, and the compressor (68-70) takes it back above -24 dBFS, so a loud one
// goes up by 2 dB only. The DACs are off while the coefficients are written: the codec takes them only then
#define ROUTE_LOR_WIDE		29u	// dB: speech peaks near 5 kHz
#define ROUTE_LOR_NARROW	23u	// for a 12.5 kHz channel
#define ROUTE_DAC_OFF		0x16u
#define ROUTE_TX(lor) { \
	{ 0, 0x3F, ROUTE_DAC_OFF }, { 0, 0x3C, 18 }, \
	{ 46, 40, 0x45 }, { 46, 41, 0x1E }, { 46, 42, 0xB8 }, { 46, 44, 0xC5 }, { 46, 45, 0x7D }, { 46, 46, 0xBE }, \
	{ 0, 0x44, 0x3F }, { 0, 0x45, 0x00 }, { 0, 0x46, 0xA4 }, { 0, 0x42, 36 }, { 1, 0x13, (lor) }, { 0, 0x3F, 0xDA } }
static const sct_codec_write_t route_tx[] = ROUTE_TX(ROUTE_LOR_WIDE), route_tx_narrow[] = ROUTE_TX(ROUTE_LOR_NARROW);
#define ROUTE_TX_LOR_AT		10	// in route_tx_end: LOR at its calibrated level
static sct_codec_write_t route_tx_end[] = {
	{ 0, 0x3F, ROUTE_DAC_OFF }, { 0, 0x3C, 17 },
	{ 46, 40, 0x7F }, { 46, 41, 0xFF }, { 46, 42, 0xFF }, { 46, 44, 0 }, { 46, 45, 0 }, { 46, 46, 0 },
	{ 0, 0x44, 0 }, { 0, 0x42, 0 }, { 1, 0x13, 0 }, { 0, 0x3F, 0xD6 },
};
#define ROUTE_N(w)		((uint8_t)(sizeof(w) / sizeof((w)[0])))

void d578uv_modem_route(uint8_t route)
{
	static uint8_t now;		// the radio task's

	if (route == now) {
		return;
	}
	if (now == D578UV_ROUTE_RX) {
		sct_dmr_codec_route(route_rx_end, ROUTE_N(route_rx_end));
	} else if (now != D578UV_ROUTE_MIC) {
		route_tx_end[ROUTE_TX_LOR_AT].value = codec_writes[2].value;
		sct_dmr_codec_route(route_tx_end, ROUTE_N(route_tx_end));
	}
	now = route;
	if (route == D578UV_ROUTE_RX) {
		sct_dmr_codec_route(route_rx, ROUTE_N(route_rx));
	} else if (route == D578UV_ROUTE_TX) {
		sct_dmr_codec_route(route_tx, ROUTE_N(route_tx));
	} else if (route == D578UV_ROUTE_TX_NARROW) {
		sct_dmr_codec_route(route_tx_narrow, ROUTE_N(route_tx_narrow));
	} else {
		sct_dmr_codec_route(NULL, 0);
	}
}
#endif

bool d578uv_modem_synced(void)
{
	return sct_board_synced();
}

bool d578uv_modem_booting(void)
{
	return sct_board_booting();
}

uint8_t d578uv_modem_boot_result(void)
{
	return sct_board_boot_result();
}

#endif

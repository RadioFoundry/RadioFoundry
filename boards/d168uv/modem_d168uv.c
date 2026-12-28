// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D168UV baseband: the SCT3288 on SPI2 (PB12 chip select, PB13-PB15), its supply (PD7), reset (PD8), NMI and INT0
// (PD9, PD10), data-waiting (PD11) and packet-waiting (PD6) lines, on the shared SCT board glue (sct_board.h). The chip
// starts its application from its own flash (SCT_BOOT_ROM).
//
// On this radio the FM receive audio also passes through the chip (its demodulator input, its codec, its line out to
// the speaker amplifier), so FM needs the chip in analog mode: d168uv_modem_analog asks for it, and the radio task's
// status poll sends it once the chip runs (d168uv_modem_analog_step)
#include <stddef.h>
#include <string.h>
#include "d168uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "modem/sct/sct_host.h"
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_ident.h"
#include "modem/sct/sct_spi.h"
#include "modem/sct/sct_link.h"
#include "modem/sct/sct_board.h"
#if CONFIG_AIR
#include "modem/sct/sct_ring.h"
#endif
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"

#if CONFIG_DMR

#if CONFIG_AIR && (CONFIG_P25 || CONFIG_NXDN)
#define MODEM_TASK_STACK	566	// words: 1,920 bytes deep with the ring's reader (make stack-check), the overhead and margin
#else
#define MODEM_TASK_STACK	428	// words, as on the other SCT3288 radio; make stack-check checks it
#endif
#define MODEM_TASK_PRIORITY	(configMAX_PRIORITIES - 2)
#if CONFIG_AIR
#define AIR_TASK_STACK		752	// words: 2,664 bytes deep (make stack-check: YSF voice), the overhead and margin
#define AIR_TASK_PRIORITY	MODEM_TASK_PRIORITY
#endif
#if CONFIG_IMBE
// Just below the modem task: the poll preempts an encode
#define VOCODER_TASK_STACK	376	// words: 1,152 bytes deep with the IMBE encoder (make stack-check), the overhead and margin
#define VOCODER_TASK_PRIORITY	(MODEM_TASK_PRIORITY - 1)
#endif
#define MODEM_POLL_MS		2
#define BOOT_TIMEOUT_MS		5000
#define SPI_MAX_HZ		SCT_SPI_GAPLESS_HZ	// no gap to wait out: blocks go by DMA
#define SCT_SPI_AF		0u		// gd32f30x: the SPI pins' output mode, no AF number

static const sct_spi_pins_t pins = {
	.nss = { PIN_SCT_NSS }, .sck = { PIN_SCT_SCK }, .miso = { PIN_SCT_MISO }, .mosi = { PIN_SCT_MOSI },
	.power = { PIN_SCT_POWER }, .reset = { PIN_SCT_RESET }, .nmi = { PIN_SCT_CTL9 }, .int0 = { PIN_SCT_CTL10 },
	.hobi = { PIN_SCT_HOBI }, .ready2 = { PIN_SCT_READY2 },
	.spi = MCU_SPI2, .af = SCT_SPI_AF, .max_hz = SPI_MAX_HZ,
};
static sct_spi_t link;	// its bus and lines from pins (d168uv_modem_init)
static sct_rx_t rx;

// ---- The set-up after the boot (sct_voice_t): the internal codec, the vocoder and the digital gains ----
static const uint8_t spk_gain[2] = { 0x23, 0x27 };
static const uint8_t mic_gain[2] = { 0x20, 0x00 };	// with mic_digi_tx: digital speech near the reference level
static const uint8_t voc_analog = 0x10, voc_dmr = 0x0C;
static const uint8_t codec_before[][2] = { { 0x0B, 0x02 }, { 0x0B, 0x82 }, { 0x11, 0x00 } };
static const uint8_t codec_after[][2] = { { 0x08, 0x00 }, { 0x09, 0x00 }, { 0x11, 0x00 }, { 0x0F, 0x90 }, { 0x10, 0x00 } };
static const sct_field_t setup_fields[] = {
	{ SCT_F_VOCODER_SEL, 1, &voc_analog },
	{ SCT_F_VOCODER_SEL, 1, &voc_dmr },
	{ SCT_F_DIGI_SPK_GAIN, sizeof(spk_gain), spk_gain },
	{ SCT_F_DIGI_MIC_GAIN, sizeof(mic_gain), mic_gain },
};

static const sct_voice_t setup = {
	.codec = 4,	// the internal codec
	.int_codec = codec_before,
	.int_codec_count = sizeof(codec_before) / sizeof(codec_before[0]),
	.int_codec_after = codec_after,
	.int_codec_after_count = sizeof(codec_after) / sizeof(codec_after[0]),
	.vocoder = 4,
	.fields = setup_fields,
	.field_count = sizeof(setup_fields) / sizeof(setup_fields[0]),
};

static const sct_host_t host = {
	.write = sct_spi_write,
	.read = sct_spi_read,
	.reset = sct_spi_board_reset,
	.realign = sct_spi_realign,
	.delay_ms = hal_delay_ms,
	.now_ms = hal_millis,
	.ctx = &link,
	.boot = SCT_BOOT_ROM,
	.voice = &setup,
	.app_kick = sct_spi_board_kick,
	.app_started = sct_spi_board_started,
#if CONFIG_AIR
	.read_bulk = sct_spi_read_bulk,
#endif
};

#if CONFIG_AIR
// P25 and NXDN receive from the chip's own demodulator (sct_ring.h): PC0's tap is band-passed by the board. The
// dibits read: 213 ms at 4800 symbols/s
static sct_ring_t ring;
static sct_pkt_t ring_pkt;
static uint8_t bulk[SCT_LINK_BULK_BYTES];
static uint8_t ring_dibits[1024];
static sct_link_t chip_link = {
	.host = &host, .rx = &rx, .now_us = hal_micros, .tap_pkt = &ring_pkt, .bulk = bulk, .ring = &ring,
};
#else
static sct_link_t chip_link = { .host = &host, .rx = &rx, .now_us = hal_micros };
#endif

// ---- The DMR engine's port ----

#define CR_READY	2u	// CARRIER_READY after each transmission
// The DMR start: the vocoder back from analog, DMR_OFFSET until the calibration's is known, the squelch's fixed
// levels and the demodulator's auto calibration
static const uint8_t dmr_offset[8] = { 0x00, 0x7D, 0x02, 0xD0, 0x02, 0xD0, 0x02, 0xD0 };
static const uint8_t sq_level[12] = { 0x00, 0x00, 0x00, 0x3C, 0x0E, 0x10, 0x0A, 0x28, 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t demod_gain[2] = { 0x00, 0x00 };
static const uint8_t st_2f[1] = { 0x01 }, st_41[5] = { 0x00, 0x2F, 0x00, 0x00, 0x00 }, st_2c[2] = { 0x10, 0x00 };
static const uint8_t st_6b[12] = { 0x08, 0x00, 0x08, 0x00, 0x61, 0xA8, 0x80, 0x00, 0x40, 0x00, 0x00, 0x00 };
static const uint8_t st_39[12] = { 0x08, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0xF4, 0x08, 0x00, 0xF2, 0x30 };
static const sct_field_t start_fields[] = {
	{ SCT_F_VOCODER_SEL, 1, &voc_dmr },
	{ 0x2F, 1, st_2f }, { 0x41, 5, st_41 }, { 0x2C, 2, st_2c }, { 0x6B, 12, st_6b }, { 0x39, 12, st_39 },
	{ SCT_F_DMR_OFFSET, sizeof(dmr_offset), dmr_offset },
	{ SCT_F_SQ_LEVEL, sizeof(sq_level), sq_level },
	{ SCT_F_DEMOD_GAIN, sizeof(demod_gain), demod_gain },
};

// The modulator's gain (MOD_GAIN, Q16.11), sent before each transmission: in the DMR start alone it sets nothing
// (modem-sct.md 3). 0x127B gives the 1944 Hz outer deviation, at 461 and 146 MHz alike
static const uint8_t mod_gain[2] = { 0x12, 0x7B };
static const sct_field_t tx_fields[] = {
	{ SCT_F_MOD_GAIN, sizeof(mod_gain), mod_gain },
};

// While the chip records for a P25 or NXDN transmission: its DAC drives the line out to the modulation, and the work
// mode's loop-back would add the looped microphone to the air modem's symbols
static const uint8_t spk_mute[2] = { 0x00, 0x00 };
static const sct_field_t rec_fields[] = { { SCT_F_DIGI_SPK_GAIN, sizeof(spk_mute), spk_mute } };
static const sct_field_t rec_end_fields[] = { { SCT_F_DIGI_SPK_GAIN, sizeof(spk_gain), spk_gain } };

// The microphone's codec gain (ADC-left PGA; bit 6 = +20 dB) while a digital transmission records: 0x00 in receive,
// as int_codec_after sets it, leaves digital speech about 44 dB under the reference level
// Its PGA in 0.5 dB codes, 0x00-0x2D; the digital modes' level and FM's (d168uv_modem_analog_tx), each moved by the
// Mic gain setting (d168uv_modem_mic_gain)
#define CODEC_MIC_GAIN	0x10u
#define MIC_BOOST	0x40u
#define MIC_GAIN_DIGI	0x0Bu	// with MIC_BOOST: nominal speech at -20 dBov active, peaks -6 dBFS at Mic gain 5
#define MIC_GAIN_FM	0x1Eu	// nominal speech peaks (99 %) at 1.77 kHz on a 12.5 kHz channel
#define MIC_CODE_MAX	0x2Du
#define MIC_BOOST_CODES	40	// MIC_BOOST is 20 dB
static sct_codec_write_t mic_digi_tx = { 0, CODEC_MIC_GAIN, MIC_BOOST | MIC_GAIN_DIGI };
static const sct_codec_write_t mic_digi_rx = { 0, CODEC_MIC_GAIN, 0x00 };
static volatile int8_t mic_codes;	// the Mic gain setting's offset, 2 codes a dB

static uint8_t mic_code(uint8_t base)
{
	int c = (int)base + mic_codes;
	return (uint8_t)(c < 0 ? 0 : c > (int)MIC_CODE_MAX ? (int)MIC_CODE_MAX : c);
}

// hal_radio_t.mic_gain: a store each, taken by the next transmission
void d168uv_modem_mic_gain(int8_t db)
{
	mic_codes = (int8_t)(2 * db);
	// Below the PGA's bottom code the boost comes off, or the lowest settings would all be the same level
	bool boost = (int)MIC_GAIN_DIGI + mic_codes >= 0;
	mic_digi_tx.value = boost ? (uint8_t)(MIC_BOOST | mic_code(MIC_GAIN_DIGI)) : mic_code(MIC_GAIN_DIGI + MIC_BOOST_CODES);
}

static uint8_t port_tx_fields(const sct_field_t **fields, void *ctx)
{
	(void)ctx;
	*fields = tx_fields;
	return sizeof(tx_fields) / sizeof(tx_fields[0]);
}

static volatile bool analog_on;	// the chip is set up for FM

// A field of the board's own (the analog set-up, the debug link) leaves analog mode as it is
static bool port_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	if (!sct_board_field_sending())
		analog_on = false;	// the engine runs: its start's PROCESS_MODE and vocoder leave analog mode
	return sct_board_send(buf, len, ctx);
}

#define field_io	sct_board_field_io

static const sct_dmr_port_t port = {
	.send = port_send,
	.call_option = { 0x01, 0x40, 0x42, 0x4F, 0x08 },	// byte 0 bit 6 clear: the board reports its carrier
	.report_field = 0xFF,
	.slot_sync = true,	// NEW_EVENT 8 and 17: sync lost per slot
	.no_own_id = true,
	.rx_ready = CR_READY,
	.rx_settle_ms = 14,
	.cr_late_keep = true,	// the WX4818N's noise reading lags the carrier by most of a burst
	.tx_first_ms = 120,
	.tx_aux = sct3288_tx_aux,
	.tx_aux_ok = sct3288_tx_aux_ok,
	.burst_edges = d168uv_burst_edges,
	.start_fields = start_fields,
	.start_count = sizeof(start_fields) / sizeof(start_fields[0]),
	.tx_fields = port_tx_fields,
	.codec_internal = true,
	.codec_tx = &mic_digi_tx,
	.codec_rx = &mic_digi_rx,
	.codec_rec = &mic_digi_tx,
	.codec_rec_end = &mic_digi_rx,
	.codec_rec_count = 1,
	.rec_fields = rec_fields,
	.rec_end_fields = rec_end_fields,
	.rec_field_count = sizeof(rec_fields) / sizeof(rec_fields[0]),
	.ready = sct_board_ready,
#if CONFIG_IMBE
	// The DMR image's microphone recorder (VOCODER_IO_SET bit 0) and its playback of the MCU's blocks (bit 7),
	// one at a time (modem-sct.md 7.3)
	.pcm_rec_io = 0x01,
	.pcm_play_io = 0x80,
	.pcm_wake = sct_board_pcm_wake,
	.pcm_wait = sct_board_pcm_wait,
#endif
	.lock = sct_board_lock,
	.unlock = sct_board_unlock,
	.probe_ms = 250,	// the SPI link's word framing can slip: found before a key-up needs it (sct_link.c)
};

void d168uv_modem_carrier(bool carrier)
{
	sct_board_carrier(carrier);
}

static const sct_board_t sct = {
	.link = &chip_link,
	.port = &port,
	.ident = "sct3288-",
	.boot_timeout_ms = BOOT_TIMEOUT_MS,
	.no_voice_ok = true,
	.poll_ms = MODEM_POLL_MS,
	.burst_count = d168uv_burst_count,
#if CONFIG_AIR
	.ring = &ring,
	.ring_dibits = ring_dibits,
	.ring_size = sizeof(ring_dibits),
#endif
};

// ---- FM through the chip ----

// The analog receive set-up: carrier and work mode idle first, the analog vocoder, analog processing (process mode
// 0x80), no subaudio filter, ANALOG_CONFIG, the PCM paths off, the speaker gain, then the receive work mode and the
// carrier. ANALOG_CONFIG's first byte is 0x80 plus its flags: 0xC0 for 12.5 kHz, with IF_CH_SEL and BB_CH_SEL (0x0A)
// for 25 kHz
static const uint8_t zero3[3] = { 0, 0, 0 };
static const uint8_t work_rx[3] = { 0x01, 0x00, 0x00 };	// RX: the analog audio runs only in a receive work mode
static const uint8_t cr_ready = CR_READY;
static const uint8_t pmode_analog = 0x80;	// above 0x80 keeps only the low 7 bits: 0x82 is DMR mode 2
static const uint8_t subaudio_off[2] = { 0x04, 0x00 };
#define CFG_NARROW	0xC0u
#define CFG_WIDE	0xCAu
static uint8_t analog_cfg[11] = { CFG_NARROW, 0x58, 0x00, 0x02, 0x30, 0x09, 0xC4, 0x05, 0xDC, 0x0E, 0xFF };
static const struct {
	uint8_t type, id, n;
	const uint8_t *d;
} analog_fields[] = {
	{ SCT_TYPE_CONTROL, SCT_F_CARRIER_READY, 1, zero3 },
	{ SCT_TYPE_DMR, SCT_F_WORK_MODE, 3, zero3 },
	{ SCT_TYPE_CONTROL, SCT_F_VOCODER_SEL, 1, &voc_analog },
	{ SCT_TYPE_CONTROL, SCT_F_PROCESS_MODE, 1, &pmode_analog },
	{ SCT_TYPE_CONTROL, SCT_F_SUBAUDIO, sizeof(subaudio_off), subaudio_off },
	{ SCT_TYPE_CONTROL, 0x3C, sizeof(analog_cfg), analog_cfg },	// ANALOG_CONFIG
	{ SCT_TYPE_CONTROL, SCT_F_VOCODER_IO_SET, 1, zero3 },
	{ SCT_TYPE_CONTROL, SCT_F_DIGI_SPK_GAIN, sizeof(spk_gain), spk_gain },
	{ SCT_TYPE_DMR, SCT_F_WORK_MODE, sizeof(work_rx), work_rx },
	{ SCT_TYPE_CONTROL, SCT_F_CARRIER_READY, 1, &cr_ready },
};
static volatile bool analog_want;
static bool chip_analog;	// analog fields sent since the last idle: the chip may run the analog receiver or transmitter

void d168uv_modem_analog(bool on, bool wide)
{
	uint8_t cfg = wide ? CFG_WIDE : CFG_NARROW;

	// Back to DMR: carrier and work mode idle before the DMR start's vocoder change, as the analog set-up does. A
	// vocoder change with the analog receiver running goes unanswered now and then, and the chip needs a restart
	if (!on && chip_analog && sct_board_booted()) {
		(void)field_io(SCT_TYPE_CONTROL, SCT_F_CARRIER_READY, zero3, 1, false, NULL, 0);
		(void)field_io(SCT_TYPE_DMR, SCT_F_WORK_MODE, zero3, 3, false, NULL, 0);
		chip_analog = false;
	}
	if (!on || cfg != analog_cfg[0])
		analog_on = false;	// sent again by the next step
	analog_cfg[0] = cfg;
	analog_want = on;
}

void d168uv_modem_analog_step(void)
{
	if (!analog_want || analog_on || !sct_board_booted())
		return;
	chip_analog = true;
	for (size_t i = 0; i < sizeof(analog_fields) / sizeof(analog_fields[0]); i++) {
		if (field_io(analog_fields[i].type, analog_fields[i].id, analog_fields[i].d, analog_fields[i].n, false,
			     NULL, 0) != 0)
			return;	// refused or not answered: the next poll sends the set-up again
	}
	analog_on = true;
}

bool d168uv_modem_analog_on(void)
{
	return analog_on;
}

// The analog transmit set-up: the microphone reaches the modulator only through the chip (its codec's microphone
// input, ADC and DAC, then the line out to the transmitter, PD1 high). Carrier and work mode idle, the microphone's
// codec gain, no subaudio (the RF chip makes the tone), ANALOG_CONFIG with FILTER_BYPASS and SKIP_EMP (flags 0x05),
// the transmit work mode, then CALL_START. Unkeyed: CALL_STOP and the receive gain; the receive set-up follows from
// the next status poll
#define CFG_TX_FLAGS	0x05u
static const uint8_t work_tx[3] = { 0x02, 0x00, 0x00 };
static const uint8_t mic_gain_rx = 0x00;	// the receive value as int_codec_after sets it
static const uint8_t subaudio_tx[2] = { 0x00, 0x00 };

bool d168uv_modem_analog_tx(bool on)
{
	if (!sct_board_booted())
		return false;
	analog_on = false;
	chip_analog = true;
	if (!on) {
		bool ok = field_io(SCT_TYPE_DMR, SCT_F_CALL_STOP, NULL, 0, false, NULL, 0) == 0;
		return field_io(SCT_TYPE_CODEC, CODEC_MIC_GAIN, &mic_gain_rx, 1, false, NULL, 0) == 0 && ok;
	}
	uint8_t cfg[sizeof(analog_cfg)];
	memcpy(cfg, analog_cfg, sizeof(cfg));
	cfg[0] |= CFG_TX_FLAGS;
	uint8_t mic_gain_tx = mic_code(MIC_GAIN_FM);
	const struct {
		uint8_t type, id, n;
		const uint8_t *d;
	} f[] = {
		{ SCT_TYPE_CONTROL, SCT_F_CARRIER_READY, 1, zero3 },
		{ SCT_TYPE_DMR, SCT_F_WORK_MODE, 3, zero3 },
		{ SCT_TYPE_CODEC, CODEC_MIC_GAIN, 1, &mic_gain_tx },
		{ SCT_TYPE_CONTROL, SCT_F_SUBAUDIO, sizeof(subaudio_tx), subaudio_tx },
		{ SCT_TYPE_CONTROL, 0x3C, sizeof(cfg), cfg },	// ANALOG_CONFIG
		{ SCT_TYPE_DMR, SCT_F_WORK_MODE, sizeof(work_tx), work_tx },
		{ SCT_TYPE_DMR, SCT_F_DMR_CALL_START, 0, NULL },
	};
	for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) {
		if (field_io(f[i].type, f[i].id, f[i].d, f[i].n, false, NULL, 0) != 0)
			return false;
	}
	return true;
}

// ---- Start-up and the board's hooks ----

void d168uv_modem_init(void)
{
	sct_spi_board_link(&link, &pins);
	sct_board_init(&sct);
	RTOS_TASK(sct_board_task, "modem", MODEM_TASK_STACK, NULL, MODEM_TASK_PRIORITY, NULL);
#if CONFIG_AIR
	RTOS_TASK(sct_board_air_task, "air", AIR_TASK_STACK, NULL, AIR_TASK_PRIORITY, NULL);
#endif
#if CONFIG_IMBE
	RTOS_TASK(sct_board_vocoder_task, "vocoder", VOCODER_TASK_STACK, NULL, VOCODER_TASK_PRIORITY, NULL);
#endif
}

bool d168uv_modem_booting(void)
{
	return sct_board_booting();
}

#endif

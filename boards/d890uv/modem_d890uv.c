// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D890UV DMR baseband: the SCT3288 on SPI2 (PB12 chip select, PB13-PB15), its supply (PC6), reset (PD8), two
// control lines (PD9, PD10) and its data-waiting line (PD11, GPIO2), with the SCT driver (drivers/modem/sct) on top.
// The chip keeps its application and vocoder in its own flash and starts them from its boot ROM (SCT_BOOT_ROM): no
// boot block, nothing from the user's file.
//
// To check on the radio, in this order: the chip greets after the reset (board.sct_boot "silent" if not: the reset
// sequence, the SPI clock and mode, the data-waiting line); the start command runs its application ("no_app" if not);
// the set-up fields below are answered ("no_voice": the application runs, the table needs work); the DMR start
// (dmr.* view keys); then receive and transmit audio, whose mux states and codec are not known yet
#include <stddef.h>
#include "d890uv.h"
#include "config.h"
#include <string.h>
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "hal_audio.h"
#include "modem/sct/sct_host.h"
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_spi.h"
#include "modem/sct/sct_link.h"
#include "modem/sct/sct_ident.h"
#include "modem/sct/sct_board.h"
#if CONFIG_NXDN
#include "modem/sct/sct_nxdn.h"
#endif
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"

#if CONFIG_DMR

// make stack-check: 1,324 bytes deepest (a chip restart's engine start down to a vocoder play's send), with the port's
// 212 and the 128 margin
#define MODEM_TASK_STACK	428	// words: 1,324 bytes deep (make stack-check), with the overhead, the margin and a few
#define MODEM_TASK_PRIORITY	(configMAX_PRIORITIES - 2)
#if CONFIG_AIR
// The air modes' poll (sct_board_air_task)
#define AIR_TASK_STACK		612	// words: 2,100 bytes deep (make stack-check: a YSF voice frame starts the voice stream), with the overhead and margin
#define AIR_TASK_PRIORITY	MODEM_TASK_PRIORITY
#endif
#if CONFIG_IMBE
// Just below the modem task: the poll and the air task preempt an encode
#define VOCODER_TASK_STACK	516	// words: 1,696 bytes deep with the IMBE encoder (make stack-check), the overhead and margin
#define VOCODER_TASK_PRIORITY	(MODEM_TASK_PRIORITY - 1)
#endif
#define MODEM_POLL_MS		2
// The boot ROM's greeting and the application's start: the chip's own flash, so likely well within this
#define BOOT_TIMEOUT_MS		5000
// The SCT3288's slave clock limit (500 ns cycle, its datasheet): SPI2 runs at the fastest divider step below it
#define SPI_MAX_HZ		2000000u

static volatile bool nx_on;		// the chip runs its NXDN image: modem_task owns the chip, the DMR engine waits
static sct_rx_t rx;

// ---- The SPI link (sct_board.h): PD9 and PD10 are the chip's NMI and INT0, PD11 data waiting, PD7 packet waiting ----

static const sct_spi_pins_t pins = {
	.nss = { PIN_SCT_NSS }, .sck = { PIN_SCT_SCK }, .miso = { PIN_SCT_MISO }, .mosi = { PIN_SCT_MOSI },
	.power = { PIN_SCT_POWER }, .reset = { PIN_SCT_RESET }, .nmi = { PIN_SCT_CTL9 }, .int0 = { PIN_SCT_CTL10 },
	.hobi = { PIN_SCT_HOBI }, .ready2 = { PIN_SCT_READY2 },
	.spi = MCU_SPI2, .af = SCT_SPI_AF, .max_hz = SPI_MAX_HZ,
};
static sct_spi_t link;	// its bus and lines from pins (d890uv_modem_init)

// ---- The set-up after the boot (sct_voice_t, docs/spec/modem-sct.md 2) ----
// The chip's internal codec, its vocoder, the vocoder's analog and DMR paths and the digital gains (Q16.11). A field
// refused or not answered ends the set-up with SCT_BOOT_NO_VOICE, which still counts as booted: the DMR engine needs
// none of them
#define SETUP_CODEC		4	// the internal codec
#define SETUP_VOCODER		4
static const uint8_t spk_gain[2] = { 0x1F, 0x40 };
// The DMR vocoder's microphone gain (Q4.11, 2048 = 0 dB), after the PGA (MIC_GAIN_DMR): the two together, +29.3 dB,
// put DMR speech within 4 dB of FM's level; 3.3 dB here left it 22 dB under FM
static const uint8_t mic_gain[2] = { 0x49, 0xE2 };
static const uint8_t voc_analog = 0x10, voc_dmr = 0x0C;
// The internal codec's registers (reg, value): its input path before the vocoder starts, its levels after the gains
static const uint8_t codec_before[][2] = { { 0x0B, 0x02 }, { 0x0B, 0x82 }, { 0x11, 0x00 } };
// The microphone's gain register: its PGA in 0.5 dB codes, 0x00-0x2D (0x2E mutes; bit 6, a 20 dB boost, never set).
// The digital modes' level and FM's (d890uv_modem_fm_tx), each moved by the Mic gain setting (d890uv_modem_mic_gain)
#define CODEC_MIC_GAIN	0x10u
// At Mic gain 5, nominal speech (ITU-T P.64, 89 dB SPL at 25 mm): digital modes -19 dBov active, peaks -6 dBFS;
// FM peaks (99 %) at 66 % of 2.5 kHz, so louder talkers reach the limiter, not clipping. The digital modes' code is
// 20 above the bottom, so Mic gain 0 (-10 dB) is still a step below 1, not the PGA's floor
#define MIC_GAIN_DMR	0x14u
#define MIC_GAIN_FM	0x17u
#define MIC_CODE_MAX	0x2Du	// +22.5 dB, the PGA's top
static const uint8_t codec_after[][2] = { { 0x08, 0x00 }, { 0x09, 0x00 }, { 0x11, 0x00 }, { 0x08, 0x00 }, { 0x0F, 0x90 },
					   { CODEC_MIC_GAIN, MIC_GAIN_DMR } };
static const sct_field_t setup_fields[] = {
	{ SCT_F_VOCODER_SEL, 1, &voc_analog },
	{ SCT_F_VOCODER_SEL, 1, &voc_dmr },
	{ SCT_F_DIGI_SPK_GAIN, sizeof(spk_gain), spk_gain },
	{ SCT_F_DIGI_MIC_GAIN, sizeof(mic_gain), mic_gain },
};

static const sct_voice_t setup = {
	.codec = SETUP_CODEC,
	.int_codec = codec_before,
	.int_codec_count = sizeof(codec_before) / sizeof(codec_before[0]),
	.int_codec_after = codec_after,
	.int_codec_after_count = sizeof(codec_after) / sizeof(codec_after[0]),
	.vocoder = SETUP_VOCODER,
	.fields = setup_fields,
	.field_count = sizeof(setup_fields) / sizeof(setup_fields[0]),
};

static sct_host_t host = {	// not const: boot_image switches app_addr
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
};

// ---- The microphone's gain and FM voice transmit ----

static volatile int8_t mic_codes;	// the Mic gain setting's offset, 2 codes a dB
// The digital modes' gain: at each DMR transmission start (port.codec_tx) and before the encoder records for P25,
// NXDN or YSF (codec_rec, the mic push); the chip keeps it until FM changes it
static sct_codec_write_t mic_digital = { 0, CODEC_MIC_GAIN, MIC_GAIN_DMR };

static uint8_t mic_code(uint8_t base)
{
	int c = (int)base + mic_codes;
	return (uint8_t)(c < 0 ? 0 : c > (int)MIC_CODE_MAX ? (int)MIC_CODE_MAX : c);
}

// hal_radio_t.mic_gain: a store each, taken by the next transmission
void d890uv_modem_mic_gain(int8_t db)
{
	mic_codes = (int8_t)(2 * db);
	mic_digital.value = mic_code(MIC_GAIN_DMR);
}

// The microphone reaches chip 0's modulator only through the chip: its codec's microphone input to its line output,
// in the analog vocoder's transmit work mode (switch state 6). Carrier and work mode idle, the analog vocoder and
// process mode, no subaudio (chip 0 makes the tone), the transmit work mode, the microphone's codec gain, then
// CALL_START. Without the analog vocoder the chip refuses the subaudio field and nothing reaches the modulator
static const uint8_t fm_pmode = 0x80;
static const uint8_t fm_zero[3] = { 0, 0, 0 }, fm_work_tx[3] = { 0x02, 0x00, 0x00 };

// Call from a task (the fields wait for the chip's answers)
bool d890uv_modem_fm_tx(bool on)
{
	if (!sct_board_booted())
		return false;
	if (!on) {
		uint8_t g = mic_digital.value;
		bool ok = sct_board_field_io(SCT_TYPE_DMR, SCT_F_CALL_STOP, NULL, 0, false, NULL, 0) == 0;
		ok = sct_board_field_io(SCT_TYPE_DMR, SCT_F_WORK_MODE, fm_zero, 3, false, NULL, 0) == 0 && ok;
		ok = sct_board_field_io(SCT_TYPE_CONTROL, SCT_F_VOCODER_SEL, &voc_dmr, 1, false, NULL, 0) == 0 && ok;
		return sct_board_field_io(SCT_TYPE_CODEC, CODEC_MIC_GAIN, &g, 1, false, NULL, 0) == 0 && ok;
	}
	uint8_t g = mic_code(MIC_GAIN_FM);
	const struct {
		uint8_t type, id, n;
		const uint8_t *d;
	} f[] = {
		{ SCT_TYPE_CONTROL, SCT_F_CARRIER_READY, 1, fm_zero },
		{ SCT_TYPE_DMR, SCT_F_WORK_MODE, 3, fm_zero },
		{ SCT_TYPE_CONTROL, SCT_F_VOCODER_SEL, 1, &voc_analog },
		{ SCT_TYPE_CONTROL, SCT_F_PROCESS_MODE, 1, &fm_pmode },
		{ SCT_TYPE_CONTROL, SCT_F_SUBAUDIO, 2, fm_zero },
		{ SCT_TYPE_DMR, SCT_F_WORK_MODE, 3, fm_work_tx },
		{ SCT_TYPE_CODEC, CODEC_MIC_GAIN, 1, &g },
		{ SCT_TYPE_DMR, SCT_F_DMR_CALL_START, 0, NULL },
	};
	for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) {
		if (sct_board_field_io(f[i].type, f[i].id, f[i].d, f[i].n, false, NULL, 0) != 0)
			return false;
	}
	return true;
}

#if CONFIG_AIR
// An air transmission (P25, NXDN, YSF from PB9) in switch state 6: the baseband's digital output passes the microphone
// on to the modulator beside PB9's samples and corrupts the symbols, so it is silent for the over. The encoder's
// microphone stream comes before that output and keeps its level
bool d890uv_modem_air_tx(bool on)
{
	static const uint8_t mute[2] = { 0, 0 };

	if (!sct_board_booted())
		return false;
	return sct_board_field_io(SCT_TYPE_CONTROL, SCT_F_DIGI_SPK_GAIN, on ? mute : spk_gain, sizeof(spk_gain), false,
				  NULL, 0) == 0;
}
#endif

// ---- The DMR engine's port ----

// The chip's link for the modem task (sct_link.h)
#if CONFIG_NXDN	// the mic push lives in the NXDN block for now
static bool dmr_packet(const uint8_t *pkt, uint16_t len, void *ctx);
#define DMR_PACKET	dmr_packet
#else
#define DMR_PACKET	NULL
#endif
static sct_link_t chip_link = {
	.host = &host, .rx = &rx, .now_us = hal_micros, .packet = DMR_PACKET,
};

static bool port_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	(void)ctx;
	if (nx_on)	// the NXDN image runs: the DMR engine's packets are dropped
		return true;
	return sct_board_send(buf, len, ctx);
}

// DMR_CALL_OPTION and REPORT_FIELD (docs/spec/modem-sct.md 3) as on the other SCT radios. Byte 0: the chip's own
// squelch off (bit 6 clear), so the board's carrier (d890uv_modem_carrier) starts the sync search. No RF control (the
// MCU keys the RF chip). Byte 2: four good CACH, two LC header repeats. Byte 3: every idle frame, CSBK, LC header and
// terminator reported. CARRIER_READY 2 (CR_READY) 14 ms after each transmission
#define CR_READY	2u
// The DMR start: DMR_OFFSET 0 until the calibration's is known, the squelch's fixed levels (no gain adjustment, LNA 2,
// AGC, OOBE every 80 ms, carrier thresholds 0x1770 / 0x157C for digital and analog) and the demodulator's auto
// calibration
static const uint8_t dmr_offset[8] = { 0x00, 0x7D, 0x02, 0xD0, 0x02, 0xD0, 0x02, 0xD0 };	// fixed until read from the calibration
static const uint8_t sq_level[12] = { 0x00, 0x00, 0x00, 0x3C, 0x0E, 0x10, 0x0A, 0x28, 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t demod_gain[2] = { 0x00, 0x00 };
// 0x2F and 0x2C: demodulator and filter words this radio's receive path needs. MODOUT_CONFIG (0x41) byte 1: transmit
// delay, 41.7 us steps, positive = earlier; 0x1B puts the inbound bursts on a repeater's slot grid (0.0 ms measured)
static const uint8_t st_2f[1] = { 0x01 }, st_41[5] = { 0x00, 0x1B, 0x00, 0x00, 0x00 }, st_2c[2] = { 0x10, 0x00 };
static const uint8_t st_6b[12] = { 0x08, 0x00, 0x08, 0x00, 0x61, 0xA8, 0x80, 0x00, 0x40, 0x00, 0x00, 0x00 };
static const uint8_t st_39[12] = { 0x08, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0xF4, 0x08, 0x00, 0xF2, 0x30 };
static const sct_field_t start_fields[] = {
	{ 0x2F, 1, st_2f }, { 0x41, 5, st_41 }, { 0x2C, 2, st_2c }, { 0x6B, 12, st_6b }, { 0x39, 12, st_39 },
	{ SCT_F_DMR_OFFSET, sizeof(dmr_offset), dmr_offset },
	{ SCT_F_SQ_LEVEL, sizeof(sq_level), sq_level },
	{ SCT_F_DEMOD_GAIN, sizeof(demod_gain), demod_gain },
};
static const sct_dmr_port_t port = {
	.send = port_send,
	.udt_crc_zeroed = true,
	.tx_aux = sct3288_tx_aux,
	.tx_aux_ok = sct3288_tx_aux_ok,
	.call_option = { 0x01, 0x40, 0x42, 0x4F, 0x08 },	// bytes 2-3: every header repeat reported (the voice count starts from the last)
	.report_field = 0xFF,
	.slot_sync = true,	// NEW_EVENT 8 and 17: sync lost per slot (byte 1 bit 6 of call_option)
	.no_own_id = true,
	.rx_ready = CR_READY,
	.rx_settle_ms = 14,
	.rx_rehunt = true,
	.tx_first_ms = 120,	// sooner, the first headers after WORK_MODE TX don't air or air damaged
	.start_fields = start_fields,
	.start_count = sizeof(start_fields) / sizeof(start_fields[0]),
	.codec_internal = true,
	.codec_tx = &mic_digital,
	.codec_rec = &mic_digital,
	.codec_rec_end = &mic_digital,
	.codec_rec_count = 1,
	.ready = sct_board_ready,
#if CONFIG_IMBE
	// The DMR image's microphone recorder (VOCODER_IO_SET bit 0) and its playback of the MCU's blocks (bit 7),
	// one at a time (modem-sct.md 7.3)
	.pcm_rec_io = 0x01,
	.pcm_play_io = 0x80,
	.pcm_wake = sct_board_pcm_wake,
	.pcm_wait = sct_board_pcm_wait,
#endif
	.burst_edges = d890uv_burst_edges,
	.lock = sct_board_lock,
	.unlock = sct_board_unlock,
	// The SPI link's word framing slips a byte now and then while the chip receives: found and set right before
	// a key-up needs it (sct_link.c)
	.probe_ms = 250,
};

#if CONFIG_NXDN
// NXDN on the chip's NXDN image (sct_nxdn.h; docs/spec/modem-sct.md 2). The driver's begin and end ask for the image
// (image_want); modem_task resets and boots the chip into it and back, so the DMR engine restarts after. The set-up
// below goes out first after each boot: the codec, the vocoder's paths and levels, the equalizer filters and the
// demodulator's words (docs/spec/modem-sct.md 7.4)
static volatile int8_t image_want = -1;	// -1 nothing asked; 0 the main image, 1 the NXDN image
static const uint8_t nx_setup[] = {	// records: k, TYPE, k field bytes
	2, 0x00, 0x2D, 0x04,
	2, 0x40, 0x0B, 0x02,
	2, 0x40, 0x0B, 0x82,
	1, 0x23, 0x33,
	2, 0x00, 0x10, 0x04,
	2, 0x00, 0x10, 0x10,
	2, 0x00, 0x10, 0x0C,
	12, 0x00, 0x70, 0x21, 0x83, 0xBC, 0x3C, 0xB1, 0x41, 0x01, 0x83, 0xC5, 0x3B, 0xB9,
	12, 0x00, 0x70, 0x22, 0xA6, 0xAD, 0x3E, 0x56, 0x40, 0x1A, 0xA6, 0xAD, 0x3E, 0x3C,
	12, 0x00, 0x70, 0x23, 0x84, 0x6B, 0x3C, 0xB1, 0x40, 0x35, 0x84, 0x6C, 0x3C, 0x7E,
	12, 0x00, 0x70, 0x01, 0x83, 0xBC, 0x3C, 0xB1, 0x41, 0x01, 0x83, 0xC5, 0x3B, 0xB9,
	12, 0x00, 0x70, 0x02, 0xA6, 0xAD, 0x3E, 0x56, 0x40, 0x1A, 0xA6, 0xAD, 0x3E, 0x3C,
	12, 0x00, 0x70, 0x03, 0x84, 0x6B, 0x3C, 0xB1, 0x40, 0x35, 0x84, 0x6C, 0x3C, 0x7E,
	13, 0x06, 0x6C, 0x00, 0x00, 0x00, 0x3C, 0x01, 0xF4, 0x00, 0xFA, 0x01, 0xF4, 0x00, 0xFA,
	3, 0x06, 0x1C, 0x00, 0x00,
	3, 0x00, 0x69, 0x1F, 0x40,
	3, 0x00, 0x68, 0x0B, 0xB8,
	2, 0x40, 0x08, 0x00,
	2, 0x40, 0x09, 0x00,
	2, 0x40, 0x11, 0x00,
	2, 0x40, 0x08, 0x00,
	2, 0x40, 0x0F, 0x90,
	2, 0x40, 0x10, 0x14,
	13, 0x00, 0x6B, 0x08, 0x00, 0x08, 0x00, 0x61, 0xA8, 0x80, 0x00, 0x40, 0x00, 0x00, 0x00,
	13, 0x00, 0x39, 0x08, 0x00, 0x08, 0x00, 0x08, 0x00, 0x01, 0xF4, 0x08, 0x00, 0xF2, 0x30,
	3, 0x06, 0x2C, 0x10, 0x00,
};

static bool nx_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	(void)ctx;
	return sct_host_send(&host, buf, len);
}

static void nx_image(bool nxdn, void *ctx)
{
	(void)ctx;
	image_want = nxdn ? 1 : 0;
}

static const sct_nxdn_port_t nx_port = {
	.send = nx_send, .image = nx_image, .setup = nx_setup, .setup_len = sizeof(nx_setup),
};
#endif

#if CONFIG_NXDN
static volatile uint32_t push_seq;	// blocks received: the one last written is push_blk[push_seq & 1]
static volatile uint32_t push_bad;	// field-0x00 reports of another length

// The chip into one of its images: a reset and a boot. Back in the main image the DMR engine starts over
#define NX_RETRY_MS	3000u	// the NXDN image's boot failed: the next try
static uint32_t nx_boot_ms;

static void boot_image(bool nxdn)
{
	sct_board_lock(NULL);
	nx_on = nxdn;
	sct_board_unlock(NULL);
	host.app_addr = nxdn ? SCT_NXDN_IMAGE : 0u;
	bool up = sct_board_boot();
	nx_boot_ms = hal_millis();
	if (nxdn && up)
		sct_nxdn_booted(nx_boot_ms);
	if (!nxdn)
		sct_dmr_restarted(up, nx_boot_ms);
}

static void nx_packet(const uint8_t *pkt, uint16_t len, void *ctx)
{
	(void)ctx;
	sct_nxdn_packet(pkt, len, hal_millis());
}

#define MIC_BLOCK_SAMPLES 160u	// one 8 kHz block: AUDIO_BLOCK_SAMPLES (hal_audio.h)

// ---- The microphone's PCM push ----
// With WORK_MODE loop 3 and VOCODER_IO_SET bit 0 the chip reports its 8 kHz speech buffer every 20 ms by itself: a
// SPEECH_SAMPLES field (0x00) in a TYPE 0x20 packet, `00 count_hi count_lo` then count words, little endian. The chip
// leaves DMR receive meanwhile, so the push runs only while the PCM stream is on
#define PUSH_HDR	9u	// sync (3), LEN (2), TYPE, field, count (2)
static int16_t push_blk[2][MIC_BLOCK_SAMPLES];
static void (*volatile push_notify)(void);

static bool push_packet(const uint8_t *pkt, uint16_t len)
{
	if (len < PUSH_HDR || pkt[5] != SCT_TYPE_READ || pkt[6] != 0x00u)
		return false;
	uint16_t n = (uint16_t)(pkt[7] << 8 | pkt[8]);
	if (n != MIC_BLOCK_SAMPLES || len < PUSH_HDR + 2u * n) {
		push_bad++;
		return push_notify != NULL;
	}
	uint32_t seq = push_seq + 1u;
	int16_t *b = push_blk[seq & 1u];
	for (uint16_t i = 0; i < n; i++)
		b[i] = (int16_t)(pkt[PUSH_HDR + 2u * i] | pkt[PUSH_HDR + 2u * i + 1u] << 8);
	push_seq = seq;
	void (*cb)(void) = push_notify;
	if (cb == NULL)
		return false;	// the driver's PCM stream (pcm_rec_io) takes the block
	cb();
	return true;
}

static bool push_field(uint8_t type, uint8_t id, const uint8_t *d, uint8_t n)
{
	return sct_board_field_io(type, id, d, n, false, NULL, 0) == 0;
}

// Call from a task (the fields wait for the chip's answers). notify runs in the modem task after each block
static uint8_t push_gain;	// the codec gain the stream runs at

bool d890uv_mic_push_start(void (*notify)(void))
{
	static const uint8_t zero[3] = { 0, 0, 0 }, loop[3] = { 0x03, 0x03, 0x00 }, frame = 0x02;
	const uint8_t io = 0x01, g = mic_digital.value;	// the microphone only, at the digital modes' gain

	push_notify = notify;
	push_gain = g;
	if (push_field(SCT_TYPE_CODEC, CODEC_MIC_GAIN, &g, 1) &&
	    push_field(SCT_TYPE_DMR, SCT_F_CARRIER_READY, zero, 1) &&
	    push_field(SCT_TYPE_DMR, SCT_F_WORK_MODE, zero, 3) &&
	    push_field(SCT_TYPE_DMR, SCT_F_PROCESS_MODE, &frame, 1) &&
	    push_field(SCT_TYPE_DMR, SCT_F_WORK_MODE, loop, 3) &&
	    push_field(SCT_TYPE_CONTROL, SCT_F_VOCODER_IO_SET, &io, 1))
		return true;
	d890uv_mic_push_stop();	// some of the fields may have gone through: back to receive
	return false;
}

// The stream outlives a transmission: a Mic gain change while it runs is written here (the audio task)
void d890uv_mic_push_gain(void)
{
	uint8_t g = mic_digital.value;

	if (g != push_gain && push_field(SCT_TYPE_CODEC, CODEC_MIC_GAIN, &g, 1))
		push_gain = g;
}

void d890uv_mic_push_stop(void)
{
	static const uint8_t zero[3] = { 0, 0, 0 };

	(void)push_field(SCT_TYPE_CONTROL, SCT_F_VOCODER_IO_SET, zero, 1);
	(void)push_field(SCT_TYPE_DMR, SCT_F_WORK_MODE, zero, 3);
	push_notify = NULL;
}

// The block last pushed, if newer than *seq (which it updates)
bool d890uv_mic_push_take(int16_t *out, uint32_t *seq)
{
	uint32_t s = push_seq;
	if (s == *seq)
		return false;
	memcpy(out, push_blk[s & 1u], sizeof push_blk[0]);
	*seq = s;
	return true;
}

// The DMR image's packets the board takes before the engine: the mic push
static bool dmr_packet(const uint8_t *pkt, uint16_t len, void *ctx)
{
	(void)ctx;
	if (push_packet(pkt, len))
		return true;
	return false;
}

// The task's pass while the NXDN image runs
static void nx_pass(void)
{
	if (!sct_board_booted()) {
		if (sct_nxdn_wanted() && hal_millis() - nx_boot_ms >= NX_RETRY_MS)
			boot_image(true);
		return;
	}
	sct_board_lock(NULL);
	sct_host_poll(&host, &rx, nx_packet, NULL);
	sct_nxdn_poll(hal_millis());
	sct_board_unlock(NULL);
}
#endif
#if !CONFIG_NXDN
// The mic push sits with the NXDN image's code for now: without it the vocoder gets no microphone
bool d890uv_mic_push_start(void (*notify)(void)) { (void)notify; return false; }
void d890uv_mic_push_stop(void) {}
void d890uv_mic_push_gain(void) {}
bool d890uv_mic_push_take(int16_t *out, uint32_t *seq) { (void)out; (void)seq; return false; }
#endif

#define REG_HOLD_MS	240	// how long into an over the two words are kept at zero
static void chip_reg_refresh(void)
{
	static const uint8_t r[2][5] = { { 0x3F, 0x39, 0x62, 0x00, 0x00 }, { 0x3F, 0x39, 0x63, 0x00, 0x00 } };
	static sct_pkt_t p;

	for (unsigned i = 0; i < 2u; i++) {
		sct_pkt_begin(&p, 0x00);
		sct_pkt_add_raw(&p, r[i], sizeof r[i]);
		uint16_t n = sct_pkt_end(&p, false);
		if (n != 0u)
			sct_link_send(&chip_link, p.buf, n);
	}
}

// The board's part of the modem task's pass (sct_board_t): the image switch and the NXDN image's own pass
static bool board_own(void)
{
#if CONFIG_NXDN
	int8_t want = image_want;

	if (want >= 0) {
		image_want = -1;
		if ((want == 1) != nx_on)
			boot_image(want == 1);
		else if (want == 1 && sct_board_booted())
			sct_nxdn_booted(hal_millis());	// an end and a begin before this pass: the image still runs
	}
	if (nx_on) {
		nx_pass();
		return true;
	}
#endif
	return false;
}

// Only in an over's first frames: kept up longer, the writes stop the chip's receive
static void board_poll_post(void)
{
	static uint32_t rt;
	uint32_t now = hal_millis(), k = d890uv_dmr_keyed_ms();

	if (k != 0u && k <= REG_HOLD_MS && now - rt >= 24u) {
		rt = now;
		chip_reg_refresh();
	}
}

static const sct_board_t sct = {
	.link = &chip_link,
	.port = &port,
	.ident = "sct3288-",
	.boot_timeout_ms = BOOT_TIMEOUT_MS,
	.no_voice_ok = true,
	.poll_ms = MODEM_POLL_MS,
	.own = board_own,
	.poll_post = board_poll_post,
	.burst_count = d890uv_burst_count,
#if CONFIG_NXDN
	.nxdn_stats = sct_nxdn_stats,
#endif
};

// ---- Start-up and the board's hooks ----

void d890uv_modem_init(void)
{
#if CONFIG_NXDN
	sct_nxdn_init(&nx_port);
#endif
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

void d890uv_modem_carrier(bool carrier)
{
	sct_board_carrier(carrier);
}

bool d890uv_modem_synced(void)
{
	return sct_board_synced();
}

bool d890uv_modem_booting(void)
{
	return sct_board_booting();
}


#endif


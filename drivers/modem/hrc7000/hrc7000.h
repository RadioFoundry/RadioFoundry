// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Open25-DM32 Authors
// HR_C7000 baseband (the modem inside the HR_C7000 SoC): register map, power-on set-up, FM modes, sub-audio, audio
// paths and the internal audio codec (docs/spec/modem-hrc7000.md 2, 4, 5.1, 8; hardware-dm32.md 9).
//
// The modem is memory mapped: 32-bit registers at 0x11000000, byte buffers at 0x16000000. The driver reaches both
// through the base pointers given to hrc7000_attach, so host tests can run it on plain arrays. Peripherals outside
// the modem (the DAC for the PA drive, the ADC, the IO mux) belong to the board.
#ifndef HRC7000_H
#define HRC7000_H

#include <stdint.h>
#include <stdbool.h>

#define HRC7000_REG_BASE	0x11000000u
#define HRC7000_BUF_BASE	0x16000000u

// --- Registers (byte offsets from HRC7000_REG_BASE) ---
#define C7_SYS_SOFT_RSTN	0x000u
#define C7_DAC_CONTROL		0x070u
#define C7_ADC_CONTROL		0x074u
#define C7_AUDIO_CONTROL	0x080u
#define C7_AUDIO_BUFFER_CLR	0x084u
#define C7_LINEOUT_CTRL		0x088u
#define C7_WORK_MODE		0x100u
#define C7_RF_MODE		0x104u
#define C7_SIG_CENTER		0x108u
#define C7_TX_IF_FREQ		0x10Cu
#define C7_RF_CONTROL		0x110u
#define C7_RF_MOD_BIAS		0x114u
#define C7_DEV_LIMITER		0x118u
#define C7_THRESHOLD		0x120u
#define C7_SEND_DATA_SYNC_H	0x12Cu
#define C7_SEND_DATA_SYNC_L	0x130u
#define C7_SEND_RC_SYNC_H	0x134u
#define C7_SEND_RC_SYNC_L	0x138u
#define C7_RECV_MS_SYNC_H	0x13Cu
#define C7_RECV_MS_SYNC_L	0x140u
#define C7_RECV_BS_SYNC_H	0x144u
#define C7_RECV_BS_SYNC_L	0x148u
#define C7_RECV_TDMA1_SYNC_H	0x14Cu
#define C7_RECV_TDMA1_SYNC_L	0x150u
#define C7_RECV_TDMA2_SYNC_H	0x154u
#define C7_RECV_TDMA2_SYNC_L	0x158u
#define C7_RECV_RC_SYNC_H	0x15Cu
#define C7_RECV_RC_SYNC_L	0x160u
#define C7_RECV_INFO_COUNT	0x164u
#define C7_REG_X06		0x168u
#define C7_RX_IF_FREQ		0x1B0u
#define C7_RF_RECV_DELAY	0x1B4u
#define C7_PI_CRC_MASK		0x350u
#define C7_RS_H_MASK		0x354u
#define C7_RS_H_INIT		0x358u
#define C7_RS_T_MASK		0x35Cu
#define C7_RS_T_INIT		0x360u
#define C7_CSBK_CRC_MASK	0x364u
#define C7_MBCH_CRC_MASK	0x368u
#define C7_DATAH_CRC_MASK	0x36Cu
#define C7_CRC8_INIT		0x380u
#define C7_LOCAL_CC		0x384u
#define C7_VOICE_EMB_CTRL	0x388u
#define C7_SCRAMBLE_REG		0x38Cu
#define C7_RX_TYPE_INFO		0x390u
#define C7_RX_INFO		0x394u
#define C7_SYS_INTERP_LIST	0x398u
#define C7_SYS_INTERP_MASK	0x39Cu	// 1 = enabled
#define C7_SYS_INTERP_CLEAR	0x3A0u
#define C7_INTERP_CLEAR		0x3B0u
#define C7_LAYER2_CONTROL	0x400u
#define C7_LAYER2_SLOTON	0x404u
#define C7_LAYER2_TXRX_CTRL	0x408u
#define C7_LAYER2_SEND_TYPE	0x418u
#define C7_LAYER2_STATUS	0x41Cu
#define C7_LAYER2_SLOT_PRE	0x424u
#define C7_LAYER2_BS_MODE	0x428u	// reset type H: a chip reset leaves it as it was (2.9)
#define C7_BS_CACH		0x438u
#define C7_FM_BANDWIDTH		0x500u
#define C7_FM_DEV_COEF		0x504u
#define C7_FM_SQL		0x508u
#define C7_SUBVOICE_COEF	0x50Cu
#define C7_FM_MOD		0x510u
#define C7_CTCSS_ADDR		0x518u
#define C7_USER_DEFINE_CTC	0x51Cu
#define C7_CDCSS_ADDR		0x520u
#define C7_TONE_SEND_CTRL	0x528u
#define C7_FM_TONE1		0x550u
#define C7_FM_TONE2		0x554u
#define C7_FM_TONE3		0x558u
#define C7_FM_TONE4		0x55Cu
#define C7_FM_PTT		0x560u
#define C7_FM_DECODE_FLAG2	0x568u
#define C7_FM_ADDR_SW		0x56Cu	// FM audio RAM half for the CPU: 1 = the first, 2 = the second (8.5)

// --- Buffers (byte offsets from HRC7000_BUF_BASE) ---
#define C7_TX_RAM		0x000u
#define C7_RX_RAM		0x4B0u
#define C7_FM_RX_AUDIO		(C7_RX_RAM + 0x30u)	// FM receive audio, two 512-byte halves (8.5)
#define C7_VOICE_RAM		0x960u	// 27 bytes, TX and RX
#define C7_PROMPT_FIFO		0x980u
#define C7_CODEC		0x9C0u	// internal audio codec, byte registers

// Codec registers (offsets from C7_CODEC)
#define C7_CODEC_AICR_DAC	0x08u
#define C7_CODEC_AICR_ADC	0x09u
#define C7_CODEC_CR_MIC1	0x0Bu
#define C7_CODEC_CR_MIC2	0x0Cu
#define C7_CODEC_CR_DAC		0x0Du	// b7 = mute line out
#define C7_CODEC_CR_ADC		0x0Fu	// b7 = mute the mic
#define C7_CODEC_CR_MIX		0x10u	// mixer: b7 enable, b6 load (1 = write), b5:0 the MIX_n address (DS 6.5.2.10)
#define C7_CODEC_DR_MIX		0x11u	// mixer data (DS 6.5.2.11)
#define C7_CODEC_CR_VIC		0x12u
#define C7_CODEC_CR_CK		0x13u
#define C7_CODEC_GCR_DACL	0x1Fu
#define C7_GCR_DACL_0DB		0x80u	// left shared, 0 dB
#define C7_CODEC_GCR_MIC1	0x23u
#define C7_CODEC_GCR_ADCL	0x25u
#define C7_CODEC_CR_DAC_AGC	0x2Bu
#define C7_CODEC_CR_ADC_AGC	0x2Fu
#define C7_CODEC_DR_ADC_AGC	0x30u

// WORK_MODE values: the only two the working firmware writes (2.1)
#define C7_WORK_MODE_FM		0x80u
#define C7_WORK_MODE_DMR	0x6Eu
#define C7_WORK_MODE_PHY	0x22u	// the physical layer in timeslot mode (DS 9.5.3): the CPU's 288 bits per slot, sent as is
#define C7_BS_MODE_RESET	0x900u	// LAYER2_BS_MODE's reset value: bs_idle_type 9, BS TX / RX off (2.9)

// AUDIO_CONTROL bits (8.1)
#define C7_AUDIO_RING_FULL	(1u << 31)
#define C7_AUDIO_RING_PLAY	(1u << 7)
#define C7_AUDIO_FM_PLAY	(1u << 6)
#define C7_AUDIO_PCM_SPK	(1u << 5)	// CPU-fed speaker PCM
#define C7_AUDIO_SIDETONE	(1u << 3)	// the modem's tone generator to the codec: the transmitted tone on the speaker
#define C7_AUDIO_PCM_MIC	(1u << 4)	// mic PCM to the CPU
#define C7_AUDIO_I2S_SLAVE	(1u << 1)
#define C7_AUDIO_TX_RAM		(1u << 0)	// the FM (and voice) transmit source: the TX RAM instead of the codec ADC

// FM_BANDWIDTH bits the flat paths clear (8.1)
#define C7_FM_BW_BANDPASS	(1u << 6)	// the voice band-pass, transmit and receive
#define C7_FM_BW_PREEMPH	(1u << 4)	// transmit pre-emphasis

// INTERP_CLEAR bits (2.4)
#define C7_INT_TS_TX		(1u << 0)
#define C7_INT_TS_RX		(1u << 1)
#define C7_INT_RF_TX		(1u << 2)
#define C7_INT_RF_RX		(1u << 3)
#define C7_INT_PCM_WR		(1u << 4)
#define C7_INT_PCM_RD		(1u << 5)

// PCM buffers in the system SRAM shared with the modem (160 bytes = 80 samples each, 10 ms)
#define C7_PCM_MIC_ADDR		0x18000000u
#define C7_PCM_SPK_ADDR		0x180000A0u
#define C7_PCM_SAMPLES		80u
// Prompt FIFO (speaker samples, 8 kHz, low byte first): 64 bytes per push while AUDIO_CONTROL b31 is clear
#define C7_PROMPT_FIFO_ADDR	0x16000980u
#define C7_PROMPT_CHUNK		32u

typedef struct {
	volatile uint32_t *regs;	// HRC7000_REG_BASE
	volatile uint8_t *buf;		// HRC7000_BUF_BASE
	uint32_t audio_ctl;		// shadow of AUDIO_CONTROL (the CPU's bits)
	uint32_t subvoice;		// SUBVOICE_COEF before a TX tone (hrc7000_tx_tone)
	bool tone_on;
	bool tail_mic_off : 1;		// the sub-audio tail muted the microphone (radio task, as tone_dcs)
	bool tone_dcs : 1;		// DCS was on before the tone (hrc7000_tx_pair): back on after it
	uint8_t subaudio_dev;		// SUBVOICE_COEF b15:8 at 12.5 kHz (SUBAUDIO_DEV_NARROW, set by power_on_init)
	// How far the modem advances its TX data, RF_CONTROL b20:16 in 100 us steps: the board's RF TX path delay. A larger
	// value puts the inbound burst earlier against the outbound. Set before power_on_init; 0 = HRC7000_TX_PRE_ON_DEF
	uint8_t tx_pre_on;		// here, in the padding before the pointers: no RAM of its own
	// Interrupts off around the AUDIO_CONTROL shadow's read-modify-write (hrc7000_set_crit); NULL = none
	uint32_t (*crit_enter)(void);
	void (*crit_exit)(uint32_t state);
	// FM transmit limiter, FM_DEV_COEF b23:16, at 12.5 and 25 kHz: the peak deviation of audio through the codec ADC
	// (the microphone, the codec mixer). The board sets it; 0 = HRC7000_FM_TX_LIMIT_DEF (8.1)
	uint8_t fm_tx_limit[2];
	// The RF TX interrupt's lead on each TX burst, RF_CONTROL b13:8 in 100 us steps: the board's time to switch its RF
	// chip to TX. Set with hrc7000_set_rf_tx_lead; 0 = HRC7000_RF_TX_LEAD_DEF (3.1 ms)
	uint8_t rf_tx_lead;
	// The speaker line out gain, GCR_DACL bits 5:0 (hrc7000_set_dac_gain; 0 = 0 dB). Power-on init and FM receive write
	// this one, so a board's soft volume on the PCM path survives them
	uint8_t dac_gain;
} hrc7000_t;

#define HRC7000_RF_TX_LEAD_DEF	31u	// 3.1 ms (gotchas 2.4)
#define HRC7000_TX_PRE_ON_DEF	4u	// 0.4 ms, the chip's reset value

static inline void hrc7000_wr(hrc7000_t *d, uint32_t off, uint32_t v) { d->regs[off / 4u] = v; }
static inline uint32_t hrc7000_rd(hrc7000_t *d, uint32_t off) { return d->regs[off / 4u]; }
static inline void hrc7000_codec_wr(hrc7000_t *d, uint8_t reg, uint8_t v) { d->buf[C7_CODEC + reg] = v; }
static inline uint8_t hrc7000_codec_rd(hrc7000_t *d, uint8_t reg) { return d->buf[C7_CODEC + reg]; }

void hrc7000_attach(hrc7000_t *d, volatile uint32_t *regs, volatile uint8_t *buf);
// The lock for the AUDIO_CONTROL shadow, once an interrupt changes it too (the platform's PCM mic meter): every
// hrc7000_audio_bits call, and so fm_rx, fm_tx, fm_idle and dmr_enter, then runs its update inside enter / exit.
// enter returns the state exit restores, so the lock nests (a caller that already holds it may call in)
void hrc7000_set_crit(hrc7000_t *d, uint32_t (*enter)(void), void (*exit_fn)(uint32_t state));

// --- Calibration values (hardware-dm32.md 11.3) ---
// SIG_CENTER: TX I and Q center = the factory TX center byte (128 without calibration)
static inline uint32_t hrc7000_sig_center(uint8_t tx_center) { return ((uint32_t)tx_center << 24) | ((uint32_t)tx_center << 16); }
// RF_MOD_BIAS_CTRL: two-point bias from the TX center, modulation balance (b x 0x0101) from the frequency
static inline uint32_t hrc7000_mod_bias(uint8_t tx_center, uint16_t modcal) { return (((uint32_t)tx_center + 384u) << 16) | modcal; }
#define HRC7000_MODCAL_DEFAULT	0x4D4Du	// before a TX frequency is known
// The two-point modulation's DC level from the TX center byte in its exact form, as one stock firmware computes
// it: round((1.228 + c x 0.422 / 128) x 1023 / 3.3), 381 at 0, 512 at 128 (hardware-db25d.md 6.4). Another's
// c + 384 above is its straight-line fit
uint16_t hrc7000_mod_dc(uint8_t tx_center);
// SIG_CENTER and RF_MOD_BIAS_CTRL with that level: its low byte in both low bytes of SIG_CENTER, all 10 bits in the
// bias
static inline uint32_t hrc7000_sig_center_dc(uint8_t tx_center)
{
	return hrc7000_sig_center(tx_center) | (uint32_t)(hrc7000_mod_dc(tx_center) & 0xFFu) * 0x0101u;
}
static inline uint32_t hrc7000_mod_bias_dc(uint8_t tx_center, uint16_t modcal)
{
	return (uint32_t)(hrc7000_mod_dc(tx_center) & 0x3FFu) << 16 | modcal;
}

// --- Sequences ---

// Power-on set-up (modem-hrc7000.md 4 steps 4-32; the board does steps 1-3: ADC, IO mux and DAC). Leaves the modem in
// FM (WORK_MODE 0x80) with every DMR register written once, the modem system interrupts enabled at the chip and
// mic_gain (0..42 dB) in GCR_ADCL
void hrc7000_power_on_init(hrc7000_t *d, uint8_t tx_center, uint8_t mic_gain_db);
// The RF TX interrupt's lead (rf_tx_lead), written to RF_CONTROL at once. Call it after power_on_init, which writes the
// stored lead again. A plain field write after power_on_init never reached the chip on one board
void hrc7000_set_rf_tx_lead(hrc7000_t *d, uint8_t lead);
// GCR_ADCL bits 5:0 (0..42 dB, clamped). The stock firmware writes one value for FM at each FM transmit start and
// another for DMR at each DMR entry and DMR transmit start (modem-hrc7000.md 4 step 32, 5.1 step 2)
#define HRC7000_MIC_GAIN_MAX_DB	42u
void hrc7000_set_mic_gain(hrc7000_t *d, uint8_t db);
// A board's mic gain with the user's offset (hal_radio_t.mic_gain), clamped to the register's range
static inline uint8_t hrc7000_mic_db(uint8_t base_db, int8_t offset_db)
{
	int v = (int)base_db + offset_db;
	return (uint8_t)(v < 0 ? 0 : v > (int)HRC7000_MIC_GAIN_MAX_DB ? (int)HRC7000_MIC_GAIN_MAX_DB : v);
}
// Speaker line out gain, GCR_DACL bits 5:0: 0..31 = 0..-31 dB, 32..63 = +32..+1 dB (hardware-dm32.md 9.1; the
// direction checked at bring-up: code 0 and code 48 both louder than code 7). Kept in dac_gain
void hrc7000_set_dac_gain(hrc7000_t *d, uint8_t code);
// The GCR_DACL code for a gain in dB, clamped to the register's -31..+32 dB
#define HRC7000_DAC_MIN_DB	(-31)
#define HRC7000_DAC_MAX_DB	32
uint8_t hrc7000_dac_code(int db);
// A soft volume on the line out (radios without a knob, whose DMR voice and beeps play through the codec DAC): volume
// step 1..steps as dB, 0 dB at def_step (the level before the volume reached the DAC), 3 dB a step below it and top_db
// spread over the steps above. Step 0 gives HRC7000_VOL_MIN_DB; the board mutes it elsewhere. Below the DAC's floor the
// DAC takes HRC7000_DAC_MIN_DB (hrc7000_dac_code clamps) and the samples the rest (hrc7000_sample_gain_q15)
#define HRC7000_VOL_MIN_DB	(-60)
int hrc7000_volume_db(unsigned step, unsigned def_step, unsigned steps, int top_db);
// The part of a level in dB below the DAC's floor as a gain on the samples, Q15 (32768 = 1, at or above the floor)
uint16_t hrc7000_sample_gain_q15(int db);

// FM receive / transmit (8.2). wide = 25 kHz. FM receive turns the FM audio path to the speaker on
void hrc7000_fm_rx(hrc7000_t *d, bool wide);
#define HRC7000_FM_TX_LIMIT_DEF	4u	// the KP value; about 1.65 kHz peak at 25 kHz (BENCH)
void hrc7000_fm_tx(hrc7000_t *d, bool wide);
// FM_DEV_COEF for a transmission: the limiter for the bandwidth, the RX and TX deviation coefficients
uint32_t hrc7000_fm_tx_dev_coef(const hrc7000_t *d, bool wide);
// Back to the FM idle state: FM_PTT off, FM audio off
void hrc7000_fm_idle(hrc7000_t *d);

// Enter DMR (5.1): modulation balance for the TX frequency, mic gain, WORK_MODE 0x80 then 0x6E. The board turns the
// PA drive DAC back on first (FM receive powers it down)
void hrc7000_dmr_enter(hrc7000_t *d, uint32_t mod_bias, uint8_t mic_gain_db);

// Audio paths (AUDIO_CONTROL bits, the shadow keeps the CPU's view)
void hrc7000_audio_bits(hrc7000_t *d, uint32_t set, uint32_t clear);
void hrc7000_codec_mute(hrc7000_t *d, bool mic_muted, bool lineout_muted);
// Codec mixer: the ADC's output to the modem becomes the DAC's audio (the prompt FIFO) alone, the ADC's own input
// zeroed in the mix (MIX_2 mix_rec, MIX_3 mixadc_sel = 3). Off clears both and disables the mixer. The FM transmit
// source for audio the CPU makes (APRS AFSK) where ring play doesn't reach the modulator by itself (8.4)
void hrc7000_codec_dac_to_tx(hrc7000_t *d, bool on);

// --- Sub-audio by the modem's own engine (8.1, 8.2) ---

// CTCSS tone address for Hz x 10 (table 59), 0 if the tone isn't a standard one
uint8_t hrc7000_ctcss_addr(uint16_t hz_x10);
// USER_DEFINE_CTC step for a non-standard tone: round(f x 65.536), with the enable bit
uint32_t hrc7000_user_ctcss(uint16_t hz_x10);

typedef enum { HRC7000_TONE_NONE, HRC7000_TONE_CTCSS, HRC7000_TONE_DCS, HRC7000_TONE_DCS_INV } hrc7000_tone_t;
// TX and RX sub-audio; value = Hz x 10 for CTCSS, the 9-bit code for DCS (octal digits as written: 023 -> 19). Set the
// TX tone before hrc7000_fm_tx(): the modem takes the DCS code when FM_PTT goes on
void hrc7000_set_subtone(hrc7000_t *d, bool tx, hrc7000_tone_t type, uint16_t value);
// The DCS turn-off tail (8.2), while transmitting DCS with the RF still keyed: on drops FM_PTT, and the modem sends the
// 134.4 Hz turn-off tone (FM_MOD b9) before its modulation stops; off raises FM_PTT again, back to the code. False
// without DCS (nothing written)
bool hrc7000_tx_tail(hrc7000_t *d, bool on);
// The received tone or code matches (FM_DECODE_FLAG2 b0 CTCSS / b1 CDCSS); true when no RX tone is set
bool hrc7000_subtone_ok(hrc7000_t *d);
// A single FM TX tone instead of the microphone (8.3): DTMF digit "1" with both of its tones at hz, at the DTMF
// deviation dev (SUBVOICE_COEF b15:8, which the sub-audio shares while the tone plays). hz = 0: the microphone, the
// sub-audio deviation and the default DTMF steps back. tx_tone_key: the tone off (a silent carrier) and on again
void hrc7000_tx_tone(hrc7000_t *d, uint16_t hz, uint8_t dev);
void hrc7000_tx_tone_key(hrc7000_t *d, bool down);
// The sidetone (AUDIO_CONTROL b3, modem-hrc7000.md 8.3): the tone being sent is heard in the codec
void hrc7000_tx_tone_side(hrc7000_t *d, bool on);
// Two tones the same way: low in FM_TONE1's high half, high in FM_TONE3's, digit "1" sent. low = 0: as tx_tone(0)
void hrc7000_tx_pair(hrc7000_t *d, uint16_t low_hz, uint16_t high_hz, uint8_t dev);
// A DTMF digit ('0'-'9', '*', '#', 'A'-'D'; hal_dtmf.h) with tx_pair, 0 = the microphone again. False: not a digit
bool hrc7000_tx_dtmf(hrc7000_t *d, char digit, uint8_t dev);
// TX tone deviation (SUBVOICE_COEF b15:8) for a TX frequency and bandwidth (8.3): 0xFF, the most the field holds, on
// every band and bandwidth; the arguments stay for a per-band or per-bandwidth value
uint8_t hrc7000_dtmf_dev(uint32_t hz, bool wide);
// --- Prompt FIFO (8.4) ---

// Push one chunk (C7_PROMPT_CHUNK samples, low byte first) when the FIFO has room; false when it is full. Written at
// once, a chunk can land in the half being played (8.4): callers must observe the platform's settling interval after
// room is seen, either by deferring the write or through the blocking wrapper (platform/hrc7000/prompt_fifo.h).
static inline bool hrc7000_prompt_push(hrc7000_t *d, const int16_t *s)
{
	if ((hrc7000_rd(d, C7_AUDIO_CONTROL) & C7_AUDIO_RING_FULL) != 0) {
		return false;
	}
	volatile uint8_t *f = &d->buf[C7_PROMPT_FIFO];
	for (uint32_t i = 0; i < C7_PROMPT_CHUNK; i++) {
		uint16_t v = (uint16_t)s[i];
		f[2u * i] = (uint8_t)v;
		f[2u * i + 1u] = (uint8_t)(v >> 8);
	}
	return true;
}

// --- FM receive audio to the CPU (8.5) ---

// In FM the modem writes its demodulated receive audio, 8 kHz, into two 256-sample halves of the RX RAM in turn (high
// byte first) and raises SYS_INTERP bit 14 as each one fills; FM_ADDR_SW names the half the CPU may read
#define C7_SYS_FM_RX		(1u << 14)
#define HRC7000_FM_RX_SAMPLES	256u
#define HRC7000_FM_RX_RATE	8000u

// The SYS_INTERP_MASK bit for it (the power-on mask leaves it off)
void hrc7000_fm_rx_audio_irq(hrc7000_t *d, bool on);
// Copy the half FM_ADDR_SW names into out (HRC7000_FM_RX_SAMPLES); 0 when it names neither. Inline: it runs in the
// modem's system interrupt, which runs from RAM
static inline uint16_t hrc7000_fm_rx_audio(hrc7000_t *d, int16_t *out)
{
	uint32_t sw = hrc7000_rd(d, C7_FM_ADDR_SW) & 3u;
	if (sw != 1u && sw != 2u) {
		return 0;
	}
	const volatile uint8_t *p = &d->buf[C7_FM_RX_AUDIO + (sw - 1u) * HRC7000_FM_RX_SAMPLES * 2u];
	for (uint16_t i = 0; i < HRC7000_FM_RX_SAMPLES; i++) {
		out[i] = (int16_t)(uint16_t)((uint16_t)p[2u * i] << 8 | p[2u * i + 1u]);
	}
	return HRC7000_FM_RX_SAMPLES;
}

// --- FM transmit audio from the CPU (8.6) ---

// With AUDIO_CONTROL b0 set, the FM modulator takes its audio from two 256-sample halves of the TX RAM (8 kHz, high
// byte first) instead of the codec ADC, and raises SYS_INTERP bit 15 for the next half; FM_ADDR_SW names one. Whether
// that is the half to fill or the half now playing is not settled on a radio: the caller picks (other)
#define C7_SYS_FM_TX		(1u << 15)
#define C7_FM_TX_AUDIO		(C7_TX_RAM + 0x30u)	// two 512-byte halves, 0x16000030..0x1600042F
#define HRC7000_FM_TX_SAMPLES	256u
// Samples per pull while a half is filled: a stack buffer in the interrupt, not a half-sized one in RAM
#define HRC7000_FM_TX_CHUNK	32u
// The FM_BANDWIDTH bits each flat path clears by default: no band-pass and no pre-emphasis on transmit, no band-pass on
// receive (the de-emphasis has no bit here; the board's RF chip bypasses its own)
#define HRC7000_FM_FLAT_TX_CLR	(C7_FM_BW_BANDPASS | C7_FM_BW_PREEMPH)
#define HRC7000_FM_FLAT_RX_CLR	C7_FM_BW_BANDPASS

// The SYS_INTERP_MASK bit for it (the power-on mask leaves it off)
void hrc7000_fm_tx_audio_irq(hrc7000_t *d, bool on);
// The flat transmit route, in FM transmit: on clears the FM_BANDWIDTH bits in clr (HRC7000_FM_FLAT_TX_CLR or a subset)
// and makes the TX RAM the source; off sets the same bits again and gives the source back to the codec ADC. clr must be
// bits the FM set-up sets (hrc7000_fm_tx sets both defaults), or off adds one it never had
void hrc7000_fm_flat_tx(hrc7000_t *d, uint32_t clr, bool on);
// The same for FM receive (HRC7000_FM_FLAT_RX_CLR or a subset): only FM_BANDWIDTH
void hrc7000_fm_flat_rx(hrc7000_t *d, uint32_t clr, bool on);

// The half to fill now (0 the first, 1 the second): the one FM_ADDR_SW names, or the other with other. -1 when it
// names neither
static inline int hrc7000_fm_tx_audio_due(hrc7000_t *d, bool other)
{
	uint32_t sw = hrc7000_rd(d, C7_FM_ADDR_SW) & 3u;
	if (sw != 1u && sw != 2u) {
		return -1;
	}
	return (int)((sw - 1u) ^ (other ? 1u : 0u));
}

// Fill one half (0 or 1) from pull, HRC7000_FM_TX_CHUNK samples a call, high byte first. Inline: it runs in the modem's
// system interrupt, which runs from RAM. pull has audio_tap_pull_t's shape (hal_audio_tap.h)
static inline void hrc7000_fm_tx_audio_fill(hrc7000_t *d, uint32_t half, void (*pull)(int16_t *pcm, uint16_t n))
{
	int16_t chunk[HRC7000_FM_TX_CHUNK];
	volatile uint8_t *p = &d->buf[C7_FM_TX_AUDIO + (half & 1u) * HRC7000_FM_TX_SAMPLES * 2u];
	for (uint32_t i = 0; i < HRC7000_FM_TX_SAMPLES; i += HRC7000_FM_TX_CHUNK) {
		pull(chunk, HRC7000_FM_TX_CHUNK);
		for (uint32_t j = 0; j < HRC7000_FM_TX_CHUNK; j++) {
			uint16_t v = (uint16_t)chunk[j];
			p[2u * (i + j)] = (uint8_t)(v >> 8);
			p[2u * (i + j) + 1u] = (uint8_t)v;
		}
	}
}

// FM noise measure (FM_SQL bits 15:0, higher = less signal)
static inline uint16_t hrc7000_fm_noise(hrc7000_t *d) { return (uint16_t)hrc7000_rd(d, C7_FM_SQL); }

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What both GD-88 SoCs share: each has its own pair of RF chips (receiver / transmitter and the superhet LO; BK4819,
// FD6818, 0x7813 or AT1141, found at start-up) on the same pins, its own HR_C7000 modem and its own NAND. The radio, DMR and NAND code in
// boards/gd88/common runs on both. What differs is how the RF and audio switches are reached: the TX / RX line PTB2,
// the LO chip's GPIOs and the serial chain's audio routing on A (paths_gd88.c), direct GPIO pairs on B (paths_gd88b.c).
#ifndef GD88_RF_H
#define GD88_RF_H

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "config.h"
#include "gd88_cal.h"
#include "rx2/rx2_link.h"
#include "radio/radio_squelch.h"

// Transmit (config.mk GD88_TX=1, A only; B is built as a receiver). A's main chip makes the signal; its PA, PA
// supplies and PA drive (DAC B) are B's, keyed by B on A's TX line PTB2 with the drive A sends
#ifndef GD88_TX
#define GD88_TX			0
#endif
// DMR transmit on this SoC's own chip, per burst (dmr_gd88.c). A: with GD88_TX. B: A's second transmitter, the repeat of
// an SFR (core/rx2/rx2_dmr.h: B's chip, B's path pins and B's own calibration)
#ifndef GD88_DMR_TX
#define GD88_DMR_TX		GD88_TX
#endif
// The band path is the LO chip's GPIO4 / GPIO5 (A: VHF = GPIO5 high, GPIO4 low; UHF the reverse). B switches its band
// by GPIO instead and builds with 0
#ifndef GD88_BAND_LO_GPIO
#define GD88_BAND_LO_GPIO	1
#endif
// The superhet's IF: A's firmware tunes the main chip to 45 MHz with either LO chip; B's is 51.55 MHz (its config.mk)
#ifndef GD88_IF_HZ
#define GD88_IF_HZ		45000000u
#endif
#define GD88_MIC_GAIN_DB	11u	// GCR_ADCL at init, as the other HR_C7000 radios

// The RF chips' 3-wire bus, the same pins on both SoCs
#define GD88_PIN_RF_SEN_LO	0x13	// PTA19, LO chip enable, low = selected
#define GD88_PIN_RF_CLK		0x30	// PTB16
#define GD88_PIN_RF_DATA	0x38	// PTB24, bidirectional
#define GD88_PIN_RF_SEN_MAIN	0x39	// PTB25, main chip enable, low = selected
#define GD88_PIN_RF_CSS		0x3B	// PTB27, input: an FD6818 main chip's sub-audio compare result (GPIO0)
#define GD88_PIN_RF_SQ		0x3A	// PTB26, input: the main chip's GPIO6; an FD6818's squelch, high = open
#define GD88_PIN_NAND_CS	0x12	// PTA18, SPI NAND chip select, low = selected

// --- Radio (radio_gd88.c) ---
extern const hal_radio_t gd88_radio;
typedef struct {
	uint16_t main_id, lo_id;	// register 0 of each RF chip
	const char *main_chip, *lo_chip;	// the part each ID names ("BK4819", "FD6818", "7813", "AT1141", "none")
	uint16_t rssi_raw, noise_raw;	// main chip 0x67 / 0x65 from the last status poll
	uint32_t rf_writes;
	uint32_t hz;			// the tuned frequency
	uint16_t pa_low, pa_high;	// the page's two PA rows there (0: none, TX refused)
	bool transmitting;
	bool supported;			// both chips answered as parts radio_gd88.c drives
	bool audio_open, pcm_on;	// the speaker's requests: FM receive audio, the modem's PCM (speaker())
} gd88_radio_diag_t;
void gd88_radio_diag(gd88_radio_diag_t *d);
// The RF chip pair as found at start-up (lo: the LO, else the main chip): the part's name and register 0 as read
void gd88_radio_chip(bool lo, const char **name, uint16_t *id);
// B's own squelch: the main chip's noise reading and RX tone at level, read by the radio core's rule
// (radio_squelch.h; 0 = open). Nothing opens or holds while it can't receive (transmitting, not tuned). noise_none:
// this chip's reading with no signal; a lower one than A's is stretched onto A's scale (from the quieted reading
// up), so a squelch level opens at the same signal on both receivers
radio_squelch_read_t gd88_radio_squelch_read(uint8_t level, uint8_t noise_none);
// The core's last volume() in percent (A passes it on to B's audio)
uint8_t gd88_radio_volume(void);
// The debug link's CHIP_REG for the main chip (0) and the LO (1) (board.chip_reg)
bool gd88_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
#if !GD88_TX
// B, as A's transmission keys its PA: its main chip's GPIO set for A's TX band (pa_gd88b.c)
void gd88_a_tx_band(bool uhf);
#endif

// --- RF and audio paths, one implementation per SoC ---
void gd88_path_init(void);			// every switch at its safe level: TX off, RX path off, speaker off
// The receive path of hz's band on (dmr: on a DMR channel), or every RX switch off
void gd88_path_rx(uint32_t hz, bool on, bool dmr);
void gd88_path_rx_front_off(void);		// TX start: the receive path off (A: PTB2 high)
void gd88_path_tx_off(void);			// TX switches off (A: PTB2 low). Any task
#if GD88_DMR_TX
// The PA for the next transmissions: the drive and the page's delays on hz. A: B's PA (rx2_gd88.c, RX2_TX), false when
// B is down or didn't take it within a short wait: nothing may transmit then. B: its own (pa_gd88b.c). Disarm after the
// last one. key: the drive's points from A's TX line edge, for a DMR burst keyed by the key-up rule (radio/pa_keyup.h);
// NULL: the ramp. B's own transmitter ramps
bool gd88_pa_arm(uint32_t hz, uint16_t pa, uint16_t on_us, uint16_t off_us, const rx2_tx_key_t *key);
void gd88_pa_disarm(void);
#endif
#if GD88_DMR_TX && !GD88_TX
// B's own transmitter, per burst (radio_gd88.c gd88_burst_on / off): its path pins to its chip in hz's band and its RX
// path off, or back (paths_gd88b.c); its PA up to the armed drive (select, 200 us, supply, ramp) or down (pa_gd88b.c)
void gd88_path_own_tx(bool on, uint32_t hz);
void gd88_pa_own(bool on);
uint16_t gd88_own_gpio_word(void);	// the main chip's 0x33 as the last own burst keyed it
#endif
#if GD88_TX
// B takes a new drive for the transmission keyed now (RX2_HELLO_TX_LIVE): gd88_pa_arm on the same frequency while keyed
bool gd88_pa_live(void);
// That new drive, sent without waiting for B's answer: the drive sweep's grid is in milliseconds. False: B is down
bool gd88_pa_drive_now(uint32_t hz, uint16_t pa, uint16_t on_us, uint16_t off_us);
#endif
#if GD88_TX && CONFIG_SFR
// The SFR's repeat on B's transmitter (core/rx2/rx2_dmr.h) turned on or off: DMR TX armed here moves there or back
// (rx2_gd88.c)
void gd88_dmr_split(bool on);
bool gd88_dmr_listen(uint32_t *hz, uint8_t *power);	// rx2_dmr_main_cfg_t.listen: A's DMR receive frequency
#endif
// The speaker: on or off, fed from the modem's line out (DMR voice, beeps) or the main chip's AF (FM). samples_only:
// nothing but the modem's samples plays, so the amplifier waits for their first sound (gd88_path_sound)
void gd88_path_speaker(bool on, bool from_modem, bool samples_only);
// From the PCM stream's timer interrupt (hrc_audio_pcm_on_sound): the samples' sound starts or has played out
void gd88_path_sound(bool on);
// Volume step 0: the speaker amplifier stays off whatever plays, so it neither pops nor hisses. A no-op on SoC B, whose
// audio goes to A
void gd88_path_mute(bool muted);
// The amplifier, if on, stays on whatever plays (hal_audio_t.speaker_hold). SoC A only
void gd88_path_hold(bool on);

// --- DMR (dmr_gd88.c, CONFIG_DMR) ---
#if CONFIG_DMR
#include "dmr_glue.h"
#include "hrc_board.h"
#include "audio_pcm.h"
#include "vocoder.h"
#include "rf/superhet/superhet.h"
#include "modem/hrc7000/hrc7000.h"

void gd88_dmr_init(const superhet_main_t *main_chip, hrc7000_t *modem, hrc_board_t *hb);	// fills hb's DMR hooks
void gd88_dmr_enter(uint32_t rx_hz);
void gd88_dmr_leave(void);
// The LO's side for the modem's RX IQ inversion (RF_MODE bit 15: set with the LO above the signal, modem-hrc7000.md)
void gd88_dmr_lo_side(bool high);
void gd88_speaker_pcm(bool on);		// radio_gd88.c: the speaker on while the modem plays CPU samples
uint32_t gd88_dmr_phase(void);		// HR_C7000 PHASE_OUT: b29:16 / b13:0, the largest / smallest AF phase
bool gd88_dmr_ring_play(void);		// the modem plays its prompt FIFO (AUDIO_CONTROL ring play)
#if CONFIG_AIR
extern const hal_baseband_t gd88_copy;	// dmr_gd88.c: the receive copy with its measured inverse (board.baseband)
#endif

#if GD88_DMR_TX
void gd88_dmr_tx_arm(void);	// RF_MODE's TX polarity, then hrc_rfburst_arm
void gd88_dmr_tx_end(void);	// radio_gd88.c: hrc_dmr_board_t.tx_end
void gd88_burst_on(hrc_rfburst_wait_fn at, hrc_rfburst_wait_fn wait);
void gd88_burst_off(hrc_rfburst_wait_fn wait);
#endif
#endif

#if CONFIG_APRS && GD88_TX
#endif

// --- SPI NAND (nand_gd88.c, drivers/flash/nand_store) ---
// RadioFoundry's own blocks, the only ones it programs or erases: the ID database's block-mapped range
// (docs/spec/nand-blocks.md), then right after it the sector layer's 32 blocks (4 MB) from block 1920 of the 2048.
// All far above the factory data and below the spare pool, the top 10 usable blocks; erased on a radio read in full
#define GD88_NAND_IDDB_FIRST		1632u
#define GD88_NAND_IDDB_BLOCKS		288u
#define GD88_NAND_IDDB_LOGICAL		256u	// logical blocks: 32 MB, the rest spares for wear and bad blocks
#define GD88_NAND_RFOUNDRY_FIRST	1920u
#define GD88_NAND_RFOUNDRY_BLOCKS	32u
#include "flash/nand_store/nand_store.h"
extern spi_nand_t gd88_nand;
// Set the bus up and probe the chip through the shared store (store: the storage's map and RAM on A, none on B)
bool gd88_nand_init(const nand_store_cfg_t *store);
uint32_t gd88_nand_corrected(void);
// Factory data at its logical address, through the block map (spi-nand-lut.md); false without one
bool gd88_nand_read_factory(uint32_t addr, void *buf, uint32_t len);

#endif

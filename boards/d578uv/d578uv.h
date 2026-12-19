// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV board internals shared between its files
#ifndef D578UV_H
#define D578UV_H

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "config.h"

extern const hal_display_t d578uv_display;
extern const hal_input_t d578uv_input;
extern const hal_power_t d578uv_power;
extern const hal_radio_t d578uv_radio;
#if CONFIG_DUAL_WATCH
extern const hal_rx2_t d578uv_rx2;	// side B (radio_d578uv.c)
#endif
#if CONFIG_BCAST_FM
extern const hal_bcast_t d578uv_bcast;	// the KTMicro receiver's broadcast FM (radio_d578uv.c)
#endif

// Key map bits (input_d578uv.c), named for their use in the radio's menus. Ladder 0 from the
// lowest voltage up gives key codes 0x14, 0x15, 0x16, 0x0E, ladder 1 0x17, 0x18, 0x19, 0x0F; PA1 is 0x1E. In menus
// The front keys by their printed names: P1-P3 and MENU on one ladder, P4-P6 and EXIT on the
// other, PUSH the knob's switch. PTT and the microphone's Up and Down come from the plain
// hand microphone's lines (front_io.h) or the serial microphone's frames, which add its keypad (the KEY_MIC_ digits,
// '*', '#', the A/B button above PTT and the A..D keys; drivers/input/anytone_mic). The microphone's MENU and EXIT are
// its A and D
enum {
	KEY_P1, KEY_P2, KEY_P3, KEY_MENU,
	KEY_P4, KEY_P5, KEY_P6, KEY_EXIT,
	KEY_PUSH,
	KEY_PTT, KEY_MIC_UP, KEY_MIC_DOWN,
	KEY_MIC_0, KEY_MIC_1, KEY_MIC_2, KEY_MIC_3, KEY_MIC_4, KEY_MIC_5, KEY_MIC_6, KEY_MIC_7, KEY_MIC_8, KEY_MIC_9,
	KEY_MIC_STAR, KEY_MIC_HASH, KEY_MIC_AB, KEY_MIC_PA, KEY_MIC_PB, KEY_MIC_PC, KEY_MIC_PD,
	KEY_BT_MONITOR,		// the Bluetooth hand mic's Monitor key (bt_d578uv.c)
	KEY_COUNT
};
_Static_assert(KEY_COUNT <= 32, "the key scan is a 32-bit mask");

// The serial hand microphone (input_d578uv.c): heard, its accepted frames, bytes dropped and the key it holds
void d578uv_hand_mic(hal_hand_mic_stats_t *st);

// LCD backlight, 0..100 %: register 8 of the PA5 device (radio_d578uv.c, front_io.h). Any task
void d578uv_backlight(uint8_t percent);
// The RF bus lines and every enable on it deselected, and every RF chip off, before anything else uses the bus
// (board_init: the backlight is set before the radio starts)
void d578uv_bus_init(void);

// --- Radio (radio_d578uv.c) ---
// board_rf_safe's part: PE6 low, the PA DAC at 0. Plain register writes only
void d578uv_rf_safe(void);
// board.chip_reg: the QA4818s (chips 0-3) and the PA5 trims device (chip 4, write-only)
bool d578uv_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
int d578uv_chip_reg_bytes(uint8_t chip, uint8_t page, uint8_t reg, const uint8_t *data, uint8_t n, uint8_t *out,
			  uint8_t cap);
void d578uv_outputs_off(void);		// the shift register all off, for the standby (power_d578uv.c)
bool d578uv_fan_on(void);		// the fan runs (chip 0's GPIO bit 1: transmitting or the PA hot)
extern const hal_temp_t d578uv_temp;
uint8_t d578uv_pot_percent(uint32_t raw);	// a volume pot's ADC reading as 0..100 (power_d578uv.c)
#if CONFIG_DMR
// DMR transmit bursts the PA gate switched on, and key-ups refused with the burst line already high (pa_gate.h)
void d578uv_pa_counts(uint32_t *bursts, uint32_t *refused);
void d578uv_pa_counts_reset(void);
// From the last DMR burst's line fall to tx_off() and to the receiver set up again, in us (0 before any)
void d578uv_rx_back(uint32_t *off_us, uint32_t *rx_us);
#endif
#if CONFIG_APRS_RX || CONFIG_AIR
// Side A is receiving in mode (tuned, not transmitting, not in AM, the baseband not on side B): what PC0 carries is
// worth demodulating (rxtap_d578uv.c). Any task
bool d578uv_rx_a(radio_mode_t mode);
// The receive tap on PC0 (rxtap_d578uv.c), APRS receive's and the air tap's, one at a time: start at hz (false while
// running); readings with the bias removed while side A receives in mode (else none, and what is held goes); the
// time of the next read's first reading, on hal_micros; stop
bool d578uv_rxtap_start(uint32_t hz);
uint16_t d578uv_rxtap_read(int16_t *buf, uint16_t max, radio_mode_t mode);
uint32_t d578uv_rxtap_time_us(void);
void d578uv_rxtap_stop(void);
#endif
#if CONFIG_AIR
// P25 and NXDN receive: the air tap on PC0 (rxtap_d578uv.c), polled by the modem task (modem_d578uv.c)
extern const hal_baseband_t d578uv_baseband;
void d578uv_air_init(void);
uint16_t d578uv_air_spk_pull(int16_t *s, uint16_t n, void *ctx);
// The DMR modulator's gain at hz from the calibration (Q11 word, mod_gain_at; modem_d578uv.c)
uint16_t d578uv_mod_gain(uint32_t hz);
bool d578uv_digital(void);		// the board is in its digital mode (radio_d578uv.c)
// The modem task's lock (recursive), held around each of its polls
void d578uv_modem_lock(void);
void d578uv_modem_unlock(void);
// The radio keyed for P25 or NXDN transmit: tx() on a digital channel while an air session is open (radio_d578uv.c)
bool d578uv_air_keyed(void);
#endif
#if CONFIG_APRS
// APRS: the tones sent on PB9 (tone_d578uv.c), received on PC0 with CONFIG_APRS_RX (afsk_d578uv.c)
extern const hal_afsk_t d578uv_afsk;
// The RF chip's audio input for PB9 with the microphone muted (on: only while keyed in FM), or the microphone again
// (radio_d578uv.c)
bool d578uv_line_in(bool on);
// hal_afsk.h's transmit calls (tone_d578uv.c)
bool d578uv_afsk_tx_start(const uint8_t *tones, uint16_t nbits, uint16_t baud, uint16_t mark_hz, uint16_t space_hz,
			  uint8_t level);
bool d578uv_afsk_tx_busy(void);
void d578uv_afsk_tx_stop(void);
#endif
#if CONFIG_AM_RX || CONFIG_BCAST_FM
#if CONFIG_BCAST_FM
void d578uv_bc_raw(uint16_t r[3]);	// the RDA5807's 0x02, 0x0A, 0x0B as last polled (0 without one)
#endif
const char *d578uv_bc_chip(void);	// the AM/FM receiver that answered at init: "kt", "rda" (FM only) or "no"
#endif
#if CONFIG_VOX
uint8_t d578uv_mic_level(void);	// hal_power_t.mic_level: chip 0's voice amplitude, 0..100 (radio_d578uv.c)
#endif
// Side A's last raw RSSI, noise and signal flag (the radio task's status poll), for the diagnostics
void d578uv_rx_raw(uint16_t *rssi, uint16_t *noise, bool *signal);
// Builds that drive both RF chip classes in the four slots (BOARD_RF_WX in board.mk): the QA4818N (rf/qa4818) and the
// WX4818N (rf/wx4818n), each slot's chosen by a probe at start-up. Without it every slot is a QA4818N
#ifndef D578UV_RF_WX
#define D578UV_RF_WX		0
#endif
#if D578UV_RF_WX
#define D578UV_CHIP_NONE	0u	// nothing answered
#define D578UV_CHIP_QA		1u
#define D578UV_CHIP_WX		2u
uint8_t d578uv_chip_kind(uint8_t chip);	// chip 0..3, as the probe found it (D578UV_CHIP_*)
#endif
// The serial microphone's lights (input_d578uv.c): what the core shows on the status LEDs, which hal_power_t.led passes
// on, and whether side B is busy and has the speaker (radio_d578uv.c)
void d578uv_mic_led(uint8_t which, bool on);
void d578uv_status_led(uint8_t which, bool on);	// the face's status LED (radio_d578uv.c)
void d578uv_side_b_state(bool *busy, bool *audio);
// Diagnostics page lines (diag_d578uv.c)
bool d578uv_diag_line(uint8_t i, char *buf, uint8_t len);
// The band split: the UHF path from here up
#define D578UV_UHF_FROM_HZ	300000000u

// The 1.25 m band transmits (board.c): set from the calibration at start-up, before the core reads the bands
void d578uv_band_220_tx(bool on);
// The frequency the RF chips were last keyed on, FM or DMR (radio_d578uv.c)
uint32_t d578uv_tx_hz(void);
// The calibration copy in use: 'A', 'B' or 0 for none; *fqca the UHF block's byte 0 (radio_d578uv.c)
char d578uv_cal_copy(uint8_t *fqca);
bool d578uv_wx_cal(uint16_t out[5]);	// the WX4818N's transmit words (diagnostics line)
void d578uv_diag_reset(void);
#if CONFIG_DTMF
// The DTMF pair on PB9 (tone_d578uv.c): start, or change to, low_hz + high_hz
void d578uv_dtmf_start(uint16_t low_hz, uint16_t high_hz);
#endif
// PB9's audio into side A's line input: DTMF, APRS, and on a WX4818N side A the FM transmit tones (1750 Hz)
#define D578UV_PB9	(CONFIG_DTMF || CONFIG_APRS || (CONFIG_FM_TX_TONES && D578UV_RF_WX))
#if CONFIG_FM_TX_TONES && D578UV_RF_WX
// One tone on PB9 at hz (tone_d578uv.c); on false the tone at peak 0, its phase kept (a keyed tone's gap)
void d578uv_tone_start(uint16_t hz, bool on);
#endif
#if D578UV_PB9
// PB9's audio off: DTMF, the tones, and the sample tap's AFSK; plain register writes (d578uv_rf_safe)
void d578uv_tone_stop(void);
#endif
#if CONFIG_APRS && D578UV_RF_WX
bool d578uv_a_wx(void);		// side A's transceiver is a WX4818N (radio_d578uv.c)
#endif

// --- SPI NAND (nand_d578uv.c) ---
// RadioFoundry's own block ranges, the only blocks it programs or erases, in the 32 MB at
// 0x0E000000 the radio's own data doesn't use ("Initialize radio" doesn't reach it either): the top 32 blocks (4 MB)
// for the core's sectors, and the 224 blocks below them for the ID database (24 MB of data and 32 spare blocks)
#define D578UV_NAND_RFOUNDRY_FIRST	2016u
#define D578UV_NAND_RFOUNDRY_BLOCKS	32u
#define D578UV_NAND_IDDB_FIRST		1792u
#define D578UV_NAND_IDDB_BLOCKS		224u
#define D578UV_NAND_IDDB_LOGICAL	192u	// logical blocks: 24 MB
bool d578uv_nand_init(void);
bool d578uv_nand_ready(void);
uint16_t d578uv_nand_id(void);		// manufacturer << 8 | device, 0 if nothing answered
bool d578uv_nand_read(uint32_t addr, void *buf, uint32_t len);
// The same with a page whose ECC failed passed on (spi_nand_read_any): the factory calibration's first page reads so
bool d578uv_nand_read_any(uint32_t addr, void *buf, uint32_t len, uint32_t *ecc_failed);
// The NAND's mutex (recursive): taken by every function here, and by the storage around each whole operation
void d578uv_nand_lock(void);
void d578uv_nand_unlock(void);
#if CONFIG_NAND_STORAGE
#include "flash/nand_sectors/nand_sectors.h"
#include "hal_flash.h"
extern const nand_dev_t d578uv_nand_dev;	// the sectors' range
extern const nand_dev_t d578uv_nand_iddb_dev;	// the ID database's range (drivers/flash/nand_blocks)
extern hal_flash_t d578uv_flash;		// flash_d578uv.c
bool d578uv_flash_init(void);
#include "flash/nand_blocks/nand_blocks.h"
void d578uv_flash_ext_stats(nand_blocks_stats_t *st);	// the ID database's range
#endif

// --- Bluetooth PTT and keys (bt_d578uv.c), with CONFIG_BT_PTT. Input task ---
// The BT01 display hand mic (bt01_link.h, docs/spec/bt01-mic.md), over the module's tunnel and on the microphone cable:
// about 1.1 KB of RAM. Off where it doesn't fit (the GD32 build, board.mk): Bluetooth PTT, keys and the menu stay
#ifndef D578UV_BT01
#define D578UV_BT01		1
#endif
#if CONFIG_BT_PTT
void d578uv_bt_init(void);
uint32_t d578uv_bt_scan(void);		// key bits from the module, the probe while nothing has answered
void d578uv_bt_stats(hal_bt_stats_t *st);
bool d578uv_bt_supply(bool on);		// shift register bit 0x02, the module's supply, only while d578uv_bt_quiet
bool d578uv_bt_linked(void);	// a BT01 linked over Bluetooth
#if CONFIG_BT01_RF
extern volatile int8_t d578uv_bt01_vol;	// our mic's own volume, 0-10 (bt01_rf_d578uv.c); -1 none
#endif
bool d578uv_bt_rx_audio(void);	// received audio playing (radio_d578uv.c)
bool d578uv_bt_quiet(void);		// no audio path live (radio_d578uv.c)
void d578uv_mic_send(const char *s, uint16_t n);	// bytes out on the cable microphone's line (a BT01 there)
void d578uv_bt_tap(uint8_t c);			// a cable microphone byte: a BT01's frames, and the bench dump
int8_t d578uv_bt_detents(void);		// the hand mic's channel knob steps (input_d578uv.c encoder)
void d578uv_bt_enable(bool on);		// the user's Bluetooth setting (hal_input_t.bt_enable)
uint8_t d578uv_bt_raw_send(const char *line, uint16_t n);	// a line from the bench (hal_input_t.bt_raw_send)
uint8_t d578uv_bt_link(uint8_t op);		// Settings > Connections > Bluetooth: search, disconnect (hal_input_t.bt_link)
void d578uv_bt_channel(const hal_bt_channel_t *ch);	// what the radio is on, for the BT01 mic (hal_input_t.bt_channel)
uint16_t d578uv_bt_raw_read(uint8_t *out, uint16_t cap, hal_bt_raw_t *st);	// hal_input_t.bt_raw_read
size_t d578uv_bt_bench(uint8_t sub, uint8_t arg, char *out, size_t cap);	// hal_input_t.bt_bench
#if D578UV_BT01 && CONFIG_BT01_RF
// RadioFoundry's frames to our own mic firmware (bt01_rf_d578uv.c, drivers/input/bt_at/bt01_rf.h)
void d578uv_bt_rf_info(const uint8_t *f, uint16_t n);	// hal_input_t.bt_rf_info, the UI task
uint16_t d578uv_bt_rf_take(uint32_t *arg);			// hal_input_t.bt_rf_take, the UI task
uint16_t d578uv_bt_rf_req(const uint8_t *rq, uint16_t n, bool *rf, uint8_t *out);	// its hello and keys: a reply
uint16_t d578uv_bt_rf_due(bool rf, uint8_t *sent, uint8_t *out);	// a new state frame for it, 0 none
#endif
// The diagnostics line: the module's state (bt_at_session.h), versions, the APRS board's frames, supply restarts
typedef struct {
	const char *state, *module, *board;
	uint32_t aprs, aprs_bad, restarts;
} d578uv_bt_diag_t;
void d578uv_bt_diag(d578uv_bt_diag_t *d);
#endif

// --- GPS (gps_d578uv.c) ---
// Start listening for the module (board_init); the platform's receiver (gps_uart.h) does the rest
void d578uv_gps_init(void);
// The module's supply: RF chip 0's output bit 2 (radio_d578uv.c). Task context; held until the radio has set the chip
// up when asked earlier
void d578uv_gps_power(bool on);

// --- DMR baseband (modem_d578uv.c) ---
// Start the modem task, which boots the SCT3258 with RadioFoundry's boot block (sct3258_boot.c)
void d578uv_modem_init(void);
void d578uv_modem_mic_gain(int8_t db);			// hal_radio_t.mic_gain's digital half
bool d578uv_modem_booting(void);		// board_t.boot_busy
uint8_t d578uv_modem_boot_result(void);		// sct_boot_result_t
bool d578uv_modem_field(uint8_t type, uint8_t id, uint32_t *val, bool write);	// board.chip_reg chip 5
int d578uv_modem_field_bytes(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, uint8_t *out, uint8_t cap);
// The baseband's identity answers (sct_ident_get, SCT_IDENT_*): the bytes of answer q at *d and how many, -1 none
// yet. The software version is asked once the engine runs, the rest only for the diagnostics page
int d578uv_modem_identity(uint8_t q, const uint8_t **d);
// Side A's carrier in DMR, each status poll: tells the baseband when one comes up and when it goes (CARRIER_READY)
void d578uv_modem_carrier(bool carrier);
// The baseband has DMR sync (sct_dmr_synced): a DMR signal is heard
bool d578uv_modem_synced(void);
// The burst line's level changes seen while keyed (sct_dmr_port_t.burst_edges)
uint32_t d578uv_burst_edges(void);
#endif

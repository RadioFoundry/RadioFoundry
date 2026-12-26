// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV board internals shared between its files
#ifndef D890UV_H
#define D890UV_H

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "config.h"

extern const hal_display_t d890uv_display;
extern const hal_input_t d890uv_input;
extern const hal_power_t d890uv_power;
extern const hal_radio_t d890uv_radio;

// The keys (input_d890uv.c), by their printed names
enum {
	KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
	KEY_STAR, KEY_HASH,
	KEY_MENU, KEY_EXIT, KEY_UP, KEY_DOWN,
	KEY_P1, KEY_P2,
	KEY_PF1, KEY_PF2, KEY_PF3,
	KEY_PTT,
	KEY_COUNT
};
_Static_assert(KEY_COUNT <= 32, "the key scan is a 32-bit mask");
// The last matrix scan's closed positions, bit drive x 3 + sense, mapped or not (diagnostics, to find the keys)
uint32_t d890uv_key_raw(void);

// The LCD data lines are the keypad's drive lines: one lock (recursive) for the display flush and the key scan. Taken
// only once the scheduler runs
void d890uv_bus_lock(void);
void d890uv_bus_unlock(void);
void d890uv_bus_init(void);

// The factory calibration's battery offset in mV (power_d890uv.c reads the battery with it)
void d890uv_battery_offset(int16_t mv);

// Backlight, 0..100 % (display_d890uv.c)
void d890uv_backlight(uint8_t percent);

// The PCM stream, microphone side only (audio_d890uv.c): not on board.audio until the speaker side is written
#include "hal_audio.h"
extern const hal_audio_t d890uv_audio;
typedef struct {
	bool running;
	uint32_t read_us;	// the last block's read time
	uint32_t read_max_us;	// the longest since the stream started
	uint32_t failed;	// blocks the chip didn't answer (silence passed on)
	int16_t peak;		// the last block's peak, 8 kHz samples
} d890uv_mic_stats_t;
void d890uv_mic_stats(d890uv_mic_stats_t *out);
bool d890uv_mic_push_start(void (*notify)(void));
void d890uv_mic_push_stop(void);
void d890uv_mic_push_gain(void);	// a Mic gain change while the stream runs (the audio task)
bool d890uv_mic_push_take(int16_t *out, uint32_t *seq);	// the block last pushed, if newer than *seq

// --- NAND (nand_d890uv.c): the factory calibration and settings (read only), and RadioFoundry's own ranges ---
// Factory calibration area (the first copy) and its spare copy, 8 KB each, and the factory settings area
#define D890UV_NAND_CAL_A	0x04F00000u
#define D890UV_NAND_CAL_B	0x04F40000u
#define D890UV_NAND_SETTINGS_A	0x04F80000u
#define D890UV_SETTINGS_MODEL	0x10u		// the model name in the settings record, NUL ended
#define D890UV_NAND_CAL_SIZE	0x2000u
// Probe the chip and hand drivers/flash/nand_store its ranges. The reads, the lock and the core's storage
// (board.flash = nand_store_flash, mounted by core/app after the boot splash) are the shared driver's
#include "flash/nand_store/nand_store.h"
bool d890uv_nand_init(void);
// RadioFoundry's own blocks (256 KB each), the only ones it programs or erases: 0x1A600000-0x1CFFFFFF (blocks
// 1688-1855), which the radio's own data doesn't use. The ID database's range first: 112 blocks, 24 MB of data and 16
// spare blocks. Then the core's sectors: 32 blocks now, and every block after them up to the FOTA image's range is kept
// for them to grow into. Both layers tag each page with its own numbers and store no range size, so a range grows in
// place by more blocks at its end; a range's first block never moves (that would lose what it holds). Last, the FOTA
// image's range (CONFIG_FOTA): 16 logical blocks (the new image, then the running one's copy) and 4 spares
#define D890UV_NAND_IDDB_FIRST		1688u
#define D890UV_NAND_IDDB_BLOCKS		112u
#define D890UV_NAND_IDDB_LOGICAL		96u	// logical blocks: 24 MB
#define D890UV_NAND_RFOUNDRY_FIRST	1800u
#define D890UV_NAND_RFOUNDRY_BLOCKS	32u
#define D890UV_NAND_FOTA_FIRST		1836u
#define D890UV_NAND_FOTA_BLOCKS		20u
#define D890UV_NAND_FOTA_LOGICAL		16u
#define D890UV_NAND_RFOUNDRY_END		1856u	// the end of RadioFoundry's blocks (exclusive)
// Update mode's staging window (docs/spec/app-update.md): the radio's bootloader installs the application from the copy
// at the NAND address equal to its flash address, so this is the application's flash span (memory.ld's FLASH), in
// blocks 512-519. The span ends below the radio's own data pages (0x081E4000), which an update never writes
#define D890UV_NAND_STAGE_FIRST		0x0800C000u
#define D890UV_NAND_STAGE_END		0x081E4000u
// The flash's last 16 bytes: the model the radio found (board_t.model_word). The top 64 KB is erased and nothing
// writes there: the images and the stage end lower, and the pages from 0x081E4000 to 0x081F0000 are the radio's own
#define D890UV_MODEL_WORD		0x081FFFF0u
#if RFOUNDRY_APP_UPDATE
#include "hal_app_update.h"
extern const hal_app_update_t d890uv_app_update;
#endif

// --- Radio (radio_d890uv.c) ---
// board_rf_safe's part: the PA enable and the TX gate low, the PA DAC at 0. Plain register writes only
void d890uv_rf_safe(void);
// DMR transmit: the burst line's level changes (the modem's burst_edges) and the bursts keyed
uint32_t d890uv_burst_edges(void);
uint32_t d890uv_burst_count(void);
// DMR keyed: ms since the key-up plus 1, 0 when not keyed
uint32_t d890uv_dmr_keyed_ms(void);
// Every LED off, for the power-off (power_d890uv.c)
void d890uv_leds_off(void);
void d890uv_led(uint8_t which, bool on);
bool d890uv_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
// PB9's samples go on air: APRS's tones, an air session's samples, FM transmit's tones (tap_d890uv.c)
#define D890UV_TAP_TX		(CONFIG_APRS || CONFIG_AIR || CONFIG_DTMF || CONFIG_FM_TX_TONES || CONFIG_NET_USRP)
#if CONFIG_APRS || CONFIG_DTMF || CONFIG_FM_TX_TONES || CONFIG_NET_USRP
// An FM transmission's audio: PB9 (on) or the microphone (off). False to on when not keyed in FM
bool d890uv_line_in(bool on);
void d890uv_line_boost(bool on);
#endif
#if CONFIG_APRS_RX || CONFIG_AIR || CONFIG_NET_USRP
// The receiver runs in mode m, not keyed: the tap's readings are the receiver's (tap_d890uv.c)
bool d890uv_rx_ok(radio_mode_t m);
void d890uv_inject_end(void);		// a host's FM transmit audio on PB9 ends with the transmission
void d890uv_rx_host_level(bool on);	// FM's receive words at PC0's range for a host audio session
#endif
#if CONFIG_NET_USRP
#include "hal_audio_tap.h"
extern const hal_audio_tap_t d890uv_audio_tap;	// USRP's FM audio (tap_d890uv.c)
#endif
#if CONFIG_AIR
bool d890uv_digital(void);	// the channel is digital (DMR, P25, NXDN): the air tap may start
bool d890uv_air_keyed(void);	// keyed in FM for an air session, PB9 into the modulator
// The air key-up's PA (line_tap.h's pa_on); the RF lock masks the tasks and the RTOS's interrupts
void d890uv_pa_on(uint16_t dac);
#endif
uint32_t d890uv_rf_lock(void);
void d890uv_rf_unlock(uint32_t basepri);

// --- The receive tap and PB9's samples (tap_d890uv.c) ---
#if CONFIG_APRS
#include "hal_afsk.h"
extern const hal_afsk_t d890uv_afsk;
#endif
#if CONFIG_AIR
#include "hal_baseband.h"
extern const hal_baseband_t d890uv_baseband;
void d890uv_air_init(void);	// before the modem init, whose air task polls it
#endif
#if D890UV_TAP_TX
void d890uv_tap_init(void);	// PB9's line and the receive tap's memory (line_tap.h, tap_lend.h)
bool d890uv_tone_pin_taken(void);	// PB9 carries the transmit line (line_tap_pin_taken)
#else
#define d890uv_tone_pin_taken()	false
#endif


#if CONFIG_DMR
// --- DMR baseband (modem_d890uv.c): the SCT3288 on SPI2 ---
// Start the modem task, which powers the chip up and boots it (its own ROM and flash), then polls it
void d890uv_modem_init(void);
bool d890uv_modem_booting(void);		// board_t.boot_busy
// The receiver's carrier, for the chip's CARRIER_READY (sct_dmr_carrier)
void d890uv_modem_carrier(bool carrier);
// FM voice transmit: the microphone through the baseband's codec into chip 0's modulator (on), or back to DMR
bool d890uv_modem_fm_tx(bool on);
#if CONFIG_AIR
bool d890uv_modem_air_tx(bool on);
#endif
// hal_radio_t.mic_gain: FM's and the digital modes' microphone gain, db from their own levels (any task)
void d890uv_modem_mic_gain(int8_t db);
// The baseband has DMR sync (sct_dmr_synced): a DMR signal is heard
bool d890uv_modem_synced(void);
// board.chip_reg's baseband: the shared chips (sct_board_chip_reg, SCT_BOARD_CHIP and SCT_BOARD_CHIP_OPTION)
#endif
#if CONFIG_APRS_RX || CONFIG_BT
// The option board on UART4 (optb_d890uv.c, drivers/optboard): its APRS receiver and the Bluetooth module behind it.
// init from board_init, before the tasks
void d890uv_optb_init(void);
// Its state and counters (view_d890uv.c); a const optb_link_t
const void *d890uv_optb_state(void);
#endif
#if CONFIG_APRS_RX
// rx_on starts the link (the hello first) and asks for packets; frame takes the next one (hal_afsk.h rx_frame)
void d890uv_optb_rx_on(bool on);
void d890uv_aprs_open(bool on);	// the receive audio stays on with the squelch closed, for the board's decoder
bool d890uv_optb_absent(void);
uint16_t d890uv_optb_frame(const uint8_t **frame);
#endif
#if CONFIG_BT
#include "bluetooth/bt_dev.h"
#include "optboard/optb_link.h"
// The module's text: start_text starts the link and hands the board's text frames to text (called under the link's
// lock: take them at once, never send from there); service reads what came in; send_text sends a text frame, false while the board isn't set
// up (ready)
void d890uv_optb_start_text(void (*text)(const uint8_t *p, uint16_t n));
void d890uv_optb_service(void);
bool d890uv_optb_send_text(const optb_part_t *parts, uint8_t count);
bool d890uv_optb_ready(void);
// The Bluetooth module (bt_d890uv.c, drivers/bluetooth): init and scan from the input task's (scan: its PTT bit)
void d890uv_bt_init(void);
uint32_t d890uv_bt_scan(void);
// What the radio's audio does (bt_cmdset.h BT_RADIO_*), and the radio side of a hands-free path (BT_ROUTE_*;
// radio_d890uv.c)
uint8_t d890uv_bt_radio_audio(void);
void d890uv_bt_route(uint8_t path, bool local);
// Its state for the view (view_d890uv.c): "bt=<session state>,<module version>,links,lines,errors,in,out,sent,refused,
// drops"
void d890uv_bt_view(char *buf, uint8_t len);
#endif
#if CONFIG_DEBUGLINK
bool d890uv_view_line(uint8_t i, char *buf, uint8_t len);	// board.view_line (view_d890uv.c)
// The KTMicro receiver for the view: "kt=<present>,<mode>,<awake>,<level>,<0xEA>,<0xEC>" (radio_d890uv.c)
void d890uv_kt_view(char *buf, uint8_t len);
#endif

// --- Air band AM and broadcast FM on the KTMicro receiver (radio_d890uv.c) ---
#if CONFIG_BCAST_FM
#include "hal_bcast.h"
extern const hal_bcast_t d890uv_bcast;
#endif

#if CONFIG_GPS
void d890uv_gps_init(void);
void d890uv_gps_power(bool on);	// the module's supply (radio_d890uv.c)
#endif

#endif

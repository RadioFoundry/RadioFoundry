// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D168UV board internals shared between its files
#ifndef D168UV_H
#define D168UV_H

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "config.h"

extern const hal_display_t d168uv_display;
extern const hal_input_t d168uv_input;
extern const hal_power_t d168uv_power;
extern const hal_radio_t d168uv_radio;

// The keys (input_d168uv.c). The keypad's positions are named as first guessed; a key test on the radio names them
enum {
	KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
	KEY_STAR, KEY_HASH,
	KEY_MENU, KEY_EXIT, KEY_UP, KEY_DOWN,
	KEY_PF1, KEY_PF2,
	KEY_PTT,
	KEY_COUNT
};
_Static_assert(KEY_COUNT <= 32, "the key scan is a 32-bit mask");

// The last matrix scan's closed positions, bit drive x 3 + sense, mapped or not (diagnostics, to find the keys)
uint32_t d168uv_key_raw(void);

// The LCD data lines are the keypad's drive lines: one lock (recursive) for the display flush and the key scan. Taken
// only once the scheduler runs
void d168uv_bus_init(void);
void d168uv_bus_lock(void);
void d168uv_bus_unlock(void);

// The power switch's line (PA0) as read now (power_d168uv.c)
bool d168uv_power_switch_level(void);

// Backlight, 0..100 % (display_d168uv.c)
void d168uv_backlight(uint8_t percent);

// LEDs (radio_d168uv.c)
void d168uv_leds_off(void);
void d168uv_led(uint8_t which, bool on);

// board.chip_reg: the WX4818N, chip 0 (radio_d168uv.c)
bool d168uv_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);

// The crystal trim (2000 = none) and the receive filter DAC value last set, for the debug link view
uint16_t d168uv_rx_trim(void);
uint16_t d168uv_rx_filter(void);
bool d168uv_rx_audio(void);		// the speaker asked for
// Why the speaker amplifier is on (the debug link's board.amp_users): 0 while nothing plays
#define D168UV_AMP_RX		0x01u	// the receive audio
#define D168UV_AMP_BEEP		0x02u
#define D168UV_AMP_BCAST	0x04u	// the broadcast receiver
#define D168UV_AMP_HOLD		0x08u	// the pass after a call's audio closes
uint8_t d168uv_amp_users(void);
void d168uv_amp_release(void);	// the amplifier's hold after a call ends now (board.stub_entering too)
bool d168uv_rx_in(radio_mode_t mode);	// receiving in mode now (not keyed): the receive tap's readings count
bool d168uv_rx_digital(void);		// tuned to a digital channel: the air tap may start
// Keyed in FM: PB9's samples into the modulator in place of the microphone (on), or back (off). False when not keyed in FM
bool d168uv_line_in(bool on);
void d168uv_tap_init(void);	// PB9's line and the receive tap's memory (line_tap.h, tap_lend.h), before their users
// An air session's key-up (radio_d168uv.c): keyed with PB9 alone into the modulator; the PA (line_tap.h's pa_on)
bool d168uv_air_keyed(void);
void d168uv_pa_on(uint16_t dac);
// The RF bus lock: masks the tasks and the RTOS's interrupts
uint32_t d168uv_rf_lock(void);
void d168uv_rf_unlock(uint32_t saved);
uint16_t d168uv_chip_gpio(void);	// the chip GPIO lines last written
// --- The SCT3288 baseband (modem_d168uv.c) ---
void d168uv_modem_init(void);
bool d168uv_modem_booting(void);		// board_t.boot_busy
// FM receive needs the baseband in analog mode: asked for at each receive tune, sent by the radio task's status poll
// once the chip runs (it waits for the chip's answers)
void d168uv_modem_analog(bool on, bool wide);
void d168uv_modem_analog_step(void);
bool d168uv_modem_analog_on(void);
void d168uv_modem_carrier(bool carrier);		// the receiver's DMR carrier, each status poll (sct_board_carrier)
bool d168uv_modem_analog_tx(bool on);
void d168uv_modem_mic_gain(int8_t db);		// hal_radio_t.mic_gain: FM's and the digital modes' offset, dB (any task)
#if CONFIG_AIR
#include "hal_baseband.h"
extern const hal_baseband_t d168uv_baseband;	// tap_d168uv.c
void d168uv_air_init(void);			// before the air task, which polls the air tap and the ring
#endif
// board.chip_reg's baseband: the shared chips (sct_board_chip_reg, SCT_BOARD_CHIP and SCT_BOARD_CHIP_OPTION)

// board_rf_safe's part: the TX enables low, the PA DAC at 0. Plain register writes only
void d168uv_rf_safe(void);
// The baseband's burst line (PD5, EXTI 5): the PA per DMR burst. Called from the shared EXTI 5-9 interrupt
#define D168UV_BURST_LINE	(1u << 5)
void d168uv_burst_irq(void);
uint32_t d168uv_burst_count(void);	// rising edges while keyed, never reset
uint32_t d168uv_burst_edges(void);	// the burst line's level changes while keyed (the modem's burst_edges)
uint16_t d168uv_tx_dac(uint32_t hz, uint8_t power);	// the PA DAC for hz at power, 0 without calibration

// --- SPI NAND (nand_d168uv.c) ---
// RadioFoundry's own block ranges, the only blocks it programs or erases, in the top 32 MB (0x0E000000), which the
// radio's own data doesn't use (erased but for the factory's block marks on a radio): the top 32 blocks (4 MB) for the
// core's sectors, the 20 blocks below them for the FOTA image (2 MB of data and 4 spare blocks),
// and the 204 blocks below those for the ID database (24 MB of data and 12 spare blocks)
#define D168UV_NAND_RFOUNDRY_FIRST	2016u
#define D168UV_NAND_RFOUNDRY_BLOCKS	32u
#define D168UV_NAND_FOTA_FIRST		1996u
#define D168UV_NAND_FOTA_BLOCKS		20u
#define D168UV_NAND_FOTA_LOGICAL	16u
#define D168UV_NAND_IDDB_FIRST		1792u
#define D168UV_NAND_IDDB_BLOCKS		204u
#define D168UV_NAND_IDDB_LOGICAL	192u	// logical blocks: 24 MB
// Probe the chip and hand drivers/flash/nand_store its ranges. The reads, the lock and the core's storage
// (board.flash = nand_store_flash, mounted by core/app after the boot splash) are the shared driver's
#include "flash/nand_store/nand_store.h"
bool d168uv_nand_init(void);
// The factory calibration (cal_d168uv.c): len bytes at offset in the current copy. False: no current copy or no NAND
#define D168UV_CAL_UHF		0x000u	// the UHF block, 32 bytes
#define D168UV_CAL_VHF		0x040u	// the VHF block, same layout
bool d168uv_cal_read(uint32_t offset, void *buf, uint32_t len);

#if CONFIG_APRS
extern const hal_afsk_t d168uv_afsk;	// tap_d168uv.c
#endif
#if CONFIG_DEBUGLINK
bool d168uv_view_line(uint8_t i, char *buf, uint8_t len);	// board.view_line (view_d168uv.c)
#endif

// --- GPS (gps_d168uv.c) ---
// Start listening for the module (board_init); the platform's receiver (gps_uart.h) does the rest
void d168uv_gps_init(void);
// The module's supply: transceiver GPIO 6 (radio_d168uv.c)
void d168uv_gps_power(bool on);

#endif

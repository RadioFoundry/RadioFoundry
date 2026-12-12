// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Baofeng DM-1702 / DM-X: the board's private declarations.
#ifndef DM1702_H
#define DM1702_H

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "modem/hrc_common/hrc.h"

// The keys, as bits of hal_input_t.scan(): the 4 x 4 keypad (hardware-dm1702.md 7, 14.5; input_dm1702.c has the
// matrix) and PTT. # enters the update mode (7). The side keys SK1, SK2 and the orange top key join once they are
// traced (14.3 M7). The web control page and the radio's drawing read their names from here
// (tools/gen_webctl_assets.py)
enum {
	KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
	KEY_STAR, KEY_HASH, KEY_UP, KEY_DOWN, KEY_MENU, KEY_BACK,
	KEY_SK1, KEY_SK2, KEY_PTT,	// the side keys under PTT, top to bottom (the up and down arrows), then PTT
	KEY_TOP,			// the orange top key (the stock firmware's alarm key)
	KEY_COUNT
};

// The LCD data lines D0-D7 are also the keypad's return lines: the display and the key scan take turns (board.c)
void dm1702_lcdbus_lock(void);
void dm1702_lcdbus_unlock(void);

// Ops each board file provides
extern const hal_display_t dm1702_display;
extern const hal_input_t dm1702_input;
extern const hal_power_t dm1702_power;
extern const hal_radio_t dm1702_radio;
extern const hal_audio_t dm1702_audio;
// The speaker for PCM (hal_audio_t.speaker_pcm), combined with the FM squelch (radio_dm1702.c)
void dm1702_speaker_pcm(bool on);
uint16_t dm1702_vox_raw(void);	// PA3 raw (power_dm1702.c)
// VOX's mic level from the codec's mic PCM (audio_dm1702.c): needs the I2S stream's driver
#define DM1702_MIC_PCM	(CONFIG_VOX && CONFIG_DMR)
#if DM1702_MIC_PCM
uint8_t dm1702_mic_level(void);
void dm1702_mic_stats(uint8_t *level, uint16_t *peak, uint32_t *halves, bool *on);
#endif
#if CONFIG_GPS
void dm1702_gps_init(void);	// gps_dm1702.c
#endif
#if CONFIG_APRS_AFSK
extern const hal_afsk_t dm1702_afsk;
#endif
#if CONFIG_AUDIO_PROBE
extern const hal_audio_tap_t dm1702_audio_tap;
#endif
#if CONFIG_AIR
#include "hal_baseband.h"
extern const hal_baseband_t dm1702_copy;	// the HR_C6000's FM copy (radio_dm1702.c): board.baseband, the glue's air_tap
#endif

// The receiver's state for the board view (radio_dm1702.c): the chip's ID read at init, the frequency last tuned, the
// last raw readings (reg 0x1B's rssi and noise bytes, reg 0x1C's flags, the PB1 carrier line), whether the amplifier
// is on, and the failed register accesses
typedef struct {
	uint16_t id;
	uint32_t hz;
	uint8_t rssi, noise;
	uint16_t flags;
	bool pb1, amp;
	bool c6000_ok;	// the HR_C6000 read back its FM receive state (0x10 = 0x6A)
	// Transmit (TX=y images): where the factory calibration block was found (0: not looked or not found), why it was
	// refused (NULL: usable), the PA drive now (DAC1, 0-255) and the key-ups so far
	uint32_t cal_addr;
	const char *cal_why;
	uint8_t tx_dac;
	uint32_t tx_keys;
	// DMR transmit (TX=y with DMR): bursts keyed, AT1846S switches skipped (the bus busy, the burst not keyed), RF
	// transmit interrupts with nothing armed (nothing keyed)
	uint32_t dmr_keyed, dmr_skipped, dmr_unarmed;
	uint32_t errors;
} dm1702_rf_diag_t;
// level: the volume the core last passed
const dm1702_rf_diag_t *dm1702_rf_diag(uint8_t *level);

// The last key scan's raw reads (input_dm1702.c), a closed key as 1, bit n = Dn: idle with no strobe driven (strobe A's
// keys), then with PD2 and with PD3 driven
void dm1702_keypad_raw(uint8_t *idle, uint8_t *a, uint8_t *b, uint8_t *c);
void dm1702_lcd_wait(uint32_t *ms, uint8_t *tries);
const uint8_t (*dm1702_lcd_ids(uint8_t *n))[3];
// The battery divider on PA1, battery voltage / PA1 voltage x 1000: board.mk's BATT_DIV_X1000, measured with a meter.
// The fallback is the about 1:3 estimate (2.65 V on PA1 from a two-cell pack, hardware-dm1702.md 12 item 10)
#ifndef DM1702_BATT_DIV_X1000
#define DM1702_BATT_DIV_X1000	3000u
#endif

// The battery reading (power_dm1702.c): PA1's and VREFINT's raw ADC averages, PA1 in mV from them, and the battery in mV
// through the divider (uncalibrated), unaveraged
void dm1702_battery_raw(uint16_t *raw, uint16_t *vrefint);
uint32_t dm1702_battery_pin_mv(uint16_t raw, uint16_t vrefint);
uint32_t dm1702_battery_now_mv(void);
// The volume pot's raw ADC average on PA0 (power_dm1702.c)
uint16_t dm1702_volume_raw(void);
// The AT1846S's bus on PA8/PC9 (i2c_dm1702.c): one 16-bit register per frame at DM1702_RF_ADDR, under a lock that
// dm1702_rf_bus_init creates (board_init). The first access drives PE6 low (the chip's enable, hardware-dm1702.md 15)
#define DM1702_RF_ADDR	0x2Eu
void dm1702_rf_bus_init(void);
// The data flash (flash_dm1702.c): probe the W25Q128 and give the core its areas
bool dm1702_flash_init(void);
// The HR_C6000's ports (c6000_dm1702.c): the power-up pulse that returns the bus for the shared driver, and register
// access for the debug link's chip 3 (page, register)
const hrc_bus_t *dm1702_c6000_power_up(void);
bool dm1702_c6000_reg(uint8_t page, uint8_t reg, uint32_t *val, bool write);
// After the chip's power-on init: the configuration port at its running speed
void dm1702_c6000_bus_run(void);
#if CONFIG_AUDIO_PROBE
bool dm1702_c6000_burst(uint8_t page, uint8_t reg, const uint8_t *buf, uint16_t len);
uint16_t dm1702_c6000_half_ns(uint16_t ns);	// bench: the configuration clock's half period
bool dm1702_c6000_ram(uint8_t page, uint16_t addr, uint8_t *buf, uint16_t len, bool write);	// bench (radio_dm1702.c)
#endif
bool dm1702_rf_write(uint8_t reg, uint16_t val);
bool dm1702_rf_read(uint8_t reg, uint16_t *val);
// One AT1846S page 0 register write from a modem interrupt or with them masked (the DMR burst switch): at the stock
// firmware's push-pull clocking, never waiting. False, nothing written, while a task-level frame holds the bus or the
// chip may be on another page
bool dm1702_rf_isr_write(uint8_t reg, uint16_t val);
// The bench I2C bus on PB6/PB7 for the debug link's CHIP_REG (i2c_dm1702.c has the numbering)
bool dm1702_i2c_reg(uint8_t chip, uint8_t addr7, uint8_t reg, uint32_t *val, bool write);

#endif

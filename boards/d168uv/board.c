// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D168UV: board descriptor, clocks, the shared bus lock, key map
#include "board.h"
#include "config.h"
#include "d168uv.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "app/rtos_static.h"
#include "gps_uart/gps_uart.h"
#if CONFIG_BCAST_FM
#include "bcast/rda5807m/rda5807m_hal.h"
#endif
#if CONFIG_AIR
#include "air/air_tap.h"
#if CONFIG_AIR
#include "modem/sct/sct_air.h"
#endif
#endif
#if CONFIG_DMR
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_ident.h"
#include "modem/sct/sct_board.h"
#endif
#if CONFIG_USB
#include "usb/usb_device.h"
#include "usb/usb_ncm.h"
#endif
#if CONFIG_NET_PPP
#include "hostlink/hostlink_ppp.h"
#endif

static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
#if CONFIG_BCAST_FM
	{ 65000000, 108000000, false },	// the broadcast band, on the RDA5807-class receiver (airband-and-broadcast.md 4)
#endif
};

// The radio's four levels, nominal powers (not measured yet)
static const char *const power_names[] = { "200mW", "1W", "2.5W", "5W" };

// Keypad: digits, * and #, MENU confirms and EXIT goes back, Up and Down; PF1 and PF2 are the user's. Defaults as on the
// other keypad radios: PF1 Monitor, PF2 A/B
static const keymap_entry_t keymap[] = {
	{ KEY_MENU, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_EXIT, ACT_BACK, ACT_BACK, false, false, 0 },
	{ KEY_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 },
	{ KEY_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ KEY_STAR, ACT_QUICK, ACT_QUICK, false, false, '*' },
	{ KEY_HASH, ACT_CONTEXT, ACT_CONTEXT, false, false, '#' },
	{ KEY_0, ACT_DIGIT_0, ACT_DIGIT_0, false, false, 0 },
	{ KEY_1, ACT_DIGIT_1, ACT_DIGIT_1, false, false, 0 },
	{ KEY_2, ACT_DIGIT_2, ACT_DIGIT_2, false, false, 0 },
	{ KEY_3, ACT_DIGIT_3, ACT_DIGIT_3, false, false, 0 },
	{ KEY_4, ACT_DIGIT_4, ACT_DIGIT_4, false, false, 0 },
	{ KEY_5, ACT_DIGIT_5, ACT_DIGIT_5, false, false, 0 },
	{ KEY_6, ACT_DIGIT_6, ACT_DIGIT_6, false, false, 0 },
	{ KEY_7, ACT_DIGIT_7, ACT_DIGIT_7, false, false, 0 },
	{ KEY_8, ACT_DIGIT_8, ACT_DIGIT_8, false, false, 0 },
	{ KEY_9, ACT_DIGIT_9, ACT_DIGIT_9, false, false, 0 },
	{ KEY_PF1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_PF2, ACT_AB, ACT_DUAL_WATCH, false, false, 0 },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};

static const uint8_t side_keys[] = { KEY_PF1, KEY_PF2 };
static const char *const side_key_names[] = { "PF1", "PF2" };

const board_t board = {
	.name = BOARD_T_NAME,
#if CONFIG_DMR
	// The baseband plays the voice itself with its own vocoder (codec= is its software version): start() fails until it
	// booted. Beeps can't sound on air (radio_d168uv.c beep_tone()): the talk permit plays in the hold before the first
	// burst, an FM start tone before the key-up
	.caps = CAP_KEYPAD | CAP_ENCODER | CAP_LED_RGB | CAP_DMR | CAP_MODEM_VOICE | CAP_BEEP_NOT_ON_AIR |
		CAP_BEEP_NOT_IN_FM_TX | (CONFIG_GPS ? CAP_GPS : 0) | (CONFIG_BCAST_FM ? CAP_BCAST_FM : 0),
	.dmr = &sct_dmr_modem,
	.modem_codec = sct_ident_codec,
	.boot_busy = d168uv_modem_booting,
	.chip_reg_bytes = sct_board_chip_reg_bytes,
#else
	.caps = CAP_KEYPAD | CAP_ENCODER | CAP_LED_RGB | CAP_BEEP_NOT_IN_FM_TX | (CONFIG_GPS ? CAP_GPS : 0) |
		(CONFIG_BCAST_FM ? CAP_BCAST_FM : 0),
#endif
#if CONFIG_BCAST_FM
	.bcast = &rda5807m_hal,	// the RDA5807-class receiver on PB6 / PB7 (radio_d168uv.c)
#endif
#if CONFIG_GPS
	.gps = &mcu_gps,	// CAP_GPS: the module is fitted, but say so only once it has been heard
#endif
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
	.power_count = sizeof(power_names) / sizeof(power_names[0]),
	.power_names = power_names,
	.power_default = 0,
	.display = &d168uv_display,
	.input = &d168uv_input,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
	.side_keys = side_keys,
	.side_key_names = side_key_names,
	.side_key_count = sizeof(side_keys),
	.radio = &d168uv_radio,
#if CONFIG_STUB_ENTRY
	.stub_entering = d168uv_amp_release,	// the monitor never polls status(), which ends the hold
#endif
#if CONFIG_APRS
	.afsk = &d168uv_afsk,	// PB9's tones out, PC0's samples in (tap_d168uv.c)
#endif
#if CONFIG_AIR
	// P25 and NXDN through the soft modem: receive on PC0's samples, transmit on PB9 (tap_d168uv.c)
#if CONFIG_AIR
	.air = &sct_air,	// the chip's ring for P25 and NXDN receive, the taps for the rest (sct_air.h)
#else
	.air = &air_tap,
#endif
	.baseband = &d168uv_baseband,
#endif
	.chip_reg = d168uv_chip_reg,
#if CONFIG_DEBUGLINK
	.view_line = d168uv_view_line,
#endif
	.power = &d168uv_power,
#if CONFIG_NAND_STORAGE
	.flash = &nand_store_flash,
#endif
#if CONFIG_USB
	.host_port = &usb_cdc_stream,	// the debug link and CPS on the USB serial port
#if CONFIG_NET_PPP
	.netif = &hostlink_ppp_netif,	// PPP on the USB serial port
#elif CONFIG_USB_NETWORK
	.netif = &usb_ncm_netif,
#endif
#endif
	.system = &mcu_system,
};

// ---- The shared bus lock: the LCD data lines, the keypad's drive lines too ----

static SemaphoreHandle_t bus_mutex;

void d168uv_bus_init(void)
{
	if (bus_mutex == NULL) {
		bus_mutex = RTOS_RECURSIVE_MUTEX();
	}
}

void d168uv_bus_lock(void)
{
	if (bus_mutex != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTakeRecursive(bus_mutex, portMAX_DELAY);
	}
}

void d168uv_bus_unlock(void)
{
	if (bus_mutex != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGiveRecursive(bus_mutex);
	}
}

void board_early_init(void)
{
	mcu_clock_init(D168UV_CRYSTAL_HZ, D168UV_CORE_HZ);
	// PA15, PB3 and PB4 are the NAND's MISO and the RF bus: free them from JTAG, keep SWD (PF1 and PF2 are read on it)
	mcu_jtag_release();
	// The transmitter off before anything else
	d168uv_rf_safe();
	// The DMR baseband held off until its glue is written
	mcu_pin_out(PIN_SCT_POWER, false, false);
	mcu_pin_out(PIN_SCT_RESET, false, false);
	mcu_pin_out(PIN_SCT_CTL9, false, false);
	mcu_pin_out(PIN_SCT_CTL10, false, false);
	mcu_pin_out(PIN_BT_POWER, false, false);
}

void board_init(void)
{
	d168uv_power.init();	// the power hold first
	d168uv_bus_init();
	d168uv_nand_init();	// the core's storage (board.flash) mounts in core/app once the boot splash is up
#if CONFIG_GPS
	d168uv_gps_init();
#endif
#if CONFIG_APRS || CONFIG_AIR || CONFIG_DTMF || CONFIG_FM_TX_TONES
	d168uv_tap_init();
#endif
#if CONFIG_AIR
	d168uv_air_init();
#endif
#if CONFIG_DMR
	d168uv_modem_init();
#endif
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV: board descriptor, clocks, the shared bus lock, key map
#include "board.h"
#include "app/image_stamp.h"
#include "iflash.h"
#include "config.h"
#include "d890uv.h"
#if CONFIG_NET_USRP
#include "audio/tap_stream/tap_stream.h"
#endif
#if CONFIG_AIR
#include "air/air_tap.h"
#endif
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "app/rtos_static.h"
#if CONFIG_GPS
#include "gps_uart/gps_uart.h"
#endif
#if CONFIG_USB
#include "usb/usb_device.h"
#include "usb/usb_ncm.h"
#endif
#if CONFIG_NET_PPP
#include "hostlink/hostlink_ppp.h"
#endif
#if CONFIG_DMR
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_ident.h"
#include "modem/sct/sct_nxdn.h"
#include "modem/sct/sct_board.h"

// The core takes the baseband's hooks only with the packet modem trait (hal_traits.h)
#if !RFOUNDRY_PACKET_MODEM || !RFOUNDRY_NO_PCM
#error "set BOARD_PACKET_MODEM in board.mk and BOARD_NO_PCM in config.mk"
#endif
#endif

static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
#if CONFIG_AM_RX
	{ 108000000, 136000000, false },	// the air band, AM receive only
#endif
#if CONFIG_BCAST_FM
	{ 76000000, 108000000, false },		// the broadcast band, on the KTMicro receiver
#endif
};

// The calibration's four levels at their factory ratings. The top differs: 7 W on VHF, 6 W on UHF
static const char *const power_names[] = { "200mW", "2.5W", "5W", "7W" };
static const char *const power_names_uhf[] = { "200mW", "2.5W", "5W", "6W" };
static const board_power_band_t power_bands[] = {
	{ 400000000u, 480000000u, power_names_uhf },
};

// Keypad: digits, * and #, MENU confirms and EXIT goes back, Up and Down, P1 and P2; the keys PF1, PF2 and PF3 are the
// user's. Defaults as on the other keypad radios: PF1 Monitor, PF2 A/B, PF3 Emergency or Monitor
#if CONFIG_DMR_EMERGENCY
#define PF3_KEY		ACT_EMERGENCY
#else
#define PF3_KEY		ACT_MONITOR
#endif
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
	{ KEY_P1, ACT_USER_1, ACT_USER_1, false, false, 0 },
	{ KEY_P2, ACT_USER_2, ACT_USER_2, false, false, 0 },
	{ KEY_PF1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_PF2, ACT_AB, ACT_DUAL_WATCH, false, false, 0 },
	{ KEY_PF3, PF3_KEY, PF3_KEY, false, false, 0 },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};

// board.chip_reg: the WX4818Ns (radio_d890uv.c), then the baseband's chips (modem_d890uv.c)
static bool chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
#if CONFIG_DMR
	if (chip == SCT_BOARD_CHIP || chip == SCT_BOARD_CHIP_OPTION) {
		return sct_board_chip_reg(chip, page, reg, val, write);
	}
#endif
	return d890uv_chip_reg(chip, page, reg, val, write);
}

static const uint8_t side_keys[] = { KEY_PF1, KEY_PF2, KEY_PF3, KEY_P1, KEY_P2 };
static const char *const side_key_names[] = { "PF1", "PF2", "PF3", "P1", "P2" };

// A DA-7X2 unit's flash past this image holds the text DA_7X2 after a first install from the update mode (which erases
// only what it writes); the other bodies' says D890UV. A first start with a blank stamp reads the model there and keeps
// it in D890UV_MODEL_WORD (image_stamp.c)
static const char *model_found(void)
{
	extern const uint8_t __image_end[];
	return image_stamp_find(__image_end, (const uint8_t *)D890UV_NAND_STAGE_END, "EB`8Y3") ? "DA-7X2" : NULL;
}

const board_t board = {
	.name = BOARD_T_NAME,
	.model_found = model_found,
	.model_word = (const volatile uint8_t *)D890UV_MODEL_WORD,
	.model_program = iflash_program_word,
#if CONFIG_DMR
	// The baseband plays the voice itself with its own vocoder (codec= is its software version): start() fails until it
	// booted.
	// A beep's PB9 tone reaches the modulator in DMR TX: a permit on air cost the over its first 7 bursts, so the permit
	// plays before the key-up
	.caps = CAP_KEYPAD | CAP_ENCODER | CAP_LED_RGB | CAP_DMR | CAP_MODEM_VOICE | CAP_BEEP_NOT_ON_AIR |
		(CONFIG_GPS ? CAP_GPS : 0) | (CONFIG_AM_RX ? CAP_AM_RX : 0) | (CONFIG_BCAST_FM ? CAP_BCAST_FM : 0),
	.dmr = &sct_dmr_modem,
	.modem_codec = sct_ident_codec,
	.modem_version_unsupported = sct_ident_version_unsupported,
	.boot_busy = d890uv_modem_booting,
	.chip_reg_bytes = sct_board_chip_reg_bytes,
#else
	.caps = CAP_KEYPAD | CAP_ENCODER | CAP_LED_RGB | (CONFIG_GPS ? CAP_GPS : 0) | (CONFIG_AM_RX ? CAP_AM_RX : 0) |
		(CONFIG_BCAST_FM ? CAP_BCAST_FM : 0),
#endif
#if CONFIG_GPS
	.gps = &mcu_gps,
#endif
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
	.power_count = sizeof(power_names) / sizeof(power_names[0]),
	.power_names = power_names,
	.power_bands = power_bands,
	.power_band_count = sizeof(power_bands) / sizeof(power_bands[0]),
	.power_default = 0,
	.display = &d890uv_display,
	.input = &d890uv_input,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
	.side_keys = side_keys,
	.side_key_names = side_key_names,
	.side_key_count = sizeof(side_keys),
	.text_star_space = true,	// the keypad prints the space on * and + on 0
	.radio = &d890uv_radio,
#if CONFIG_BCAST_FM
	.bcast = &d890uv_bcast,	// the KTMicro receiver's FM mode (radio_d890uv.c)
#endif
	.chip_reg = chip_reg,
#if CONFIG_DEBUGLINK
	.view_line = d890uv_view_line,
#endif
#if CONFIG_APRS
	.afsk = &d890uv_afsk,
#if CONFIG_NET_USRP
	.host_audio = &tap_stream_audio,
	.audio_tap = &d890uv_audio_tap,
#endif
#endif
// NXDN runs on the soft modem below (.air), not the chip's NXDN image: that image needs a chip restart on every mode
// change
#if CONFIG_AIR
	// P25 and NXDN through the soft modem: receive on PC0's samples, transmit as PWM on PB9 (tap_d890uv.c)
	.air = &air_tap,
	.baseband = &d890uv_baseband,
#endif
	.power = &d890uv_power,
#if CONFIG_BT
	.bt = &bt_dev_hal,	// the Bluetooth module behind the option board (bt_d890uv.c)
#endif
#if CONFIG_USB
	.host_port = &usb_cdc_stream,	// the debug link and CPS on the USB serial port
#if CONFIG_NET_PPP
	.netif = &hostlink_ppp_netif,	// PPP on the USB serial port
#elif CONFIG_USB_NETWORK
	.netif = &usb_ncm_netif,	// the USB network adapter: UDP serial, the IP gateway, KISS over TCP, HTTP
#endif
#endif
	.system = &mcu_system,
	.battery_empty_mv = BATTERY_EMPTY_MV_D890,
#if CONFIG_NAND_STORAGE
	.flash = &nand_store_flash,
#endif
#if RFOUNDRY_APP_UPDATE
	.app_update = &d890uv_app_update,
#endif
#if CONFIG_FOTA
	.fota = &iflash_fota,		// the record and plan below the radio's own data, the image in the NAND (board.mk)
#endif
};

// ---- The shared bus lock: the LCD data lines, the keypad's drive lines too ----

static SemaphoreHandle_t bus_mutex;

void d890uv_bus_init(void)
{
	if (bus_mutex == NULL) {
		bus_mutex = RTOS_RECURSIVE_MUTEX();
	}
}

void d890uv_bus_lock(void)
{
	if (bus_mutex != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTakeRecursive(bus_mutex, portMAX_DELAY);
	}
}

void d890uv_bus_unlock(void)
{
	if (bus_mutex != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGiveRecursive(bus_mutex);
	}
}

void board_early_init(void)
{
	mcu_clock_init(D890UV_CRYSTAL_HZ, D890UV_CORE_HZ);
	// The transmitter off before anything else: the PA enable and the TX gate low
	mcu_pin_out(PIN_PA_ENABLE, false, false);
	mcu_pin_out(PIN_TX_GATE, false, false);
	// The DMR baseband held off: its modem task powers it up (modem_d890uv.c), and an FM-only build leaves it off
	mcu_pin_out(PIN_SCT_POWER, false, false);
	mcu_pin_out(PIN_SCT_RESET, false, false);
	mcu_pin_out(PIN_SCT_CTL9, false, false);
	mcu_pin_out(PIN_SCT_CTL10, false, false);
}

void board_init(void)
{
	d890uv_power.init();	// the power hold first
	d890uv_bus_init();
#if CONFIG_APRS_RX || CONFIG_BT
	d890uv_optb_init();
#endif
	d890uv_nand_init();	// the core's storage (board.flash) mounts in core/app once the boot splash is up
#if CONFIG_GPS
	d890uv_gps_init();
#endif
#if D890UV_TAP_TX
	d890uv_tap_init();
#endif
#if CONFIG_AIR
	d890uv_air_init();	// before the modem task, which polls it
#endif
#if CONFIG_DMR
	d890uv_modem_init();
#endif
}

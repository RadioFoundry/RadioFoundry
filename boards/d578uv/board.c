// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D578UV: board descriptor, clocks and reset-time pin levels, key map
#include "board.h"
#include "config.h"
#include "d578uv.h"
#include "model_line.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "ui/fmt.h"
#if CONFIG_DMR
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_ident.h"
#include "modem/sct/sct_board.h"
#endif
#if CONFIG_AIR
#include "air/air_tap.h"
#endif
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

// The core takes this board's modem hooks, beep tones, slope tap, second knob and sensors only with their traits
// (hal_traits.h): a build without one would drop that hook without a word
#if !RFOUNDRY_PACKET_MODEM || !RFOUNDRY_NO_PCM || !RFOUNDRY_SLOPE_TAP || !RFOUNDRY_VOLUME_B || !RFOUNDRY_TEMP
#error "set BOARD_PACKET_MODEM, BOARD_SLOPE_TAP, BOARD_VOLUME_B and BOARD_TEMP in board.mk, BOARD_NO_PCM in config.mk"
#endif

// Not const: the 1.25 m entry transmits only on a radio calibrated for it (d578uv_band_220_tx)
static band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
#define BAND_220	2
	{ 220000000, 225000000, false },	// 1.25 m: the VHF path, Low and Mid only (radio_d578uv.c, band_level)
#if CONFIG_AM_RX
	{ 108000000, 136000000, false },	// the air band, AM receive only
#endif
#if CONFIG_BCAST_FM
	{ 87500000, 108000000, false },		// the broadcast band, on the KTMicro receiver
#endif
};

// The power levels, per band (the factory ratings; pa_drive in rf_plan.h). The top
// differs: 45 W on UHF, 50 W on VHF
static const char *const power_names[] = { "1W", "10W", "25W", "45W" };
static const char *const power_names_vhf[] = { "1W", "10W", "25W", "50W" };
// 1.25 m: the two lowest only, the higher levels send the second (not measured on a 220 radio yet)
static const char *const power_names_220[] = { "1W", "10W", "10W", "10W" };
static const board_power_band_t power_bands[] = {
	{ 136000000u, 174000000u, power_names_vhf },
	{ 400000000u, 480000000u, power_names },
	{ 220000000u, 225000000u, power_names_220 },
};

void d578uv_band_220_tx(bool on)
{
	bands[BAND_220].tx = on;
}

// The front keys (docs/user/23-radios.md, "AT-D578UV keys"). Up and down are the knob and the microphone's Up and Down,
// so P1 and P2 take the jobs of * and # (QUICK, held: the next zone; CONTEXT, held: the talk target). MENU confirms
// (held: held OK, the save) and EXIT goes back (held: Home; on Home the key lock, board.lock_on_back). P3-P6 and PUSH (the knob's switch) are the side keys below: Settings > Keys and the
// codeplug set their press and hold. Defaults: P3 Monitor, P4 A/B (held: dual watch), P5 Power level (held 1.5 s:
// emergency), P6 VFO/Channel (held: copy to VFO), PUSH confirms as MENU does (held: scan). The serial microphone's
// keypad: the digits (with their DTMF), '*' and '#' as QUICK and CONTEXT, A/B, and A..D by their printed labels
// (MENU, ZONE up, ZONE down, EXIT) with DTMF A..D while PTT is held on FM
#if CONFIG_DMR_EMERGENCY
#define P5_LONG		ACT_EMERGENCY
#else
#define P5_LONG		ACT_POWER
#endif
static const keymap_entry_t keymap[] = {
	{ KEY_P1, ACT_QUICK, ACT_ZONE_UP, false, false, 0 },
	{ KEY_P2, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ KEY_MENU, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_EXIT, ACT_BACK, ACT_BACK, false, false, 0 },
	{ KEY_P3, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_P4, ACT_AB, ACT_DUAL_WATCH, false, false, 0 },
	{ KEY_P5, ACT_POWER, P5_LONG, false, false, 0 },
	{ KEY_P6, ACT_VFO_TOGGLE, ACT_COPY_VFO, false, false, 0 },
	{ KEY_PUSH, ACT_SELECT, ACT_SCAN, false, false, 0 },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
	// The microphone's Up and Down act as the front Up and Down (on the home screen they step the channel)
	{ KEY_MIC_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 },
	{ KEY_MIC_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ KEY_MIC_0, ACT_DIGIT_0, ACT_DIGIT_0, false, false, 0 },
	{ KEY_MIC_1, ACT_DIGIT_1, ACT_DIGIT_1, false, false, 0 },
	{ KEY_MIC_2, ACT_DIGIT_2, ACT_DIGIT_2, false, false, 0 },
	{ KEY_MIC_3, ACT_DIGIT_3, ACT_DIGIT_3, false, false, 0 },
	{ KEY_MIC_4, ACT_DIGIT_4, ACT_DIGIT_4, false, false, 0 },
	{ KEY_MIC_5, ACT_DIGIT_5, ACT_DIGIT_5, false, false, 0 },
	{ KEY_MIC_6, ACT_DIGIT_6, ACT_DIGIT_6, false, false, 0 },
	{ KEY_MIC_7, ACT_DIGIT_7, ACT_DIGIT_7, false, false, 0 },
	{ KEY_MIC_8, ACT_DIGIT_8, ACT_DIGIT_8, false, false, 0 },
	{ KEY_MIC_9, ACT_DIGIT_9, ACT_DIGIT_9, false, false, 0 },
	{ KEY_MIC_STAR, ACT_QUICK, ACT_QUICK, false, false, '*' },
	{ KEY_MIC_HASH, ACT_CONTEXT, ACT_CONTEXT, false, false, '#' },
	{ KEY_MIC_AB, ACT_AB, ACT_DUAL_WATCH, false, false, 0 },
	{ KEY_MIC_PA, ACT_SELECT, ACT_SELECT, false, false, 'A' },
	{ KEY_MIC_PB, ACT_ZONE_UP, ACT_ZONE_UP, false, false, 'B' },
	{ KEY_MIC_PC, ACT_ZONE_DOWN, ACT_ZONE_DOWN, false, false, 'C' },
	{ KEY_MIC_PD, ACT_BACK, ACT_BACK, false, false, 'D' },
#if CONFIG_BT
	// The Bluetooth hand mic's Monitor key: held from its press to its release, as P3's default
	{ KEY_BT_MONITOR, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
#endif
};

// Reassignable in Settings > Keys and the codeplug (core/input/keyassign.h), named as printed
static const uint8_t side_keys[] = { KEY_P3, KEY_P4, KEY_P5, KEY_P6, KEY_PUSH };
static const char *const side_key_names[] = { "P3", "P4", "P5", "P6", "PUSH" };

#if !RFOUNDRY_BEEP_BEFORE_KEY
#error "set BOARD_BEEP_BEFORE_KEY := y in board.mk: without it the talk permit plays on air"
#endif

void d578uv_model_line(char *buf, uint8_t len)
{
	d578uv_model_text(buf, len, d578uv_model_name(), d578uv_if_hz(0), d578uv_if_hz(1));
}

// The RF chips, then the model (support-info.md 2's order)
static bool hw_line(uint8_t i, uint8_t *role, char *buf, uint8_t len)
{
#if D578UV_RF_WX
	if (i == 0) {
		// The class each RF chip slot's probe found, chips 0 to 3 (the diagnostics' rf line)
		sbuf_t b;
		sb_init(&b, buf, len);
		*role = BOARD_HW_RF;
		for (uint8_t k = 0; k < 4u; k++) {
			uint8_t kind = d578uv_chip_kind(k);
			sb_str(&b, kind == D578UV_CHIP_WX ? "wx" : kind == D578UV_CHIP_QA ? "qa" : "no");
			sb_str(&b, k < 3u ? " " : "");
		}
		return true;
	}
#endif
	if (i == D578UV_RF_WX) {
		*role = BOARD_HW_BOARD;
		d578uv_model_line(buf, len);
		return true;
	}
	return false;
}

#if CONFIG_DEBUGLINK && CONFIG_DMR
static bool view_line(uint8_t i, char *buf, uint8_t len)
{
	sct_dmr_stats_t st;

	if (i != 0)
		return false;
	sct_dmr_get_stats(&st);
	sct_board_view_tx_early(buf, len, sct_board_get(), &st);
	return true;
}
#endif

const board_t board = {
	.name = BOARD_T_NAME,	// board.mk: the GD32 and Artery builds report their own
#if CONFIG_DMR
	.caps = CAP_ENCODER | CAP_NO_BATTERY | CAP_LED_RGB | CAP_BEEP_NOT_ON_AIR | CAP_DMR | CAP_MODEM_VOICE |
		(CONFIG_GPS ? CAP_GPS : 0) | (CONFIG_AM_RX ? CAP_AM_RX : 0) | (CONFIG_BCAST_FM ? CAP_BCAST_FM : 0),
	.dmr = &sct_dmr_modem,	// start() fails until the baseband has booted
	.modem_codec = sct_ident_codec,
	.modem_version_unsupported = sct_ident_version_unsupported,
	.boot_busy = d578uv_modem_booting,
#else
	.caps = CAP_ENCODER | CAP_NO_BATTERY | CAP_LED_RGB | CAP_BEEP_NOT_ON_AIR | (CONFIG_GPS ? CAP_GPS : 0) |
		(CONFIG_AM_RX ? CAP_AM_RX : 0) | (CONFIG_BCAST_FM ? CAP_BCAST_FM : 0),
#endif
#if CONFIG_GPS
	.gps = &mcu_gps,	// CAP_GPS: the module is fitted, but say so only once it has been heard
#endif
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
	.power_count = sizeof(power_names) / sizeof(power_names[0]),
	.power_names = power_names,
	.power_bands = power_bands,
	.power_band_count = sizeof(power_bands) / sizeof(power_bands[0]),
	.power_default = 0,
	.display = &d578uv_display,
	.input = &d578uv_input,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
	.side_keys = side_keys,
	.side_key_names = side_key_names,
	.side_key_count = sizeof(side_keys),
	.quick_label = "P1",
	.context_label = "P2",
	.lock_label = "EXIT",
	.lock_on_back = true,
	.text_star_space = true,
	.radio = &d578uv_radio,
	.hw_line = hw_line,
	.chip_reg = d578uv_chip_reg,
	.chip_reg_bytes = d578uv_chip_reg_bytes,
#if CONFIG_DUAL_WATCH
	.rx2 = &d578uv_rx2,
#endif
#if RFOUNDRY_TEMP
	.temp = &d578uv_temp,	// the temperature readings are its only reader (hal_traits.h)
#endif
#if CONFIG_BCAST_FM
	.bcast = &d578uv_bcast,
#endif
#if CONFIG_APRS
	.afsk = &d578uv_afsk,
#endif
#if CONFIG_AIR
	// P25, NXDN and YSF through the soft modem: receive on PC0's samples (rxtap_d578uv.c), transmit as PWM on PB9
	.air = &air_tap,
	.baseband = &d578uv_baseband,
#endif
	.power = &d578uv_power,
#if CONFIG_BT
	.bt = &bt_dev_hal,	// the Bluetooth module on UART4 (bt_d578uv.c)
#endif
#if CONFIG_USB
	.host_port = &usb_cdc_stream,	// the debug link, CPS and the hotspot's MMDVM on the USB serial port
#if CONFIG_NET_PPP
	.netif = &hostlink_ppp_netif,	// PPP on the USB serial port, the network adapter under it (board_init)
#elif CONFIG_USB_NETWORK
	.netif = &usb_ncm_netif,
#endif
#endif
	.system = &mcu_system,
#if CONFIG_NAND_STORAGE
	.flash = &nand_store_flash,
#endif
#if CONFIG_FOTA
	.fota = &iflash_fota,		// the record and plan at the top of the program flash, the image in the NAND (board.mk)
#endif
#if CONFIG_DIAG
	.diag_line = d578uv_diag_line,
	.diag_reset = d578uv_diag_reset,
#endif
#if CONFIG_DEBUGLINK && CONFIG_DMR
	.view_line = view_line,
#endif
};

// Transmitter off: PE6 low, the PA DAC at 0, the shift register's TX bit clear (radio_d578uv.c)
void board_rf_safe(void)
{
	d578uv_rf_safe();
}

void board_early_init(void)
{
	mcu_clock_init(D578UV_CRYSTAL_HZ, D578UV_CORE_HZ);
	// PA15, PB3 and PB4 are the NAND's MISO and the RF bus: free them from JTAG, keep SWD
	mcu_jtag_release();
	// Normal drive on the lines whose circuits were designed for normal drive (an MCU with one drive strength ignores
	// this)
	mcu_pin_drive_normal(PIN_POWER_KEY);
	mcu_pin_drive_normal(PIN_KEY_SINGLE);
	mcu_pin_drive_normal(PIN_AUX_CS);
	mcu_pin_drive_normal(PIN_SPK_MUTE);
	mcu_pin_drive_normal(PIN_RF_SCLK);
	mcu_pin_drive_normal(PIN_RF_SDIO);
	mcu_pin_drive_normal(PIN_POWER_LATCH);
	mcu_pin_drive_normal(PIN_RF_SPLIT);
	mcu_pin_drive_normal(PIN_RAIL);
	mcu_pin_drive_normal(PIN_USB_PULLUP);
	mcu_pin_drive_normal(PIN_TX_ENABLE);
	mcu_pin_drive_normal(PIN_LCD_RD);
}

void board_init(void)
{
	// The power latch held first, the audio off, then the power key, supply and knob inputs and the ADC: nothing else
	// sets them up
	d578uv_power.init();
	// The rail next: the RF chips the bus init turns off and the backlight sit on it
	mcu_pin_out(PIN_RAIL, true, false);
	hal_delay_ms(150);
	d578uv_bus_init();	// the backlight (on the RF bus) is set before the radio starts
	d578uv_aux_init();
	d578uv_nand_init();	// the core's storage (board.flash) mounts in core/app once the boot splash is up
#if CONFIG_AIR
	d578uv_air_init();	// before the modem task, which polls it
#endif
#if CONFIG_DMR
	d578uv_modem_init();
#endif
#if CONFIG_GPS
	d578uv_gps_init();
#endif
}

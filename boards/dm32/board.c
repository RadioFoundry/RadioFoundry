// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Baofeng DM-32UV: board descriptor, IO mux and reset-time pin levels, key map
#include "board.h"
#include "config.h"
#include "dm32.h"
#include "pins.h"
#include "power_levels.h"
#include "platform.h"
#include "hrc_afsk.h"
#include "hrc_bcast.h"
#include "ui/fmt.h"
#if CONFIG_BCAST_FM
#include "bcast/rda5807m/rda5807m_hal.h"
#endif
#include "FreeRTOS.h"
#include "semphr.h"
#if CONFIG_NET_PPP
#include "hostlink/hostlink_ppp.h"
#endif

#if CONFIG_RX_EXT
static bool rx_ext_on;
#endif

static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
#if CONFIG_AM_RX
	{ 108000000, 136000000, false },	// the air band, AM receive only (docs/spec/airband-and-broadcast.md 3)
#endif
#if CONFIG_BCAST_FM
	{ 65000000, 108000000, false },		// the broadcast band, on the RDA5807M (airband-and-broadcast.md 4)
#endif
#if CONFIG_RX_EXT
	// Receive only past the rated bands, while the user turns it on: the FD6818 band table (hardware-dm32.md 8.3). Keep these last
	{ 16000000, 65000000, false },
	{ 174000000, 400000000, false },
	{ 480000000, 740000000, false },
#endif
};

// The power levels, per band (power_levels.h, hardware-dm32.md 11.4: set with a wattmeter). The lower four are the same
// on both bands, the top is the high calibration row
static const char *const power_names[] = { "500mW", "1W", "2.5W", "5W", "8W" };
static const char *const power_names_vhf[] = { "500mW", "1W", "2.5W", "5W", "9W" };
_Static_assert(sizeof(power_names) / sizeof(power_names[0]) == DM32_POWER_LEVELS &&
	       sizeof(power_names_vhf) / sizeof(power_names_vhf[0]) == DM32_POWER_LEVELS,
	       "a name for each level of power_levels.h");
static const board_power_band_t power_bands[] = {
	{ 136000000u, 174000000u, power_names_vhf },
	{ 400000000u, 480000000u, power_names },
};

// docs/ux/information-architecture.md 7.1 (the DM-32 has no top key; SK1 / SK2 are the side keys below the PTT)
static const keymap_entry_t keymap[] = {
	{ KEY_GREEN, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_RED, ACT_BACK, ACT_BACK, false, false, 0 },
	{ KEY_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 },
	{ KEY_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ KEY_LEFT, ACT_NAV_LEFT, ACT_USER_1, false, true, 0 },
	{ KEY_RIGHT, ACT_NAV_RIGHT, ACT_USER_4, false, true, 0 },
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
	{ KEY_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_SK2, ACT_AB, ACT_USER_2, false, false, 0 },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};

// Reassignable in Settings > Keys and the codeplug (core/input/keyassign.h): the side keys top to bottom
static const uint8_t side_keys[] = { KEY_SK1, KEY_SK2 };
static const char *const side_key_names[] = { "SK1", "SK2" };
// The arrows left and right of the 4-way key are printed P1 and P2: programmable on Home, arrows in the menus
static const uint8_t home_keys[] = { KEY_LEFT, KEY_RIGHT };
static const char *const home_key_names[] = { "P1", "P2" };

// The support info (docs/spec/support-info.md 2): the FD6818 set-up start-up found (hardware-dm32.md 8.10: A the classic
// RF section, B the newer one, "no lock" neither); the HR_C7000 is the MCU line
static bool hw_line(uint8_t i, uint8_t *role, char *buf, uint8_t len)
{
	if (i != 0) {
		return false;
	}
	char s = dm32_rf_setup();
	*role = BOARD_HW_RF;
	str_copy(buf, len, s == 'A' ? "FD6818 set-up A" : s == 'B' ? "FD6818 set-up B" : "FD6818 no lock");
	return true;
}

const board_t board = {
	.name = "DM-32UV",
	.caps = CAP_KEYPAD | CAP_ENCODER | (CONFIG_GPS ? CAP_GPS : 0) | (CONFIG_DMR ? CAP_DMR | CAP_BEEP_NOT_ON_AIR : 0) |
		(CONFIG_AM_RX ? CAP_AM_RX : 0) | (CONFIG_BCAST_FM ? CAP_BCAST_FM : 0),
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
#if CONFIG_RX_EXT
	.rx_ext_count = 3,
	.rx_ext_on = &rx_ext_on,
#endif
	.power_count = sizeof(power_names) / sizeof(power_names[0]),
	.power_names = power_names,
	.power_bands = power_bands,
	.power_band_count = sizeof(power_bands) / sizeof(power_bands[0]),
	.power_default = 1,	// 1 W
	.display = &dm32_display,
	.input = &dm32_input,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
	.side_keys = side_keys,
	.side_key_names = side_key_names,
	.side_key_count = sizeof(side_keys),
	.home_keys = home_keys,
	.home_key_names = home_key_names,
	.home_key_count = sizeof(home_keys),
	.radio = &dm32_radio,
	.power = &dm32_power,
	.flash = &hrc_flash_spi0,
#if CONFIG_DIAG
	.diag_line = dm32_diag_line,
	.diag_reset = dm32_diag_reset,
#endif
#if CONFIG_DEBUGLINK
	.view_line = dm32_view_line,
#endif
#if CONFIG_DMR
	.dmr = &hrc_dmr,
	.audio = &hrc_audio_pcm,
	.vocoder = &hrc_vocoder,
#if CONFIG_AIR
	.air = &hrc_air,		// the physical layer and the receive copy (modem-hrc7000.md 10)
	.baseband = &hrc_baseband,
#endif
#endif
#if CONFIG_APRS_AFSK
	.afsk = &hrc_afsk,
#endif
#if CONFIG_HOSTLINK
	.host_port = &hrc_host_uart_stream,
#endif
#if CONFIG_NET_PPP
	.netif = &hostlink_ppp_netif,	// IPv4 over PPP on the programming cable's UART (docs/spec/ppp.md)
#endif
#if CONFIG_GPS
	.gps = &hrc_gps,	// CAP_GPS: the module is fitted, but say so only once it has been heard
#endif
	.system = &hrc_system,
	.chip_reg = dm32_chip_reg,
	.hw_line = hw_line,
#if CONFIG_BCAST_FM
	.bcast = &rda5807m_hal,
#endif
};

static SemaphoreHandle_t lcdbus;

void dm32_lcdbus_lock(void)
{
	if (lcdbus != NULL) {
		xSemaphoreTakeRecursive(lcdbus, portMAX_DELAY);
	}
}

void dm32_lcdbus_unlock(void)
{
	if (lcdbus != NULL) {
		xSemaphoreGiveRecursive(lcdbus);
	}
}

// docs/spec/hardware-dm32.md 5.1: IO mux, pulls, directions and levels. The power latch is driven high before
// anything else so the radio stays on when the knob's own supply path lets go
static void io_init(void)
{
	hrc_pin_out(PIN_POWER_LATCH, true);

	IO_DIPLEX0 = 0xFFFDFD80u;			// JTAG, I2C0, UART1 RXD, PWM0; PTA7/8 GPIO
	IO_DIPLEX1 = 0xFFFFFE07u | 0x38000000u;		// SPI0 to the data flash; CS0 and the rest GPIO
	IO_DIPLEX2 = 0x0FC80100u;			// LCD bus GPIO until the display takes it; ADC B/C, DAC B/C analog
	IOMGR_REN0 = 0xFFFBFFEFu & 0xFEFFFFFFu;
	IOMGR_REN1 = 0x00FFFFFFu;
	IOMGR_REN2 = 0x0FFFFF70u | 0x0C000000u;

	// Outputs at their safe levels: transmitter and receivers off, speaker muted, chip selects high
	hrc_pin_out(PIN_FLASH_CS, true);
	hrc_pin_out(PIN_FD_CS, true);
	hrc_pin_out(PIN_FD_CLK, false);
	hrc_pin_out(PIN_UHF_PA, false);
	hrc_pin_out(PIN_VHF_PA, false);
	hrc_pin_out(PIN_UHF_LNA, false);
	hrc_pin_out(PIN_VHF_LNA, false);
	hrc_pin_out(PIN_MIC_PATH, true);
	hrc_pin_out(PIN_SPK_SOURCE, false);	// the codec until FM receive opens the squelch
	hrc_pin_out(PIN_AMP_EN, false);
	hrc_pin_out(PIN_LED_RED, false);
	hrc_pin_out(PIN_LED_GREEN, false);
	hrc_pin_out(PIN_KEY_BACKLIGHT, false);
	hrc_pin_out(PIN_LCD_BACKLIGHT, false);
	hrc_pin_out(PIN_GPS_POWER, !GPS_POWER_ON_LEVEL);	// GPS off until something wants it
	hrc_pin_out(PIN_LCD_RESET, true);
	hrc_pin_out(PIN_LCD_RD, true);
	for (uint8_t r = 0; r < KEY_ROWS; r++) {
		hrc_pin_out((uint8_t)(PIN_KEY_ROW0 + r), true);	// rows idle high
	}
	hrc_pin_out(PIN_LCD_DB6, false);

	// Inputs, all without interrupts (the old port enabled GPIO B interrupts on every input: spec 16 #9)
	hrc_pin_in(PIN_POWER_SWITCH);
	hrc_pin_in(PIN_PTT);
	for (uint8_t c = PIN_KEY_COL1; c <= PIN_KEY_COL4; c++) {
		hrc_pin_in(c);
	}
	hrc_pin_in(PIN_ENC_A);
	hrc_pin_in(PIN_ENC_B);
	hrc_pin_in(PIN_FD_GPIO0);
	hrc_pin_in(PIN_FD_GPIO1);
	hrc_pin_in(PIN_FD_DATA);
}

// Transmitter off from any context (board.h, docs/spec/crash-log.md 8; hardware-dm32.md 5): both PA selects and the PA
// drive (DAC B to 0, powered down). RAM code, register writes only. The FD6818 may still be set to transmit (its bus is
// a bit-banged transaction): with the PA selects off its output reaches no keyed PA, and the next start sets it up again
HRC_RAMFUNC void board_rf_safe(void)
{
	hrc_pin_force(PIN_UHF_PA, false);
	hrc_pin_force(PIN_VHF_PA, false);
	DAC_DATA_B = 0;
	DAC_PD_CTRL |= DAC_B_OFF;
}

void board_early_init(void)
{
	io_init();
}

// Everything the core stores lives above the write floor (hardware-dm32.md 10.1): the open-firmware codeplug's 64 KB
// "EEPROM" image at 0x700000, a decoded calibration copy from other firmware left alone at 0x710000, the settings ring
// and the sector journal after it, optional satellite snapshots at 0x71B000..0x71DFFF, the stub write-test sectors at
// 0x71E000..0x71FFFF, the 1 MB open-firmware "flash" image at 0x720000 with room above it for the DMR ID database, the
// native codeplug in the last 1 MB. The factory calibration is read only, so the open-firmware CPS gets no calibration window
static const hal_flash_map_t flash_map = {
	.settings_addr = 0x711000u,
	.settings_size = 0x008000u,	// 8 sectors
	.journal_addr = 0x719000u,	// 2 sectors
	.satellite_addr = CONFIG_SATELLITE_TLE ? 0x71B000u : 0u,
	.satellite_size = CONFIG_SATELLITE_TLE ? 0x003000u : 0u,	// 3 sectors; 8 KB remains for the stub write test
	.openfw_eeprom = 0x700000u,
	.openfw_flash = 0x720000u,
	// With the flash CJK face, the open-firmware area stops at the 14 MB mark the DMR ID database may reach
	// (as on the STM32 radios) and the face takes the room between it and the native codeplug
	.openfw_end = CONFIG_CJK_FONT_FLASH ? 0xE00000u : 0xF00000u,
	.calibration_addr = 0,
	.calibration_size = 0,
	.native_addr = 0xF00000u,
	.native_size = 0x100000u,
	.cjk_font_addr = CONFIG_CJK_FONT_FLASH ? 0xE00000u : 0u,	// core/ui/cjk_font.h, docs/spec/ui.md 2.5
	.cjk_font_size = CONFIG_CJK_FONT_FLASH ? 0x0A5000u : 0u,
};
static const hrc_flash_cfg_t flash_cfg = {
	.cs_pin = PIN_FLASH_CS,
	.write_floor = 0x700000u,	// hardware-dm32.md 10.1
	.map = &flash_map,
};

#if CONFIG_GPS
// The ATGM336H on UART1; PTA9 is UART1's RXD from io_init
static const hrc_gps_cfg_t gps_cfg = {
	.uart_base = UART1_BASE,
	.irq = IRQ_UART1,
	.power_pin = PIN_GPS_POWER,
	.power_on_level = GPS_POWER_ON_LEVEL,
};
#endif

#if CONFIG_BCAST_FM
// The RDA5807M on PTA25 / PTA26 (hardware-dm32.md 8.7): no enable line is known; its audio is assumed to reach the
// amplifier as on the other FD6818 radio (bring-up B4)
static const hrc_bcast_cfg_t bcast_cfg = {
	.sda_pin = PIN_BCAST_SDA, .scl_pin = PIN_BCAST_SCL,
	.enable_pin = HRC_BCAST_NO_PIN,
	.audio_path = dm32_bcast_audio,
};
#endif

void board_init(void)
{
	hrc_flash_spi0_configure(&flash_cfg);
	lcdbus = xSemaphoreCreateRecursiveMutex();
	dm32_power.init();
	dm32_flash.init();
	bf_cal_load(&hrc_flash_spi0, 0x710000u);	// other firmware may keep a decoded copy there
#if CONFIG_GPS
	hrc_gps_init(&gps_cfg);
#endif
#if CONFIG_BCAST_FM
	hrc_bcast_init(&bcast_cfg);
#endif
}

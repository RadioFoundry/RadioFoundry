// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// TYT MD-9600 / Retevis RT90: board descriptor, clocks, reset-time pin levels, key map, the SPI2 lock
// (docs/spec/hardware-md9600.md)
#include "board.h"
#include "config.h"
#include "md9600.h"
#include "spi_flash/spi_flash.h"
#include "pins.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "app/rtos_static.h"
#include "ui/fmt.h"
#include "hrc/dmr_glue.h"
#include "hrc/vocoder.h"
#include "gps_uart/gps_uart.h"
#if CONFIG_USB
#include "usb/usb_device.h"
#include "usb/usb_ncm.h"
#endif
#if CONFIG_NET_PPP
#include "hostlink/hostlink_ppp.h"
#endif

// Both bands on every revision (hardware-md9600.md 5.1, unverified). Transmit stays refused in radio_md9600.c until
// the revision is confirmed and the PA calibration is read
static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
};

// The power levels, per band: three parts of the lowest factory PA row, then the rows, named by what they put out
// mid-band (hardware-md9600.md 5.6)
static const char *const power_names[] = { "1W", "2.5W", "5W", "10W", "15W", "25W", "35W" };
static const char *const power_names_vhf[] = { "1W", "2.5W", "5W", "10W", "20W", "25W", "40W" };
_Static_assert(sizeof(power_names) / sizeof(power_names[0]) == MD9600_POWER_LEVELS &&
	       sizeof(power_names_vhf) / sizeof(power_names_vhf[0]) == MD9600_POWER_LEVELS,
	       "a name for each level of rfcal_md9600.c");
// The five levels before (UHF 100 mW, 1, 5, 25, 45 W; VHF 250 mW, 1, 5, 25, 50 W) as the nearest of these, for the
// channels saved under them (board_t.power_legacy)
static const uint8_t power_legacy[5] = { 0, 0, 2, 5, 6 };
static const board_power_band_t power_bands[] = {
	{ 136000000u, 174000000u, power_names_vhf },
	{ 400000000u, 480000000u, power_names },
};

// docs/ux/information-architecture.md 7.4 on the front panel (hardware-md9600.md 9.1): Enter and Back, P1 / P2 as
// QUICK / CONTEXT, Up / Down, P3 monitor, P4 talk target, the orange key a user key. The encoder sends ENC_STEP. The
// power key isn't in the map: power_md9600.c watches it. The hand mic's keypad (9.3): digits, * and # as QUICK and
// CONTEXT, its up / down as the panel's, A and B user keys, C monitor, D talk target, A/B between channel and VFO (the
// roles of A-D and A/B are a proposal, unverified)
static const keymap_entry_t keymap[] = {
	{ KEY_ENTER, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_BACK, ACT_BACK, ACT_BACK, false, false, 0 },
	{ KEY_P1, ACT_QUICK, ACT_QUICK, false, false, 0 },
	{ KEY_P2, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ KEY_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 },
	{ KEY_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ KEY_P3, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_P4, ACT_TALK_TARGET, ACT_USER_2, false, false, 0 },
	{ KEY_ALARM, ACT_USER_3, ACT_USER_3, false, false, 0 },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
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
	{ KEY_MIC_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 },
	{ KEY_MIC_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ KEY_MIC_A, ACT_USER_1, ACT_USER_1, false, false, 'A' },
	{ KEY_MIC_B, ACT_USER_4, ACT_USER_4, false, false, 'B' },
	{ KEY_MIC_C, ACT_MONITOR, ACT_MONITOR, true, false, 'C' },
	{ KEY_MIC_D, ACT_TALK_TARGET, ACT_TALK_TARGET, false, false, 'D' },
	{ KEY_MIC_AB, ACT_VFO_TOGGLE, ACT_COPY_VFO, false, false, 0 },
};

// Reassignable in Settings > Keys and the codeplug (core/input/keyassign.h): P3, P4, the orange key
static const uint8_t side_keys[] = { KEY_P3, KEY_P4, KEY_ALARM };
static const char *const side_key_names[] = { "P3", "P4", "Orange" };

#if CONFIG_CPS_OPENFW
// open-firmware-cps.md 4: type 5 is the MD-9600
static uint32_t cps_radio_type(void)
{
	return 5;
}

static const hal_cps_t cps = {
	.radio_type = cps_radio_type,
	.rom_base = 0x08000000u,
	.rom_size = 1024u * 1024u,
	.security_read = stm32_spi_flash_cps_security_read,
};
#endif

// The support info (docs/spec/support-info.md 2): the modem, then the board revision driven and what chose it, and
// the start-up's IF chip read test and receiver probe (hardware-md9600.md 16): the lines of the diagnostics page
static bool hw_line(uint8_t i, uint8_t *role, char *buf, uint8_t len)
{
	if (i == 0) {
		*role = BOARD_HW_DMR;
		str_copy(buf, len, "HR_C6000");
		return true;
	}
	if (i > 2) {
		return false;
	}
	md9600_radio_diag_t rd;
	md9600_radio_diag(&rd);
	*role = BOARD_HW_BOARD;
	return md9600_rev_text(i == 1 ? 0 : 2, md9600_rev_state(), rd.probe, buf, len);
}

const board_t board = {
	.name = "MD-9600",
	// A mobile on a fixed supply: no battery. No CAP_VOLUME_POT: the knob sets the volume in the analog path only.
	// No CAP_KEYPAD: the keypad is on the hand mic, which may not have one, so text entry keeps the panel's way. The
	// GPS module is optional: board_t.gps says
	.caps = CAP_ENCODER | CAP_NO_BATTERY | (CONFIG_GPS ? CAP_GPS : 0) | (CONFIG_DMR ? CAP_DMR : 0),
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
	.power_count = sizeof(power_names) / sizeof(power_names[0]),
	.power_names = power_names,
	.power_bands = power_bands,
	.power_band_count = sizeof(power_bands) / sizeof(power_bands[0]),
	.power_default = 2,	// 5 W
	.power_legacy_count = sizeof(power_legacy),
	.power_legacy = power_legacy,
	.display = &md9600_display,
	.input = &md9600_input,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
	.side_keys = side_keys,
	.side_key_names = side_key_names,
	.side_key_count = sizeof(side_keys),
	// No * or # on the front panel: the hints name P1 and P2 instead (docs/spec/ui.md 1)
	.quick_label = "P1",
	.context_label = "P2",
	.radio = &md9600_radio,
#if CONFIG_APRS_AFSK && (CONFIG_APRS_RX || CONFIG_MD9600_TX)
	.afsk = &md9600_afsk,
#endif
#if CONFIG_DMR
	.dmr = &hrc_glue_dmr,
#if CONFIG_AIR
	.air = &hrc_glue_air,	// the HR_C6000 physical layer mode (hrc6000_air.c)
	.baseband = &md9600_copy,	// its FM copy (hrc6000_air.c), the soft modem's input
#endif
	.audio = &md9600_audio,
	.vocoder = &stm32_vocoder,
#if CONFIG_AUDIO_PROBE || MD9600_FM_RX_TAP
	.audio_tap = &md9600_audio_tap,
#endif
#endif
#if CONFIG_GPS
	.gps = &stm32_gps,
#endif
	.power = &md9600_power,
	.flash = &stm32_spi_flash,
	.hw_line = hw_line,
#if CONFIG_DIAG
	.diag_line = md9600_diag_line,
	.diag_reset = md9600_diag_reset,
#endif
#if CONFIG_DEBUGLINK
	.view_line = md9600_view_line,
#endif
#if CONFIG_USB
	.host_port = &usb_cdc_stream,
#if CONFIG_NET_PPP
	.netif = &hostlink_ppp_netif,	// PPP on the USB serial port, the network adapter under it (board_init)
#elif CONFIG_USB_NETWORK
	.netif = &usb_ncm_netif,
#endif
#endif
	.system = &stm32_system,
#if CONFIG_CPS_OPENFW
	.cps = &cps,
#endif
	.hwopts = md9600_hwopts,
	.hwopt_count = MD9600_HWOPT_COUNT,
};

// hardware-md9600.md 1.2: an 8 MHz HSE; SYSCLK 72 MHz from a 2 MHz PLL input (M 4, N 72, P 2), USB 48 MHz (Q 3),
// APB1 36 MHz, APB2 72 MHz: the platform's usual plan
// Its own clock table, at 72 MHz only: its timers, buses and ADC rates are not checked at another profile
#if STM32_SYSCLK_MHZ != 72
#error "STM32_SYSCLK_MHZ: this board runs only the 72 MHz profile (docs/build-config.md)"
#endif
static const stm32_clock_t clock_crystal = {
	.hse_hz = 8000000,
	.hse_bypass = false,
	.pll_m = 4,
	.pll_n = 72,
	.pll_p = RCC_PLLP_DIV2,
	.pll_q = 3,
	.ahb_div = RCC_SYSCLK_DIV1,
	.apb1_div = RCC_HCLK_DIV2,
	.apb2_div = RCC_HCLK_DIV1,
	.flash_latency = FLASH_LATENCY_3,
	.lse = true,
};

// SPI2's owner: the flash driver and the display, each for one transfer. A plain mutex: no holder takes it twice, and
// the recursive one's extra frame put the UI task over its stack (flash read under a list draw)
static SemaphoreHandle_t spi2_lock;

void md9600_spi2_lock(void)
{
	if (spi2_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTake(spi2_lock, portMAX_DELAY);
	}
}

void md9600_spi2_unlock(void)
{
	if (spi2_lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGive(spi2_lock);
	}
}

// SPI2 for the flash and the LCD: mode 3, PCLK1 36 MHz / 2 = 18 MHz (hardware-md9600.md 12.1). Both chip selects high
// first
void md9600_spi2_init(void)
{
	static bool done;
	if (done) {
		return;
	}
	done = true;
	PIN_OUT(PIN_FLASH_CS, true);
	PIN_OUT(PIN_LCD_CS, true);
	stm32_pin_af(PIN_PORT(PIN_FLASH_SCK), PIN_MASK(PIN_FLASH_SCK) | PIN_MASK(PIN_FLASH_MISO) | PIN_MASK(PIN_FLASH_MOSI),
		     GPIO_AF5_SPI2, false, GPIO_NOPULL);
	stm32_spi_master_init(SPI2, true, true, 0);
}

// Levels before anything else runs (hardware-md9600.md 2.6): every transmitter supply, the PA loop and the receivers
// off, the HR_C6000 powered down, chip selects high, the amplifier muted. Power_Control (the RF and audio sections)
// stays off until the radio code powers the receivers. PE15 (the AK2365A reset on V1-V4, unknown on V5) is left an
// input until the revision is known; PA13 / PA14 (SWD) are taken by radio_md9600.c
static void reset_levels(void)
{
	PIN_OUT(PIN_APC_EN, false);
	PIN_OUT(PIN_T5_V, false);
	PIN_OUT(PIN_T5_U, false);
	PIN_OUT(PIN_POWER, false);
	PIN_OUT(PIN_C5_U, false);
	PIN_OUT(PIN_C5_V, false);
	PIN_OUT(PIN_VCO_U, true);	// receive VCOs
	PIN_OUT(PIN_VCO_V, true);
	PIN_OUT(PIN_MOD_SW, false);

	PIN_OUT(PIN_C6000_PWD, true);
	PIN_OUT(PIN_C6000_CS, true);
	PIN_OUT(PIN_C6000_CLK, false);
	PIN_OUT(PIN_C6000_MOSI, false);
	PIN_OUT(PIN_C6000_VCS, true);

	PIN_OUT(PIN_PLL_CS_V, true);
	PIN_OUT(PIN_PLL_CS_U, true);
	PIN_OUT(PIN_PLL_DATA, false);
	PIN_OUT(PIN_PLL_CLK, false);
	PIN_OUT(PIN_IF_CS_V, true);
	PIN_OUT(PIN_IF_CS_U, true);
	PIN_OUT(PIN_IF_DATA, false);
	PIN_OUT(PIN_IF_CLK, false);

	PIN_OUT(PIN_AF_MUTE, true);
	PIN_OUT(PIN_FM_MUTE, false);
	PIN_OUT(PIN_FM_SW, false);
	PIN_OUT(PIN_AF_BAND, false);
	// The tone line released (open drain high): driven low it pulls the reference oscillator (hardware-md9600.md 2.6)
	stm32_pin_out(PIN_PORT(PIN_TONE_PWM), PIN_MASK(PIN_TONE_PWM), true, true);
	PIN_OUT(PIN_BEEP_PWM, false);
	PIN_OUT(PIN_BACKLIGHT, false);
	PIN_OUT(PIN_MIC_GPS_POWER, false);	// hand mic and GPS: off through the standby wait, on in board_init

	PIN_OUT(PIN_FLASH_CS, true);
	PIN_OUT(PIN_LCD_CS, true);
	PIN_OUT(PIN_LCD_A0, false);
	PIN_OUT(PIN_LCD_RST, false);
}

// Before the ROM bootloader entry (stm32_sysboot_check): the same safe levels as at power-up
void board_sysboot_prepare(void)
{
	reset_levels();
}

// Transmitter off from any context (board.h, docs/spec/crash-log.md 8; hardware-md9600.md 2.6): the PA power loop
// (APC_EN) and both transmitter supplies (T5_V, T5_U) off, both receive VCOs selected, and the PA reference DAC (DAC2)
// to 0 when its clock is on. Register writes only. The synthesizers and the HR_C6000 are left as they are (a bus
// transaction each); with T5 off their output reaches no powered PA. The backlight and the rest stay, so the stub's
// banner stays readable
void board_rf_safe(void)
{
	stm32_pin_force(PIN_PORT(PIN_APC_EN), PIN_MASK(PIN_APC_EN), false);
	stm32_pin_force(PIN_PORT(PIN_T5_V), PIN_MASK(PIN_T5_V), false);
	stm32_pin_force(PIN_PORT(PIN_T5_U), PIN_MASK(PIN_T5_U), false);
	stm32_pin_force(PIN_PORT(PIN_VCO_U), PIN_MASK(PIN_VCO_U), true);
	stm32_pin_force(PIN_PORT(PIN_VCO_V), PIN_MASK(PIN_VCO_V), true);
	if (RCC->APB1ENR & RCC_APB1ENR_DACEN) {
		DAC1->DHR12R2 = 0;
	}
}

void board_early_init(void)
{
	reset_levels();
	if (!stm32_clock_init(&clock_crystal)) {
		// A crystal is the expected part (hardware-md9600.md 1.2); an oscillator fed in needs bypass mode. Try that
		// before staying on HSI (no USB there)
		stm32_clock_t bypass = clock_crystal;
		bypass.hse_bypass = true;
		(void)stm32_clock_init(&bypass);
	}
	md9600_standby_check();		// switched off: wait here for the power key
}

void board_init(void)
{
	PIN_WRITE(PIN_MIC_GPS_POWER, true);	// switched on: hand mic and GPS powered while the radio runs (latch drops it)
	spi2_lock = RTOS_MUTEX();
	md9600_power.init();
	md9600_flash_init();
	md9600_cal_load();
#if CONFIG_NET_PPP && CONFIG_USB_NETWORK
	hostlink_ppp_set_usb(&usb_ncm_netif);
#endif
	md9600_radio_early();
#if CONFIG_GPS
	md9600_gps_init();
#endif
}

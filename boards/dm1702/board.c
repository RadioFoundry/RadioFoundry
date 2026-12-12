// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Baofeng DM-1702 / DM-X: board descriptor of the bring-up image (docs/spec/hardware-dm1702.md).
//
// Only the measured pins are driven (hardware-dm1702.md 7, 14.5; pins.h): USB, the display on the FSMC with its
// backlight (display_dm1702.c), the keypad's PA6/PD2/PD3 strobes, with the return lines on the display's data lines
// (input_dm1702.c), and the two-color LED on PE0/PE1; PTT is read, and PA1 in analog mode for the battery
// (power_dm1702.c), with PE13 high for the volume pot; FM receive on the AT1846S and the HR_C6000, with the receive
// path and the speaker amplifier (radio_dm1702.c, c6000_dm1702.c). Nothing else is touched: a wrong guess could key
// the transmitter or fight another driver. The data flash holds the settings above a write floor (flash_dm1702.c).
// The transmitter is a placeholder, and every band is receive only, so the core never asks to transmit. Each one is replaced
// by the real driver as its wiring is traced (hardware-dm1702.md 12); config.mk lists what isn't written.
//
// The first boot (hardware-dm1702.md 14.2): the clocks from a measured HSE (or the HSI without one), then USB on the
// pins the chip fixes (platform/stm32f4/usb.c; USB_PINS picks the core), and the debug link over it. The display probe
// image (LCD_PROBE=y) runs the probe before the display driver (display_dm1702.c). The MCU's own flash is never
// written: the build has no flash stub entry (config.mk), the only code that programs it. The data flash is written
// only above its write floor (flash_dm1702.c).
#include "board.h"
#include "dm1702.h"
#include "config.h"
#include "platform.h"
#include "pins.h"
#include "spi_flash/spi_flash.h"
#if CONFIG_GPS
#include "gps_uart/gps_uart.h"
#endif
#include "hrc/dmr_glue.h"
#if CONFIG_APRS_AFSK
#include "hrc_afsk/hrc_afsk.h"
#endif
#include "hrc/vocoder.h"
#include "FreeRTOS.h"
#include "semphr.h"
#if CONFIG_DEBUGLINK
#include "debuglink/dl_fmt.h"
#endif
#if DM1702_LCD_PROBE
#include "fsmc_lcd_probe/fsmc_lcd_probe.h"
#endif
#if CONFIG_USB
#include "usb/usb_device.h"
#include "usb/usb_ncm.h"
#endif
#if CONFIG_NET_PPP
#include "hostlink/hostlink_ppp.h"
#endif

// --- Display and keypad (display_dm1702.c, input_dm1702.c): they share the FSMC data lines D0-D7 ---
// The LCD bus lock: every display burst and every key scan holds it, so a scan never borrows the lines mid-transfer.
// Recursive, and a no-op before board_init creates it

static SemaphoreHandle_t lcdbus;

void dm1702_lcdbus_lock(void)
{
	if (lcdbus != NULL) {
		xSemaphoreTakeRecursive(lcdbus, portMAX_DELAY);
	}
}

void dm1702_lcdbus_unlock(void)
{
	if (lcdbus != NULL) {
		xSemaphoreGiveRecursive(lcdbus);
	}
}

// The orange top key, the stock firmware's alarm key: short = power level (user key 3); held 1.5 s = emergency where
// it is built, else speak status (the power level key's roles, docs/user/23-radios.md)
#if CONFIG_DMR_EMERGENCY
#define TOP_LONG	ACT_EMERGENCY
#else
#define TOP_LONG	ACT_USER_3
#endif

// docs/ux/information-architecture.md 7.6: MENU selects, BACK goes back, * and # are the quick and context keys
static const keymap_entry_t keymap[] = {
	{ KEY_MENU, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_BACK, ACT_BACK, ACT_BACK, false, false, 0 },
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
	// The side keys under PTT, as on other handhelds: monitor while held, A/B (long: user 2); reassignable below
	{ KEY_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_SK2, ACT_AB, ACT_USER_2, false, false, 0 },
	{ KEY_TOP, ACT_USER_3, TOP_LONG, false, false, 0 },
	// PTT keys only in a TX=y image (the bands, radio_dm1702.c); the default image's bands are receive only
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};

// Reassignable in Settings > Keys (core/input/keyassign.h): the side keys top to bottom, then the top key
static const uint8_t side_keys[] = { KEY_SK1, KEY_SK2, KEY_TOP };
static const char *const side_key_names[] = { "SK1", "SK2", "Orange" };

// --- Radio: FM receive on the AT1846S (radio_dm1702.c) ---


// --- Power: the LED, the battery reading and the volume pot (power_dm1702.c); latch unknown (hardware-dm1702.md 12
// items 9 and 10) ---

// --- Data flash: the W25Q128 on SPI1, our areas at the top of the chip above a write floor (flash_dm1702.c) ---

#if CONFIG_CPS_OPENFW
// The open-firmware CPS's view of the radio (open-firmware-cps.md). No radio type of its own: the radio reports 6, the
// UV380 family, whose STM32 mapping the flash map follows (the flash image 0x20000 above the EEPROM image) and which
// qdmr's UV380 driver programs. Area 5 is the whole MCU flash from 0x08000000, as on the other STM32 radios, so a
// backup reads it whole (vendor bootloader and configuration block included; reads only). Area 10: the W25Q128's
// security registers. No calibration window (hal_flash_map_t): the stock calibration stays in the stock codeplug
static const hal_cps_t cps = {
	.radio_type = NULL,
	.rom_base = 0x08000000u,
	.rom_size = 1024u * 1024u,
	.security_read = stm32_spi_flash_cps_security_read,
};
#endif


// The FCC grant's bands (hardware-dm1702.md 5): receive only, except in an image built with TX=y (board.mk,
// radio_dm1702.c)
#ifndef DM1702_TX
#define DM1702_TX	0
#endif
static const band_t bands[] = {
	{ 136000000, 174000000, DM1702_TX },
	{ 400000000, 470000000, DM1702_TX },
};

// Each USB_PINS image names itself (board.mk, board.toml [[build_options]] board_name), so the host tools know which
// one a radio runs
#if RFOUNDRY_USB_PINS_PB14
#define BOARD_NAME	"DM-1702 PB14"
#else
#define BOARD_NAME	"DM-1702"
#endif

#if CONFIG_DEBUGLINK
// The board view: the key scan's raw reads (keypad=<idle>,<pa6>,<pd2>,<pd3>, a closed key as 1, bit n = Dn), how long
// the panel took to answer at start-up (lcd.wait_ms, in how many resets), the battery reading to calibrate the
// divider against a meter (battery.adc: PA1's and VREFINT's raw 12-bit averages; battery.pin_mv: PA1 in mV, the
// battery's mV through the uncalibrated divider and the divider x 1000), the display probe's keys (lcd.*) in the
// probe image, then the clock keys the first boot found, which a full reply cuts first
static bool view_line(uint8_t i, char *buf, uint8_t len)
{
	if (i == 0) {
		uint8_t idle, a, b, c;
		dm1702_keypad_raw(&idle, &a, &b, &c);
		dl_fmt(buf, len, "keypad=%02x,%02x,%02x,%02x", idle, a, b, c);
		return true;
	}
	if (i == 1) {
		uint32_t ms;
		uint8_t tries;
		dm1702_lcd_wait(&ms, &tries);
		dl_fmt(buf, len, "lcd.wait_ms=%lu,tries=%u", (unsigned long)ms, (unsigned)tries);
		return true;
	}
	if (i == 2) {
		uint8_t count;
		const uint8_t (*ids)[3] = dm1702_lcd_ids(&count);
		size_t used = dl_fmt(buf, len, "lcd.ids=");
		for (uint8_t k = 0; k < count && used + 8 < len; k++) {
			used += dl_fmt(buf + used, len - used, "%s%02x%02x%02x", k ? "," : "", ids[k][0], ids[k][1],
				       ids[k][2]);
		}
		return true;
	}
	if (i == 3 || i == 4) {
		uint16_t raw, vrefint;
		dm1702_battery_raw(&raw, &vrefint);
		if (i == 3) {
			dl_fmt(buf, len, "battery.adc=%u,vrefint=%u", (unsigned)raw, (unsigned)vrefint);
		} else {
			uint32_t pin_mv = dm1702_battery_pin_mv(raw, vrefint);
			dl_fmt(buf, len, "battery.pin_mv=%lu,mv=%lu,div_x1000=%lu", (unsigned long)pin_mv,
			       (unsigned long)(pin_mv * DM1702_BATT_DIV_X1000 / 1000u),
			       (unsigned long)DM1702_BATT_DIV_X1000);
		}
		return true;
	}
	if (i == 5) {
		uint8_t level;
		(void)dm1702_rf_diag(&level);
		dl_fmt(buf, len, "volume.adc=%u,pct=%d,level=%u,vox_pa3=%u", (unsigned)dm1702_volume_raw(),
		       (int)dm1702_power.volume(), (unsigned)level, (unsigned)dm1702_vox_raw());
		return true;
	}
	if (i == 6) {
		uint8_t level;
		const dm1702_rf_diag_t *d = dm1702_rf_diag(&level);
		dl_fmt(buf, len, "rf.id=%04x,hz=%lu,rssi=%u,noise=%u,flags=%04x,pb1=%u,amp=%u,c6000=%u,errors=%lu",
		       (unsigned)d->id, (unsigned long)d->hz, (unsigned)d->rssi, (unsigned)d->noise, (unsigned)d->flags,
		       (unsigned)d->pb1, (unsigned)d->amp, (unsigned)d->c6000_ok,
		       (unsigned long)d->errors);
		return true;
	}
	if (i == 7) {
		uint8_t level;
		const dm1702_rf_diag_t *d = dm1702_rf_diag(&level);
		dl_fmt(buf, len, "tx.built=%u,cal=%s,cal_addr=0x%lx,dac=%u,keys=%lu,bursts=%lu,skipped=%lu,unarmed=%lu",
		       (unsigned)DM1702_TX, d->cal_addr == 0 ? "none" : d->cal_why != NULL ? d->cal_why : "ok",
		       (unsigned long)d->cal_addr, (unsigned)d->tx_dac, (unsigned long)d->tx_keys,
		       (unsigned long)d->dmr_keyed, (unsigned long)d->dmr_skipped, (unsigned long)d->dmr_unarmed);
		return true;
	}
	uint8_t n = 8;
#if DM1702_MIC_PCM
	if (i == n) {
		// VOX's meter on the mic PCM: level 0-100, the last 20 ms half's peak, halves measured, running. Reading
		// this line doesn't start it; mic_level() (VOX, the features view's vox.level) does
		uint8_t lvl;
		uint16_t pk;
		uint32_t halves;
		bool on;
		dm1702_mic_stats(&lvl, &pk, &halves, &on);
		dl_fmt(buf, len, "mic.level=%u,peak=%u,halves=%lu,on=%u", (unsigned)lvl, (unsigned)pk,
		       (unsigned long)halves, (unsigned)on);
		return true;
	}
	n++;
#endif
#if CONFIG_APRS_AFSK
	if (i == n) {
		uint32_t smp, bad, max_us;
		stm32_hrc_afsk_stats(&smp, &bad, &max_us);
		dl_fmt(buf, len, "afsk.samples=%lu,failed=%lu,max_us=%lu", (unsigned long)smp, (unsigned long)bad,
		       (unsigned long)max_us);
		return true;
	}
	n++;
#endif
#if DM1702_LCD_PROBE
	for (uint8_t k = 2; stm32_fsmc_lcd_probe_view_line(k, buf, len); k++, n++) {
		if (n == i) {
			return true;
		}
	}
#endif
	return false;
}
#endif

// The grant's two levels (hardware-dm1702.md 5)
static const char *const power_names[] = { "1W", "5W" };

const board_t board = {
	.name = BOARD_NAME,
	// CAP_GPS: the GPS variant; board_t.gps says whether this one has the module (gps_dm1702.c)
	// CAP_BEEP_NOT_ON_AIR: the HR_C6000 mixes the PCM path into the voice it sends, so the talk permit plays before keying
	.caps = CAP_KEYPAD | (CONFIG_GPS ? CAP_GPS : 0) | (CONFIG_DMR ? CAP_DMR | CAP_BEEP_NOT_ON_AIR : 0),
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
	.power_count = sizeof(power_names) / sizeof(power_names[0]),
	.power_names = power_names,
	.power_default = 0,
	.display = &dm1702_display,
	.input = &dm1702_input,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
	.side_keys = side_keys,
	.side_key_names = side_key_names,
	.side_key_count = sizeof(side_keys),
	.radio = &dm1702_radio,
#if CONFIG_CPS_OPENFW
	.cps = &cps,
#endif
#if CONFIG_DMR
	.dmr = &stm32_hrc_dmr,	// the shared slot engine; transmit keyed by the board (radio_dm1702.c)
	.vocoder = &stm32_vocoder,
#if CONFIG_AIR
	.air = &stm32_hrc_air,	// the HR_C6000 physical layer mode (hrc6000_air.c): P25, NXDN
	.baseband = &dm1702_copy,	// the HR_C6000's FM copy (radio_dm1702.c), the soft modem's input
#endif
	.diag_line = stm32_hrc_dmr_stats_line,	// the slot engine's counters (bring-up: interrupts, bursts, CC, sync)
	.diag_reset = stm32_hrc_dmr_stats_reset,
#endif
#if CONFIG_DMR
	.audio = &dm1702_audio,	// beeps and DMR voice (audio_dm1702.c; the shared I2S driver is built with DMR)
#endif
#if CONFIG_APRS_AFSK
	.afsk = &dm1702_afsk,	// transmit through the HR_C6000's MOD1 offset, receive through its FM copy (radio_dm1702.c)
#endif
#if CONFIG_AUDIO_PROBE
	.audio_tap = &dm1702_audio_tap,	// the audio probe only: the codec's I2S input and its registers
#endif
	.chip_reg = dm1702_i2c_reg,	// I2C on PB6/PB7 and the AT1846S's bus, page = address; chip 3 the HR_C6000 (i2c_dm1702.c)
	.power = &dm1702_power,
	.flash = &stm32_spi_flash,
	.system = &stm32_system,
#if CONFIG_GPS
	.gps = &stm32_gps,	// the module on PA10, its supply on PD9 (gps_dm1702.c)
#endif
#if CONFIG_USB
	.host_port = &usb_cdc_stream,	// the debug link (hardware-dm1702.md 14.2)
#if CONFIG_NET_PPP
	.netif = &hostlink_ppp_netif,	// PPP on the USB serial port
#elif CONFIG_USB_NETWORK
	.netif = &usb_ncm_netif,	// the USB network adapter (NCM) beside the serial port
#endif
#endif
#if CONFIG_DEBUGLINK
	.view_line = view_line,	// board.keypad, lcd.*, battery.*, volume.*, rf.*, tx.*, the display probe's lcd.*, then the clock keys
#endif
	// Two cells of Li-ion; the spec gives no levels for this radio, so these are our choice: low at 3.4 V a cell (about
	// 10 % left), critical at 3.2 V a cell (transmit refused). The divider they rest on is measured at two charge
	// levels (board.mk)
	.battery_low_mv = 6800,
	.battery_critical_mv = 6400,
};

// Transmitter off (board.h): nothing to do while no pin is driven. Once the PA and TX supply lines are known
// (hardware-dm1702.md 12 item 8) they go off here
void board_rf_safe(void)
{
}

// An 8 MHz HSE crystal (hardware-dm1702.md 14.1: measured against the HSI at 8.03 MHz): SYSCLK 168 MHz from a 1 MHz PLL
// input (M 8, N 336, P 2), USB 48 MHz (Q 7), APB1 42 MHz, APB2 84 MHz, as the measuring start-up ran it. No LSE: whether
// the radio has the crystal is unconfirmed (1.2), and the RTC isn't used yet
static const stm32_clock_t clock_crystal = {
	.hse_hz = 8000000,
	.hse_bypass = false,
	.pll_m = 8,
	.pll_n = 336,
	.pll_p = RCC_PLLP_DIV2,
	.pll_q = 7,
	.ahb_div = RCC_SYSCLK_DIV1,
	.apb1_div = RCC_HCLK_DIV4,
	.apb2_div = RCC_HCLK_DIV2,
	.flash_latency = FLASH_LATENCY_5,	// 168 MHz at 2.7-3.6 V (RM0090 3.5.1)
	.lse = false,
};

void board_early_init(void)
{
	if (!stm32_clock_init(&clock_crystal)) {
		// The crystal measured as one; an oscillator fed in would need bypass mode. Try that before staying on HSI
		stm32_clock_t bypass = clock_crystal;
		bypass.hse_bypass = true;
		(void)stm32_clock_init(&bypass);
	}
}

void board_init(void)
{
	lcdbus = xSemaphoreCreateRecursiveMutex();
	dm1702_rf_bus_init();
	(void)dm1702_flash_init();	// no chip: size 0, settings in RAM
	dm1702_power.init();	// the LED pins and the battery ADC scan (power_dm1702.c)
#if CONFIG_GPS
	dm1702_gps_init();	// listens for the module a few seconds (gps_dm1702.c)
#endif
}

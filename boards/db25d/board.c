// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Radioddity DB25-D PRO: board descriptor, IO mux and reset-time pin levels, key map (docs/spec/hardware-db25d.md)
#include "board.h"
#include "config.h"
#include "db25d.h"
#include "dmr_db25d.h"
#include "pins.h"
#include "platform.h"
#include "rfchip_db25d.h"
#if CONFIG_APRS_AFSK
#include "hrc_afsk.h"
#endif
#include "ui/fmt.h"
#if CONFIG_NET_PPP
#include "hostlink/hostlink_ppp.h"
#endif

#if !RFOUNDRY_HELD_STAR_QUICK
#error "set BOARD_HELD_STAR_QUICK := y in board.mk: without it the UI ignores .no_key_lock"
#endif

#if CONFIG_RX_EXT
static bool rx_ext_on;
#endif

static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
#if CONFIG_RX_EXT
	// Receive only past the rated bands, while the user turns it on: what both fitted chips cover, the BK4819 (18-660 MHz) and the FD6818. Keep these last
	{ 18000000, 136000000, false },
	{ 174000000, 400000000, false },
	{ 480000000, 660000000, false },
#endif
};

// Nominal 20 W mobile. The radio refuses TX until the PA calibration can be read (radio_db25d.c)
// Five levels from the calibration's two tables (radio_db25d.c): "L" and "H" are the tables
static const char *const power_names[] = { "L--", "L-", "L", "M", "H" };

// docs/ux/information-architecture.md 7.4 (mobile: front encoder and a few keys; the encoder push is OK). The hand
// mic adds the digits, * and # (marked down and up) and P4-P7, which send DTMF A-D while PTT is held on FM (the
// manual's DTMF A-D keys)
static const keymap_entry_t keymap[] = {
	{ KEY_ENC_PUSH, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_BE, ACT_BACK, ACT_BACK, false, false, 0 },
	{ KEY_P1, ACT_QUICK, ACT_QUICK, false, false, 0 },
	{ KEY_P2, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	{ KEY_P3, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_TONE, ACT_AB, ACT_USER_2, false, false, 0 },
	{ KEY_VOL, ACT_VOLUME, ACT_VOLUME, false, false, 0 },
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
	// The mic has no arrow keys, so * and # step Down and Up on a tap. Held, they are Quick and Context, what * and #
	// are on every keypad: this radio has no key lock (board.no_key_lock below), so the UI takes a held QUICK as the
	// Quick menu and a held CONTEXT as the talk target picker on a DMR channel and Context on any other. One hand on
	// the mic reaches everything. No key repeat on these two: a repeating key sends its long action again on every
	// tick (input_engine.c), which would reopen Quick or the picker while held
	{ KEY_MIC_STAR, ACT_NAV_DOWN, ACT_QUICK, false, false, '*' },
	{ KEY_MIC_HASH, ACT_NAV_UP, ACT_CONTEXT, false, false, '#' },
	// P4 and P5 are OK and Back so the radio can be worked one-handed from the microphone: with the digits, * and #
	// for Down and Up and P6 and P7 for Quick and Context, every key the menus need is on the mic. Both are
	// reassignable in Settings > Keys for anyone who wants the spare user slots back
	{ KEY_MIC_P4, ACT_SELECT, ACT_SELECT, false, false, 'A' },
	{ KEY_MIC_P5, ACT_BACK, ACT_BACK, false, false, 'B' },
	{ KEY_MIC_P6, ACT_QUICK, ACT_QUICK, false, false, 'C' },
	{ KEY_MIC_P7, ACT_CONTEXT, ACT_CONTEXT, false, false, 'D' },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};

#if CONFIG_CPS_OPENFW
// What the open-firmware CPS reads in the radio info (open-firmware-cps.md 4). qdmr and the CPS know no DB25-D, and the
// image layout is the STM32 radios' (flash_db25d.c), so the radio reports type 6 (open-firmware-cps.md 4) as the other HR_C7000 boards do. No
// MCU ROM area and no flash security registers: those areas are refused. The factory calibration is outside the
// image (flash_db25d.c), so there is no calibration window either
static uint32_t cps_radio_type(void)
{
	return 6;
}

static const hal_cps_t cps = {
	.radio_type = cps_radio_type,
};
#endif

// Reassignable in Settings > Keys and the codeplug (core/input/keyassign.h): the keys with a function of their own,
// which is all four of the mic's programmable keys. The menus need QUICK and CONTEXT, and the body's P1 and P2 keep
// them whatever the mic's P6 and P7 are set to, and so do the holds on the mic's * and # (the keymap)
static const uint8_t side_keys[] = { KEY_P3, KEY_TONE, KEY_MIC_P4, KEY_MIC_P5, KEY_MIC_P6, KEY_MIC_P7 };
static const char *const side_key_names[] = { "P3", "TONE", "Mic P4", "Mic P5", "Mic P6", "Mic P7" };

// The support info (docs/spec/support-info.md 2): each RF chain's part and ID register as detection read them, then the
// batch code the pair gives (hardware-db25d.md 4.8); the HR_C7000 is the MCU line
static bool hw_line(uint8_t i, uint8_t *role, char *buf, uint8_t len)
{
	sbuf_t b;
	sb_init(&b, buf, len);
	if (i < 2) {
		*role = BOARD_HW_RF;
		sb_str(&b, i == 0 ? "main " : "LO ");
		sb_str(&b, db25d_rf_chip_name(i == 1));
		sb_str(&b, " id ");
		sb_hex(&b, i == 0 ? db25d_rf_main_id() : db25d_rf_lo_id(), 4);
		return true;
	}
	if (i == 2) {
		char v[4];
		db25d_rf_variant(v);
		*role = BOARD_HW_BOARD;
		sb_str(&b, "batch ");
		sb_str(&b, v);
		return true;
	}
	return false;
}

#if !RFOUNDRY_BEEP_BEFORE_KEY
#error "set BOARD_BEEP_BEFORE_KEY := y in board.mk: without it the talk permit plays on air"
#endif

const board_t board = {
	.name = "DB25-D",
	.caps = CAP_ENCODER | CAP_NO_BATTERY | CAP_BEEP_NOT_IN_FM_TX | (CONFIG_GPS ? CAP_GPS : 0) | CAP_BEEP_NOT_ON_AIR | (CONFIG_DMR ? CAP_DMR : 0),
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
#if CONFIG_RX_EXT
	.rx_ext_count = 3,
	.rx_ext_on = &rx_ext_on,
#endif
	.power_count = sizeof(power_names) / sizeof(power_names[0]),
	.power_names = power_names,
	.power_default = 2,	// "L"
	.display = &db25d_display,
	.input = &db25d_input,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
	.side_keys = side_keys,
	.side_key_names = side_key_names,
	.side_key_count = sizeof(side_keys),
	// A mobile: nothing presses its keys in a pocket, and the hand mic is worked one-handed on the road, so the holds on
	// its * and # are Quick and Context rather than the key lock (the keymap)
	.no_key_lock = true,
	.radio = &db25d_radio,
	.chip_reg = db25d_chip_reg,
	.power = &db25d_power,
#if CONFIG_GPS
	.gps = &hrc_gps,	// CAP_GPS: the module is fitted, but say so only once it has been heard
#endif
#if CONFIG_APRS_AFSK
	.afsk = &hrc_afsk,	// through the modem's FM transmitter onto the reference (hardware-db25d.md 4.9)
#endif
#if HRC_AUDIO_TAP
	.audio_tap = &hrc_audio_tap,	// host audio (USRP) on the APRS paths
#endif
#if CONFIG_DIAG
	.diag_line = db25d_diag_line,
	.diag_reset = db25d_diag_reset,
#endif
#if CONFIG_DMR
	.dmr = &hrc_dmr,
	.audio = &db25d_audio,
	.vocoder = &hrc_vocoder,
#if CONFIG_AIR
	.air = &hrc_air,		// the physical layer and the receive copy (modem-hrc7000.md 10)
	.baseband = &db25d_copy,
#endif
#endif
#if CONFIG_HOSTLINK
	.host_port = &hrc_host_uart_stream,
#endif
#if CONFIG_NET_PPP
	.netif = &hostlink_ppp_netif,	// IPv4 over PPP on the host port's UART1 (docs/spec/ppp.md)
#endif
	.system = &hrc_system,
	.hw_line = hw_line,
#if CONFIG_NAND_STORAGE
	.flash = &nand_store_flash,
	.flash_range = &nand_store_range,
#endif
#if CONFIG_CPS_OPENFW
	.cps = &cps,
#endif
};

// IO mux: only the fields this firmware needs are changed; the rest stay as the IAP loader left them (the stock
// application never touches the JTAG bits either, 7). Bit = 1 makes a pin a GPIO, 0 gives it to its peripheral
#define DIPLEX0_UART1		((1u << 9) | (1u << 10))	// UART1 RXD / TXD
#define DIPLEX1_SPK_GPIO	((1u << 11) | (1u << 12))	// the speaker route pins as GPIOs, as the stock firmware
// PTA15, the hand mic speaker's enable, as a GPIO. The pad doubles as PWM0's output (platform/hrc7000/backlight.c),
// and this board's backlight is PWM1 on PTA16, so nothing here ever wants PWM0: set it whatever the loader left
#define DIPLEX0_SPK_MIC_GPIO	(1u << 17)
#define DIPLEX2_LCD_GPIO	(0x3Fu << 3)			// the LCD pins (PTC2-PTC7) as GPIOs, as the stock firmware
// The RF switch and supply pins as GPIOs: DIPLEX1 bits 9-18 (PTA23-PTA27, with the speaker enables' bits 11-12), 23-24
// (PTA30) and 27-29 (PTB2-PTB4); DIPLEX2 bits 22-23 (PTC18, PTC19). GPIO is the reset value, set in case a loader gave
// a pad to its peripheral: the RX and TX paths would be dead (hardware-db25d.md 3.2)
#define DIPLEX1_RF_GPIO		((0x3FFu << 9) | (3u << 23) | (7u << 27))
#define DIPLEX2_RF_GPIO		(3u << 22)
#define DIPLEX2_PTT2_GPIO	(1u << 15)			// PTC11, the hand mic PTT, as a GPIO (the reset value; set in case a loader changed it)
// PTC11's pad pull-up (IOMGR_REN1 bit 9, the LCD_DB4 pad; 0 = on). Without it the line floats with no mic in the jack
// and reads low, or picks up a level from the programming cable (hardware-db25d.md 3.3)
#define REN1_PTT2_PULLUP	(1u << 9)

// The power latch is driven high before anything else so the radio stays on once the power key is let go
static void io_init(void)
{
	hrc_pin_out(PIN_POWER_LATCH, true);

	IO_DIPLEX0 = (IO_DIPLEX0 & ~DIPLEX0_UART1) | DIPLEX0_SPK_MIC_GPIO;
	IO_DIPLEX1 |= DIPLEX1_SPK_GPIO | DIPLEX1_RF_GPIO;
	// The three DAC outputs on their pins, as the stock firmware
	IO_DIPLEX2 = (IO_DIPLEX2 | DIPLEX2_LCD_GPIO | DIPLEX2_PTT2_GPIO | DIPLEX2_RF_GPIO) & ~(IO_DIPLEX2_DAC_A | IO_DIPLEX2_DAC_B | IO_DIPLEX2_DAC_C);

	// Outputs at their safe levels: transmitter off, receiver paths off, speaker muted, chip selects high
	hrc_pin_out(PIN_NAND_CS, true);
	hrc_pin_out(PIN_RF_SEN_MAIN, true);
	hrc_pin_out(PIN_RF_SEN_LO, true);
	hrc_pin_out(PIN_RF_CLK, false);
	hrc_pin_out(PIN_TX_SUPPLY_A, false);
	hrc_pin_out(PIN_TX_SUPPLY_B, false);
	hrc_pin_out(PIN_UHF_TX, false);
	hrc_pin_out(PIN_VHF_TX, false);
	hrc_pin_out(PIN_UHF_RX, false);
	hrc_pin_out(PIN_VHF_RX, false);
	hrc_pin_out(PIN_RX_FRONT_END, false);
	hrc_pin_out(PIN_RX_SUPPLY, true);
	hrc_pin_out(PIN_SPK_SOURCE, true);
	hrc_pin_out(PIN_SPK_MIC, true);		// the hand mic speaker off until the setting asks for it
	hrc_pin_out(PIN_SPK_BODY, true);
	hrc_pin_out(PIN_MIC_PATH, false);
	hrc_pin_out(PIN_AUDIO_SWITCH, true);
	hrc_pin_out(PIN_PARK_A17, true);
	hrc_pin_out(PIN_BCAST_AUDIO, false);
	hrc_pin_out(PIN_LED_GREEN, false);
	hrc_pin_out(PIN_LED_RED, false);
	hrc_pin_out(PIN_GPS_POWER, !GPS_POWER_ON_LEVEL);	// GPS off until board_init
	hrc_pin_out(PIN_LCD_CS, true);
	hrc_pin_out(PIN_LCD_RESET, true);

	hrc_pin_in(PIN_RF_DATA);
	hrc_pin_in(PIN_POWER_KEY);
	IOMGR_REN1 &= ~REN1_PTT2_PULLUP;
}

#if CONFIG_GPS
// The GPS module on UART2 (hardware-db25d.md 3.1). Its RXD pad is PTA11, a GPIO until IO_DIPLEX0 bit 11 is cleared
// (HR_C7000 user guide 4.4.4.4); the stock firmware's mux for it hasn't been traced
static const hrc_gps_cfg_t gps_cfg = {
	.uart_base = UART2_BASE,
	.irq = IRQ_UART2,
	.power_pin = PIN_GPS_POWER,
	.power_on_level = GPS_POWER_ON_LEVEL,
	.rxd_mux_clear = 1u << 11,
};
#endif

// Transmitter off from any context (board.h, docs/spec/crash-log.md 8; hardware-db25d.md 3.2): both TX supplies, both
// PA selects and the PA drive (DAC B to 0, powered down), with PTA23 (RX_SUPPLY) high as in receive. RAM code, register
// writes only. The main BK4819 may still be set to transmit (its 3-wire bus is a slow bit-banged transaction): with the
// supplies and the PA selects off its output reaches no powered PA, and the next start sets it up again
HRC_RAMFUNC void board_rf_safe(void)
{
	hrc_pin_force(PIN_TX_SUPPLY_A, false);
	hrc_pin_force(PIN_TX_SUPPLY_B, false);
	hrc_pin_force(PIN_UHF_TX, false);
	hrc_pin_force(PIN_VHF_TX, false);
	DAC_DATA_B = 0;
	DAC_PD_CTRL |= DAC_B_OFF;
	hrc_pin_force(PIN_RX_SUPPLY, true);
}

void board_early_init(void)
{
	io_init();
}

void board_init(void)
{
	db25d_power.init();
#if CONFIG_GPS
	hrc_gps_init(&gps_cfg);
#endif
	// Both calibration copies, the higher save counter wins (hardware-db25d.md 6.1). Without the NAND, the flash copy
	bool nand = db25d_nand_init();
	db25d_cal_load((const uint8_t *)DB25D_CAL_FLASH_ADDR, nand ? nand_store_read : NULL);
	// The core's storage (board.flash, hardware-db25d.md 6.6) mounts in core/app once the boot splash is up
}

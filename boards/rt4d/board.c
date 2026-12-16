// SPDX-License-Identifier: MIT
// Draft RT-4D board descriptor. This is a registry placeholder, not a working board.
#include "board.h"
#include "rt4d.h"
#include "config.h"
#if CONFIG_AIR
#include "air_rt4d.h"
#endif
#include "audio_hal.h"

extern hal_flash_t rt4d_flash;
extern const hal_power_t rt4d_power;
#include "pins.h"
#include "platform.h"


// Physical keys to actions. Digits and arrows come from the schematic's printed
// key legends (RT4DDLT01 V2.1, sheet 2); the three side keys exist in the scan
// but stay unassigned until keyassign binds them.
static const keymap_entry_t keymap[] = {
	{ KEY_1, ACT_DIGIT_1, ACT_DIGIT_1, false, false, '1' },
	{ KEY_2, ACT_DIGIT_2, ACT_DIGIT_2, false, false, '2' },
	{ KEY_3, ACT_DIGIT_3, ACT_DIGIT_3, false, false, '3' },
	{ KEY_4, ACT_DIGIT_4, ACT_DIGIT_4, false, false, '4' },
	{ KEY_5, ACT_DIGIT_5, ACT_DIGIT_5, false, false, '5' },
	{ KEY_6, ACT_DIGIT_6, ACT_DIGIT_6, false, false, '6' },
	{ KEY_7, ACT_DIGIT_7, ACT_DIGIT_7, false, false, '7' },
	{ KEY_8, ACT_DIGIT_8, ACT_DIGIT_8, false, false, '8' },
	{ KEY_9, ACT_DIGIT_9, ACT_DIGIT_9, false, false, '9' },
	{ KEY_0, ACT_DIGIT_0, ACT_DIGIT_0, false, false, '0' },
	{ KEY_STAR, ACT_QUICK, ACT_QUICK, false, false, '*' },
	{ KEY_HASH, ACT_TALK_TARGET, ACT_TALK_TARGET, false, false, '#' },
	{ KEY_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 },
	{ KEY_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ KEY_MENU, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_EXIT, ACT_BACK, ACT_BACK, false, false, 0 },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
	{ KEY_F2, ACT_NONE, ACT_MODE_SWITCH, false, false, 0 },	// above green MENU/OK: hold = mode dialog
	{ KEY_MONI, ACT_VFO_MODE, ACT_VFO_TOGGLE, false, false, 0 },	// lower side key below PTT: tap = VFO mode cycle, hold = channel/VFO
};

// The radio's rated bands (docs/spec/hardware-rt4d.md). Without this table board_in_band() answers false everywhere,
// and the core refuses every transmission with "band" before the driver is called.
static const band_t bands[] = {
	{ 136000000u, 174000000u, true },	// VHF
	{ 400000000u, 480000000u, true },	// UHF
};

const board_t board = {
	.name = "RT-4D",
	.caps = CAP_KEYPAD | CAP_NO_MONITOR,
	.default_brightness = 10,	// the panel is already bright at 10 %
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
	.display = &rt4d_display,
	.input = &rt4d_input,
	.flash = &rt4d_flash,
	.power = &rt4d_power,
	.radio = &rt4d_radio,
	.audio = &rt4d_audio,
#if CONFIG_AIR
	.air = &rt4d_air,
#endif
	.system = &at32_system,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
};

// Before the clocks: hold the RF and the baseband off so nothing transmits while the pins are still inputs.
// Then bring up the RT-4D's 144 MHz PLL and publish it in SystemCoreClock: the factory loader leaves the
// hardware running fast, but RadioFoundry's own SystemCoreClock reset value is 8 MHz HICK. Without this,
// every UART divider (K1 USART6 and HF6853 USART3) and every FreeRTOS/DWT delay is off by 18x.
void board_early_init(void)
{
	board_rf_safe();
	static const at32_clock_t clk = { .sys_hz = 144000000u };
	(void)at32_clock_init(&clk);
}

// Start-up: the LEDs are outputs from the first instruction; the panel sets itself up in its own init
void board_init(void)
{
	at32_pin_out(GPIOA, AT32_PIN(13), false, false);
	at32_pin_out(GPIOA, AT32_PIN(14), false, false);
	// The FM section's power enable (PC15), as the stock's start-up sets it: PC13 and PC14 held low, then PC15 high.
	// Without it the receiver's audio amplifier and the PA stay cold: an RSSI bar with no sound, and a TX that keys
	// but radiates nothing.
	at32_pin_out(GPIOC, AT32_PIN(13) | AT32_PIN(14), false, false);
	at32_pin_out(GPIOC, AT32_PIN(15), true, false);
	// Power hardware: the battery pin as analogue and the ADC calibrated. The
	// core never calls hal_power_t.init, so the board does it here.
	rt4d_power.init();
#if defined(RT4D_BB_TRACE)
	// Earliest K1 proof: the trace UART is up before the radio/UI tasks.
	at32_pin_af(GPIOA, AT32_PIN(11), RT4D_AF_USART6, false);
	at32_uart_start(USART6, 115200, true);
	for (const char *m = "RT4D K1\r\n"; *m != 0; m++) {
		at32_uart_put(USART6, (uint8_t)*m);
	}
#endif
	// The settings store needs the NOR's size before storage_init(). Probe it here, before the
	// panel is configured: the post-splash probe was the image that flashed, and this ordering
	// keeps the bit-banged bus away from the display's start-up. A failed probe leaves the size
	// at zero, so storage stays off and settings live in RAM as before.
	// Recovery: no boot-time NOR probe. It is the path that flashed/dark-screened before; settings
	// stay in RAM until it is verified separately.
	if (0 && board.flash != NULL && board.flash->init != NULL) {
		(void)board.flash->init();
	}
}

// Park the RF: the transceiver deselected, the audio muted and the baseband held off. Called from the fault handlers
// and before a reset, so it uses plain pin writes and nothing that needs a clock of its own
void board_rf_safe(void)
{
	at32_pin_out(GPIOB, AT32_PIN(8), true, false);	// BK4819 select released
	at32_pin_out(GPIOA, AT32_PIN(2), true, false);	// AF mute
	at32_pin_out(GPIOB, AT32_PIN(1), false, false);	// baseband off
}

// TODO: the 16 MB SPI map is not decoded yet. settings/journal sit at 0x1000 for now; the open-firmware windows are
// placeholders for the CPS work.
const hal_flash_map_t rt4d_flash_map = {
	.settings_addr = 0x001000u,
	.settings_size = 0x002000u,
	.journal_addr = 0x003000u,
	.openfw_eeprom = 0x000000u,
	.openfw_flash = 0x020000u,
	.openfw_end = 0x200000u,
};

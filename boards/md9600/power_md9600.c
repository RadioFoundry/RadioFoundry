// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// MD-9600 power: the power key, "off" as standby, the supply reading and the ADC1 scan (docs/spec/hardware-md9600.md
// 10).
//
// A mobile on a fixed 13.8 V supply: no battery (CAP_NO_BATTERY), and the MCU runs whenever DC is applied; Power_Control
// (PD15) only switches the RF and audio sections. So "off" is a standby: the radio saves, writes a flag to an RTC
// backup register and resets; at start-up the flag keeps it waiting, everything off, until the power key is pressed and
// released. The power key is a matrix position (K0 x K6): the key scan reports it here.
#include "md9600.h"
#include "pins.h"
#include "periph_md9600.h"
#include "hal_time.h"
#include "radio/power_key.h"
#include "board.h"
#include "crash/crash.h"
#include "audio/miclevel/miclevel.h"
#include "FreeRTOS.h"
#include "task.h"

#define STANDBY_MAGIC		0x5B1E9600u	// in RTC_BKP18R: switched off, wait for the power key
#define SCANS			8u

// Supply divider (hardware-md9600.md 10.3, unverified): tenths of a volt = raw / 21.3
#define SUPPLY_COUNTS_X10	213u

// Rank order of the MD9600_ADC_ enum
static const uint8_t channels[MD9600_ADC_COUNT] = {
	ADC_CH_NOISE_U, ADC_CH_NOISE_V, ADC_CH_RSSI_U, ADC_CH_RSSI_V, ADC_CH_MIC, ADC_CH_SUPPLY, ADC_CH_MICKEY_ROW,
	ADC_CH_MICKEY_COL,
};
static volatile uint16_t samples[SCANS * MD9600_ADC_COUNT];
static bool adc_ok;
static volatile bool key_down;
static pwrkey_t pwrkey;

uint16_t md9600_adc_raw(uint8_t ch)
{
	return adc_ok ? stm32_adc1_scan_avg(ch) : 0;
}

uint16_t md9600_supply_mv(void)
{
	return (uint16_t)((uint32_t)md9600_adc_raw(MD9600_ADC_SUPPLY) * 1000u / SUPPLY_COUNTS_X10);
}

void md9600_power_key(bool down)
{
	key_down = down;
}

static void backup_write(uint32_t v)
{
	RCC->APB1ENR |= RCC_APB1ENR_PWREN;
	(void)RCC->APB1ENR;
	PWR->CR |= PWR_CR_DBP;
	RTC->BKP18R = v;
	(void)RTC->BKP18R;
}

// The power key alone, without the scheduler: row K0 low, column K6 read with its pull-up
static bool power_key_now(void)
{
	stm32_pin_in(PIN_PORT(PIN_KEY_K6), PIN_MASK(PIN_KEY_K6), GPIO_PULLUP);
	PIN_OUT(PIN_KEY_K0, false);
	hal_delay_us(20);
	bool down = !PIN_READ(PIN_KEY_K6);
	PIN_WRITE(PIN_KEY_K0, true);
	return down;
}

// A debounced level: the same reading for 50 ms. The IWDG is fed here directly (hal_watchdog_feed only feeds one this
// start-up started): on the first radio it was running in this wait, after the software reset into it, and reset the
// "off" radio every few seconds (reset flags SFTRST then IWDGRST, 2026-11-02). The feed key does nothing to an IWDG
// that isn't running
static void wait_key(bool down)
{
	uint32_t same = 0;
	while (same < 50u) {
		IWDG->KR = 0xAAAAu;
		same = power_key_now() == down ? same + 1u : 0u;
		hal_delay_us(1000);
	}
}

void md9600_standby_check(void)
{
	RCC->APB1ENR |= RCC_APB1ENR_PWREN;
	(void)RCC->APB1ENR;
	if (RTC->BKP18R != STANDBY_MAGIC) {
		return;
	}
	// Everything is off (board.c reset levels); the backlight and the display stay dark. The long press that switched
	// it off is usually still held: its release must not count as the press that switches it on again
	wait_key(false);
	wait_key(true);
	wait_key(false);
	backup_write(0);
}

static void init(void)
{
	stm32_pin_analog(GPIOA, PIN_MASK(PIN_RSSI_V) | PIN_MASK(PIN_SUPPLY) | PIN_MASK(PIN_MIC_LEVEL) |
		PIN_MASK(PIN_MICKEY_ROW) | PIN_MASK(PIN_MICKEY_COL));
	stm32_pin_analog(GPIOB, PIN_MASK(PIN_RSSI_U) | PIN_MASK(PIN_NOISE_U));
	stm32_pin_analog(PIN_PORT(PIN_NOISE_V), PIN_MASK(PIN_NOISE_V));
	DMA_RAM_OK(samples);
	adc_ok = stm32_adc1_scan_start(channels, MD9600_ADC_COUNT, samples, SCANS);
	pwrkey_init(&pwrkey);
}

// Power_Control is the radio code's (it powers the receivers); the MCU itself can't switch off. latch(false) is the
// core's last step after saving: everything off, the standby flag, and a reset into the wait above
static void latch(bool on)
{
	if (on) {
		return;
	}
	PIN_WRITE(PIN_APC_EN, false);
	PIN_WRITE(PIN_T5_V, false);
	PIN_WRITE(PIN_T5_U, false);
	PIN_WRITE(PIN_POWER, false);
	PIN_WRITE(PIN_MIC_GPS_POWER, false);	// the hand mic and GPS rail: off for the standby (board.c keeps it off)
	backup_write(STANDBY_MAGIC);
	(void)crash_reboot(board.system, HAL_REBOOT_NORMAL, CRASH_WHY_POWER_OFF);	// the platform's reset (transmitter off)
	__disable_irq();
	NVIC_SystemReset();	// only if the platform's didn't
}

static int8_t volume(void)
{
	return -1;	// the knob is analog only
}

// Held 2 s switches off; the press that switched it on doesn't count (core/radio/power_key.c)
static bool switch_on(void)
{
	return pwrkey_on(&pwrkey, key_down);
}

// No LED lines are known (hardware-md9600.md 8)
static void led(uint8_t which, bool on)
{
	(void)which;
	(void)on;
}

#if CONFIG_VOX
// Mic level 0..100 for VOX: PA3 (ADC1 IN3) is a level tap, not the audio (3-4 counts with the mic quiet), so the
// scan's reading goes straight onto the 12-bit log scale (drivers/audio/miclevel)
static uint8_t mic_level(void)
{
	return miclevel_log(md9600_adc_raw(MD9600_ADC_MIC), 12);
}
#endif

const hal_power_t md9600_power = {
	.init = init,
	.latch = latch,
	.volume = volume,
	.switch_on = switch_on,
	.led = led,
	.supply_mv = md9600_supply_mv,
#if CONFIG_VOX
	.mic_level = mic_level,
#endif
};

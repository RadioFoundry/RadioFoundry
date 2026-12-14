// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D RF glue: the BK4819's 3-wire serial bus bit-banged on PB9 (clock), PB7 (data, bidirectional) and PB8
// (enable, low selected), and the audio routing switches PA2 (AF mute), PB10 (analog switch) and PF8 (digital /
// analog AF select). Stateless apart from the bus object the rfbus driver keeps.
#include "rf_rt4d.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"

#define CLK	AT32_PIN(9)
#define DAT	AT32_PIN(7)
#define CS	AT32_PIN(8)

static void cs(bool level)
{
	at32_pin_write(GPIOB, CS, level);
}

static void clk(bool level)
{
	at32_pin_write(GPIOB, CLK, level);
}

static void data_out(bool level)
{
	at32_pin_out(GPIOB, DAT, level, false);
}

static void data_release(void)
{
	at32_pin_in(GPIOB, DAT, AT32_PULL_NONE);
}

static bool data_in(void)
{
	return at32_pin_read(GPIOB, DAT);
}

static uint32_t crit_enter(void)
{
	uint32_t s = __get_PRIMASK();
	__disable_irq();
	return s;
}

static void crit_exit(uint32_t saved)
{
	__set_PRIMASK(saved);
}

static const rfbus_3w_pins_t pins = {
	.cs = cs,
	.clk = clk,
	.data_out = data_out,
	.data_release = data_release,
	.data_in = data_in,
	.delay_us = hal_delay_us,
	.crit_enter = crit_enter,
	.crit_exit = crit_exit,
	.delay_ms = hal_delay_ms,
	.fast = false,	// 1 us per half bit until the wiring is checked at speed
};

static rfbus_3w_t bus;

void rt4d_rf_init(void)
{
	at32_pin_out(GPIOB, CLK | CS, true, false);
	at32_pin_out(GPIOB, DAT, false, false);
	rfbus_3w_attach(&bus, &pins);
	at32_pin_out(GPIOA, AT32_PIN(2), false, false);		// AF mute released
	at32_pin_out(GPIOB, AT32_PIN(10), false, false);	// analogue path: PB10 low
	at32_pin_out(GPIOF, AT32_PIN(8), true, false);		// analogue path: PF8 high
}

rfbus_t *rt4d_bk4819_bus(void)
{
	return &bus.bus;
}

// U504 selects the AF source (2NO0 = BK4819 AF, 2NO1 = DIG-AFIN) with PB10.
// U505 then selects what reaches the speaker amplifier with PF8: low = the AF
// from U504, high = the microphone. Receive therefore needs PF8 LOW; leaving it
// high feeds the amp the microphone, which is heard as hiss with no voice.
void rt4d_audio_set(bool digital)
{
	at32_pin_write(GPIOF, AT32_PIN(8), !digital);
	at32_pin_write(GPIOB, AT32_PIN(10), digital);
}

// Receive: analogue AF (PB10 low) and the AF, not the microphone, at the amp (PF8 low).
void rt4d_rx_audio(void)
{
	at32_pin_write(GPIOF, AT32_PIN(8), false);
	at32_pin_write(GPIOB, AT32_PIN(10), false);
}

// PA2 high unmutes (the radio drives it high when audio should play), so mute is the low level. Confirm by listening
// on the first boot
void rt4d_af_mute(bool on)
{
	at32_pin_write(GPIOA, AT32_PIN(2), !on);
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: what the mic's files use of the hardware, on the platform's drivers (pins.h)
#ifndef HW_H
#define HW_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_time.h"

#define ms_now		hal_millis()
// A time stamp that is never 0 and never ahead of ms_now ("ms_now | 1" was 1 ms ahead half the time: "now - then"
// came out as 49 days, and a tap of a key counted as held)
#define MS_STAMP()	((ms_now - 1u) | 1u)

void hw_start(void);		// from the mic's task: the ADC and the two serial ports
void hw_late(void);		// PA13 / PA14 to GPIO (SWD off), once the screen is up
void delay_ms(uint32_t ms);	// sleeps, the watchdog fed
#define delay_us(us)	hal_delay_us(us)
void wdg_kick(void);		// the mic's task is alive
uint16_t adc_read(unsigned ch);
void backlight(uint8_t level);
void led_set(int mode);		// 0 off, 1 green, 2 red
void amp_set(bool on);
void tone_start(uint32_t hz, uint8_t level);	// a beep into the speaker amp, level 1-8; tone_stop ends it
void tone_stop(void);
void power_hold(bool on);
void bt_power(bool on);		// the Bluetooth module's supply
void sys_reset(uint8_t why) __attribute__((noreturn));	// CRASH_WHY_* (hal_crash.h)

bool usb_ready(void);		// a computer has the mic's USB port and is awake

enum { PORT_CABLE = 0, PORT_BT = 1 };
void uart_put(int port, const void *b, unsigned n);
int uart_get(int port);		// a byte, or -1

#endif

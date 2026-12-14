// SPDX-License-Identifier: MIT
// Host test for the RT-4D pure board mappings: backlight duty, squelch scale, battery curve and
// hysteresis, AF volume steps. These are the parts the hardware cannot tell us until the bench.
//   cc -DRT4D_HOST_TEST -I boards/rt4d tests/host/boardMathTest.c -o /tmp/boardMathTest
#include <assert.h>
#include <stdio.h>

#include "rt4d_math.h"

int main(void)
{
	// Backlight: 200 kHz period is 720 counts; 1 % is 7.2 counts, truncated.
	assert(rt4d_backlight_duty(0) == 0u);
	assert(rt4d_backlight_duty(10) == 72u);
	assert(rt4d_backlight_duty(50) == 360u);
	assert(rt4d_backlight_duty(100) == 720u);
	assert(rt4d_backlight_duty(101) == 720u);	// clamped
	assert(rt4d_backlight_duty(255) == 720u);

	// Squelch: quiet 0x65 ~60 -> 80 (closed over the line), signal ~90 -> 50 (open under it).
	assert(rt4d_squelch_noise(-100, 60) == 80u);
	assert(rt4d_squelch_noise(-100, 90) == 50u);
	assert(rt4d_squelch_noise(-100, 200) == 68u);	// low seven bits, 72
	assert(rt4d_squelch_noise(-100, 150) == 118u);	// low seven bits, 22
	assert(rt4d_squelch_noise(-121, 60) == UINT8_MAX);	// no carrier: cannot hear
	assert(rt4d_squelch_noise(-120, 60) == UINT8_MAX);

	// Battery curve: endpoints and an interpolation point.
	assert(rt4d_battery_curve(5000) == 0u);
	assert(rt4d_battery_curve(6000) == 0u);
	assert(rt4d_battery_curve(6200) == 4u);
	assert(rt4d_battery_curve(6300) == 6u);		// 4 + 100*4/200
	assert(rt4d_battery_curve(7400) == 55u);
	assert(rt4d_battery_curve(8400) == 100u);
	assert(rt4d_battery_curve(9000) == 100u);

	// 30 mV hysteresis: under the threshold the number holds, over it moves.
	uint16_t last = 7400;
	uint8_t shown = 55;
	assert(!rt4d_battery_apply(7410, &last, &shown));
	assert(last == 7400 && shown == 55);
	assert(!rt4d_battery_apply(7380, &last, &shown));	// 20 mV down
	assert(rt4d_battery_apply(7440, &last, &shown));
	assert(last == 7440 && shown == 57u);
	assert(rt4d_battery_apply(7500, &last, &shown));
	assert(last == 7500 && shown == 60u);

	// Volume: 0 mutes; 1..14 steps sit on the -6 dB floor; 15 is -3 dB; 16 is 0 dB.
	assert(rt4d_volume_step(0) == 0u);
	assert(rt4d_volume_step(6) == 1u);
	assert(rt4d_volume_step(50) == 8u);
	assert(rt4d_volume_step(94) == 15u);
	assert(rt4d_volume_step(100) == 16u);
	assert(rt4d_volume_step(200) == 16u);
	assert(rt4d_volume_db(1) == -6);
	assert(rt4d_volume_db(14) == -6);
	assert(rt4d_volume_db(15) == -3);
	assert(rt4d_volume_db(16) == 0);

	puts("boardMathTest: ok");
	return 0;
}

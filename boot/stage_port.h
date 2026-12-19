// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A Cortex-M platform's part of the first stage (boot/README.md): boot/<platform>/boot.c gives these, the shared stage
// (boot/stage.c) runs the install, the screen, the loader and the jump. The platform's stage_platform.h (on the include
// path) gives the CMSIS device header, STAGE_RESET_HZ (the core clock after a reset), and for the platform stub BL2's
// loader takes from the host (boot/loader.h): STAGE_STUB_RUN (where it runs), STAGE_STUB_MAX (its biggest image) and
// stage_stub_ok(img, len), its check.
#ifndef STAGE_PORT_H
#define STAGE_PORT_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_fota.h"

// The staging area and the application region in the platform's own flash (platform/cortexm/fota_iflash.c)
extern const hal_fota_t iflash_fota;

// Feed the watchdog, if the loader or an earlier start left it running
void stage_feed(void);
// The core clock and the board's power word (stage_board_t.stub_power, 0 for none) the stub starts with (stage.c)
extern uint32_t stage_core_hz, stage_stub_power;
// Copy the stub to its run address and start it as RadioFoundry starts it, the USB port configured for the stub to
// adopt. Returns only if it refused
void stage_stub_enter(const uint8_t *img, uint32_t len, uint32_t entry);
// For stage_stub_enter, after its checks (stage.c): the image copied to STAGE_STUB_RUN, then a jump to entry with r0-r3
// as given. Every argument is read before the copy, which overwrites the stage's data at the SRAM base. The caller's
// stack must sit above the copy
void stage_stub_jump(const uint8_t *img, uint32_t len, uint32_t entry, uint32_t r0, uint32_t r1, uint32_t r2,
		     uint32_t r3) __attribute__((noreturn));
// RadioFoundry's USB serial number, so the host keeps the port's name
void stage_serial(char out[25]);
// The chip's SRAM and flash in KB as SRAM << 16 | flash (platform/cortexm/app_need.h); a field of 0 is unknown
uint32_t stage_mem_have(void);
// The power word's hold and switch (may do nothing where the platform's stub has none), then each loader pass
void stage_power_init(uint32_t power);
void stage_power_poll(void);
// The radio stayed on after the board's power_off (a switch holds it): sleep until a computer is plugged in, then
// start over
void stage_sleep_until_host(void) __attribute__((noreturn));

#endif

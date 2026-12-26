// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 pieces the flash stub and BL2's loader (boot/stm32u5/loader.c) share: the OTG_FS core's pins and clock
// for the USB device (stub/common/stubusb_dwc2.c: stubusb_base, stubusb_hw_init, stubusb_phy_on), RadioFoundry's USB
// serial number, and the power hold that follows the power switch (U5STUB_ENTRY_POWER). Time comes from the user's
// stub_ms (stubusb_dwc2.h).
#ifndef U5STUB_HW_H
#define U5STUB_HW_H

#include <stdint.h>

// RadioFoundry's USB serial number (platform/stm32u5/usb.c): the 96-bit UID as hex, lowest byte first, so the host
// keeps the port's name
void u5stub_serial(char out[25]);
// The power word (U5STUB_POWER) when flags has U5STUB_ENTRY_POWER: the hold driven high, the switch an input
void u5stub_power_init(uint32_t flags, uint32_t word);
// Each pass: the hold follows the switch, off once the switch has read off for U5STUB_POWER_OFF_MS
void u5stub_power_poll(void);

#endif

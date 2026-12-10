// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 USB identity: the STM32F4 radios' IDs and serial number (platform.h), not the stock firmware's 0483:5780
// (hardware-dm1702.md 9.1), so a host never takes RadioFoundry for the vendor protocol or the other way round
#include "config.h"
#if CONFIG_USB	// the whole file
#include "platform.h"
#include "usb/usb_port.h"

const usb_ids_t board_usb_ids = {
	.vid = STM32_USB_VID,
	.pid_serial = STM32_USB_PID_SERIAL,
	.pid_network = STM32_USB_PID_NETWORK,
	.bcd_device = 0x0100,
	.manufacturer = "RadioFoundry",
	.product = "DM-1702",
	.serial_interface = "DM-1702 serial",
	.serial_number = stm32_usb_serial_number,
};

#endif	// CONFIG_USB

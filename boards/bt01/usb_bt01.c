// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone BT01 USB identity: the IDs every RadioFoundry radio enumerates with and the chip's unique ID. The D+ pull-up
// is the USBD core's own
#include "pins.h"
#include "usb/usb_port.h"

const usb_ids_t board_usb_ids = {
	.vid = MCU_USB_VID,
	.pid_serial = MCU_USB_PID_SERIAL,
	.pid_network = MCU_USB_PID_NETWORK,
	.bcd_device = 0x0100,
	.manufacturer = "RadioFoundry",
	.product = "BT01",
	.serial_interface = "BT01 serial",
	.serial_number = mcu_usb_serial_number,
};

// The core's clock is on whenever this is called (platform/gd32f30x/usb.c)
void board_usb_pullup(bool on)
{
	if (on) {
		USB_CFG &= ~USB_CFG_PULLUP_OFF;
	} else {
		USB_CFG |= USB_CFG_PULLUP_OFF;
	}
}

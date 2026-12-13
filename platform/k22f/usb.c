// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// USB port glue for TinyUSB on the K22F's full-speed USB controller (portable/chipidea/ci_fs, the buffer descriptor
// table driver), docs/spec/hardware-gd77.md 13: device only, the dedicated USB0_DP / USB0_DM pins, the USB0 interrupt
// at priority 6. No PLL plan gives 48 MHz exactly (49.152 and 95.232 MHz), so the controller runs from the internal
// 48 MHz oscillator (IRC48M) trimmed to the host's start-of-frame packets by the controller's clock recovery.
#include "config.h"
#if CONFIG_USB	// the whole file
#include "platform.h"
#include "k22f_usb_regs.h"
#include "usb/usb_port.h"
#include "tusb.h"

#define USB0_PRIORITY		6	// at or below the RTOS max syscall level 5, like the STM32 radios
#define PLLFLLSEL_IRC48M	3u

void usb_port_init(void)
{
	SIM_SCGC4 |= SIM_SCGC4_USBOTG;
	// The controller's regulator (on after reset; the radio's bootloader may have changed it)
	SIM_SOPT1CFG |= SIM_SOPT1CFG_URWE;
	SIM_SOPT1 |= SIM_SOPT1_USBREGEN;
	// IRC48M on, then the USB clock from it, divided by 1. The selector also feeds the I2S master clock, which this
	// radio doesn't use (the codec drives the I2S clocks)
	USB0_CLK_RECOVER_IRC_EN = USB_CLK_RECOVER_IRC_EN_REG | USB_CLK_RECOVER_IRC_EN_IRC;
	SIM_CLKDIV2 &= ~SIM_CLKDIV2_USB_MASK;
	SIM_SOPT2 = (SIM_SOPT2 & ~SIM_SOPT2_PLLFLLSEL_MASK) | SIM_SOPT2_PLLFLLSEL(PLLFLLSEL_IRC48M) | SIM_SOPT2_USBSRC;
	// Trimmed to the host's SOF once frames come; untrimmed IRC48M is outside the USB tolerance
	USB0_CLK_RECOVER_CTRL |= USB_CLK_RECOVER_EN;

	NVIC_SetPriority(USB0_IRQn, USB0_PRIORITY);
	// TinyUSB enables the interrupt itself (dcd_int_enable) once the controller is set up
}

void usb_port_soft_disconnect(bool disconnect)
{
	if (disconnect) {
		tud_disconnect();
	} else {
		tud_connect();
	}
}

// The clock recovery ran out of trim range (no SOF for long, or a host far off): counted for the diagnostics page
bool k22f_usb_trim_error(void)
{
	return (USB0_CLK_RECOVER_INT_STATUS & USB_CLK_RECOVER_OVF_ERROR) != 0;
}

// TinyUSB's ci_fs driver has no dcd_deinit, and the stack's weak one fails: tud_deinit then stopped after the pull-up
// went off, the stack still counted as running, so the next tusb_init did nothing and a reattach (usb_device.c) left
// the radio off the bus for good (bench radio, 2026-12-08). This one stops the controller as a reset leaves it; the
// stack's tud_deinit has already masked its interrupt, and dcd_init sets it up again from here
#define EP_STATES		1024u	// TinyUSB's dcd_data_t: the table shares its space with uint16_t bda[512]
#define USB0_USBTRC0		K22F_REG8(USB0_BASE + 0x10C)
#define USB_USBTRC0_USBRESET	0x80u

bool dcd_deinit(uint8_t rhport);
bool dcd_deinit(uint8_t rhport)
{
	(void)rhport;
	NVIC_DisableIRQ(USB0_IRQn);
	USB0_USBTRC0 |= USB_USBTRC0_USBRESET;	// clears itself once the controller is in reset state
	for (uint32_t i = 0; i < 100000u && (USB0_USBTRC0 & USB_USBTRC0_USBRESET); i++) {
	}
	NVIC_ClearPendingIRQ(USB0_IRQn);
	return true;
}

// The stuck-IN snapshot (usb_port.h): the buffer descriptor table (where BDT_PAGE1-3 point; TinyUSB's ci_fs driver
// keeps its endpoint states EP_STATES after it, 8 bytes each by [endpoint][out, in]) for endpoint 1 both ways, then the
// controller's registers. Words: IN even head, addr, IN odd head, addr, IN state, IN length | remaining << 16, OUT
// even head, OUT odd head, OUT state, OUT length | remaining << 16, ENDPT1, CTL, STAT, ISTAT | INTEN << 8 | ERRSTAT
// << 16, the USB0 interrupt's NVIC enable | pending << 1
uint8_t usb_port_snapshot(uint32_t *out, uint8_t max)
{
	if (max < 15u) {
		return 0;
	}
	const uintptr_t bdt = ((uintptr_t)(USB0_BDTPAGE1 & 0xFEu) << 8) | ((uintptr_t)USB0_BDTPAGE2 << 16) |
			      ((uintptr_t)USB0_BDTPAGE3 << 24);
	const volatile uint32_t *b = (const volatile uint32_t *)bdt;
	const volatile uint32_t *ep = (const volatile uint32_t *)(bdt + EP_STATES);
	uint32_t s = k22f_irq_save();
	out[0] = b[12];		// bdt[1][IN][even]: (1 * 2 + 1) * 2 descriptors of 2 words in
	out[1] = b[13];
	out[2] = b[14];		// odd
	out[3] = b[15];
	out[4] = ep[6];		// endpoint[1][IN]: (1 * 2 + 1) entries of 2 words in
	out[5] = ep[7];
	out[6] = b[8];		// bdt[1][OUT][even] head
	out[7] = b[10];		// odd head
	out[8] = ep[4];		// endpoint[1][OUT]
	out[9] = ep[5];
	out[10] = USB0_ENDPT(1);
	out[11] = USB0_CTL;
	out[12] = USB0_STAT;
	out[13] = (uint32_t)USB0_ISTAT | ((uint32_t)USB0_INTEN << 8) | ((uint32_t)USB0_ERRSTAT << 16);
	out[14] = (uint32_t)NVIC_GetEnableIRQ(USB0_IRQn) | ((uint32_t)NVIC_GetPendingIRQ(USB0_IRQn) << 1);
	k22f_irq_restore(s);
	return 15;
}

// A host that saw three bad packets in a row halts the endpoint on its side and sends CLEAR_FEATURE(HALT), with our
// transfer still waiting in the controller. TinyUSB's ci_fs driver then takes the descriptor back and the stack clears
// its busy flag, but nothing reports the transfer done and its claim on the endpoint stays: nothing more goes out (or
// comes in) until the stack is started again. Seen as lost answers after some 20000 requests in a row on a bench radio
// (2026-12-11; both IN descriptors idle, the transmit FIFO full). So a transfer that was still waiting is handed to the
// controller again, from DATA0 as the request asks; its completion then clears the claim.
// With no transfer waiting the driver returns before it resets the data toggle. The next packet then goes out as DATA1
// half of the time, and the host, waiting for DATA0, drops it as a repeat: the toggles are set here in that case too
void __real_dcd_edpt_clear_stall(uint8_t rhport, uint8_t ep_addr);
void __wrap_dcd_edpt_clear_stall(uint8_t rhport, uint8_t ep_addr);
void __wrap_dcd_edpt_clear_stall(uint8_t rhport, uint8_t ep_addr)
{
	const uintptr_t bdt = ((uintptr_t)(USB0_BDTPAGE1 & 0xFEu) << 8) | ((uintptr_t)USB0_BDTPAGE2 << 16) |
			      ((uintptr_t)USB0_BDTPAGE3 << 24);
	const uint32_t ep = ((uint32_t)(ep_addr & 0xFu) << 1) | (ep_addr >> 7);
	uint32_t s = k22f_irq_save();
	const uint32_t odd = (*(const volatile uint32_t *)(bdt + EP_STATES + ep * 8u) >> 16) & 1u;
	volatile uint32_t *bd = (volatile uint32_t *)(bdt + ep * 16u + odd * 8u);
	volatile uint32_t *sibling = (volatile uint32_t *)(bdt + ep * 16u + (odd ^ 1u) * 8u);
	const uint32_t before = *bd;
	__real_dcd_edpt_clear_stall(rhport, ep_addr);
	const uint32_t after = *bd;
	if (k22f_usb_bd_unsent(before, after)) {
		*bd = after | USB_BD_OWN;
	} else if ((before & USB_BD_OWN) == 0u && (ep_addr & 0xFu) != 0u) {
		*bd = k22f_usb_bd_toggle(before, false);
		*sibling = k22f_usb_bd_toggle(*sibling, true);
	}
	k22f_irq_restore(s);
}

void USB0_IRQHandler(void)
{
	tud_int_handler(0);
}

#endif	// CONFIG_USB

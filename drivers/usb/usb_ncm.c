// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The network personality's frames on TinyUSB's NCM class (see usb_ncm.h). TinyUSB's network calls run in the USB
// task only: frames from the host are copied into a small ring in its receive callback, and a frame to the host is
// handed over through usbd_defer_func(), so the consumer's task never touches the class driver.
#include "config.h"
#if CONFIG_USB_NETWORK	// the whole file
#include <string.h>
#include "usb/usb_ncm.h"
#include "usb/usb_device.h"
#include "usb/usb_port.h"
#include "tusb.h"
#include "device/usbd_pvt.h"

#define COLD_BOOT_QUIET_MS	5000	// configured but nothing from the host this long after mounting: re-enumerate
#define QUIET_RECONNECTS	2	// re-enumerations per switch (or power-on) before a run-time switch goes back to serial
#define TX_STALL_MS		3000	// a frame to the host still not taken after this long: the host stopped reading, re-enumerate
#define SWITCH_CONFIG_MS	10000	// switched to network mode at run time and the host never configured it: back to serial

typedef struct {
	uint16_t len;
	uint8_t data[USB_NCM_FRAME_MAX];
} frame_t;

static frame_t rx_ring[USB_NCM_RX_FRAMES];
static volatile uint8_t rx_in, rx_out;		// producer: the USB task; consumer: usbNcmReceive's task
static volatile bool rx_held;			// the ring was full: the class driver holds the datagram until a renew
static frame_t tx_frame;
static volatile bool tx_pending;		// tx_frame holds a frame not yet given to the class driver
static volatile bool tx_deferred;		// a kick is queued for the USB task
static usb_ncm_stats_t stats;
static uint32_t mounted_ms;			// when the host configured the device, 0 = not
static bool host_heard;				// a frame came from the host since mounting
static uint8_t quiet_reconnects;		// re-enumerations done since the last switch (or power-on)
static bool runtime_switch;			// network mode was chosen at run time, not by the power-on setting
static bool switch_armed;			// switched to network mode at run time, not configured yet
static uint32_t tx_since;			// when the pending frame was first retried by usbNcmTick, 0 = none pending
static uint32_t switch_ms;			// when the armed switch was first seen by usbNcmTick, 0 = not yet

static void make_macs(uint8_t host[6], uint8_t radio[6])
{
	char serial[25] = "0";
	uint32_t h = 2166136261u;	// FNV-1a over the serial number string (the chip's unique ID)

	if (board_usb_ids.serial_number != NULL) {
		board_usb_ids.serial_number(serial, sizeof(serial));
	}
	for (const char *s = serial; *s != '\0'; s++) {
		h = (h ^ (uint8_t)*s) * 16777619u;
	}
	host[0] = 0x02;			// locally administered, unicast
	host[1] = 0x44;
	host[2] = (uint8_t)(h >> 24);
	host[3] = (uint8_t)(h >> 16);
	host[4] = (uint8_t)(h >> 8);
	host[5] = (uint8_t)(h & 0xFE);
	memcpy(radio, host, 6);
	radio[5] |= 0x01;
}

void usbNcmMacs(uint8_t host[6], uint8_t radio[6])
{
	make_macs(host, radio);
}

// A suspended bus is a link that is down: with VBUS sensing off, a pulled cable reads only as the bus going idle, and
// tud_mounted() stays true until the next bus reset (the status strip kept showing the link up, frames kept queuing)
bool usbNcmIsUp(void)
{
	return (usb_device_mode() == USB_MODE_NETWORK) && usb_device_configured() && !tud_suspended();
}

// ---- TinyUSB's callbacks (USB task) ----

// The NCM driver of the TinyUSB in third_party never calls it (its bus reset clears only its own state). A held flag
// left over from before a reset costs one spare renew, which the driver ignores while it has no datagram
void tud_network_init_cb(void)
{
	rx_in = rx_out = 0;
	rx_held = false;
	tx_pending = false;
}

void usbNcmStackDown(void)
{
	tud_network_init_cb();
	tx_deferred = false;		// its call went with the stack's queue
	tx_since = 0;
	mounted_ms = 0;
	host_heard = false;
}

static void recv_resume(void *param)
{
	(void)param;
	tud_network_recv_renew();
}

// Consumer side: a slot is free, so a held datagram can come (in the USB task)
static void resume_held(void)	// in usb_device_enter
{
	__sync_synchronize();
	if (rx_held) {
		rx_held = false;
		usbd_defer_func(recv_resume, NULL, false);
	}
}

bool tud_network_recv_cb(const uint8_t *src, uint16_t size)
{
	uint8_t next = (uint8_t)((rx_in + 1) % USB_NCM_RX_FRAMES);

	host_heard = true;
	if ((size <= USB_NCM_FRAME_MAX) && (next == rx_out)) {
		// The consumer is behind. A host packs back-to-back frames into one NTB (Linux does), and dropping the rest
		// of it lost datagrams and debug link requests in any burst over 3 frames. Held instead: the class driver
		// gives this datagram again after a renew, which usbNcmReceive (or usbNcmTick) asks for once a slot is free,
		// and meanwhile takes no more from the host (USB flow control). Flagged before the second look, so a slot
		// freed in between is either seen here or sees the flag
		rx_held = true;
		__sync_synchronize();
		if (next == rx_out) {
			return false;
		}
		rx_held = false;
	}
	if (size > USB_NCM_FRAME_MAX) {
		stats.rx_dropped++;		// too big for the gateway: dropped
	} else {
		rx_ring[rx_in].len = size;
		memcpy(rx_ring[rx_in].data, src, size);
		__sync_synchronize();
		rx_in = next;
		stats.rx_frames++;
	}
	// Taken (copied above, or dropped and counted). The class driver gives the next datagram of the same NTB
	// only after tud_network_recv_renew: macOS packs several frames into one NTB in a burst, and without this call
	// the rest of it, and every NTB after it, never came (the link went dead both ways). Called from here it is
	// re-entrant safe: the driver notes it and goes on with the next datagram once this returns
	tud_network_recv_renew();
	return true;
}

uint16_t tud_network_xmit_cb(uint8_t *dst, void *ref, uint16_t arg)
{
	(void)ref;
	memcpy(dst, tx_frame.data, arg);
	return arg;
}

static void tx_kick(void *param)
{
	(void)param;
	tx_deferred = false;
	if (!tx_pending) {
		return;
	}
	if (!tud_ready() || !tud_network_can_xmit(tx_frame.len)) {
		stats.tx_busy++;
		return;		// usbNcmTick asks again
	}
	tud_network_xmit(NULL, tx_frame.len);
	stats.tx_frames++;
	__sync_synchronize();
	tx_pending = false;
}

static void defer_kick(void)	// in usb_device_enter
{
	if (!tx_deferred) {
		tx_deferred = true;
		usbd_defer_func(tx_kick, NULL, false);
	}
}

// ---- The consumer's side ----

bool usbNcmSendFrame(const uint8_t *frame, int length)
{
	if ((length <= 0) || (length > USB_NCM_FRAME_MAX) || !usb_device_enter()) {
		return false;
	}
	if (!usbNcmIsUp() || tx_pending) {
		usb_device_leave();
		return false;
	}
	memcpy(tx_frame.data, frame, (size_t)length);
	tx_frame.len = (uint16_t)length;
	tx_since = 0;	// this frame's wait: under steady traffic one is always pending, which is no stall
	__sync_synchronize();
	tx_pending = true;
	defer_kick();
	usb_device_leave();
	return true;
}

int usbNcmReceive(uint8_t *buf, int max)
{
	if (!usb_device_enter()) {
		return 0;
	}
	if (rx_out == rx_in) {
		usb_device_leave();
		return 0;
	}
	__sync_synchronize();
	const frame_t *f = &rx_ring[rx_out];
	int n = (f->len < max) ? f->len : max;

	memcpy(buf, f->data, (size_t)n);
	rx_out = (uint8_t)((rx_out + 1) % USB_NCM_RX_FRAMES);
	resume_held();
	usb_device_leave();
	return n;
}

static bool netif_select(bool network);

static void tick(uint32_t now_ms)
{
	// A host that never configures the network personality (seen on macOS 26) would leave the radio with no serial
	// port, no network and no debug link: after a switch (at run time, or the power-on setting), give up and go back
	// to serial. The time counts from the host's bus reset: a radio switched on away from any host waits for one
#if CONFIG_USB_SERIAL_REQUEST
	if (usb_device_take_serial_request()) {
		netif_select(false);	// asked for on endpoint 0 (USB_REQ_SERIAL_MODE)
		return;
	}
#endif
	if (switch_armed) {
		// The requested mode: the switch is made later, in the USB task, and is armed from the request
		if (usb_device_next_mode() != USB_MODE_NETWORK || usb_device_configured()) {
			switch_armed = false;
		} else if (!tud_connected()) {
			switch_ms = 0;
		} else if (switch_ms == 0) {
			switch_ms = (now_ms != 0) ? now_ms : 1;
		} else if ((now_ms - switch_ms) >= SWITCH_CONFIG_MS) {
			switch_armed = false;
			stats.switch_fallbacks++;
			usb_device_switch_mode(USB_MODE_SERIAL);
			return;
		}
	}
	if (!usbNcmIsUp()) {
		mounted_ms = 0;
		tx_since = 0;	// a stall timer left from before an unplug would fire the moment the cable is back
		return;
	}
	if (rx_in == rx_out) {
		resume_held();	// a backstop: the ring is empty, so nothing should be held
	}
	if (!tx_pending) {
		tx_since = 0;
	} else if (tx_since == 0) {
		tx_since = (now_ms != 0) ? now_ms : 1;
		defer_kick();
	} else if ((now_ms - tx_since) >= TX_STALL_MS) {
		// The host stopped taking frames (its bulk IN transfer never completes) and TinyUSB's buffers are full:
		// nothing more reaches it, ARP replies included. A re-enumeration resets both sides
		tx_since = 0;
		tx_pending = false;
		stats.tx_stalls++;
		usb_device_replug();
		return;
	} else {
		defer_kick();
	}
	if (mounted_ms == 0) {
		mounted_ms = (now_ms != 0) ? now_ms : 1;
		host_heard = false;
	} else if (!host_heard && ((now_ms - mounted_ms) >= COLD_BOOT_QUIET_MS)) {
		// macOS sometimes never activates the link after a switch or a cold boot in network mode: a re-enumeration
		// usually fixes it. If it doesn't, a run-time switch goes back to serial so the radio stays reachable
		if (quiet_reconnects >= QUIET_RECONNECTS) {
			if (runtime_switch) {
				runtime_switch = false;
				stats.switch_fallbacks++;
				usb_device_switch_mode(USB_MODE_SERIAL);
			}
			host_heard = true;	// no more tries until the next switch
			return;
		}
		quiet_reconnects++;
		stats.reconnects++;
		mounted_ms = (now_ms != 0) ? now_ms : 1;
		usb_device_replug();
	}
}

void usbNcmTick(uint32_t now_ms)
{
	if (usb_device_enter()) {
		tick(now_ms);
		usb_device_leave();
	}
}

void usbNcmStats(usb_ncm_stats_t *s)
{
	*s = stats;
}

static bool netif_select(bool network)
{
	switch_armed = network;
	switch_ms = 0;
	runtime_switch = network;
	quiet_reconnects = 0;
	return usb_device_switch_mode(network ? USB_MODE_NETWORK : USB_MODE_SERIAL);
}

static bool netif_selected(void)
{
	return usb_device_next_mode() == USB_MODE_NETWORK;
}

const hal_netif_t usb_ncm_netif = {
	.select = netif_select, .selected = netif_selected, .up = usbNcmIsUp, .send = usbNcmSendFrame,
	.receive = usbNcmReceive, .tick = usbNcmTick, .macs = usbNcmMacs, .stats = usbNcmStats, .frame_max = USB_NCM_FRAME_MAX,
};

#endif	// CONFIG_USB_NETWORK

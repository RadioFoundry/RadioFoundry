// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The USB personality switch (drivers/usb/usb_device.c, usb_ncm.c) against a host that takes the radio, misses the
// unplug a few times, or never configures it. The USB task runs here; the host link's passes run from its event wait
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "../../drivers/usb/usb_device.c"
#include "../../drivers/usb/usb_ncm.c"

const usb_ids_t board_usb_ids = { .vid = 1, .pid_serial = 2, .pid_network = 3, .manufacturer = "", .product = "" };

static int fails;
#define CHECK(c)	do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// The clock and the scheduler
static uint32_t now, run_until;
static jmp_buf done;
static int lock_held, lock_busy;	// lock_busy: so many tries find another task in the stack
static void (*deferred)(void *);

// The host: as it sees the radio, and the stack's state as TinyUSB keeps it
static int misses;			// so many unplugs it takes no notice of
static bool never_configures;
static usb_mode_t host_sees;		// the personality it enumerated last
static bool cfg, heard, up;
static uint32_t attached_at;
static int inits;
static uint32_t last_init;
static uint32_t switch_at;		// ask for the network then (0: not)
static bool stuck_in;			// it takes no frames

void usb_port_init(void) { }
void usb_port_soft_disconnect(bool d) { (void)d; }
void vTaskDelay(TickType_t t) { now += t; }
TickType_t xTaskGetTickCount(void) { return now; }
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b) { (void)b; return &lock_held; }
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *b) { (void)b; return &done; }
void rtos_task_create(TaskFunction_t t, const char *n, configSTACK_DEPTH_TYPE s, void *a, UBaseType_t p, StackType_t *st,
		      StaticTask_t *tcb, TaskHandle_t *h)
{
	(void)t, (void)n, (void)s, (void)a, (void)p, (void)st, (void)tcb, (void)h;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
	if (s != &lock_held) {
		return pdTRUE;
	}
	if (wait == 0 && lock_busy > 0) {
		lock_busy--;
		return 0;
	}
	CHECK(!lock_held);	// never nested: the mutex isn't recursive
	lock_held = 1;
	return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
	if (s == &lock_held) {
		CHECK(lock_held);
		lock_held = 0;
	}
	return pdTRUE;
}

bool tusb_init(uint8_t r, const tusb_rhport_init_t *i)
{
	(void)r, (void)i;
	inits++;
	last_init = now;
	up = true;
	cfg = heard = false;
	attached_at = now;
	if (misses > 0) {
		misses--;
		attached_at = UINT32_MAX;	// still talking to the radio it had
	}
	return true;
}

bool tud_deinit(uint8_t r)
{
	(void)r;
	CHECK(up && !live);
	up = false;
	deferred = NULL;	// lost with the queue
	return true;
}

bool tud_mounted(void) { return cfg; }
bool tud_connected(void) { return heard; }
bool tud_suspended(void) { return false; }
bool tud_ready(void) { return cfg; }
bool tud_connect(void) { return true; }
bool tud_disconnect(void) { return true; }
bool tud_control_xfer(uint8_t r, const tusb_control_request_t *q, void *b, uint16_t l)
{
	(void)r, (void)q, (void)b, (void)l;
	return true;
}
bool tud_control_status(uint8_t r, const tusb_control_request_t *q) { (void)r, (void)q; return true; }
bool tud_cdc_connected(void) { return cfg; }
uint32_t tud_cdc_available(void) { return 0; }
uint32_t tud_cdc_read(void *b, uint32_t l) { (void)b, (void)l; return 0; }
uint32_t tud_cdc_write(const void *b, uint32_t l) { (void)b; return l; }
uint32_t tud_cdc_write_flush(void) { return 0; }
void tud_network_recv_renew(void) { }
bool tud_network_can_xmit(uint16_t n) { (void)n; return !stuck_in; }
void tud_network_xmit(void *r, uint16_t a) { (void)r, (void)a; }

void usbd_defer_func(void (*f)(void *), void *p, bool isr)
{
	(void)p, (void)isr;
	CHECK(up && lock_held);		// into a stack that is up, and can't go down meanwhile
	deferred = f;
}

// The USB task waits for an event: 20 ms pass, the host does its part, the host link's task a pass
void tud_task_ext(uint32_t ms, bool isr)
{
	(void)ms, (void)isr;
	now += 20;
	if (attached_at != UINT32_MAX && now - attached_at >= 300) {
		heard = true;
		if (!never_configures && !cfg) {
			cfg = true;
			tud_mount_cb();
			host_sees = tud_descriptor_configuration_cb(0) == config_network ? USB_MODE_NETWORK : USB_MODE_SERIAL;
		}
	}
	if (switch_at != 0 && now >= switch_at) {
		switch_at = 0;
		CHECK(cfg);
		usb_ncm_netif.select(true);
	}
	void (*f)(void *) = deferred;
	deferred = NULL;
	if (f != NULL) {
		f(NULL);
	}
	usbNcmTick(now);	// the host link ticks the interface in either personality
	if (usb_device_mode() == USB_MODE_NETWORK) {
		static const uint8_t frame[60];
		if (stuck_in) {
			(void)usbNcmSendFrame(frame, sizeof(frame));
		} else if (cfg && host_sees == USB_MODE_NETWORK) {
			tud_network_recv_cb(frame, sizeof(frame));	// the host's DHCP and pings
			uint8_t b[600];
			while (usbNcmReceive(b, sizeof(b)) > 0) {
				(void)usbNcmSendFrame(b, 60);
			}
		}
	}
	if (now >= run_until) {
		longjmp(done, 1);
	}
}

static void power_on(void)
{
	started = live = reinit_pending = replug_pending = false;
	mode = next_mode = USB_MODE_SERIAL;
	inits = misses = lock_busy = lock_held = 0;
	never_configures = stuck_in = cfg = heard = up = false;
	memset(&stats, 0, sizeof(stats));
	usbNcmStackDown();
	cdc_start();
}

// Asks for the network and runs the USB task for ms. The task starts with the request waiting, the stack up from before
static void switch_net(uint32_t ms)
{
	started = true;
	usb_ncm_netif.select(true);
	run_until = now + ms;
	if (setjmp(done) == 0) {
		usb_task(NULL);
	}
}

int main(void)
{
	volatile uint32_t from;	// across the longjmp

	// The host takes the switch: network, one restart of the stack
	power_on();
	switch_net(5000);
	CHECK(usb_device_mode() == USB_MODE_NETWORK && host_sees == USB_MODE_NETWORK && usbNcmIsUp());
	CHECK(inits == 2 && stats.switch_fallbacks == 0 && stats.tx_stalls == 0);

	// It misses the unplug three times: the radio is made to come back until it is heard
	power_on();
	misses = 4;		// the first enumeration among them
	switch_net(25000);
	CHECK(host_sees == USB_MODE_NETWORK && usbNcmIsUp() && inits == 5);

	// Another task is in the stack when the switch comes: later, not lost
	power_on();
	lock_busy = 5;
	switch_net(5000);
	CHECK(host_sees == USB_MODE_NETWORK && inits == 2);

	// A frame left from the last network session, its stall timer running: not this session's stall
	power_on();
	tx_pending = tx_deferred = true;
	tx_since = 1;
	mounted_ms = 1;
	host_heard = true;
	switch_net(8000);
	CHECK(usbNcmIsUp() && stats.tx_stalls == 0 && inits == 2 && stats.tx_frames > 100);

	// Heard but never configured: serial again after SWITCH_CONFIG_MS, and no restarts before
	power_on();
	never_configures = true;
	switch_net(9000);
	CHECK(usb_device_mode() == USB_MODE_NETWORK && inits == 2);
	power_on();
	never_configures = true;
	switch_net(14000);
	CHECK(usb_device_mode() == USB_MODE_SERIAL && stats.switch_fallbacks == 1 && inits == 3);

	// Asked for right after the host configured the radio: it stays until the host had time to attach its drivers
	power_on();
	started = true;
	switch_at = now + 600;
	run_until = now + 3000;
	if (setjmp(done) == 0) {
		usb_task(NULL);
	}
	CHECK(switch_at == 0 && inits == 1 && usb_device_mode() == USB_MODE_SERIAL && cfg);
	power_on();
	started = true;
	switch_at = now + 600;
	from = now;
	run_until = now + 4100;
	if (setjmp(done) == 0) {
		usb_task(NULL);
	}
	CHECK(inits == 2 && usb_device_mode() == USB_MODE_NETWORK && last_init - from >= SETTLE_MS + 300);

	// The host stops taking frames: off the bus and on again
	power_on();
	stuck_in = true;
	switch_net(5000);
	CHECK(stats.tx_stalls >= 1 && inits >= 3);

	printf("usbSwitchTest: %s\n", fails == 0 ? "passed" : "FAILED");
	return fails != 0;
}

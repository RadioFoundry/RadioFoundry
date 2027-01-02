// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// USB device on TinyUSB: descriptors, the stack's task and the CDC-ACM stream (see usb_device.h)
#include <string.h>
#include "usb/usb_device.h"
#include "usb/usb_port.h"
#include "config.h"
#if CONFIG_USB_NETWORK
#include "usb/usb_ncm.h"
#endif
#include "tusb.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "app/rtos_static.h"

#define USB_TASK_PRIORITY	3	// with input; above the UI (core/app/app.c task table)
#ifndef USB_TASK_STACK
#define USB_TASK_STACK		256	// words; a board short of RAM sizes it to its chain (board.mk)
#endif
#define WRITE_TIMEOUT_MS	500	// give up on a host that stopped reading (a browser page can pause that long)
#define POWER_MA		100	// self powered (battery); what it may draw from the bus

enum { STR_LANGUAGE, STR_MANUFACTURER, STR_PRODUCT, STR_SERIAL, STR_CDC, STR_NCM, STR_MAC, STR_COUNT };
enum { ITF_CDC_COMM, ITF_CDC_DATA, ITF_COUNT };
#define STR_MS_OS		0xEE	// Microsoft OS 1.0 string descriptor: Windows 10 binds NCM from it (spec 16)
#define MS_VENDOR_CODE		0x47
#define REATTACH_FLUSH_MS	50	// a reattach waits this long for the reply before it to leave
#define REATTACH_GAP_MS		500	// and is off the bus this long: a host that gave up on the port drops it for good,
				// and one took 100 ms on a personality switch for no unplug at all
#define SETTLE_MS		3000	// and not before this long after the host configured the radio: macOS is still attaching
				// its drivers then, and one unplug there (0.5 s in) left its port dead until a replug
#define REINIT_POLL_MS		100	// how often the USB task looks for a reinit asked for
#define REATTACH_RETRY_MS	4000	// a reattach or a switch no host took is made again this much later
#define REATTACH_TRIES		15	// for about a minute

// docs/spec/hardware-dm1701.md 16: interrupt IN 0x82 (8 bytes), bulk OUT 0x01 / IN 0x81 (64 bytes)
#define EP_CDC_NOTIFY		0x82
#define EP_CDC_OUT		0x01
#define EP_CDC_IN		0x81
#define CDC_NOTIFY_SIZE		8
#define CDC_DATA_SIZE		64

static volatile usb_mode_t mode = USB_MODE_SERIAL;
static volatile usb_mode_t next_mode = USB_MODE_SERIAL;	// what the stack starts as the next time
static SemaphoreHandle_t rx_ready;
static volatile bool started;
static volatile bool reinit_pending;	// cdc_reattach asked the USB task to start the stack again
static volatile bool replug_pending;	// as reinit_pending, for a switch or a network link gone quiet
// The stack is up: false while a reattach takes it down and starts it again. The CDC calls of other tasks run under
// stack_lock, so none is inside the stack while it is taken down
static volatile bool live;
static SemaphoreHandle_t stack_lock;
#if CONFIG_USB_SERIAL_REQUEST
static volatile bool serial_requested;	// USB_REQ_SERIAL_MODE came in on endpoint 0
#endif

void usb_device_set_mode(usb_mode_t m)
{
#if !CONFIG_USB_NETWORK
	m = USB_MODE_SERIAL;	// not built
#endif
	if (!started) {
		mode = next_mode = m;
	}
}

bool usb_device_switch_mode(usb_mode_t m)
{
#if CONFIG_USB_NETWORK
	if (!started) {
		mode = next_mode = m;
		return true;
	}
	if (m == next_mode) {	// it is there, or on its way
		return true;
	}
	next_mode = m;
	usb_device_replug();
	return true;
#else
	return m == USB_MODE_SERIAL;
#endif
}

void usb_device_replug(void)
{
	replug_pending = true;
}

usb_mode_t usb_device_mode(void)
{
	return mode;
}

usb_mode_t usb_device_next_mode(void)
{
	return next_mode;
}

bool usb_device_configured(void)
{
	return live && tud_mounted();
}

// ---- Descriptors (TinyUSB asks for them from its task) ----

static tusb_desc_device_t device_desc = {
	.bLength = sizeof(tusb_desc_device_t),
	.bDescriptorType = TUSB_DESC_DEVICE,
	.bcdUSB = 0x0200,
	// Interface association: CDC is two interfaces
	.bDeviceClass = TUSB_CLASS_MISC,
	.bDeviceSubClass = MISC_SUBCLASS_COMMON,
	.bDeviceProtocol = MISC_PROTOCOL_IAD,
	.bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
	.iManufacturer = STR_MANUFACTURER,
	.iProduct = STR_PRODUCT,
	.iSerialNumber = STR_SERIAL,
	.bNumConfigurations = 1,
};

#define CONFIG_SERIAL_LEN	(TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)

static const uint8_t config_serial[CONFIG_SERIAL_LEN] = {
	TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_SERIAL_LEN, TUSB_DESC_CONFIG_ATT_SELF_POWERED, POWER_MA),
	TUD_CDC_DESCRIPTOR(ITF_CDC_COMM, STR_CDC, EP_CDC_NOTIFY, CDC_NOTIFY_SIZE, EP_CDC_OUT, EP_CDC_IN, CDC_DATA_SIZE),
};

#if CONFIG_USB_NETWORK
// docs/spec/hardware-dm1701.md 16: notification IN 0x82 (16 bytes, 16 ms), bulk OUT 0x01 / IN 0x81 (64 bytes)
enum { ITF_NCM_COMM, ITF_NCM_DATA, ITF_NCM_COUNT };
#define EP_NCM_NOTIFY		0x82
#define EP_NCM_OUT		0x01
#define EP_NCM_IN		0x81
#define NCM_NOTIFY_SIZE		16
#define NCM_NOTIFY_INTERVAL	16
#define NCM_DATA_SIZE		64
#define CONFIG_NETWORK_LEN	(TUD_CONFIG_DESC_LEN + TUD_CDC_NCM_DESC_LEN)

static const uint8_t config_network[CONFIG_NETWORK_LEN] = {
	TUD_CONFIG_DESCRIPTOR(1, ITF_NCM_COUNT, 0, CONFIG_NETWORK_LEN, TUSB_DESC_CONFIG_ATT_SELF_POWERED, POWER_MA),
	TUD_CDC_NCM_DESCRIPTOR(ITF_NCM_COMM, STR_NCM, STR_MAC, EP_NCM_NOTIFY, NCM_NOTIFY_SIZE, EP_NCM_OUT, EP_NCM_IN,
			       NCM_DATA_SIZE, CFG_TUD_NET_MTU, NCM_NOTIFY_INTERVAL, 0),
};

// Windows 10: the extended compat ID "WINNCM" for interface 0 (Microsoft OS 1.0 descriptors, vendor code 0x47)
static const uint8_t ms_compat_id[40] = {
	40, 0, 0, 0,		// dwLength
	0x00, 0x01,		// bcdVersion 1.00
	0x04, 0x00,		// wIndex: extended compat ID
	1,			// bCount: one function section
	0, 0, 0, 0, 0, 0, 0,	// reserved
	ITF_NCM_COMM, 1,	// bFirstInterfaceNumber, reserved
	'W', 'I', 'N', 'N', 'C', 'M', 0, 0,	// compatibleID
	0, 0, 0, 0, 0, 0, 0, 0,		// subCompatibleID
	0, 0, 0, 0, 0, 0,		// reserved
};

#if CONFIG_USB_SERIAL_REQUEST
bool usb_device_take_serial_request(void)
{
	bool r = serial_requested;

	serial_requested = false;
	return r;
}
#endif

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request)
{
#if CONFIG_USB_SERIAL_REQUEST
	// The host asks for the serial personality (a web page over WebUSB, which reaches endpoint 0 but neither the
	// adapter's interfaces nor UDP): vendor, to the device, no data. Carried out from the NCM tick, after the status
	if ((mode == USB_MODE_NETWORK) && (request->bmRequestType == 0x40) && (request->bRequest == USB_REQ_SERIAL_MODE)) {
		if (stage == CONTROL_STAGE_SETUP) {
			return tud_control_status(rhport, request);
		}
		if (stage == CONTROL_STAGE_ACK) {
			serial_requested = true;
		}
		return true;
	}
#endif
	if ((mode != USB_MODE_NETWORK) || (request->bRequest != MS_VENDOR_CODE) || (request->wIndex != 0x0004)) {
		return false;	// stalled
	}
	if (stage != CONTROL_STAGE_SETUP) {
		return true;
	}
	uint16_t len = (request->wLength < sizeof(ms_compat_id)) ? request->wLength : sizeof(ms_compat_id);
	return tud_control_xfer(rhport, request, (void *)(uintptr_t)ms_compat_id, len);
}
#endif

uint8_t const *tud_descriptor_device_cb(void)
{
	device_desc.idVendor = board_usb_ids.vid;
	device_desc.idProduct = board_usb_ids.pid_serial;
#if CONFIG_USB_NETWORK
	if (mode == USB_MODE_NETWORK) {
		device_desc.idProduct = board_usb_ids.pid_network;	// a separate PID, so Windows binds another driver
	}
#endif
	device_desc.bcdDevice = board_usb_ids.bcd_device;
	return (const uint8_t *)&device_desc;
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
	(void)index;
#if CONFIG_USB_NETWORK
	if (mode == USB_MODE_NETWORK) {
		return config_network;
	}
#endif
	return config_serial;
}

static uint16_t string_buf[1 + 32];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
	(void)langid;
	char serial[25];
	const char *s = NULL;
	uint8_t n = 0;

	switch (index) {
	case STR_LANGUAGE:
		string_buf[1] = 0x0409;	// English (US)
		n = 1;
		break;
	case STR_MANUFACTURER:
		s = board_usb_ids.manufacturer;
		break;
	case STR_PRODUCT:
		s = board_usb_ids.product;
		break;
	case STR_SERIAL:
		serial[0] = '\0';
		if (board_usb_ids.serial_number != NULL) {
			board_usb_ids.serial_number(serial, sizeof(serial));
		}
		if (serial[0] == '\0') {
			strcpy(serial, "0");
		}
		s = serial;
		break;
	case STR_CDC:
		s = board_usb_ids.serial_interface;
		break;
#if CONFIG_USB_NETWORK
	case STR_NCM:
		s = "DMR IP gateway";
		break;
	case STR_MAC: {
		static const char hex[] = "0123456789ABCDEF";
		uint8_t host[6], radio[6];

		usbNcmMacs(host, radio);
		for (int i = 0; i < 6; i++) {
			serial[2 * i] = hex[host[i] >> 4];
			serial[2 * i + 1] = hex[host[i] & 0x0F];
		}
		serial[12] = '\0';
		s = serial;
		break;
	}
	case STR_MS_OS:
		if (mode != USB_MODE_NETWORK) {
			return NULL;
		}
		s = "MSFT100";
		break;
#endif
	default:
		return NULL;
	}

	if (s != NULL) {
		while ((s[n] != '\0') && (n < 32)) {
			string_buf[1 + n] = (uint8_t)s[n];
			n++;
		}
	}
#if CONFIG_USB_NETWORK
	if (index == STR_MS_OS) {
		string_buf[1 + n++] = MS_VENDOR_CODE;	// bMS_VendorCode, bPad 0
	}
#endif
	string_buf[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
	return string_buf;
}

// ---- Stack task and callbacks ----

void tud_cdc_rx_cb(uint8_t itf)
{
	(void)itf;
	if (rx_ready != NULL) {
		xSemaphoreGive(rx_ready);
	}
}

static TickType_t mounted_at;	// the USB task's

void tud_mount_cb(void)
{
	mounted_at = xTaskGetTickCount();
}

static void usb_task(void *arg)
{
	(void)arg;
	const tusb_rhport_init_t init = { .role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL };

	tusb_init(0, &init);	// in the task that runs tud_task (TinyUSB's rule with an RTOS)
	live = true;
	started = true;
	uint8_t tries = 0;
	bool mount = false;	// the tries go on until the host configured the radio, not only until it was heard
	TickType_t at = 0;
	for (;;) {
		tud_task_ext(REINIT_POLL_MS, false);	// the stack's events, and now and then a reinit asked for
		if (reinit_pending || replug_pending) {
			mount = reinit_pending;
			reinit_pending = replug_pending = false;
			tries = REATTACH_TRIES;
			at = xTaskGetTickCount();
		} else if (tries > 0 && tries < REATTACH_TRIES && (mount ? tud_mounted() : tud_connected())) {
			// The host has the port again (before the first try this is the old connection). After a switch its
			// first request is enough: a computer can take longer than a retry to find a driver
			tries = 0;
		}
		if (tries == REATTACH_TRIES && tud_mounted() && (xTaskGetTickCount() - mounted_at) < pdMS_TO_TICKS(SETTLE_MS)) {
			at = xTaskGetTickCount();
			continue;
		}
		// The lock is never waited for here: its holder may be waiting for this task to take an event
		if (tries > 0 && (xTaskGetTickCount() - at) >= pdMS_TO_TICKS(REATTACH_RETRY_MS) * (REATTACH_TRIES - tries) &&
		    xSemaphoreTake(stack_lock, 0) == pdTRUE) {
			// What a power-on does: the stack and the controller from reset, the host seeing an unplug for the gap.
			// Nothing of the last connection is left then: a soft disconnect alone leaves the stack configured, and
			// when the host missed it, nothing here noticed that the link was dead.
			// Again until a host takes the port: one that gave up on it while the radio transmitted may ignore the
			// first comeback, as it does a replug made too soon
			tries--;
			live = false;
#if CONFIG_USB_NETWORK
			usbNcmStackDown();
#endif
			xSemaphoreGive(stack_lock);
			tud_deinit(0);
			vTaskDelay(pdMS_TO_TICKS(REATTACH_GAP_MS));
			mode = next_mode;	// the descriptors follow it from here on
			usb_port_init();
			tusb_init(0, &init);
			live = true;
		}
	}
}

// ---- The CDC-ACM stream ----

bool usb_device_enter(void)
{
	if (!live) {
		return false;
	}
	xSemaphoreTake(stack_lock, portMAX_DELAY);
	if (!live) {
		xSemaphoreGive(stack_lock);
		return false;
	}
	return true;
}

void usb_device_leave(void)
{
	xSemaphoreGive(stack_lock);
}

static bool cdc_start(void)
{
	if (rx_ready != NULL) {
		return true;
	}
	stack_lock = RTOS_MUTEX();
	rx_ready = RTOS_BINARY();
	usb_port_init();
	RTOS_TASK(usb_task, "usb", USB_TASK_STACK, NULL, USB_TASK_PRIORITY, NULL);
	return true;
}

static bool cdc_connected(void)
{
	if (mode != USB_MODE_SERIAL || !usb_device_enter()) {
		return false;
	}
	bool c = tud_cdc_connected();
	usb_device_leave();
	return c;
}

// tud_ready is also false on a suspended bus: with VBUS sensing off, a pulled cable reads only as that
static bool cdc_present(void)
{
	if (mode != USB_MODE_SERIAL || !usb_device_enter()) {
		return false;
	}
	bool p = tud_ready();
	usb_device_leave();
	return p;
}

static bool cdc_rx_waiting(void)
{
	if (!usb_device_enter()) {
		return false;
	}
	bool any = tud_cdc_available() > 0;
	usb_device_leave();
	return any;
}

// The host raised DTR (it opened the port). A platform whose IN endpoint toggle can fall out of step with the host's
// across opens brings it back in step here (usb_port.h); the default does nothing
__attribute__((weak)) void usb_port_dtr_rise(uint8_t ep)
{
	(void)ep;
}

void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
	(void)rts;
	if (itf == 0 && dtr) {
		usb_port_dtr_rise(EP_CDC_IN);
	}
}

static size_t cdc_read(uint8_t *buf, size_t max)
{
	if (!usb_device_enter()) {
		return 0;
	}
	size_t n = tud_cdc_available() != 0 ? tud_cdc_read(buf, (uint32_t)max) : 0u;
	usb_device_leave();
	return n;
}

static bool cdc_wait_rx(uint32_t timeout_ms)
{
	if (cdc_rx_waiting()) {
		return true;
	}
	if (rx_ready == NULL) {
		vTaskDelay(pdMS_TO_TICKS(timeout_ms));
		return false;
	}
	xSemaphoreTake(rx_ready, pdMS_TO_TICKS(timeout_ms));
	return cdc_rx_waiting();
}

static size_t cdc_write(const uint8_t *buf, size_t len)
{
	size_t done = 0;
	uint32_t waited = 0;

	if (!usb_device_enter()) {
		return 0;
	}
	while (done < len) {
		uint32_t n = tud_cdc_write(buf + done, (uint32_t)(len - done));

		done += n;
		tud_cdc_write_flush();
		if (n > 0) {
			waited = 0;	// the time-out is for a host that stopped, not a slow one
		} else {
			if (!tud_cdc_connected() || (waited >= WRITE_TIMEOUT_MS)) {
				break;
			}
			vTaskDelay(1);
			waited++;
		}
	}
	usb_device_leave();
	return done;
}

// What a power-on does for the port, without one: the USB task stops the stack, resets the controller and starts it
// again, and the host finds the port anew. A soft disconnect alone isn't enough: a controller upset by the radio's own
// transmission can stay deaf to the host until it is reset
static void cdc_reattach(void)
{
	if (!started) {
		return;
	}
	vTaskDelay(pdMS_TO_TICKS(REATTACH_FLUSH_MS));	// the last reply on its way
	reinit_pending = true;
}

const hal_stream_t usb_cdc_stream = {
	.start = cdc_start,
	.connected = cdc_connected,
	.read = cdc_read,
	.wait_rx = cdc_wait_rx,
	.write = cdc_write,
	.reattach = cdc_reattach,
	.present = cdc_present,
};

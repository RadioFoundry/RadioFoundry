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
#include "device/usbd_pvt.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#define USB_TASK_PRIORITY	3	// with input; above the UI (core/app/app.c task table)
#define USB_TASK_STACK		256	// words
#define WRITE_TIMEOUT_MS	500	// give up on a host that stopped reading (a browser page can pause that long)
#define POWER_MA		100	// self powered (battery); what it may draw from the bus

enum { STR_LANGUAGE, STR_MANUFACTURER, STR_PRODUCT, STR_SERIAL, STR_CDC, STR_NCM, STR_MAC, STR_COUNT };
enum { ITF_CDC_COMM, ITF_CDC_DATA, ITF_COUNT };
#define STR_MS_OS		0xEE	// Microsoft OS 1.0 string descriptor: Windows 10 binds NCM from it (spec 16)
#define MS_VENDOR_CODE		0x47
#define RECONNECT_GAP_MS	100	// D+ released this long on a personality switch, so the host sees an unplug
#define REATTACH_FLUSH_MS	50	// a reattach waits this long for the reply before it to leave
#define REATTACH_GAP_MS		500	// and is off the bus this long: a host that gave up on the port drops it for good
#define REINIT_POLL_MS		100	// how often the USB task looks for a reinit asked for
#define REATTACH_RETRY_MS	4000	// a reattach no host took is made again this much later
#define REATTACH_TRIES		15	// for about a minute
// A stuck IN endpoint: bytes waiting to go to the host, none taken for this long, and the host sending since. The
// host is reading then (it sends requests), so the controller is wedged: the stack is reattached as at power-on
// (cdc_reattach). Seen on a bench radio in long CPS reads (2026-12-07): a reply lost 256 bytes, then nothing more went
// out while requests still came in, until a power cycle
#define TX_STUCK_MS		3000

// docs/spec/hardware-dm1701.md 16: interrupt IN 0x82 (8 bytes), bulk OUT 0x01 / IN 0x81 (64 bytes)
#define EP_CDC_NOTIFY		0x82
#define EP_CDC_OUT		0x01
#define EP_CDC_IN		0x81
#define CDC_NOTIFY_SIZE		8
#define CDC_DATA_SIZE		64

static volatile usb_mode_t mode = USB_MODE_SERIAL;
static volatile uint32_t rx_ms;		// the last bytes from the host (ms)
static volatile uint32_t tx_pending_ms;	// since when bytes wait to go out without one taken, 0 = none waiting
static volatile uint32_t tx_stalls, write_timeouts;
#define SNAP_WORDS		17
static uint32_t snap[SNAP_WORDS];
static uint8_t snap_n;
static SemaphoreHandle_t rx_ready;
static volatile bool started;
static volatile bool reinit_pending;	// cdc_reattach asked the USB task to start the stack again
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
		mode = m;
	}
}

bool usb_device_switch_mode(usb_mode_t m)
{
#if CONFIG_USB_NETWORK
	if (!started) {
		mode = m;
		return true;
	}
	if (m == mode) {
		return true;
	}
	tud_disconnect();
	vTaskDelay(pdMS_TO_TICKS(RECONNECT_GAP_MS));
	mode = m;	// the descriptors follow it from here on
	tud_connect();
	return true;
#else
	return m == USB_MODE_SERIAL;
#endif
}

usb_mode_t usb_device_mode(void)
{
	return mode;
}

bool usb_device_configured(void)
{
	return started && tud_mounted();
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

static uint32_t now_ms(void)
{
	uint32_t ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
	return ms != 0 ? ms : 1u;	// 0 means none
}

// An IN transfer done: the host takes bytes, so whatever still waits isn't stuck
void tud_cdc_tx_complete_cb(uint8_t itf)
{
	(void)itf;
	if (tx_pending_ms != 0) {
		tx_pending_ms = now_ms();
	}
}

// Whether the IN endpoint is stuck (TX_STUCK_MS), from the USB task: bytes waiting since tx_pending_ms
static bool tx_stuck(void)
{
	if (mode != USB_MODE_SERIAL || !tud_mounted() || !tud_cdc_connected() ||
	    tud_cdc_write_available() >= CFG_TUD_CDC_TX_BUFSIZE) {
		tx_pending_ms = 0;
		return false;
	}
	uint32_t now = now_ms(), since = tx_pending_ms;
	if (since == 0) {
		tx_pending_ms = now;
		return false;
	}
	return now - since >= TX_STUCK_MS && (int32_t)(rx_ms - since) > 0;
}

void usb_device_stats(uint32_t *stalls, uint32_t *timeouts)
{
	*stalls = tx_stalls;
	*timeouts = write_timeouts;
}

uint8_t usb_device_snapshot(const uint32_t **words)
{
	*words = snap;
	return snap_n;
}

// The controller as the stuck IN endpoint left it, for the debug link: where the transfer stopped
static void take_snapshot(void)
{
	uint8_t n = 0;
	if (usb_port_snapshot != NULL) {
		n = usb_port_snapshot(snap, SNAP_WORDS - 2u);
	}
	snap[n++] = tud_cdc_write_available();
	// The stack's own view: an IN endpoint it still holds busy while the controller has no transfer for it is a
	// completion the stack never got (2026-12-09: both IN descriptors idle, 26 bytes waiting)
	snap[n++] = (uint32_t)usbd_edpt_busy(0, EP_CDC_IN) | ((uint32_t)usbd_edpt_busy(0, EP_CDC_OUT) << 1);
	snap_n = n;
}

void tud_cdc_rx_cb(uint8_t itf)
{
	(void)itf;
	rx_ms = now_ms();
	if (rx_ready != NULL) {
		xSemaphoreGive(rx_ready);
	}
}

static void usb_task(void *arg)
{
	(void)arg;
	const tusb_rhport_init_t init = { .role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL };

	tusb_init(0, &init);	// in the task that runs tud_task (TinyUSB's rule with an RTOS)
	live = true;
	started = true;
	uint8_t tries = 0;
	TickType_t at = 0;
	for (;;) {
		tud_task_ext(REINIT_POLL_MS, false);	// the stack's events, and now and then a reinit asked for
		if (reinit_pending) {
			reinit_pending = false;
			tries = REATTACH_TRIES;
			at = xTaskGetTickCount();
		} else if (tries > 0 && tud_mounted()) {
			tries = 0;			// the host has the port again
		} else if (tries == 0 && tx_stuck()) {
			take_snapshot();
			tx_stalls++;
			tx_pending_ms = 0;
			tries = REATTACH_TRIES;		// at once (the first retry's wait is 0), then as a reattach asked for
			at = xTaskGetTickCount();
		}
		if (tries > 0 && (xTaskGetTickCount() - at) >= pdMS_TO_TICKS(REATTACH_RETRY_MS) * (REATTACH_TRIES - tries)) {
			// What a power-on does: the stack and the controller from reset, the host seeing an unplug for the gap.
			// Again until a host takes the port: one that gave up on it while the radio transmitted may ignore the
			// first comeback, as it does a replug made too soon
			tries--;
			xSemaphoreTake(stack_lock, portMAX_DELAY);	// a CDC call still running ends first
			live = false;
			xSemaphoreGive(stack_lock);
			tud_deinit(0);
			vTaskDelay(pdMS_TO_TICKS(REATTACH_GAP_MS));
			usb_port_init();
			tusb_init(0, &init);
			live = true;
		}
	}
}

// ---- The CDC-ACM stream ----

// A CDC call into the stack: false (nothing to do) while it is down
static bool stack_enter(void)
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

static void stack_leave(void)
{
	xSemaphoreGive(stack_lock);
}

static bool cdc_start(void)
{
	if (rx_ready != NULL) {
		return true;
	}
	stack_lock = xSemaphoreCreateMutex();
	rx_ready = xSemaphoreCreateBinary();
	if (rx_ready == NULL || stack_lock == NULL) {
		return false;
	}
	usb_port_init();
	return xTaskCreate(usb_task, "usb", USB_TASK_STACK, NULL, USB_TASK_PRIORITY, NULL) == pdPASS;
}

static bool cdc_connected(void)
{
	if (mode != USB_MODE_SERIAL || !stack_enter()) {
		return false;
	}
	bool c = tud_cdc_connected();
	stack_leave();
	return c;
}

static bool cdc_rx_waiting(void)
{
	if (!stack_enter()) {
		return false;
	}
	bool any = tud_cdc_available() > 0;
	stack_leave();
	return any;
}

static size_t cdc_read(uint8_t *buf, size_t max)
{
	if (!stack_enter()) {
		return 0;
	}
	size_t n = tud_cdc_available() != 0 ? tud_cdc_read(buf, (uint32_t)max) : 0u;
	stack_leave();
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

	if (!stack_enter()) {
		return 0;
	}
	while (done < len) {
		uint32_t n = tud_cdc_write(buf + done, (uint32_t)(len - done));

		done += n;
		tud_cdc_write_flush();
		if (n > 0) {
			waited = 0;	// the time-out is for a host that stopped, not a slow one
		} else {
			if (!tud_cdc_connected()) {
				break;
			}
			if (waited >= WRITE_TIMEOUT_MS) {
				write_timeouts++;
				break;
			}
			vTaskDelay(1);
			waited++;
		}
	}
	stack_leave();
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
};

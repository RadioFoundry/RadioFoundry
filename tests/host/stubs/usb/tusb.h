// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for tusb.h, for usbSwitchTest only: the types, the numbers and the calls drivers/usb takes from TinyUSB.
// The descriptors' contents don't matter here, only which personality's is asked for
#ifndef USB_STUB_TUSB_H
#define USB_STUB_TUSB_H

#include <stdbool.h>
#include <stdint.h>

#define CFG_TUD_ENDPOINT0_SIZE	64
#define CFG_TUD_NET_MTU		1514

enum { TUSB_DESC_DEVICE = 1, TUSB_DESC_STRING = 3 };
enum { TUSB_CLASS_MISC = 0xEF, MISC_SUBCLASS_COMMON = 2, MISC_PROTOCOL_IAD = 1 };
enum { TUSB_ROLE_DEVICE = 1, TUSB_SPEED_FULL = 0 };
#define TUSB_DESC_CONFIG_ATT_SELF_POWERED	0x40

#define TUD_CONFIG_DESC_LEN	1
#define TUD_CDC_DESC_LEN	1
#define TUD_CDC_NCM_DESC_LEN	2
#define TUD_CONFIG_DESCRIPTOR(num, itfs, str, len, att, ma)	(uint8_t)(len)
#define TUD_CDC_DESCRIPTOR(itf, str, epn, epns, epo, epi, size)	(uint8_t)(epn)
#define TUD_CDC_NCM_DESCRIPTOR(itf, str, mac, epn, epns, epo, epi, size, mtu, ms, cap)	(uint8_t)(epn), (uint8_t)(epo)

typedef struct {
	uint8_t bLength, bDescriptorType;
	uint16_t bcdUSB;
	uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
	uint16_t idVendor, idProduct, bcdDevice;
	uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
} tusb_desc_device_t;

typedef struct {
	uint8_t bmRequestType, bRequest;
	uint16_t wValue, wIndex, wLength;
} tusb_control_request_t;

typedef struct {
	int role, speed;
} tusb_rhport_init_t;

enum { CONTROL_STAGE_IDLE, CONTROL_STAGE_SETUP, CONTROL_STAGE_DATA, CONTROL_STAGE_ACK };

bool tusb_init(uint8_t rhport, const tusb_rhport_init_t *init);
bool tud_deinit(uint8_t rhport);
void tud_task_ext(uint32_t timeout_ms, bool in_isr);
bool tud_mounted(void);
bool tud_connected(void);
bool tud_suspended(void);
bool tud_ready(void);
bool tud_connect(void);
bool tud_disconnect(void);
bool tud_control_xfer(uint8_t rhport, const tusb_control_request_t *request, void *buf, uint16_t len);
bool tud_control_status(uint8_t rhport, const tusb_control_request_t *request);
bool tud_cdc_connected(void);
uint32_t tud_cdc_available(void);
uint32_t tud_cdc_read(void *buf, uint32_t len);
uint32_t tud_cdc_write(const void *buf, uint32_t len);
uint32_t tud_cdc_write_flush(void);
void tud_network_recv_renew(void);
bool tud_network_can_xmit(uint16_t size);
void tud_network_xmit(void *ref, uint16_t arg);

#endif

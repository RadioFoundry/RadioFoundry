// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D host link: KISS/SLIP framing over USART6 (PA11 TX, PA12 RX, 115200 8N1) and the AX.25 helpers a radio
// backend needs. This is transport only. It does not key the BK4819: the chip's FSK engine is FFSK 1200/1800 or
// 1200/2400, not Bell 202 (1200/2200), so it cannot carry standard APRS/AX.25 AFSK. See docs/spec/rt4d-aprs.md.
#ifndef RT4D_HOST_LINK_H
#define RT4D_HOST_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RT4D_KISS_MAX_FRAME	330u	// AX.25 UI frame with a full APRS information field
#define RT4D_HOST_TLV_MAX	612u	// one TLV fragment from the K1 gateway (DMR bearer MTU + margin)

// One TLV fragment arrived from the host (K1 vendor KISS command 0x0D). The bytes are the complete
// TLV frame (rt4d_tlv.c) to feed toward the air bearer. Null drops them.
typedef void (*rt4d_host_tlv_cb)(const uint8_t *frame, size_t len, void *ctx);

// A complete KISS data frame arrived from the host. The bytes are the AX.25 frame without its FCS: the radio
// backend appends the FCS and does the HDLC framing.
typedef void (*rt4d_host_frame_cb)(const uint8_t *frame, size_t len, void *ctx);
// Bytes go out to the host (already KISS-encoded).
typedef void (*rt4d_host_send_cb)(const uint8_t *data, size_t len, void *ctx);

void rt4d_host_init(rt4d_host_send_cb send, rt4d_host_frame_cb frame, void *ctx);
void rt4d_host_enable(bool on);
bool rt4d_host_enabled(void);

// Drain the receive ring and dispatch complete KISS frames. Call from the main loop.
void rt4d_host_poll(void);

#if defined(RT4D_K1_ECHO)
// One-boot USART6 diagnostic: print the register readback, poll STS/DT for 6 s with interrupts still off, then
// enable USART6_IRQn and echo from the handler. Proves PA12 (MUX8, pull-up), baud and the vector table separately.
void rt4d_k1_echo_boot(void);
#endif

// Queue one AX.25 frame to the host as a KISS data frame.
void rt4d_host_send_frame(const uint8_t *ax25, size_t len);

// Register the handler for host->radio TLV fragments (KISS vendor command 0x0D).
void rt4d_host_set_tlv_handler(rt4d_host_tlv_cb cb, void *ctx);
// Queue one TLV fragment to the host as a KISS vendor command 0x0D frame. False when len is 0 or
// exceeds RT4D_HOST_TLV_MAX.
bool rt4d_host_send_tlv(const uint8_t *tlv, size_t len);

// Feed bytes from the UART receive interrupt (or a test).
void rt4d_host_feed(const uint8_t *data, size_t len);

// AX.25 FCS: CRC-16/X.25 (poly 0x1021 reflected, init 0xFFFF, xorout 0xFFFF), sent low byte first.
uint16_t rt4d_ax25_fcs(const uint8_t *data, size_t len);

// HDLC bit-stuffing into out (no flags). Returns the stuffed length, or 0 if cap is too small.
size_t rt4d_hdlc_stuff(const uint8_t *in, size_t len, uint8_t *out, size_t cap);

#endif

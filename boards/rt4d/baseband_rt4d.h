// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D DMR baseband link: USART3 at 115200 8N1 on PA6 (RX) and PA7 (TX), with PB1 as the power/reset gate. Frames
// are 0x68 ... 0x10 with a big-endian length and a big-endian one's-complement sum (hardware-rt4d.md, "DMR baseband").
#ifndef RT4D_BASEBAND_H
#define RT4D_BASEBAND_H

#include <stdint.h>
#include <stdbool.h>
#include "audio_bridge.h"

#define RT4D_BB_START	0x68u
#define RT4D_BB_END	0x10u
#define RT4D_BB_OVERHEAD	9u	// start, command, two bytes, checksum, length and the end byte
#define RT4D_BB_MAX_PAYLOAD	0x1FFu

// P25/NXDN symbol stream frames from the patched HF6853: 5F 5F len_hi len_lo payload[len] 55 AA,
// payload D1 06 + 36 packed dibits (4800 sym/s: 144 symbols; 2400 sym/s: first 18 bytes = 72 symbols).
#define RT4D_TAP_START	0x5Fu
#define RT4D_TAP_BYTES	36u

// The power gate: low for 200 ms, then high, before the first frame
void rt4d_baseband_power_on(void);

// Configure USART3 (PA6 RX / PA7 TX, 115200 8N1) and the receive ring. Call power_on first.
void rt4d_baseband_init(void);
// Same once per power-on/reset; later calls keep the running link and queues intact (VFO auto-detect tunes).
// Returns true when this call initialized the link (caller may need the baseband boot delay).
bool rt4d_baseband_ensure_init(void);

// Raw recovery pass-through: USART6 (K1) <-> USART3 (HF6853), bytes forwarded in the interrupts, while the
// normal 0x68 parser and poll are suspended. Entering pulses PB1 (power_on) so the BK7252 bootloader sees the
// host's connect frame. Call from the host link, not from an interrupt.
void rt4d_baseband_passthrough(bool on);
bool rt4d_baseband_passthrough_active(void);
// Clean DMR update bridge for the diagnostic build: no debug text, red LED, auto-reset on idle.
void rt4d_baseband_dmr_update_enter(void);
void rt4d_baseband_dmr_update_exit(void);
bool rt4d_baseband_passthrough_clean(void);
// Queue one host->module byte from the USART6 interrupt (refreshes the bridge idle timer).
void rt4d_baseband_passthrough_host_byte(uint8_t b);
// Drain both bridge queues to the USARTs; call from the K1 host task while the bridge is active.
void rt4d_baseband_bridge_pump(void);
// Diagnostic counters (K1 diagnostics).
uint32_t rt4d_baseband_replies_count(void);
uint32_t rt4d_baseband_tap_seen_count(void);
// Diagnostic byte/frame counters (USART3 bytes, RX errors, 5F magic bytes, D1 06/D1 08 frames, bad tap frames).
uint32_t rt4d_baseband_rx_bytes_count(void);
uint32_t rt4d_baseband_rx_errors_count(void);
uint32_t rt4d_baseband_tap_magic_count(void);
uint32_t rt4d_baseband_d106_count(void);
uint32_t rt4d_baseband_d108_count(void);
uint32_t rt4d_baseband_tap_bad_count(void);
// Bench raw sniffer: mirror every HF6853 byte to K1 while the normal parser runs.
void rt4d_baseband_sniff(bool on);
bool rt4d_baseband_sniff_active(void);
uint32_t rt4d_baseband_sniff_bytes_count(void);
bool rt4d_baseband_sniff_pump(void);

// Write a whole frame and wait up to timeout_ms for a reply carrying the same command. False on timeout.
bool rt4d_baseband_send(const uint8_t *frame, uint16_t len, uint16_t timeout_ms);

// Drain the receive ring and parse every complete frame. Call from the main loop. The last reply is kept for
// rt4d_baseband_last_reply().
void rt4d_baseband_poll(void);
bool rt4d_baseband_last_reply(uint8_t *cmd, const uint8_t **payload, uint16_t *len);

// One 36-byte symbol record queued by the 5F5F tap parser, or false when none is ready.
bool rt4d_baseband_rx_pop(uint8_t out[RT4D_TAP_BYTES]);

// One 80-byte 8 kSa/s G.711 mu-law record queued from a 5F5F D1 08 audio frame.
bool rt4d_baseband_audio_pop(uint8_t out[RT4D_AUDIO_SAMPLES]);

// Diagnostic on-chip receive simulator: inject raw HF6853 bytes into the normal parser/queue path.
void rt4d_baseband_sim_feed(const uint8_t *data, uint16_t len);

// The frame's checksum: big-endian 16-bit words summed with carries folded, then inverted. The caller leaves bytes 4
// and 5 at 0xFF while building
uint16_t rt4d_baseband_sum(const uint8_t *frame, uint16_t len);

// Lay out a frame into out (RT4D_BB_OVERHEAD + len bytes) and return its length
uint16_t rt4d_baseband_build(uint8_t *out, uint8_t cmd, uint8_t b2, uint8_t b3,
			     const void *payload, uint16_t len);

// True for a whole frame that passes the checksum; points at its payload
bool rt4d_baseband_parse(const uint8_t *frame, uint16_t len, uint8_t *cmd, uint8_t *b2,
			 uint8_t *b3, const uint8_t **payload, uint16_t *payload_len);

#endif

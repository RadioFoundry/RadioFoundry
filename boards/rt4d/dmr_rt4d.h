// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D DMR (HF6853 baseband) frame construction. The layout is extracted from the stock beta42 image; see
// docs/spec/rt4d-dmr.md. These builders are pure: the caller sends the returned frame with rt4d_baseband_send().
#ifndef RT4D_DMR_H
#define RT4D_DMR_H

#include <stdbool.h>
#include <stdint.h>

#define RT4D_DMR_CHANNEL_PAYLOAD	20u
#define RT4D_DMR_CALL_PAYLOAD		150u

// One 48-byte stock channel record, expanded into the fields of the 0x82 frame.
typedef struct {
	uint8_t power;		// 0 = low, 1 = high
	uint8_t cc;		// colour code, 0..15
	uint8_t slot;		// 0 or 1
	uint32_t tx_hz;
	uint32_t rx_hz;
	uint8_t bw;		// 1, 2 or 4 (the stock's mode byte)
	bool has_offset;
	uint32_t offset_hz;
	uint8_t flag17;		// payload byte 17: the stock's (rec[2] >> 6) bit
	uint8_t tg_low;		// payload byte 19 (talkgroup's low byte)
} rt4d_dmr_channel_t;

// 0x82: per-channel DMR setup. out needs RT4D_DMR_CHANNEL_PAYLOAD + 9 bytes.
uint16_t rt4d_dmr_build_channel(uint8_t *out, uint16_t cap, const rt4d_dmr_channel_t *ch);

// 0x06: tune from a channel-table record. mode is 1, 2 or 4; hz is the record frequency.
uint16_t rt4d_dmr_build_tune(uint8_t *out, uint16_t cap, uint8_t mode, uint32_t hz, uint8_t arg);

// 0x0A: tune from a raw value.
uint16_t rt4d_dmr_build_raw_tune(uint8_t *out, uint16_t cap, uint8_t band, uint32_t value);

// 0x57: the two-byte command in the mode-enter sequence. The stock sends [0,0] here; the key
// material is uploaded separately with 0x81.
uint16_t rt4d_dmr_build_key(uint8_t *out, uint16_t cap, uint8_t a, uint8_t b);

// 0x81: upload one encryption key. The stock payload is [1-based index, wire type, material], where
// wire type 1 = ARC (5 bytes), 4 = AES-128 (16 bytes), 5 = AES-256 (32 bytes). These are the stock's
// wire codes, not the codeplug record type (0/1/2). index 0 with no material clears the key.
#define RT4D_DMR_KEY_ARC	1u
#define RT4D_DMR_KEY_AES128	4u
#define RT4D_DMR_KEY_AES256	5u
uint16_t rt4d_dmr_build_key_load(uint8_t *out, uint16_t cap, uint8_t index, uint8_t wire_type,
				 const uint8_t *material, uint8_t material_len);

// 0x07: call setup / key-up. rec145 is the stock's 145-byte call record.
uint16_t rt4d_dmr_build_call(uint8_t *out, uint16_t cap, uint8_t mode, uint32_t value,
			     const uint8_t *rec145);

// 0x07 mode 9: send an SMS / short data message. The stock payload is [9, BE32(destination),
// text], text up to 145 bytes; the baseband applies the channel's privacy when a key is loaded.
#define RT4D_DMR_SMS_MODE	9u
#define RT4D_DMR_SMS_MAX	145u
uint16_t rt4d_dmr_build_sms(uint8_t *out, uint16_t cap, uint32_t dest_id, const uint8_t *text,
			    uint16_t text_len);

// A one-byte command (0x02, 0x0B, 0x0C, 0x25, 0x45, 0x48, 0x4C, 0x4D, 0x62).
uint16_t rt4d_dmr_build_simple(uint8_t *out, uint16_t cap, uint8_t cmd, uint8_t value);

// 0x05: RSSI/noise query. kind 1 = level, 2 = value, 3 = RSSI + noise.
uint16_t rt4d_dmr_build_rssi(uint8_t *out, uint16_t cap, uint8_t kind);

// 0x62: monitor set/clear (enable, receive-call reports).
uint16_t rt4d_dmr_build_monitor(uint8_t *out, uint16_t cap, bool enabled, bool rx_call);

// Runtime wrappers: send the 0x05/0x62/0xB5-opt7 frames over the USART3 link.
bool rt4d_dmr_rssi_query(uint8_t kind);
bool rt4d_dmr_monitor(bool enabled, bool rx_call);
bool rt4d_dmr_audio_send(const uint8_t *ulaw, uint8_t len);
// As rt4d_dmr_audio_send, also returning the FIFO free byte count from the extended B5 ACK.
bool rt4d_dmr_audio_send_ex(const uint8_t *ulaw, uint8_t len, uint8_t *free_out);
// Refresh the FIFO free byte count with B5 opt 5 (mode 0=4800, 2400 mode otherwise).
bool rt4d_dmr_audio_query_free(bool mode2400, uint8_t *free_out);

// Runtime sequence, in the stock's order. False when a reply times out.
bool rt4d_dmr_enter(uint8_t key_a, uint8_t key_b);
// 0x57 on its own: send the two-byte key/slot word. The stock only uses [0,0] at mode entry.
bool rt4d_dmr_key_select(uint8_t key_index, uint8_t key_type);
// 0x81 on its own: upload key record `index` (1-based) with codeplug record type 0/1/2 and its
// material. Maps the record type to the stock wire code (1/4/5). False for an unsupported type.
bool rt4d_dmr_key_load(uint8_t index, uint8_t record_type, const uint8_t *material, uint8_t material_len);
// Clear the baseband's active key (0x81 with [0, 0]) so a clear channel cannot inherit the previous
// channel's key. Sets the active-key state to none on success or failure.
bool rt4d_dmr_key_clear(void);
// The wire type of the last key the baseband accepted (0 = none, 1 ARC, 4 AES-128, 5 AES-256).
uint8_t rt4d_dmr_active_key_type(void);
bool rt4d_dmr_leave(void);
bool rt4d_dmr_apply_channel(const rt4d_dmr_channel_t *ch);
bool rt4d_dmr_tune(uint8_t mode, uint32_t hz, uint8_t arg);
bool rt4d_dmr_key_up(uint8_t mode, uint32_t value, const uint8_t *rec145);
// Send an SMS / short data message (0x07 mode 9) with the stock's 3000 ms timeout. Optionally
// encrypted: the baseband applies the channel privacy to the data call, so an active AES-256 key
// encrypts it and no key sends it clear (ARC/AES-128 states are refused).
bool rt4d_dmr_sms(uint32_t dest_id, const uint8_t *text, uint16_t text_len);
void rt4d_dmr_service(void);

#endif

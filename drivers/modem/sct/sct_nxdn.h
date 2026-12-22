// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// NXDN on an SCT3288's NXDN image (docs/spec/modem-sct.md 7.4; docs/spec/nxdn.md 7.1): the chip runs the air interface and the voice; this
// module brings the image up, turns its frame reports into decoded frames (hal_nxdn_modem.h) and feeds its transmit
// requests. The board switches images (a chip reset and boot, sct_host_t.app_addr) when the modem begins and ends, and
// while the NXDN image runs passes every chip packet here and calls the poll from the task that owns the link. No
// RTOS call: the host test drives it.
#ifndef SCT_NXDN_H
#define SCT_NXDN_H
#include <stdbool.h>
#include <stdint.h>
#include "hal_nxdn_modem.h"

#define SCT_NXDN_IMAGE		0x077000u	// the NXDN image's flash address (the boot's start command)
#define SCT_NXDN_TYPE		0x06u		// the packets' TYPE
#define SCT_NXDN_STEP_MS	20u		// between bring-up packets
#define SCT_NXDN_ANSWER_MS	1500u		// a bring-up packet the chip doesn't answer: the next goes this late
#define SCT_NXDN_LOST_MS	400u		// no frame this long: the signal went
#define SCT_NXDN_TX_WAIT_MS	1000u		// no frame request this long while transmitting: the call is ended
#define SCT_NXDN_QUEUE		4u		// frames between the read loop and the poll (one is free)

typedef struct {
	// A packet to the chip, through the board's link. False: not sent
	bool (*send)(const uint8_t *buf, uint16_t len, void *ctx);
	// The chip's image: true the NXDN image, false the main one. The board resets and boots the chip in its task,
	// then calls sct_nxdn_booted (NXDN) or restarts the DMR engine (main). Asked for the NXDN image while it still
	// runs (an end and a begin closer together than the board's task ran), the board calls sct_nxdn_booted at once
	void (*image)(bool nxdn, void *ctx);
	void *ctx;
	// The board's own set-up for the image, sent first after a boot: records of k, TYPE, then k field bytes (the
	// codec, filters, gains and offsets its DMR start also sends). NULL: none
	const uint8_t *setup;
	uint16_t setup_len;
} sct_nxdn_port_t;

typedef struct {
	uint32_t frames, sacch, bad, refused, tx_frames, tx_requests, losts, boots, dropped, unanswered;
	uint8_t state, tx;	// the driver's state (0 off, 1 booting, 2 setting up, 3 ready) and its transmit state (air_tx_state_t)
} sct_nxdn_stats_t;

void sct_nxdn_init(const sct_nxdn_port_t *port);
// The NXDN image runs: the bring-up goes out from the next polls
void sct_nxdn_booted(uint32_t now_ms);
// The NXDN image is wanted (between begin and end)
bool sct_nxdn_wanted(void);
// Sends what is due (the bring-up, the next transmit frame) and hands the frames received to the engine, then the
// signal's loss
void sct_nxdn_poll(uint32_t now_ms);
// A packet from the chip while the NXDN image runs: parsed and queued for the poll. True: it was understood
bool sct_nxdn_packet(const uint8_t *pkt, uint16_t len, uint32_t now_ms);
void sct_nxdn_stats(sct_nxdn_stats_t *out);

// One frame report's payload (after PROP, 0, LEN) into a decoded frame: for the host test and the bench. False: not
// a frame the call layer reads
bool sct_nxdn_report(uint8_t prop, const uint8_t *payload, uint8_t len, nxdn_modem_frame_t *f);

extern const hal_nxdn_modem_t sct_nxdn_modem;
#endif

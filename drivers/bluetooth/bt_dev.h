// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's Bluetooth module, whatever it speaks and however it is wired (docs/spec/bluetooth.md 1): the device layer.
// It exposes the module to the core as board.bt (bt_dev_hal), runs the module's command set (bt_cmdset.h) from the
// board's key scan, and keeps what every module shares: the lock, the user's settings, the audio path, PTT and keys,
// the speaker microphone (bt_spkmic.h) and the serial data link as a byte stream (bt_stream.h). The board gives its
// transport and the command set its module speaks (bt_port), and adds the PTT and keys of the linked devices to its
// key scan.
//
// One module per radio: the state is this file's
#ifndef BT_DEV_H
#define BT_DEV_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "hal_bt.h"
#include "bt_cmdset.h"

// The audio path the board switches (bt_port_t route, CONFIG_BT_AUDIO)
enum {
	BT_ROUTE_NONE,		// the radio's own speaker and microphone
	BT_ROUTE_RX,		// received audio to the module (the radio's speaker too with local set)
	BT_ROUTE_TX,		// the module's microphone into the transmitter
};

typedef struct {
	const bt_cmdset_t *cmdset;	// what the module speaks (cmd_*/bt_cmd_*.h)
	// Optional: move what the transport received into the parser (bt_dev_byte); called first in each poll, never
	// under lock
	void (*service)(void);
	// Send the parts as one (BT_SEND_MAX bytes at most, BT_PARTS_MAX parts at most); false: not now (sent again later)
	bool (*send)(const bt_part_t *parts, uint8_t count);
	// Optional: switch the module's supply (or power line, as the command set pulses it); false: not now. NULL: no
	// switch (a restart the session asks is skipped)
	bool (*supply)(bool on);
	// Optional: the module is fitted (a detect line), read once at init before any supply change. NULL: fitted, or
	// probed for where the command set can
	bool (*detect)(void);
	// Optional: no audio path live, so the module's state may change (a module on the microphone line loads it)
	bool (*quiet)(void);
	// Optional: what the radio's audio does now (bt_cmdset.h BT_RADIO_*), for the hands-free path
	uint8_t (*radio_audio)(void);
	// Optional: switch the radio's side of the audio path (BT_ROUTE_*; local: the radio's speaker plays too)
	void (*route)(uint8_t path, bool local);
	// Optional: keep the parser to itself (a parser fed from an interrupt or another task); never held across a send.
	// The device layer adds its lock between tasks (bt_dev_task_lock)
	void (*lock)(void);
	void (*unlock)(void);
	uint8_t steps;			// the set-up steps the module takes (the command set's), 0 all
	// The transport takes the bytes A5 5A as a frame start anywhere (an option board): no send may hold the pair, so a
	// chunk ends after the A5 and the 5A starts the next (bt_stream.h)
	bool no_a55a;
	// The hands-free levels in the module's range, HAL_BT_GAIN_LEVELS each; NULL: never sent
	const uint8_t *mic_gains, *spk_gains;
} bt_port_t;

// The board defines its port by this name: one module per radio
extern const bt_port_t bt_port;

// From the board's input init, with the supply on
void bt_dev_init(void);
// The lock between tasks (bt_dev_rtos.c; the host tests give their own)
void bt_dev_task_lock(void);
void bt_dev_task_unlock(void);
// A byte from the module, and a transport error (from an interrupt or under the transport's lock)
void bt_dev_byte(uint8_t c);
void bt_dev_error(void);
// From the key scan: the session's next step, the user's requests, the audio path, the data link. Returns BT_KEY_*
// held by the linked devices
#define BT_KEY_PTT		0x01u
#define BT_KEY_MONITOR		0x02u
uint8_t bt_dev_poll(uint32_t now);
// The key a speaker microphone on the data link holds (bt_spkmic.h), in the radio's key numbering, 0 none (BT_SPKMIC)
uint8_t bt_dev_mic_key(void);
// A speaker mic's channel knob steps since the last call (0 while Bluetooth is off)
int8_t bt_dev_detents(void);
// A link is up and the module is in use: its supply stays on
bool bt_dev_linked(void);
// A linked device plays the received audio (hands-free speaker; CONFIG_BT_AUDIO, else false)
bool bt_dev_audio_out(void);
// For the board's diagnostics: the session's state name, versions, the command set's counts, supply restarts
void bt_dev_diag(bt_diag_t *d);

extern const hal_bt_t bt_dev_hal;

#endif

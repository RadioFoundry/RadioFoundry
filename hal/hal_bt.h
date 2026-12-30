// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A Bluetooth module (docs/spec/bluetooth.md): its state, the devices it found and the ones linked now, and what the
// user asks of it (scan, connect, disconnect, name, PIN, levels). The board gives one (board.bt) when it has a module
// and CONFIG_BT is on; the core keeps the paired list (core/bt) and the UI drives the rest. Any task may call; a call
// that sends a command to the module only queues it (the board's key scan sends it when audio is quiet)
#ifndef HAL_BT_H
#define HAL_BT_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_stream.h"

#define HAL_BT_NAME_MAX		20u	// a device's or the radio's Bluetooth name, bytes
#define HAL_BT_PIN_MAX		6u
#define HAL_BT_GAIN_LEVELS	5u	// microphone and speaker levels of a hands-free link, 0 lowest
#define HAL_BT_GAIN_DEFAULT	2u

// The module's state
typedef enum {
	HAL_BT_ABSENT,		// no module answered (or not looked for yet: HAL_BT_STARTING)
	HAL_BT_STARTING,	// probing and setting up
	HAL_BT_OFF,		// the user's setting is off: the module stays powered and is ignored
	HAL_BT_ON,		// set up: scans, links, PTT and keys
} hal_bt_state_t;

// What a device is: how it pairs, what it carries and which settings apply (docs/spec/bluetooth.md 3). From the class
// a device advertises when found, or the profile the module names when it links. Values are stored (the paired
// list): only appended
typedef enum {
	HAL_BT_KIND_OTHER,	// unknown class: never the audio; PTT and the host link if the user allows
	HAL_BT_KIND_PTT,	// a PTT button (Bluetooth Low Energy): PTT only
	HAL_BT_KIND_HEADSET,	// a headset or earpiece: hands-free audio both ways, its button is PTT
	HAL_BT_KIND_CAR,	// a car kit or car stereo: hands-free audio both ways
	HAL_BT_KIND_HEADPHONES,	// headphones or a loudspeaker: received audio only
	HAL_BT_KIND_MIC,	// a speaker microphone: PTT and keys over the serial link, audio hands-free
	HAL_BT_KIND_PHONE,	// a phone or a computer: an app's PTT, the host link over the serial link
	HAL_BT_KIND_COUNT
} hal_bt_kind_t;

// What a device may do (docs/spec/bluetooth.md 3.1): the user's choice per paired device. A linked device may do
// nothing until the core says (hal_bt_t.allow), so one the user didn't pair gets no audio, PTT or host link
#define HAL_BT_USE_AUDIO	0x01u	// carries the radio's audio (hands-free, headphones)
#define HAL_BT_USE_PTT		0x02u	// its PTT and keys act
#define HAL_BT_USE_HOST		0x04u	// the host link over its serial link (CONFIG_BT_HOSTLINK)
#define HAL_BT_USE_ALL		0x07u

typedef struct {
	uint8_t addr[6];		// most significant byte first, as the module prints it
	uint8_t kind;			// hal_bt_kind_t
	int8_t rssi;			// dBm when found, 0 unknown
	uint8_t uses;			// HAL_BT_USE_*: what it may do now (linked), what the user allowed (paired)
	uint8_t flags;			// the paired list's BT_PEER_* (core/bt), 0 elsewhere
	char name[HAL_BT_NAME_MAX + 1];
} hal_bt_peer_t;

// What a module can do beyond linking a device, its PTT and its audio (hal_bt_t.lacks lists those it can't): the core
// and the menu leave the rest out (docs/spec/bluetooth.md 7)
#define HAL_BT_CAP_LE		0x01u	// a Low Energy PTT button (Pair a PTT button)
#define HAL_BT_CAP_NAME		0x02u	// the radio's Bluetooth name set
#define HAL_BT_CAP_PIN		0x04u	// the pairing PIN set
#define HAL_BT_CAP_LEVELS	0x08u	// the hands-free microphone and speaker levels
#define HAL_BT_CAP_DATA		0x10u	// a serial data link: the host link (CONFIG_BT_HOSTLINK)

// Which list hal_bt_t.peers reads
enum { HAL_BT_FOUND, HAL_BT_LINKED };

typedef struct {
	uint8_t state;			// hal_bt_state_t
	bool present;			// a module answered (it may still be setting up)
	bool scanning;			// a scan runs: found devices still come in
	bool ptt;			// PTT held from any device
	bool audio;			// the module's audio link is open (received audio or the microphone)
	bool name_default;		// the module still has the name it came with: the core names it once set up
	uint8_t links;			// devices linked now (a serial data link counts)
	uint8_t link_gen;		// counts every new link (wraps): the core saves new devices to the paired list
	uint8_t key;			// the last key event from a speaker microphone, in its codes; 0 none yet
	uint32_t keys, lines, errors;	// key events, lines from the module, bytes or lines dropped
	uint32_t raw_seq;		// lines in the raw log so far (hal_bt_t raw; 0 without one)
	char module[24];		// the module's version, "" before it answered
	char name[HAL_BT_NAME_MAX + 1];	// the radio's Bluetooth name, as the module reported it
	char pin[HAL_BT_PIN_MAX + 1];	// the module's pairing PIN, as it reported it
	char ptt_batt[8];		// the PTT button's battery as it reported it ("2.9V"), "" none
} hal_bt_status_t;

// The user's settings the module applies (Settings > Connections > Bluetooth)
typedef struct {
	bool on;			// use the module (else ignore it; never a supply switch)
	bool ptt_toggle;		// a PTT button press toggles transmit, else transmit while held
	bool local_speaker;		// the radio's speaker plays too while a headset is linked
	bool host_link;			// the host link may run over a serial data link (CONFIG_BT_HOSTLINK)
	bool mic_power;			// a speaker microphone and the radio turn off together (CONFIG_BT01)
	uint8_t mic_gain, spk_gain;	// 0..HAL_BT_GAIN_LEVELS - 1
	bool has_paired;		// the paired list holds a device: a module that reconnects at start-up tries
} hal_bt_config_t;

// What a speaker microphone with a screen shows (hal_bt_t.mic_view; CONFIG_BT01): the channel in use and the call
#define HAL_BT_MIC_NAME		16u
enum { HAL_BT_MIC_IDLE, HAL_BT_MIC_RX, HAL_BT_MIC_TX };

// The other channel of a dual watch (hal_bt_mic_view_t.other): the microphone's second band shows it
typedef struct {
	uint32_t rx_10hz : 27;
	uint32_t mode : 4;		// radio_mode_t
	uint32_t vfo : 1;
	uint16_t number : 15;		// codeplug channel number, 1-based (0: the VFO)
	uint16_t wide : 1;		// an FM channel at 25 kHz
	char name[HAL_BT_MIC_NAME];
	char zone_name[HAL_BT_MIC_NAME];
} hal_bt_mic_side_t;

// Packed: the board keeps a copy, and RAM is short on some radios. Names are HAL_BT_MIC_NAME bytes, NUL-padded, with
// no terminator when full
typedef struct {
	uint32_t rx_10hz : 27;		// frequencies in 10 Hz units
	uint32_t backlight : 3;		// the screen's backlight, 0 dimmest .. HAL_BT_MIC_LEVELS - 1
	uint32_t ts : 2;		// DMR slot 1 or 2
	uint32_t tx_10hz : 27;
	uint32_t mode : 4;		// radio_mode_t
	uint32_t group : 1;		// a digital call to a talkgroup
	uint32_t src : 24;		// a digital call's IDs: the radio's own as src while transmitting
	uint32_t cc : 4;		// DMR color code
	uint32_t power : 2;		// 0 the lowest .. 3
	uint32_t call : 2;		// HAL_BT_MIC_*
	uint32_t dst : 24;		// the talk target
	uint8_t pos;			// position in the zone, 1-based; 0 the VFO
	uint8_t zone, zones;		// the zone in use, 0-based, and how many the codeplug has
	uint8_t zone_size;		// channels in the zone
	char name[HAL_BT_MIC_NAME];
	char zone_name[HAL_BT_MIC_NAME];
	uint8_t dual : 1;		// a dual watch runs: the view is band side's channel, other the other band's
	uint8_t side : 1;		// the selected band (PTT talks there), 0 A, 1 B
	uint8_t wide : 1;		// an FM channel at 25 kHz
	hal_bt_mic_side_t other;
} hal_bt_mic_view_t;

#define HAL_BT_MIC_LEVELS	5u

// What a speaker microphone's clock and GPS page show (hal_bt_t.mic_fix; CONFIG_BT01): the radio's position and time
#define HAL_BT_MIC_GPS_ON	0x01u	// Settings > Location > GPS is on, or there is a position
#define HAL_BT_MIC_GPS_FIX	0x02u	// there is a position
typedef struct {
	int32_t lat, lon;		// 1e-7 degree
	int32_t alt_m;			// INT32_MIN none
	uint32_t date;			// ddmmyy, 0 none
	uint32_t utc_hms;		// hhmmss, 0xFFFFFFFF none
	uint16_t speed_kmh;		// 0xFFFF none
	int16_t tz_min;			// the local time's offset from UTC (Settings > Location > Time zone)
	uint8_t gps;			// HAL_BT_MIC_GPS_*
} hal_bt_mic_fix_t;

// A setting the speaker microphone's own menu changed (hal_bt_t.mic_setting). CHANNEL: a position in the zone, 0-based.
// ASK_ZONE: its zone list wants another zone (value its index): the core answers with hal_bt_t.mic_zone.
// POWER_OFF: the microphone is turning off (value non-zero): the radio follows if the user asked (hal_bt_config_t).
// BAND: its band key picked band value (0 A, 1 B): in a dual watch, the channel PTT talks on
enum {
	HAL_BT_MIC_SET_NONE, HAL_BT_MIC_SET_BACKLIGHT, HAL_BT_MIC_SET_ZONE, HAL_BT_MIC_SET_CHANNEL, HAL_BT_MIC_ASK_ZONE,
	HAL_BT_MIC_POWER_OFF, HAL_BT_MIC_SET_BAND,
};

typedef struct {
	void (*status)(hal_bt_status_t *st);
	// Up to max devices of the list (HAL_BT_FOUND, HAL_BT_LINKED) from its entry first on into out; returns how many
	uint8_t (*peers)(uint8_t list, uint8_t first, hal_bt_peer_t *out, uint8_t max);
	void (*config)(const hal_bt_config_t *c);
	// Look for devices; ptt_button: for a PTT button (Low Energy), which links by itself when found. Ends links
	bool (*scan)(bool ptt_button);
	bool (*connect)(const hal_bt_peer_t *p);
	// End the links (PTT button: its own command). NULL p: every link
	bool (*disconnect)(const hal_bt_peer_t *p);
	bool (*set_name)(const char *name);
	bool (*set_pin)(const char *pin);	// 4 or 6 digits
	// What the linked device addr may do (HAL_BT_USE_*); a new link may do nothing until this. False: not linked
	bool (*allow)(const uint8_t addr[6], uint8_t uses);
	// The serial data link as a byte stream (CONFIG_BT_HOSTLINK: the host link's second port); NULL none
	const hal_stream_t *stream;
	// Bring-up (CONFIG_BT_HOSTLINK; NULL none): send one AT line as typed (false: one still waits), and the raw log's
	// line number seq (each line to and from the module, "> " before those sent) into out; false once it is gone
	bool (*at)(const char *line);
	bool (*raw)(uint32_t seq, char *out, size_t cap);
	// A serial bridge only: devices link to it by themselves, and it can't scan, pair, be renamed or take a PIN
	// (those calls answer false; the Bluetooth page dims their rows)
	bool serial_only;
	// What the module can't do (HAL_BT_CAP_*), 0 everything: those calls answer false and the menu dims their rows.
	// NULL lacks nothing (a function: one driver serves modules that differ)
	uint8_t (*lacks)(void);
	// What a linked speaker microphone shows (CONFIG_BT01; NULL none): the core's view, copied at once
	void (*mic_view)(const hal_bt_mic_view_t *v);
	// Takes the last setting the microphone changed into value: HAL_BT_MIC_SET_*, NONE for none since the last call
	uint8_t (*mic_setting)(uint8_t *value);
	// The answer to HAL_BT_MIC_ASK_ZONE: the zone's name (HAL_BT_MIC_NAME bytes, NUL-padded) and channel count, NULL
	// name for no such zone. The core reads the codeplug, so the board's key scan never does
	void (*mic_zone)(uint8_t index, const char *name, uint8_t size);
	// The position and time a linked speaker microphone's clock and GPS page show (CONFIG_BT01; NULL none), once a
	// second from the core's task: copied at once
	void (*mic_fix)(const hal_bt_mic_fix_t *f);
	// The radio is turning off (CONFIG_BT01; NULL none): a linked speaker microphone is told to turn off too
	void (*mic_off)(void);
	// A microphone running RadioFoundry's mic firmware (CONFIG_BT01_RF, drivers/accessory/bt01_rf.h; NULL none): a frame
	// for it, from the core's task (the latest wins until it goes, BT01_RF_INFO_LEN bytes); and what it asked the radio,
	// taken once (bt01_rf.h's request word, *arg its value; 0 none); and whether the last frame has gone (a new one
	// replaces one still waiting: a list's rows go one at a time, each when the one before has gone)
	void (*mic_rf_frame)(const uint8_t *f, uint16_t n);
	uint16_t (*mic_rf_take)(uint32_t *arg);
	bool (*mic_rf_free)(void);
} hal_bt_t;

#endif

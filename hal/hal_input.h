// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Input: the board reports which physical keys are down and how far the encoder moved; core/input turns that
// into logical actions with gestures through the board's key map (docs/ux/information-architecture.md section 2)
#ifndef HAL_INPUT_H
#define HAL_INPUT_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
	ACT_NONE = 0,
	ACT_NAV_UP, ACT_NAV_DOWN, ACT_NAV_LEFT, ACT_NAV_RIGHT,
	ACT_SELECT, ACT_BACK, ACT_QUICK, ACT_CONTEXT,
	ACT_DIGIT_0, ACT_DIGIT_1, ACT_DIGIT_2, ACT_DIGIT_3, ACT_DIGIT_4,
	ACT_DIGIT_5, ACT_DIGIT_6, ACT_DIGIT_7, ACT_DIGIT_8, ACT_DIGIT_9,
	ACT_PTT, ACT_MONITOR, ACT_TALK_TARGET, ACT_EMERGENCY,
	ACT_ENC_STEP,		// value = +1 / -1 per detent
	ACT_USER_1, ACT_USER_2, ACT_USER_3, ACT_USER_4,
	// What a reassigned side key does (core/input/keyassign.h): the same on a press and a long press, on any screen
	ACT_POWER, ACT_ZONE_UP, ACT_ZONE_DOWN, ACT_SCAN,
	ACT_LOCK, ACT_CALL_BACK, ACT_HOME_ZONE, ACT_COPY_VFO,
	ACT_VOLUME,		// radios without a volume knob (hal_power_t.volume() = -1): opens the volume editor
	ACT_VFO_TOGGLE,		// between the channel and the VFO: a VFO/MR key, or a side key set to VFO/Channel
	ACT_DUAL_WATCH,		// dual watch on / off (docs/ux/dual-watch.md)
	ACT_AB,			// dual watch: the other channel (A / B); starts dual watch when it is off
	ACT_TONE_BURST,		// FM repeater access: raw down / up edges
	ACT_TALK_LABEL,		// Home's talk line: the talkgroup's name or its number first (a side key function)
	ACT_SCAN_SKIP,		// skip the channel that stopped the scan, until the scan stops (a side key function)
	ACT_MONITOR_TOGGLE,	// latch the monitor on / off, as quick tile 5 does (a side key function)
	ACT_SPLIT,		// repeat, talkaround, reverse in turn on a duplex channel (a side key function)
	ACT_YSF_ROOMS,		// the Rooms page (a side key function, on a YSF channel)
	// A home key with a function set (board.home_keys, keyassign.h): the UI turns it into that function on Home and
	// back into the key's own action elsewhere. The gesture says press or long press
	ACT_HOME_KEY_1, ACT_HOME_KEY_2, ACT_HOME_KEY_3, ACT_HOME_KEY_4,
	ACT_ROAM_NOW,		// roaming: search the sites now (a side key function; DMR roaming, P25 trunked)
	ACT_SITE_LOCK,		// roaming: lock to the site held / roam again (a side key function)
	ACT_COUNT
} input_action_t;

typedef enum {
	GESTURE_PRESS,		// short, on release before the long-press threshold
	GESTURE_LONG,		// once, at the threshold
	GESTURE_REPEAT,		// navigation keys only, while held after LONG
	GESTURE_DOWN,		// raw edges, for PTT and MONITOR (and ENC_STEP uses DOWN)
	GESTURE_UP,
} input_gesture_t;

typedef struct {
	uint8_t action;		// input_action_t
	uint8_t gesture;	// input_gesture_t
	int8_t value;		// encoder steps
} input_event_t;

// One physical key: its bit in the scan mask and its short / long logical actions.
// raw_edges: report DOWN / UP instead of PRESS / LONG (PTT, monitor)
// dtmf: the DTMF digit the key sends while PTT is held on FM ('*', '#', 'A'-'D'; docs/spec/radio-features.md 3.7).
// 0 = a digit key's own digit (ACT_DIGIT_n short action), none for other keys
typedef struct {
	uint8_t bit;
	uint8_t short_action;
	uint8_t long_action;
	bool raw_edges;
	bool repeat;
	char dtmf;
} keymap_entry_t;

// The encoder decoder's own counts, for the debug link (core/input, input_encoder_stats)
typedef struct {
	int32_t detents;	// detents decoded since start (before the UI takes them)
	uint32_t transitions;	// valid quadrature steps seen (2 or 4 per detent, depending on the encoder)
	uint32_t illegal;	// samples with both lines changed (a missed sample; ignored)
	uint32_t reversals;	// steps opposite to the one before (contact bounce, or a turn back)
	uint32_t steps_per_detent;
	// The interrupt watch, on a board whose encoder runs on one interrupt the platform watches for a lost one
	// (irq_watch false and the rest 0 elsewhere). A stall: the interrupt pending on two scans running with none taken
	// in between; the scan then serves it and enables it again
	bool irq_watch;
	bool stall_handler_ok;		// at the first stall: the source's vector still pointed at the board's handler
	uint32_t irqs;			// encoder interrupts taken
	uint32_t stalls;
	// At the first stall: when (uptime ms), the interrupt controller's mask words (1 = masked) and request record,
	// and the GPIO bank's pending, enabled and masked bits
	uint32_t stall_ms;
	uint32_t stall_irq_mask[2];
	uint32_t stall_irq_pending;
	uint32_t stall_gpio_pending, stall_gpio_enabled, stall_gpio_masked;
} hal_encoder_stats_t;

// A serial hand mic's decoder (a mic with its own MCU that sends its keys as frames), for the debug link
// (core/input, input_hand_mic_stats)
typedef struct {
	bool present;		// frames are arriving
	bool ptt;		// PTT held, from the frames
	uint8_t key;		// the key held, in the mic's own codes; 0 for none
	uint32_t frames;	// frames accepted since start
	uint32_t errors;	// bytes dropped (no frame, broken frames, UART errors)
} hal_hand_mic_stats_t;

// A Bluetooth module's PTT and keys (its PTT button, its hand mic), for the debug link (core/input, input_bt_stats)
typedef struct {
	bool present;		// the module has answered
	bool ptt;		// PTT held, from any of the module's sources
	uint8_t key;		// the last key event, in the module's own codes; 0 for none yet
	uint32_t keys;		// key events since start
	uint32_t lines;		// lines taken since start
	uint32_t errors;	// bytes or lines dropped
	uint8_t links;		// links up (key fob, hand mic, headset, host)
} hal_bt_stats_t;

typedef struct {
	void (*init)(void);
	// Bit mask of physical keys held now (bits defined by the board, matching its key map)
	uint32_t (*scan)(void);
	// Encoder detents since the last call (0 if the board has no encoder). Positive = "forward": the next channel on
	// Home, down a list (core/ui). What doesn't fit in the int8_t stays for the next call
	int8_t (*encoder)(void);
	// The decoder's counts (NULL: none)
	void (*encoder_stats)(hal_encoder_stats_t *st);
	// The serial hand mic's decoder state (NULL: no serial hand mic)
	void (*hand_mic_stats)(hal_hand_mic_stats_t *st);
	// The Bluetooth module's state (NULL: no module, or CONFIG_BT_PTT off)
	void (*bt_stats)(hal_bt_stats_t *st);
	// The user's Bluetooth setting (Settings > Connections > Bluetooth): use the module (true) or ignore it, no PTT,
	// keys or links (false). Never a supply switch: the module keeps its power and set-up either way, since its
	// supply and state move audio levels on a radio whose module loads an audio line (NULL: no module, or
	// CONFIG_BT_PTT off). Any task; the board applies it from its key scan
	void (*bt_enable)(bool on);
	// The channel knob turns between end stops (a 16-position switch), not endlessly: false for a quadrature encoder
	bool encoder_limited;
	// A channel switch read as an absolute position (drivers/input/chswitch), on a radio whose knob picks the zone's
	// channel by where it points: 0-based, -1 while it hasn't settled. The core selects that position in the zone
	// (docs/spec/ui.md 3). NULL: the knob, if any, steps through the channels (encoder)
	int8_t (*position)(void);
	// The PTT line is stuck low and only a power cycle can release it (docs/spec/gotchas.md 16.5). The core flashes the
	// LEDs to ask for one. NULL: the board can't tell
	bool (*ptt_line_stuck)(void);
} hal_input_t;

#endif

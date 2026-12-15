// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Key assignment (docs/spec/ui.md 3.1): what the board's reassignable keys (board.side_keys) do on a press and on a
// long press, kept in the open-firmware codeplug's ten quick-key slots (open-firmware-cps.md 7.2, EEPROM 0x7524).
// Slot 0 holds KEYASSIGN_MARKER; without it the slots are another firmware's and the keys keep the board's key map.
// Slot 1 + k is role k: its press in the low byte, its long press in the high byte. Slots of layout 1
// (KEYASSIGN_MARKER_V1: slot 1 + 2k role k's press, 2 + 2k its long press, three roles) are read as they are and
// rewritten as layout 2 by the first change. No RTOS: the host tests run it.
#ifndef KEYASSIGN_H
#define KEYASSIGN_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_input.h"

#define KEYASSIGN_SLOTS		10
#define KEYASSIGN_MARKER	0x4B02u	// "K", layout 2
#define KEYASSIGN_MARKER_V1	0x4B01u	// "K", layout 1
#define KEYASSIGN_ROLES		9	// a slot each after the marker
#define KEYASSIGN_HOME_KEYS	4	// board.home_keys at most: ACT_HOME_KEY_1 .. 4

// A role's function. Stored: append only, never renumbered (gotchas 9.11), and below 256 (a byte in layout 2)
typedef enum {
	KEYFN_DEFAULT,		// what the board's key map gives
	KEYFN_NONE,		// nothing
	KEYFN_MONITOR,		// open the squelch while held (press only: the key then has no long press)
	KEYFN_TALK_TARGET,	// the talk target picker
	KEYFN_POWER,		// the next power level
	KEYFN_ZONE_UP,		// the next zone
	KEYFN_ZONE_DOWN,	// the previous zone
	KEYFN_SCAN,		// scan on / off
	KEYFN_EMERGENCY,	// emergency on / off (long press only: hold to activate, ux/principles.md P2)
	KEYFN_HEAR_ALL,		// retired (#19: the monitor key toggles digital monitor on DMR): reads as Default
	KEYFN_MONITOR_LATCH,	// retired (#19: the monitor key latches digital monitor on DMR): reads as Default
	KEYFN_KEY_LOCK,		// lock / unlock the keys
	KEYFN_CALL_BACK,	// talk to the last call heard: its talkgroup, or its caller for a private call
	KEYFN_HOME_ZONE,	// back to the home zone (Settings > Keys > Home zone)
	KEYFN_COPY_VFO,		// copy the channel to the VFO and open it (CONFIG_VFO)
	KEYFN_DUAL_WATCH,	// dual watch on / off (CONFIG_DUAL_WATCH)
	KEYFN_AB,		// dual watch: the other channel, A / B (starts dual watch when it is off)
	KEYFN_VFO_TOGGLE,	// between the channel and the VFO, as a VFO/MR key (CONFIG_VFO)
	KEYFN_TONE_BURST,	// FM repeater access, raw edges (press only)
	KEYFN_TALK_LABEL,	// Home's talk line: the talkgroup's name or its number first (CONFIG_DMR)
	KEYFN_SCAN_SKIP,	// skip the channel that stopped the scan, until the scan stops
	KEYFN_MONITOR_TOGGLE,	// latch the monitor on / off, as quick tile 5 does (FM: the squelch held open; DMR: digital monitor)
	KEYFN_SPLIT,		// a duplex channel's repeat, talkaround, reverse in turn, for now (radio-features.md 6.3)
	KEYFN_YSF_ROOMS,	// the Rooms page (CONFIG_YSF; on a YSF channel)
	KEYFN_ROAM_NOW,		// roaming: search the sites now and move to the strongest (DMR roaming, P25 trunked)
	KEYFN_SITE_LOCK,	// roaming: lock to the site held, or roam again
	KEYFN_COUNT
} keyfn_t;

// fn may go in a press (hold false) or long press slot
bool keyassign_allowed(uint8_t fn, bool hold);
// The same for a home key (board.home_keys): its arrow sends a press and a long press, never raw edges, so the
// functions held for as long as the key is (Monitor, Tone burst) can't go there
bool keyassign_home_allowed(uint8_t fn, bool hold);
// The input action a function sends (ACT_NONE for Default and Nothing)
uint8_t keyassign_action(uint8_t fn);
// The function in role's press or long press slot: KEYFN_DEFAULT without the marker or for a value not allowed there
uint8_t keyassign_get(const uint16_t slots[KEYASSIGN_SLOTS], uint8_t role, bool hold);
// Set it (KEYFN_DEFAULT for a value not allowed there). Slots without a marker are another firmware's: they are
// cleared and the marker written first; layout 1 is converted first
void keyassign_set(uint16_t slots[KEYASSIGN_SLOTS], uint8_t role, bool hold, uint8_t fn);
// The key map in use: base with the roles' keys (side_keys, side_key_count of them) changed as the slots say. out
// holds base_len entries
void keyassign_build(const keymap_entry_t *base, uint8_t base_len, const uint8_t *side_keys, uint8_t side_key_count,
		     const uint16_t slots[KEYASSIGN_SLOTS], keymap_entry_t *out);
// Then the home keys (home_keys, home_count of them, roles from first_role): one with a function in either slot sends
// ACT_HOME_KEY_1 + i on a press and a long press (repeat kept), for the UI to turn into the function on Home or the
// key's own action elsewhere (keyassign_home_event). out holds base_len entries
void keyassign_build_home(keymap_entry_t *out, uint8_t base_len, const uint8_t *home_keys, uint8_t home_count,
			  uint8_t first_role, const uint16_t slots[KEYASSIGN_SLOTS]);
// What a home key's event (ACT_HOME_KEY_1 + i) does: on Home its role's function (Default: the key's own action,
// Nothing: none; a long press's repeats send nothing when it has a function), elsewhere the key's own action in base.
// The action, ACT_NONE for nothing
uint8_t keyassign_home_event(uint8_t action, uint8_t gesture, bool home, const keymap_entry_t *base, uint8_t base_len,
			     const uint8_t *home_keys, uint8_t home_count, uint8_t first_role,
			     const uint16_t slots[KEYASSIGN_SLOTS]);
#endif

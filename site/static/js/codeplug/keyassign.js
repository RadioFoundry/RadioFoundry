// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Side and home key assignment in the open-firmware codeplug's quick-key slots (EEPROM 0x7524,
// docs/spec/ui.md 3.1, core/input/keyassign.h). Layout 2: slot 0 the marker 0x4B02, slots 1-9 each role's
// press (low byte) and long press (high byte). Layout 1 (0x4B01) is read and rewritten as layout 2 on the
// first edit. Without a marker the slots are another firmware's: keys stay Default until the first edit.

import { EE } from "./image.js";
import { u16, put16 } from "./fields.js";

export const QUICK_KEYS = EE + 0x7524;
export const KEYASSIGN_SLOTS = 10;
export const KEYASSIGN_ROLES = 9;
export const KEYASSIGN_MARKER = 0x4B02;
export const KEYASSIGN_MARKER_V1 = 0x4B01;

// keyfn_t: append only, never renumbered (gotchas 9.11)
export const KEYFN = Object.freeze({
	DEFAULT: 0,
	NONE: 1,
	MONITOR: 2,
	TALK_TARGET: 3,
	POWER: 4,
	ZONE_UP: 5,
	ZONE_DOWN: 6,
	SCAN: 7,
	EMERGENCY: 8,
	HEAR_ALL: 9,		// retired: reads as Default
	MONITOR_LATCH: 10,	// retired: reads as Default
	KEY_LOCK: 11,
	CALL_BACK: 12,
	HOME_ZONE: 13,
	COPY_VFO: 14,
	DUAL_WATCH: 15,
	AB: 16,
	VFO_TOGGLE: 17,
	TONE_BURST: 18,
	TALK_LABEL: 19,
	SCAN_SKIP: 20,
	MONITOR_TOGGLE: 21,
	SPLIT: 22,
});
export const KEYFN_COUNT = 23;

const V1_ROLES = 3;

// i18n key suffixes under editor.keys.fn.* (English labels match Settings > Keys)
export const KEYFN_LABEL = Object.freeze({
	[KEYFN.DEFAULT]: "default",
	[KEYFN.NONE]: "nothing",
	[KEYFN.MONITOR]: "monitor",
	[KEYFN.TALK_TARGET]: "talk_target",
	[KEYFN.POWER]: "power",
	[KEYFN.ZONE_UP]: "zone_up",
	[KEYFN.ZONE_DOWN]: "zone_down",
	[KEYFN.SCAN]: "scan",
	[KEYFN.EMERGENCY]: "emergency",
	[KEYFN.KEY_LOCK]: "key_lock",
	[KEYFN.CALL_BACK]: "call_back",
	[KEYFN.HOME_ZONE]: "home_zone",
	[KEYFN.COPY_VFO]: "copy_vfo",
	[KEYFN.DUAL_WATCH]: "dual_watch",
	[KEYFN.AB]: "ab",
	[KEYFN.VFO_TOGGLE]: "vfo_toggle",
	[KEYFN.TONE_BURST]: "tone_burst",
	[KEYFN.TALK_LABEL]: "talk_label",
	[KEYFN.SCAN_SKIP]: "scan_skip",
	[KEYFN.MONITOR_TOGGLE]: "monitor_toggle",
	[KEYFN.SPLIT]: "split",
});

// Feature strings (VERSION features=) that gate an option; absent = always offered when features unknown
const KEYFN_FEATURE = Object.freeze({
	[KEYFN.TONE_BURST]: "FM_TX_TONES",
	[KEYFN.COPY_VFO]: "VFO",
	[KEYFN.VFO_TOGGLE]: "VFO",
	[KEYFN.CALL_BACK]: "DMR",
	[KEYFN.TALK_LABEL]: "DMR",
	[KEYFN.EMERGENCY]: "DMR_EMERGENCY",
	[KEYFN.AB]: "DUAL_WATCH",
	[KEYFN.DUAL_WATCH]: "DUAL_WATCH",
});

export function keyassignAllowed(fn, hold, { home = false, features = null } = {}) {
	if (fn >= KEYFN_COUNT) return false;
	if (fn === KEYFN.HEAR_ALL || fn === KEYFN.MONITOR_LATCH) return false;
	const need = KEYFN_FEATURE[fn];
	if (need && features != null) {
		const set = new Set(String(features).split(",").map((s) => s.trim()).filter(Boolean));
		// VFO_FM / VFO_DMR both report as VFO in the feature list when either is on
		if (need === "VFO" ? !(set.has("VFO") || set.has("VFO_FM") || set.has("VFO_DMR")) : !set.has(need)) {
			return false;
		}
	}
	if (hold ? fn === KEYFN.MONITOR || fn === KEYFN.TONE_BURST : fn === KEYFN.EMERGENCY) return false;
	if (home && (fn === KEYFN.MONITOR || fn === KEYFN.TONE_BURST || fn === KEYFN.EMERGENCY)) return false;
	return true;
}

function readSlots(b) {
	const out = new Array(KEYASSIGN_SLOTS);
	for (let i = 0; i < KEYASSIGN_SLOTS; i++) out[i] = u16(b, QUICK_KEYS + i * 2);
	return out;
}

function writeSlots(b, slots) {
	for (let i = 0; i < KEYASSIGN_SLOTS; i++) put16(b, QUICK_KEYS + i * 2, slots[i] & 0xFFFF);
}

function getRaw(slots, role, hold) {
	if (slots[0] === KEYASSIGN_MARKER && role < KEYASSIGN_ROLES) {
		const v = hold ? slots[1 + role] >> 8 : slots[1 + role] & 0xFF;
		return v;
	}
	if (slots[0] === KEYASSIGN_MARKER_V1 && role < V1_ROLES) {
		return slots[1 + 2 * role + (hold ? 1 : 0)] & 0xFF;
	}
	return KEYFN.DEFAULT;
}

function getFn(slots, role, hold, home) {
	const v = getRaw(slots, role, hold);
	return v < KEYFN_COUNT && keyassignAllowed(v, hold, { home }) ? v : KEYFN.DEFAULT;
}

// Decode the ten slots into { owned, roles: [{ press, hold }, ...] }. owned is false when there is no RadioFoundry
// marker: the editor shows Defaults and does not rewrite the bytes until the user edits a slot.
export function decodeQuickKeys(b) {
	const slots = readSlots(b);
	const owned = slots[0] === KEYASSIGN_MARKER || slots[0] === KEYASSIGN_MARKER_V1;
	const roles = [];
	for (let role = 0; role < KEYASSIGN_ROLES; role++) {
		roles.push({
			press: owned ? getFn(slots, role, false, false) : KEYFN.DEFAULT,
			hold: owned ? getFn(slots, role, true, false) : KEYFN.DEFAULT,
		});
	}
	return { owned, roles };
}

function sameQuickKeys(a, c) {
	if (!!a.owned !== !!c.owned) return false;
	for (let i = 0; i < KEYASSIGN_ROLES; i++) {
		if (a.roles[i].press !== c.roles[i].press || a.roles[i].hold !== c.roles[i].hold) return false;
	}
	return true;
}

// Write only when the model differs from what is on the image. The first edit of unowned slots writes the layout-2
// marker and clears foreign data (keyassign_set).
export function encodeQuickKeys(qk, b) {
	const was = decodeQuickKeys(b);
	if (sameQuickKeys(was, qk)) return;
	const slots = new Array(KEYASSIGN_SLOTS).fill(0);
	slots[0] = KEYASSIGN_MARKER;
	for (let role = 0; role < KEYASSIGN_ROLES; role++) {
		const press = keyassignAllowed(qk.roles[role].press, false) ? qk.roles[role].press : KEYFN.DEFAULT;
		const hold = keyassignAllowed(qk.roles[role].hold, true) ? qk.roles[role].hold : KEYFN.DEFAULT;
		slots[1 + role] = (press & 0xFF) | ((hold & 0xFF) << 8);
	}
	writeSlots(b, slots);
}

// Options for a press or hold select: [{ value, labelKey }], filtered by home/features
export function keyfnOptions(hold, { home = false, features = null } = {}) {
	const order = [
		KEYFN.DEFAULT, KEYFN.NONE, KEYFN.MONITOR, KEYFN.TALK_TARGET, KEYFN.POWER,
		KEYFN.ZONE_UP, KEYFN.ZONE_DOWN, KEYFN.SCAN, KEYFN.SCAN_SKIP, KEYFN.MONITOR_TOGGLE,
		KEYFN.SPLIT, KEYFN.EMERGENCY, KEYFN.KEY_LOCK, KEYFN.HOME_ZONE, KEYFN.TONE_BURST,
		KEYFN.COPY_VFO, KEYFN.VFO_TOGGLE, KEYFN.CALL_BACK, KEYFN.TALK_LABEL, KEYFN.AB, KEYFN.DUAL_WATCH,
	];
	return order.filter((fn) => keyassignAllowed(fn, hold, { home, features }))
		.map((fn) => ({ value: fn, labelKey: KEYFN_LABEL[fn] }));
}

// Role list for the UI: named from radios.json keys, or "Key N" when unknown
export function roleNames(radioKeys) {
	const a = radioKeys?.assignable || [];
	const h = radioKeys?.home || [];
	if (a.length || h.length) return [...a, ...h];
	return Array.from({ length: KEYASSIGN_ROLES }, (_, i) => null);
}

export function defaultQuickKeys() {
	return {
		owned: false,
		roles: Array.from({ length: KEYASSIGN_ROLES }, () => ({ press: KEYFN.DEFAULT, hold: KEYFN.DEFAULT })),
	};
}

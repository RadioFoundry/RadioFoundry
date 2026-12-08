// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Key assignment in the Codeplug Editor (site/static/js/codeplug/keyassign.js, docs/spec/ui.md 3.1).
// Run with node --test site/tests/ (site/tests/run.sh).

import { test } from "node:test";
import assert from "node:assert/strict";

import { CodeplugImage } from "../static/js/codeplug/image.js";
import { decode, encode, empty } from "../static/js/codeplug/model.js";
import {
	QUICK_KEYS, KEYASSIGN_MARKER, KEYASSIGN_MARKER_V1, KEYFN, KEYASSIGN_ROLES,
	decodeQuickKeys, encodeQuickKeys, keyassignAllowed, keyfnOptions, roleNames,
} from "../static/js/codeplug/keyassign.js";
import { put16, u16 } from "../static/js/codeplug/fields.js";

function withSlots(slots) {
	const img = CodeplugImage.blank();
	for (let i = 0; i < slots.length; i++) put16(img.bytes, QUICK_KEYS + i * 2, slots[i]);
	return img;
}

test("keyassignAllowed: press/hold and home rules", () => {
	assert.equal(keyassignAllowed(KEYFN.MONITOR, false), true);
	assert.equal(keyassignAllowed(KEYFN.MONITOR, true), false);
	assert.equal(keyassignAllowed(KEYFN.EMERGENCY, true), true);
	assert.equal(keyassignAllowed(KEYFN.EMERGENCY, false), false);
	assert.equal(keyassignAllowed(KEYFN.TONE_BURST, false), true);
	assert.equal(keyassignAllowed(KEYFN.TONE_BURST, true), false);
	assert.equal(keyassignAllowed(KEYFN.MONITOR, false, { home: true }), false);
	assert.equal(keyassignAllowed(KEYFN.EMERGENCY, true, { home: true }), false);
	assert.equal(keyassignAllowed(KEYFN.HEAR_ALL, false), false);
	assert.equal(keyassignAllowed(KEYFN.MONITOR_LATCH, true), false);
	assert.equal(keyassignAllowed(KEYFN.COPY_VFO, false, { features: "FM,DMR" }), false);
	assert.equal(keyassignAllowed(KEYFN.COPY_VFO, false, { features: "FM,DMR,VFO" }), true);
	assert.equal(keyassignAllowed(KEYFN.TALK_LABEL, false, { features: "FM" }), false);
	assert.equal(keyassignAllowed(KEYFN.AB, false, { features: "FM,DMR,DUAL_WATCH" }), true);
});

test("decodeQuickKeys: no marker stays unowned Defaults", () => {
	const img = CodeplugImage.blank();
	put16(img.bytes, QUICK_KEYS, 0x1234);
	put16(img.bytes, QUICK_KEYS + 2, 0x0702);
	const qk = decodeQuickKeys(img.bytes);
	assert.equal(qk.owned, false);
	assert.equal(qk.roles.length, KEYASSIGN_ROLES);
	assert.ok(qk.roles.every((r) => r.press === KEYFN.DEFAULT && r.hold === KEYFN.DEFAULT));
	// encode without an edit leaves foreign bytes alone
	const before = img.bytes.slice(QUICK_KEYS, QUICK_KEYS + 20);
	encodeQuickKeys(qk, img.bytes);
	assert.deepEqual([...img.bytes.subarray(QUICK_KEYS, QUICK_KEYS + 20)], [...before]);
});

test("decodeQuickKeys: layout 2 marker and roles", () => {
	const slots = new Array(10).fill(0);
	slots[0] = KEYASSIGN_MARKER;
	slots[1] = KEYFN.SCAN | (KEYFN.POWER << 8);
	slots[2] = KEYFN.MONITOR;	// press Monitor, hold Default
	const qk = decodeQuickKeys(withSlots(slots).bytes);
	assert.equal(qk.owned, true);
	assert.equal(qk.roles[0].press, KEYFN.SCAN);
	assert.equal(qk.roles[0].hold, KEYFN.POWER);
	assert.equal(qk.roles[1].press, KEYFN.MONITOR);
	assert.equal(qk.roles[1].hold, KEYFN.DEFAULT);
});

test("decodeQuickKeys: layout 1 migrates on first encode", () => {
	const slots = new Array(10).fill(0);
	slots[0] = KEYASSIGN_MARKER_V1;
	slots[1] = KEYFN.SCAN;		// role 0 press
	slots[2] = KEYFN.POWER;		// role 0 hold
	slots[3] = KEYFN.ZONE_UP;
	slots[4] = KEYFN.NONE;
	const img = withSlots(slots);
	const qk = decodeQuickKeys(img.bytes);
	assert.equal(qk.owned, true);
	assert.equal(qk.roles[0].press, KEYFN.SCAN);
	assert.equal(qk.roles[0].hold, KEYFN.POWER);
	assert.equal(qk.roles[1].press, KEYFN.ZONE_UP);
	assert.equal(qk.roles[1].hold, KEYFN.NONE);
	// edit role 2 so encode runs
	qk.roles[2] = { press: KEYFN.KEY_LOCK, hold: KEYFN.DEFAULT };
	qk.owned = true;
	encodeQuickKeys(qk, img.bytes);
	assert.equal(u16(img.bytes, QUICK_KEYS), KEYASSIGN_MARKER);
	assert.equal(u16(img.bytes, QUICK_KEYS + 2), KEYFN.SCAN | (KEYFN.POWER << 8));
	assert.equal(u16(img.bytes, QUICK_KEYS + 4), KEYFN.ZONE_UP | (KEYFN.NONE << 8));
	assert.equal(u16(img.bytes, QUICK_KEYS + 6), KEYFN.KEY_LOCK);
});

test("encodeQuickKeys: first edit of foreign slots writes the marker", () => {
	const img = CodeplugImage.blank();
	put16(img.bytes, QUICK_KEYS, 0xBEEF);
	put16(img.bytes, QUICK_KEYS + 2, 0xFACE);
	const qk = decodeQuickKeys(img.bytes);
	assert.equal(qk.owned, false);
	qk.owned = true;
	qk.roles[0] = { press: KEYFN.SCAN, hold: KEYFN.DEFAULT };
	encodeQuickKeys(qk, img.bytes);
	assert.equal(u16(img.bytes, QUICK_KEYS), KEYASSIGN_MARKER);
	assert.equal(u16(img.bytes, QUICK_KEYS + 2), KEYFN.SCAN);
	assert.equal(u16(img.bytes, QUICK_KEYS + 4), 0);
});

test("model round-trip: general edit leaves quick keys; Keys edit touches only 0x7524", () => {
	const slots = new Array(10).fill(0);
	slots[0] = KEYASSIGN_MARKER;
	slots[1] = KEYFN.SCAN | (KEYFN.AB << 8);
	const img = withSlots(slots);
	const m = decode(img);
	assert.equal(m.general.quickKeys.roles[0].press, KEYFN.SCAN);
	assert.equal(m.general.quickKeys.roles[0].hold, KEYFN.AB);

	m.general = { ...m.general, radioName: "TESTCALL" };
	const out1 = encode(m);
	assert.deepEqual([...out1.bytes.subarray(QUICK_KEYS, QUICK_KEYS + 20)],
		[...img.bytes.subarray(QUICK_KEYS, QUICK_KEYS + 20)], "name edit keeps slots");

	m.general = {
		...m.general,
		quickKeys: {
			owned: true,
			roles: m.general.quickKeys.roles.map((r, i) => (i === 0 ? { press: KEYFN.POWER, hold: KEYFN.NONE } : { ...r })),
		},
	};
	const out2 = encode(m);
	assert.equal(u16(out2.bytes, QUICK_KEYS), KEYASSIGN_MARKER);
	assert.equal(u16(out2.bytes, QUICK_KEYS + 2), KEYFN.POWER | (KEYFN.NONE << 8));
	// boot text and general identity bytes aside from our slots stay as the blank image had them except radioName
	assert.equal(decode(out2).general.radioName, "TESTCALL");
	assert.equal(decode(out2).general.quickKeys.roles[0].press, KEYFN.POWER);
});

test("empty model has unowned quickKeys", () => {
	const m = empty();
	assert.equal(m.general.quickKeys.owned, false);
	assert.equal(m.general.quickKeys.roles.length, KEYASSIGN_ROLES);
});

test("keyfnOptions and roleNames", () => {
	const press = keyfnOptions(false, { features: "FM,DMR,VFO,DUAL_WATCH,FM_TX_TONES,DMR_EMERGENCY" });
	assert.ok(press.some((o) => o.value === KEYFN.MONITOR));
	assert.ok(!press.some((o) => o.value === KEYFN.EMERGENCY));
	const hold = keyfnOptions(true, { home: true, features: "FM,DMR,VFO,DUAL_WATCH,FM_TX_TONES,DMR_EMERGENCY" });
	assert.ok(!hold.some((o) => o.value === KEYFN.EMERGENCY));
	assert.ok(!hold.some((o) => o.value === KEYFN.MONITOR));
	assert.deepEqual(roleNames({ assignable: ["SK1", "SK2"], home: ["P1", "P2"] }), ["SK1", "SK2", "P1", "P2"]);
	assert.deepEqual(roleNames(null), Array(KEYASSIGN_ROLES).fill(null));
});

// assignable then home: a write of home-key Scan must land in slot 3 (role 2)
test("role order: home keys follow side keys in the slots", () => {
	const img = CodeplugImage.blank();
	const m = decode(img);
	const roles = m.general.quickKeys.roles.map((r) => ({ ...r }));
	roles[0] = { press: KEYFN.MONITOR, hold: KEYFN.DEFAULT };	// first side
	roles[1] = { press: KEYFN.AB, hold: KEYFN.DUAL_WATCH };	// second side
	roles[2] = { press: KEYFN.SCAN, hold: KEYFN.DEFAULT };	// first home
	roles[3] = { press: KEYFN.ZONE_UP, hold: KEYFN.ZONE_DOWN };	// second home
	m.general = { ...m.general, quickKeys: { owned: true, roles } };
	const out = encode(m);
	assert.equal(u16(out.bytes, QUICK_KEYS), KEYASSIGN_MARKER);
	assert.equal(u16(out.bytes, QUICK_KEYS + 2), KEYFN.MONITOR);
	assert.equal(u16(out.bytes, QUICK_KEYS + 4), KEYFN.AB | (KEYFN.DUAL_WATCH << 8));
	assert.equal(u16(out.bytes, QUICK_KEYS + 6), KEYFN.SCAN);
	assert.equal(u16(out.bytes, QUICK_KEYS + 8), KEYFN.ZONE_UP | (KEYFN.ZONE_DOWN << 8));
	const back = decode(out).general.quickKeys;
	assert.equal(back.roles[2].press, KEYFN.SCAN);
	assert.equal(back.roles[3].hold, KEYFN.ZONE_DOWN);
});

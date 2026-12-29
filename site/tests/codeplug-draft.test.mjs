// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The editor's draft (editor/app.js draftNow, restored at start): it is the encoded image, and a value validate() calls
// an error may not fit a record (a 1296 MHz frequency, a DMR ID past 24 bits, a tone that doesn't parse). The draft
// keeps those values beside the bytes (draftKeeps) and puts them back after the decode (restoreKeeps), so a reload
// shows the same value and the same problem (issue #2359). Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";

import { decode, encode, empty, validate, newChannel, newContact, draftKeeps, restoreKeeps } from "../static/js/codeplug/model.js";

// The draft's round trip as the page makes it: encode, the keeps taken after (encode numbers the records), decode
function reload(m) {
	const bytes = encode(m).bytes.slice();
	const keeps = draftKeeps(m);
	const back = decode({ bytes });
	restoreKeeps(back, keeps);
	return { back, keeps, bytes };
}

const problems = (m, code) => validate(m).filter((p) => p.code === code).map((p) => p.field);

function withChannel(fields) {
	const m = empty();
	m.channels.push(newChannel({ name: "Test", rxHz: 438500000, txHz: 438500000, ...fields }));
	return m;
}

test("a 1296 MHz channel comes back at 1296 MHz with its problem, not at 296 MHz", () => {
	const m = withChannel({ rxHz: 1296000000, txHz: 1296000000 });
	assert.deepEqual(problems(m, "bad_freq"), ["rxHz", "txHz"]);
	const { back } = reload(m);
	assert.equal(back.channels[0].rxHz, 1296000000);
	assert.equal(back.channels[0].txHz, 1296000000);
	assert.deepEqual(problems(back, "bad_freq"), ["rxHz", "txHz"]);
});

test("a channel's DMR ID past 24 bits comes back with its problem, not as 0", () => {
	const m = withChannel({ mode: "dmr", dmrId: 16777216 });
	const { back } = reload(m);
	assert.equal(back.channels[0].dmrId, 16777216);
	assert.ok(problems(back, "id_range").includes("dmrId"));
});

test("the radio's DMR ID past 24 bits comes back with its problem", () => {
	const m = withChannel({});
	m.general.dmrId = 16777216;
	const { back } = reload(m);
	assert.equal(back.general.dmrId, 16777216);
	assert.ok(validate(back).some((p) => p.table === "general" && p.code === "id_range"));
});

test("a contact ID past 24 bits comes back as the user typed it, still linked from its channel and list", () => {
	const m = withChannel({ mode: "dmr" });
	const far = newContact({ name: "Far", id: 16777221, type: "private" });
	const near = newContact({ name: "Near", id: 91, type: "group" });
	m.contacts.push(near, far);
	m.channels[0].contact = far;
	m.rxLists.push({ name: "List", contacts: [near, far] });
	const { back } = reload(m);
	// the decode drops a contact whose ID reads back 0: the draft keeps the whole record
	const c = back.contacts.find((x) => x.name === "Far");
	assert.ok(c, "the contact is back");
	assert.equal(c.id, 16777221);
	assert.equal(back.channels[0].contact, c);
	assert.deepEqual(back.rxLists[0].contacts.map((x) => x.name), ["Near", "Far"]);
	assert.ok(validate(back).some((p) => p.table === "contacts" && p.code === "id_range"));
	assert.ok(!validate(back).some((p) => p.code === "dangling"));
});

test("a tone that doesn't parse comes back with its problem, not as none", () => {
	const m = withChannel({ rxTone: "88.x" });
	assert.deepEqual(problems(m, "bad_tone"), ["rxTone"]);
	const { back } = reload(m);
	assert.equal(back.channels[0].rxTone, "88.x");
	assert.deepEqual(problems(back, "bad_tone"), ["rxTone"]);
});

test("a valid codeplug's draft keeps nothing and its bytes are the image's", () => {
	const m = withChannel({ rxTone: "88.5", mode: "dmr", dmrId: 1234567 });
	m.general.dmrId = 7654321;
	const { keeps, bytes } = reload(m);
	assert.deepEqual(keeps, []);
	assert.deepEqual(bytes, encode(m).bytes);
});

test("restoreKeeps skips a record that isn't in the decoded codeplug, and an empty or missing list", () => {
	const m = withChannel({});
	assert.doesNotThrow(() => restoreKeeps(m, [{ table: "channels", number: 999, field: "rxHz", value: 1 }]));
	assert.doesNotThrow(() => restoreKeeps(m, undefined));
	assert.equal(m.channels[0].rxHz, 438500000);
});

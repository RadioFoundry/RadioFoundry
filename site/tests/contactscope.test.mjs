// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A contact's scope in the Codeplug Editor (docs/spec/codeplug-native.md 2.1): the shared vectors
// (tests/vectors/contact-scope.txt) the C host tests read too, and what editing does with the two bytes. Run with
// node --test site/tests/ (site/tests/run.sh).

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

import { CodeplugImage } from "../static/js/codeplug/image.js";
import { decodeArea, setValue, putArea } from "../static/js/codeplug/kv.js";
import { decode, encode, empty, newContact, remove, moveTo } from "../static/js/codeplug/model.js";
import { CONTACTS, CONTACT_SIZE } from "../static/js/codeplug/records.js";
import { MODE_KEY, newSystem } from "../static/js/codeplug/channelmodes.js";
import { SCOPE, scopeCheck } from "../static/js/codeplug/contactscope.js";
import { addContacts } from "../static/js/codeplug/sources/output.js";
import { exportTable, importTable } from "../static/js/codeplug/csv.js";
import { History } from "../static/js/editor/undo.js";

const VECTORS = new URL("../../tests/vectors/contact-scope.txt", import.meta.url);
const bytes = (s) => Uint8Array.from(s.match(/../g), (x) => parseInt(x, 16));
const hex = (b) => [...b].map((x) => x.toString(16).padStart(2, "0")).join("").toUpperCase();
const TYPES = ["group", "private", "all"];
const BLANK = CodeplugImage.blank();

const slot = (img, n) => img.bytes.subarray(CONTACTS + (n - 1) * CONTACT_SIZE, CONTACTS + n * CONTACT_SIZE);
const pair = (img, n) => hex(slot(img, n).subarray(0x15, 0x17));
const round = (m) => decode(encode(m));
const byName = (m, name) => m.contacts.find((c) => c.name === name);

// A record as a tool would store it: ID, call type, the two bytes, the timeslot byte
function record(name, id, type, scope, { check, ts = 0x01 } = {}) {
	const r = new Uint8Array(CONTACT_SIZE).fill(0xFF);
	for (let i = 0; i < name.length; i++) r[i] = name.charCodeAt(i);
	r.set(bytes(String(id).padStart(8, "0")), 0x10);
	r[0x14] = TYPES.indexOf(type);
	r[0x15] = scope;
	r[0x16] = check ?? (scope ? scopeCheck(r) : 0);
	r[0x17] = ts;
	return r;
}

// An image with system records ([number from 0, type]) and contact records by number
function image(systems, records) {
	const img = BLANK.clone();
	let entries = decodeArea(img.bytes).entries ?? [];
	for (const [n, type] of systems) {
		const v = new Uint8Array(28);
		v[0] = type;
		entries = setValue(entries, MODE_KEY.system + n, v);
	}
	if (systems.length) putArea(img.bytes, entries);
	for (const [n, r] of Object.entries(records)) slot(img, Number(n)).set(r);
	return img;
}

// The vectors' "systems" lines: "-", or n:type and first-last:type split on commas
function systemList(text) {
	if (text === "-") return [];
	return text.split(",").flatMap((part) => {
		const [range, type] = part.split(":");
		const [a, b = a] = range.split("-").map((x) => parseInt(x, 16));
		return Array.from({ length: b - a + 1 }, (_, i) => [a + i, parseInt(type, 16)]);
	});
}

// The model's scope as the byte it reads as
const asByte = (s) => (s === null ? 0 : typeof s === "number" ? s : SCOPE.system + s.number - 1);

test("vectors: the scope as read and as written, byte for byte as the firmware", () => {
	let systems = [], reads = 0, writes = 0;
	for (const line of readFileSync(VECTORS, "utf8").split(/\r?\n/)) {
		const w = line.split(" ");
		if (w[0] === "systems") systems = systemList(w[1]);
		else if (w[0] === "read") {
			reads++;
			const m = decode(image(systems, { 9: bytes(w[1]) }));
			assert.equal(asByte(m.contacts[0].scope), parseInt(w[2], 16), line);
		} else if (w[0] === "write") {
			writes++;
			const [, old, id, type, ts, scope, b15, b16, tsBack] = w;
			const m = decode(image(systems, { 3: bytes(old) }));
			if (!m.contacts.length) m.contacts.push(newContact({ number: 3 }));
			const value = parseInt(scope, 16);
			Object.assign(m.contacts[0], {
				name: "New name", id: parseInt(id, 16), type: TYPES[Number(type)], timeslot: Number(ts),
				scope: m.systems.find((s) => SCOPE.system + s.number - 1 === value) ?? (value || null),
			});
			const out = encode(m);
			assert.equal(pair(out, 3), hex([parseInt(b15, 16), parseInt(b16, 16)]), line);
			assert.equal(decode(out).contacts[0].timeslot, Number(tsBack), line);
		}
	}
	assert.ok(reads > 500 && writes > 50, `${reads} reads, ${writes} writes`);
});

// Systems 0 DMR, 1 P25, 2 NXDN, 3 of a later type, and contacts for them; "Stale" has a scope that doesn't count
function sample() {
	// written once by the editor first, so the system records are as it writes them
	const img = encode(decode(image([[0, 1], [1, 3], [2, 4], [3, 0x77]], {})));
	const records = {
		1: record("DMR sys", 1001, "private", 0x40, { ts: 0x02 }),
		2: record("P25 sys", 1002, "private", 0x41),
		3: record("NXDN", 1003, "group", SCOPE.nxdn),
		4: record("Stale", 1004, "group", SCOPE.p25, { check: 0x5A, ts: 0x02 }),
		5: record("Gone sys", 1005, "group", 0x49),
		6: record("All three", 1006, "group", SCOPE.all),
		7: record("Later", 1007, "group", 0x43),
		8: record("P25 slot", 1008, "group", SCOPE.p25, { ts: 0x02 }),
	};
	for (const [n, r] of Object.entries(records)) slot(img, Number(n)).set(r);
	return img;
}
const pairs = (img) => Object.fromEntries(decode(img).contacts.map((c) => [c.name, pair(img, c.number)]));
// Every contact's scope, by name
const scopes = (m) => Object.fromEntries(m.contacts.map((c) => [c.name, asByte(c.scope)]));

test("an untouched codeplug changes no byte, stale scopes and a timeslot without DMR included", () => {
	const img = sample();
	const m = decode(img);
	assert.equal(byName(m, "DMR sys").scope, m.systems[0]);
	assert.equal(byName(m, "NXDN").scope, SCOPE.nxdn);
	assert.equal(byName(m, "Stale").scope, null);
	assert.equal(byName(m, "Gone sys").scope, null);
	assert.deepEqual(encode(m).bytes, img.bytes);
});

test("a name or timeslot change keeps both bytes; a scope without DMR stores no timeslot", () => {
	const img = sample();
	const before = pairs(img);
	const m = decode(img);
	for (const c of m.contacts) {
		c.name = `${c.name} x`;
		c.timeslot = 2;
	}
	const out = encode(m);
	const back = decode(out).contacts;
	for (const c of back) assert.equal(pair(out, c.number), before[c.name.slice(0, -2)], c.name);
	const ts = Object.fromEntries(back.map((c) => [c.name.slice(0, -2), c.timeslot]));
	assert.deepEqual([ts["DMR sys"], ts["P25 sys"], ts.NXDN, ts.Stale, ts["P25 slot"]], [2, 0, 0, 2, 0]);
});

test("an ID or call type change computes a valid scope's check again, else clears the pair", () => {
	const m = decode(sample());
	for (const c of m.contacts) c.id += c.name === "NXDN" ? 0 : 100;
	byName(m, "NXDN").type = "private";
	const out = encode(m);
	const back = decode(out);
	assert.equal(byName(back, "DMR sys").scope, back.systems[0]);
	assert.equal(byName(back, "P25 sys").scope, back.systems[1]);
	assert.equal(byName(back, "NXDN").scope, SCOPE.nxdn);
	for (const name of ["Stale", "Gone sys", "All three"]) assert.equal(pair(out, byName(back, name).number), "0000", name);
});

test("a scope left beside another contact reads as none", () => {
	const img = sample();
	const other = record("Other", 2002, "private", 0);
	other.set(slot(img, 2).subarray(0x15, 0x17), 0x15);
	slot(img, 2).set(other);
	assert.equal(byName(decode(img), "Other").scope, null);
});

test("moving and renumbering contacts carries the whole record", () => {
	const img = sample();
	const before = pairs(img), want = scopes(decode(img));
	let m = decode(img);
	moveTo(m, "contacts", [byName(m, "Later"), byName(m, "P25 slot")], 1);
	let out = encode(m);
	assert.deepEqual(pairs(out), before);
	assert.equal(decode(out).contacts[0].name, "Later");
	m = decode(out);
	m.contacts.forEach((c, i) => (c.number = 40 - i));
	out = encode(m);
	assert.deepEqual(pairs(out), before);
	assert.deepEqual(scopes(decode(out)), want);
});

test("a contact written over another contact's old slot inherits nothing", () => {
	const m = decode(sample());
	remove(m, "contacts", [byName(m, "DMR sys"), byName(m, "P25 sys")]);
	// the same ID and type as the contact that had the slot, so only its being new tells them apart
	m.contacts.push(newContact({ number: 1, name: "DMR sys", id: 1001, type: "private", timeslot: 2 }));
	addContacts(m, [{ id: 1002, call: "N0CALL", name: "", city: "", state: "", country: "" }], { template: "{call}" });
	m.contacts.at(-1).number = 2;
	const out = encode(m);
	assert.equal(pair(out, 1), "0000");
	assert.equal(pair(out, 2), "0000");
	assert.equal(byName(decode(out), "N0CALL").number, 2);
});

test("a duplicate and an undone edit keep the scope", () => {
	const m = decode(sample());
	const history = new History();
	const src = byName(m, "DMR sys");
	history.record(m);
	m.contacts.push({ ...src, number: null, name: "Copy" });	// as the page duplicates
	let back = round(m);
	assert.equal(byName(back, "Copy").scope, back.systems[0]);
	history.record(m);
	Object.assign(byName(m, "Copy"), { id: 7, scope: SCOPE.p25 });
	assert.equal(src.scope, m.systems[0]);
	history.undo(m);
	history.undo(m);
	assert.deepEqual(encode(m).bytes, sample().bytes);
	history.redo(m);
	back = round(m);
	assert.equal(byName(back, "Copy").scope, back.systems[0]);
	assert.equal(byName(back, "DMR sys").scope, back.systems[0]);
});

test("deleting a system gives its contacts its mode, and undo gives the system back", () => {
	const m = decode(sample());
	const history = new History();
	history.record(m);
	remove(m, "systems", [m.systems[0], m.systems[1], m.systems[3]]);
	const out = encode(m);
	const back = decode(out);
	assert.equal(byName(back, "DMR sys").scope, SCOPE.dmr);
	assert.equal(byName(back, "DMR sys").timeslot, 2);
	assert.equal(byName(back, "P25 sys").scope, SCOPE.p25);
	assert.equal(pair(out, 7), "0000");	// a type whose mode isn't known
	history.undo(m);
	assert.deepEqual(encode(m).bytes, sample().bytes);
});

test("a renumbered system's contacts follow it", () => {
	const m = decode(sample());
	const [dmr, p25] = m.systems;
	[dmr.number, p25.number] = [p25.number, dmr.number];
	const back = round(m);
	assert.equal(byName(back, "DMR sys").scope.type, 1);
	assert.equal(byName(back, "DMR sys").scope.number, 2);
	assert.equal(byName(back, "P25 sys").scope.number, 1);
});

test("a system numbered above 183 stands for its mode", () => {
	const m = empty();
	const low = Object.assign(newSystem(m, 3, "Low"), { number: 184 });
	const high = Object.assign(newSystem(m, 3, "High"), { number: 185 });
	m.systems.push(low, high);
	m.contacts.push(newContact({ name: "Low", id: 1, scope: low, timeslot: 1 }));
	m.contacts.push(newContact({ name: "High", id: 2, scope: high }));
	const back = round(m);
	assert.equal(byName(back, "Low").scope.number, 184);
	assert.equal(byName(back, "Low").timeslot, 0);
	assert.equal(byName(back, "High").scope, SCOPE.p25);
});

const HEAD = "Number,Name,ID,Call Type,Timeslot";

test("an unchanged contacts CSV export and import changes no byte", () => {
	const img = sample();
	// two contacts with one ID and name, told apart by their numbers only
	slot(img, 9).set(record("Twin", 3000, "group", SCOPE.dmr));
	slot(img, 10).set(record("Twin", 3000, "group", SCOPE.nxdn));
	const m = decode(img);
	const csv = exportTable(m, "contacts");
	importTable(m, csv, "contacts");
	assert.deepEqual(encode(m).bytes, img.bytes);
	// the rows in another order, the numbers as they were
	const [head, ...rows] = csv.trimEnd().split("\r\n");
	importTable(m, [head, ...rows.reverse()].join("\r\n"), "contacts");
	assert.deepEqual(encode(m).bytes, img.bytes);
});

test("a CSV with two numbers swapped keeps each contact's scope and timeslot", () => {
	const img = sample();
	slot(img, 9).set(record("DMR TG", 200, "group", 0, { ts: 0x02 }));
	slot(img, 10).set(record("P25 TG", 100, "group", SCOPE.p25));
	// one ID for two modes: the names say which is which
	slot(img, 11).set(record("DMR 500", 500, "group", SCOPE.dmr));
	slot(img, 12).set(record("P25 500", 500, "group", SCOPE.p25));
	const before = pairs(img);
	const m = decode(img);
	const swap = (text, a, b, one, two) => text.replace(`\n${a},${one}`, `\nX,${one}`).replace(`\n${b},${two}`, `\n${a},${two}`).replace("\nX,", `\n${b},`);
	const csv = swap(swap(exportTable(m, "contacts"), 9, 10, "DMR TG", "P25 TG"), 11, 12, "DMR 500", "P25 500");
	importTable(m, csv, "contacts");
	const out = encode(m), back = decode(out);
	assert.deepEqual([byName(back, "DMR TG").number, byName(back, "P25 TG").number], [10, 9]);
	assert.deepEqual([byName(back, "DMR 500").number, byName(back, "P25 500").number], [12, 11]);
	assert.deepEqual(pairs(out), before);
	assert.equal(byName(back, "DMR TG").timeslot, 2);
	assert.equal(byName(back, "P25 TG").scope, SCOPE.p25);
});

test("another contact list imported over scoped contacts takes a scope by ID and call type only", () => {
	const img = sample();
	slot(img, 2)[0x17] = 0x81;	// a bit of another tool's, which goes where its record goes
	const m = decode(img);
	const history = new History();
	m.contacts.push(newContact({ number: 20, name: "Page", id: 5 }));
	const before = encode(m).bytes;
	history.record(m);
	importTable(m, [HEAD,
		"1,Stranger,7001,Private,2",	// over "DMR sys"
		"2,Moved,1001,Private,1",	// "DMR sys" renamed and renumbered
		"3,NXDN,1003,Private,",	// another call type
		"6,New TS,1002,Private,2",	// a P25 system's ID, with a timeslot
		"8,P25 slot,1008,Group,2",	// unchanged, its timeslot stored beside a P25 scope
		"20,Twice,1002,Private,",	// over the contact the page added
		"7,Again,1001,Private,",	// a second row for one old contact
	].join("\n"), "contacts");
	const out = encode(m), back = decode(out);
	assert.equal(byName(back, "Stranger").scope, null);
	assert.equal(byName(back, "Stranger").timeslot, 2);
	assert.equal(byName(back, "Moved").scope, back.systems[0]);
	assert.equal(byName(back, "NXDN").scope, null);
	assert.equal(byName(back, "New TS").scope, null);
	assert.equal(byName(back, "New TS").timeslot, 2);
	assert.equal(byName(back, "P25 slot").scope, SCOPE.p25);
	assert.equal(byName(back, "P25 slot").timeslot, 2);
	assert.equal(byName(back, "Twice").scope, back.systems[1]);
	assert.equal(byName(back, "Again").scope, back.systems[0]);
	// undone, the contact the page added is new again: it takes none of the record the import gave it
	history.undo(m);
	assert.deepEqual(encode(m).bytes, before);
});

test("contacts of one ID and call type, all renamed in the CSV, keep their scopes by number", () => {
	const img = BLANK.clone();
	const scopes = [SCOPE.dmr, SCOPE.p25, SCOPE.nxdn];
	scopes.forEach((scope, i) => slot(img, i + 1).set(record(`Old ${i + 1}`, 3000, "group", scope)));
	const m = decode(img);
	importTable(m, [HEAD, "3,New 3,3000,Group,", "2,New 2,3000,Group,", "1,New 1,3000,Group,"].join("\n"), "contacts");
	const back = round(m);
	assert.deepEqual([1, 2, 3].map((n) => byName(back, `New ${n}`).scope), scopes);
});

test("two CSV rows don't take the scope of one old contact while another is left", () => {
	const img = BLANK.clone();
	slot(img, 1).set(record("Club", 3000, "group", SCOPE.p25));
	slot(img, 2).set(record("Other", 3000, "group", SCOPE.nxdn));
	const m = decode(img);
	// both have the first contact's name; the second row's number is new
	importTable(m, [HEAD, "1,Club,3000,Group,", "5,Club,3000,Group,"].join("\n"), "contacts");
	const back = round(m);
	assert.deepEqual([1, 5].map((n) => back.contacts.find((c) => c.number === n).scope), [SCOPE.p25, SCOPE.nxdn]);
});

test("adding RadioID contacts skips a number only when a contact for it covers DMR", () => {
	const m = decode(sample());
	const [dmr, p25] = m.systems;
	m.contacts = [
		newContact({ name: "P25", id: 1, type: "private", scope: SCOPE.p25 }),
		newContact({ name: "P25 sys", id: 2, type: "private", scope: p25 }),
		newContact({ name: "DMR sys", id: 3, type: "private", scope: dmr }),
		newContact({ name: "Any", id: 4, type: "private" }),
	];
	const users = [1, 2, 3, 4].map((id) => ({ id, call: `N${id}`, name: "", city: "", state: "", country: "" }));
	assert.deepEqual(addContacts(m, users, { template: "{call}" }), { added: 2, existing: 2, full: 0 });
	assert.deepEqual(m.contacts.slice(4).map((c) => c.id), [1, 2]);
});

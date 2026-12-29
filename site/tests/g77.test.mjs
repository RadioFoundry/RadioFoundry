// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// CPS codeplug files (.g77, docs/spec/codeplug-g77.md) through the production opener, as the editor loads them, and
// in the page. Every file is built here. The positions are written out, not taken from the reader, and each test names
// the samples that show its facts ("Where this comes from" in the spec); no sample's bytes are here.

import { test } from "node:test";
import assert from "node:assert/strict";
import { openFile } from "../static/js/codeplug/open.js";
import { decode, empty, encode, newChannel } from "../static/js/codeplug/model.js";
import { STOCK } from "../static/js/codeplug/stock_tyt.js";
import { channelAddr, decodeChannel, CH_SIZE } from "../static/js/codeplug/records.js";
import { openEditor, pageTest } from "./editorpage.mjs";
import { Stock } from "./stockfix.mjs";

const SIZE = 131072;
// where channels 1, 129, 257, ... start; 16 bytes before each, one bit per channel marks the ones in use (C/C1, C/C2)
const BANKS = [14224, 45504, 52688, 59872, 67056, 74240, 81424, 88608];
const channelAt = (n) => BANKS[Math.floor((n - 1) / 128)] + ((n - 1) % 128) * 56;
const contactAt = (n) => 95776 + (n - 1) * 24;
const listAt = (n) => 120480 + (n - 1) * 80;
const zoneAt = (n) => 32816 + (n - 1) * 176;
const dtmfAt = (n) => 12168 + (n - 1) * 32;

class File {
	constructor() {
		this.b = new Uint8Array(SIZE).fill(0xFF);
		for (const at of BANKS) this.b.fill(0, at - 16, at);
		this.b.fill(0, 32784, 32816);
		this.b.fill(0, 120352, 120352 + 76);
		this.put(232, [0x09, 0x99, 0x01, 0x23]);
	}
	put(at, bytes) {
		this.b.set(bytes, at);
		return this;
	}
	text(at, len, s) {
		this.b.fill(0xFF, at, at + len);
		return this.put(at, [...s].map((c) => c.charCodeAt(0)));
	}
	numbers(at, list) { return this.put(at, list.flatMap((n) => [n & 0xFF, n >> 8])); }
	// an analog channel on 145.12345 / 144.52345 MHz, everything else 0 or none; set: {offset: byte}
	channel(n, name, set = {}) {
		const at = channelAt(n), bank = BANKS[Math.floor((n - 1) / 128)] - 16;
		this.b[bank + (((n - 1) % 128) >> 3)] |= 1 << ((n - 1) & 7);
		this.b.fill(0, at, at + 56);
		this.text(at, 16, name).put(at + 16, [0x45, 0x23, 0x51, 0x14, 0x45, 0x23, 0x45, 0x14]).put(at + 32, [0xFF, 0xFF, 0xFF, 0xFF]);
		for (const [o, v] of Object.entries(set)) this.b[at + Number(o)] = v;
		return this;
	}
	// 145.12345 MHz, 53.1337 N 3.0001 W, WIDE1-1 and nothing else; set: {offset: byte}
	aprs(n, name, set = {}) {
		const at = 5512 + (n - 1) * 64;
		this.b.fill(0, at, at + 64);
		this.text(at, 8, name).put(at + 9, [0x39, 0x85, 0x1A, 0x01, 0x80, 0x81, 0x57, 0x49, 0x44, 0x45, 0x31, 0, 1]).put(at + 55, [0xD9, 0x70, 0xDD, 0x00]);
		for (const [o, v] of Object.entries(set)) this.b[at + Number(o)] = v;
		return this;
	}
	contact(n, name, id = [0, 0, 0, 0x91], type = 0, slot = 1) {
		return this.text(contactAt(n), 16, name).put(contactAt(n) + 16, [...id, type, 0, 0, slot]);
	}
	list(n, name, members) {
		this.b[120352 + n - 1] = members.length + 1;
		this.b.fill(0, listAt(n), listAt(n) + 80);
		return this.text(listAt(n), 16, name).numbers(listAt(n) + 16, members);
	}
	zone(n, name, members) {
		this.b[32784 + ((n - 1) >> 3)] |= 1 << ((n - 1) & 7);
		this.b.fill(0, zoneAt(n), zoneAt(n) + 176);
		return this.text(zoneAt(n), 16, name).numbers(zoneAt(n) + 16, members);
	}
}
const DIGITAL = { 24: 1 };
const simple = () => new File().channel(1, "One").zone(1, "Zone", [1]);
const RX_BYTES = (...b) => ({ 16: b[0], 17: b[1], 18: b[2], 19: b[3] });

// The model the editor loads: decoded from the converted image
async function open(f, name = "my.g77") {
	const got = await openFile(name, f.b ?? f);
	assert.deepEqual([got.kind, got.from], ["converted", "g77"]);
	return { m: decode(got.image), image: got.image, counts: got.counts, notes: Object.fromEntries(got.notes.map((x) => [x.code, x.n])) };
}
const refused = (f, where, name = "my.g77") => assert.rejects(openFile(name, f.b ?? f),
	(e) => e.code === (/\.g77$/i.test(name) ? "bad_g77" : "unknown_file") && where.test(e.params.g77), String(where));
const pick = (x, keys) => Object.fromEntries(keys.map((k) => [k, x[k]]));

// B-A/B-1-A-f: one field changed in each row; the tones B-A/B6-1-A-f
test("an analog channel: every field", async () => {
	const f = simple().channel(1, "All set", {
		25: 9, 27: 4, 38: 0x68, 51: 0x76, 55: 21, 32: 0x85, 33: 0x08, 34: 0x54, 35: 0xC7,
		26: 0x39, 28: 0x85, 29: 0x1A, 30: 0x01, 31: 0x80, 36: 0x81,	// 53.1337 N, 3.0001 W
	});
	const [c] = (await open(f)).m.channels;
	assert.deepEqual(pick(c, ["number", "name", "mode", "rxHz", "txHz", "power", "tot", "bw", "squelch", "rxTone", "txTone"]),
		{ number: 1, name: "All set", mode: "fm", rxHz: 145123450, txHz: 144523450, power: 9, tot: 60, bw: 25, squelch: 21, rxTone: "88.5", txTone: "D754I" });
	assert.deepEqual(pick(c, ["rxOnly", "allSkip", "zoneSkip", "vox", "noBeep", "noEco", "useLocation", "lat", "lon"]),
		{ rxOnly: true, allSkip: true, zoneSkip: true, vox: true, noBeep: true, noEco: true, useLocation: true, lat: 53.1337, lon: -3.0001 });
	const [plain] = (await open(simple())).m.channels;
	assert.deepEqual(pick(plain, ["power", "tot", "bw", "squelch", "rxTone", "txTone", "rxOnly", "allSkip", "zoneSkip", "vox", "noBeep", "noEco", "useLocation"]),
		{ power: 0, tot: 0, bw: 12.5, squelch: 0, rxTone: "", txTone: "", rxOnly: false, allSkip: false, zoneSkip: false, vox: false, noBeep: false, noEco: false, useLocation: false });
});

test("a channel's flags: each bit is its own field", async () => {
	const flags = { rxOnly: [51, 0x04], allSkip: [51, 0x10], zoneSkip: [51, 0x20], vox: [51, 0x40], noBeep: [38, 0x40], noEco: [38, 0x20], useLocation: [38, 0x08] };
	for (const [field, [o, bit]] of Object.entries(flags)) {
		const [c] = (await open(simple().channel(1, "One", { [o]: bit }))).m.channels;
		assert.deepEqual(Object.keys(flags).filter((k) => c[k]), [field]);
	}
	const [wide] = (await open(simple().channel(1, "One", { 51: 0x02 }))).m.channels;
	assert.deepEqual([wide.bw, wide.rxOnly], [25, false]);
	const [n] = (await open(simple().channel(1, "One", { 32: 0x23, 33: 0x80 }))).m.channels;
	assert.deepEqual([n.rxTone, n.txTone], ["D023N", ""]);
});

// B-D/B-1-D-f; Force DMO B-D/B11-D-on
test("a digital channel: every field, and none of the analog ones", async () => {
	const f = simple().contact(1, "TG 91").contact(300, "TG 300").list(76, "Last list", [1]).channel(1, "Digital", {
		...DIGITAL, 38: 0x84, 39: 0x01, 40: 0x02, 41: 0x03, 43: 76, 44: 15, 46: 300 & 0xFF, 47: 300 >> 8, 48: 0x06, 49: 0x40,
		51: 0x02, 55: 0x1F, 32: 0x12, 33: 0x40,
	});
	const [c] = (await open(f)).m.channels;
	assert.deepEqual([c.mode, c.colorCode, c.timeslot, c.contact.name, c.rxList.name, c.dmrId, c.aliasTs1, c.aliasTs2, c.dmo],
		["dmr", 15, 2, "TG 300", "Last list", 0x010203, 2, 1, true]);
	assert.deepEqual([c.bw, c.rxTone, c.txTone, c.squelch], [12.5, "", "", 0]);
	const [d] = (await open(simple().channel(1, "Digital", { ...DIGITAL, 39: 0x01 }))).m.channels;
	assert.deepEqual([d.colorCode, d.timeslot, d.contact, d.rxList, d.dmrId, d.aliasTs1, d.aliasTs2, d.dmo], [0, 1, null, null, 0, 0, 0, false]);
	// what a digital channel's bytes say is ignored on an analog one
	const [a] = (await open(simple().contact(1, "TG 91").channel(1, "Analog", { 43: 200, 44: 99, 46: 1, 48: 3, 49: 0x40 }))).m.channels;
	assert.deepEqual([a.mode, a.contact, a.rxList, a.timeslot, a.aliasTs1, a.colorCode], ["fm", null, null, 1, 0, 0]);
	assert.equal((await open(simple().channel(1, "Own ID 0", { ...DIGITAL, 38: 0x80 }))).notes.radio_id_type, 1);
});

// B-F/B-1-F-f, B-M/B-1-M-f and G/G-1
test("FM Broadcast and AM: kept where RadioFoundry receives them, else left out and counted", async () => {
	const f = new File()
		.channel(1, "Radio", { 24: 2, ...RX_BYTES(0, 0, 0x85, 0x09) })	// 98.5 MHz
		.channel(2, "Tower", { 24: 3, ...RX_BYTES(0, 0x50, 0x18, 0x12) })	// 121.85 MHz
		.channel(3, "FM on 145", { 24: 2, 25: 15, 27: 99, 45: 99, 55: 31 }).channel(4, "AM on 145", { 24: 3 }).channel(5, "Analog", { 24: 0 })
		.channel(6, "FM on 121", { 24: 2, ...RX_BYTES(0, 0x50, 0x18, 0x12) }).channel(7, "AM on 98", { 24: 3, ...RX_BYTES(0, 0, 0x85, 0x09) })
		.channel(8, "TX on 121", { 20: 0, 21: 0x50, 22: 0x18, 23: 0x12 }).zone(1, "Zone", [3, 1, 4, 2, 5, 6, 7]);
	const { m, notes, image } = await open(f), want = [
		[1, "Radio", "fm", 98500000, 98500000, true], [2, "Tower", "fm", 121850000, 121850000, true], [5, "Analog", "fm", 145123450, 144523450, false],
		[8, "TX on 121", "fm", 145123450, 121850000, true]];
	const row = (n, c) => [n, c.name, c.mode, c.rxHz, c.txHz, c.rxOnly];
	assert.deepEqual(m.channels.map((c) => row(c.number, c)), want);
	// decode() makes these RX only too: the bytes the radio gets must already say so
	assert.deepEqual(want.map(([n]) => row(n, decodeChannel(image.bytes.subarray(channelAddr(n), channelAddr(n) + CH_SIZE)))), want);
	assert.deepEqual(m.zones[0].channels.map((c) => c.name), ["Radio", "Tower", "Analog"]);
	assert.equal(notes.channel_type, 4);
	assert.deepEqual((await open(new File().channel(1, "FM on 145", { 24: 2 }))).counts, { channels: 0, contacts: 0, rxLists: 0, zones: 0 });
});

// C/C1 (all 1024) and C/C2 (channel 1, 1023, 1024 and the powers of two alone)
test("channels keep their numbers, in every block of 128", async () => {
	const numbers = [1, 128, 129, 256, 257, 384, 385, 512, 513, 640, 641, 768, 769, 896, 897, 1023, 1024];
	const f = new File();
	for (const n of numbers) f.channel(n, `Ch ${n}`);
	const { m, counts } = await open(f.zone(68, "Last zone", [1024, 129, 1]));
	assert.deepEqual(m.channels.map((c) => [c.number, c.name]), numbers.map((n) => [n, `Ch ${n}`]));
	assert.deepEqual(m.zones.map((z) => [z.name, z.channels.map((c) => c.number)]), [["Last zone", [1024, 129, 1]]]);
	assert.deepEqual(counts, { channels: numbers.length, contacts: 0, rxLists: 0, zones: 1 });
});

// D/D1-1-f (types, timeslots, IDs), C (first and last), D/D2 and D/D3 (members and their order)
test("contacts, RX group lists and zones: every field, first and last records, order and references", async () => {
	const f = simple().contact(1, "Group", [0x00, 0x00, 0x31, 0x00], 0, 1).contact(2, "Private", [0x12, 0x34, 0x56, 0x78], 1, 0)
		.contact(3, "All", [0, 0, 0, 0], 2, 2).contact(4, "All 2", [0xFF, 0xFF, 0xFF, 0xFF], 2, 2).contact(1024, "Last", [0x16, 0x77, 0x72, 0x15], 0, 1)
		.list(1, "Four", [1024, 3, 1, 2]).list(2, "None", []).list(76, "Full", Array(32).fill(1))
		.channel(2, "Two").zone(2, "Full zone", Array(80).fill(2)).zone(3, "Empty", []);
	const { m } = await open(f);
	assert.deepEqual(m.contacts.map((c) => [c.number, c.name, c.id, c.type, c.timeslot]),
		[[1, "Group", 3100, "group", 0], [2, "Private", 12345678, "private", 1], [3, "All", 16777215, "all", 2], [4, "All 2", 16777215, "all", 2], [1024, "Last", 16777215, "group", 0]]);
	assert.deepEqual(m.rxLists.map((l) => [l.number, l.name, l.contacts.length]), [[1, "Four", 4], [2, "None", 0], [76, "Full", 32]]);
	assert.deepEqual(m.rxLists[0].contacts.map((c) => c.name), ["Last", "All", "Group", "Private"]);
	assert.deepEqual(m.zones.map((z) => [z.name, z.channels.length]), [["Zone", 1], ["Full zone", 80], ["Empty", 0]]);
	assert.equal(m.zones[1].channels[79].name, "Two");
});

// D/D4-1-f (codes), C (63 contacts)
test("DTMF contacts; one without digits is left out", async () => {
	const f = simple().text(dtmfAt(1), 16, "Gate").put(dtmfAt(1) + 16, [1, 2, 0]).text(dtmfAt(63), 16, "All").put(dtmfAt(63) + 16, [...Array(16).keys()]).text(dtmfAt(2), 16, "No digits");
	assert.deepEqual((await open(f)).m.dtmfContacts, [{ number: 1, name: "Gate", code: "120" }, { number: 63, name: "All", code: "0123456789ABCD*#" }]);
});

// E/E1-0001 to E/E1-0041, E/E2-0002 to E/E2-0043; D/D1-1-f has contact IDs up to 99999999
test("DMR ID, callsign and boot text, and IDs that aren't DMR IDs", async () => {
	const f = simple().text(224, 8, "Q0TSTABC").text(30016, 16, "A first line....").text(30032, 16, "Second");
	const { m, notes } = await open(f);
	assert.deepEqual(pick(m.general, ["dmrId", "radioName", "bootLine1", "bootLine2"]), { dmrId: 9990123, radioName: "Q0TSTABC", bootLine1: "A first line....", bootLine2: "Second" });
	assert.deepEqual(notes, { tot_off: 1 });

	const big = simple().put(232, [0x99, 0x99, 0x99, 0x99]).contact(1, "Too big", [0x16, 0x77, 0x72, 0x16]).contact(2, "Good").contact(3, "Zero", [0, 0, 0, 0])
		.list(1, "List", [1, 2, 3]).channel(1, "One", { ...DIGITAL, 43: 1, 46: 1 }).channel(2, "Two", { ...DIGITAL, 46: 2 }).channel(3, "Three", DIGITAL);
	const x = await open(big);
	assert.equal(x.m.general.dmrId, 0);
	assert.deepEqual([x.m.contacts.map((c) => c.name), x.m.rxLists[0].contacts.map((c) => c.name), x.m.channels.map((c) => c.contact?.name)], [["Good"], ["Good"], [undefined, "Good", undefined]]);
	assert.deepEqual([x.notes.radio_id_type, x.notes.contact_id, x.notes.channel_contact], [1, 2, 1]);
	const none = await open(simple().put(232, [0xFF, 0xFF, 0xFF, 0xFF]));
	assert.deepEqual([none.m.general.dmrId, none.notes.radio_id_type], [0, 1]);
});

// D5-1/D5-022-f (SSID), D5-1/D5-024-r and D5-039-r (position), D5-1/D5-003-r (frequency), D5-1/D5-025-f, D5-046-f,
// D5-043-f and D5-064-f (paths), D5-1/D5-067-f (icon and its table), D5-1/D5-163-f (QSY, baud rate), D5-1/D5-106-f (fixed
// position), D5-1/D5-060-r (comment), E/E6-1-on (silent), B-A/B-1-A-f and B-D/B-1-D-f rows 274-281 (a channel's choice)
test("APRS configurations: every field, and each channel's choice", async () => {
	const f = simple().aprs(1, "Plain").aprs(8, "ABCDEFGH", { 8: 15, 11: 0x9A, 14: 0x01, 21: 15, 29: 1, 30: 4 }).channel(1, "One", { 45: 8 }).channel(2, "Two", { ...DIGITAL, 45: 1 });
	f.put(5512 + 7 * 64 + 22, [0x52, 0x45, 0x4C, 0x41, 0x59, 0x32, 3]).text(5512 + 7 * 64 + 31, 23, "A comment, 23 character");
	const { m, notes } = await open(f), path = { path1: "WIDE1-1", path2: "" }, off = { baud300: false, useFixed: false, qsy: false, silent: false, ambiguity: 0 };
	assert.deepEqual(m.aprs, [
		{ number: 1, name: "Plain", ssid: 0, lat: 53.1337, lon: -3.0001, ...path, symTable: "/", symCode: "!", comment: "", txHz: 145123450, ...off },
		{ number: 8, name: "ABCDEFGH", ssid: 15, lat: -53.1337, lon: 3.0001, path1: "WIDE1-15", path2: "RELAY2-3", symTable: "\\", symCode: "%",
			comment: "A comment, 23 character", txHz: 145123450, ...off }]);
	assert.deepEqual(m.channels.map((c) => c.aprs?.name), ["ABCDEFGH", "Plain"]);
	assert.deepEqual(notes, { tot_off: 2 });
	for (const [field, bit] of Object.entries({ baud300: 0x01, useFixed: 0x02, qsy: 0x04, silent: 0x08 })) {
		const [a] = (await open(simple().aprs(1, "One", { 61: bit }))).m.aprs;
		assert.deepEqual(Object.keys(off).filter((k) => a[k]), [field]);
	}
	const [last] = (await open(simple().aprs(1, "One", { 30: 93, 55: 0, 56: 0, 57: 0 }))).m.aprs;
	assert.deepEqual([last.symCode, last.txHz], ["~", 0]);
});

// D5-1/D5-106-f (masking 1 to 7), D5-1/D5-025-f to D5-1/D5-034-f (characters in a path), D5-1/D5-060-r (24 characters)
test("what an APRS configuration can't keep is counted", async () => {
	const f = simple().aprs(1, "Masked", { 61: 0xA2 }).aprs(2, "Small", { 16: 0x69 }).aprs(3, "Other", { 16: 0x2D }).aprs(4, "Empty", { 15: 0, 21: 200 }).aprs(5, "Sharp s", { 16: 0xDF });
	f.text(5512 + 31, 24, "ABCDEFGHIJKLMNOPQRSTUVWX");
	const { m, notes } = await open(f);
	assert.deepEqual([m.aprs[0].comment, m.aprs[0].ambiguity, m.aprs[0].useFixed], ["ABCDEFGHIJKLMNOPQRSTUVW", 0, true]);
	assert.deepEqual(m.aprs.map((a) => a.path1), ["WIDE1-1", "WIDE1-1", "", "", ""]);
	assert.deepEqual(notes, { aprs_comment: 1, aprs_masking: 1, path_chars: 3, tot_off: 1 });
});

// H/H2-contact-first and the other H2 samples (deleted records)
test("a reference to a record not in use is dropped", async () => {
	const f = simple().aprs(1, "APRS1").contact(2, "Here").list(1, "List", [5, 2])
		.channel(1, "One", { ...DIGITAL, 43: 9, 45: 8, 46: 5 }).zone(1, "Zone", [77, 1]);
	const { m, notes } = await open(f);
	assert.equal(notes.channel_contact, 1);
	assert.deepEqual([m.channels[0].aprs, m.channels[0].contact, m.channels[0].rxList], [null, null, null]);
	assert.deepEqual([m.rxLists[0].contacts.map((c) => c.name), m.zones[0].channels.map((c) => c.name)], [["Here"], ["One"]]);
});

// B-A/B12-A-f and D/D1n-1-f: the bytes the CPS wrote for é, ü, ß and a Cyrillic letter; D5-2/D5-020-f and D5-104-f: é in APRS
// texts is A8 A6; H/H4-contact (a shorter name)
test("names: 16 characters, text after the end ignored, unknown characters replaced and counted", async () => {
	const f = simple().channel(1, "ABCDEFGHIJKLMNOP").contact(1, "Short").put(contactAt(1) + 6, [0x41, 0x42])
		.contact(2, "K\u00F6ln ~!").zone(1, "Caf\u00E9", [1]).channel(2, "\u00E91\u00FC2\u00DF3").contact(3, "\u00164").contact(4, "\u0080\u009F\u00A0.")
		.aprs(1, "\u00A8\u00A61").text(5512 + 31, 24, "\u00A8\u00A62").text(224, 8, "Q0\u00E9").text(30016, 16, "\u00E9");
	const { m, notes } = await open(f);
	assert.deepEqual(m.contacts.map((c) => c.name), ["Short", "K\u00F6ln ~!", "?4", "??\u00A0."]);
	assert.deepEqual([m.channels.map((c) => c.name), m.zones[0].name], [["ABCDEFGHIJKLMNOP", "\u00E91\u00FC2\u00DF3"], "Caf\u00E9"]);
	assert.deepEqual([m.aprs[0].name, m.aprs[0].comment, m.general.radioName, m.general.bootLine1], ["??1", "??2", "Q0?", "?"]);
	assert.equal(notes.name_chars, 6);
});

test("a TX frequency or a tone that isn't one: the channel is left out, the tone cleared", async () => {
	const f = simple().channel(2, "No TX", { 20: 0, 21: 0, 22: 0, 23: 0, 32: 0, 33: 0 }).channel(3, "Bad TX", { 23: 0xFF })
		.channel(4, "Zero tone", { 32: 0, 33: 0 }).channel(5, "Bad tones", { 32: 0x12, 33: 0x40, 34: 0x98, 35: 0x80 })
		.channel(6, "FM radio", { 24: 2, ...RX_BYTES(0, 0, 0x85, 0x09), 20: 0, 21: 0, 22: 0, 23: 0 });
	const { m, notes } = await open(f);
	assert.deepEqual(m.channels.map((c) => [c.name, c.rxTone, c.txTone]), [["One", "", ""], ["Zero tone", "", ""], ["Bad tones", "", ""], ["FM radio", "", ""]]);
	assert.deepEqual([notes.bad_frequency, notes.bad_tone], [2, 3]);
});

test("a value the format doesn't have, in anything else imported: refused, with the place in the report", async () => {
	const on = (n, set) => simple().channel(n, "Ch", set), digital = (set) => on(200, { ...DIGITAL, ...set });
	for (const [f, where] of [
		[on(200, { 17: 0x0A }), /^channel 200: RX frequency$/], [on(200, RX_BYTES(0, 0, 0, 0)), /^channel 200: RX frequency$/],
		[on(200, { 25: 11 }), /power/], [on(200, { 27: 34 }), /TOT/],
		[on(200, { 55: 22 }), /squelch/],
		[digital({ 44: 16 }), /color code/], [digital({ 43: 77 }), /TG list/], [digital({ 46: 1, 47: 4 }), /contact/],
		[simple().channel(200, ""), /^channel 200: name$/], [simple().contact(9, "\0"), /^contact 9: name$/],
		[simple().contact(9, "X", [0, 0, 0x0A, 0]), /^contact 9: ID$/], [simple().contact(9, "X", undefined, 3), /type/], [simple().contact(9, "X", undefined, 0, 3), /timeslot/],
		[simple().list(4, "X", []).put(120355, [3]), /^TG list 4: number of contacts$/], [simple().list(4, "X", [1025]), /^TG list 4: contact$/],
		[simple().zone(2, "", [1]), /^zone 2: name$/], [simple().zone(2, "X", [1025]), /^zone 2: channel$/],
		[on(200, { 45: 9 }), /^channel 200: APRS$/], [simple().aprs(3, "\0"), /^APRS configuration 3: name$/], [simple().aprs(3, "X", { 8: 16 }), /SSID/],
		[simple().aprs(3, "X", { 21: 16 }), /path SSID/], [simple().aprs(3, "X", { 30: 94 }), /icon/], [simple().aprs(3, "X", { 58: 0x06 }), /TX frequency/],
		[simple().aprs(3, "X", { 11: 0x2D, 10: 0x01 }), /position/], [simple().aprs(3, "X", { 14: 0x5A, 13: 0x01, 12: 1 }), /position/],
		[simple().aprs(3, "X", { 9: 0x10, 10: 0x27 }), /position/], [simple().aprs(3, "X", { 12: 0x10, 13: 0x27 }), /position/],
		[simple().text(dtmfAt(2), 16, "X").put(dtmfAt(2) + 16, [16]), /^DTMF contact 2: code$/],
		[new File().zone(1, "Zone", []), /^file: channels$/],
	]) await refused(f, where);
});

test("not a .g77 codeplug: another size, text, erased, zeros, noise, part of a RadioFoundry codeplug", async () => {
	let x = 7;
	const m = empty();
	for (let n = 1; n <= 200; n++) m.channels.push(newChannel({ number: n, name: `Ch ${n}` }));
	const line = new TextEncoder().encode("Some ordinary text, not a codeplug. 0123456789\r\n");
	const others = {
		text: new Uint8Array(SIZE).map((_, i) => line[i % line.length]), erased: new Uint8Array(SIZE).fill(0xFF), zeros: new Uint8Array(SIZE),
		noise: new Uint8Array(SIZE).map(() => (x = (x * 1103515245 + 12345) >>> 0) >>> 24), part: encode(m).bytes.slice(0, SIZE),
	};
	for (const b of Object.values(others)) {
		await refused(b, /./);
		await refused(b, /./, "x.bin");	// not said to be a .g77
	}
	for (const b of [simple().b.slice(0, SIZE - 1), new Uint8Array([...simple().b, 0xFF]), line, new Uint8Array(0)]) await refused(b, /^file: size$/);
	await assert.rejects(openFile("x.bin", simple().b.slice(1)), (e) => e.code === "unknown_file" && !e.params.g77);
});

// A/A3-over-full and H/H1-first to H/H4-zone: files with bytes the CPS left behind
test("bytes the reader doesn't use can hold anything", async () => {
	const f = simple().contact(1, "TG 91").list(1, "List", [1]).channel(2, "Digital", { ...DIGITAL, 43: 1, 46: 1 }), want = (await open(f)).m;
	for (const [at, n] of [[0, 128], [136, 88], [236, 5276], [5512 + 64 + 1, 63], [6024, 6144], [21392, 8584], [29976, 40], [30048, 2624], [44784, 704], [120428, 52], [126560, 4512],
		[channelAt(3), 56], [contactAt(2) + 1, 23], [listAt(2), 80], [zoneAt(2), 176], [channelAt(1) + 37, 1], [channelAt(1) + 50, 1], [contactAt(1) + 21, 2]]) {
		f.b.fill(0x5A, at, at + n);
	}
	for (const [o, bits] of [[24, 0xFC], [25, 0xF0], [38, 0x13], [51, 0x89], [55, 0xE0]]) f.b[channelAt(1) + o] |= bits;
	const { m } = await open(f), plain = (x) => ({ ...x, base: null, opened: null, iddb: null, channels: x.channels.map((c) => ({ ...c, rec: null })) });
	assert.deepEqual(plain(m), plain(want));
});

test("the other formats are still told by what they hold, whatever the name", async () => {
	const layout = Object.keys(STOCK)[0], stock = new Stock(layout);
	stock.channel(1, { name: "Stock 1", rx: 446000000, tx: 446000000 });
	for (const name of ["x.bin", "x.g77"]) {
		assert.equal((await openFile(name, stock.b)).from, layout);
		const m = empty();
		m.channels.push(newChannel({ number: 1, name: "Ours" }));
		assert.equal((await openFile(name, encode(m).bytes)).kind, "image");
	}
	assert.equal((await openFile("x.yaml", simple().b)).kind, "yaml");
	assert.equal((await openFile("x.csv", new TextEncoder().encode("Name\r\n"))).kind, "csv");
});

pageTest("Open File offers .g77 files, opens one and lists what it left out", async () => {
	const p = await openEditor(), input = p.root.querySelector('input[type="file"]');
	const open = async (b) => {
		p.clear();
		input.files = [{ name: "my.g77", arrayBuffer: async () => b.slice().buffer }];
		await input.fire("change");
	};
	assert.ok(input.attrs.accept.split(",").includes(".g77"));
	await open(simple().channel(1, "One", { ...DIGITAL, 46: 1 }).aprs(1, "APRS1", { 16: 0x69, 61: 0x20 }).contact(1, "Zero", [0, 0, 0, 0]).contact(2, "\u0016").b);
	assert.equal(p.model.channels[0].name, "One");
	assert.match(p.message(), /my\.g77 holds a \.g77 codeplug\. .*1 channels, 1 zones, 1 contacts/);
	for (const text of [/1 APRS configuration's position masking/, /1 APRS path entry with/, /1 contact with an ID that is not a DMR ID/, /The contact of 1 channel\. Check it/, /1 text, such as a name, with characters/]) assert.match(p.dialogText(), text);
	await open(new Uint8Array(100));
	assert.match(p.message(), /my\.g77 is not a \.g77 codeplug the editor can read/);
	assert.equal(p.model.channels[0].name, "One");
});

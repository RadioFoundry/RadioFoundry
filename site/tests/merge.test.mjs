// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Another codeplug merged into the open one: the plan and its application (static/js/codeplug/merge.js), the source
// from a file or an address (mergesource.js), and the dialogs on the whole page (editorpage.mjs).

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

import { decode, encode, empty, newChannel, newContact, validate, followListen } from "../static/js/codeplug/model.js";
import { newSystem, setKind } from "../static/js/codeplug/channelmodes.js";
import { exportQdmr } from "../static/js/codeplug/qdmr.js";
import { KINDS } from "../static/js/codeplug/modes.js";
import { LIMITS } from "../static/js/codeplug/records.js";
import { planMerge, applyMerge, planEmpty, findDuplicates, findUpdates, uniqueName } from "../static/js/codeplug/merge.js";
import { PartReader, joinParts } from "../static/js/codeplug/partstream.js";
import { readSource, readParts, fetchSource, fileUrl, nameFor, MAX_BYTES } from "../static/js/codeplug/mergesource.js";
import { openEditor, pageTest, addSystem, codeplug } from "./editorpage.mjs";

const text = (s) => new TextEncoder().encode(s);
const noteOf = (plan, code) => plan.notes.find((x) => x.code === code)?.n ?? 0;
const dmr = (name, contact, more = {}) => newChannel({ name, mode: "dmr", rxHz: 440100000, txHz: 445100000, contact, ...more });

function model(fn) {
	const m = empty();
	fn(m);
	encode(m);	// numbers
	return m;
}
function merge(mine, theirs, opts) {
	const plan = planMerge(mine, theirs, opts);
	applyMerge(mine, plan);
	return plan;
}
// What the radio would hold: written to an image and read back
const stored = (m) => decode(encode(m));
const errors = (m) => validate(m).filter((p) => p.level === "error");

const mine = () => model((m) => {
	m.general.dmrId = 9990001;
	const tg = newContact({ name: "Local", id: 9 });
	m.contacts.push(tg);
	const c = dmr("Hilltop", tg);
	m.channels.push(c);
	m.zones.push({ name: "Home", channels: [c], slot: null });
});

test("contacts are matched by type and ID, and names in use get a digit", () => {
	const a = mine();
	const b = model((m) => {
		const tg = newContact({ name: "TG 9", id: 9 }), other = newContact({ name: "Local", id: 9, type: "private" });
		m.contacts.push(tg, other);
		const c = dmr("Hilltop", tg, { rxHz: 441000000 }), d = dmr("Second", other, { rxHz: 442000000 });
		m.channels.push(c, d);
		m.zones.push({ name: "Home", channels: [c, d], slot: null });
	});
	const plan = merge(a, b);
	const r = stored(a);
	assert.deepEqual(r.channels.map((c) => [c.name, c.contact.name]), [["Hilltop", "Local"], ["Hilltop 2", "Local"], ["Second", "Local 2"]]);
	assert.deepEqual(r.zones.map((z) => [z.name, z.channels.map((c) => c.name)]), [["Home", ["Hilltop"]], ["Home 2", ["Hilltop 2", "Second"]]]);
	assert.equal(plan.mapped.contacts, 1);
	assert.deepEqual(errors(a), []);
});

test("names are cut to make room for the digit, in bytes", () => {
	assert.equal(uniqueName("ABCDEFGHIJKLMNOP", new Set(["ABCDEFGHIJKLMNOP"])), "ABCDEFGHIJKLMN 2");
	const taken = new Set(["R", ...Array.from({ length: 8 }, (_, i) => `R ${i + 2}`)]);
	assert.equal(uniqueName("R", taken), "R 10");
	assert.equal(uniqueName("中文中文中", new Set(["中文中文中"])), "中文中文 2");
});

test("an exact duplicate is flagged and left out, its zones get mine, and it can be added all the same", () => {
	const make = () => model((m) => {
		const tg = newContact({ name: "Nine", id: 9 });
		m.contacts.push(tg);
		const same = dmr("Their name", tg), ts2 = dmr("Slot 2", tg, { timeslot: 2 }), cc = dmr("Color 2", tg, { colorCode: 2 });
		m.channels.push(same, ts2, cc);
		m.zones.push({ name: "Trip", channels: [ts2, same, cc], slot: null });
	});
	const a = mine(), b = make();
	assert.deepEqual([...findDuplicates(a, b)].map(([x, y]) => [x.name, y.name]), [["Their name", "Hilltop"]]);
	merge(a, b);
	assert.deepEqual(stored(a).zones[1].channels.map((c) => c.name), ["Slot 2", "Hilltop", "Color 2"]);
	const a2 = mine(), b2 = make();
	merge(a2, b2, { include: new Set([b2.channels[0]]) });
	assert.deepEqual(stored(a2).zones[1].channels.map((c) => c.name), ["Slot 2", "Their name", "Color 2"]);
	// merged again: all of it is there
	assert.ok(planEmpty(planMerge(a, make())));
});

test("FM channels are the same by frequencies, tones and bandwidth", () => {
	const fm = (more) => newChannel({ name: "F", rxHz: 146520000, txHz: 146520000, ...more });
	const a = model((m) => m.channels.push(fm({ txTone: "88.5" })));
	const b = model((m) => m.channels.push(fm({ txTone: "88.5" }), fm({ txTone: "100.0" }), fm({ txTone: "88.5", bw: 25 })));
	assert.equal(findDuplicates(a, b).size, 1);
});

test("a contact with a timeslot of its own never moves a call to another slot", () => {
	const a = model((m) => m.contacts.push(newContact({ name: "Mine", id: 91 }), newContact({ name: "On 2", id: 92, timeslot: 2 })));
	const b = model((m) => {
		const x = newContact({ name: "X", id: 91, timeslot: 2 }), y = newContact({ name: "Y", id: 92 });
		m.contacts.push(x, y);
		m.channels.push(dmr("x", x), dmr("y", y, { rxHz: 441000000 }));
	});
	merge(a, b);
	const r = stored(a);
	assert.deepEqual(r.channels.map((c) => [c.contact.name, c.timeslot]), [["Mine", 2], ["Y", 1]]);
});

test("the slot of a talkgroup in an RX group list stays too, and the channel is a duplicate the next time", () => {
	const make = (timeslot) => model((m) => {
		const tg = newContact({ name: "T", id: 91, timeslot });
		m.contacts.push(tg);
		m.rxLists.push({ number: null, name: "L", contacts: [tg] });
		if (timeslot) m.channels.push(dmr("Listed", null, { rxList: m.rxLists[0] }));
	});
	const a = make(0);
	merge(a, make(2));
	assert.equal(stored(a).channels[0].timeslot, 2);
	assert.ok(planEmpty(planMerge(a, make(2))));
});

test("an element without an id is never what a blank reference finds", async () => {
	const { model: m } = await readSource("x.yaml", text("contacts:\n  - dmr: {name: Someone, type: GroupCall, number: 310}\n" +
		"groupLists:\n  - {name: L, contacts: []}\nchannels:\n  - dmr: {id: c, name: C, rxFrequency: 441.1}\n"), []);
	assert.deepEqual([m.contacts.length, m.channels[0].contact, m.channels[0].rxList], [1, null, null]);
	assert.equal(joinParts([{ channels: [{ fm: { id: "", name: "A" } }] }, { channels: [{ fm: { id: "", name: "B" } }] }]).channels.length, 2);
});

test("an air band channel with a TX of its own in the file is a duplicate once it is merged", async () => {
	const read = async () => (await readSource("x.yaml", text("channels:\n  - fm: {id: c, name: Tower, rxFrequency: 118.3, txFrequency: 121.5}\n"), [])).model;
	const a = mine();
	merge(a, await read());
	a.channels.forEach(followListen);	// as the page does after a change
	assert.ok(planEmpty(planMerge(a, await read())));
});

test("a contact without an ID is left out, so the codeplug can still be saved", async () => {
	const blank = "contacts:\n  - dmr: {id: t, name: TG, type: GroupCall, number: }\n  - dtmf: {id: d, name: Tone, number: }\n" +
		"channels:\n  - dmr: {id: c, name: C, rxFrequency: 441.1, contact: t}\n";
	const a = mine(), plan = merge(a, (await readSource("x.yaml", text(blank), [])).model);
	assert.deepEqual([a.contacts.length, a.dtmfContacts.length, a.channels[1].contact, noteOf(plan, "no_contact")], [1, 0, null, 1]);
	assert.deepEqual(errors(a), []);
});

test("a zone that got a digit in an earlier merge isn't added again", () => {
	const make = () => model((m) => {
		const c = newChannel({ name: "Away", rxHz: 147000000, txHz: 147000000 });
		m.channels.push(c);
		m.zones.push({ name: "Home", channels: [c], slot: null });
	});
	const a = mine();
	merge(a, make());
	assert.deepEqual(a.zones.map((z) => z.name), ["Home", "Home 2"]);
	const again = planMerge(a, make());
	assert.ok(planEmpty(again));
	assert.equal(noteOf(again, "zone_same"), 1);
});

test("a file without zones gets one named for it, split when it holds too many channels", () => {
	const a = mine();
	merge(a, model((m) => {
		for (let i = 0; i < 100; i++) m.channels.push(newChannel({ name: `C${i}`, rxHz: 146000000 + i * 5000, txHz: 146000000 }));
	}), { zoneName: "snippet" });
	assert.deepEqual(stored(a).zones.map((z) => [z.name, z.channels.length]), [["Home", 1], ["snippet", 80], ["snippet 2", 20]]);
});

test("a channel the file has in none of its zones is added, and counted", () => {
	const theirs = (zoned) => model((m) => {
		const tg = newContact({ name: "Wide", id: 3100 }), chans = ["In", "Out"].map((name, i) => dmr(name, tg, { rxHz: 441000000 + i * 12500 }));
		m.contacts.push(tg);
		m.channels.push(...chans);
		if (zoned) m.zones.push({ name: "Home", channels: chans.slice(0, zoned), slot: null });
	});
	const a = mine(), plan = merge(a, theirs(1));
	assert.equal(noteOf(plan, "no_zone"), 1);
	assert.deepEqual(stored(a).channels.map((c) => c.name), ["Hilltop", "In", "Out"]);
	// the same for a zone brought up to date
	assert.equal(noteOf(planMerge(mine(), theirs(1), { update: new Set([0]) }), "no_zone"), 1);
	// not for one that isn't added, all in a zone, or a file without zones, which gets one
	assert.equal(noteOf(planMerge(a, theirs(1)), "no_zone"), 0);
	for (const n of [0, 2]) assert.equal(noteOf(planMerge(mine(), theirs(n)), "no_zone"), 0, n);
});

test("the owner's identity stays out: radio settings, IDs, authentication keys, APRS", () => {
	const a = mine();
	const b = model((m) => {
		Object.assign(m.general, { dmrId: 9990777, radioName: "OTHER" });
		m.aprs.push({ number: 1, name: "THEIRS", ssid: 7, lat: 10, lon: 10, path1: "", path2: "", symTable: "/", symCode: ">", comment: "",
			txHz: 0, baud300: false, useFixed: true, qsy: false, silent: false, ambiguity: 0 });
		const s = newSystem(m, 1, "Trunk");
		Object.assign(s, { ownId: 9990777, secret: { key: "00112233445566778899AABBCCDDEEFF", psn: 0 } });
		s.entries.push({ cls: 0, group: 0xFF, flags: 0, control: true, chan: 1, rxHz: 451000000, txHz: 456000000, cc: null });
		s.owned = [Uint8Array.of(1, 1, 0), Uint8Array.of(7, 65, 66)];	// the poll setting, and the data sent with each call
		m.systems.push(s);
		const c = dmr("Own", null, { dmrId: 9990777, aprs: m.aprs[0], rxHz: 443000000 }), t = newChannel({ name: "T" });
		m.channels.push(c, t);
		setKind(m, t, 1);
	});
	const plan = merge(a, b);
	const r = stored(a);
	assert.equal(r.general.dmrId, 9990001);
	assert.deepEqual([r.channels[1].dmrId, r.channels[1].aprs, r.aprs.length], [0, null, 0]);
	assert.deepEqual([r.systems[0].ownId, r.systems[0].secret, r.channels[2].system], [0, null, r.systems[0]]);
	assert.deepEqual(r.systems[0].owned, [null, null]);
	for (const code of ["own_ids", "aprs", "auth_keys", "no_talkgroup"]) assert.equal(noteOf(plan, code), 1, code);
});

// --- Systems ---

const t3 = (m, name, chans, fields = {}) => {
	const s = newSystem(m, 1, name);
	Object.assign(s.fields, { model: 3, net: 1, ...fields });
	for (const [chan, rxHz] of chans) s.entries.push({ cls: 0, group: 0xFF, flags: 0, control: true, chan, rxHz, txHz: rxHz + 5000000, cc: null });
	m.systems.push(s);
	const c = newChannel({ name });
	m.channels.push(c);
	setKind(m, c, 1);
	c.system = s;
	return s;
};

test("a Tier III network that is mine takes the other's sites, and one that only looks the same is added", () => {
	const a = model((m) => t3(m, "Ham", [[5, 440500000]]));
	const plan = merge(a, model((m) => t3(m, "Ham net", [[5, 440500000], [9, 441500000]], { colorCode: 4 })));
	let r = stored(a);
	assert.deepEqual(r.systems.map((s) => [s.name, s.entries.map((e) => [e.chan, e.rxHz, e.cc])]), [["Ham", [[5, 440500000, null], [9, 441500000, 4]]]]);
	assert.equal(plan.duplicates.size, 1);
	// a traffic channel of mine that is a control channel of theirs comes as one, once
	const b = model((m) => t3(m, "Ham", [[5, 440500000], [6, 440600000]]));
	b.systems[0].entries[1].control = false;
	const both = () => model((m) => t3(m, "Ham", [[5, 440500000], [6, 440600000]]));
	merge(b, both());
	assert.deepEqual(b.systems[0].entries.map((e) => [e.chan, e.control]), [[5, true], [6, false], [6, true]]);
	assert.ok(planEmpty(planMerge(b, both())));
	// the same channel number on other frequencies: another network
	merge(a, model((m) => t3(m, "Ham", [[5, 449000000]])));
	r = stored(a);
	assert.deepEqual(r.systems.map((s) => s.name), ["Ham", "Ham 2"]);
	assert.equal(r.channels.at(-1).system, r.systems[1]);
});

test("a P25 system is mine by WACN and system ID; its other sites are numbered on", () => {
	const site = (s, group, n, hz) => s.entries.push({ cls: 1, group, control: false, flags: 0, rfss: 1, site: n },
		{ cls: 0, group, control: true, flags: 0, iden: 0, chanNo: 0, rxHz: hz, txHz: 0 });
	const make = (groups) => model((m) => {
		const s = newSystem(m, 3, "State");
		Object.assign(s.fields, { wacn: 0xA4321, sysid: 0x2A1 });
		for (const g of groups) site(s, ...g);
		m.systems.push(s);
	});
	const a = make([[0, 1, 851000000]]);
	const plan = merge(a, make([[0, 2, 852000000], [1, 1, 851500000]]));
	const r = stored(a);
	assert.equal(r.systems.length, 1);
	assert.equal(plan.mapped.systems, 1);
	const e = r.systems[0].entries;
	assert.deepEqual(e.filter((x) => x.cls === 1).map((x) => [x.group, x.site]), [[0, 1], [1, 2]]);
	assert.deepEqual(e.filter((x) => x.cls === 0).map((x) => [x.group, x.rxHz]), [[0, 851000000], [1, 852000000], [0, 851500000]]);
	assert.deepEqual(errors(a), []);
	// a frequency used again at another site doesn't make them one site
	const reuse = make([[0, 1, 851000000]]);
	merge(reuse, make([[0, 7, 851000000]]));
	assert.deepEqual(reuse.systems[0].entries.map((x) => [x.cls, x.group]), [[1, 0], [0, 0], [1, 1], [0, 1]]);
	// two of theirs that are one of mine: each site gets a number of its own
	const twice = make([[0, 1, 851000000]]), two = make([[0, 2, 852000000]]);
	two.systems.push(...make([[0, 3, 853000000]]).systems);
	merge(twice, two);
	assert.deepEqual(twice.systems[0].entries.filter((x) => x.cls === 1).map((x) => [x.group, x.site]), [[0, 1], [1, 2], [2, 3]]);
	assert.deepEqual(errors(twice), []);
	// both take any system: nothing says they are one
	const any = () => model((m) => addSystem(m, "Any", { wacn: null, sysid: null }));
	const other = model((m) => addSystem(m, "Any", { wacn: null, sysid: null, hz: 453000000 }));
	const x = any();
	merge(x, any());
	assert.equal(x.systems.length, 1);
	merge(x, other);
	assert.equal(x.systems.length, 2);
});

test("a system of keys is mine only with the same keys", () => {
	const make = (key) => model((m) => {
		const s = newSystem(m, 5, "Keys");
		s.trafficKeys.push({ id: 1, key: key.repeat(32), flags: 0 });
		m.systems.push(s);
		const c = dmr("Enc", null);
		m.channels.push(c);
		setKind(m, c, 5);
		Object.assign(c, { system: s, params: { id: 1 } });
	});
	const a = make("AA");
	assert.equal(findDuplicates(a, make("AA")).size, 1);
	assert.equal(findDuplicates(a, make("BB")).size, 0);
	merge(a, make("BB"));
	const r = stored(a);
	assert.deepEqual(r.systems.map((s) => [s.name, s.trafficKeys[0].key.slice(0, 2)]), [["Keys", "AA"], ["Keys 2", "BB"]]);
	assert.equal(r.channels[1].system, r.systems[1]);
});

// --- Modes ---

test("every mode in the registry merges with its settings, in the image and as YAML", async () => {
	for (const row of KINDS) {
		const b = model((m) => {
			const c = newChannel({ name: `${row.short} ch`, rxHz: 442000000, txHz: 447000000 });
			if (row.module.systemType) m.systems.push(newSystem(m, row.module.systemType, "Sys"));
			m.channels.push(c);
			setKind(m, c, row.id);
			c.system = m.systems[0] ?? null;
			// a P25 system is the same as another only when both say which they are
			if (row.module.systemType === 3) Object.assign(m.systems[0].fields, { wacn: 0xA4321, sysid: 0x2A1 });
		});
		for (const [name, bytes] of [["x.bin", encode(b).bytes], ["x.yaml", text(exportQdmr(b).text)]]) {
			const a = mine(), { model: theirs } = await readSource(name, bytes, []);
			merge(a, theirs);
			const c = stored(a).channels[1];
			assert.deepEqual([c.kind, c.params, c.tagTx], [row.id, b.channels[0].params, b.channels[0].tagTx], `${row.short} ${name}`);
			assert.equal(c.system?.name, b.systems[0]?.name);
			assert.equal(findDuplicates(a, theirs).size, 1, `${row.short} ${name}`);
		}
	}
});

test("a mode the editor doesn't know keeps its bytes at the channel's new number", () => {
	const b = model((m) => m.channels.push(newChannel({ name: "Future", rxHz: 442000000, txHz: 442000000 })));
	const tag = Uint8Array.of(77, 0xFF, 0, 0, 0x01, 1, 2, 3);
	Object.assign(b.channels[0], { kind: 77, system: null, tagTx: true, baseOwn: false, fallback: null, params: null, tagRaw: tag, mode: "dmr", rxOnly: true });
	const a = mine();
	merge(a, b);
	const c = stored(a).channels[1];
	assert.deepEqual([c.name, c.kind, [...c.tagRaw.slice(5)]], ["Future", 77, [1, 2, 3]]);
});

// --- Limits and gaps ---

test("what doesn't fit is left out and counted, used contacts first", () => {
	const a = model((m) => {
		for (let i = 0; i < LIMITS.channels - 1; i++) m.channels.push(newChannel({ name: `M${i}`, rxHz: 146000000 + i * 2500, txHz: 146000000 }));
		for (let i = 0; i < LIMITS.contacts - 1; i++) m.contacts.push(newContact({ name: `K${i}`, id: 1000 + i }));
	});
	const plan = merge(a, model((m) => {
		m.contacts.push(newContact({ name: "Unused", id: 5 }), newContact({ name: "Used", id: 6 }));
		m.channels.push(dmr("One", m.contacts[1]), dmr("Two", m.contacts[1], { rxHz: 441000000 }));
	}));
	assert.deepEqual([noteOf(plan, "channels_full"), noteOf(plan, "contacts_full")], [1, 1]);
	assert.equal(stored(a).channels.at(-1).contact.name, "Used");
	assert.deepEqual(errors(a), []);
});

test("systems that need more room than the settings area has are told before the merge", () => {
	const make = (wacn) => model((m) => {
		const s = newSystem(m, 3, `S${wacn}`);
		Object.assign(s.fields, { wacn, sysid: 1 });
		for (let i = 0; i < 120; i++) s.entries.push({ cls: 0, group: 0, control: true, flags: 0, iden: 0, chanNo: i, rxHz: 851000000 + i * 12500, txHz: 0 });
		m.systems.push(s);
	});
	const a = make(1);
	assert.equal(noteOf(planMerge(a, mine()), "area_full"), 0);
	const plan = merge(a, make(2)), [e] = errors(a);
	assert.equal(e.code, "settings_area_full");
	assert.equal(noteOf(plan, "area_full"), e.params.used - e.params.max);
});

test("references to records the file lacks are dropped and counted", () => {
	const b = model((m) => m.channels.push(dmr("Lost", null)));
	Object.assign(b.channels[0], { contact: 77, rxList: 12, aprs: null });
	b.channels.push(Object.assign(dmr("No sys", null), { kind: 1, system: 9, params: {}, tagTx: true }));
	b.zones.push({ name: "Z", channels: [b.channels[0], 900], slot: null }, { name: "None", channels: [901], slot: null });
	const a = mine(), plan = merge(a, b);
	const r = stored(a);
	assert.deepEqual([r.channels.length, r.channels[1].contact, r.channels[1].rxList, r.zones.length], [2, null, null, 2]);
	for (const code of ["no_contact", "no_system", "zone_empty"]) assert.equal(noteOf(plan, code), 1, code);
});

test("planning changes neither codeplug", () => {
	const a = mine(), b = model((m) => t3(m, "Ham", [[5, 440500000]]));
	const before = [encode(a).bytes, encode(b).bytes].map((x) => Buffer.from(x).toString("base64"));
	planMerge(a, b);
	assert.ok([encode(a).bytes, encode(b).bytes].every((x, i) => Buffer.from(x).toString("base64") === before[i]));
});

// --- Sources ---

const FREQS = "channels:\n  - fm: {id: ch1, name: Simplex, rxFrequency: 146.52 MHz}\nzones:\n  - {id: z1, name: Trip, A: [ch1]}\n";

test("parts of a codeplug will do: no IDs, blank ones, placeholders, or systems alone", async () => {
	const ids = ["", 'radioIDs:\n  - dmr: {id: id1, name: "", number: }\n', "radioIDs:\n  - dmr: {id: id1, name: N0CALL, number: 0}\n"];
	for (const head of ids) {
		const a = mine();
		merge(a, (await readSource("s.yaml", text(head + FREQS), [])).model);
		assert.deepEqual([a.general.dmrId, a.channels[1].name, a.zones[1].name], [9990001, "Simplex", "Trip"]);
	}
	const sys = "radioFoundry:\n  systems:\n    - {id: sys1, type: T3, name: Ham, settings: {net: 1}, entries: [{cls: 0, control: true, chan: 5, rxHz: 440.5 MHz, txHz: 445.5 MHz}]}\n";
	const a = mine();
	merge(a, (await readSource("s.yaml", text(sys), [])).model);
	assert.deepEqual(stored(a).systems.map((s) => [s.name, s.ownId, s.entries[0].rxHz]), [["Ham", 0, 440500000]]);
	await assert.rejects(readSource("s.yaml", text("foo: 1\n"), []), { code: "not_qdmr" });
	await assert.rejects(readSource("s.csv", text("Number,Name\n1,A\n"), []), { code: "csv" });
});

test("addresses: pages that show a file become the file, names come from the address or the bytes", () => {
	assert.equal(fileUrl("https://github.com/o/r/blob/main/d/x.yaml").href, "https://raw.githubusercontent.com/o/r/main/d/x.yaml");
	assert.equal(fileUrl("https://gist.github.com/o/abc").href, "https://gist.githubusercontent.com/o/abc/raw");
	assert.equal(fileUrl("https://gitlab.com/o/r/-/blob/main/x.bin").href, "https://gitlab.com/o/r/-/raw/main/x.bin");
	for (const bad of ["", "x.yaml", "file:///etc/x", "javascript:1"]) assert.throws(() => fileUrl(bad), { code: "bad_url" });
	assert.equal(nameFor(new URL("https://e.org/a%20b.yml?x=1"), text("x")), "a b.yml");
	assert.equal(nameFor(new URL("https://e.org/snippet"), text(FREQS)), "snippet.yaml");
	assert.equal(nameFor(new URL("https://e.org/"), Uint8Array.of(1, 0, 2)), "e.org.bin");
});

test("an address is fetched without credentials, and every failure has its own answer", async () => {
	let asked = null;
	const ok = await fetchSource("https://e.org/s.yaml", { fetchImpl: async (u, o) => { asked = o; return new Response(FREQS); } });
	assert.deepEqual([ok.name, new TextDecoder().decode(ok.bytes)], ["s.yaml", FREQS]);
	assert.deepEqual([asked.credentials, asked.referrerPolicy], ["omit", "no-referrer"]);
	const cases = [
		["http", async () => new Response("", { status: 404 })], ["empty", async () => new Response("")],
		["web_page", async () => new Response("<!DOCTYPE html><html>")], ["fetch", async () => { throw new TypeError("Failed to fetch"); }],
		["too_big", async () => new Response("x", { headers: { "content-length": String(MAX_BYTES + 1) } })],
	];
	for (const [code, fetchImpl] of cases) await assert.rejects(fetchSource("https://e.org/s", { fetchImpl }), { code });
	await assert.rejects(fetchSource("http://e.org/s", { secure: true }), { code: "not_https" });
});

test("every note and error the merge can give has its text", () => {
	const en = JSON.parse(readFileSync(new URL("../i18n/en.json", import.meta.url), "utf8"));
	const src = ["merge.js", "mergesource.js"].map((f) => readFileSync(new URL(`../static/js/codeplug/${f}`, import.meta.url), "utf8"));
	for (const [, c] of src[0].matchAll(/note\("(\w+)"/g)) assert.ok(en[`editor.merge.note.${c}`], c);
	for (const c of ["cut", "bad_parts"]) assert.ok(en[`editor.merge.note.${c}`], c);
	for (const [, c] of src[1].matchAll(/SourceError\("(\w+)"/g)) assert.ok(en[`editor.merge.err.${c}`], c);
});

// --- In parts ---

const PARTS = ["---\nchannels:\n  - fm: {id: ch1, name: Á, rxFrequency: 146.52 MHz}\n", '{"channels": [{"fm": {"id": "ch2", "name": "B", "rxFrequency": 146.55}}]}\n',
	"---\nchannels:\n  - fm: {id: ch1, name: Á new, rxFrequency: 146.58 MHz}\nzones:\n  - {id: z1, name: Net, A: [ch1, ch2]}\n...\n"];

test("parts in any pieces make one codeplug: ids hold across them, and one sent again replaces the first", () => {
	const all = text(PARTS[1] + PARTS[0] + PARTS[2]);
	for (const step of [1, 7, all.length]) {
		const r = new PartReader();
		for (let i = 0; i < all.length; i += step) r.push(all.subarray(i, i + step));
		r.end();
		assert.deepEqual([r.parts.length, r.bad], [3, 0]);
		const { model: m } = readParts("net", r);
		assert.deepEqual(m.zones[0].channels.map((c) => [c.name, c.rxHz]), [["Á new", 146580000], ["B", 146550000]]);
	}
	assert.deepEqual(joinParts([{ a: { x: 1 }, l: [1] }, { a: { y: 2 }, l: [2] }]), { a: { x: 1, y: 2 }, l: [1, 2] });
	assert.throws(() => readParts("x", { parts: [] }), { code: "no_parts" });
	// a blank takes nothing away
	assert.deepEqual(joinParts([{ channels: [1], zones: null }, { channels: null, zones: [2] }]), { channels: [1], zones: [2] });
});

test("a part that can't be read is skipped, and the others are used", async () => {
	const r = new PartReader();
	r.push(text(`${PARTS[1]}{"channels": [{"fm"\n${PARTS[1]}${PARTS[1]}`));
	r.end();
	assert.deepEqual([r.parts.length, r.bad], [3, 1]);
	const directive = new PartReader();
	directive.push(text(`%YAML 1.2\n---\n${FREQS}`));
	directive.end();
	assert.deepEqual([directive.parts.length, directive.bad], [1, 0]);
	// one readable part, and more than one document: never opened as one file
	for (const [rest, bad] of [["---\nzones: [\n", 1], ["---\n", 0]]) {
		const f = await fetchSource("https://e.org/s.yaml", { fetchImpl: async () => new Response(`---\n${FREQS}${rest}`) });
		assert.deepEqual([f.parts.length, f.bad, readParts(f.name, f).model.channels.length], [1, bad, 1]);
	}
});

// A response that sends these chunks, then ends, breaks or stays open
const streamed = (chunks, { type = "application/yaml", then = "end" } = {}) => async (_, { signal }) => {
	signal.throwIfAborted();
	const body = new ReadableStream({ start(c) {
		for (const x of chunks) c.enqueue(text(x));
		if (then === "end") c.close();
		if (then === "break") setTimeout(() => c.error(new TypeError("network error")), 5);
		signal.addEventListener("abort", () => { try { c.error(signal.reason); } catch { /* closed */ } });
	} });
	return new Response(body, { headers: { "content-type": type } });
};

test("an endpoint that streams: events, one that never ends, and one that breaks", async () => {
	const events = ["event: part\ndata: channels:\ndata:   - fm: {id: a, name: A, rxFrequency: 146.52}\n\n", ": still here\n\n", 'data: {"zones": [{"id": "z", "name": "Z", "A": ["a"]}]}\n\n'];
	const e = await fetchSource("https://e.org/api", { fetchImpl: streamed(events, { type: "text/event-stream" }) });
	assert.deepEqual(readParts(e.name, e).model.zones.map((z) => [z.name, z.channels.length]), [["Z", 1]]);

	const stop = new AbortController(), seen = [];
	const s = await fetchSource("https://e.org/api", { fetchImpl: streamed([PARTS[1], "---\nchannels:\n  - fm: {id: ha"], { then: "open" }), stop: stop.signal,
		progress: (p) => { seen.push(p.parts); if (seen.length === 2) stop.abort(); } });
	assert.deepEqual([s.parts.length, s.cut], [1, false]);
	const b = await fetchSource("https://e.org/api", { fetchImpl: streamed([PARTS[1]], { then: "break" }) });
	assert.deepEqual([b.parts.length, b.cut, readParts("x", b).own], [1, true, [{ code: "cut", n: 1 }]]);

	const gone = new AbortController();
	gone.abort();
	await assert.rejects(fetchSource("https://e.org/api", { fetchImpl: streamed([PARTS[1]], { then: "open" }), signal: gone.signal }), { code: "cancelled" });
});

// --- Sharing ---

test("a codeplug saved to share holds nothing of its owner's, and merges", async () => {
	const m = model((x) => {
		Object.assign(x.general, { dmrId: 9990777, radioName: "Q0TST", bootLine1: "MY RADIO" });
		const tg = newContact({ name: "Club", id: 91 });
		x.contacts.push(tg);
		const s = addSystem(x, "Site");
		Object.assign(s, { ownId: 9990776 });
		const c = dmr("Rpt", tg, { dmrId: 9990775 });
		x.channels.push(c);
		x.zones.push({ name: "Club", channels: [c], slot: null });
		for (const k of KINDS) if (k.module.settings?.fields[0].key === "callsign") x.modeSettings[k.id] = { callsign: "Q0TST" };
	});
	const { text: out } = exportQdmr(m, { share: true });
	assert.doesNotMatch(out, /999077|Q0TST|MY RADIO|positioning/);
	assert.match(exportQdmr(m).text, /9990777/);
	const a = mine();
	merge(a, (await readSource("club.yaml", text(out), [])).model);
	assert.deepEqual([a.zones[1].name, a.zones[1].channels[0].contact.id, a.systems[0].name], ["Club", 91, "Site"]);
});

test("the example file merges with its zone", async () => {
	const file = readFileSync(new URL("data/merge-example.yaml", import.meta.url));
	const a = mine();
	merge(a, (await readSource("merge-example.yaml", new Uint8Array(file), [])).model);
	assert.deepEqual([a.zones.at(-1).name, a.zones.at(-1).channels.length], ["XYZ-MTN-RPTR", 3]);
});

// --- A zone brought up to date ---

const rptr = (fn = () => {}) => model((m) => {
	const tg = newContact({ name: "State", id: 3113 }), loc = newContact({ name: "Loc", id: 9 });
	m.contacts.push(tg, loc);
	const a = dmr("TS1", tg), b = dmr("TS2", loc, { timeslot: 2 }), f = newChannel({ name: "FM", rxHz: 146940000, txHz: 146340000, txTone: "88.5" });
	m.channels.push(a, b, f);
	m.zones.push({ name: "Rptr", channels: [a, b, f], slot: null });
	fn(m, a, b, f);
});
const all = (a, b) => new Set(findUpdates(a, b).map((u) => u.index));

test("an updated zone takes the repeater's data, and my own choices stay", () => {
	const a = rptr((m, x) => {
		Object.assign(x, { power: 3, zoneSkip: true, dmrId: 9990002, tot: 15 });
		m.zones.push({ name: "Other", channels: [newChannel({ name: "TS1", rxHz: 145000000, txHz: 145000000 })], slot: null });
		m.channels.push(m.zones[1].channels[0]);
	});
	const b = rptr((m, x, y, f) => {
		Object.assign(x, { colorCode: 3, dmrId: 9990009, power: 1 });
		Object.assign(f, { rxHz: 146950000, txHz: 146350000, txTone: "100.0" });
		const n = dmr("New", m.contacts[0], { rxHz: 442000000, txHz: 447000000 });
		m.channels.push(n);
		m.zones[0].channels.push(n);
	});
	const p = merge(a, b, { update: all(a, b) }), r = stored(a), [x, y, f, n] = r.zones[0].channels;
	assert.deepEqual(r.zones.map((z) => [z.name, z.channels.map((c) => c.name)]), [["Rptr", ["TS1", "TS2", "FM", "New"]], ["Other", ["TS1"]]]);
	assert.deepEqual([x.colorCode, x.power, x.zoneSkip, x.dmrId, x.tot, x.contact.id], [3, 3, true, 9990002, 15, 3113]);
	assert.deepEqual([f.rxHz, f.txHz, f.txTone, y.timeslot, n.rxHz], [146950000, 146350000, "100.0", 2, 442000000]);
	assert.equal(r.zones[1].channels[0].rxHz, 145000000);
	assert.deepEqual(p.updates[0].channels[0].changes, [{ field: "colorCode", from: 1, to: 3 }]);
	assert.equal(r.channels.length, 5);
	assert.deepEqual(findUpdates(a, b), []);	// again: nothing left to do
	assert.deepEqual(errors(a), []);
});

test("without the choice nothing of mine changes, and a zone that a merge named with a digit is found", () => {
	const a = rptr(), b = rptr((m, x) => (x.colorCode = 3));
	assert.equal(findUpdates(a, b).length, 1);
	merge(a, b);
	assert.deepEqual(a.zones.map((z) => z.name), ["Rptr", "Rptr 2"]);
	assert.equal(a.zones[0].channels[0].colorCode, 1);
	const own = model((m) => {
		const c = newChannel({ name: "Mine", rxHz: 145500000 });
		m.channels.push(c);
		m.zones.push({ name: "Rptr", channels: [c], slot: null });
	});
	merge(own, rptr());
	const [u] = findUpdates(own, b);
	assert.equal(u.zone.name, "Rptr 2");
	const lone = model((m) => m.zones.push({ name: "Rptr 2", channels: [m.channels[m.channels.push(newChannel({ name: "X" })) - 1]], slot: null }));
	assert.deepEqual(findUpdates(lone, b), []);
});

test("a new channel with an updated one's old values is added, not taken for it", () => {
	const a = rptr(), b = rptr((m, x) => {
		const old = { ...x, number: null, name: "Old" };
		x.colorCode = 3;
		m.channels.push(old);
		m.zones[0].channels.push(old);
	});
	merge(a, b, { update: all(a, b) });
	assert.deepEqual(a.zones[0].channels.map((c) => [c.name, c.colorCode]), [["TS1", 3], ["TS2", 1], ["FM", 1], ["Old", 1]]);
});

test("channels the file no longer has are kept unless dropped, and only leave the zone when another holds them", () => {
	const make = () => rptr((m, x, y) => m.zones.push({ name: "Fav", channels: [y], slot: null }));
	const b = rptr((m, x, y, f) => {
		m.channels = [x];
		m.zones[0].channels = [x];
	});
	let a = make();
	assert.deepEqual(findUpdates(a, b)[0].gone.map((c) => c.name), ["TS2", "FM"]);
	assert.ok(planEmpty(planMerge(a, b, { update: all(a, b), unused: false })));
	merge(a, b, { update: all(a, b), drop: new Map([[0, new Set(a.zones[0].channels.slice(1))]]) });
	a = stored(a);
	assert.deepEqual(a.zones.map((z) => z.channels.map((c) => c.name)), [["TS1"], ["TS2"]]);
	assert.deepEqual(a.channels.map((c) => c.name), ["TS1", "TS2"]);
});

test("a channel only renamed in the file is mine still; one without a talkgroup leaves mine", () => {
	const a = rptr(), b = rptr((m, x, y) => {
		x.name = "Renamed";
		y.contact = null;
		y.colorCode = 5;
	});
	const p = merge(a, b, { update: all(a, b) });
	assert.deepEqual([p.add.channels.length, p.updates[0].gone.length], [0, 0]);
	assert.deepEqual([a.channels[1].colorCode, a.channels[1].contact.id], [5, 9]);
});

test("receive only and encryption stay, whatever the file says", () => {
	const aes = (m, c) => {
		const s = newSystem(m, 5, "Keys");
		s.trafficKeys.push({ id: 7, key: "11".repeat(32) });
		m.systems.push(s);
		setKind(m, c, 5);
		Object.assign(c, { system: s, params: { id: 7 } });
	};
	const a = rptr((m, x, y, f) => {
		f.rxOnly = true;
		aes(m, x);
	});
	const b = rptr((m, x, y, f) => {
		x.colorCode = 4;
		f.txTone = "100.0";
	});
	merge(a, b, { update: all(a, b) });
	const [x, , f] = stored(a).zones[0].channels;
	assert.deepEqual([x.kind, x.params.id, x.system.name, x.colorCode, x.tagTx], [5, 7, "Keys", 4, true]);
	assert.deepEqual([f.rxOnly, f.txTone], [true, "100.0"]);

	const c = rptr((m, x2) => Object.assign(x2, { mode: "fm", rxHz: 146000000, txHz: 146000000 }));
	const p = merge(a, c, { update: all(a, c) });
	assert.equal(noteOf(p, "update_encrypted"), 1);
	assert.equal(a.zones[0].channels[0].kind, 5);

	const d = rptr((m, x2) => (x2.rxOnly = true));
	merge(a, d, { update: all(a, d) });
	assert.equal(stored(a).zones[0].channels[0].tagTx, false);
});

test("a channel changes to every mode in the registry and back", () => {
	for (const k of KINDS) {
		const b = rptr((m, x) => {
			if (k.module.systemType) {
				const s = newSystem(m, k.module.systemType, "S");
				if (k.module.ownFreqs === false) s.entries.push({ cls: 0, group: 0, control: true, chan: 1, rxHz: 441200000, txHz: 446200000, cc: null, iden: 0, chanNo: 0, flags: 0 });
				m.systems.push(s);
			}
			setKind(m, x, k.id);
			if (k.module.systemType === 3) Object.assign(m.systems[0].fields, { wacn: 0xA4321, sysid: 0x2A1 });
			if (k.module.systemType) x.system = m.systems[0];
		});
		const a = rptr();
		const p = merge(a, b, { update: all(a, b) });
		const x = stored(a).zones[0].channels[0];
		assert.deepEqual([x.name, x.kind, x.kind && !!x.system], ["TS1", k.id, !!k.module.systemType], k.short);
		assert.equal(p.updates[0].channels[0].changes[0].field, "mode");
		merge(a, rptr(), { update: all(a, rptr()) });
		const y = stored(a).zones[0].channels[0];
		assert.deepEqual([y.kind, y.mode, y.rxHz, y.contact.id], [0, "dmr", 440100000, 3113], k.short);
	}
});

test("a channel dropped from one updated zone stays in the other", () => {
	const a = rptr((m, x, y) => m.zones.push({ name: "Second", channels: [x, y], slot: null }));
	const b = rptr((m, x) => {
		m.channels = [x];
		m.zones[0].channels = [x];
		m.zones.push({ name: "Second", channels: [x], slot: null });
	});
	merge(a, b, { update: all(a, b), drop: new Map([[0, new Set([a.channels[1]])]]) });
	assert.deepEqual(stored(a).zones.map((z) => z.channels.map((c) => c.name)), [["TS1", "FM"], ["TS1", "TS2"]]);
});

test("a trunked channel the file has as DMR transmits as it did, and never where its system only listened", () => {
	for (const tx of [true, false]) {
		const a = rptr((m, x) => {
			const s = newSystem(m, 1, "Net");
			s.tx = tx;
			s.entries.push({ cls: 0, group: 0xFF, flags: 0, control: true, chan: 1, rxHz: 451000000, txHz: 456000000, cc: null });
			m.systems.push(s);
			setKind(m, x, 1);
			assert.equal(x.tagTx, true);
		});
		merge(a, rptr(), { update: all(a, rptr()) });
		const x = stored(a).zones[0].channels[0];
		assert.deepEqual([x.kind, x.txHz, x.rxOnly], [0, 445100000, !tx]);
	}
});

test("an encrypted channel the file only listens on stops transmitting", () => {
	const make = (tagTx) => rptr((m, x) => {
		const s = newSystem(m, 5, "Keys");
		s.trafficKeys.push({ id: 7, key: "11".repeat(32) });
		m.systems.push(s);
		setKind(m, x, 5);
		Object.assign(x, { system: s, params: { id: 7 }, tagTx });
	});
	const a = make(true);
	merge(a, make(false), { update: all(a, make(false)) });
	assert.equal(stored(a).zones[0].channels[0].tagTx, false);
});

test("a scrambled channel is shown as one, and not taken without the system that holds its key", () => {
	const make = (params, seed = 5) => rptr((m, x) => {
		const s = newSystem(m, 4, "Keys");
		s.trafficKeys.push({ id: 3, seed, flags: 0 });
		m.systems.push(s);
		setKind(m, x, 4);
		Object.assign(x, { system: s, params: { ...x.params, ...params } });
	});
	const a = make({}), b = make({ txKeyId: 3 });
	assert.deepEqual(findUpdates(a, b)[0].channels[0].changes, [{ field: "param", param: "txKeyId", from: undefined, to: 3 }]);
	const lost = make({ txKeyId: 3 });
	lost.channels[0].system = 9;	// a system the file doesn't have
	const p = merge(a, lost, { update: new Set([0]) });
	assert.equal(noteOf(p, "update_mode"), 1);
	assert.equal(a.channels[0].params.txKeyId, undefined);
});

test("a channel that calls the same talkgroup on the same timeslot has no change", () => {
	const make = (timeslot, contact, listed) => model((m) => {
		const tg = newContact({ name: "T", id: 91, timeslot }), other = newContact({ name: "O", id: 92 });
		m.contacts.push(tg, other);
		m.rxLists.push({ number: null, name: "L", contacts: [tg, other] });
		m.channels.push(dmr("C", contact ? tg : null, { timeslot: 2, rxList: listed ? m.rxLists[0] : null }));
		m.zones.push({ name: "Z", channels: [m.channels[0]], slot: null });
	});
	assert.deepEqual(findUpdates(make(2, true, true), make(0, true, true)), []);
	assert.deepEqual(findUpdates(make(0, false, true), make(0, true, true)), []);
	assert.deepEqual(findUpdates(make(0, true, true), make(0, false, true)), []);
});

test("a renamed channel is found in its own zone when another zone has one just like it", () => {
	const a = model((m) => {
		const f = dmr("Fav", null), c = dmr("TS1", null);
		m.channels.push(f, c);
		m.zones.push({ name: "Fav", channels: [f], slot: null }, { name: "Rptr", channels: [c], slot: null });
	});
	const b = model((m) => {
		m.channels.push(dmr("Renamed", null));
		m.zones.push({ name: "Rptr", channels: [m.channels[0]], slot: null });
	});
	assert.deepEqual(findUpdates(a, b), []);
});

test("each updated zone's own copy of a channel gets the change", () => {
	const make = (copies, colorCode) => model((m) => {
		const c = dmr("TS1", null, { colorCode }), d = copies ? dmr("TS1", null, { colorCode }) : c;
		m.channels.push(...new Set([c, d]));
		m.zones.push({ name: "A", channels: [c], slot: null }, { name: "B", channels: [d], slot: null });
	});
	const a = make(true, 1), b = make(false, 3);
	merge(a, b, { update: all(a, b) });
	assert.deepEqual(stored(a).zones.map((z) => z.channels.map((c) => c.colorCode)), [[3], [3]]);
	assert.equal(a.channels.length, 2);
});

test("names a merge gave a digit don't pair the wrong channels or zones", () => {
	const make = (cc = 2) => model((m) => {
		const c = dmr("Net", null, { rxHz: 441000000 }), d = dmr("Net 2", null, { rxHz: 442000000, colorCode: cc });
		m.channels.push(c, d);
		m.zones.push({ name: "Rptr", channels: [c, d], slot: null });
	});
	const a = model((m) => m.channels.push(newChannel({ name: "Net" })));
	merge(a, make());
	assert.deepEqual(a.zones[0].channels.map((c) => c.name), ["Net 2", "Net 2 2"]);
	const [u] = findUpdates(a, make(5));
	assert.deepEqual([u.channels.map((x) => x.channel.name), u.added.length, u.gone.length], [["Net 2 2"], 0, 0]);
	assert.deepEqual(findUpdates(a, make()), []);

	const two = rptr((m) => {
		m.zones.push({ name: "Rptr 2", channels: m.zones[0].channels.slice(), slot: null });
	});
	const mineOnly = rptr((m) => (m.zones[0].name = "Rptr 2"));
	two.channels[0].colorCode = 3;
	assert.deepEqual(findUpdates(mineOnly, two).map((x) => [x.index, x.zone.name]), [[1, "Rptr 2"]]);
});

test("a zone's reference to a channel that isn't stored is not one to remove", () => {
	const a = rptr();
	a.zones[0].channels.push(900);
	assert.deepEqual(findUpdates(a, rptr()), []);
});

test("channels dropped from a full codeplug make room for the file's new ones", () => {
	const a = model((m) => {
		for (let i = 0; i < LIMITS.channels; i++) m.channels.push(newChannel({ name: `M${i}`, rxHz: 146000000 + i * 2500, txHz: 146000000 }));
		m.zones.push({ name: "Z", channels: m.channels.slice(0, 2), slot: null });
	});
	const b = model((m) => {
		m.channels.push(newChannel({ name: "New A", rxHz: 440000000 }), newChannel({ name: "New B", rxHz: 441000000 }));
		m.zones.push({ name: "Z", channels: m.channels.slice(), slot: null });
	});
	const p = merge(a, b, { update: all(a, b), drop: new Map([[0, new Set(a.zones[0].channels)]]) }), r = stored(a);
	assert.equal(noteOf(p, "channels_full"), 0);
	assert.deepEqual([r.channels.length, r.zones[0].channels.map((c) => c.name)], [LIMITS.channels, ["New A", "New B"]]);
	assert.deepEqual(errors(a), []);
});

test("a corrected timeslot reaches a channel whose contact has one of its own", () => {
	const make = (contact, timeslot) => model((m) => {
		const tg = newContact({ name: "State", id: 3113, timeslot: 1 });
		if (contact) m.contacts.push(tg);
		m.channels.push(dmr("C", contact ? tg : null, { timeslot }));
		m.zones.push({ name: "Z", channels: [m.channels[0]], slot: null });
	});
	const a = make(true, 1), b = make(false, 2);
	merge(a, b, { update: all(a, b) });
	const [c] = stored(a).channels;
	assert.deepEqual([c.timeslot, c.contact.id, c.contact.timeslot], [2, 3113, 2]);
	assert.equal(a.contacts[0].timeslot, 1);
	assert.deepEqual(findUpdates(a, b), []);
});

test("a channel moved to another system says that my ID and key stay behind", () => {
	const make = (rxHz, own) => model((m) => {
		const s = t3(m, "Ham", [[5, rxHz]]);
		if (own) Object.assign(s, { ownId: 9990001, secret: { key: "00112233445566778899AABBCCDDEEFF", psn: 0 } });
		m.zones.push({ name: "Z", channels: [m.channels[0]], slot: null });
	});
	for (const own of [true, false]) {
		const a = make(440500000, own), b = make(441500000, false), p = merge(a, b, { update: all(a, b) });
		assert.equal(a.channels[0].system.name, "Ham 2");
		assert.equal(noteOf(p, "update_system"), own ? 1 : 0);
	}
});

test("a mode taken over brings its flags", () => {
	const make = (trunked) => model((m) => {
		t3(m, "Ham", [[5, 440500000]]);
		if (trunked) m.channels[0].noFallback = true;
		else setKind(m, m.channels[0], 0);
		m.zones.push({ name: "Z", channels: [m.channels[0]], slot: null });
	});
	const a = make(false), b = make(true);
	merge(a, b, { update: all(a, b) });
	assert.deepEqual([stored(a).channels[0].kind, stored(a).channels[0].noFallback], [1, true]);
});

test("a file without zones updates the zone made from its name", async () => {
	const file = (mhz) => text(`channels:\n  - fm: {id: a, name: One, rxFrequency: ${mhz} MHz}\n`);
	const a = empty(), read = async (mhz) => {
		const s = await readSource("club.yaml", file(mhz), []);
		return [s.model, { zoneName: s.zone }];
	};
	merge(a, ...(await read(146.52)));
	const [b, opt] = await read(146.55);
	const update = new Set(findUpdates(a, b, opt).map((u) => u.index));
	merge(a, b, { ...opt, update });
	assert.deepEqual(a.zones.map((z) => [z.name, z.channels.map((c) => c.rxHz)]), [["club", [146550000]]]);
});

// --- The page ---

pageTest("a zone updated on the page: its changes shown first, one undo", async () => {
	const p = await openEditor();
	const file = (name, body) => [{ name, arrayBuffer: async () => text(body).buffer }];
	const button = (at, label) => at.querySelectorAll("button").find((b) => b.textContent === label);
	const from = async (body) => {
		await button(p.root, "Merge").click();
		const input = p.dialogs().at(-1).querySelector('input[type="file"]');
		input.files = file("club.yaml", body);
		await input.fire("change");
		for (let i = 0; i < 100 && !/Merge club/.test(p.title()); i++) await new Promise((r) => setTimeout(r, 20));
	};
	const body = (cc, second) => `channels:\n  - dmr: {id: a, name: One, rxFrequency: 444.1 MHz, colorCode: ${cc}}\n${second}zones:\n  - {id: z, name: Club, A: [a, b]}\n`;
	await from(body(1, "  - fm: {id: b, name: Two, rxFrequency: 146.52 MHz}\n"));
	p.answer("Merge");
	await from(body(3, ""));
	const box = p.dialogs().at(-1).querySelectorAll('input[type="checkbox"]');
	assert.match(p.dialogText(), /Update my zone Club from Club/);
	box[0].checked = true;
	await box[0].fire("change");
	assert.match(p.dialogText(), /One: color code 1 → 3/);
	assert.match(p.dialogText(), /These channels of Club are not in the file.*Two/);
	const two = p.dialogs().at(-1).querySelectorAll('input[type="checkbox"]')[1];
	two.checked = true;
	await two.fire("change");
	assert.match(p.dialogText(), /Removed: Two/);
	p.answer("Merge");
	assert.deepEqual(p.model.zones.map((z) => z.channels.map((c) => [c.name, c.colorCode])), [[["One", 3]]]);
	assert.equal(p.model.channels.length, 1);
	assert.match(p.message(), /1 channels were updated/);
	p.undo();
	assert.deepEqual(p.model.zones[0].channels.map((c) => [c.name, c.colorCode]), [["One", 1], ["Two", 0]]);
});

pageTest("on the page, checking a second zone keeps what the first is to lose, and a NAC is shown in hex", async () => {
	const p = await openEditor();
	const button = (at, label) => at.querySelectorAll("button").find((b) => b.textContent === label);
	const from = async (body) => {
		await button(p.root, "Merge").click();
		const input = p.dialogs().at(-1).querySelector('input[type="file"]');
		input.files = [{ name: "club.yaml", arrayBuffer: async () => text(body).buffer }];
		await input.fire("change");
		for (let i = 0; i < 100 && !/Merge club/.test(p.title()); i++) await new Promise((r) => setTimeout(r, 20));
	};
	const body = (nac, ids) => `channels:\n  - dmr: {id: a, name: One, rxFrequency: 444.1 MHz, radioFoundry: {mode: P25, settings: {rxNac: ${nac}, txNac: ${nac}}}}\n` +
		`  - fm: {id: b, name: Two, rxFrequency: 146.52 MHz}\nzones:\n  - {id: y, name: First, A: [${ids}]}\n  - {id: z, name: Second, A: [${ids}]}\n`;
	await from(body("0x293", "a, b"));
	p.answer("Merge");
	await from(body("0x294", "a"));
	const box = (n) => p.dialogs().at(-1).querySelectorAll('input[type="checkbox"]')[n];
	const tick = async (n) => {
		const b = box(n);
		b.checked = true;
		await b.fire("change");
	};
	await tick(0);
	assert.match(p.dialogText(), /RX NAC \(hex\) 293 → 294/);
	await tick(1);	// Two, out of First
	await tick(2);	// the zone Second
	assert.equal(box(1).checked, true);
	assert.equal(box(3).checked, false);
	p.answer("Merge");
	assert.deepEqual(p.model.zones.map((z) => z.channels.map((c) => c.name)), [["One"], ["One", "Two"]]);
});

pageTest("a file merged on the page: the duplicate asked about, one undo", async () => {
	const p = await openEditor();
	const open = p.root.querySelector('input[type="file"]');
	const file = (name, bytes) => [{ name, arrayBuffer: async () => bytes.slice().buffer }];
	open.files = file("one.bin", codeplug("One").bytes);
	await open.fire("change");
	const before = p.model.channels.length;
	const button = (at, label) => at.querySelectorAll("button").find((b) => b.textContent === label);
	await button(p.root, "Merge").click();
	const input = p.dialogs().at(-1).querySelector('input[type="file"]');
	const both = "channels:\n  - fm: {id: a, name: Same, rxFrequency: 446.0125 MHz}\n  - fm: {id: b, name: One 1, rxFrequency: 146.52 MHz}\n";
	input.files = file("trip.yaml", text(both));
	await input.fire("change");
	for (let i = 0; i < 100 && !/Merge trip/.test(p.title()); i++) await new Promise((r) => setTimeout(r, 20));
	assert.match(p.dialogText(), /Exact Duplicates \(1\)/);
	assert.match(p.dialogText(), /One 1 becomes One 1 2/);
	p.answer("Merge");
	assert.equal(p.model.channels.length, before + 1);
	assert.deepEqual(p.model.zones.at(-1).channels.map((c) => c.name), ["One 1", "One 1 2"]);
	assert.match(p.message(), /Merged trip\.yaml/);
	p.undo();
	assert.equal(p.model.channels.length, before);
	assert.equal(p.model.zones.length, 0);
});

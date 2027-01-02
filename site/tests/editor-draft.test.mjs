// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A reload of the Codeplug Editor brings back the codeplug as it was, errors included: a value its record can't hold is
// still there, still an error, and Save still refuses it. The whole page (editorpage.mjs).

import assert from "node:assert/strict";
import { openEditor, codeplug, addSystem, pageTest, sleep } from "./editorpage.mjs";
import { decode, encode, newChannel, newContact, remove, validate } from "../static/js/codeplug/model.js";
import { countSecrets } from "../static/js/codeplug/channelmodes.js";
import { imageFrom } from "../static/js/codeplug/open.js";
import { addContacts } from "../static/js/codeplug/sources/output.js";
import { KEYS, KV_ADDR, SIG_STEPS } from "../static/js/codeplug/kv.js";

const BIN = "Codeplug File (.bin)";
const kept = (p) => p.db.stores.get("draft").get("current");
const errors = (m) => validate(m).filter((x) => x.level === "error").map((x) => `${x.table} ${x.item?.name ?? ""} ${x.field} ${x.code}`);

async function reload(p) {
	await sleep(900);	// app.js draftSoon
	return openEditor(null, { db: p.db });
}

// The model without what only the image under it says
const records = ({ base, opened, ...m }) => m;

const channel = (fields) => (m) => m.channels.push(newChannel({ name: "Bad", ...fields }));
const contact = (fields) => (m) => m.contacts.push(newContact({ name: "Bad", id: 9, ...fields }));
const many = (n, make) => Array.from({ length: n }, (_, i) => make(i));

const LONG = "中".repeat(6);
// Each error: what makes it, and what validate() calls it
const VALUES = [
	[channel({ rxHz: 1296000000, txHz: 1296000000 }), "channels Bad rxHz bad_freq"],
	[channel({ name: "Zero", rxHz: 0 }), "channels Zero rxHz bad_freq"],
	[channel({ name: "中".repeat(16) }), `channels ${"中".repeat(16)} name too_long`],
	[channel({ name: "ID", mode: "dmr", dmrId: 20000000 }), "channels ID dmrId id_range"],
	[channel({ name: "RX tone", rxTone: "88.x" }), "channels RX tone rxTone bad_tone"],
	[channel({ name: "TX tone", txTone: "D888N" }), "channels TX tone txTone bad_tone"],
	[(m) => { m.general.dmrId = 20000000; }, "general  dmrId id_range"],
	[contact({ name: "No ID", id: 0 }), "contacts No ID id id_range"],
	[contact({ name: "" }), "contacts  name no_name"],
	[(m) => m.zones.push({ name: "Long", channels: many(81, () => m.channels[0]), slot: null }), "zones Long channels too_many"],
	[(m) => m.dtmfContacts.push({ number: 1, name: "Tones", code: "12X" }), "dtmfContacts Tones code bad_dtmf"],
	// short enough in characters, not in bytes
	[(m) => m.dtmfContacts.push({ number: 2, name: LONG, code: "1" }), `dtmfContacts ${LONG} name too_long`],
	[(m) => m.rxLists.push({ number: 1, name: LONG, contacts: [] }), `rxLists ${LONG} name too_long`],
	[(m) => { addSystem(m, LONG).number = 1; }, `systems ${LONG} name too_long`],
	[(m) => { m.general.radioName = "中文名"; }, "general  radioName too_long"],
	[(m) => { m.general.bootLine1 = LONG; }, "general  bootLine1 too_long"],
	[(m) => { m.general.bootLine2 = LONG; }, "general  bootLine2 too_long"],
];
const COUNTS = [
	[(m) => m.channels.push(...many(1024, (i) => newChannel({ name: `More ${i}` }))), "channels  null too_many"],
	[(m) => m.contacts.push(...many(1024, (i) => newContact({ name: `More ${i}`, id: i + 1 }))), "contacts  null too_many"],
	[(m) => m.zones.push(...many(70, (i) => ({ name: `Zone ${i}`, channels: [m.channels[0]], slot: null }))), "zones  null too_many"],
];
// encode() throws on this one
const FULL = [[(m) => { for (let i = 0; i < 200; i++) addSystem(m, `System ${i}`, { sysid: i }).number = i + 1; }, "systems  null settings_area_full"]];

for (const [what, bad] of Object.entries({ "values out of range": VALUES, "too many records": COUNTS, "a full settings area": FULL })) {
	pageTest(`${what}: still errors after a reload, and after another`, async () => {
		let p = await openEditor();
		await p.open("one.bin", codeplug("One"));
		p.edit((m) => bad.forEach(([make]) => make(m)));
		await sleep(900);	// saving the draft numbers the records
		const was = structuredClone(records(p.model)), wrong = errors(p.model);
		for (const [, error] of bad) assert.ok(wrong.includes(error), `${error} in ${wrong.join(", ")}`);
		for (let i = 0; i < 2; i++) {
			p = await reload(p);
			assert.deepEqual(errors(p.model), wrong);
			assert.deepEqual(records(p.model), was);
			assert.equal(p.S.dirty, true);
			p.press(BIN);
			assert.match(p.message(), /Fix the error/);
			assert.equal(p.saved.length, 0);
		}
	});
}

pageTest("after a reload with an error, references still follow their records, and the fixed codeplug is saved whole", async () => {
	let p = await openEditor();
	await p.open("one.bin", codeplug("One", { make: (m) => m.zones.push({ name: "Home", channels: [m.channels[1], m.channels[0]], slot: null }) }));
	p.edit((m) => {
		m.channels[0].contact = m.contacts[0];
		channel({ rxHz: 1296000000, txHz: 1296000000 })(m);
		contact({ name: "No ID", id: 0 })(m);
	});
	p = await reload(p);
	const m = p.model;
	assert.equal(m.channels[0].contact, m.contacts[0]);
	assert.deepEqual(m.zones[0].channels, [m.channels[1], m.channels[0]]);
	assert.equal(m.zones[0].channels[1], m.channels[0]);

	p.edit((x) => {
		Object.assign(x.channels.at(-1), { rxHz: 446000000, txHz: 446000000 });
		x.contacts.pop();
	});
	p.rename(0, "Renamed");
	p.press(BIN);
	const out = decode(await p.savedImage());
	assert.deepEqual(out.channels.map((c) => [c.name, c.rxHz]).at(-1), ["Bad", 446000000]);
	assert.equal(out.channels[0].name, "Renamed");
	assert.equal(out.channels[0].contact, out.contacts[0]);
	assert.deepEqual(out.zones[0].channels.map((c) => c.name), ["One 2", "Renamed"]);
	assert.equal(out.contacts.length, 1);
});

pageTest("a codeplug encode() refuses though no error says so is there after a reload", async () => {
	let p = await openEditor();
	await p.open("one.bin", codeplug("One"));
	const steps = (v) => Array(SIG_STEPS).fill(v), tone = { dmr: 1, fm: 1, hz: steps(1000), ms: steps(50) };
	p.edit((m) => {
		// systems up to the settings area's end, then a tone, which validate() doesn't count
		for (let n = 1; !errors(m).length; n++) addSystem(m, `System ${n}`, { sysid: n }).number = n;
		m.systems.pop();
		m.general.sigBegin = tone;
	});
	assert.deepEqual(errors(p.model), []);
	assert.throws(() => encode(p.model), /settings area full/);
	const systems = p.model.systems.length;
	p = await reload(p);
	assert.equal(p.model.systems.length, systems);
	assert.deepEqual(p.model.general.sigBegin, tone);
});

pageTest("a setting beside a newer settings area, which never takes it, is there after a reload", async () => {
	let p = await openEditor();
	const img = codeplug("One", { keys: { 1: [1] } });
	img.bytes[KV_ADDR + 4] = 9;
	await p.open("newer.bin", img);
	p.edit((m) => { m.general[KEYS[0].name] = KEYS[0].min; });
	p = await reload(p);
	assert.equal(p.model.general[KEYS[0].name], KEYS[0].min);
	assert.ok(validate(p.model).some((x) => x.code === "settings_area_newer"));
});

pageTest("a codeplug without errors is kept as its bytes alone, and so is one whose errors are fixed", async () => {
	const p = await openEditor();
	await p.open("one.bin", codeplug("One"));
	p.edit(channel({ rxHz: 0 }));
	await sleep(900);
	assert.ok(kept(p).records);
	p.undo();
	p.rename(0, "Edited");
	await sleep(900);
	assert.equal(kept(p).records, undefined);
	assert.equal((await reload(p)).model.channels[0].name, "Edited");
});

pageTest("a draft with errors has the edits in its bytes too: an older page, or records this one can't read, loses only the bad value", async () => {
	let p = await openEditor();
	await p.open("one.bin", codeplug("One"));
	p.rename(0, "Edited");
	p.edit(channel({ rxHz: 1296000000 }));
	await sleep(900);
	const names = ["Edited", "One 2", "One 3", "One 4", "Bad"], draft = kept(p), { db } = p;
	assert.deepEqual(decode(imageFrom(draft.bytes)).channels.map((c) => c.name), names);
	for (const records of [{ channels: [null] }, { ...draft.records, contacts: null }, { ...draft.records, channels: "x" }, { ...draft.records, general: 5 }]) {
		db.stores.get("draft").set("current", { ...draft, records });
		p = await openEditor(null, { db });
		assert.deepEqual(p.model.channels.map((c) => [c.name, c.rxHz]).at(-1), ["Bad", 296000000]);
		p.tab("Channels");
		assert.deepEqual(p.model.channels.map((c) => c.name), names);
	}
	// the images are the page's own, whatever the records say
	db.stores.get("draft").set("current", { ...draft, records: { ...draft.records, base: null, opened: null } });
	p = await openEditor(null, { db });
	assert.equal(p.model.channels.at(-1).rxHz, 1296000000);
	assert.ok(encode(p.model).bytes.length);
});

pageTest("a deleted system's key leaves the draft's codeplug while there are errors", async () => {
	const p = await openEditor();
	await p.open("key.bin", codeplug("Key", { make: (m) => { addSystem(m, "Club").secret = { raw: Uint8Array.of(1, 2, 3, 4) }; } }));
	await sleep(900);
	assert.equal(countSecrets(kept(p).bytes), 1);
	p.edit((m) => {
		remove(m, "systems", [m.systems[0]]);
		channel({ rxHz: 1296000000 })(m);
	});
	p.rename(0, "Edited");	// edit() alone starts no draft
	await sleep(900);
	assert.equal(countSecrets(kept(p).bytes), 0);
	assert.deepEqual(kept(p).records.systems, []);
});

pageTest("contacts added beside an error get their numbers", async () => {
	const p = await openEditor();
	await p.open("one.bin", codeplug("One"));
	p.edit(channel({ rxHz: 0 }));
	p.edit((m) => addContacts(m, many(3, (i) => ({ id: 9990010 + i, call: `Q0TS${i}`, name: "Test" })), "{call}"));
	assert.deepEqual(p.model.contacts.map((c) => c.number), [1, 2, 3, 4]);
	p.edit((m) => m.channels.push(newChannel({ name: "Next" })));
	await sleep(900);
	assert.deepEqual(kept(p).records.channels.map((c) => c.number), [1, 2, 3, 4, 5, 6]);
});

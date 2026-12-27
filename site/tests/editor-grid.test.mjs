// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The table shown when another codeplug takes the place of the one it was built for: its lists offer the new
// codeplug's records only. The whole page in Node (editorpage.mjs).

import assert from "node:assert/strict";
import { openEditor, SimRadio, codeplug, pageTest as test } from "./editorpage.mjs";
import { decode, newContact } from "../static/js/codeplug/model.js";

// A codeplug with contacts and an RX group list of its own; ids: the contacts' numbers on the air
const plug = (tag, contacts, ids = 100) => codeplug(tag, { make: (m) => {
	m.contacts = contacts.map((name, i) => newContact({ name, id: ids + i }));
	m.rxLists.push({ number: null, name: `${tag} list`, contacts: [...m.contacts] });
	m.channels[0].contact = m.contacts[0] ?? null;
} });
const A = () => plug("A", ["A one", "A two", "A three"]), B = () => plug("B", ["B one", "B two"], 200);
const offered = (p, key = "contact") => p.choices(p.model.channels[0], key).map((x) => x.match(/\w (one|two|three|list)/)?.[0]).filter(Boolean);
const pickable = (p, key = "contact") => p.column(key).options(p.model.channels[0]).map(([v]) => v).filter((v) => v && typeof v === "object");

async function shown(p) {
	assert.deepEqual(offered(p), ["B one", "B two"]);
	assert.deepEqual(offered(p, "rxList"), ["B list"]);
	assert.ok(pickable(p).every((c) => p.model.contacts.includes(c)), "records of the codeplug itself");
	const [ch] = p.model.channels, two = pickable(p)[1];
	p.set(ch, "contact", two);
	p.press("Codeplug File (.bin)");
	const back = decode(await p.savedImage());
	assert.deepEqual([back.channels[0].contact.name, back.channels[0].contact.id, back.contacts.length], ["B two", 201, 2]);
	await p.open("again.bin", await p.savedImage());
	assert.equal(p.model.channels[0].contact.name, "B two");
	assert.ok(pickable(p).includes(p.model.channels[0].contact));
}

test("opening another file on the Channels tab", async () => {
	const p = await openEditor();
	await p.open("a.bin", A());
	p.tab("Channels");
	assert.deepEqual(offered(p), ["A one", "A two", "A three"]);
	await p.open("b.bin", B());
	await shown(p);
});

test("Read from Radio on the Channels tab", async () => {
	const p = await openEditor(new SimRadio({ image: B() }));
	await p.open("a.bin", A());
	p.tab("Channels");
	offered(p);
	await p.read();
	await shown(p);
});

test("an empty codeplug, one without contacts, and the same names with other IDs", async () => {
	const p = await openEditor();
	await p.open("a.bin", A());
	p.tab("Channels");
	await p.open("none.bin", plug("None", []));
	assert.deepEqual(pickable(p), []);
	await p.open("same.bin", plug("A", ["A one", "A two", "A three"], 500));
	assert.deepEqual(pickable(p).map((c) => c.id), [500, 501, 502]);
	p.set(p.model.channels[1], "contact", pickable(p)[2]);
	p.press("Codeplug File (.bin)");
	assert.equal(decode(await p.savedImage()).channels[1].contact.id, 502);
	await p.create();
	assert.equal(p.model.channels.length, 0);
	p.press("Add");
	if (p.dialogs().length) p.dialogs().at(-1).close();
	const [ch] = p.model.channels;
	assert.ok(ch);
	assert.deepEqual(p.column("contact").options(ch).map(([v]) => v).filter((v) => v && typeof v === "object"), []);
});

test("switching tabs, undo and redo keep the lists of the codeplug shown", async () => {
	const p = await openEditor();
	await p.open("a.bin", A());
	for (const tab of ["Channels", "Contacts", "Zones", "Channels"]) p.tab(tab);
	await p.open("b.bin", B());
	p.edit((m) => m.contacts.push(newContact({ name: "B three", id: 202 })));
	assert.deepEqual(offered(p), ["B one", "B two", "B three"]);
	p.undo();
	assert.deepEqual(offered(p), ["B one", "B two"]);
	p.redo();
	assert.deepEqual(offered(p), ["B one", "B two", "B three"]);
	for (const tab of ["Contacts", "Channels"]) p.tab(tab);
	assert.deepEqual(offered(p), ["B one", "B two", "B three"]);
});

test("Bulk Edit and the channel's form offer the codeplug shown", async () => {
	const p = await openEditor();
	await p.open("a.bin", A());
	p.tab("Channels");
	await p.open("b.bin", B());
	for (const box of p.root.querySelectorAll("tbody td.grid-check input").slice(0, 2)) { box.checked = true; box.fire("change", { target: box }); }
	p.press("Bulk Edit (2)");
	assert.doesNotMatch(p.dialogText(), /A (one|two|three|list)/);
	p.cancel();
	p.root.querySelector("td.grid-open button").click();
	assert.ok(p.dialogs().length);
	assert.doesNotMatch(p.dialogText(), /A (one|two|three|list)/);
});

test("sort, filter, selection and editing in the table still work after an edit and after another file", async () => {
	const p = await openEditor();
	for (const [name, img] of [["a.bin", A()], ["b.bin", B()]]) {
		await p.open(name, img);
		p.tab("Channels");
		const { g } = p.S.grid, first = p.model.channels[0];
		g.sortBy("name");
		g.sortBy("name");
		g.selected.add(first);
		p.set(first, "name", "Zed");
		assert.equal(p.S.grid.g, g, "an edit keeps the table");
		assert.equal(g.view[0], first, "and its order");
		assert.deepEqual(g.selection(), [first]);
		g.sort = null;
		g.setFilter("zed");
		assert.deepEqual(g.view, [first]);
		g.setFilter("");
		assert.equal(g.view.length, 4);
	}
});

test("a radio's modes are offered once it is connected, on the table already shown", async () => {
	const r = new SimRadio({ image: B() });
	r.features = r.features.replace(",P25,P25_TRUNK,NXDN", "");
	const p = await openEditor(r);
	await p.open("b.bin", B());
	p.tab("Channels");
	const modes = () => p.choices(p.model.channels[0], "mode").join();
	assert.match(modes(), /P25/);
	p.set(p.model.channels[0], "name", "Edited");
	await p.plan();
	p.cancel();
	p.set(p.model.channels[0], "name", "Again");
	assert.doesNotMatch(modes(), /P25/);
});

test("another codeplug gets a table of its own: no selection or sorting of the last one", async () => {
	const p = await openEditor();
	await p.open("a.bin", codeplug("A"));
	const first = p.S.grid;
	assert.ok(first);
	await p.open("b.bin", codeplug("B"));
	assert.notEqual(p.S.grid, first);
	assert.notEqual(p.S.grid.g, first.g);
});

// What a screen reader says for each row's checkbox and edit button: the row's own name
const rowNames = (p) => p.root.querySelectorAll("tbody tr").filter((r) => r.querySelector("td.grid-check")).map((r) => [
	r.querySelector("td.grid-check input").attrs["aria-label"], r.querySelector("td.grid-open button").attrs["aria-label"]]);

test("each row's checkbox and edit button name the row", async () => {
	const p = await openEditor();
	await p.open("a.bin", A());
	p.tab("Channels");
	const names = p.model.channels.map((c) => c.name);
	assert.ok(names.length > 1);
	assert.deepEqual(rowNames(p), names.map((n) => [`Select ${n}`, `Edit ${n}`]));
	assert.equal(new Set(rowNames(p).flat()).size, 2 * names.length, "no two alike");
	p.set(p.model.channels[0], "name", "Renamed");
	assert.deepEqual(rowNames(p)[0], ["Select Renamed", "Edit Renamed"]);
	p.model.channels[1].name = "";
	p.tab("Zones");
	p.tab("Channels");
	assert.deepEqual(rowNames(p)[1], ["Select #2", "Edit #2"]);
});

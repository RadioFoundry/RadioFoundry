// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Open File asks before it replaces unsaved changes, as New and Read from Radio do. The whole page (editorpage.mjs).

import assert from "node:assert/strict";
import { openEditor, codeplug, pageTest, sleep } from "./editorpage.mjs";
import { exportTable } from "../static/js/codeplug/csv.js";
import { decode } from "../static/js/codeplug/model.js";
import { STOCK } from "../static/js/codeplug/stock_tyt.js";
import { Stock } from "./stockfix.mjs";

const first = (p) => p.model.channels[0]?.name;

// A file picked in the page, whatever it then asks
async function pick(p, name, img) {
	p.clear();
	const input = p.root.querySelector('input[type="file"]');
	const data = typeof img === "string" ? new TextEncoder().encode(img) : img.bytes ?? img;
	input.files = [{ name, arrayBuffer: async () => data.slice().buffer }];
	await input.fire("change");
}

async function edited() {
	const p = await openEditor();
	await pick(p, "one.bin", codeplug("One"));
	p.rename(0, "Edited");
	return p;
}

pageTest("a codeplug opened over unsaved changes: asked first, and Cancel keeps them with their undo", async () => {
	const p = await edited();
	await pick(p, "two.bin", codeplug("Two"));
	assert.equal(first(p), "Edited");
	assert.match(p.dialogText(), /Unsaved changes/);
	p.cancel();
	await sleep(900);	// the draft's delay
	assert.equal(first(p), "Edited");
	assert.equal(p.S.fileName, "one");
	assert.equal(decode({ bytes: p.db.stores.get("draft").get("current").bytes, clone() { return this; } }).channels[0].name, "Edited");
	p.undo();
	assert.equal(first(p), "One 1");
});

pageTest("agreed to, the file is opened", async () => {
	const p = await edited();
	await pick(p, "two.bin", codeplug("Two"));
	assert.equal(p.title(), "Open File");
	assert.equal(first(p), "Edited");
	p.answer("Open File");
	assert.equal(first(p), "Two 1");
	assert.equal(p.S.dirty, false);
	assert.match(p.message(), /Opened two\.bin/);
	assert.equal(p.dialogs().length, 0);
});

pageTest("another firmware's codeplug is asked about too, before it replaces anything", async () => {
	const p = await edited();
	const stock = new Stock(Object.keys(STOCK)[0]);
	stock.general({ name: "STOCK", id: 9990001 });
	stock.channel(1, { name: "Stock 1", rx: 446000000, tx: 446000000 });
	await pick(p, "stock.bin", stock.b);
	assert.equal(first(p), "Edited");
	p.answer("Open File");
	assert.notEqual(first(p), "Edited");
	assert.match(p.message(), /stock\.bin/);
});

pageTest("nothing unsaved: opened at once", async () => {
	const p = await openEditor();
	await pick(p, "one.bin", codeplug("One"));
	await pick(p, "two.bin", codeplug("Two"));
	assert.equal(p.dialogs().length, 0);
	assert.equal(first(p), "Two 1");
});

pageTest("a table is an undoable change, and a file that can't be opened replaces nothing: no question", async () => {
	const p = await edited();
	await pick(p, "channels.csv", exportTable(decode(codeplug("Csv")), "channels"));
	assert.equal(p.dialogs().length, 0);
	assert.equal(first(p), "Csv 1");
	p.undo();
	assert.equal(first(p), "Edited");
	await pick(p, "junk.bin", new Uint8Array(100));
	assert.equal(p.dialogs().length, 0);
	assert.equal(first(p), "Edited");
});

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A long ID database the user skipped, or never read: Read from Radio asks before it reads one, every time. The whole
// page in Node (editorpage.mjs).

import assert from "node:assert/strict";
import { openEditor, SimRadio, codeplug, both } from "./editorpage.mjs";
import { decode, encode } from "../static/js/codeplug/model.js";
import { writeIddb } from "../static/js/codeplug/sources/output.js";

const NAMES = 40000;	// longer than the page reads without asking
function radio(fast) {
	const m = decode(codeplug("Own"));
	writeIddb(m, Array.from({ length: NAMES }, (_, i) => ({ id: 9000000 + i, call: `C${i}`, name: "Own" })), { template: "{call} {name}", fmt: "N" });
	return new SimRadio({ image: encode(m), fast });
}

// Read from Radio up to its question about the database, answered with Skip
async function asks(p) {
	if (p.S.conn) p.S.conn.rate = 0;	// the simulated cable is far faster than a real one
	p.clear();
	p.press("Read from Radio");
	if (p.title() === "Read from Radio") p.answer("Read from Radio");
	await p.settled();
	assert.equal(p.title(), "Read the DMR ID Database Too?");
	p.answer("Skip");
	await p.settled();
	assert.equal(p.S.iddbSkipped.count, NAMES);
}

both("a read after a skipped one asks again", async (fast) => {
	const p = await openEditor(radio(fast));
	await asks(p);
	await asks(p);
});

both("a read after writing a codeplug without a database asks", async (fast) => {
	const p = await openEditor(radio(fast));
	await p.open("file.bin", codeplug("File"));
	await p.write();
	await asks(p);
	assert.equal(p.model.channels[0].name, "File 1");
	p.rename(0, "Mine");
	await p.write();
	await asks(p);
	assert.equal(p.model.channels[0].name, "Mine");
});

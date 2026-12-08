// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The flasher page walked step by step in Node (flasherpage.mjs), in its practice mode: the simulated radio is the only
// one it reaches. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { openPage, fixture } from "./flasherpage.mjs";
import { FakeVersionRadio } from "../static/js/flasher/fake.js";

const NO_RADIO = /Practice mode has no simulated radio for this step, so nothing was connected/;
// the browser's serial and USB calls the page made (the page counts the USB network-mode check as none: it asks first)
const portCalls = (p) => p.calls.filter((c) => /^(serial|usb|port)\./.test(c));

test("practice mode: an AT-D578UV install through Write Channels touches no port the browser granted", async () => {
	const p = await openPage("#sim=d578uv");
	await p.press("Install");
	await p.press("AnyTone AT-D578UV");
	await p.press("GD: ");
	await p.press("Next", 300);
	await p.press("Read Channels", 50);
	await p.until(/channels, \d+ zones/, 20000);
	await p.press("Continue");
	await p.press("Connect", 300);
	await p.until(/can run RadioFoundry/);
	await p.press("Continue");
	await p.press("Write", 50);
	await p.until(/Continue/, 30000);
	await p.press("Continue");
	await p.press("Write Channels", 300);
	// nothing written anywhere: the step says the radio could not be read
	await p.until(/channels could not be read from the radio/);
	assert.doesNotMatch(p.text(), /channels from the original firmware are on the radio/);
	assert.deepEqual(portCalls(p), []);
});

test("practice mode: Detect Radio connects nothing on a radio the practice run has no running simulation for", async () => {
	for (const hash of ["#sim=d578uv", "#sim=dm32-stock"]) {
		const p = await openPage(hash);
		await p.press("Install");
		await p.press("Detect Radio", 200);
		await p.until(NO_RADIO);
		assert.deepEqual(portCalls(p), [], hash);
	}
});

test("practice mode: Update > Connect without a simulated running radio connects nothing", async () => {
	const p = await openPage("#sim=d578uv&update");
	await p.press("Connect", 200);
	await p.until(NO_RADIO);
	assert.deepEqual(portCalls(p), []);
});

// A card that covers another board (board.toml variant_of): each board it covers, by the name its build reports on the
// debug link, and the variant that runs it
const RADIOS = fixture("radios.json").radios, FB = fixture("flash-boards.json");
const CARD = RADIOS.find((r) => r.variant_boards?.length);
const COVERED = [CARD.flash.board, ...CARD.variant_boards.map((vb) => vb.id)].map((id) => ({ id, name: FB.boards[id].debuglink_names[0],
	code: CARD.variants.find((v) => v.runs?.board === id).code }));
const builtFor = (p) => p.calls.map((c) => c.match(/POST \S+\/builds (\{.*)/)?.[1]).filter(Boolean).map((b) => JSON.parse(b).board);

test("a running radio of each board a card covers is recognized by Update > Connect and Detect Radio, and its board is built", async () => {
	for (const b of COVERED) {
		const radio = new FakeVersionRadio(b.name);
		let p = await openPage("#update", { radio });
		await p.press("Connect", 300);
		await p.until(new RegExp(CARD.name));
		assert.doesNotMatch(p.text(), /does not know/, b.name);
		await p.press("Update", 300);
		assert.deepEqual(builtFor(p), [b.id], b.name);

		p = await openPage("", { radio });
		await p.press("Install");
		await p.press("Detect Radio", 300);
		await p.until(/Which variant is your radio/);
		assert.deepEqual(p.find(`${b.code}: `).map((x) => x.attrs["aria-pressed"]), ["true"], `${b.name}: the variant is picked`);
		await p.press("Build Firmware", 300);
		assert.deepEqual(builtFor(p), [b.id], b.name);
	}
});

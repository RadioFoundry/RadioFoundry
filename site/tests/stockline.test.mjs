// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the original firmware's name says about the radio (flasher/stockline.js): the build option a picked version
// settles, and the restore warning for a stock file of another factory line.

import { test } from "node:test";
import assert from "node:assert/strict";
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { stockOptionMismatch, programmedBlocks, factoryBlockConflict } from "../static/js/flasher/stockline.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));

const POWER = [{ name: "POWER", title: "Power", values: [
	{ id: "lo", title: "Low", stock_pattern: "(?!HI ).*" },
	{ id: "hi", title: "High", stock_pattern: "HI .*" }] }];

test("stock version: contradicts the chosen option only when a pattern settles the other value", () => {
	assert.equal(stockOptionMismatch(POWER, { POWER: "lo" }, "V1.0"), null);
	assert.equal(stockOptionMismatch(POWER, { POWER: "hi" }, "HI V1.0"), null);
	const [o, v] = stockOptionMismatch(POWER, { POWER: "lo" }, "HI V1.0");
	assert.equal(o.name, "POWER");
	assert.equal(v.id, "hi");
	assert.equal(stockOptionMismatch(POWER, { POWER: "hi" }, "V1.0")[1].id, "lo");
	// the whole name: "HI" inside a version is no match
	assert.equal(stockOptionMismatch(POWER, { POWER: "lo" }, "V1.0 HI X"), null);
	// unknown version, nothing chosen, an option without patterns: nothing to say
	assert.equal(stockOptionMismatch(POWER, { POWER: "lo" }, null), null);
	assert.equal(stockOptionMismatch(POWER, {}, "HI V1.0"), null);
	assert.equal(stockOptionMismatch([{ name: "BAND", values: [{ id: "u" }, { id: "v" }] }], { BAND: "u" }, "HI V1.0"), null);
});

const BLOCKS = [
	{ addr: 0x1000, len: 4, stock_pattern: "(?!.*SEC).*", what: "basic" },
	{ addr: 0x2000, len: 4, stock_pattern: ".*SEC.*", what: "secure" },
];

test("factory blocks: whether each is programmed, never the bytes", async () => {
	const mem = { 0x1000: [0xFF, 0xFF, 0xFF, 0xFF], 0x2000: [0x12, 0xFF, 0x00, 0xFF] };
	const got = await programmedBlocks(BLOCKS, async (a, n) => new Uint8Array(mem[a].slice(0, n)));
	assert.deepEqual(got, { "0x1000": false, "0x2000": true });
});

test("factory blocks: a stock file of another line warns, its own line or an unread radio does not", () => {
	const secure = { "0x1000": false, "0x2000": true };
	assert.equal(factoryBlockConflict(BLOCKS, "R V1.0", secure), "secure");
	assert.equal(factoryBlockConflict(BLOCKS, "R V1.0 SEC", secure), null);
	assert.equal(factoryBlockConflict(BLOCKS, "R V1.0", { "0x1000": true, "0x2000": false }), null);
	// nothing programmed (a radio set up some other way): no line to point at
	assert.equal(factoryBlockConflict(BLOCKS, "R V1.0", { "0x1000": false, "0x2000": false }), null);
	// a backup without the blocks, an unknown file, a board without blocks
	assert.equal(factoryBlockConflict(BLOCKS, "R V1.0", undefined), null);
	assert.equal(factoryBlockConflict(BLOCKS, null, secure), null);
	assert.equal(factoryBlockConflict([], "R V1.0", secure), null);
});

// The restore matches the blocks against the names stockfw gives a picked file, not the board's stock_versions
// (which tools/boards.py checks): every known file of a board with blocks belongs to exactly one line
test("factory blocks: every known stock file of the board matches one block", { skip: !existsSync(join(DIR, "radios.json")) && "no fixtures" }, () => {
	const radios = json("radios.json").radios, fb = json("flash-boards.json");
	let checked = 0;
	for (const r of radios.filter((x) => x.flash.factory_blocks?.length)) {
		for (const [sha, name] of Object.entries(fb.known_files)) {
			if (fb.profiles[sha]?.board !== r.id) continue;
			const hits = r.flash.factory_blocks.filter((b) => new RegExp(`^(?:${b.stock_pattern})$`).test(name));
			assert.equal(hits.length, 1, `${name}: ${hits.length} blocks`);
			checked++;
		}
	}
	assert.ok(checked > 0);
});

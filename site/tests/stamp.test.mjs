// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The image stamp (site/static/js/flasher/stamp.js): the same answers as tools/rfoundry/rfoundry/stamp.py, the model
// each install picks, and every board's models in the table the page reads equal to the registry's.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

import * as stamp from "../static/js/flasher/stamp.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const registry = JSON.parse(readFileSync("tools/rfoundry/rfoundry/registry.json", "utf8")).boards;

const ascii = (s) => Uint8Array.from(s, (c) => c.charCodeAt(0));
const BLANK = new Uint8Array(32);
BLANK.set(ascii(stamp.MAGIC));
BLANK[12] = stamp.VERSION;

function image(n = 6000, at = 0x400) {
	const img = new Uint8Array(n);
	for (let i = 0; i < n; i++) img[i] = (i * 151 + 7) & 0xFF;
	img.set(BLANK, at);
	return img;
}

const ST = { default: "R-1", looks: { b: "B-1", c: "C-1" }, identity: { "ANS-B": "B-1" } };

test("find: by the manifest's offset, else the one magic", () => {
	const img = image();
	assert.equal(stamp.find(img), 0x400);
	assert.equal(stamp.find(img, { stamp: { offset: 0x400, size: 32 } }), 0x400);
	assert.equal(stamp.find(new Uint8Array(100)), null);
	assert.throws(() => stamp.find(img, { stamp: { offset: 0x404, size: 32 } }), stamp.StampError);
	const two = new Uint8Array(img.length + 32);
	two.set(img);
	two.set(BLANK, img.length);
	assert.throws(() => stamp.find(two), /appears 2 times/);
});

test("patch fills the model field of a copy, nothing else", () => {
	const img = image();
	const out = stamp.patch(img, "Look-B");
	assert.notEqual(out, img);
	assert.equal(stamp.read(img, 0x400), "", "the input stays blank");
	assert.equal(stamp.read(out, 0x400), "Look-B");
	assert.deepEqual(out.subarray(0x410, 0x420), Uint8Array.from([...ascii("Look-B"), ...new Array(10).fill(0)]));
	assert.deepEqual([...out.subarray(0, 0x410), ...out.subarray(0x420)], [...img.subarray(0, 0x410), ...img.subarray(0x420)]);
	assert.equal(stamp.read(stamp.patch(out, "Look-C"), 0x400), "Look-C");
	assert.equal(stamp.patch(img, null), img);
});

test("patch refuses what the record can't hold", () => {
	const img = image();
	for (const bad of ["", "x".repeat(16), "café", "a\tb"]) assert.throws(() => stamp.patch(img, bad), stamp.StampError, bad);
	assert.throws(() => stamp.patch(new Uint8Array(100), "Look-B"), /no image stamp/);
	const v2 = image();
	v2[0x40C] = 2;
	assert.throws(() => stamp.patch(v2, "Look-B"), /version 2/);
	assert.equal(stamp.read(v2, 0x400), "");
});

test("choose: the radio's model, the identity, the look, the board's own", () => {
	assert.deepEqual(stamp.choose(ST, { running: "C-1", identity: "ANS-B", look: "c" }), { model: "C-1", why: "running" });
	assert.deepEqual(stamp.choose(ST, { running: "", identity: "ANS-B", look: "c" }), { model: "B-1", why: "identity" });
	assert.deepEqual(stamp.choose(ST, { identity: "ANS-X", look: "c" }), { model: "C-1", why: "look" });
	assert.deepEqual(stamp.choose(ST, { identity: "ANS-X" }), { model: "R-1", why: "default" });
	assert.deepEqual(stamp.choose(null, { running: "C-1", look: "c" }), { model: null, why: null });
});

test("stampedImage reads the flasher's state", () => {
	const img = image();
	const fw = { image: img, manifest: { stamp: { offset: 0x400, size: 32 } } };
	const S = { board: { stamp: ST }, look: "b", now: null };
	assert.equal(stamp.read(stamp.stampedImage(S, fw).image, 0x400), "B-1");
	assert.equal(stamp.read(stamp.stampedImage(S, fw, { identity: "ANS-B" }).image, 0x400), "B-1");
	S.look = null;
	assert.equal(stamp.read(stamp.stampedImage(S, fw).image, 0x400), "R-1");
	S.now = { kind: "rfoundry", probe: { version: { model: "C-1" } } };
	assert.equal(stamp.read(stamp.stampedImage(S, fw, { identity: "ANS-B" }).image, 0x400), "C-1");
	assert.equal(stamp.stampedImage({ board: {} }, fw).image, img, "a board that stamps nothing");
	const old = { image: new Uint8Array(64), manifest: {} };
	assert.equal(stamp.stampedImage(S, old).image, old.image, "an image from before the stamp goes as it is");
});

test("every board's models in flash-boards.json and its looks in radios.json are the registry's", (t) => {
	const fb = json("flash-boards.json");
	const radios = json("radios.json").radios;
	for (const [id, b] of Object.entries(registry)) {
		assert.deepEqual(fb.boards[id].stamp, b.stamp, `flash-boards boards.${id}`);
		const r = radios.find((x) => x.id === id);
		if (r && b.stamp) for (const lk of r.looks) assert.equal(lk.model, b.stamp.looks[lk.id], `radios.json ${id} ${lk.id}`);
	}
	if (!Object.values(registry).some((b) => b.stamp)) t.skip("no board stamps a model");
});

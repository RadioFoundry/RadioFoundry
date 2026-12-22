// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Exercise the editor's load/write preparation without a DOM or connected radio.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { runInNewContext } from "node:vm";
import { CodeplugImage } from "../static/js/codeplug/image.js";
import { decode, encode, empty, newChannel } from "../static/js/codeplug/model.js";
import { newSystem, setKind, MODE_KEY, countSecrets, migrationIssue, withoutSecrets } from "../static/js/codeplug/channelmodes.js";
import { areaForWrite, decodeArea, putArea, putKeys } from "../static/js/codeplug/kv.js";

const app = readFileSync(new URL("../static/js/editor/app.js", import.meta.url), "utf8");
const load = app.slice(app.indexOf("function load("), app.indexOf("// Run fn as one undoable change"));
const prepare = app.match(/areaForWrite\(file\.bytes, c\.image\.bytes, .*\);/)[0];
function fixture() {
	const m = empty(), s = newSystem(m, 3, "County");
	s.tx = false;
	s.fields.noReg = true;
	s.fields.skipEnc = true;
	m.systems.push(s);
	const ch = newChannel({ name: "Fire Dispatch" });
	m.channels.push(ch);
	setKind(m, ch, 3);
	ch.system = s;
	ch.tagTx = false;
	return encode(m);
}
function send(base, radio, fromRadio) {
	const c = { image: radio }, S = { conn: c, history: { reset() {} } };
	const ctx = { S, c, model: decode(base), file: encode(decode(base)), areaForWrite, refresh() {}, draftSoon() {} };
	runInNewContext(load + `load(model, "test", {fromRadio: ${fromRadio}});` + prepare, ctx);
	return ctx;
}
test("opening an unchanged P25 file sends its systems and RX-only tags to a blank or damaged radio", () => {
	for (const damaged of [false, true]) {
		const radio = CodeplugImage.blank();
		if (damaged) radio.bytes[0xE080] = 0;
		const { file } = send(fixture(), radio, false);
		const m = decode(file);
		assert.equal(decodeArea(file.bytes).state, "valid");
		assert.equal(m.systems.length, 1);
		assert.equal(m.systems[0].tx, false);
		assert.equal(m.systems[0].fields.noReg, true);
		assert.equal(m.channels[0].kind, 3);
		assert.equal(m.channels[0].rxOnly, true);
		assert.equal(m.channels[0].tagTx, false);
	}
});
test("editing on the source radio preserves a menu setting changed since the read", () => {
	const base = fixture(), radio = base.clone();
	putKeys(radio.bytes, { arsServer: 200 });
	const { file } = send(base, radio, true);
	assert.deepEqual(file.bytes.subarray(0xE000, 0xF000), radio.bytes.subarray(0xE000, 0xF000));
});
test("opening a replacement file replaces the previous system's transmit permissions", () => {
	const base = fixture(), old = decode(base);
	old.systems[0].tx = true;
	old.systems[0].fields.noReg = false;
	const { file } = send(base, encode(old), false);
	const m = decode(file);
	assert.equal(m.systems[0].tx, false);
	assert.equal(m.systems[0].fields.noReg, true);
});
test("a changed or unidentified radio clears the merge association", async () => {
	const S = { areaSource: {} }, c = { image: {}, uid: "old", transport: { async who() { return "new"; } } };
	const code = app.slice(app.indexOf("async function onLine("), app.indexOf("// The offer to convert a format N"));
	await runInNewContext(code + "onLine(c)", { S, c, sizedRadio() {}, diag: { note() {} } });
	assert.equal(S.areaSource, null);
});

test("multisite roaming survives file import and write preparation with receive-only permissions", () => {
	for (const roamDbm of [-128, -100, 0]) {
		const model = decode(fixture()), system = model.systems[0];
		system.ownId = 0;
		system.fields.roamDbm = roamDbm;
		system.fields.planOnly = false;
		system.entries = Array.from({ length: 6 }, (_, i) => ({ cls: 1, group: i, rfss: 1, site: i + 1 }));
		for (let i = 0; i < 32; i++) system.entries.push({
			cls: 0, group: i % 6, control: true, rxHz: 440000000 + i * 12500, txHz: 0, iden: 0, chanNo: 0,
		});
		const base = encode(model), expected = decode(base);
		const actual = decode(send(base, CodeplugImage.blank(), false).file);
		assert.deepEqual(actual.systems, expected.systems);
		assert.equal(actual.systems[0].entries.length, 38);
		assert.equal(actual.systems[0].fields.roamDbm, roamDbm);
		assert.equal(actual.systems[0].fields.planOnly, false);
		assert.equal(actual.systems[0].tx, false);
		assert.equal(actual.systems[0].ownId, 0);
		assert.equal(actual.systems[0].fields.noReg, true);
		assert.equal(actual.channels[0].rxOnly, true);
		assert.equal(actual.channels[0].tagTx, false);
	}
});

test("a NAC conflict can be reported without rewriting the original or attaching an unrelated YAML base", () => {
	const img = fixture(), entries = decodeArea(img.bytes).entries;
	entries.push({ key: MODE_KEY.secret + 7, value: Uint8Array.of(1, 2, 3) },
		{ key: MODE_KEY.entry, value: Uint8Array.of(0, 1, 0, 0, 1, 7, 0x93, 0x82) },
		{ key: MODE_KEY.entry + 1, value: Uint8Array.of(0, 0, 0, 1, ...new Uint8Array(11), 0x80) });
	putArea(img.bytes, entries);
	const model = decode(img), system = model.systems[0], raw = system.raw;
	const code = app.slice(app.indexOf("function reportCodeplug("), app.indexOf("async function start("));
	const file = () => runInNewContext(code + "reportFiles()[0]", {
		S: { model }, migrationIssue, withoutSecrets, encode, TextEncoder, saveBytes: (image) => image.bytes,
		t: (key, p) => p ? key + " " + p.values : key,
	});
	assert.throws(() => encode(model), /p25_nac_conflict/);
	assert.equal(file().name, "codeplug-original.bin");
	const expected = img.bytes.slice();
	withoutSecrets(expected);
	assert.deepEqual(file().data(), expected);
	assert.equal(countSecrets(img.bytes), 1);
	system.raw = null;
	assert.equal(file().name, "codeplug-problem.txt");
	assert.equal(new TextDecoder().decode(file().data()), "editor.problem.p25_nac_conflict 293, 000");
	system.raw = raw;
	system.entries[0].nac = 0;
	assert.equal(file().name, "codeplug-edited.bin");
	assert.equal(countSecrets(file().data()), 0);
});

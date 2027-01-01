// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Which names count as valid when a codeplug's layout is detected (docs/spec/codeplug-stock-tyt.md 2, step 1): the
// firmware's rule, name_field_ok() in core/codeplug/codeplug.c, and what follows from it wherever a file or a radio is
// classified. The last test asks the firmware's own code, through tests/host/cpsSim.

import { test } from "node:test";
import assert from "node:assert/strict";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { classify, latinName, openfwEvidence } from "../static/js/codeplug/detect.js";
import { CodeplugImage, CODEPLUG_SPAN, TFTP_SIZE } from "../static/js/codeplug/image.js";
import { empty, encode, decode, newChannel, newContact } from "../static/js/codeplug/model.js";
import { CH_SIZE, GENERAL, channelAddr } from "../static/js/codeplug/records.js";
import { STOCK, RDT_HEADER } from "../static/js/codeplug/stock_tyt.js";
import { CpsSerial } from "../static/js/codeplug/transport.js";
import { FakeCpsRadio } from "../static/js/codeplug/fakecps.js";
import { decodeArea, putArea, KEY } from "../static/js/codeplug/kv.js";
import { MODE_KEY } from "../static/js/codeplug/channelmodes.js";
import { openFile, saveBytes, tftpBytes } from "../static/js/editor/files.js";
import { makeBundle, openBundle } from "../static/js/flasher/backup.js";
import { targets } from "../static/js/flasher/restore.js";
import { convertersFor } from "../static/js/flasher/codeplug.js";
import { stockLayoutOf, writeConverted } from "../static/js/flasher/migrate.js";
import { Stock, uv380 } from "./stockfix.mjs";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const fx = JSON.parse(readFileSync(join(DIR, "codeplug.json"), "utf8"));

// A field of len bytes: the given bytes, then the padding
const field = (bytes, len = 16, pad = 0xFF) => {
	const b = new Uint8Array(len).fill(pad);
	b.set(bytes);
	return b;
};
const utf8 = (s) => [...new TextEncoder().encode(s)];
const ascii = (s) => [...s].map((c) => c.charCodeAt(0));
const ok = (bytes, len = 16, pad = 0xFF) => latinName(field(bytes, len, pad), 0, len).ok;
const hex = (bytes) => [...bytes].map((x) => x.toString(16).padStart(2, "0")).join(" ");

const VALID = [
	["ASCII", ascii("Simplex 1")],
	["a full field of ASCII", ascii("ABCDEFGHIJKLMNOP")],
	["simplified Chinese", utf8("北京中继")],
	["traditional Chinese", utf8("臺灣轉發")],
	["Chinese and English", utf8("BJ中继 1")],
	["five characters and a letter fill the field", utf8("北京中继台A")],
	["Latin-1", [0x43, 0x61, 0x66, 0xE9]],
	["Latin-1 beside Chinese", [0x43, 0x61, 0x66, 0xE9, ...utf8("中"), 0xB0]],
	["a lead byte before a space", [0xE0, 0x20, 0x6C, 0x61]],
	["the ends of the Latin-1 range", [0xA0, 0xFE]],
	["a lead byte at the end of the field", [...ascii("ABCDEFGHIJKLMNO"), 0xE4]],
	["a lead and one continuation at the end of the field", [...ascii("ABCDEFGHIJKLMN"), 0xE4, 0xB8]],
	["a sequence cut by the end of the text", [0xE4, 0xB8]],
	["U+0800, the first that is not overlong", [0xE0, 0xA0, 0x80]],
	["U+FFFF", [0xEF, 0xBF, 0xBF]],
	["a surrogate, which the firmware doesn't single out", [0xED, 0xA0, 0x80]],
	["an overlong sequence whose bytes are all valid alone", [0xE0, 0x80, 0x80]],
	...[0x80, 0x81, 0x82, 0x83, 0x84, 0x85].map((c) => [`glyph byte ${c.toString(16)}`, [0x58, c]]),
];
const INVALID = [
	...Array.from({ length: 0x1F }, (_, i) => [`control byte ${i + 1}`, [0x41, i + 1]]),
	["control byte 7f", [0x41, 0x7F]],
	...Array.from({ length: 0x1A }, (_, i) => [`stray byte ${(0x86 + i).toString(16)}`, [0x41, 0x86 + i]]),
	["a continuation after a whole character", [0xE4, 0xB8, 0xAD, 0x8B]],
	["an overlong sequence with a stray byte", [0xE0, 0x9F, 0xBF]],
	["a sequence cut before its last byte", [0xE4, 0x90]],
	["a sequence cut at the end of the field", [...ascii("ABCDEFGHIJKLMN"), 0xE4, 0x90]],
	["a lead byte with one continuation, then a letter", [0xE4, 0x90, 0x41]],
	["a four-byte sequence", utf8("😀")],
	["text after a 0x00", [0x4F, 0x4B, 0x00, 0x58]],
	["text after a 0xFF", [0x4F, 0x4B, 0xFF, 0x58]],
	["a character after the end", [0x4F, 0x4B, 0x00, ...utf8("中")]],
	["text after an empty name", [0x00, 0x58]],
	["a UTF-16 name", [0x41, 0x00, 0x42, 0x00]],
	["a UTF-16 Chinese name", [0x17, 0x53, 0xAC, 0x4E]],
];

test("latinName: the names the firmware accepts", () => {
	for (const [what, bytes] of VALID) assert.equal(ok(bytes), true, what);
	assert.equal(ok(ascii("OK"), 16, 0x00), true, "0x00 padding");
	assert.equal(ok([0x4F, 0x4B, 0x00, 0xFF, 0x00]), true, "mixed padding");
	assert.equal(latinName(field(utf8("BJ中继")), 0, 16).text, "BJ中继");
	assert.equal(latinName(field([0x41, 0x80]), 0, 16).text, "A…");
});

test("latinName: the names the firmware refuses", () => {
	for (const [what, bytes] of INVALID) assert.equal(ok(bytes), false, what);
});

test("latinName: an empty field is valid and has no text", () => {
	for (const pad of [0x00, 0xFF]) assert.deepEqual(latinName(field([], 16, pad), 0, 16), { text: "", ok: true });
});

test("latinName: a sequence counts only when it lies inside the name, wherever the field is", () => {
	const at = (bytes, len) => {
		const b = new Uint8Array(64).fill(0x41);
		b.set(bytes, 32 + len - 2);	// the third byte is the first one after the field
		return latinName(b, 32, len).ok;
	};
	for (const len of [8, 16]) {
		assert.equal(at([0xE4, 0xB8, 0xAD], len), true);
		assert.equal(at([0xE4, 0x90, 0xAD], len), false);
	}
});

// --- Whole codeplugs ---

const CHINESE = ["北京中继", "上海中继", "臺灣轉發", "BJ中继 1"];
const GLYPHS = ["Köln …", "A → B", "Café", "⤒ up"];

// A codeplug whose every record has one of the names
function build(names, general = { dmrId: 4600001, radioName: "BD1ABC" }) {
	const m = empty();
	Object.assign(m.general, general);
	names.forEach((name, i) => {
		m.contacts.push(newContact({ number: i + 1, name, id: 46001 + i }));
		m.channels.push(newChannel({ number: i + 1, name }));
	});
	m.rxLists.push({ number: 1, name: names[0], contacts: m.contacts.slice() });
	m.zones.push({ name: names[0], channels: m.channels.slice(), slot: null });
	return m;
}
const namesOf = (m) => ["channels", "contacts", "rxLists", "zones"].map((t) => m[t].map((x) => x.name));
const backup = (data, kind = "rfoundry") => makeBundle(
	{ radio: { board: "r1", name: "Radio 1" }, firmware_now: { kind }, firmware_before: { kind: "rfoundry" } },
	[{ file: "spi-flash.bin", what: "spi-flash", addr: 0, data, complete: true }]);

for (const [what, names] of [["Chinese names", CHINESE], ["the font's glyphs and Latin-1", GLYPHS], ["ASCII names", ["Beijing", "Shanghai"]]]) {
	test(`a codeplug with ${what}: saved, opened again, from a backup, restored and converted`, async () => {
		const m = build(names), img = encode(m), saved = saveBytes(img);
		assert.deepEqual(classify(saved), { layout: "openfw", good: 2 * names.length + 3, bad: 0 });

		const same = (f) => {
			assert.equal(f.kind, "image");
			assert.deepEqual(f.image.bytes.subarray(0, CODEPLUG_SPAN), img.bytes.subarray(0, CODEPLUG_SPAN));
			assert.deepEqual(decode(f.image), decode(img));
			assert.deepEqual(namesOf(decode(f.image)), namesOf(m));
		};
		same(await openFile("codeplug.bin", saved));
		const usb = await openFile("codeplug.bin", tftpBytes(img));
		assert.deepEqual([usb.kind, usb.image && namesOf(decode(usb.image))], ["image", namesOf(m)]);

		const zip = await backup(saved);
		same(await openFile("backup.zip", zip));
		assert.deepEqual(targets(await openBundle(zip)), ["codeplug"]);
		const out = await convertersFor("rfoundry-backup").find((c) => c.id === "backup-to-image").convert(zip, "backup.zip");
		assert.deepEqual(out.data, img.bytes.subarray(0, CODEPLUG_SPAN));
	});
}

test("the radio name's field follows the same rule, in 8 bytes", () => {
	const evidence = (bytes) => {
		const b = encode(build(["Beijing"])).bytes;
		b.set(field(bytes, 8), GENERAL);
		return openfwEvidence(b);
	};
	const all = evidence(ascii("BD1ABC"));
	assert.equal(all.bad, 0);
	assert.deepEqual(evidence(utf8("北京")), all);
	assert.deepEqual(evidence([...ascii("ABCDEF"), 0xE4, 0xB8]), all);
	assert.deepEqual(evidence([]), { good: all.good - 1, bad: 0 });	// no name: neither good nor bad
	assert.deepEqual(evidence([0x41, 0x07]), { good: all.good - 1, bad: 1 });
	assert.deepEqual(evidence([...ascii("ABCDEF"), 0xE4, 0x90]), { good: all.good - 1, bad: 1 });
});

const RADIOS = [{ id: "r1", codeplug: { base: 0x700000, end: 0xF00000, names: ["Radio 1", "r1"] } }];

test("writeConverted: asks before it replaces a codeplug with Chinese names, and counts one it wrote", async () => {
	const mine = encode(build(CHINESE));
	const image = encode(build(["臺灣轉發"]));
	const conv = { image, counts: { channels: 1, contacts: 1, rxLists: 1, zones: 1 }, notes: [] };
	const install = async (answer) => {
		const radio = new FakeCpsRadio({ board: "Radio 1", base: 0x700000, end: 0xF00000, image: mine.bytes, cable: true });
		const asked = [];
		const r = await writeConverted(new CpsSerial(radio.stream(), { cable: true }), RADIOS, conv, { ask: async (now) => (asked.push(now.channels), answer) });
		return { asked, r, writes: radio.writes.length };
	};
	const no = await install(false);
	assert.deepEqual([no.asked, no.r.written, no.writes], [[CHINESE.length], false, 0]);
	const yes = await install(true);
	assert.deepEqual([yes.asked, yes.r.written, yes.r.ok, yes.r.have], [[CHINESE.length], true, true, conv.counts]);
});

test("writeConverted: the radio's own keys stay, the old codeplug's records go, and the check passes", async () => {
	const mine = encode(build(CHINESE));
	const tone = { key: KEY.callEndTone, value: new Uint8Array([1]) };
	putArea(mine.bytes, [tone, { key: MODE_KEY.tag + 0, value: new Uint8Array([1, 2, 3, 4, 5]) }]);
	const image = encode(build(["臺灣轉發"]));
	assert.equal(decodeArea(image.bytes).state, "empty");
	const conv = { image, counts: { channels: 1, contacts: 1, rxLists: 1, zones: 1 }, notes: [] };
	const radio = new FakeCpsRadio({ board: "Radio 1", base: 0x700000, end: 0xF00000, image: mine.bytes, cable: true });
	const r = await writeConverted(new CpsSerial(radio.stream(), { cable: true }), RADIOS, conv);
	assert.deepEqual([r.written, r.ok, r.have], [true, true, conv.counts]);
	assert.deepEqual(decodeArea(radio.spi.subarray(0x700000)), { state: "valid", entries: [tone] });
});

test("a codeplug with Chinese names wins over the stock bytes it hasn't overwritten", async () => {
	const m = build(CHINESE);
	const both = uv380().b;
	both.set(encode(m).bytes);
	assert.equal(classify(both).layout, "openfw");
	assert.equal(stockLayoutOf(both), null);
	const f = await openFile("spi-flash.bin", both);
	assert.deepEqual([f.kind, f.image && namesOf(decode(f.image))], ["image", namesOf(m)]);
});

// --- Other layouts stay what they are ---

// The two TYT families: one whose tables reach past RadioFoundry's codeplug span, and the 256 KB one
const WIDE = Object.keys(STOCK).find((k) => STOCK[k].size > CODEPLUG_SPAN);
const SMALL = Object.keys(STOCK).find((k) => STOCK[k].size === 0x40000);
const STOCK_NAMES = ["北京中继", "臺灣轉發", "Köln Süd", "Café à la", "Repeater", "…→…"];

// Every channel, contact, list and zone of a stock TYT codeplug in use
function fullStock(format, size) {
	const s = new Stock(format, size), L = s.L, name = (i) => STOCK_NAMES[i % STOCK_NAMES.length];
	s.general({ name: "北京", id: 4600001, boot1: "你好", boot2: "Café" });
	for (let i = 1; i <= L.nChannels; i++) s.channel(i, { name: name(i), mode: i & 1 ? "fm" : "dmr", rx: 430000000 + 12500 * (i % 800) });
	for (let i = 1; i <= L.nContacts; i++) s.contact(i, { name: name(i), id: i, type: "group" });
	for (let i = 1; i <= L.nLists; i++) s.list(i, name(i), [1, 2, 3]);
	for (let i = 1; i <= L.nZones; i++) s.zone(i, name(i), [1, 2, 3]);
	return s.b;
}

test("classify: stock TYT codeplugs with every record in use and UTF-16 names of any script", () => {
	assert.equal(classify(fullStock(WIDE, 0x1000000)).layout, WIDE);
	const md = fullStock(SMALL);
	assert.equal(classify(md).layout, SMALL);
	const dump = new Uint8Array(0x1000000).fill(0xFF);
	dump.set(md);
	assert.equal(classify(dump).layout, SMALL);
	const rdt = new Uint8Array(RDT_HEADER + STOCK[SMALL].size + 16);	// a CPS file: its header, the codeplug, its end
	rdt.set(md, RDT_HEADER);
	assert.equal(classify(rdt).layout, SMALL);
});

test("classify: back on stock, the stock codeplug wins over leftover records with Chinese names", () => {
	const m = empty();
	Object.assign(m.general, { dmrId: 4600001, radioName: "BD1ABC" });
	for (let n = 1; n <= 140; n++) m.channels.push(newChannel({ number: n, name: `中继${n}` }));
	const back = encode(m).bytes.slice(0, CODEPLUG_SPAN);
	const md = new Stock(SMALL);
	md.general({ name: "北京", id: 4600001 });
	md.channel(1, { name: "北京中继", mode: "fm", rx: 146520000 });
	back.fill(0xFF, 0, 0x2000);
	back.set(md.b.subarray(0x2000), 0x2000);
	const ev = openfwEvidence(back);
	assert.ok(ev.good > 0 && ev.bad * 4 <= ev.good, "the leftover records count as good");
	assert.equal(classify(back).layout, SMALL);
});

test("classify: a blank codeplug stays blank, and invalid names stay unknown", () => {
	assert.equal(classify(CodeplugImage.blank().bytes).layout, "blank");
	const img = encode(build(CHINESE));
	for (let n = 1; n <= CHINESE.length; n++) img.bytes.set([0x41, 0x90], channelAddr(n));
	assert.deepEqual(classify(img.bytes), { layout: "unknown", good: 7, bad: 4 });
});

// A repeatable generator (xorshift32)
function rng(seed) {
	let x = seed;
	return () => {
		x ^= x << 13;
		x ^= x >>> 17;
		x ^= x << 5;
		return x >>> 0;
	};
}

test("classify: random data is never a RadioFoundry codeplug", () => {
	for (let seed = 1; seed <= 20; seed++) {
		const next = rng(seed * 0x9E3779B1), b = new Uint8Array(CODEPLUG_SPAN);
		for (let i = 0; i < b.length; i++) b[i] = next() >>> 24;
		assert.equal(classify(b).layout, "unknown", `seed ${seed}`);
	}
});

test("classify: a codeplug cut anywhere is read without a fault", () => {
	const b = encode(build(CHINESE)).bytes;
	for (const n of [0, 1, GENERAL + 7, GENERAL + 12, channelAddr(1) + 1, channelAddr(2) + CH_SIZE, 0x8030, 0x20000, TFTP_SIZE - 1]) {
		const { layout, bad } = classify(b.subarray(0, n));
		assert.ok(["blank", "openfw"].includes(layout), `${n} bytes: ${layout}`);
		assert.equal(bad, 0, `${n} bytes`);
	}
	assert.equal(classify(b.subarray(0, TFTP_SIZE)).layout, "openfw");
});

// --- The firmware's own decision ---

test("latinName agrees with the firmware (cpsSim) on a codeplug's only channel", () => {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-detect-"));
	try {
		const m = empty();
		m.channels.push(newChannel({ number: 1, name: "X", rxHz: 433450000 }));
		const img = encode(m).bytes, file = join(d, "image.bin");
		const next = rng(0x5EED), POOL = [0x00, 0xFF, 0x20, 0x41, 0x7E, 0x7F, 0x80, 0x85, 0x86, 0x9F, 0xA0, 0xBF, 0xC3, 0xE0, 0xE4, 0xEF, 0xF0, 0xFE];
		const random = Array.from({ length: 60 }, () => ["random", Array.from({ length: 1 + next() % 5 }, () => POOL[next() % POOL.length])]);
		let good = 0;
		const cases = [...VALID, ...INVALID, ["an empty name", []], ...random];
		for (const [what, bytes] of cases) {
			const name = field(bytes);
			img.set(name, channelAddr(1));
			writeFileSync(file, img);
			const r = spawnSync(fx.cpssim, ["--image", file, "--list"], { encoding: "latin1" });
			assert.equal(r.status, 0, r.stderr);
			// a codeplug that fails the rule is shown as the built-in one, without this channel; an empty name fails too
			const taken = r.stdout.includes("rx 433450000 ");
			const n = latinName(name, 0, 16);
			assert.equal(n.ok && n.text !== "", taken, `${what}: ${hex(name)}`);
			good += taken;
		}
		assert.ok(good > 0 && good < cases.length);
	} finally {
		rmSync(d, { recursive: true, force: true });
	}
});

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The files that carry a RadioFoundry codeplug (docs/dev/codeplug-editor.md "Codeplug files"), for every radio in the
// registry: what the editor saves, codeplug.bin, a dump of the data flash and an installer backup. The editor and the
// Tools page must agree on each. Every codeplug here is made up; no radio's data.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { locate, codeplugPlaces } from "../static/js/codeplug/detect.js";
import { empty, encode, decode, newChannel } from "../static/js/codeplug/model.js";
import { CodeplugImage, CODEPLUG_SPAN, TFTP_SIZE } from "../static/js/codeplug/image.js";
import { write as writeIddb, readHeader } from "../static/js/codeplug/iddb.js";
import { openFile, saveBytes, tftpBytes } from "../static/js/editor/files.js";
import { makeBundle } from "../static/js/flasher/backup.js";
import { detect, convertersFor } from "../static/js/flasher/codeplug.js";
import { uv380 } from "./stockfix.mjs";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const RADIOS = JSON.parse(readFileSync(join(DIR, "radios.json"), "utf8")).radios;
const MAPPED = RADIOS.filter((r) => r.codeplug);
// the radios whose memory chip is addressed directly, so a dump of it holds the codeplug at its address. An SPI NAND
// behind a sector map (backup.spi_size 0) doesn't
const FLAT = MAPPED.filter((r) => r.backup.spi_size > 0);
const ELSEWHERE = FLAT.filter((r) => r.codeplug.base > 0);
const NAMES = ["Made Up 1", "Made Up 2"];

// A codeplug with two channels and, with users, a DMR ID database of that many records
function codeplug({ users = 0, format = "N" } = {}) {
	const m = empty();
	for (const [i, name] of NAMES.entries()) m.channels.push({ ...newChannel(m), number: i + 1, name });
	const image = encode(m);
	if (users) writeIddb(image, Array.from({ length: users }, (_, i) => ({ id: 1000001 + i, text: `N${(i * 7919) % 99991}CALL ${(i * 104729).toString(36)}` })), { format });
	return image;
}
const big = (format) => codeplug({ users: 40000, format });

function dumpOf(radio, image, size = radio.backup.spi_size) {
	const d = new Uint8Array(size).fill(0xFF);
	const { base, end } = radio.codeplug;
	d.set(image.bytes.subarray(0, Math.min(end, size) - base), base);
	return d;
}
const names = (image) => decode(image).channels.map((c) => c.name);
const yamlOf = async (bytes) => {
	const f = detect(bytes, "x.bin", RADIOS);
	assert.equal(f?.id, "openfw-image");
	return new TextDecoder().decode((await convertersFor(f.id)[0].convert(bytes, "x.bin", RADIOS)).data);
};
// the editor opens it as a RadioFoundry codeplug with the two channels, and the Tools page converts the same ones
async function opens(bytes, what) {
	const f = await openFile("x.bin", bytes, { radios: RADIOS });
	assert.equal(f.kind, "image", what);
	assert.deepEqual(names(f.image), NAMES, what);
	const yaml = await yamlOf(bytes);
	for (const n of NAMES) assert.ok(yaml.includes(n), `${what}: ${n} in the YAML`);
	return f;
}
const backup = (radio, kind, what, data) => makeBundle({ radio: { board: radio.id, name: radio.name }, firmware_now: { kind } },
	[{ file: "data.bin", what, addr: 0, data, complete: true }]);
// the bundle part an installer saves this radio's memory chip in
const partOf = (radio) => (radio.flash.backend === "c7000-stub" ? "c7000-data" : "spi-flash");

test("the registry has radios of each kind these tests cover", () => {
	assert.ok(FLAT.some((r) => r.codeplug.base === 0));
	assert.ok(new Set(ELSEWHERE.map((r) => r.codeplug.base)).size >= 2);
	assert.ok(MAPPED.length > FLAT.length);
});

test("a saved codeplug opens on both pages whatever the size of its ID database", async () => {
	for (const [what, image] of [["no database", codeplug()], ["a small one", codeplug({ users: 50 })], ["format N", big("N")], ["format C", big("C")]]) {
		const file = saveBytes(image);
		assert.equal(file.length > CODEPLUG_SPAN, what.startsWith("format"), `${what}: the size the test is about`);
		const f = await opens(file, what);
		assert.deepEqual(readHeader(f.image.bytes)?.count, readHeader(image.bytes)?.count, `${what}: the database stays whole`);
	}
});

test("codeplug.bin for USB network mode opens on both pages, with and without an ID database", async () => {
	assert.equal(tftpBytes(codeplug()).length, TFTP_SIZE);
	await opens(tftpBytes(codeplug()), "codeplug.bin");
	await opens(tftpBytes(big("C")), "codeplug.bin with a database");
});

test("an empty codeplug as saved opens on both pages", async () => {
	for (const file of [saveBytes(encode(empty())), tftpBytes(encode(empty()))]) {
		assert.equal((await openFile("x.bin", file, { radios: RADIOS })).kind, "image");
		assert.equal(detect(file, "x.bin", RADIOS)?.id, "openfw-image");
	}
});

test("a dump of any radio's memory chip opens at the address that radio keeps its codeplug", async () => {
	for (const r of FLAT) {
		const image = codeplug({ users: 50 });
		const f = await opens(dumpOf(r, image), r.id);
		assert.equal(readHeader(f.image.bytes).count, 50, r.id);
	}
});

test("what follows the codeplug's room in a dump stays out of the image", async () => {
	for (const r of ELSEWHERE.filter((x) => x.codeplug.end - x.codeplug.base < CODEPLUG_SPAN)) {
		const d = dumpOf(r, codeplug());
		d.fill(0x5A, r.codeplug.end);
		const { image } = await openFile("x.bin", d, { radios: RADIOS });
		assert.ok(image.bytes.subarray(r.codeplug.end - r.codeplug.base).every((x) => x === 0xFF), r.id);
	}
});

test("a backup taken on RadioFoundry opens on both pages for every radio with a flat memory chip", async () => {
	const toImage = convertersFor("rfoundry-backup")[0];
	for (const r of FLAT) {
		const zip = await backup(r, "rfoundry", partOf(r), dumpOf(r, codeplug()));
		const f = await openFile("backup.zip", zip, { radios: RADIOS });
		assert.deepEqual([f.kind, f.board, names(f.image)], ["image", r.id, NAMES], r.id);
		const out = await toImage.convert(zip, "backup.zip", RADIOS);
		assert.equal(out.name, `codeplug-${r.id}.bin`);
		assert.deepEqual(names(CodeplugImage.from(out.data)), NAMES, r.id);
	}
});

test("a backup without the radio's codeplug is refused, never opened as an empty one", async () => {
	for (const r of ELSEWHERE) {
		for (const data of [new Uint8Array(r.codeplug.base).fill(0xFF), new Uint8Array(r.backup.spi_size).fill(0xFF)]) {
			const zip = await backup(r, "rfoundry", partOf(r), data);
			await assert.rejects(openFile("backup.zip", zip, { radios: RADIOS }), (e) => e.code === "backup_no_codeplug", r.id);
			await assert.rejects(convertersFor("rfoundry-backup")[0].convert(zip, "backup.zip", RADIOS), (e) => e.code === "no_spi", r.id);
		}
	}
	// a NAND's dump holds it behind the sector map
	for (const r of MAPPED.filter((x) => !FLAT.includes(x))) {
		for (const what of ["nand", "c7000-nand"]) {
			const zip = await backup(r, "rfoundry", what, codeplug().bytes);
			await assert.rejects(openFile("backup.zip", zip, { radios: RADIOS }), (e) => e.code === "backup_no_codeplug", r.id);
		}
	}
});

test("a file with no codeplug in it is refused by both pages, never opened as an empty one", async () => {
	let x = 7;
	const noise = new Uint8Array(0x363000).map(() => (x = (x * 1103515245 + 12345) >>> 0) >>> 24);
	for (const [what, b] of [["an erased 16 MB chip", new Uint8Array(0x1000000).fill(0xFF)], ["an erased 2 MB chip", new Uint8Array(0x200000).fill(0xFF)],
		["zeros", new Uint8Array(0x300000)], ["noise", noise]]) {
		assert.equal(detect(b, "x.bin", RADIOS), null, what);
		const f = await openFile("x.bin", b, { radios: RADIOS }).catch((e) => e);
		assert.ok(f.code === "unknown_file" || f.kind === "foreign", what);
	}
});

test("a stock codeplug of a radio with its codeplug at 0 is never passed over for bytes further on", () => {
	const d = new Uint8Array(0x1000000).fill(0xFF), stock = uv380().b;
	const past = codeplugPlaces(RADIOS).filter((p) => p.base >= stock.length);
	assert.ok(past.length);
	for (const { base } of past) d.set(codeplug().bytes, base);
	d.set(stock);
	assert.deepEqual([locate(d, codeplugPlaces(RADIOS)).layout, locate(d, codeplugPlaces(RADIOS)).base], ["tyt-uv380", 0]);
});

test("with records at two addresses, the codeplug with the most of them is the one opened", async () => {
	const stray = empty();
	stray.channels.push({ ...newChannel(stray), number: 1, name: "Stray" });
	const bases = codeplugPlaces(RADIOS).map((p) => p.base), last = bases.at(-1);
	for (const [real, other] of [[0, last], [last, 0]]) {
		const d = new Uint8Array(0x1000000).fill(0xFF);
		d.set(encode(stray).bytes, other);
		d.set(codeplug().bytes, real);
		await opens(d, `at 0x${real.toString(16)}, a stray record at 0x${other.toString(16)}`);
	}
});

test("codeplugPlaces: each address in the registry once, the named radio's alone, address 0 without a registry", () => {
	const all = codeplugPlaces(RADIOS);
	assert.equal(new Set(all.map((p) => p.base)).size, all.length);
	assert.deepEqual(new Set(all.map((p) => p.base)), new Set([0, ...MAPPED.map((r) => r.codeplug.base)]));
	for (const r of MAPPED) assert.deepEqual(codeplugPlaces(RADIOS, r.id), [{ base: r.codeplug.base, end: r.codeplug.end }]);
	assert.deepEqual(codeplugPlaces([]).map((p) => p.base), [0]);
	assert.deepEqual(codeplugPlaces(RADIOS, "no-such-board"), all);
});

test("without the registry a saved codeplug still opens on both pages", async () => {
	const file = saveBytes(big("C"));
	assert.equal(detect(file, "x.bin")?.id, "openfw-image");
	assert.deepEqual(names((await openFile("x.bin", file)).image), NAMES);
});

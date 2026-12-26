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
import { newSystem } from "../static/js/codeplug/channelmodes.js";
import { channelAddr } from "../static/js/codeplug/records.js";
import { write as writeIddb, readHeader, extent } from "../static/js/codeplug/iddb.js";
import { openFile, saveBytes, tftpBytes } from "../static/js/editor/files.js";
import { makeBundle } from "../static/js/flasher/backup.js";
import { detect, convertersFor, CONVERTERS } from "../static/js/flasher/codeplug.js";
import { zip as makeZip } from "../static/js/flasher/zip.js";
import { STOCK } from "../static/js/codeplug/stock_tyt.js";
import { uv380, Stock } from "./stockfix.mjs";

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
// the first part of such a dump, with the whole codeplug in it: quicker to pack in a backup
const startOf = (radio, image) => dumpOf(radio, image, Math.min(radio.backup.spi_size, radio.codeplug.base + CODEPLUG_SPAN));
// Equal bytes. Never deepEqual on these: its report of a difference in a megabyte takes gigabytes of memory
function sameBytes(got, want, what) {
	assert.equal(got.length, want.length, `${what}: length`);
	if (Buffer.from(got.buffer, got.byteOffset, got.length).equals(want)) return;
	assert.fail(`${what}: differs from 0x${got.findIndex((x, i) => x !== want[i]).toString(16)} on`);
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
	// a radio that runs RadioFoundry is saved as spi-flash whatever its backend (backup.js)
	for (const [r, part] of FLAT.flatMap((x) => [...new Set([partOf(x), "spi-flash"])].map((p) => [x, p]))) {
		const zip = await backup(r, "rfoundry", part, startOf(r, codeplug()));
		const f = await openFile("backup.zip", zip, { radios: RADIOS });
		assert.deepEqual([f.kind, f.board, names(f.image)], ["image", r.id, NAMES], r.id);
		const out = await toImage.convert(zip, "backup.zip", RADIOS);
		assert.equal(out.name, `codeplug-${r.id}.bin`);
		assert.deepEqual(names(CodeplugImage.from(out.data)), NAMES, r.id);
	}
});

test("the radio's own settings, which can hold keys, stay out of what a dump or a backup of any radio gives", async () => {
	for (const r of FLAT) {
		const d = startOf(r, codeplug());
		d.fill(0x5A, r.codeplug.base + 0x11000, r.codeplug.base + 0x1B000);
		const zip = await backup(r, "rfoundry", partOf(r), d);
		const got = [["dump", (await openFile("x.bin", d, { radios: RADIOS })).image.bytes], ["backup", (await openFile("b.zip", zip, { radios: RADIOS })).image.bytes]];
		for (const c of convertersFor("rfoundry-backup")) got.push([c.id, (await c.convert(zip, "b.zip", RADIOS)).data]);
		for (const [what, b] of got) assert.ok(b.subarray(0x11000, 0x1B000).every((x) => x === 0xFF), `${r.id} ${what}`);
	}
});

test("a backup's keys: left out, or only the codeplug's own, at whatever address the radio keeps it", async () => {
	const [without, withKeys] = convertersFor("rfoundry-backup"), key = (hex) => Buffer.from(hex.repeat(8), "hex");
	const own = "5E6F7A8B", left = "A1B2C3D4";
	const m = decode(codeplug()), s = newSystem(m, 5, "Club AES");
	s.trafficKeys = [{ id: 1, key: own.repeat(8) }];
	m.systems.push(s);
	for (const r of FLAT) {
		const d = startOf(r, encode(m));
		d.set(key(left), r.codeplug.base + 0x5400);	// another firmware's, in a part with no field
		d.set(key(left), r.codeplug.base + 0x11400);	// the radio's own settings
		const zip = await backup(r, "rfoundry", partOf(r), d);
		for (const [c, held] of [[without, false], [withKeys, true]]) {
			const out = Buffer.from((await c.convert(zip, "b.zip", RADIOS)).data);
			assert.deepEqual([out.includes(key(own)), out.includes(key(left))], [held, false], `${r.id} ${c.id}`);
		}
	}
});

test("a backup whose codeplug can't be read says so, whatever its address", async () => {
	const image = codeplug();
	for (const n of [1, 2]) image.bytes[channelAddr(n)] = 0x01;	// no name has this byte
	for (const r of FLAT) {
		const zip = await backup(r, "rfoundry", partOf(r), startOf(r, image));
		const f = await openFile("b.zip", zip, { radios: RADIOS });
		assert.deepEqual([f.kind, f.format], ["foreign", "unknown"], r.id);
		await assert.rejects(convertersFor("rfoundry-backup")[0].convert(zip, "b.zip", RADIOS), (e) => e.code === "unknown_layout", r.id);
	}
});

test("a backup without the radio's codeplug is refused, never opened as an empty one", async () => {
	for (const r of FLAT) {
		const erased = startOf(r, { bytes: new Uint8Array(0) });
		for (const [what, data] of [[partOf(r), erased], ["spi-flash", erased], ["spi-flash", new Uint8Array(erased.length)],
			...(r.codeplug.base ? [[partOf(r), new Uint8Array(r.codeplug.base).fill(0xFF)]] : [])]) {
			const zip = await backup(r, "rfoundry", what, data);
			await assert.rejects(openFile("backup.zip", zip, { radios: RADIOS }), (e) => e.code === "backup_no_codeplug", r.id);
			await assert.rejects(convertersFor("rfoundry-backup")[0].convert(zip, "backup.zip", RADIOS), (e) => ["no_spi", "no_codeplug"].includes(e.code), r.id);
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

test("a backup taken on the stock firmware never gives an old RadioFoundry codeplug", async () => {
	for (const r of ELSEWHERE.filter((x) => partOf(x) === "c7000-data")) {
		for (const kind of ["stock", "unknown"]) {
			const zip = await backup(r, kind, "c7000-data", startOf(r, codeplug()));
			await assert.rejects(openFile("backup.zip", zip, { radios: RADIOS }), (e) => e.code === "backup_no_codeplug", `${r.id} ${kind}`);
		}
		const both = startOf(r, codeplug()), stock = uv380().b;
		if (r.codeplug.base < stock.length) continue;
		both.set(stock);
		const f = await openFile("backup.zip", await backup(r, "stock", "c7000-data", both), { radios: RADIOS });
		assert.deepEqual([f.kind, f.from], ["converted", "tyt-uv380"], r.id);
	}
});

test("a codeplug that holds only settings opens from a dump and a backup of every radio", async () => {
	const only = {
		"radio name": (m) => { m.general.radioName = "MADEUP"; },
		"DMR ID": (m) => { m.general.dmrId = 1234567; },
		"boot text": (m) => { m.general.bootLine1 = "Made up"; },
		"tone setting": (m) => { m.general.callEndTone = false; },
		"APRS record": (m) => { m.aprs.push({ number: 1, name: "Made up", ssid: 7, lat: null, lon: null, via1: "", via1Ssid: 0, via2: "", via2Ssid: 0, symbolTable: 0, symbol: 0, comment: "" }); },
		"VFO channel": (m) => { m.vfo[0] = { ...newChannel(m), name: "VFO A" }; },
		"DTMF contact": (m) => { m.dtmfContacts.push({ number: 1, name: "Gate", code: "123" }); },
	};
	const images = Object.entries(only).map(([what, set]) => {
		const m = empty();
		set(m);
		return [what, encode(m)];
	});
	const database = encode(empty());
	writeIddb(database, [{ id: 1234567, text: "N0CALL Made Up" }], { format: "N" });
	images.push(["DMR ID database", database]);
	for (const [what, image] of images) {
		assert.equal(locate(image.bytes).layout, "openfw", what);
		for (const r of FLAT) {
			const d = dumpOf(r, image);
			assert.equal(detect(d, "x.bin", RADIOS)?.id, "openfw-image", `${r.id} ${what}`);
			const files = [["x.bin", d]];
			if (what.startsWith("DMR ID")) files.push(["b.zip", await backup(r, "rfoundry", partOf(r), startOf(r, image))]);
			for (const [name, bytes] of files) {
				const f = await openFile(name, bytes, { radios: RADIOS });
				assert.equal(f.kind, "image");
				sameBytes(f.image.bytes.subarray(0, TFTP_SIZE), image.bytes.subarray(0, TFTP_SIZE), `${r.id} ${what}`);
			}
		}
	}
});

test("Chinese and symbol names never hide a RadioFoundry codeplug behind a stock one", async () => {
	for (const name of ["\u9891\u9053", "A\u2192B"]) {
		const m = empty();
		for (let n = 1; n <= 8; n++) m.channels.push({ ...newChannel(m), number: n, name: `${name} ${n}` });
		const image = encode(m), want = m.channels.map((c) => c.name);
		assert.equal(detect(saveBytes(image), "x.bin", RADIOS)?.id, "openfw-image", name);
		for (const r of FLAT) {
			const d = startOf(r, image), stock = uv380().b;
			if (r.codeplug.base >= stock.length) d.set(stock);
			// in a plain dump a TYT-family codeplug at 0 decides alone (locate); stock_baofeng.test.mjs has the other kind
			const files = r.codeplug.base >= stock.length ? [] : [["x.bin", d]];
			for (const part of new Set([partOf(r), "spi-flash"])) files.push(["b.zip", await backup(r, "rfoundry", part, d)]);
			for (const [file, bytes] of files) assert.deepEqual(names((await openFile(file, bytes, { radios: RADIOS })).image), want, `${r.id} ${name} ${file}`);
		}
	}
});

test("a backup whose RadioFoundry codeplug can't be read is refused, never replaced by the stock one", async () => {
	const stock = uv380().b;
	for (const r of ELSEWHERE.filter((x) => x.codeplug.base >= stock.length)) {
		const m = empty();
		for (let n = 1; n <= 8; n++) m.channels.push({ ...newChannel(m), number: n, name: "" });
		const d = startOf(r, encode(m));
		assert.equal(locate(d, codeplugPlaces(RADIOS, r.id)).layout, "unknown", r.id);
		d.set(stock);
		const f = await openFile("b.zip", await backup(r, "rfoundry", "spi-flash", d), { radios: RADIOS });
		assert.deepEqual([f.kind, f.format], ["foreign", "unknown"], r.id);
	}
});

test("text in an erased chip is not a codeplug", async () => {
	const d = new Uint8Array(0x200000).fill(0xFF);
	d.set(new TextEncoder().encode("Some ordinary text, not a codeplug. ".repeat(50)), 0x3000);
	assert.equal(detect(d, "x.bin", RADIOS), null);
	await assert.rejects(openFile("x.bin", d, { radios: RADIOS }), (e) => e.code === "unknown_file");
});

test("a codeplug from a backup keeps its whole ID database, and both pages open it", async () => {
	const users = Array.from({ length: 60000 }, (_, i) => ({ id: 1000001 + i, text: `N${(i * 7919) % 99991}CALL` }));
	const nearlyEmpty = empty();
	nearlyEmpty.general.dmrId = 1234567;
	const bare = encode(nearlyEmpty);
	writeIddb(bare, users, { format: "N" });
	for (const r of FLAT) {
		for (const image of [big("N"), bare]) {
			if (r.codeplug.base + saveBytes(image).length > r.codeplug.end) continue;
			const d = new Uint8Array(r.codeplug.base + saveBytes(image).length).fill(0xFF);
			d.set(saveBytes(image), r.codeplug.base);
			const out = await CONVERTERS.find((c) => c.id === "backup-to-image").convert(await backup(r, "rfoundry", partOf(r), d), "b.zip", RADIOS);
			sameBytes(out.data, saveBytes(image), r.id);
			assert.equal(detect(out.data, out.name, RADIOS)?.id, "openfw-image", r.id);
			assert.equal((await openFile(out.name, out.data, { radios: RADIOS })).kind, "image", r.id);
		}
	}
	// a file an older Tools page cut before the end of its database
	const cut = encode(empty());
	writeIddb(cut, users, { format: "N" });
	for (const size of [CODEPLUG_SPAN, TFTP_SIZE]) {
		assert.equal(detect(cut.bytes.slice(0, size), "x.bin", RADIOS)?.id, "openfw-image");
		const f = await openFile("x.bin", cut.bytes.slice(0, size), { radios: RADIOS });
		assert.deepEqual([f.kind, f.cut, extent(f.image.bytes)], ["image", true, 0], "opened without the part of the database");
	}
	const whole = await openFile("x.bin", saveBytes(cut), { radios: RADIOS });
	assert.ok(!whole.cut && extent(whole.image.bytes));
});

test("a codeplug with nothing but a hang time opens at every address", async () => {
	for (const field of ["groupHang", "privateHang"]) {
		const m = empty();
		m.general[field] = 5;
		for (const { base } of codeplugPlaces(RADIOS)) {
			const d = new Uint8Array(0x1000000).fill(0xFF);
			d.set(encode(m).bytes, base);
			const f = await openFile("x.bin", d, { radios: RADIOS });
			assert.equal(decode(f.image).general[field], 5, `${field} at 0x${base.toString(16)}`);
		}
	}
});

test("a stock codeplug in a dump of a small memory chip converts on both pages", async () => {
	const d = new Uint8Array(0x80000).fill(0xFF);
	const stock = new Stock(Object.keys(STOCK).find((f) => STOCK[f].size < d.length));
	stock.channel(1, { name: "Made Up", mode: "fm", rx: 146520000 });
	d.set(stock.b);
	assert.equal((await openFile("x.bin", d, { radios: RADIOS })).kind, "converted");
	const f = detect(d, "x.bin", RADIOS);
	assert.equal(f?.id, "tyt-stock");
	for (const c of convertersFor(f.id)) assert.ok((await c.convert(d, "x.bin", RADIOS)).data.length);
});

test("a .zip that is not a backup is named as such on the Tools page", async () => {
	for (const file of ["channels.csv", "readme.txt"]) {
		const zip = await makeZip([{ name: file, data: "Number,Name\n1,Made Up\n" }]);
		await assert.rejects(convertersFor("rfoundry-backup")[0].convert(zip, "x.zip", RADIOS), /not a backup/, file);
	}
});

test("without the registry a saved codeplug opens on both pages, and a dump that needs it is refused", async () => {
	const file = saveBytes(big("C"));
	assert.equal(detect(file, "x.bin")?.id, "openfw-image");
	assert.deepEqual(names((await openFile("x.bin", file)).image), NAMES);
	for (const r of ELSEWHERE) {
		const d = dumpOf(r, codeplug()), zip = await backup(r, "rfoundry", partOf(r), startOf(r, codeplug()));
		for (const radios of [undefined, null, []]) {
			assert.throws(() => detect(d, "x.bin", radios), (e) => e.code === "no_radio_data", r.id);
			await assert.rejects(openFile("x.bin", d, { radios }), (e) => e.code === "no_radio_data", r.id);
			await assert.rejects(openFile("b.zip", zip, { radios }), (e) => e.code === "no_radio_data", r.id);
			await assert.rejects(convertersFor("rfoundry-backup")[0].convert(zip, "b.zip", radios), (e) => e.code === "no_radio_data", r.id);
		}
	}
});

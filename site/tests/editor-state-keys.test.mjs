// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A file saved without keys holds none: the exported bytes are searched for the key itself, since a radio's flash also
// has it outside the codeplug (the settings ring and the sector journal, docs/spec/settings-store.md 1 and 4). The whole
// page (editorpage.mjs) with a flash the firmware's own code wrote.

import { test } from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { openEditor, pageTest, codeplug, addSystem, sameBytes, sleep } from "./editorpage.mjs";
import { newSystem, countSecrets } from "../static/js/codeplug/channelmodes.js";
import { KV_ADDR, KV_SIZE, KEYS as AREA_KEYS } from "../static/js/codeplug/kv.js";
import { write as writeIddb, extent } from "../static/js/codeplug/iddb.js";
import { clearUnused } from "../static/js/codeplug/unused.js";
import { decode, empty, encode } from "../static/js/codeplug/model.js";
import { CodeplugImage } from "../static/js/codeplug/image.js";
import { classify } from "../static/js/codeplug/detect.js";
import { unzip } from "../static/js/flasher/zip.js";

const RADIOS = JSON.parse(readFileSync(join(process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests", "radios.json"), "utf8")).radios;
const SIM = JSON.parse(readFileSync(join(process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests", "codeplug.json"), "utf8")).cpssim;
const KEYS = { old: "A1B2C3D4".repeat(8), now: "5E6F7A8B".repeat(8), ring: "0F1E2D3C".repeat(8) };
const AREA = [KV_ADDR, KV_ADDR + KV_SIZE];

// Where each key is in the bytes, by name
function found(bytes, [from, to] = [0, bytes.length]) {
	const b = Buffer.from(bytes.buffer, bytes.byteOffset, bytes.length).subarray(from, to);
	return Object.entries(KEYS).filter(([, k]) => b.includes(Buffer.from(k, "hex"))).map(([n]) => n);
}

const withKey = (key) => codeplug("Keys", { make: (m) => {
	addSystem(m, "Net");
	const s = newSystem(m, 5, "Club AES");
	s.trafficKeys = [{ id: 1, key }];
	m.systems.push(s);
} });

// The flash of a radio that took a codeplug, then the same with another key, as a backup holds it. The settings ring's
// record is put in by hand: cpsSim has no menus to set a privacy key in
let flash = null;
function radioFlash() {
	if (flash) return flash.slice();
	const dir = mkdtempSync(join(tmpdir(), "rfoundry-keys-")), f = (n) => join(dir, n);
	try {
		writeFileSync(f("old.bin"), withKey(KEYS.old).bytes);
		writeFileSync(f("now.bin"), withKey(KEYS.now).bytes);
		for (const [image, args, out] of [["old.bin", "", "1.bin"], ["now.bin", `--image ${f("1.bin")}`, "2.bin"]]) {
			execFileSync("python3", ["tools/cps_fast.py", "--quiet", "--exec", `${SIM} ${args} --dump ${f(out)}`, "write", f(image)], { stdio: "pipe", timeout: 30000 });
		}
		flash = new Uint8Array(readFileSync(f("2.bin"))).slice(0, 0x200000);
	} finally {
		rmSync(dir, { recursive: true, force: true });
	}
	flash.set(Buffer.from(KEYS.ring, "hex"), 0x11400);
	return flash.slice();
}

const saved = async (p, n) => {
	for (let i = 0; p.saved.length <= n && i < 500; i++) await sleep(4);
	return new Uint8Array(await p.saved[n].arrayBuffer());
};
async function save(p, label, keys = false) {
	const n = p.saved.length;
	p.press(label);
	if (p.dialogs().length) {
		const box = p.dialogs().at(-1).querySelector("#keep-secrets");
		assert.ok(!box.checked, "the keys are left out unless the user ticks the box");
		box.checked = keys;
		p.answer("Save");
	}
	return saved(p, n);
}
const BIN = "Codeplug File (.bin)", TFTP = "For USB Network (codeplug.bin)";

async function report(p) {
	const n = p.saved.length;
	const { reportDialog } = await import("../static/js/report.js");	// it takes its texts from the page, so not before one
	reportDialog();
	const d = p.body.querySelector(".report-dialog");
	for (const box of d.querySelectorAll("input").filter((x) => x.attrs.type === "checkbox")) box.checked = true;
	p.press("Download Report", d);
	const files = await unzip(await saved(p, n));
	return files.get("codeplug-edited.bin");
}

async function draft(p) {
	await sleep(900);	// app.js draftSoon
	return p.db.stores.get("draft").get("current").bytes;
}

const backup = async (spi) => (await import("../static/js/flasher/backup.js")).makeBundle({ radio: { board: "x", name: "x", model: "x" }, firmware_now: { kind: "rfoundry", git: "x" } },
	[{ file: "spi-flash.bin", what: "spi-flash", addr: 0, data: spi, complete: true }]);

pageTest("a radio's flash holds the key outside the codeplug too", () => {
	const spi = radioFlash();
	assert.deepEqual(found(spi, AREA), ["now"]);
	assert.deepEqual(found(spi, [0x11000, 0x1B000]), ["now", "ring"]);
});

for (const [what, file] of [["a backup", backup], ["a flash dump", (spi) => spi]]) {
	pageTest(`${what}: no export without keys holds one`, async () => {
		const p = await openEditor();
		await p.open(what === "a backup" ? "backup.zip" : "dump.bin", await file(radioFlash()));
		assert.equal(p.model.systems.length, 2);
		assert.deepEqual(found(await save(p, BIN)), [], "codeplug file");
		assert.deepEqual(found(await save(p, TFTP)), [], "USB network file");
		assert.deepEqual(found(await report(p)), [], "problem report");
	});
}

pageTest("what another firmware left where the codeplug has no record: in no file and no report", async () => {
	const p = await openEditor(), clean = withKey(KEYS.now), img = clean.clone(), left = Buffer.from(KEYS.old, "hex");
	img.bytes.fill(0xFF, 0x120000);
	const gaps = [0x0000, 0x0108, 0x1000, 0x1480, 0x1790, 0x2F00, 0x5390, 0x5800, 0x5FC0, 0x6060, 0x7560, 0x7600, 0x8019, 0xAEF0, 0xC000, 0xF000, 0x10000, 0x1B000, 0x20000, 0x31000, 0x90000, 0x9B000, 0xAD66C, 0xAEE60, 0x110000,
		0x5000, 0xA0000, 0xA8000, 0xAE000, 0x1700, 0xA000,	// slots not in use
		0x6000, 0x604B];	// where the last used channels go, without their tag
	for (const a of gaps) img.bytes.set(left, a);
	await p.open("left.bin", img);
	for (const [label, keys] of [[BIN, false], [TFTP, false], [BIN, true], [TFTP, true]]) {
		const out = await save(p, label, keys);
		assert.deepEqual(found(out), keys ? ["now"] : [], `${label} ${keys}`);
		for (const [a, b] of [[0x80, 0x108], [0x1400, 0x1478], [0x2F88, 0x3768], [0x3780, 0x5390], [0x7500, 0x7600], [0x8000, 0xAEF0], [0x9B1B0, 0xAEE60]]) sameBytes(out.slice(a, b), clean.bytes.slice(a, b), `0x${a.toString(16)}`);
	}
	assert.deepEqual(found(await report(p)), []);
});

test("clearUnused: nothing after the end of a zone, a list, a code or a DMR ID database", () => {
	const img = withKey(KEYS.now), b = img.bytes, left = Buffer.from(KEYS.old, "hex");
	const put = (at, name, ...rest) => {
		b.fill(0xFF, at, at + 16);
		b.set(Buffer.from(name), at);
		b.set(rest, at + 16);
	};
	b[0x8010] |= 3;
	put(0x8030, "ZONE", 1, 0, 0, 0);
	b.fill(0xFF, 0x80E0, 0x8190);	// marked, but erased
	b.set(left, 0x8070);
	b.set(left, 0x8100);
	b[0xAD620] = 2;
	put(0xAD6A0, "LIST", 1, 0);	// one member, by its count
	b.set(left, 0xAD6B2);
	b[0xAD621] = 33;
	put(0xAD6F0, "OTHER", 1, 0, 0xFF, 0xFF);	// and by a number that is no contact
	b.set(left, 0xAD704);
	b.set([0x4F, 0x70, 0x65, 0x6E, 0x47, 0x44, 0x37, 0x37, 1, 0, 0, 0, 9, 0, 0, 0, 16, 0, 0, 0], 0x20000);	// a block of no known type
	b.set(left, 0x20014);
	b.set([2, 0, 0, 0, 4, 0, 0, 0, 1, 2, 3, 4], 0x20024);
	put(0x2F88, "CODE", 5, 0xFF);
	b.set(left.subarray(0, 14), 0x2F9A);
	for (const format of ["N", "n", "C"]) {
		const one = img.clone();
		writeIddb(one, Array.from({ length: 100 }, (_, i) => ({ id: 1000001 + i, text: `N${i}CALL` })), { format: format === "n" ? "N" : format });
		if (format === "n") one.bytes[0x50002] = 0x6E;
		for (const a of [0x60000, 0x8FFE0, 0xAF400, 0xD8000, 0x110000]) one.bytes.set(left, a);
		clearUnused(one.bytes);
		assert.equal(Buffer.from(one.bytes).indexOf(left.subarray(0, 14)), -1, format);
		const m = decode(one);
		assert.equal(m.zones[0].name, "ZONE");
		assert.equal(m.zones[0].channels.length, 1);
		assert.deepEqual(m.rxLists.slice(0, 2).map((l) => l.contacts.length), [1, 1]);
		assert.equal(one.bytes[0x8010] & 3, 1, "a slot without a zone isn't marked in use");
		assert.equal(classify(one.bytes).bad ?? 0, 0);
		assert.deepEqual([...one.bytes.slice(0x20024, 0x20030)], [2, 0, 0, 0, 4, 0, 0, 0, 1, 2, 3, 4]);
		assert.equal(m.dtmfContacts[0].code, "5");
		assert.equal(m.iddb.count, 100);
	}
});

pageTest("another firmware's passwords: in no file and no report, and its boot PIN turned off", async () => {
	const p = await openEditor(), img = withKey(KEYS.now);
	img.bytes.set([1, 0x03, 0xFF, 0xFF, 0x12, 0x34, 0xFF], 0x7518);
	img.bytes.set(Buffer.from("12345678"), 0x0100);
	img.bytes.fill(5, 0x1408, 0x1428);
	await p.open("pin.bin", img);
	for (const out of [await save(p, BIN, false), await save(p, BIN, true), await save(p, TFTP, false), await report(p)]) {
		for (const [a, b] of [[0x0100, 0x0108], [0x1408, 0x1428]]) assert.ok(out.slice(a, b).every((x) => x === 0xFF), `0x${a.toString(16)}`);
		assert.deepEqual([...out.slice(0x7518, 0x751F)], [1, 0x02, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF]);
	}
});

test("clearUnused keeps a DMR ID database larger than 14 MB", () => {
	const img = withKey(KEYS.now);
	writeIddb(img, Array.from({ length: 380000 }, (_, i) => ({ id: 1000001 + i, text: `N${i}` })), { textLen: 48 });
	const end = extent(img.bytes), was = img.clone();
	assert.ok(end > 0xE00000);
	clearUnused(img.bytes);
	sameBytes(img.bytes.slice(0xD8000, end), was.bytes.slice(0xD8000, end), "area 2");
});

test("clearUnused keeps a DMR ID database of either format, custom data and every record", async () => {
	const users = Array.from({ length: 60000 }, (_, i) => ({ id: 1000001 + i, text: `N${(i * 7919) % 99991}CALL` }));
	for (const format of ["N", "C", "n"]) {
		const img = withKey(KEYS.now);
		writeIddb(img, format === "n" ? users.slice(0, 40000) : users, { format: format === "n" ? "N" : format });
		if (format === "n") {	// its second area is where the voice prompts go
			img.bytes.copyWithin(0xAF400, 0xD8000, 0x120000);
			img.bytes[0x50002] = 0x6E;
		}
		img.bytes.set([0x4F, 0x70, 0x65, 0x6E, 0x47, 0x44, 0x37, 0x37, 1, 0, 0, 0, 2, 0, 0, 0, 0x08, 2, 0, 0], 0x20000);
		img.bytes.fill(0x33, 0x20014, 0x2021C);
		const out = img.clone(), end = extent(img.bytes);
		clearUnused(out.bytes);
		const back = decode(out);
		assert.deepEqual(back.channels.map((c) => c.name), decode(img).channels.map((c) => c.name));
		assert.equal(countSecrets(out.bytes), 1);
		for (const [a, b] of [[0x20000, 0x2021C], [0x50000, 0x90000], format === "n" ? [0xAF400, end - 0x28C00] : [0xD8000, end]]) if (b > a) sameBytes(out.bytes.slice(a, b), img.bytes.slice(a, b), `${format} 0x${a.toString(16)}`);
	}
});

test("the Tools page's backup conversions: no keys, or only the codeplug's own", async () => {
	const { convertersFor } = await import("../static/js/flasher/codeplug.js");
	const [without, withKeys] = convertersFor("rfoundry-backup"), spi = radioFlash();
	assert.deepEqual([without.id, withKeys.id], ["backup-to-image", "backup-to-image-keys"]);
	spi.set(Buffer.from(KEYS.old, "hex"), 0x5400);	// another firmware's
	const zip = await backup(spi);
	assert.deepEqual(found((await without.convert(zip, "backup.zip", RADIOS)).data), []);
	const { data } = await withKeys.convert(zip, "backup.zip", RADIOS);
	assert.deepEqual(found(data, AREA), ["now"]);
	assert.deepEqual([found(data, [0, AREA[0]]), found(data, [AREA[1], data.length])], [[], []]);
	assert.notEqual((await withKeys.convert(zip, "backup.zip", RADIOS)).name, (await without.convert(zip, "backup.zip", RADIOS)).name);
	spi[KV_ADDR + 8] ^= 1;	// an area that can't be read
	const damaged = await backup(spi), left = await without.convert(damaged, "backup.zip", RADIOS);
	assert.deepEqual(found(left.data), []);
	assert.deepEqual([left.notes, (await withKeys.convert(damaged, "backup.zip", RADIOS)).notes], [["area_left_out"], ["area_as_is"]]);
	const settings = new Uint8Array(0x200000).fill(0xFF);	// systems alone, no channel
	settings.set(withKey(KEYS.now).bytes.subarray(...AREA), AREA[0]);
	assert.deepEqual(found((await withKeys.convert(await backup(settings), "backup.zip", RADIOS)).data), ["now"]);
	const bare = empty();	// a new codeplug, with nothing but the operator's own ID
	bare.general.dmrId = 9990001;
	const fresh = new Uint8Array(0x200000).fill(0xFF);
	fresh.set(encode(bare).bytes.subarray(0, 0x120000));
	for (const c of [without, withKeys]) assert.equal(decode(CodeplugImage.from((await c.convert(await backup(fresh), "backup.zip", RADIOS)).data)).general.dmrId, 9990001);
	// a radio with its codeplug elsewhere can keep its own settings in the first megabyte
	const other = new Uint8Array(0x200000).fill(0xFF);
	other.set(Buffer.from(KEYS.ring, "hex"), 0x100400);
	for (const c of [without, withKeys]) await assert.rejects(c.convert(await backup(other), "backup.zip", RADIOS), (e) => e.code === "no_codeplug");
	other.fill(0x5A, ...AREA);	// its data where the settings area would be
	for (const c of [without, withKeys]) await assert.rejects(c.convert(await backup(other), "backup.zip", RADIOS), (e) => e.code === "no_codeplug");
});

test("the Tools page's backup conversions keep a DMR ID database whole", async () => {
	const { convertersFor, detect } = await import("../static/js/flasher/codeplug.js");
	const img = withKey(KEYS.now), users = Array.from({ length: 60000 }, (_, i) => ({ id: 1000001 + i, text: `N${(i * 7919) % 99991}CALL` }));
	writeIddb(img, users, { format: "N" });
	const end = extent(img.bytes), spi = new Uint8Array(0x300000).fill(0xFF);
	assert.ok(end > 0x120000);
	spi.set(img.bytes.subarray(0, end));
	for (const c of convertersFor("rfoundry-backup")) {
		const { name, data } = await c.convert(await backup(spi), "backup.zip", RADIOS);
		sameBytes(data.slice(0x20000), spi.slice(0x20000, end));
		assert.equal(detect(data, name, RADIOS)?.id, "openfw-image", "the Tools page takes its own file");
		// a read that stopped inside the database: the codeplug without it, and the page says so
		const part = await c.convert(await backup(spi.slice(0, 0x130000)), "backup.zip", RADIOS);
		assert.deepEqual([part.notes, extent(part.data), part.data.length], [["ids_left_out"], 0, 0x120000]);
	}
});

pageTest("a codeplug whose key was removed in the editor: saved without a question, and without the key", async () => {
	const p = await openEditor();
	await p.open("dump.bin", radioFlash());
	p.edit((m) => { m.systems = []; });
	p.press(BIN);
	assert.equal(p.dialogs().length, 0);
	assert.deepEqual(found(await saved(p, 0)), []);
});

pageTest("with the keys included, only the codeplug's own key is in the file", async () => {
	const p = await openEditor();
	await p.open("dump.bin", radioFlash());
	for (const label of [BIN, TFTP]) {
		const out = await save(p, label, true);
		assert.deepEqual(found(out, AREA), ["now"]);
		out.fill(0, ...AREA);
		assert.deepEqual(found(out), []);
	}
});

pageTest("with the keys included, a key left behind the entries still stays out", async () => {
	const img = withKey(KEYS.now), key = Buffer.from(KEYS.old, "hex");
	img.bytes.set(key, KV_ADDR + KV_SIZE - key.length);
	const p = await openEditor();
	await p.open("slack.bin", img);
	assert.deepEqual(found(await save(p, BIN, true)), ["now"]);
});

pageTest("the draft keeps the codeplug's key and nothing else of the radio's flash; the rest stays byte for byte", async () => {
	const p = await openEditor(), spi = radioFlash();
	await p.open("dump.bin", spi);
	const d = await draft(p);
	assert.equal(countSecrets(d), 1);
	for (const [a, b] of [[0, 0x11000], [0x1B000, d.length]]) sameBytes(d.slice(a, b), spi.slice(a, b), `0x${a.toString(16)}`);
	assert.deepEqual(found(d, [0x11000, 0x1B000]), []);
});

for (const [what, damage] of [["newer", (b) => { b[KV_ADDR + 4] = 9; }], ["damaged", (b) => { b[KV_ADDR + 8] ^= 1; }]]) {
	pageTest(`a ${what} settings area, whose keys can't be counted: asked, and left out unless included`, async () => {
		const p = await openEditor(), img = withKey(KEYS.now);
		damage(img.bytes);
		await p.open("area.bin", img);
		for (const label of [BIN, TFTP]) {
			p.press(label);
			assert.match(p.dialogText(), /settings area/);
			p.cancel();
			assert.deepEqual(found(await save(p, label)), []);
			sameBytes((await save(p, label, true)).slice(...AREA), img.bytes.slice(...AREA));
		}
		assert.deepEqual(found(await report(p)), []);
		p.rename(0, "Edited");
		await save(p, BIN);
		assert.equal(p.S.dirty, false, "the file has every edit");
		assert.doesNotMatch(p.message(), /without the keys/);
	});
}

for (const [what, edit] of [["a system", (m) => { m.systems.push({ ...newSystem(m, 5, "Club AES"), trafficKeys: [{ id: 1, key: KEYS.now }] }); }],
	["an area setting", (m) => { m.general[AREA_KEYS[0].name] = AREA_KEYS[0].min; }]]) {
	pageTest(`${what} added beside a newer settings area is not in the file, so it stays unsaved`, async () => {
		for (const keys of [false, true]) {
			const p = await openEditor(), img = withKey(KEYS.now);
			img.bytes[KV_ADDR + 4] = 9;
			await p.open("area.bin", img);
			p.edit(edit);
			await save(p, BIN, keys);
			assert.equal(p.S.dirty, true);
			assert.match(p.message(), /without some of your changes/);
			await save(p, TFTP, keys);
			assert.match(p.message(), /without some of your changes.*codeplug\.bin is saved/);
			if (keys) {
				p.edit((m) => { m.systems = []; m.general[AREA_KEYS[0].name] = null; });
				await save(p, BIN);
				assert.deepEqual([p.S.dirty, p.message()], [false, ""], "every edit is in the file");
				continue;
			}
			p.press("New");
			assert.equal(p.dialogs().length, 1);
		}
	});
}

pageTest("a key left behind the entries of a valid settings area, where nothing counts it: in no export", async () => {
	const p = await openEditor(), img = codeplug("Tail", { make: (m) => addSystem(m, "Net") });
	img.bytes.set(Buffer.from(KEYS.old, "hex"), KV_ADDR + KV_SIZE - 64);
	await p.open("tail.bin", img);
	for (const label of [BIN, TFTP]) {
		const out = await save(p, label);
		assert.deepEqual(found(out), [], label);
		sameBytes(out.slice(KV_ADDR, KV_ADDR + KV_SIZE - 64), img.bytes.slice(KV_ADDR, KV_ADDR + KV_SIZE - 64));
	}
	assert.deepEqual(found(await report(p)), []);
});

for (const keys of [false, true]) {
	pageTest(`a new key, saved ${keys ? "with" : "without"} the keys: ${keys ? "nothing is unsaved" : "still unsaved, since the key is only here"}`, async () => {
		const p = await openEditor();
		await p.open("net.bin", codeplug("Net"));
		p.edit((m) => { m.systems.push({ ...newSystem(m, 5, "Club AES"), trafficKeys: [{ id: 1, key: KEYS.now }] }); });
		assert.equal(p.S.dirty, true);
		assert.deepEqual(found(await save(p, BIN, keys)), keys ? ["now"] : []);
		assert.equal(p.S.dirty, !keys);
		if (!keys) {
			assert.match(p.message(), /Saved without the keys/);
			await save(p, BIN, true);
			assert.equal(p.S.dirty, false);
			assert.equal(p.message(), "");
			p.rename(0, "Edited");
			await save(p, BIN);
		}
		p.press("New");
		assert.equal(p.dialogs().length, keys ? 0 : 1);
		if (!keys) {
			p.answer("New");
			assert.doesNotMatch(p.message(), /without the keys/, "said of the codeplug before");
		}
	});
}

pageTest("other firmware's data where the settings area goes: left out of a save, which counts as one", async () => {
	const p = await openEditor(), img = codeplug("Old");
	img.bytes.fill(0x5A, KV_ADDR + 0xC20, KV_ADDR + 0xD00);
	await p.open("old.bin", img);
	p.rename(0, "Edited");
	const out = await save(p, BIN);
	assert.ok(out.subarray(...AREA).every((x) => x === 0xFF));
	assert.equal(p.S.dirty, false);
	assert.doesNotMatch(p.message(), /without the keys/);
	p.press("New");
	assert.equal(p.dialogs().length, 0);
});

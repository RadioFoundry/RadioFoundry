// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A file saved without keys holds none: the exported bytes are searched for the key itself, since a radio's flash also
// has it outside the codeplug (the settings ring and the sector journal, docs/spec/settings-store.md 1 and 4). The whole
// page (editorpage.mjs) with a flash the firmware's own code wrote.

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { openEditor, pageTest, codeplug, addSystem, sameBytes, sleep } from "./editorpage.mjs";
import { newSystem, countSecrets } from "../static/js/codeplug/channelmodes.js";
import { KV_ADDR, KV_SIZE, KEYS as AREA_KEYS } from "../static/js/codeplug/kv.js";
import { unzip } from "../static/js/flasher/zip.js";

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

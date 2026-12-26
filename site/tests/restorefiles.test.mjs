// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The restore of a firmware file the registry names by its SHA-256 (board.toml [[flash.restore_files]]): identified by
// its hash alone, and written only to the hardware versions it runs on, over the loader and in update mode, against the
// simulated radio. An installation takes the codec from one that has a codec profile. The files here are made up. With
// RFOUNDRY_RESTORE_FILES naming a folder with the real ones, the same tests run on those too. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, readdirSync, statSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

// ---- just enough DOM for dom.js h() and the radio picture (as c7000ui.test.mjs)
class El {
	constructor(tag) {
		this.tagName = tag.toUpperCase();
		this.children = [];
		this.attrs = {};
		this.listeners = {};
		this.className = "";
		this.dataset = {};
		this.style = {};
		this.classList = { add() {}, remove() {}, toggle() {} };
		this.isConnected = true;
	}
	append(...cs) { for (const c of cs) this.children.push(c instanceof El ? c : { text: String(c) }); }
	appendChild(c) { this.append(c); return c; }
	remove() {}
	replaceChildren(...cs) { this.children = []; this.append(...cs); }
	setAttribute(k, v) { this.attrs[k] = v; }
	getAttribute(k) { return this.attrs[k] ?? null; }
	setAttributeNS(ns, k, v) { this.attrs[k] = v; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	click() { if (!this.disabled) for (const f of this.listeners.click || []) f({ preventDefault() {} }); }
	get textContent() { return this.children.map((c) => (c instanceof El ? c.textContent : c.text)).join(""); }
	set textContent(v) { this.children = [{ text: String(v) }]; }
	get firstChild() { return this.children[0]; }
	querySelector(sel) { return all(this).find((e) => e !== this && String(e.className || e.attrs.class || "").split(" ").includes(sel.slice(1))) || null; }
}
const all = (el) => [el, ...(el.children || []).filter((c) => c instanceof El).flatMap(all)];
const strings = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
globalThis.Node = El;
globalThis.window ??= { addEventListener() {}, removeEventListener() {} };
globalThis.document = { createElement: (t) => new El(t), createElementNS: (ns, t) => new El(t), body: new El("body"),
	getElementById: (id) => (id === "i18n" ? { textContent: strings } : null) };

const c7ui = await import("../static/js/flasher/c7000ui.js");
const c7 = await import("../static/js/flasher/c7000.js");
const { openVendorFile, mixedVersions } = await import("../static/js/flasher/vendorfile.js");
const { pickProblem } = await import("../static/js/flasher/explain.js");
const { sha256, equal } = await import("../static/js/flasher/bytes.js");
const { zip } = await import("../static/js/flasher/zip.js");
const { FakeC7000, c7000Simulation, fakeC7000Options } = await import("../static/js/flasher/fakec7000.js");
const { Stub, stubImages } = await import("../static/js/flasher/stub.js");

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const FB = json("flash-boards.json");
const stubs = stubImages(json("c7000-stub.json"));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function until(f, what, ms = 20000) {
	for (const end = Date.now() + ms; Date.now() < end; await sleep(20)) if (f()) return;
	assert.fail(`never happened: ${what}`);
}

const radio = json("radios.json").radios.find((r) => FB.c7000.boards[r.id]?.restore_files?.length);
const board = radio.id;
const listed = FB.c7000.boards[board].restore_files;

// A file as the manufacturer ships it, without a header: the application, starting with the entry the loader checks
function made(seed, size = 0xC0000) {
	const f = new Uint8Array(size);
	let x = seed;
	for (let i = 0; i < size; i++) { x = (x * 1103515245 + 12345) >>> 0; f[i] = x >>> 24; }
	f.set(radio.flash.bl2.head.match(/../g).map((h) => parseInt(h, 16)));
	return f;
}

// One made-up file per registry entry, listed under its own hash: [{name, data, variants, chips}] and the page's data
async function madeUp() {
	const fb = structuredClone(FB), files = [];
	for (const [i, e] of fb.c7000.boards[board].restore_files.entries()) {
		const data = made(i + 1);
		e.sha256 = await sha256(data);
		files.push({ ...e, file: `file${i}.bin`, data });
	}
	return { fb, files };
}

// The real files under RFOUNDRY_RESTORE_FILES, by hash, with the page's data as it is
async function real() {
	const root = process.env.RFOUNDRY_RESTORE_FILES;
	if (!root) return null;
	const files = [];
	const walk = async (d) => {
		for (const n of readdirSync(d)) {
			const p = join(d, n), st = statSync(p);
			if (st.isDirectory()) await walk(p);
			else if (st.size < 0x200000) {
				const data = new Uint8Array(readFileSync(p));
				const sha = await sha256(data);
				const e = listed.find((x) => x.sha256 === sha);
				if (e && !files.some((f) => f.sha256 === sha)) files.push({ ...e, file: n, data });
			}
		}
	};
	await walk(root);
	assert.equal(files.length, listed.length, "every listed file is in the folder");
	files.sort((x, y) => listed.findIndex((e) => e.sha256 === x.sha256) - listed.findIndex((e) => e.sha256 === y.sha256));
	return { fb: FB, files };
}
const sets = [["made-up files", await madeUp()], ["the real files", await real()]].filter(([, s]) => s);

// The restore step for a file: go() starts the write, or null when the step offers none
async function restoreStep(fb, f, { c7: session, variant = null, chips = null }) {
	const best = f.opened ?? (await openVendorFile(f.file, f.data, fb, board)).best;
	const forwards = [], finished = [];
	const state = { radio, task: "restore", forward: (b) => forwards.push(b), data: { fb }, fakeC7: {}, board: fb.boards[board],
		variant, bundle: c7ui.vendorBundle(radio, best, fb.c7000) };
	const boxes = [];
	c7ui.init({ S: state, fb: () => fb, helpLink: () => null, reset() {}, next() {}, back() {}, flashStarted: () => 0,
		flashFinished: (s, e) => finished.push(e), flashMark() {}, errorText: (e) => e.message, stubJson: async () => json("c7000-stub.json"), render: () => boxes.push(c7ui.restoreView()) });
	state.c7 = { log: { add() {}, el: new El("div") }, stream: null, chips, ...session };
	boxes.push(c7ui.restoreView());
	const step = { state, finished, forwards, get box() { return boxes.at(-1); },
		text: () => boxes.at(-1).textContent,
		pick: (code) => all(boxes.at(-1)).find((e) => e.tagName === "BUTTON" && (code ? e.textContent.startsWith(`${code}: `) : /don't know/.test(e.textContent))).click() };
	return step;
}

const idle = () => ({ stub: { ledSequence: async () => {}, attach: async () => true, writeProgram: async () => assert.fail("a write started") } });

for (const [what, { fb, files }] of sets) {
	test(`${what}: known by the hash alone, for this radio, a codec source only with a profile`, async () => {
		for (const f of files) {
			const prof = fb.c7000.profiles.find((p) => p.stock_file?.sha256 === f.sha256);
			assert.ok(fb === FB || !prof, "the made-up files have no codec profile");
			for (const page of [board, null, ...Object.keys(fb.c7000.boards)]) {
				const { best } = await openVendorFile(f.file, f.data, fb, page);
				const m = best?.match ?? (await openVendorFile(f.file, f.data, fb, page)).files[0].match;
				assert.deepEqual([m.board, m.kind, m.known], [board, prof ? "codec" : "firmware", prof ? prof.name : f.name], `on ${page}'s page`);
			}
			const opened = await openVendorFile(f.file, f.data, fb, board);
			assert.equal(pickProblem(opened, board, { need: "codec" })?.problem, prof ? undefined : "unmapped", "what an installation gets from it");
			if (prof) assert.ok(c7.slotBytes(fb.c7000, board, opened.best.match.codec).length > 0, "its codec fits this radio's slot");
			assert.equal(pickProblem(opened, board, { need: "key" }), null, "a restore takes it");
			assert.deepEqual(c7ui.vendorBundle(radio, opened.best, fb.c7000).meta.made_for, { variants: f.variants, chips: f.chips });
			// one byte changed, or the end cut off: another file, and refused
			const changed = f.data.slice();
			changed[0x2000] ^= 1;
			for (const data of [changed, f.data.slice(0, -4)]) {
				const o = await openVendorFile(f.file, data, fb, board);
				assert.notEqual(o.files[0].match.kind, "firmware");
				// its codec may still be known, which says nothing about the versions the file runs on
				if (prof && o.best) assert.throws(() => c7ui.vendorBundle(radio, o.best, fb.c7000), { key: "flash.restore.err.unsure" });
				else assert.ok(pickProblem(o, board, { need: "key" }), "a problem to show");
			}
		}
	});

	test(`${what}: a zip with files for two versions is not guessed at, one for a single version opens`, async () => {
		const one = files.find((f) => f.variants[0] !== files[0].variants[0]);
		const pack = async (...fs) => openVendorFile("firmware.zip", await zip(fs.map((f) => ({ name: f.file, data: f.data }))), fb, board);
		assert.equal(mixedVersions(await pack(files[0], one), fb, board), true);
		assert.equal(mixedVersions(await pack(files[0], files[1]), fb, board), false);
		assert.equal(mixedVersions(await pack(one), fb, board), false);
	});

	test(`${what}: a version the radio told decides, every other one is refused in both routes`, async () => {
		for (const f of files) for (const v of radio.variants) for (const how of ["stub", "iap"]) {
			const s = await restoreStep(fb, f, { variant: { version: v.code, code: v.code, via: how === "iap" ? "identify" : "console" },
				c7: how === "iap" ? { how, stream: {} } : { ...idle(), stream: {} } });
			const good = f.variants.includes(v.code), tag = `${f.name} on ${v.code}, ${how}`;
			// the chips of a version the file is for, under another code: they can't tell the two apart, so the user is asked
			if (!good && f.chips.includes(v.code)) {
				assert.match(s.text(), /Which hardware is this radio/, tag);
				assert.equal(s.forwards.at(-1).disabled, true, tag);
				continue;
			}
			assert.equal(/Nothing was written to the radio/.test(s.text()), !good, tag);
			if (!good) assert.ok(s.text().includes(`only for version ${f.variants.join(", ")}, but this radio is version ${v.code}`), tag);
			assert.equal(s.forwards.at(-1).textContent === "Select a Firmware File", !good, tag);
			assert.ok(good ? !s.forwards.at(-1).disabled : true, tag);
			assert.doesNotMatch(s.text(), /Which hardware is this radio/, tag);
		}
	});

	test(`${what}: a radio that told nothing is asked for its version, and only the right answer allows the write`, async () => {
		for (const f of files) for (const how of ["stub", "iap"]) {
			const s = await restoreStep(fb, f, { c7: how === "iap" ? { how, stream: {} } : { ...idle(), stream: {} } });
			const go = s.forwards.at(-1);
			assert.equal(go.disabled, true, "nothing picked yet");
			for (const v of radio.variants) {
				s.pick(v.code);
				assert.equal(go.disabled, !f.variants.includes(v.code), `${f.name}: ${v.code} picked`);
				assert.equal(/but this radio is version/.test(s.text()), !f.variants.includes(v.code));
			}
			s.pick(f.variants[0]);
			s.pick(null);
			assert.equal(go.disabled, true, "an unknown version is no permission");
			assert.match(s.text(), /cannot be restored until you know the radio's version/);
			// RF chips of another version: refused without a question
			const other = radio.variants.find((v) => !f.chips.includes(v.code) && !f.variants.includes(v.code)).code;
			const c = await restoreStep(fb, f, { chips: other, c7: how === "iap" ? { how, stream: {} } : { ...idle(), stream: {} } });
			assert.match(c.text(), new RegExp(`this radio has the RF chips of version ${other}`));
			assert.equal(c.forwards.at(-1).textContent, "Select a Firmware File");
		}
	});

	test(`${what}: written over the loader, exactly, with the bootloader and the protected flash kept`, { timeout: 240000 }, async (t) => {
		for (const f of files) {
			const sim = await c7000Simulation(fb.c7000, board, 7000, radio);
			const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 400, romWindow: 50, bootTime: 50, ...fakeC7000Options(radio, fb), variant: f.variants[0] });
			t.after(() => r.stop());
			const before = r.progmem.slice();
			setTimeout(() => r.powerOn(), 20);
			const stub = new Stub(r.stream, { log() {} });
			const lay = fb.c7000.boards[board];
			stub.size.progmem = lay.progmem_size;
			await stub.waitForRom(5000);
			await stub.loadThroughRom(stubs.image, stubs.load);
			await stub.configure({ ...lay.stub_board, protect: lay.protect || [] }, fb.c7000.led);
			const s = await restoreStep(fb, f, { c7: { stub, stream: r.stream } });
			s.pick(f.variants[0]);
			s.forwards.at(-1).click();
			await answersLocked(s);
			await until(() => s.finished.length, "the restore ended", 60000);
			assert.deepEqual(s.finished, [undefined], s.text());
			await until(() => /Restore complete/.test(s.text()), "the finished text");
			check(r, before, f, fb);
		}
	});

	test(`${what}: written in update mode, exactly, with the bootloader and the protected flash kept`, { timeout: 240000 }, async (t) => {
		// the simulated erase and pages take their time: one made-up file, all of the real ones
		for (const f of fb === FB ? files : files.slice(-1)) {
			const sim = await c7000Simulation(fb.c7000, board, 7000, radio);
			const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 400, romWindow: 50, bootTime: 50, ...fakeC7000Options(radio, fb), variant: f.variants[0] });
			t.after(() => r.stop());
			const before = r.progmem.slice();
			// as the connect step leaves it: the loader answered the page's probe
			r.powerOn({ keys: true });
			await sleep(200);
			const s = await restoreStep(fb, f, { c7: { how: "iap", iapReady: true, stream: r.stream } });
			s.pick(f.variants[0]);
			s.forwards.at(-1).click();
			await answersLocked(s);
			await until(() => s.finished.length, "the restore ended", 60000);
			assert.deepEqual(s.finished, [undefined], s.text());
			check(r, before, f, fb);
		}
	});
}

// Once the write started, no answer enables Restore again: a second write would mix with the first one
async function answersLocked(s) {
	const go = s.forwards.find((b) => b.textContent === "Restore");
	await until(() => go.disabled, "the write started");
	for (const code of [...radio.variants.map((v) => v.code), null]) {
		s.pick(code);
		assert.equal(go.disabled, true, `${code} picked during the write`);
	}
	assert.doesNotMatch(s.text(), /Nothing was written to the radio/);
}

// The program flash after a restore: the file at the application's start, blank after it, everything else as it was
function check(r, before, f, fb) {
	const { app_start: a, app_end: e } = fb.c7000;
	assert.ok(equal(r.progmem.subarray(a, a + f.data.length), f.data), `${f.name}: the file's bytes`);
	assert.ok(r.progmem.subarray(a + f.data.length, e).every((b) => b === 0xFF), `${f.name}: blank after the file, the codec's space too`);
	assert.ok(equal(r.progmem.subarray(0, a), before.subarray(0, a)), "the bootloader");
	assert.ok(equal(r.progmem.subarray(e), before.subarray(e)), "everything above the application, the protected flash with it");
}

test("RadioFoundry's own reading of the RF chips refuses a file for other chips, with nothing written", { timeout: 60000 }, async (t) => {
	const { fb, files } = sets[0][1];
	const f = files[0];
	const other = radio.variants.find((v) => !f.chips.includes(v.code) && !f.variants.includes(v.code)).code;
	for (const [support, refused] of [[`hw.board=batch ${other}\n`, true], [`hw.board=batch ${f.chips[0]}\n`, false], [null, false]]) {
		const sim = await c7000Simulation(fb.c7000, board, 7000, radio);
		const progmem = sim.progmem.slice();
		progmem.set(new TextEncoder().encode("RadioFoundry"), fb.c7000.app_start + 0x1000);
		const r = new FakeC7000({ progmem, speed: 400, romWindow: 50, bootTime: 50, ...fakeC7000Options(radio, fb), support });
		t.after(() => r.stop());
		r.powerOn();
		await sleep(300);
		// the variant told by the radio connected before says nothing about this one
		const s = await restoreStep(fb, f, { variant: { code: f.variants[0], via: "console" }, c7: { stream: r.stream } });
		const st = s.state;
		await until(() => st.c7.chips !== null || st.c7.stub || /RadioFoundry/.test(s.text()), "the radio was found");
		await until(() => (support ? st.c7.chips : true), "the chips were read");
		assert.equal(st.variant, null);
		assert.equal(st.c7.chips, support ? support.match(/batch (\w+)/)[1] : null);
		await until(() => (refused || st.c7.stub) && /this radio has the RF chips|Which hardware is this radio/.test(s.text()), "the restore step");
		assert.equal(/this radio has the RF chips/.test(s.text()), refused, s.text());
		// refused before the loader: the radio still runs RadioFoundry, and is asked again for the next file
		assert.equal(r.state === "stub", !refused, r.state);
		if (refused) {
			const again = await restoreStep(fb, f, { c7: { stream: r.stream } });
			await until(() => /this radio has the RF chips/.test(again.text()), "refused again");
			assert.ok(!again.state.c7.stub);
		}
		assert.ok(equal(r.progmem, progmem), "nothing written");
	}
});

test("the version read from the console refuses a file before the loader, whichever frame start it takes and through its log", { timeout: 60000 }, async (t) => {
	const { limits } = await import("../static/js/flasher/stub.js");
	const was = limits.drain;
	limits.drain = 600;	// the log below never lets the line go quiet
	const { fb, files } = sets[0][1];
	const f = files[0], other = radio.variants.find((v) => !f.variants.includes(v.code)).code;
	for (const { log, ...faults } of [{}, { consoleSpaceOnly: true }, { log: true }]) {
		const sim = await c7000Simulation(fb.c7000, board, 7000, radio);
		const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 400, romWindow: 50, bootTime: 50, ...fakeC7000Options(radio, fb),
			usmart: radio.flash.stock_versions[0].slice(-3), variant: other, faults });
		const chatter = log && setInterval(() => r.send(new TextEncoder().encode("a log line\r\n")), 110);
		t.after(() => { limits.drain = was; clearInterval(chatter); r.stop(); });
		r.powerOn();
		await sleep(300);
		const s = await restoreStep(fb, f, { c7: { stream: r.stream } });
		await until(() => new RegExp(`this radio is version ${other}`).test(s.text()), "the refusal");
		assert.equal(s.forwards.at(-1).textContent, "Select a Firmware File");
		assert.ok(!s.state.c7.stub && r.state !== "stub", r.state);
		assert.ok(r.frames.every((x) => x.startsWith("read_addr(")), "nothing written");
	}
});

test("the version string of a build for one chip set names the installed file: the user is asked all the same", async () => {
	const { BUILDS, versionOf, fixedVersion } = await import("../static/js/flasher/usmart.js");
	const { fb, files } = sets[0][1];
	assert.ok(BUILDS.some((b) => b.fixed));
	for (const b of BUILDS) assert.equal(fixedVersion(versionOf(b)), !!b.fixed, versionOf(b));
	for (const v of [null, "", "D4"]) assert.equal(fixedVersion(v), false);
	for (const b of BUILDS.filter((x) => x.fixed)) for (const f of files) {
		const code = versionOf(b).split(".")[1];
		const s = await restoreStep(fb, f, { variant: { version: versionOf(b), code, via: "console" }, c7: { ...idle(), stream: {} } });
		const go = s.forwards.at(-1);
		assert.match(s.text(), /Which hardware is this radio/, `${f.name} after ${versionOf(b)}`);
		assert.equal(go.disabled, true);
		s.pick(f.variants[0]);
		assert.equal(go.disabled, false);
	}
});

test("update mode: after a cancelled try, another answer holds Try Again too", { timeout: 60000 }, async (t) => {
	const { fb, files } = sets[0][1];
	const f = files[0], other = radio.variants.find((v) => !f.variants.includes(v.code)).code;
	const sim = await c7000Simulation(fb.c7000, board, 7000, radio);
	const r = new FakeC7000({ progmem: sim.progmem.slice(), speed: 400, romWindow: 50, bootTime: 50, ...fakeC7000Options(radio, fb) });
	t.after(() => r.stop());
	const s = await restoreStep(fb, f, { c7: { how: "iap", stream: r.stream } });
	s.pick(f.variants[0]);
	s.forwards.at(-1).click();
	await until(() => s.forwards.at(-1).textContent === "Cancel", "the wait for update mode");
	s.forwards.at(-1).click();
	await until(() => s.forwards.at(-1).textContent === "Try Again", "the cancelled try", 60000);
	const again = s.forwards.at(-1);
	assert.ok(!again.disabled);
	s.pick(other);
	assert.equal(again.disabled, true);
	s.pick(f.variants[0]);
	assert.equal(again.disabled, false);
});

test("a file that holds a listed file's codec but isn't listed gives the codec and is never restored", async () => {
	// one made-up listed file with a codec profile of its own, as the page's data describes the real ones
	const fb = structuredClone(FB), c = fb.c7000, lay = c.boards[board];
	const entry = lay.restore_files.find((e) => c.profiles.some((p) => p.stock_file?.sha256 === e.sha256)), old = entry.sha256;
	const prof = c.profiles.find((p) => p.stock_file?.sha256 === old);
	const f = { file: "listed.bin", data: made(9) };
	const off = (a) => a - c.app_base;
	const code = made(10, prof.code_len);
	new DataView(code.buffer).setUint32(0, c.codec_sig[0], true);
	new DataView(code.buffer).setUint32(4, c.codec_sig[1], true);
	const tables = made(11, prof.tables_len);
	f.data.set(code, off(prof.stock_file.code));
	f.data.set(tables, off(prof.stock_file.tables));
	const { crc32 } = await import("../static/js/flasher/bytes.js");
	Object.assign(prof, { code_sha256: await sha256(code), tables_sha256: await sha256(tables), tables_head_crc: crc32(tables.subarray(0, 64)) });
	prof.stock_file.sha256 = entry.sha256 = await sha256(f.data);
	const open = async (data) => (await openVendorFile(f.file, data, fb, board)).best;
	const listedFile = await open(f.data);
	assert.equal(listedFile.match.kind, "codec");
	assert.deepEqual(c7ui.vendorBundle(radio, listedFile, c).meta.made_for, { variants: entry.variants, chips: entry.chips }, "held to its versions");
	const other = f.data.slice();
	other[0x100] ^= 1;
	const again = await open(other);
	assert.deepEqual([again.match.kind, again.match.how], ["codec", "codec hashes"], "an installation takes the codec");
	assert.throws(() => c7ui.vendorBundle(radio, again, c), { key: "flash.restore.err.unsure" });
	// a program memory backup with the same codec goes back as it is
	const backup = new Uint8Array(c.progmem_size).fill(0xFF);
	backup.set(f.data, c.app_start);
	assert.equal(c7ui.vendorBundle(radio, await open(backup), c).meta.made_for, undefined);
	// two versions in one zip are still not guessed at, codec or not
	const two = lay.restore_files.find((x) => x.variants.join() !== entry.variants.join());
	const g = made(12);
	two.sha256 = await sha256(g);
	const both = await openVendorFile("both.zip", await zip([{ name: f.file, data: f.data }, { name: "other.bin", data: g }]), fb, board);
	assert.equal(mixedVersions(both, fb, board), true);
});

test("a file with a codec profile is refused on a version it doesn't run on, in both routes", async () => {
	// the 2023-07-06 build: it has a codec profile, and it runs on every version but the DBB
	const fb = structuredClone(FB), c = fb.c7000;
	const prof = c.profiles.find((p) => p.board === board && p.tag === 2307);
	const data = made(13), sha = await sha256(data);
	for (const e of c.boards[board].restore_files) if (e.sha256 === prof.stock_file.sha256) e.sha256 = sha;
	prof.stock_file.sha256 = sha;
	const good = ["D4", "D64", "D66", "D6T"], bad = ["DBB"];
	assert.deepEqual([...good, ...bad].sort(), radio.variants.map((v) => v.code).sort());
	const file = { path: "made.bin", data, match: { sha, board, kind: "codec", how: "sha256", known: prof.name, codec: { profile: prof } } };
	const refused = (s) => /Nothing was written to the radio/.test(s.text()) && s.forwards.at(-1).textContent === "Select a Firmware File";
	for (const how of ["stub", "iap"]) {
		const at = (o) => restoreStep(fb, { opened: file }, { ...o, c7: how === "iap" ? { how, stream: {} } : { ...idle(), stream: {} } });
		// the radio told its version
		for (const code of [...good, ...bad]) {
			const s = await at({ variant: { version: code, code, via: how === "iap" ? "identify" : "console" } });
			assert.equal(refused(s), bad.includes(code), `${code} told, ${how}`);
			if (good.includes(code)) assert.ok(!s.forwards.at(-1).disabled, `${code} told, ${how}`);
		}
		// RadioFoundry told the RF chips: the wrong ones are refused, the right ones still need the version
		assert.ok(refused(await at({ chips: "DBB" })), `DBB chips, ${how}`);
		for (const chips of ["D64", "D66", "D6T", null]) {
			const s = await at({ chips }), go = s.forwards.at(-1);
			assert.ok(!refused(s) && go.disabled, `${chips} chips: asked first, ${how}`);
			for (const code of [...bad, null]) {
				s.pick(code);
				assert.equal(go.disabled, true, `${code} picked, ${how}`);
			}
			for (const code of good) {
				s.pick(code);
				assert.equal(go.disabled, false, `${code} picked, ${how}`);
			}
		}
	}
});

test("the registry's list: every file names a version this radio has", () => {
	assert.ok(listed.length >= 1);
	for (const f of listed) {
		assert.match(f.sha256, /^[0-9a-f]{64}$/);
		for (const v of [...f.variants, ...f.chips]) assert.ok(radio.variants.some((x) => x.code === v), `${f.name}: ${v}`);
		assert.deepEqual(c7.restoreFile(FB.c7000, f.sha256).board, board);
	}
	assert.equal(c7.restoreFile(FB.c7000, "0".repeat(64)), null);
	// a file with a codec profile that isn't listed goes back without a question, so a file older than a listed one is
	// listed too
	const unlisted = FB.c7000.profiles.filter((p) => p.board === board && p.stock_file && !listed.some((f) => f.sha256 === p.stock_file.sha256));
	const newest = Math.max(...FB.c7000.profiles.filter((p) => listed.some((f) => f.sha256 === p.stock_file?.sha256)).map((p) => p.tag));
	assert.ok(newest > 0);
	for (const p of unlisted) assert.ok(p.tag > newest, p.name);
});

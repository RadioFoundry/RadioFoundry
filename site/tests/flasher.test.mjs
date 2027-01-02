// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The web flasher's modules, checked against rfoundry (fixtures from site/tests/fixtures.py) and run end to end
// against the simulated radio (fake.js). Run with site/tests/run.sh, or: node --test site/tests/

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

import { concat, fromHex, toHex, sha256, crc32, u32le, equal } from "../static/js/flasher/bytes.js";
import * as stockfw from "../static/js/flasher/stockfw.js";
import { makePlan, KEEP, MERGE, RESTORE, PlanError } from "../static/js/flasher/plan.js";
import { verify, segments, forDevBuild, checkNames, ManifestError } from "../static/js/flasher/manifest.js";
import { Dfu, NormalModeError, WebUsbTransport, dfuRegion, normalMode } from "../static/js/flasher/dfu.js";
import { CMD, Link, LinkError, crc16, frame, parseFrames, probe } from "../static/js/flasher/link.js";
import { FakeRadio, simulation } from "../static/js/flasher/fake.js";
import { zip, unzip } from "../static/js/flasher/zip.js";
import * as vendorfile from "../static/js/flasher/vendorfile.js";
import * as explain from "../static/js/flasher/explain.js";
import { pictureSrc } from "../static/js/flasher/radiotop.js";
import { readRadio, makeBundle, openBundle, bundleFolder, notBundle, bundleName, CODEPLUG_SPAN } from "../static/js/flasher/backup.js";
import { targets, planInternal, planStock, codeplugSectors, writeCodeplug } from "../static/js/flasher/restore.js";
import { Selection, secondSelection } from "../static/js/flasher/select.js";
import { codecPresent, decideCodec, DecisionError } from "../static/js/flasher/decide.js";
import { findKey, readBootKey } from "../static/js/flasher/bootkey.js";
import { deviceKind } from "../static/js/flasher/origbackup.js";
import { codecSegments, readCodec } from "../static/js/flasher/codecsave.js";
import { detect, convertersFor } from "../static/js/flasher/codeplug.js";
import * as crumbs from "../static/js/flasher/trail.js";
import * as diag from "../static/js/diag.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const json = (n) => JSON.parse(readFileSync(join(DIR, n), "utf8"));
const bin = (n) => new Uint8Array(readFileSync(join(DIR, n)));
const fx = json("fixtures.json");
const fb = json("flash-boards.json");
const stock = bin("stock.bin");
const image = bin("image.bin");
const board = fb.boards.dm1701;
const profiles = { [fx.stock_sha256]: fx.profile };
const noWait = { wait: async () => {} };

test("CRC-16/CCITT-FALSE check value and frames", () => {
	assert.equal(crc16(new TextEncoder().encode("123456789")), 0x29B1);
	const f = frame(0x02, 0x41, new Uint8Array([1, 2, 3]));
	const [p] = parseFrames(f);
	assert.equal(p.cmd, 0x02);
	assert.deepEqual([...p.payload], [1, 2, 3]);
});

test("crc32 check value", () => {
	assert.equal(crc32(new TextEncoder().encode("123456789")), 0xCBF43926);
});

test("key derivation matches rfoundry", async () => {
	const key = await stockfw.deriveKey(stock, await sha256(fromHex(fx.key)), fb);
	assert.equal(toHex(key), fx.key);
	assert.equal(toHex(key), fx.derived_key);
});

// The MD-380 image is far less zero-dominated: the column vote misses hundreds of columns and only the byte-pair
// refinement finds the key (issue 119). Synthetic file from fixtures.py, the same key as rfoundry gives
test("key derivation refines a bad vote (MD-380-like file)", async () => {
	const m = fx.md380like;
	assert.ok(m.vote_wrong > 200, `the vote alone should be far off (${m.vote_wrong} columns)`);
	const key = await stockfw.deriveKey(bin("stock-md380like.bin"), await sha256(fromHex(m.key)), fb);
	assert.equal(toHex(key), m.key);
	assert.equal(toHex(key), m.derived_key);
});

// Opt-in: a real TYT updater file (never in the repository), e.g. RFOUNDRY_MD380_STOCK="MD-380-D2.32(AD).bin" site/tests/run.sh
test("key derivation from a real MD-380 updater file", { skip: !process.env.RFOUNDRY_MD380_STOCK && "set RFOUNDRY_MD380_STOCK" }, async () => {
	const key = await stockfw.deriveKey(new Uint8Array(readFileSync(process.env.RFOUNDRY_MD380_STOCK)), fb.boards.md380.key_sha256, fb);
	assert.equal(await sha256(key), fb.boards.md380.key_sha256);
});

// A read of the internal flash of a radio on its stock firmware gives the codec without a key, placed as rfoundry places
// it (fixtures.py flash_readout: a synthetic MD-UV380 V19.26 build); a changed byte or a blank flash gives nothing
test("the codec from a flash readout matches rfoundry", async () => {
	const r = fx.readout;
	const rprofiles = { [r.stock_sha256]: r.profile };
	const flash = bin("flash-mduv380.bin");
	const got = await stockfw.fromFlash(flash, fb, rprofiles);
	assert.equal(got.profile, r.profile);
	assert.deepEqual(await Promise.all(got.segments.map(async ([a, d]) => [a, await sha256(d), d.length])), r.placed);
	const fromStock = await stockfw.extract(bin("stock-mduv380.bin"), fromHex(r.key), fb, rprofiles);
	assert.deepEqual(fromStock.segments, got.segments);
	const bad = flash.slice();
	bad[r.profile.windows[0][0] - 0x08000000 + 100] ^= 1;
	assert.equal(await stockfw.fromFlash(bad, fb, rprofiles), null);
	assert.equal(await stockfw.fromFlash(new Uint8Array(0x100000).fill(0xFF), fb), null);
	// picked on the page, a readout is named but not taken: the page asks for the manufacturer's file
	const withR = { ...fb, profiles: rprofiles };
	const opened = await vendorfile.openVendorFile("dump.bin", flash, withR, r.profile.board);
	assert.equal(opened.best.match.kind, "readout");
	for (const need of ["codec", "key"]) assert.equal(explain.pickProblem(opened, r.profile.board, { need }).problem, "not-vendor", need);
	assert.match(vendorfile.describe(opened, withR, r.profile.board)[0], /manufacturer's firmware file instead/);
});

// A build whose code doesn't fit after its tables (RT3S V219.60): the code at the start of sector 10, below the
// tables, the same from the stock file and from a readout as rfoundry places it
test("code placed before the tables matches rfoundry", async () => {
	const r = fx.readout_v21960;
	const rprofiles = { [r.stock_sha256]: r.profile };
	assert.equal(r.profile.placement.code, 0x080C0000);
	assert.ok(r.profile.placement.code + r.profile.windows[0][1] <= r.profile.windows[1][0]);
	const got = await stockfw.fromFlash(bin("flash-rt3s-v21960.bin"), fb, rprofiles);
	assert.deepEqual(await Promise.all(got.segments.map(async ([a, d]) => [a, await sha256(d), d.length])), r.placed);
	const fromStock = await stockfw.extract(bin("stock-rt3s-v21960.bin"), fromHex(r.key), fb, rprofiles);
	assert.deepEqual(fromStock.segments, got.segments);
	assert.deepEqual(fromStock.segments.map(([a]) => a), [0x080C0000, 0x080E322C, fb.descriptor.addr]);
});

// Every board with stock files: each file's profile in the flasher data, its codec the board's, its layout inside the
// flash the board leaves to the codec and below the descriptor
test("stock-file boards: profiles and layouts", () => {
	for (const b of Object.values(fb.boards).filter((x) => Object.values(fb.profiles).some((p) => p.board === x.id))) {
		const profs = Object.values(fb.profiles).filter((p) => p.board === b.id);
		assert.deepEqual(profs.map((p) => p.name).sort(), [...b.codec.sources].sort(), b.id);
		for (const p of profs) {
			assert.equal(p.codec_profile, b.codec.id, p.name);
			// a file for another radio (file_radio) gives the codec only, encrypted with that radio's key
			if (p.file_radio) assert.notEqual(p.key_sha256, b.key_sha256, p.name);
			else assert.equal(p.key_sha256, b.key_sha256, p.name);
			const lay = stockfw.layoutWindows(p, fb);
			for (const [a, n] of lay) assert.ok(a + n <= b.flash_end && b.codec.windows.some(([wa, wn]) => wa === a && wn === n), p.name);
			if (p.placement) assert.ok(lay.slice(0, -1).every(([a, n]) => a + n <= fb.descriptor.addr), p.name);
		}
	}
	const radio = json("radios.json").radios.find((r) => r.id === "mduv380");
	assert.ok(radio.flash.bootloader.length > 0 && radio.flash.build_options.some((o) => o.name === "POWER"));
});

// vendorfile.js: whatever the user picks, every file in it identified against every radio
const radioX = async (extra = {}) => ({ ...fb, profiles: {}, known_files: {}, c7000: null,
	boards: { x: { id: "x", name: "Radio X", key_sha256: await sha256(fromHex(fx.key)), app_base: fx.profile.segments.at(-1)[0] } }, ...extra });
const ole = () => { const d = new Uint8Array(70000); d.set([0xD0, 0xCF, 0x11, 0xE0]); return d; };

test("vendor file: a .bin, or the firmware out of a zip with updaters, documents and macOS copies", async () => {
	const fbX = await radioX({ profiles: { [fx.stock_sha256]: { ...fx.profile, board: "x" } } });
	const plain = await vendorfile.openVendorFile("x.bin", stock, fbX, "x");
	assert.equal(plain.best.data, stock);
	assert.equal(plain.best.match.kind, "codec");
	const exe = new Uint8Array(70000); exe.set([0x4D, 0x5A]);
	const z = await zip([
		{ name: "Firmware 2.32/Upgrade.exe", data: exe },
		{ name: "Firmware 2.32/Operation.doc", data: ole() },
		{ name: "Firmware 2.32/readme.txt", data: "x".repeat(70000) },
		{ name: "Firmware 2.32/MD-380-D2.32(AD).bin", data: stock },
		{ name: "__MACOSX/Firmware 2.32/._MD-380-D2.32(AD).bin", data: new Uint8Array(212) },
	]);
	const got = await vendorfile.openVendorFile("TYT-Tytera-MD-380-FW-v232.zip", z, fbX, "x");
	assert.equal(got.best.path, "Firmware 2.32/MD-380-D2.32(AD).bin");
	assert.equal(got.files.length, 1);
	assert.deepEqual(got.skipped.map((s) => s.why), ["a Windows program", "an Office document", "a text file"]);
	const lines = vendorfile.describe(got, fbX, "x");
	assert.ok(lines[0].endsWith("(used)") && lines.some((l) => /Upgrade\.exe: skipped, a Windows program/.test(l)), lines.join("\n"));
	// a zip in a zip, as some dealers repack the vendor's
	const nested = await vendorfile.openVendorFile("dealer.zip", await zip([{ name: "inner/fw.zip", data: z }]), fbX, "x");
	assert.equal(nested.best.data.length, stock.length);
});

test("vendor file: several builds of one radio, the one with the codec first", async () => {
	// TYT's MD-UV380 zips hold a CSV and a REC build
	const other = stock.slice();
	other[other.length - 1] ^= 0xFF;
	const two = await zip([{ name: "B-REC.bin", data: other }, { name: "A-CSV.bin", data: stock }]);
	const both = await radioX({ profiles: { [fx.stock_sha256]: { ...fx.profile, board: "x" }, [await sha256(other)]: { ...fx.profile, board: "x" } } });
	assert.equal((await vendorfile.openVendorFile("fw.zip", two, both, "x")).best.path, "A-CSV.bin");
	// only B mapped: B, whatever its name (A still gives the key)
	const onlyB = await radioX({ profiles: { [await sha256(other)]: { ...fx.profile, board: "x" } } });
	const got = await vendorfile.openVendorFile("fw.zip", two, onlyB, "x");
	assert.equal(got.best.path, "B-REC.bin");
	assert.equal(got.files.find((f) => f.path === "A-CSV.bin").match.kind, "codec-unmapped");
});

test("vendor file: an unknown build is told apart by the bootloader key, and its codec found without a recipe", async () => {
	const fbX = await radioX();
	const got = await vendorfile.openVendorFile("new.bin", stock, fbX, "x");
	const m = got.best.match;
	assert.equal(m.board, "x");
	assert.equal(m.kind, "codec-unmapped");
	assert.equal(toHex(m.key), fx.key);
	assert.ok(m.codecAt >= fbX.boards.x.app_base);
	assert.match(vendorfile.describe(got, fbX, "x")[0], /no recipe for this build yet \(the bootloader key works\) \(used\)/);
	// the same file for another radio: named, not used
	const fbY = { ...fbX, boards: { ...fbX.boards, y: { id: "y", name: "Radio Y" } } };
	const y = await vendorfile.openVendorFile("new.bin", stock, fbY, "y");
	assert.equal(y.best, null);
	assert.match(vendorfile.describe(y, fbY, "y")[0], /for the Radio X, not this radio/);
	// a container no known key opens
	const z = await vendorfile.openVendorFile("new.bin", stock, { ...fbX, boards: {} }, "x");
	assert.equal(z.best, null);
	assert.match(z.files[0].match.why, /bootloader key RadioFoundry doesn't know/);
});

test("vendor file: only a vendor container the page can't use is offered for analysis", async () => {
	const fbX = await radioX();
	// the codec of a build without a map: offered, with what was found
	const unmapped = vendorfile.analysisCandidate(await vendorfile.openVendorFile("new.bin", stock, fbX, "x"), fbX);
	assert.equal(unmapped.reason, "codec-unmapped");
	// a container no known key opens
	const nokey = { ...fbX, boards: {} };
	assert.equal(vendorfile.analysisCandidate(await vendorfile.openVendorFile("new.bin", stock, nokey, "x"), nokey).reason, "key-unknown");
	// a mapped build: nothing to send
	const mapped = await radioX({ profiles: { [fx.stock_sha256]: { ...fx.profile, board: "x" } } });
	assert.equal(vendorfile.analysisCandidate(await vendorfile.openVendorFile("x.bin", stock, mapped, "x"), mapped), null);
	// not a vendor container (a readout, anything else), or too large: never offered
	const other = new Uint8Array(100000).fill(0x5A);
	assert.equal(vendorfile.analysisCandidate(await vendorfile.openVendorFile("dump.bin", other, fbX, "x"), fbX), null);
	assert.equal(vendorfile.analysisCandidate(await vendorfile.openVendorFile("new.bin", stock, fbX, "x"), fbX, "x", stock.length - 1), null);
});

// OPENDIGITALRADIO-J: on the MD-380's page, with the MD-380's key, an MD-UV380 file matched its profile by SHA-256 and
// failed only when decrypted, as "decrypted code window does not match (wrong key?)". Now refused by name, before
// any decryption, whatever key is passed
test("a file for another radio is refused by name, never blamed on the key", async () => {
	const other = Object.keys(fb.boards).find((b) => b !== fx.profile.board && fb.boards[b].key_sha256);
	const err = await stockfw.extract(stock, new Uint8Array(fb.key_len), fb, profiles, other).catch((e) => e);
	assert.ok(err instanceof stockfw.StockError);
	assert.equal(err.code, "other-radio");
	assert.equal(err.params.board, fx.profile.board);
	assert.match(err.message, new RegExp(`for the ${fb.boards[fx.profile.board].name}, not the ${fb.boards[other].name}`));
	assert.doesNotMatch(err.message, /key/);
	assert.deepEqual(explain.errorProblem(err), { problem: "other-radio", board: fx.profile.board, file: fx.profile.name, known: null, raw: err.message });
	// the radio's own file goes through
	assert.equal((await stockfw.extract(stock, fromHex(fx.key), fb, profiles, fx.profile.board)).segments.length, 3);
});

// The same with the real files: RFOUNDRY_MD380_STOCK (any MD-380 file, for its key) and RFOUNDRY_MDUV380_STOCK (an
// MD-UV380 19.26 file)
test("OPENDIGITALRADIO-J with the real files", { skip: !(process.env.RFOUNDRY_MD380_STOCK && process.env.RFOUNDRY_MDUV380_STOCK) && "set RFOUNDRY_MD380_STOCK and RFOUNDRY_MDUV380_STOCK" }, async () => {
	const md380 = await vendorfile.openVendorFile("md380.bin", new Uint8Array(readFileSync(process.env.RFOUNDRY_MD380_STOCK)), fb, "md380");
	const key = md380.best.match.key || await stockfw.deriveKey(md380.best.data, fb.boards.md380.key_sha256, fb);
	const uv = new Uint8Array(readFileSync(process.env.RFOUNDRY_MDUV380_STOCK));
	await assert.rejects(stockfw.extract(uv, key, fb), /window does not match/);	// as the live page failed
	await assert.rejects(stockfw.extract(uv, key, fb, fb.profiles, "md380"), (e) => e.code === "other-radio" && /MD-UV380/.test(e.message));
	// and the page never gets there: the opener names the file's radio and uses nothing
	const opened = await vendorfile.openVendorFile("uv.bin", uv, fb, "md380");
	assert.equal(opened.best, null);
	assert.equal(explain.pickProblem(opened, "md380").problem, "other-radio");
	assert.equal(vendorfile.analysisCandidate(opened, fb, "md380"), null);
});

// explain.js: what the user picked sorted into the problem the page explains
test("a file that can't be used is explained: another radio, not a vendor file, damaged, unmapped, unknown key", async () => {
	const fbX = await radioX();
	const fbY = { ...fbX, boards: { ...fbX.boards, y: { id: "y", name: "Radio Y" } } };
	const pick = async (name, data, f = fbX, board = "x", opts) => explain.pickProblem(await vendorfile.openVendorFile(name, data, f, board), board, opts);
	// a build of this radio without a codec map: the codec can't be taken, but a restore of the original firmware can use it
	assert.deepEqual(await pick("new.bin", stock), { problem: "unmapped", file: "new.bin", known: null, key: true });
	assert.equal(await pick("new.bin", stock, fbX, "x", { need: "key" }), null);
	// a mapped build: nothing wrong
	assert.equal(await pick("x.bin", stock, await radioX({ profiles: { [fx.stock_sha256]: { ...fx.profile, board: "x" } } })), null);
	// the same file on another radio's page, for either need
	assert.deepEqual(await pick("new.bin", stock, fbY, "y"), { problem: "other-radio", file: "new.bin", board: "x", known: null });
	assert.equal((await pick("new.bin", stock, fbY, "y", { need: "key" })).problem, "other-radio");
	// a vendor container no known key opens: another model, or a modified build
	assert.equal((await pick("new.bin", stock, { ...fbX, boards: {} })).problem, "wrong-key");
	// another firmware project's image, a plain readout without a known codec, or a zip of documents
	assert.equal((await pick("other-project.bin", new Uint8Array(100000).fill(0x5A))).problem, "not-vendor");
	assert.deepEqual(await pick("docs.zip", await zip([{ name: "manual.doc", data: ole() }])), { problem: "not-vendor", file: "manual.doc" });
	// cut short (an interrupted download) or a damaged zip
	assert.equal((await pick("cut.bin", stock.slice(0, stock.length - 5000))).problem, "damaged");
	const z = await zip([{ name: "fw.bin", data: stock }]);
	const bad = z.slice();
	bad[60] ^= 0xFF;
	assert.equal((await pick("fw.zip", bad)).problem, "damaged");
	// the send offer: never for another radio's file, which the page names instead
	assert.equal(vendorfile.analysisCandidate(await vendorfile.openVendorFile("new.bin", stock, fbY, "y"), fbY, "y"), null);
	assert.equal(vendorfile.analysisCandidate(await vendorfile.openVendorFile("new.bin", stock, fbX, "x"), fbX, "x").reason, "codec-unmapped");
	// a file identified for this radio that failed later: offered only if it is a vendor container within the limit
	assert.equal(vendorfile.offerFile({ path: "a.bin", data: stock }, fbX, "internal").reason, "internal");
	assert.equal(vendorfile.offerFile({ path: "a.bin", data: new Uint8Array(100000) }, fbX, "internal"), null);
	// errors that aren't about a file stay as they are
	assert.equal(explain.errorProblem(new Error("stopped")), null);
	assert.equal(explain.errorProblem(new stockfw.StockError("x", "internal")).problem, "internal");
});

// A known build of this radio without a codec map (stockfw KNOWN_FILES only): named, its key used, the codec refused
// with the version, the file offered for analysis, and every supported file listed to pick instead
test("a known build without a codec map: the version named, the file offered, the supported files listed", async () => {
	const sources = ["Radio A V1 (a-v1.bin)", "Radio A V2 (a-v2.bin)"];
	const fbX = await radioX({ known_files: { [fx.stock_sha256]: "Radio A V0.9" } });
	fbX.boards.x.codec = { sources };
	const opened = await vendorfile.openVendorFile("a-v09.bin", stock, fbX, "x");
	assert.equal(opened.best.match.kind, "key");
	const p = explain.pickProblem(opened, "x");
	assert.deepEqual(p, { problem: "unmapped", file: "a-v09.bin", known: "Radio A V0.9", key: true });
	assert.ok(explain.OFFER.has(p.problem));
	assert.equal(vendorfile.analysisCandidate(opened, fbX, "x").file, opened.best);
	assert.equal(explain.pickProblem(opened, "x", { need: "key" }), null);
	// the full list, a copy of the board's
	const got = explain.supportedFiles(fbX, "x");
	assert.deepEqual(got, { files: sources, also: [] });
	got.files.push("z");
	assert.equal(fbX.boards.x.codec.sources.length, 2);
	// C-SKY radios: the profiles that describe a whole stock file first, then the other files the sources name; a source
	// that isn't a file (a program flash read) on its own; none for an unknown radio
	const c = { c7000: { boards: { b: {}, d: {} }, profiles: [{ name: "B 001 build", board: "b", stock_file: {} },
		{ name: "B readout", board: "b", stock_file: null }, { name: "C 001", board: "c", stock_file: {} }] },
	boards: { b: { codec: { sources: ["b-002.bin", "B 001 build", "a program flash read of the radio"] } },
		d: { codec: { sources: ["a program flash read of the radio"] } } } };
	assert.deepEqual(explain.supportedFiles(c, "b"), { files: ["B 001 build", "b-002.bin"], also: ["a program flash read of the radio"] });
	assert.deepEqual(explain.supportedFiles(c, "d"), { files: [], also: ["a program flash read of the radio"] });
	assert.deepEqual(explain.supportedFiles({ boards: {} }, "q"), { files: [], also: [] });
	// every C-SKY radio in the data lists at least one stock file, profiles first: those of the boards whose codec it
	// takes before its own (codec_boards: the GD-88's B lists A's files first)
	for (const id of Object.keys(fb.c7000?.boards || {})) {
		const { files } = explain.supportedFiles(fb, id);
		const named = (fb.c7000.boards[id].codec_boards || [id]).flatMap((b) =>
			(fb.c7000.profiles || []).filter((p) => p.board === b && p.stock_file).map((p) => p.name));
		assert.deepEqual(files.slice(0, named.length), named, id);
	}
	// the notice folds a long list, never a short one
	assert.equal(explain.foldSupported(Array(explain.SUPPORTED_OPEN_MAX).fill("f")), false);
	assert.equal(explain.foldSupported(Array(explain.SUPPORTED_OPEN_MAX + 1).fill("f")), true);
});

// The install goes on without the picked file's codec (decide.js): what the codec step says DMR voice depends on
test("keeping the radio's codec with a file that gives none is spelled out", () => {
	const board = { name: "Radio A", keep_codec_supported: true, debuglink_names: ["a"], codec: { id: "a-codec", installed: ["V1"] } };
	const manifest = { codec: { profile: "a-codec" } };
	const un = { problem: "unmapped", file: "a.bin", known: "Radio A V0.9", key: true };
	const keep = (opts) => explain.keepNote(un, decideCodec(board, manifest, opts));
	// nothing verified it: selected, or a version the user named
	assert.equal(keep({ requested: KEEP }), "unverified");
	assert.equal(keep({ stockInstalled: "V1" }), "unverified");
	// the radio reported its codec, or that it has none and keeping was forced
	assert.equal(keep({ probe: { board: "a", codec: "a-codec" } }), "ok");
	assert.equal(keep({ requested: KEEP, probe: { board: "a", codec: null } }), "none");
	// the original firmware, version not given: "unverified" where a stock version keeps the codec in place, "none" on
	// a radio whose stock firmware never does (board.codec.installed empty), and the decision expects no codec, so the
	// done step doesn't call the outcome a failure
	assert.equal(keep({ requested: KEEP, runsStock: true }), "unverified");
	const never = { ...board, codec: { ...board.codec, installed: [] } };
	const kept = decideCodec(never, manifest, { requested: KEEP, runsStock: true });
	assert.equal(kept.mode, KEEP);
	assert.equal(kept.expectCodec, false);
	assert.match(kept.risk, /DMR voice is not available/);
	assert.equal(explain.keepNote(un, kept), "none");
	assert.equal(decideCodec(never, manifest, { requested: KEEP, stockInstalled: "V1" }).expectCodec, false, "a named version too");
	// not known to run its original firmware, or keeping not selected: unchanged
	assert.equal(explain.keepNote(un, decideCodec(never, manifest, { requested: KEEP })), "unverified");
	assert.equal(decideCodec(never, manifest, { requested: KEEP }).expectCodec, true);
	assert.equal(decideCodec(never, manifest, { runsStock: true, haveStock: true }).mode, MERGE);
	assert.throws(() => decideCodec(never, manifest, { runsStock: true }));
	// the codec comes from elsewhere, nothing was decided, or the file is not the issue
	assert.equal(explain.keepNote(un, { mode: MERGE, source: "saved", expectCodec: true }), null);
	assert.equal(explain.keepNote(un, null), null);
	assert.equal(explain.keepNote(null, decideCodec(board, manifest, { requested: KEEP })), null);
	assert.equal(explain.keepNote({ problem: "not-vendor" }, decideCodec(board, manifest, { requested: KEEP })), null);
});

// The "current firmware" step: four choices; "Another open firmware" and "Other / Not sure" are both kind "unknown" to
// the install (the codec decision, the steps), told apart only for the pressed button and the report
test("the current firmware choices: four, two of them the same to the install", () => {
	assert.deepEqual(explain.NOW_CHOICES, ["rfoundry", "stock", "openfw", "unknown"]);
	assert.equal(explain.nowChoice(null), null);
	for (const id of ["stock", "openfw", "unknown"]) assert.equal(explain.nowChoice(explain.nowFor(id)), id);
	assert.equal(explain.nowChoice({ kind: "rfoundry", probe: {} }), "rfoundry");
	assert.deepEqual(explain.nowFor("stock"), { kind: "stock", version: null });
	assert.equal(explain.nowFor("openfw").kind, "unknown");
	assert.equal(explain.nowFor("unknown").kind, "unknown");
	// the same decision either way
	const b = { name: "Radio A", keep_codec_supported: true, debuglink_names: ["a"], codec: { id: "a-codec", installed: [] } };
	const decide = (now) => decideCodec(b, { codec: { profile: "a-codec" } }, { haveStock: true, probe: null,
		stockInstalled: now.kind === "stock" ? now.version : null, runsStock: now.kind === "stock" });
	assert.deepEqual(decide(explain.nowFor("openfw")), decide(explain.nowFor("unknown")));
	// every choice has its title and help line
	const en = JSON.parse(readFileSync(new URL("../i18n/en.json", import.meta.url), "utf8"));
	for (const id of explain.NOW_CHOICES) assert.ok(en[`flash.now.${id}`] && en[`flash.now.${id}_text`], id);
});

// The update mode steps show the radio's own picture from the data (radiotop.js), never a list of radios: every radio
// gets one from the site build (site/tests/radio_images_test.py renders each)
test("the update mode picture comes from the radio's data", () => {
	assert.equal(pictureSrc({ id: "q", frame_image: "static/img/radios/q-frame.svg" }), "static/img/radios/q-frame.svg");
	assert.equal(pictureSrc({ id: "q" }), null);
	assert.equal(pictureSrc(null), null);
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	// every bootloader step list sits beside the picture
	const lists = [...src.matchAll(/S\.radio\.flash\.bootloader\.map/g)].length;
	assert.ok(lists >= 3);
	assert.equal([...src.matchAll(/withPicture\(h\("ol", \{ class: "steps[^"]*" \}, S\.radio\.flash\.bootloader\.map/g)].length, lists);
});

// app.js needs the DOM, so its source is checked: the bootloader route's Install asks once more (nocodec.js) when the
// install keeps a codec known to be missing, before anything is disabled or written (c7000ui and iapui tests: the others)
test("the bootloader route's Install asks before an install without a codec", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const body = src.slice(src.indexOf('const write = button(t("flash.write.go")'));
	const ask = body.indexOf("confirmNoCodec(");
	assert.ok(ask > 0, "confirmNoCodec called from the write button");
	assert.ok(ask < body.indexOf("write.disabled = true") && ask < body.indexOf("flashStarted("), "asked before the write starts");
	assert.match(body.slice(0, ask), /S\.decision\?\.expectCodec === false/);
	// only a forced Keep gives such a decision: going back drops it, so a stock file picked there is used
	assert.match(body.slice(0, ask), /S\.requested = null; S\.step--/);
});

// app.js needs the DOM, so its source is checked: the bar under every step but the last offers Report a Problem, since
// a page stuck waiting on the radio shows no error and so no error's button (#446); the done steps have their own
test("every step's nav bar offers Report a Problem", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const back = src.slice(src.indexOf('h("div", { class: "nav-back" }'), src.indexOf("info, fwd));"));
	assert.match(back, /step === "done" \? null : h\("span", \{ class: "nav-report" \}, reportButton\(\)\)/);
	// hidden while the step shows its own (one button, not two); the selector names every class those carry
	const css = readFileSync(new URL("../static/css/site.css", import.meta.url), "utf8");
	assert.match(css, /#flasher:has\(\.report-line, \.report-reported, \.report-offer\) \.nav-report \{ display: none; \}/);
	const rep = readFileSync(new URL("../static/js/report.js", import.meta.url), "utf8");
	assert.match(rep, /class: "report-line small"/);
	assert.match(rep, /class: "report-reported small"/);
	const done = src.slice(src.indexOf("function doneView("));
	assert.match(done.slice(0, done.indexOf("\n}\n") + 3), /t\("report\.something_wrong"\), " ", reportButton\(\)/);
	const c7 = readFileSync(new URL("../static/js/flasher/c7000ui.js", import.meta.url), "utf8");
	assert.match(c7, /t\("report\.something_wrong"\), " ", reportButton\(\)/);
	assert.match(c7, /class: "notice report-offer" \}[^\n]*\n[^\n]*reportButton\(\{ quiet: false \}\)/);
});

test("verified satellite installs and updates immediately offer the TLE updater", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const done = src.slice(src.indexOf("function doneView()"));
	const body = done.slice(0, done.indexOf("\n}\n") + 3);
	assert.match(body, /\(S\.task === "install" \|\| S\.task === "update"\) && !S\.sim/);
	assert.match(body, /if \(features\.has\("SATELLITE_TLE"\)\)/);
	assert.doesNotMatch(body, /satelliteTleAvailable/);
	assert.match(body, /status\.append\(h\("div", \{ class: "notice info" \}, h\("p", \{\}, t\("flash\.done\.satellite_tle_offer"\)\)/);
	assert.match(body, /await dropSerial\(\);\s*location\.assign\(`\$\{HOME\}tools\/satellite\/index\.html`\)/);
	assert.match(body, /const channels = \(\) => bringChannels\(status, \{ finish \}\)/);
	assert.match(body, /if \(!p\) throw await noAnswer/);
	const c7 = readFileSync(new URL("../static/js/flasher/c7000ui.js", import.meta.url), "utf8");
	const c7Done = c7.slice(c7.indexOf("export function doneView()"), c7.indexOf("// After an install over the stock firmware"));
	assert.match(c7Done, /if \(features\.has\("SATELLITE_TLE"\)\)/);
	assert.doesNotMatch(c7Done, /satelliteTleAvailable/);
	assert.match(c7Done, /t\("flash\.done\.satellite_tle_offer"\)/);
	assert.match(c7Done, /status\.append\(h\("div", \{ class: "notice info" \}/);
	assert.match(c7Done, /location\.assign\(`\$\{HOME\}tools\/satellite\/index\.html`\)/);
});

// A report with no error and no step verdict is the user's own ("problem", not a failed flash), and a verdict is
// dropped when the user leaves its step, so Back from a verified install and a report later isn't "problem" for the write
test("a report says failed only for an error or a step's verdict, and the verdict stays with its step", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const meta = src.slice(src.indexOf("function reportMeta("), src.indexOf("function reportAttachments("));
	assert.match(meta, /const last = diag\.lastError\(\);/);
	assert.match(meta, /result: S\.reportResult \|\| \(last \? "failed" : "problem"\)/);
	const render = src.slice(src.indexOf("function render("), src.indexOf("const view = "));
	assert.match(render, /if \(S\.reportStep !== here\) S\.reportResult = null;/);
});

// A bootloader that never answers a USB request fails after the timeout instead of holding the page forever (#446)
test("a USB call the bootloader never answers fails with a timeout", async () => {
	const never = () => new Promise(() => {});
	const ok = async () => ({ status: "ok", data: new DataView(new ArrayBuffer(6)), bytesWritten: 0 });
	const dev = (over = {}) => ({ configuration: { interfaces: [{ interfaceNumber: 0, alternates: [{ interfaceClass: 0xFE, interfaceSubclass: 0x01, interfaceName: "x" }] }] },
		open: async () => {}, close: async () => {}, selectConfiguration: ok, claimInterface: async () => {},
		controlTransferOut: ok, controlTransferIn: ok, ...over });
	const opts = { timeoutMs: 20 };
	await assert.rejects(WebUsbTransport.open(dev({ open: never }), null, opts), /^Error: USB transfer timeout: no reply to open/);
	await assert.rejects(WebUsbTransport.open(dev({ claimInterface: never }), null, opts), /USB transfer timeout: no reply to claim interface/);
	const stuckIn = await WebUsbTransport.open(dev({ controlTransferIn: never }), null, opts);
	await assert.rejects(new Dfu(stuckIn).getStatus(), /USB transfer timeout: no reply to request 3 in 0.02 s/);
	assert.equal(await stuckIn.stringDescriptor(1), null);	// a string the radio won't give is just missing
	const stuckOut = await WebUsbTransport.open(dev({ controlTransferOut: never }), null, opts);
	await assert.rejects(stuckOut.out(1, 0), /USB transfer timeout/);
	// an answer in time is used as before
	const fine = await WebUsbTransport.open(dev(), null, opts);
	assert.equal((await fine.in(3, 6)).length, 6);
});

// app.js needs the DOM, so what it must keep is checked in its source: whyNoAnswer() is async, so a noAnswer() that
// isn't awaited throws a Promise and the user reads "[object Promise]"; a radio that answered with the open-firmware
// CPS gets the next step, not the cable and driver tips; every string it picks exists
test("the flasher page awaits noAnswer and explains an open-firmware answer", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	const en = JSON.parse(readFileSync(new URL("../i18n/en.json", import.meta.url), "utf8"));
	const calls = [...src.matchAll(/(\S+)\s+noAnswer\(/g)].filter((m) => m[1] !== "function");
	assert.ok(calls.length >= 4, "noAnswer calls found");
	for (const m of calls) assert.equal(m[1], "await", `noAnswer() not awaited: ${m[0]}`);
	// the connect failures outside the current firmware step go through connectHelp, with a key that exists
	const helps = [...src.matchAll(/connectHelp\(e, "([\w.]+)"\)/g)].map((m) => m[1]);
	assert.deepEqual(helps.sort(), ["flash.backup.openfw_next", "flash.done.openfw_next", "flash.radio.openfw_next", "flash.update.not_rfoundry"]);
	for (const k of [...helps, "flash.err.rfoundry_nodebug_next", "flash.now.openfw_switch", "flash.now.openfw_use",
		"flash.problem.unmapped.also", "flash.problem.unmapped.only"]) assert.ok(en[k], k);
	// the done step names the build it just wrote, so RadioFoundry without the debug link is told apart
	assert.match(src, /noAnswer\(link, \{ written: S\.firmware\?\.manifest \}\)/);
});

// A file known to hold no codec (stockfw.NO_CODEC_FILES), bare or zipped with small language files: named by its
// SHA-256 with rfoundry's words, never a codec source, a key or a restore. The real file stays out of the repository:
// a stand-in registered under its own hash (fixtures.py no_codec)
test("a file known to hold no codec is named and refused as rfoundry refuses it", async () => {
	const nc = fx.no_codec;
	assert.equal(fb.no_codec_files[nc.real_sha256].board, "dm1701");
	const data = bin("nocodec.bin");
	const f = { ...fb, no_codec_files: { ...fb.no_codec_files, [nc.sha256]: fb.no_codec_files[nc.real_sha256] } };
	const m = await vendorfile.identifyFile(data, f, "dm1701");
	assert.deepEqual([m.board, m.problem, m.how, m.why], [null, "not-vendor", "sha256", nc.message]);
	await assert.rejects(stockfw.extract(data, null, f), (e) => e.message === nc.message && e.code === "not-vendor");
	const gla = new Uint8Array(4772).fill(0x41);
	const z = await zip([{ name: "fw.bin", data }, { name: "German.gla", data: gla }, { name: "French.gla", data: gla }]);
	for (const [name, d] of [["fw.bin", data], ["fw.zip", z]]) {
		const opened = await vendorfile.openVendorFile(name, d, f, "dm1701");
		assert.equal(opened.best, null, name);
		for (const need of ["codec", "key"]) assert.equal(explain.pickProblem(opened, "dm1701", { need }).problem, "not-vendor", name);
		assert.equal(vendorfile.analysisCandidate(opened, f, "dm1701"), null, name);
		assert.ok(vendorfile.describe(opened, f, "dm1701")[0].includes(nc.message), name);
	}
	// without the entry it is still refused, only not named
	assert.equal((await vendorfile.identifyFile(data, fb, "dm1701")).problem, "not-vendor");
});

test("the known file without a codec, the real one", { skip: !process.env.RFOUNDRY_NOCODEC_FILE && "set RFOUNDRY_NOCODEC_FILE (the .bin or its .zip)" }, async () => {
	const d = new Uint8Array(readFileSync(process.env.RFOUNDRY_NOCODEC_FILE));
	const opened = await vendorfile.openVendorFile("picked", d, fb, "dm1701");
	const f = opened.files.find((x) => fb.no_codec_files[x.match.sha]);
	assert.ok(f, "no file in the pick has a NO_CODEC_FILES hash");
	assert.equal(f.match.problem, "not-vendor");
	assert.equal(explain.pickProblem(opened, "dm1701").problem, "not-vendor");
});

test("an error report names the picked file and what was found, never its bytes", async () => {
	const fbX = await radioX();
	const opened = await vendorfile.openVendorFile("fw.zip", await zip([{ name: "a/new.bin", data: stock }, { name: "a/setup.exe", data: (() => { const d = new Uint8Array(70000); d.set([0x4D, 0x5A]); return d; })() }]), fbX, "x");
	const ctx = explain.vendorContext({ boardId: "x", picked: { name: "fw.zip", size: 123, sha256: "ab".repeat(32) }, opened,
		problem: { problem: "unmapped", raw: "no codec map" }, keySource: "file", decision: { mode: "merge", source: "stock" } });
	assert.equal(ctx.board, "x");
	assert.deepEqual(ctx.picked, { name: "fw.zip", size: 123, sha256: "ab".repeat(32) });
	assert.deepEqual(ctx.files, [{ path: "a/new.bin", size: stock.length, sha256: await sha256(stock), board: "x", kind: "codec-unmapped", how: "key", known: null, problem: null }]);
	assert.deepEqual(ctx.skipped, [{ path: "a/setup.exe", problem: "not-firmware" }]);
	assert.equal(ctx.used, "a/new.bin");
	assert.equal(ctx.key, "file");
	assert.deepEqual(ctx.problem, { problem: "unmapped", board: null, raw: "no codec map" });
	const text = JSON.stringify(ctx);
	assert.ok(!text.includes("bytes>") && text.length < 2000, "no file contents");
	assert.equal(explain.vendorContext({}), null);
});

// Restoring the original firmware takes any build of the radio, mapped or not: the key and the application come from
// it, not the codec. A build without a profile still writes its whole application back
test("the original firmware goes back from a build without a codec profile", async () => {
	const fbX = await radioX();
	const opened = await vendorfile.openVendorFile("new.bin", stock, fbX, "x");
	const m = opened.best.match;
	assert.equal(m.kind, "codec-unmapped");
	const xb = { ...board, id: "x", app_base: fbX.boards.x.app_base };
	const plan = planStock(opened.best.data, m.key, xb, fbX);
	const [addr, app] = stockfw.stockApplication(opened.best.data, m.key, xb, fbX);
	assert.equal(addr, xb.app_base);
	assert.ok(plan.totalBlocks > 0 && plan.totalBlocks * 1024 >= app.length);
	// the same application the profiled file gives
	const [, known] = stockfw.stockApplication(stock, fromHex(fx.key), board, fb);
	assert.deepEqual(app, known);
	// not this radio's: the key can't come from it, and the page says why before it gets there
	await assert.rejects(stockfw.deriveKey(new Uint8Array(100000).fill(0x5A), fbX.boards.x.key_sha256, fbX), (e) => e.code === "not-vendor");
});

test("codec extraction checks every window", async () => {
	const { segments: segs } = await stockfw.extract(stock, fromHex(fx.key), fb, profiles);
	assert.equal(segs.length, 3);	// code (moved), tables, descriptor
	const bad = fromHex(fx.key);
	bad[5] ^= 1;
	await assert.rejects(stockfw.extract(stock, bad, fb, profiles), stockfw.StockError);
});

test("keep and merge plans match plan.py", async () => {
	const { profile, segments: codec } = await stockfw.extract(stock, fromHex(fx.key), fb, profiles);
	assert.deepEqual(makePlan(board, [[board.app_base, image]], KEEP).describe(), fx.keep);
	assert.deepEqual(makePlan(board, [[board.app_base, image]], MERGE, codec, stockfw.layoutWindows(profile, fb)).describe(),
		fx.merge);
	assert.throws(() => makePlan(board, [[board.app_base, image]], MERGE), PlanError);
	assert.throws(() => makePlan(board, [[0x08074000, image]], KEEP), PlanError);
});

test("the codec is placed as stockfw.py places it: code moved, tables cut, descriptor", async () => {
	const { segments: codec } = await stockfw.extract(stock, fromHex(fx.key), fb, profiles);
	assert.deepEqual(await Promise.all(codec.map(async ([a, d]) => [a, await sha256(d), d.length])), fx.placed);
	const [, , [da, desc]] = codec;
	assert.equal(da, 0x080FFF80);
	assert.equal(u32le(desc, 0), 0x43534544);
	assert.equal(u32le(desc, 124), crc32(desc.subarray(0, 124)));
	const prof = Object.values(profiles)[0];
	const noMap = { ...prof, map: null, windows: [[prof.windows[0][0], prof.windows[0][1], "0".repeat(64)], ...prof.windows.slice(1)] };
	await assert.rejects(stockfw.place(noMap, [[0, new Uint8Array(4)], [0, new Uint8Array(4)]], fb), stockfw.StockError);
});

test("a manifest with a second range (an image from before the codec moved) is refused", async () => {
	const two = JSON.parse(JSON.stringify(fx.manifest));
	two.ranges.push({ addr: "0x080A0000", size: 16 });
	await assert.rejects(verify(two, image, fb), ManifestError);
	assert.throws(() => makePlan(board, [[board.app_base, image], [0x080A0000, new Uint8Array(16)]], KEEP), PlanError);
});

test("manifest from rfoundry verifies; tampering is refused", async () => {
	assert.equal((await verify(fx.manifest, image, fb)).id, "dm1701");
	await assert.rejects(verify(fx.manifest, image, fb, "md380"), ManifestError);
	const bad = image.slice();
	bad[100] ^= 1;
	await assert.rejects(verify(fx.manifest, bad, fb), ManifestError);
});

test("an image that names another radio is refused, one that names its own or none is not", async () => {
	const [own, other] = [fb.boards.dm1701, fb.boards.md380];
	const check = async (text) => {
		const img = concat(new Uint8Array(4096).fill(0x55), new TextEncoder().encode(text), new Uint8Array(64));
		return verify(await forDevBuild(own, img), img, fb, own.id);
	};
	const name = (b) => `${b.debuglink_names[0]}\0`;
	await assert.rejects(check(name(other)), (e) => e instanceof ManifestError && e.message.includes(other.name));
	assert.equal(fb.boards.d578uva.debuglink_names[0].startsWith(fb.boards.d578uv.debuglink_names[0]), true);
	const both = new TextEncoder().encode(name(fb.boards.d578uv) + name(fb.boards.d578uva));
	assert.throws(() => checkNames(fb.boards.d578uv, both, fb), ManifestError, "the longer name says which radio");
	checkNames(fb.boards.d578uva, both, fb);
	for (const text of [name(own), name(own) + name(other), `${other.debuglink_names[0]}X`, ""])
		assert.equal((await check(text)).id, own.id);
});

test("the application alone is refused on a radio whose install image starts with the BL2", async () => {
	const boards = Object.values(fb.boards).filter((b) => b.bl2 && b.family === "anytone-update");
	assert.ok(boards.length, "a radio with a BL2");
	for (const b of boards) {
		// an image linked at base: the mark and the flash it needs, in KB, in its vector table (app_need.h)
		const linked = (base, n = 300001) => {
			const img = new Uint8Array(n), v = new DataView(img.buffer);
			v.setUint32(28, 0x50414652, true);
			v.setUint32(32, (96 << 16) | Math.ceil((base - b.rom_base + n) / 1024), true);
			return img;
		};
		const check = async (img) => verify(await forDevBuild(b, img), img, fb, b.id);
		const alone = linked(b.app_base + b.bl2.size);
		await assert.rejects(check(alone), (e) => e instanceof ManifestError && /_install\.bin/.test(e.message));
		const install = new Uint8Array(b.bl2.size + alone.length);
		install.set(fromHex(b.bl2.head), 0);
		install.set(alone, b.bl2.size);
		assert.equal((await check(install)).id, b.id);
		assert.equal((await check(linked(b.app_base))).id, b.id, "a build from before the radio had a BL2");
	}
});

test("zip round trip", async () => {
	const big = new Uint8Array(100000).fill(0xFF);
	const z = await zip([{ name: "a.txt", data: "hello" }, { name: "b.bin", data: big }]);
	const m = await unzip(z);
	assert.equal(new TextDecoder().decode(m.get("a.txt")), "hello");
	assert.equal(m.get("b.bin").length, 100000);
	assert.ok(z.length < 2000, "0xFF fill compresses");
});

test("codec decision follows rfoundry's rules", () => {
	const m = fx.manifest;
	assert.equal(decideCodec(board, m, { probe: { board: "DM-1701", codec: board.codec.id } }).mode, KEEP);
	assert.equal(decideCodec(board, m, { probe: { board: "DM-1701", codec: "absent" }, haveStock: true }).mode, MERGE);
	assert.throws(() => decideCodec(board, m, { probe: { board: "DM-1701", codec: "absent" } }), DecisionError);
	// no stock firmware keeps the codec where RadioFoundry does: the stock file is needed
	assert.throws(() => decideCodec(board, m, { stockInstalled: "V02.06 CSV" }), DecisionError);
	assert.equal(decideCodec(board, m, { stockInstalled: "V02.06 CSV", haveStock: true }).mode, MERGE);
	assert.equal(decideCodec(board, m, { stockInstalled: "V02.03 CSV", haveStock: true }).mode, MERGE);
	// RadioFoundry from before the codec moved reports the old id: its codec is in flash this firmware overwrites
	assert.throws(() => decideCodec(board, m, { probe: { board: "DM-1701", codec: "dm1701-v0206-csv" } }), DecisionError);
	assert.equal(decideCodec(board, m, { probe: { board: "DM-1701", codec: "dm1701-v0206-csv" }, haveStock: true }).mode, MERGE);
	assert.throws(() => decideCodec(board, m, {}), DecisionError);
	assert.throws(() => decideCodec(fb.boards.md380, m, {}), DecisionError);
});

test("a switch a board leaves off by default can be chosen, with the board's reason", () => {
	const radios = json("radios.json").radios;
	const features = json("features.json").features, variants = json("variants.json").variants;
	const rt10 = new Selection(radios.find((r) => r.id === "rt10"), features, variants);
	assert.ok(rt10.supported("NET_PPP") && rt10.supported("HOTSPOT"));
	assert.ok(!rt10.on.has("NET_PPP") && !rt10.on.has("HOTSPOT"));
	assert.match(rt10.defaultOffWhy("NET_PPP"), /switched off and on/);
	assert.equal(rt10.defaultOffWhy("DMR"), null);
	rt10.set("NET_PPP", true);
	assert.ok(rt10.on.has("NET_PPP") && rt10.on.has("DMR_IP_GATEWAY"), "turning it on brings what it needs");
	assert.equal(new Selection(radios.find((r) => r.id === "dm1701"), features, variants).defaultOffWhy("NET_PPP"), null);
});

// A codec slot's board reports the stock build its slot came from (rfoundry Board.codec_present): any build counts, an
// unknown slot or another board's codec doesn't; a stock-file board has only its profile's id
test("a reported codec counts for the board", () => {
	const dm32 = fb.boards.dm32;
	assert.equal(dm32.codec_tagged, true);
	for (const c of [dm32.codec.id, "dm32-048", "dm32-050"]) assert.ok(codecPresent(dm32, c), c);
	for (const c of ["dm32-unknown", "absent", null, undefined, "dm1801pro-049", "dm32-49"]) assert.ok(!codecPresent(dm32, c), String(c));
	const keeps = { ...dm32, keep_codec_supported: true };	// an update that leaves the slot alone
	assert.equal(decideCodec(keeps, fx.manifest, { probe: { board: dm32.debuglink_names[0], codec: "dm32-048" } }).mode, KEEP);
	assert.ok(codecPresent(board, board.codec.id) && !codecPresent(board, "dm1701-050"));
});

test("a la carte selection keeps dependencies and finds prebuilt variants", () => {
	const radio = json("radios.json").radios.find((r) => r.id === "dm1701");
	const s = new Selection(radio, json("features.json").features, json("variants.json").variants);
	s.useVariant("full");
	assert.equal(s.matches(), "full");
	s.set("DMR", false);
	assert.ok(!s.on.has("DMR_SMS") && !s.on.has("HOTSPOT"), "children follow DMR off");
	assert.equal(s.matches(), null);
	assert.match(s.makeCommand(), /CONFIG_DMR=n/);
	s.set("DMR_SMS", true);
	assert.ok(s.on.has("DMR"), "a child turns its parent back on");
	s.useVariant("amateur");
	assert.equal(s.matches(), "amateur");
	assert.ok(!s.on.has("DMR_PRIVACY"));
	s.set("FONT_XL", true);
	assert.ok(!s.on.has("FONT_XL"), "unsupported on this radio");
	// the MD-380's DTMF: the hardware can, the code isn't written (BOARD_NOT_WRITTEN), so it isn't offered either
	const md380 = json("radios.json").radios.find((r) => r.id === "md380");
	const m = new Selection(md380, json("features.json").features, json("variants.json").variants);
	m.useVariant("full");
	assert.ok(md380.not_written.includes("DTMF") && !md380.unsupported.includes("DTMF"), "not written, not unsupported");
	assert.ok(m.notWritten("DTMF") && !m.supported("DTMF"));
	m.set("DTMF", true);
	assert.ok(!m.on.has("DTMF"), "not written for this radio");
});

test("a radio's second chip is built with it: its own switches of the same variant, less what the radio's selection turned off", () => {
	const radio = json("radios.json").radios.find((r) => r.flash.second);
	const second = radio.flash.second;
	const features = json("features.json").features, variants = json("variants.json").variants;
	const s = new Selection(radio, features, variants);
	for (const v of variants) {
		s.useVariant(v.id);
		assert.deepEqual([...secondSelection(s, second).on].sort(), second.config[v.id], `${v.id}: the second board's own configuration`);
	}
	s.useVariant("full");
	// what the radio adds or has beyond the second chip's switches is the radio's alone
	assert.ok(radio.config.full.some((n) => !second.config.full.includes(n)), "the radio has switches its second chip lacks");
	assert.ok(second.config.full.includes("DMR") && s.on.has("DMR"));
	s.set("DMR", false);
	const b = secondSelection(s, second);
	assert.ok(!b.on.has("DMR"), "a radio built without DMR gets a second receiver without it");
	for (const f of features) if (b.on.has(f.name)) assert.ok(!(f.needs?.all || []).includes("DMR"), `${f.name} needs DMR`);
	assert.ok(second.required.every((n) => b.on.has(n)), "what the second board requires stays");
	assert.equal(b.radio.id, second.board);
});

test("codeplug formats", () => {
	assert.equal(detect(stock).id, "stock-firmware");
	assert.equal(detect(new Uint8Array(262709)).id, "tyt-rdt");
	assert.equal(convertersFor("tyt-rdt")[0].status, "ready");
	assert.equal(convertersFor("dfuse")[0].status, "planned");
});

// ---- end to end against the simulated radio

async function simulated(state) {
	const sim = await simulation(fb, "dm1701", 7);
	return { sim, radio: new FakeRadio(sim, { state, spiSize: 0x200000 }) };
}

// A stock file picked again on the write step cleared the key after the plan was made: the write erased, then failed
// at the first block with a null key, and the radio had no application left
test("a DFU write without the key stops before it erases anything", async () => {
	const { sim, radio } = await simulated("stock");
	const plan = makePlan(sim.board, segments(fx.manifest, image), KEEP);
	radio.enterBootloader();
	const before = radio.flash.slice();
	for (const key of [null, new Uint8Array(0)]) await assert.rejects(new Dfu(radio.dfuTransport(), noWait).run(plan, key), /no bootloader key/);
	assert.deepEqual(radio.erased, []);
	assert.deepEqual(radio.flash, before);
});

test("first install on stock: the codec merged from the stock file, then back up through RadioFoundry", async () => {
	const { sim, radio } = await simulated("stock");
	const m = { ...fx.manifest };
	assert.throws(() => decideCodec(sim.board, m, { stockInstalled: "V02.06 CSV" }), DecisionError);
	const d = decideCodec(sim.board, m, { stockInstalled: "V02.06 CSV", haveStock: true });
	const { profile, segments: codec } = await stockfw.extract(sim.stock, sim.key, sim.fb);
	// the merge plans against the merged file's layout, one of the board's (its windows are the union of every stock
	// file's layout)
	const lay = stockfw.layoutWindows(profile, sim.fb);
	assert.ok(lay.every(([a, n]) => sim.board.codec.windows.some(([wa, wn]) => wa === a && wn === n)));
	assert.ok(sim.board.codec.windows.length > lay.length);
	assert.deepEqual(codec.map(([a, d]) => [a, d.length]), stockfw.layoutWindows(profile, sim.fb));
	const plan = makePlan(sim.board, segments(m, image), d.mode, codec, stockfw.layoutWindows(profile, sim.fb));
	radio.enterBootloader();
	await new Dfu(radio.dfuTransport(), noWait).run(plan, sim.key);
	assert.deepEqual(radio.violations, []);
	assert.deepEqual(radio.flash.subarray(0xC000, 0xC000 + image.length), image);
	for (const [a, data] of sim.codecSegments) assert.deepEqual(radio.flash.subarray(a - 0x08000000, a - 0x08000000 + data.length), data);
	const link = new Link(radio.serialStream());
	const p = await probe(link);
	assert.equal(p.codec, sim.board.codec.id);
	assert.equal(p.chip.rdp, 1);
	const parts = await readRadio(link, sim.board, { backup: { spi_size: 0x200000 } });
	const spi = parts.find((x) => x.what === "spi-flash");
	assert.ok(spi.complete);
	assert.deepEqual(spi.data, radio.spi);
	parts.push({ file: "stock-firmware.bin", what: "stock-firmware", addr: 0, data: sim.stock, complete: true });
	const meta = { radio: { board: "dm1701", name: sim.board.name, chip: p.chip }, firmware_now: { kind: "rfoundry", git: p.git, codec: p.codec },
		firmware_before: { kind: "stock", version: "V02.06 CSV" } };
	const bundle = await openBundle(await makeBundle(meta, parts));
	// the memory chip still holds the stock codeplug: written back to RadioFoundry it would be garbage, so it isn't offered
	assert.deepEqual(targets(bundle), ["rfoundry", "stock"]);
	assert.deepEqual(bundle.parts.get("internal-flash").data, radio.flash.subarray(0xC000));
});

test("after the backup, the stock data in RadioFoundry's settings area is claimed; a wrong token changes nothing", async () => {
	const { radio } = await simulated("rfoundry");
	const link = new Link(radio.serialStream());
	const before = await link.storageInfo();
	assert.equal(before.region, "foreign");
	assert.deepEqual(before.journal, { addr: 0x19000, size: 0x2000 });
	const good = link.chip.bind(link);
	link.chip = async () => ({ ...(await good()), token: 0x12345678 });
	await assert.rejects(link.storageClaim({ timeout: 600 }), /status 7/);
	assert.equal((await link.storageInfo()).region, "foreign");
	link.chip = good;
	assert.equal(await link.storageClaim(), true);
	assert.ok(radio.spi.subarray(0x11000, 0x1B000).every((x) => x === 0xFF));
	assert.ok(radio.events.includes("storage claimed"));
});

test("a foreign ID database range is claimed after the settings area; a build without the flags byte has none", async () => {
	const { radio } = await simulated("rfoundry");
	radio.rangeForeign = true;
	const link = new Link(radio.serialStream());
	assert.deepEqual([(await link.storageInfo()).region, (await link.storageInfo()).rangeForeign], ["foreign", false]);
	assert.equal(await link.storageClaim(), true);
	assert.deepEqual([(await link.storageInfo()).region, (await link.storageInfo()).rangeForeign], ["ours", true]);
	assert.equal(await link.storageClaim(), true);
	assert.equal((await link.storageInfo()).rangeForeign, false);
	assert.deepEqual(radio.events.filter((e) => e.startsWith("storage")), ["storage claimed", "storage range claimed"]);
	radio.rangeForeign = null;	// an older build: INFO as before, nothing more to claim
	const st = await link.storageInfo();
	assert.deepEqual([st.region, st.rangeForeign, st.calibration], ["ours", false, { addr: 0x10000, size: 0x200 }]);
});

test("a read whose reply lost its tail is asked again", async () => {
	const { radio } = await simulated("rfoundry");
	const answer = radio.serialAnswer.bind(radio);
	let reads = 0;
	radio.serialAnswer = (req) => {
		const r = answer(req);
		return req[0] === 0x52 && ++reads === 3 ? r.subarray(0, 1000) : r;	// the radio gave up on a stalled host
	};
	const link = new Link(radio.serialStream(), { timeout: 50 });
	const r = await link.cpsDump(5, 0xC000, 5 * 2045, { chunk: 2045 });
	assert.ok(r.complete);
	assert.equal(reads, 6);
	assert.deepEqual(r.data, radio.flash.subarray(0xC000, 0xC000 + 5 * 2045));
});

test("a RadioFoundry radio gives its bootloader key: found in the bootloader by its hash, nowhere else", async () => {
	const { sim, radio } = await simulated("rfoundry");
	const link = new Link(radio.serialStream());
	const key = await readBootKey(link, sim.board, sim.fb.key_len);
	assert.deepEqual(key, sim.key);
	// a key at an odd offset is found too; a hash that matches nothing gives nothing
	const region = new Uint8Array(0xC000);
	region.set(sim.key, 0x1235);
	assert.deepEqual(await findKey(region, sim.fb.key_len, sim.board.key_sha256), sim.key);
	assert.equal(await readBootKey(link, { ...sim.board, key_sha256: "00".repeat(32) }, sim.fb.key_len), null);
	// firmware without READ_MEM (or a radio that refuses it): no key, no error
	const answer = radio.serialAnswer.bind(radio);
	radio.serialAnswer = (req) => (req[0] === 0xA5 && req[2] === 0x0C ? frame(0x8C, req[3], new Uint8Array([1])) : answer(req));
	assert.equal(await readBootKey(new Link(radio.serialStream(), { timeout: 50 }), sim.board, sim.fb.key_len), null);
	// the key then flashes the radio with no stock file anywhere
	radio.enterBootloader();
	await new Dfu(radio.dfuTransport(), noWait).run(makePlan(sim.board, segments(fx.manifest, image), KEEP), key);
	assert.deepEqual(radio.violations, []);
	assert.deepEqual(radio.flash.subarray(0xC000, 0xC000 + image.length), image);
});

test("big reads: 32 KB from RadioFoundry, and whatever an older build gives (2045 bytes)", async () => {
	const { radio } = await simulated("rfoundry");
	let reads = 0;
	const answer = radio.serialAnswer.bind(radio);
	radio.serialAnswer = (req) => { if (req[0] === 0x52) reads++; return answer(req); };
	const link = new Link(radio.serialStream());
	let r = await link.cpsDump(1, 0, 0x40000);
	assert.ok(r.complete);
	assert.equal(reads, 8);
	radio.readMax = 2045;
	reads = 0;
	r = await link.cpsDump(1, 0x1000, 0x10000);
	assert.ok(r.complete);
	assert.equal(reads, Math.ceil(0x10000 / 2045));
	assert.deepEqual(r.data, radio.spi.subarray(0x1000, 0x11000));
});

// READ_MEM changes nothing on the radio: a reply lost once is asked for again (the codec read back came out empty)
test("a flash read over the debug link goes on after one lost reply", async () => {
	const { radio } = await simulated("rfoundry");
	const s = radio.serialStream(), write = s.write.bind(s);
	let reads = 0;
	s.write = async (f) => {
		await write(f);
		if (f[2] === CMD.READ_MEM && ++reads === 2) s.clear();
	};
	const link = new Link(s, { timeout: 50 });
	assert.deepEqual(await link.readMem(0x08000000, 0x1000), radio.flash.slice(0, 0x1000));
	assert.equal(reads, 6, "the lost piece asked again once");
});

// A failed codeplug read waits out a late answer, but a port that never goes quiet (another device's output) doesn't hold
// a probe for long, however many tries it takes
test("a codeplug probe on a port that never goes quiet fails within seconds", async () => {
	const s = { buf: new Uint8Array(0), clear() { s.buf = new Uint8Array(0); }, take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
		async write() {} };
	const noise = setInterval(() => (s.buf = concat(s.buf, new Uint8Array(8))), 50);
	try {
		const link = new Link(s, { timeout: 100 }), t0 = Date.now();
		await assert.rejects(link.cpsRead(1, 0, 16, 3, { probe: true }), LinkError);
		assert.ok(Date.now() - t0 < 6000, `${Date.now() - t0} ms`);	// three tries with their waits, then 1.5 s
	} finally {
		clearInterval(noise);
	}
});

// A probe refused on a later try drains what the earlier tries may still bring as briefly as one never answered
test("a codeplug probe refused on a later try on a noisy port ends within seconds", async () => {
	let writes = 0, noise = null;
	const s = { buf: new Uint8Array(0), clear() { s.buf = new Uint8Array(0); }, take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
		async write() {
			if (++writes < 2) return;
			s.buf = new Uint8Array([0x2D]);	// refused, then a port that never goes quiet
			noise ??= setInterval(() => (s.buf = concat(s.buf, new Uint8Array(8))), 50);
		} };
	try {
		const link = new Link(s, { timeout: 100 }), t0 = Date.now();
		assert.equal(await link.cpsRead(1, 0, 16, 3, { probe: true }), null);
		assert.ok(Date.now() - t0 < 4000, `${Date.now() - t0} ms`);	// one retry wait, then 1.5 s
	} finally {
		clearInterval(noise);
	}
});

// A probe a radio answered on a later try, on a port that goes on sending, still ends within seconds
test("a codeplug probe answered on a later try on a noisy port ends within seconds", async () => {
	let writes = 0, noise = null;
	const s = { buf: new Uint8Array(0), clear() { s.buf = new Uint8Array(0); }, take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
		async write() {
			if (++writes < 2) return;
			s.buf = new Uint8Array([0x52, 0, 4, 1, 2, 3, 4]);
			noise ??= setInterval(() => (s.buf = concat(s.buf, new Uint8Array(8))), 50);
		} };
	try {
		const link = new Link(s, { timeout: 100 }), t0 = Date.now();
		assert.deepEqual([...await link.cpsRead(1, 0, 4, 3, { probe: true })], [1, 2, 3, 4]);
		assert.ok(Date.now() - t0 < 4000, `${Date.now() - t0} ms`);	// one retry wait, then 1.5 s
	} finally {
		clearInterval(noise);
	}
});


// A read of more than one try (a backup that goes on after it) waits for the late answer to end however long it runs,
// so the next read doesn't take its tail
test("a codeplug read that goes on after a failure waits out a long late answer", async () => {
	const s = { buf: new Uint8Array(0), clear() { s.buf = new Uint8Array(0); }, take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
		async write() {} };
	const t0 = Date.now(), until = t0 + 3500;
	const noise = setInterval(() => { if (Date.now() < until) s.buf = concat(s.buf, new Uint8Array(8)); }, 50);
	try {
		const link = new Link(s, { timeout: 100 });
		await assert.rejects(link.cpsRead(1, 0, 16, 2), LinkError);
		assert.ok(Date.now() >= until, `ended ${until - Date.now()} ms before the answer did`);
		assert.equal(s.buf.length, 0);
	} finally {
		clearInterval(noise);
	}
});

// adapter.js SHORT_REPLY: what a reply has past the 1024 bytes of the port's input queue, where every 0xFF takes two, is lost
test("the radio's own USB port in a browser that cuts long replies: codeplug and flash reads go on in short ones", async () => {
	const { radio } = await simulated("rfoundry");
	const cut = (info) => {
		const s = radio.serialStream(), write = s.write.bind(s);
		s.port = { getInfo: () => info };
		s.lens = [];
		s.write = async (f) => {
			s.clear();
			await write(f);
			if (f[0] === 0x52) s.lens.push((f[6] << 8) | f[7]);
			let k = 0;
			for (let room = 1024; k < s.buf.length && (room -= s.buf[k] === 0xFF ? 2 : 1) >= 0;) k++;
			s.buf = s.buf.slice(0, k);
		};
		return s;
	};
	radio.spi.fill(0xFF, 0x3000, 0x5000);
	const s = cut({ usbVendorId: 0x1FC9, usbProductId: 0x0094 }), link = new Link(s, { timeout: 50 });
	const r = await link.cpsDump(1, 0, 0x10000);
	assert.ok(r.complete);
	assert.deepEqual(r.data, radio.spi.subarray(0, 0x10000));
	assert.equal(s.lens.filter((n) => n > 480).length, 1, "one long read, then short ones");
	assert.deepEqual(await link.readMem(0x08000000, 0x3000), radio.flash.slice(0, 0x3000));
	// the end of the memory: what is there, then a refusal, as with long reads
	assert.equal(await link.cpsRead(1, radio.spi.length, 4096), null);
	// a cable has no such limit here: long reads are asked for again as they are
	const c = cut({ usbVendorId: 0x0403, usbProductId: 0x6001 });
	await assert.rejects(new Link(c, { timeout: 5 }).cpsRead(1, 0, 4096, 1));
	assert.deepEqual(c.lens, [4096]);
});

// A serial stream of the radio's own USB port, where mess(frame, n) says what goes wrong with codeplug read n: "none", no
// reply; "cut", the first 1024 bytes of it. late: bytes that still come after such a read, ahead of the next reply,
// unless the page waits 200 ms for the line
function messyUsb(radio, mess, late = () => null) {
	const s = radio.serialStream(), write = s.write.bind(s);
	let pending = null, at = 0, n = 0;
	s.port = { getInfo: () => ({ usbVendorId: 0x1FC9, usbProductId: 0x0094 }) };
	s.lens = [];
	s.write = async (f) => {
		const stale = pending && Date.now() - at < 200 ? pending : new Uint8Array(0);
		pending = null;
		s.clear();
		await write(f);
		if (f[0] !== 0x52) return;
		s.lens.push((f[6] << 8) | f[7]);
		const whole = s.buf.slice(), what = mess(f, n);
		pending = late(whole, n++);
		at = Date.now() + 50;	// the page's time-out for the reply
		if (what) s.buf = whole.slice(0, what === "cut" ? 1024 : 0);
		s.buf = new Uint8Array([...stale, ...s.buf]);
	};
	return s;
}

test("the radio's own USB port: what still comes of a long reply is not taken for the next one", async () => {
	const { radio } = await simulated("rfoundry");
	const want = radio.spi.slice(0, 0x1000);
	// the rest of the reply, which happens to start like a refusal, and the whole reply come late
	for (const late of [() => new Uint8Array([0x2D, 1, 2, 3]), (whole) => whole]) {
		const s = messyUsb(radio, (f, n) => n === 0 && "cut", (whole, n) => (n === 0 ? late(whole) : null));
		assert.deepEqual(await new Link(s, { timeout: 50 }).cpsRead(1, 0, 0x1000), want);
	}
	// a radio that answers a read twice, the first try late
	const s = messyUsb(radio, (f, n) => n === 0 && "none", (whole, n) => (n === 1 ? whole : null));
	const r = await new Link(s, { timeout: 50 }).cpsDump(1, 0, 0x1000, { chunk: 480 });
	assert.deepEqual(r.data, want);
});

test("the radio's own USB port: a radio busy for a moment keeps its long reads", async () => {
	const { radio } = await simulated("rfoundry");
	const s = messyUsb(radio, (f, n) => n === 0 && "none");
	const r = await new Link(s, { timeout: 50 }).cpsDump(1, 0, 0x10000);
	assert.deepEqual(r.data, radio.spi.subarray(0, 0x10000));
	assert.ok(s.lens.every((n) => n > 480), s.lens.join());
});

test("merge on a radio without a codec, then restore stock from the bundle's stock file", async () => {
	const { sim, radio } = await simulated("rfoundry-nocodec");
	radio.flash.fill(0xFF, 0x60000, 0x100000);		// no codec anywhere
	const link = new Link(radio.serialStream());
	const p = await probe(link);
	assert.equal(p.codec, "absent");
	const key = await stockfw.deriveKey(sim.stock, sim.board.key_sha256, sim.fb);
	const { profile, segments: codec } = await stockfw.extract(sim.stock, key, sim.fb);
	const d = decideCodec(sim.board, fx.manifest, { probe: p, haveStock: true });
	assert.equal(d.mode, MERGE);
	radio.enterBootloader();
	await new Dfu(radio.dfuTransport(), noWait).run(makePlan(sim.board, segments(fx.manifest, image), MERGE, codec,
		stockfw.layoutWindows(profile, sim.fb)), key);
	assert.equal((await probe(new Link(radio.serialStream()))).codec, sim.board.codec.id);
	// back to stock: the whole stock application, codec included, through a restore plan
	const plan = planStock(sim.stock, key, sim.board, sim.fb);
	assert.equal(plan.mode, RESTORE);
	radio.enterBootloader();
	radio.afterExit = "stock";
	await new Dfu(radio.dfuTransport(), noWait).run(plan, key);
	const [, app] = stockfw.stockApplication(sim.stock, key, sim.board, sim.fb);
	// Node's diff for mismatched firmware-sized arrays can exhaust memory.
	assert.ok(equal(radio.flash.subarray(0xC000, 0xC000 + app.length), app), "restored application bytes must match stock");
	assert.deepEqual(radio.violations, []);
});

test("a backup made before the project was renamed still opens, as a RadioFoundry backup", async () => {
	const { sim, radio } = await simulated("rfoundry");
	const link = new Link(radio.serialStream());
	const p = await probe(link);
	const parts = await readRadio(link, sim.board, { backup: { spi_size: 0x200000 } });
	const bundle = await openBundle(await makeBundle({ format: "odr-backup/1", radio: { board: "dm1701", name: "x", chip: p.chip },
		firmware_now: { kind: "odr", git: p.git, codec: p.codec } }, parts));
	assert.equal(bundle.meta.firmware_now.kind, "rfoundry");
});

test("restore a RadioFoundry backup exactly, codeplug included", async () => {
	const { sim, radio } = await simulated("rfoundry");
	const link = new Link(radio.serialStream());
	const p = await probe(link);
	const parts = await readRadio(link, sim.board, { backup: { spi_size: 0x200000 } });
	const bundle = await openBundle(await makeBundle({ radio: { board: "dm1701", name: "x", chip: p.chip }, firmware_now: { kind: "rfoundry", git: p.git, codec: p.codec } }, parts));
	const flashBefore = radio.flash.slice(), spiBefore = radio.spi.slice();
	// the radio changes: a new firmware and an edited codeplug
	radio.flash.fill(0x00, 0xC000, 0x20000);
	radio.spi.fill(0x11, 0x3000, 0x5000);
	radio.spi.fill(0x22, 0x9B000, 0x9C000);
	radio.enterBootloader();
	await new Dfu(radio.dfuTransport(), noWait).run(planInternal(bundle, sim.board), sim.key);
	assert.deepEqual(radio.flash, flashBefore);
	const sectors = codeplugSectors(bundle.parts.get("spi-flash").data, radio.spi);
	assert.deepEqual(sectors.map(([a]) => a), [0x3000, 0x4000, 0x9B000]);
	assert.deepEqual(await writeCodeplug(new Link(radio.serialStream()), sectors), []);
	assert.deepEqual(radio.spi, spiBefore);
});

test("where an update erases the codec, it is read back from the radio and checked window by window", async () => {
	// No STM32 radio's update erases the codec since it moved; a board that can't keep it, with the MD-380's windows
	const board = { ...fb.boards.md380, keep_codec_supported: false };
	const flash = new Uint8Array(0x100000);
	for (let i = 0; i < flash.length; i++) flash[i] = (i * 131 + 7) & 0xFF;
	const windows = [];
	for (const [addr, length] of [[0x08050C44, 0x400], [0x0808FC64, 0x200], [0x080D0FC8, 0x24]]) {
		const o = addr - 0x08000000;
		if (!windows.length) flash.set([fb.codec_sig & 0xFF, (fb.codec_sig >>> 8) & 0xFF, (fb.codec_sig >>> 16) & 0xFF, fb.codec_sig >>> 24], o);
		windows.push([addr, length, await sha256(flash.subarray(o, o + length))]);
	}
	const fbx = { ...fb, profiles: { ["f".repeat(64)]: { board: "md380", codec_profile: board.codec.id, windows } } };
	const link = (mem, refuse = false) => ({ async readMem(addr, n) { if (refuse) throw new Error("refused"); return mem.slice(addr - 0x08000000, addr - 0x08000000 + n); } });
	const got = await readCodec(link(flash), board, fbx);
	assert.deepEqual(got.segments.map(([a]) => a), windows.map(([a]) => a));
	const bad = flash.slice();
	bad[0x0808FC64 - 0x08000000 + 3] ^= 1;
	assert.equal(await readCodec(link(bad), board, fbx), null);
	assert.equal(await readCodec(link(flash, true), board, fbx), null);
	// the decision then needs no stock file, and says where the codec comes from
	const m = { codec: { profile: board.codec.id } };
	assert.equal(decideCodec(board, m, { haveSaved: true }).source, "saved");
	assert.equal(decideCodec(board, m, { haveStock: true }).source, "stock");
	assert.throws(() => decideCodec(board, m, {}), DecisionError);
});

test("a radio that keeps its codec hands over a copy too, from where the merge placed it or where stock keeps it", async () => {
	const key = fromHex(fx.key);
	const { segments: placed } = await stockfw.extract(stock, key, fb, profiles);
	const prof = Object.values(profiles)[0];
	const fbx = { ...fb, profiles };
	const link = (mem) => ({ async readMem(addr, n) { return mem.slice(addr - 0x08000000, addr - 0x08000000 + n); } });
	// a radio on the new layout: the code in sector 11 after the tables
	const now = new Uint8Array(0x100000).fill(0xFF);
	for (const [a, d] of placed) now.set(d, a - 0x08000000);
	const got = await readCodec(link(now), board, fbx);
	assert.deepEqual(got.segments.map(([a, d]) => [a, d.length]), stockfw.placedWindows(prof).map(([a, n]) => [a, n]));
	assert.deepEqual(await codecSegments(got.profile, got.segments, fbx), placed, "written as the stock file's merge writes it");
	// the stock layout (the windows where stock firmware keeps them): placed the same way
	const cont = stockfw.parseContainer(stock, fb);
	const old = new Uint8Array(0x100000).fill(0xFF);
	for (const [a, n] of prof.windows) old.set(stockfw.decrypt(stock, stockfw.appFileOffset(cont, a, fb), n, key, fb), a - 0x08000000);
	const fromOld = await readCodec(link(old), board, fbx);
	assert.equal(fromOld.segments[0][0], prof.windows[0][0]);
	assert.deepEqual(await codecSegments(fromOld.profile, fromOld.segments, fbx), placed);
	now[placed[0][0] - 0x08000000 + 9] ^= 1;
	assert.equal(await readCodec(link(now), board, fbx), null, "a changed byte: no copy");
	// with a copy, a radio whose codec can't be kept or checked needs no stock file
	const m = { codec: { profile: board.codec.id } };
	const rfoundry = (codec) => ({ board: "DM-1701", codec });
	assert.equal(decideCodec(board, m, { probe: rfoundry(board.codec.id), haveSaved: true }).mode, KEEP, "a radio with its codec keeps it");
	assert.equal(decideCodec(board, m, { haveSaved: true }).source, "saved", "no radio answers");
	assert.equal(decideCodec(board, m, { stockInstalled: "V02.06 CSV", haveSaved: true }).source, "saved", "back on stock firmware");
	assert.equal(decideCodec(board, m, { probe: rfoundry("absent"), haveSaved: true }).source, "saved", "RadioFoundry without its codec");
	assert.equal(decideCodec(board, m, { haveSaved: true, requested: KEEP }).mode, KEEP, "keep, as asked");
});

test("backup file names: the model and the local date, letters and digits only, always .zip", () => {
	const when = new Date(2026, 9, 6, 23, 5);
	assert.equal(bundleName({ radio: { board: "dm1801pro", name: "Baofeng DM-1801 Pro", model: "DM-1801 Pro" } }, when), "DM1801Pro_Backup_2026-10-06.zip");
	assert.equal(bundleName({ radio: { board: "dm1701" } }, when), "dm1701_Backup_2026-10-06.zip");
	assert.equal(bundleName({ radio: { board: "x", model: 'A/B: "C"' } }, when), "ABC_Backup_2026-10-06.zip");
});

test("trail of a merge from the stock file: the file by name, size and hash, the decision and why, the key, the plan", async () => {
	diag.reset();
	const debug = console.debug;
	console.debug = () => {};
	try {
		const picked = { name: "DM-1701(CSV)-V02.06.bin", size: stock.length, sha256: await sha256(stock) };
		const opened = await vendorfile.openVendorFile(picked.name, stock, { ...fb, profiles }, "dm1701");
		const b = opened.best;
		const got = { name: picked.name, data: b.data, match: b.match, info: await stockfw.identify(b.data, { ...fb, profiles }) };
		diag.note(...crumbs.filePicked(picked, got));
		const d = decideCodec(board, fx.manifest, { stockInstalled: "V02.06 CSV", haveStock: true });
		diag.note(...crumbs.decision(d));
		diag.note(...crumbs.key("file (opener)"));
		const { profile, segments: codec } = await stockfw.extract(stock, fromHex(fx.key), fb, profiles);
		const plan = makePlan(board, [[board.app_base, image]], MERGE, codec, stockfw.layoutWindows(profile, fb));
		diag.note(...crumbs.plan(plan, profile));
		const tr = diag.trail(200);
		const line = (re) => tr.find((l) => re.test(l));
		assert.match(line(/file picked/), new RegExp(`"size":${stock.length}`));
		assert.match(line(/file picked/), new RegExp(`"sha":"${picked.sha256.slice(0, 12)}"`));
		assert.match(line(/file picked/), /"id":"[a-z-]+:/);
		assert.match(line(/codec decision/), /"mode":"merge","source":"stock","why":"[^"]+"/);
		assert.match(line(/key /), /"source":"file \(opener\)"/);
		assert.match(line(/write plan merge: erase [\d,]+; write [\d:a-z,]+; keep -; \d+ blocks; codec /), new RegExp(profile.name.replace(/[()]/g, "\\$&")));
		assert.ok(tr.every((l) => l.length <= 300));
		// names, sizes and hashes only: no run of the file's bytes
		assert.ok(!tr.join("\n").includes(toHex(stock.subarray(0x100, 0x110))));
	} finally {
		console.debug = debug;
	}
});

test("protected regions: keep and merge plans refuse a protected sector, a restore keeps it, Dfu.run checks again", async () => {
	const sec5 = board.sectors.find((s) => s.index === 5);
	const b = { ...board, protect: [{ mem: "progmem", start: sec5.addr - board.rom_base, end: sec5.addr + sec5.size - board.rom_base, what: "test (x.md 1)" }] };
	const img = new Uint8Array(150000).fill(0x11);
	img.set([0xFC, 0xFF, 0x01, 0x20, 0xC1, 0xC1, 0x00, 0x08]);
	assert.throws(() => makePlan(b, [[b.app_base, img]], KEEP), /protected region/);
	const small = makePlan(b, [[b.app_base, img.subarray(0, 5000)]], KEEP);
	assert.deepEqual(small.erase.map((s) => s.index), [3]);
	const r = makePlan(b, [[b.app_base, new Uint8Array(b.flash_end - b.app_base).fill(0x22)]], RESTORE);
	assert.ok(!r.erase.some((s) => s.index === 5) && r.kept.some((s) => s.index === 5), "restore carves the protected sector out");
	const plan = makePlan(board, [[board.app_base, img]], KEEP);
	plan.board = b;
	let sent = 0;
	const t = { out: async () => { sent++; }, in: async () => { sent++; return new Uint8Array(6); } };
	await assert.rejects(new Dfu(t, { log: () => {} }).run(plan, new Uint8Array(1024)), /protected region/);
	assert.equal(sent, 0);
	// the codeplug restore over the CPS leaves a protected data sector out
	const spi = new Uint8Array(0x30000).fill(1), now = new Uint8Array(0x30000);
	const all = codeplugSectors(spi, now).map(([a]) => a);
	const cut = codeplugSectors(spi, now, [{ mem: "data", start: 0x2000, end: 0x4000, what: "test (x.md 1)" }]).map(([a]) => a);
	assert.deepEqual(all.filter((a) => a < 0x2000 || a >= 0x4000), cut);
});

test("a backup unpacked and zipped again (one folder, macOS's __MACOSX/) still opens; a zip without backup.json does not", async () => {
	const data = Uint8Array.from({ length: 256 }, (_, i) => i);
	const made = await unzip(await makeBundle({ radio: { board: "dm1701", name: "x" }, firmware_now: { kind: "stock" } },
		[{ file: "program-memory.bin", what: "c7000-progmem", addr: 0, data, complete: true }]));
	const again = [...made].flatMap(([n, d]) => [{ name: `DM1701_Backup_2026-10-28/${n}`, data: d }, { name: `__MACOSX/DM1701_Backup_2026-10-28/._${n}`, data: "x" }]);
	const files = await unzip(await zip(again));
	assert.equal(bundleFolder(files), "DM1701_Backup_2026-10-28/");
	const bundle = await openBundle(await zip(again));
	assert.deepEqual(bundle.parts.get("c7000-progmem").data, data);
	assert.equal(bundleFolder(await unzip(await zip([{ name: "a/firmware.bin", data }]))), null);
	await assert.rejects(openBundle(await zip([{ name: "a/firmware.bin", data }])), /no backup\.json/);
	// the unpacked folder zipped inside another folder (Windows "Send to compressed folder" on its parent)
	const deeper = await zip([...made].map(([n, d]) => ({ name: `Backups/DM1701_Backup_2026-10-28/${n}`, data: d })));
	assert.equal(bundleFolder(await unzip(deeper)), "Backups/DM1701_Backup_2026-10-28/");
	assert.deepEqual((await openBundle(deeper)).parts.get("c7000-progmem").data, data);
	// two backups in one zip: not guessed
	const two = await zip([...made].flatMap(([n, d]) => [{ name: `a/${n}`, data: d }, { name: `b/${n}`, data: d }]));
	assert.equal(bundleFolder(await unzip(two)), null);
});

test("a file picked as a backup that isn't one is named, so the restore says what to pick instead", async () => {
	const data = Uint8Array.from({ length: 4096 }, (_, i) => i & 0xFF);
	const made = await unzip(await makeBundle({ radio: { board: "dm32", name: "x" }, firmware_now: { kind: "stock" } },
		[{ file: "program-memory.bin", what: "c7000-progmem", addr: 0, data, complete: true }]));
	// one file from the unpacked backup, a browser's second copy of it too
	assert.deepEqual(notBundle("program-memory.bin", data, null), { kind: "part", file: "program-memory.bin" });
	assert.deepEqual(notBundle("spi-flash (1).bin", data, null), { kind: "part", file: "spi-flash (1).bin" });
	// its parts zipped again without backup.json
	const parts = new Map([...made].filter(([n]) => n !== "backup.json"));
	assert.deepEqual(notBundle("again.zip", new Uint8Array(0), parts), { kind: "parts" });
	// the Codeplug Editor's file (the open-firmware layout) and a CPS codeplug
	assert.deepEqual(notBundle("codeplug.bin", new Uint8Array(CODEPLUG_SPAN), null), { kind: "codeplug" });
	assert.deepEqual(notBundle("mine.rdt", data, null), { kind: "codeplug" });
	// anything else: the restore asks vendorfile.js whether it is a radio's original firmware
	assert.deepEqual(notBundle("DM-32 firmware.zip", data, new Map([["DM32_V1.20.bin", data], ["readme.txt", data]])), { kind: "other" });
	assert.deepEqual(notBundle("firmware.bin", data, null), { kind: "other" });
});

// The radio switched on normally is a DFU device with the bootloader's IDs and strings; writing through it can erase
// the bootloader. The transport refuses it before claiming the interface or sending any DFU request.
test("WebUSB transport refuses the radio switched on normally", async () => {
	const NORMAL = ["@Internal Flash   /0x08000000/03*016Kg", "@SPI Flash Memory /0x00000000/16*064Kg"];
	const LOADER = ["@Internal Flash   /0x0800C000/01*016Kg,01*064Kg,07*128Kg", "@SPI Flash Memory /0x00000000/16*064Kg"];
	const board = { dfu_ids: [0x0483, 0xDF11], dfu_layout: null };
	assert.equal(normalMode(NORMAL, board), true);
	assert.equal(normalMode(LOADER, board), false);
	assert.equal(normalMode([undefined], board), false);
	// a bootloader that showed the whole flash, not only the application area, is no normal mode
	assert.equal(normalMode(["@Internal Flash  /0x08000000/03*016Kg,01*016Kg,01*064Kg,07*128Kg"], board), false);
	assert.deepEqual(dfuRegion("@SPI Flash Memory /0x00000000/16*064Kg"), [0, 0x100000]);
	const declared = { ...board, dfu_layout: "@Internal Flash /0x0800C000/01*016Kg,01*064Kg,07*128Kg" };
	assert.equal(normalMode(LOADER, declared), false);
	assert.equal(normalMode(["@Internal Flash /0x0800C000/01*016Kg"], declared), true);
	const device = (names) => {
		const calls = [];
		const no = (what) => async () => { calls.push(what); return { status: "ok", data: new DataView(new ArrayBuffer(6)), bytesWritten: 0 }; };
		return { calls, configuration: { interfaces: [{ interfaceNumber: 0, alternates: names.map((n) =>
				({ interfaceClass: 0xFE, interfaceSubclass: 0x01, interfaceName: n })) }] },
			open: async () => { calls.push("open"); }, close: async () => { calls.push("close"); },
			selectConfiguration: no("selectConfiguration"), claimInterface: no("claimInterface"),
			controlTransferOut: no("controlTransferOut"), controlTransferIn: no("controlTransferIn") };
	};
	const normal = device(NORMAL);
	await assert.rejects(WebUsbTransport.open(normal, board), NormalModeError);
	assert.deepEqual(normal.calls, ["open", "close"]);
	const loader = device(LOADER);
	await WebUsbTransport.open(loader, board);
	assert.deepEqual(loader.calls, ["open", "claimInterface"]);
});

// Browsers give no interfaceName (every bootloader seen in the field), so the transport reads each string through the
// configuration descriptor's iInterface: without it, the normal-mode guard, the version read and
// the backup before the install never saw a string
test("WebUSB transport reads interface strings the browser leaves out", async () => {
	const NORMAL = ["@Internal Flash   /0x08000000/03*016Kg", "@SPI Flash Memory /0x00000000/16*064Kg"];
	const LOADER = ["@Internal Flash   /0x0800C000/01*016Kg,01*064Kg,07*128Kg", "@SPI Flash Memory /0x00000000/16*064Kg"];
	const board = { dfu_ids: [0x0483, 0xDF11], dfu_layout: null };
	const device = (names) => {
		const calls = [];
		// configuration, then per alternate an interface descriptor (iInterface 4 + n) and a DFU functional descriptor
		const desc = [9, 2, 0, 0, 1, 1, 0, 0xC0, 50];
		names.forEach((_, n) => desc.push(9, 4, 0, n, 0, 0xFE, 0x01, 0x02, 4 + n, 9, 0x21, 0x0B, 0xFF, 0, 0, 4, 0x1A, 0x01));
		desc[2] = desc.length;
		const str = (text) => [2 + 2 * text.length, 3, ...[...text].flatMap((c) => [c.charCodeAt(0), 0])];
		const reply = (bytes, n) => { const b = Uint8Array.from(bytes.slice(0, n)); return { status: "ok", data: new DataView(b.buffer) }; };
		return { calls, configuration: { interfaces: [{ interfaceNumber: 0, alternates: names.map((_, n) =>
				({ alternateSetting: n, interfaceClass: 0xFE, interfaceSubclass: 0x01, interfaceName: null })) }] },
			open: async () => { calls.push("open"); }, close: async () => { calls.push("close"); },
			claimInterface: async () => { calls.push("claimInterface"); },
			controlTransferOut: async () => { calls.push("controlTransferOut"); return { status: "ok", bytesWritten: 0 }; },
			controlTransferIn: async (setup, n) => {
				assert.equal(setup.requestType, "standard");	// descriptors only: no DFU request before the guard
				calls.push(`descriptor ${setup.value.toString(16)}`);
				if (setup.value === 0x0200) return reply(desc, n);
				const i = (setup.value & 0xFF) - 4;
				return reply(str(i === -3 ? "AnyRoad Technology" : names[i]), n);
			} };
	};
	const normal = device(NORMAL);
	await assert.rejects(WebUsbTransport.open(normal, board), NormalModeError);
	assert.ok(!normal.calls.includes("claimInterface") && !normal.calls.includes("controlTransferOut"));
	const loader = await WebUsbTransport.open(device(LOADER), board);
	const fp = await loader.fingerprint();
	assert.deepEqual(fp.interfaces, LOADER);
	assert.equal(fp.string1, "AnyRoad Technology");
	// the backup and the version read tell the two apart from these strings
	const spec = { ...board, original_version: { interface: NORMAL[0] }, original_backup: { loader_interface: LOADER[0] } };
	assert.equal(deviceKind(spec, fp), "bootloader");
	const orig = await WebUsbTransport.open(device(NORMAL), null);
	assert.equal(deviceKind(spec, await orig.fingerprint()), "original");
	// the version read and the backup open the radio switched on normally (request with original); the write refuses it
	const had = Object.getOwnPropertyDescriptor(globalThis, "navigator");
	Object.defineProperty(globalThis, "navigator", { configurable: true, value: { usb: { requestDevice: async () => device(NORMAL) } } });
	try {
		await assert.rejects(WebUsbTransport.request(board), NormalModeError);
		const picked = await WebUsbTransport.request(board, { original: true });
		assert.equal(deviceKind(spec, await picked.fingerprint()), "original");
	} finally {
		if (had) Object.defineProperty(globalThis, "navigator", had);
		else delete globalThis.navigator;
	}
	// a host that refuses descriptor requests until the interface is claimed: read again after the claim, and the
	// radio switched on normally is still refused before any DFU request
	const claimFirst = (names) => {
		const d = device(names);
		const read = d.controlTransferIn;
		let claimed = false;
		d.claimInterface = async () => { d.calls.push("claimInterface"); claimed = true; };
		d.controlTransferIn = async (setup, n) => {
			if (!claimed) throw new DOMException("A transfer error has occurred.", "NetworkError");
			return read(setup, n);
		};
		return d;
	};
	const late = claimFirst(NORMAL);
	await assert.rejects(WebUsbTransport.open(late, board), NormalModeError);
	assert.ok(!late.calls.includes("controlTransferOut"));
	assert.equal(late.calls.at(-1), "close");
	assert.deepEqual((await (await WebUsbTransport.open(claimFirst(LOADER), board)).fingerprint()).interfaces, LOADER);
	// a device that gives no descriptor either: no strings, nothing refused, nothing thrown
	const bare = device(LOADER);
	bare.controlTransferIn = async () => ({ status: "stall", data: new DataView(new ArrayBuffer(0)) });
	assert.deepEqual((await (await WebUsbTransport.open(bare, board)).fingerprint()).interfaces, [null, null]);
	// one string that fails: its place stays empty, so the second one is not taken for the layout, and the radio in its
	// bootloader is not refused. Read before the claim, a string is kept when it can't be read again
	const partly = (names, fails) => {
		const d = device(names);
		const read = d.controlTransferIn;
		d.controlTransferIn = async (setup, n) => {
			if (fails(setup, d.calls.includes("claimInterface"))) throw new DOMException("A transfer error has occurred.", "NetworkError");
			return read(setup, n);
		};
		return d;
	};
	const withLayout = { ...board, dfu_layout: LOADER[0] };
	const first = await WebUsbTransport.open(partly(LOADER, (r) => r.value === 0x0304), withLayout);
	assert.deepEqual((await first.fingerprint()).interfaces, [null, LOADER[1]]);
	const late0 = await WebUsbTransport.open(partly(LOADER, (r, claimed) => r.value === 0x0304 && !claimed), withLayout);
	assert.deepEqual((await late0.fingerprint()).interfaces, LOADER);
	await assert.rejects(WebUsbTransport.open(partly(NORMAL, (r, claimed) => r.value === 0x0304 && !claimed), withLayout), NormalModeError);
	const kept = await WebUsbTransport.open(partly(LOADER, (r, claimed) => claimed || r.value === 0x0305), withLayout);
	assert.equal((await kept.fingerprint()).interfaces[0], LOADER[0]);
	// a device that never answers: one request before the claim and one after it, then the open goes on
	const silent = device(LOADER);
	let asked = 0;
	silent.controlTransferIn = () => { asked++; return new Promise(() => {}); };
	await WebUsbTransport.open(silent, withLayout, { timeoutMs: 5 });
	assert.equal(asked, 2);
	// another program has the radio: the page lets go of it
	const busy = device(LOADER);
	busy.claimInterface = async () => { throw new DOMException("Unable to claim interface.", "NetworkError"); };
	await assert.rejects(WebUsbTransport.open(busy, board), /Close other programs/);
	assert.equal(busy.calls.at(-1), "close");
});

// A radio quiet for a few seconds mid-backup (it read 45% of a 17 MB backup, then went silent) is asked again with
// growing waits, and the read goes on; one that stays silent still fails, naming the address
test("a codeplug read outlasts a radio that goes quiet for a few seconds", async () => {
	const answer = Uint8Array.from([0x52, 0, 4, 1, 2, 3, 4]);
	const stream = (silent) => ({
		buf: new Uint8Array(0), sent: 0,
		clear() { this.buf = new Uint8Array(0); },
		async write() { if (++this.sent > silent) this.buf = answer; },
	});
	const quiet = stream(3);
	const t0 = Date.now();
	assert.deepEqual([...await new Link(quiet, { timeout: 20 }).cpsRead(1, 0x738000, 4)], [1, 2, 3, 4]);
	assert.equal(quiet.sent, 4);
	assert.ok(Date.now() - t0 >= 3000, "the waits grow: 0.3 + 1 + 2 s before the fourth try");
	const dead = stream(Infinity);
	await assert.rejects(new Link(dead, { timeout: 1 }).cpsRead(1, 0x870000, 4, 2), /no answer to a codeplug read at 0x870000/);
	assert.equal(dead.sent, 2);
	// one try asks once: a radio that isn't there is asked no more, probe or not
	for (const opts of [undefined, { probe: true }]) {
		const once = stream(Infinity);
		await assert.rejects(new Link(once, { timeout: 1 }).cpsRead(9, 0, 4, 1, opts));
		assert.equal(once.sent, 1);
	}
});

// app.js needs the DOM, so its source is checked: the backup after a first install hands over to the loader that the
// build just written offers (S.now still says the stock firmware ran before), not only one probed before the install
test("the backup after a first install reads through the loader the new build offers", () => {
	const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	assert.match(src, /const loaderOffer = \(\) => \(!f4Board\(\) \? null : S\.now\?\.kind === "rfoundry" && !S\.now\.left \? S\.now\.stubOffer : S\.now\?\.afterOffer/);
	assert.match(src, /const viaLoader = \(\) => !!\(loaderOffer\(\) && pick !== "codeplug"\)/);
	const done = src.slice(src.indexOf("function doneView()"));
	assert.match(done.slice(0, done.indexOf("backupNow(")), /afterOffer: f4Board\(\) \? await Stub\.rfoundryOffer\(link\) : null/);
});

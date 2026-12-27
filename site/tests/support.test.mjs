// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Support page's download (docs/spec/support-info.md): the report text from what the radio says (static/js/support.js),
// the release match by image hash, and the debug link's SUPPORT requests (static/js/flasher/link.js, debuglink.md 3.29).
// Run with node --test site/tests/ (site/tests/run.sh).

import { test } from "node:test";
import assert from "node:assert/strict";

import { releaseMatch, supportReport } from "../static/js/support.js";
import { readFileSync } from "node:fs";

import { Link, LinkError, CMD, CABLES, probe } from "../static/js/flasher/link.js";
import { crashLines, VIEW_CRASH } from "../static/js/flasher/crash.js";
import * as diag from "../static/js/diag.js";

const SHA = "ab".repeat(32);
const releases = [
	{ board: "radio1", variant: "full", version: "v26.11", sha256: SHA },
	{ board: "radio1", variant: "amateur", version: "v26.11", sha256: "cd".repeat(32) },
];

const data = (over = {}) => ({
	site: "site/build.py 1234abcd", browser: "test", at: new Date(Date.UTC(2026, 10, 18)),
	version: { board: "Radio-1", git: "5277f73a", source: "official", repo: "RadioFoundry/RadioFoundry", proto: "1" },
	chip: { family: 0, idcode: 0x10076413, flashKb: 1024, uid: "00112233445566778899aabb", token: 0x33221100 },
	support: { source: "official", "hw.mcu": "STM32F4 413 rev 1007, 1024 KB", "hw.dmr": "HR_C6000", "hw.rf": "AT1846S",
		"image.addr": "0x0800C000", "image.size": "639012" },
	hwopts: [{ name: "Board revision", value: -1, choices: ["V1", "V2"] }],
	sha256: SHA, ...over,
});

test("release match by image hash, any case; nothing for a bad or missing hash", () => {
	assert.deepEqual(releaseMatch(SHA.toUpperCase(), releases).map((r) => r.variant), ["full"]);
	assert.deepEqual(releaseMatch("ef".repeat(32), releases), []);
	assert.deepEqual(releaseMatch("abc", releases), []);
	assert.deepEqual(releaseMatch(null, releases), []);
});

test("report: build, hardware lines, options, and the release it matches", () => {
	const r = supportReport(data(), releases);
	assert.match(r, /^source: official$/m);
	assert.match(r, /^repo: RadioFoundry\/RadioFoundry$/m);
	assert.match(r, /^mcu\.idcode: 0x10076413$/m);
	assert.match(r, /^dmr: HR_C6000$/m);
	assert.match(r, /^rf: AT1846S$/m);
	assert.match(r, /^option Board revision: not set$/m);
	assert.match(r, /^release: one of our release images: v26\.11 radio1 full$/m);
	assert.match(r, /^size: 639012$/m);
	// never the chip UID: its low word is the REBOOT token
	assert.doesNotMatch(r, /00112233445566778899aabb|33221100/i);
});

test("report: a fork's image and an old firmware say so", () => {
	assert.match(supportReport(data({ sha256: "ef".repeat(32) }), releases), /^release: not a RadioFoundry release image/m);
	const old = supportReport(data({ support: null, sha256: null }), releases);
	assert.match(old, /^sha256: unavailable/m);
	assert.match(old, /update to the current release/);
});

// A Link whose requests answer from a script of replies (key=value text), recording what was asked
function fakeLink(replies) {
	const link = Object.create(Link.prototype);
	link.asked = [];
	link.request = async (cmd, payload) => {
		link.asked.push([cmd, ...payload]);
		const r = replies.shift();
		if (typeof r === "number") throw Object.assign(new LinkError(`status ${r}`), { status: r });
		return new TextEncoder().encode(r);
	};
	return link;
}

test("SUPPORT: INFO, then HASH repeated until done, with progress", async () => {
	const link = fakeLink(["source=pr\nhw.rf=AT1846S\n", "image.state=pending\nimage.done=32768\nimage.size=65537\n",
		"image.state=pending\nimage.done=65536\nimage.size=65537\n", `image.state=done\nimage.size=65537\nimage.sha256=${SHA}\n`]);
	assert.equal((await link.support())["hw.rf"], "AT1846S");
	const seen = [];
	assert.equal(await link.imageHash((d, s) => seen.push([d, s])), SHA);
	assert.deepEqual(seen, [[32768, 65537], [65536, 65537]]);
	assert.deepEqual(link.asked, [[CMD.SUPPORT, 0], [CMD.SUPPORT, 1], [CMD.SUPPORT, 1], [CMD.SUPPORT, 1]]);
});

test("SUPPORT: firmware without it (unknown command, not built in) gives null; other failures throw", async () => {
	assert.equal(await fakeLink([1]).support(), null);
	assert.equal(await fakeLink([4]).imageHash(), null);
	assert.equal(await fakeLink(["image.state=none\n"]).imageHash(), null);
	await assert.rejects(fakeLink([3]).support(), LinkError);
});

test("the download's port chooser offers the programming cables, from the one list in link.js", () => {
	const src = readFileSync(new URL("../static/js/supportpage.js", import.meta.url), "utf8");
	assert.match(src, /knownRadioPort\(\[RFOUNDRY_USB, \.\.\.CABLES\]\)/);
	assert.match(src, /requestPort\(every \? \{\} : \{ filters: \[RFOUNDRY_USB, \.\.\.CABLES\] \}\)/);
	// tools/serial_loader.py USB_SERIAL names the cable chips; every vendor there is offered
	const py = readFileSync(new URL("../../tools/serial_loader.py", import.meta.url), "utf8");
	const list = py.slice(py.indexOf("USB_SERIAL = ["), py.indexOf("]", py.indexOf("USB_SERIAL = [")));
	const vendors = new Set([...list.matchAll(/\(0x([0-9A-Fa-f]{4}),/g)].map((m) => parseInt(m[1], 16)));
	assert.deepEqual([...vendors].sort(), CABLES.map((c) => c.usbVendorId).sort());
});

// ---- the crash record

const REGS = Object.fromEntries(Array.from({ length: 14 }, (_, i) => [`crash.r${i}`, "0x4b374142"]));
const CRASH = { "crash.built": "1", "crash.valid": "1", "crash.arch": "2", "crash.kind": "1", "crash.cause": "4", "crash.flags": "0x4", "crash.count": "6",
	"crash.pc": "0x00012345", "crash.lr": "0x00012300", "crash.sp": "0x00201000", "crash.psr": "0x80000140", "crash.status": "0x80040140,0x00000000,0x00000000,0x00000000",
	"crash.task": "audio", "crash.uptime_ms": "1234567", "crash.build": "12345678", ...REGS, "crash.stack": "4b374142,00012345", "crash.tasks": "2", "crash.t0": "radi,00023457", "crash.t1": "Tmr ,00034567" };
const view = (kv) => Object.entries(kv).map(([k, v]) => `${k}=${v}`).join("\n");

test("crash record: where and in which task, never the registers or the stack; readable after the scrub", () => {
	const lines = crashLines(CRASH, { board: "Radio-1", git: "5277f73a", codec: "abc" });
	const text = lines.map((l) => diag.scrub(l)).join("\n");
	assert.match(text, /fault in audio at 0x00012345, build 0x12345678, ran 1235s; now runs Radio-1 5277f73a codec abc/);
	assert.match(text, /cause=4 .*pc=0x00012345 lr=0x00012300/);
	assert.match(text, /radi=0x00023457 Tmr=0x00034567/);
	assert.doesNotMatch(text, /4b374142|\[id\]|\[call\]/);
	assert.ok(lines.every((l) => l.length <= 300));
	assert.deepEqual(crashLines({ "crash.built": "1", "crash.valid": "0" }), []);
	assert.deepEqual(crashLines(null), []);
	assert.match(supportReport(data({ crash: lines }), releases), /^\[crash\]\nradio crash record: fault in audio/m);
	assert.doesNotMatch(supportReport(data(), releases), /\[crash\]/);
});

test("crash record: a lost link's packed cause is readable after the scrub", () => {
	const lines = crashLines({ ...CRASH, "crash.kind": "7", "crash.cause": String(0x01020304) }).map((l) => diag.scrub(l));
	assert.match(lines[0], /link lost/);
	assert.match(lines[1], /cause=0x01020304 /);
});

test("crash record: both pages that send it say so", () => {
	const en = JSON.parse(readFileSync(new URL("../i18n/en.json", import.meta.url), "utf8"));
	for (const key of ["report.text_backend", "report.text_backend_editor"]) assert.match(en[key], /last crashed/, key);
});

test("crash record: read with the probe, only from a build that has the crash log; in the user's report, not in the trail", async () => {
	diag.reset();
	// uid: the chip ID's first byte (null: a build that doesn't give it)
	const radio = (features, reply, uid = 1) => {
		const link = new Link({}), asked = [];
		link.request = async (cmd, payload) => {
			asked.push([cmd, ...(payload || [])]);
			if (cmd === CMD.VERSION) return new TextEncoder().encode(`board=Radio-1\ngit=5277f73a\nfeatures=${features}\n`);
			if (cmd === CMD.GET_VIEW) return reply();
			if (cmd === CMD.INFO_CHIP && uid !== null) return Uint8Array.from({ length: 29 }, (_, i) => (i === 6 ? uid : 0));
			throw new LinkError("not here");
		};
		return { link, views: () => asked.filter((a) => a[0] === CMD.GET_VIEW) };
	};
	const without = radio("FM,DMR", () => assert.fail("not asked"));
	assert.equal((await probe(without.link)).board, "Radio-1");
	assert.deepEqual(diag.crashRecord(), []);
	assert.equal(diag.report().crash, undefined);
	const crashed = radio("FM,CRASH_LOG", () => new TextEncoder().encode(view(CRASH)));
	await probe(crashed.link);
	assert.deepEqual(crashed.views(), [[CMD.GET_VIEW, VIEW_CRASH]]);
	assert.equal(diag.report().crash.length, 3);
	assert.ok(!diag.trail(200).some((l) => /crash/.test(l)));
	// restarted since, no record any more, or no answer: the one read before stays, and the probe still succeeds
	for (const reply of [() => new TextEncoder().encode("crash.built=1\ncrash.valid=0"), () => { throw new LinkError("no answer"); }]) {
		assert.equal((await probe(radio("CRASH_LOG", reply).link)).git, "5277f73a");
		assert.equal(diag.crashRecord().length, 3);
	}
	// another radio, read without a reload: the first one's record is not its own
	const other = radio("CRASH_LOG", () => new TextEncoder().encode("crash.built=1\ncrash.valid=0"));
	const req = other.link.request;
	other.link.request = async (cmd, payload) => (cmd === CMD.VERSION
		? new TextEncoder().encode("board=Radio-2\ngit=5277f73a\nfeatures=CRASH_LOG\n") : req(cmd, payload));
	assert.equal((await probe(other.link)).board, "Radio-2");
	assert.deepEqual(diag.crashRecord(), []);
	assert.equal(diag.report().crash, undefined);
	// the same model: told apart by the chip ID, and one without a chip ID is never taken for the radio read before
	const none = () => new TextEncoder().encode("crash.built=1\ncrash.valid=0");
	await probe(radio("CRASH_LOG", () => new TextEncoder().encode(view(CRASH))).link);
	await probe(radio("CRASH_LOG", none, 2).link);
	assert.deepEqual(diag.crashRecord(), [], "another chip ID");
	for (const [uid, kept] of [[null, 3], [null, 0]]) {
		await probe(radio("CRASH_LOG", kept ? () => new TextEncoder().encode(view(CRASH)) : none, uid).link);
		assert.equal(diag.crashRecord().length, kept, "no chip ID: only its own record");
	}
	diag.reset();
});

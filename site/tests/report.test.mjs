// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The USB adapter names (adapter.js), the CH340 banner, and Report a Problem's form and requests (report.js,
// problemreport.js), against a small stand-in for the DOM. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

import * as adapter from "../static/js/flasher/adapter.js";
import { reportBody, sendProblemReport, contactOk, practiceFetch } from "../static/js/problemreport.js";

globalThis.navigator ??= {};	// Node 20 has none, a browser always does

// ---- just enough DOM for dom.js h() and the dialog
class El {
	constructor(tag) {
		this.tagName = tag.toUpperCase();
		this.children = [];
		this.attrs = {};
		this.listeners = {};
		this.className = "";
		this.value = "";
		this.dataset = {};
	}
	append(...cs) {
		for (const c of cs) this.children.push(c instanceof El ? c : { text: String(c) });	// as the DOM: a null shows as "null"
	}
	replaceChildren(...cs) {
		this.children = [];
		this.append(...cs);
	}
	setAttribute(k, v) {
		this.attrs[k] = v;
		if (k === "checked") this.checked = true;
		else if (["type", "placeholder", "id"].includes(k)) this[k] = v;
	}
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	get textContent() { return this.children.map((c) => (c instanceof El ? c.textContent : c.text)).join(""); }
	set textContent(v) { this.children = [{ text: String(v) }]; }
	get isConnected() { return true; }
	showModal() {}
	close() { for (const f of this.listeners.close || []) f(); }
	focus() {}
	remove() {}
	replaceWith(x) { this.replacedBy = x; }
	click() {}
}
const strings = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), body: new El("body"), getElementById: (id) => (id === "i18n" ? { textContent: strings } : null) };
globalThis.addEventListener ||= () => {};
const quiet = console.debug;
console.debug = () => {};
process.on("exit", () => { console.debug = quiet; });
const en = JSON.parse(strings);

const { initReporting, reportDialog, scrubEvent, captureOptions } = await import("../static/js/report.js");
const { cableBanner } = await import("../static/js/flasher/c7000ui.js");
const diag = await import("../static/js/diag.js");

const all = (el) => [el, ...el.children.filter((c) => c instanceof El).flatMap(all)];
const find = (el, pred) => all(el).filter(pred);
const press = (b) => Promise.all((b.listeners.click || []).map((f) => f()));

// ---------------------------------------------------------------------------------------------------------------

test("adapter: the chip from the USB vendor id, the radio's own USB, WebUSB's product name", () => {
	const s = (usbVendorId, usbProductId) => adapter.fromSerialInfo({ usbVendorId, usbProductId });
	assert.deepEqual(s(0x0403, 0x6001), { vid: 0x0403, pid: 0x6001, chip: "FTDI", product: "" });
	assert.equal(s(0x1A86, 0x7523).chip, "CH340");
	assert.equal(s(0x10C4, 0xEA60).chip, "CP210x");
	assert.equal(s(0x067B, 0x2303).chip, "PL2303");
	assert.equal(s(0x2100, 0x9E5D).chip, "FTDI", "RT Systems' USB-K4Y: an FTDI chip under its own vendor id");
	assert.equal(s(0x1209, 0x7388).chip, "AIOC", "AIOC: exact pid.codes product id");
	assert.equal(s(0x1209, 0x0001).chip, "other", "other pid.codes devices are not AIOC");
	assert.equal(s(0x1FC9, 0x0094).chip, "radio USB");
	assert.equal(s(0x1FC9, 0x0095).chip, "other");
	assert.equal(s(0x2E8A, 0x000A).chip, "other");
	assert.equal(adapter.fromSerialInfo({}), null, "a port without USB ids");
	assert.equal(adapter.fromSerialInfo(undefined), null);
	const u = adapter.fromUsbDevice({ vendorId: 0x0483, productId: 0xDF11, productName: "Digital Radio in USB mode", serialNumber: "00000000010C" });
	assert.deepEqual(u, { vid: 0x0483, pid: 0xDF11, chip: "DFU bootloader", product: "Digital Radio in USB mode" });
	assert.ok(!JSON.stringify(u).includes("010C"), "never the serial number");
	assert.equal(adapter.describe(s(0x1A86, 0x7523)), "1a86:7523 CH340");
	assert.ok(adapter.isCh340(s(0x1A86, 0x7523)));
	assert.ok(!adapter.isCh340(s(0x0403, 0x6001)));
	assert.ok(!adapter.isCh340(null));
});

test("the CH340 banner shows for a 1a86 cable, not for an FTDI one", () => {
	const b = cableBanner(adapter.fromSerialInfo({ usbVendorId: 0x1A86, usbProductId: 0x7523 }));
	assert.ok(b);
	assert.equal(find(b, (e) => e.tagName === "B")[0].textContent, "CH340 Programming Cable Detected");
	assert.ok(b.textContent.includes("Programming cables with a CH340 chip can be unreliable when taking a backup or programming the radio. "
		+ "If the backup or programming fails, try another cable with an FTDI, CP210x or PL2303 chip, which are known to work well."));
	assert.equal(cableBanner(adapter.fromSerialInfo({ usbVendorId: 0x0403, usbProductId: 0x6001 })), null);
	assert.equal(cableBanner(null), null);
});

// ---------------------------------------------------------------------------------------------------------------

const META = {
	tool: "web", tool_version: "v0.9.0", board: "x", task: "install", step: "done", flash_id: "f-123", result: "failed",
	adapter: { vid: 0x1FC9, pid: 0x0094, chip: "radio USB", product: "" }, error: "flash/write: the radio stopped answering",
	decisions: { codec_mode: "merge", codec_source: "stock", key_source: "file (opener)", plan: "merge: erase 3,4; write 3:app; keep -; 9 blocks",
		files: [{ role: "stock", name: "stock-V01.00.bin", len: 1024, sha256: "ab".repeat(32), id: "codec:V01.00" }] },
};

test("report body: the page's decisions, the trail capped, empty optional fields left out", () => {
	const trail = Array.from({ length: 250 }, (_, i) => `${i}s ${"x".repeat(400)}`);
	const b = reportBody({ ...META, trail }, { message: "  ", contact: "" });
	assert.equal(b.result, "failed");
	assert.equal(b.flash_id, "f-123");
	assert.equal(b.trail.length, 200);
	assert.ok(b.trail[0].startsWith("50s "), "the newest 200");
	assert.ok(b.trail.every((l) => l.length <= 300));
	assert.ok(!("message" in b) && !("contact" in b));
	assert.deepEqual(b.decisions, META.decisions);
	const c = reportBody(META, { message: " it stopped at 40% ", contact: " me@example.org ", result: "problem" });
	assert.equal(c.message, "it stopped at 40%");
	assert.equal(c.contact, "me@example.org");
	assert.equal(c.result, "problem");
	assert.ok(contactOk("") && contactOk("a@b.co") && !contactOk("a@b") && !contactOk("me at home"));
});

// a backend stand-in: records each request, answers files from `files` (status per name)
function backend({ report = 201, files = {} } = {}) {
	const calls = [];
	const fetchFn = async (url, init) => {
		const u = new URL(url);
		calls.push({ url: u, init });
		const reply = (status, j) => ({ status, ok: status >= 200 && status < 300, json: async () => j });
		if (u.pathname === "/v1/reports") return report === 201 ? reply(201, { id: "R7K2", token: "tok", upload_until: "", max_files: 3, file_max_bytes: 1 << 20, max_bytes: 3 << 20 })
			: reply(report, { detail: "rate limited" });
		if (u.pathname === "/data/site.json") return reply(200, {});
		const name = u.searchParams.get("name");
		const st = files[name] ?? 201;
		return reply(st, st === 201 ? { name } : { detail: `refused ${st}` });
	};
	return { calls, fetchFn };
}

test("sending: the report first, then each file with its kind, name and token; a refused file doesn't fail the report", async () => {
	const be = backend({ files: { "big.bin": 413, "late.zip": 410 } });
	const files = [
		{ name: "stock.bin", kind: "stock", data: () => new Uint8Array([1, 2, 3]) },
		{ name: "big.bin", kind: "readout", data: () => new Uint8Array(10) },
		{ name: "late.zip", kind: "backup", data: () => new Uint8Array(5) },
	];
	const r = await sendProblemReport({ api: "https://api.radiofoundry.org/v1/", body: reportBody(META), files, fetchFn: be.fetchFn });
	assert.equal(r.id, "R7K2");
	assert.deepEqual(r.sent, ["stock.bin"]);
	assert.deepEqual(r.refused.map((x) => [x.name, x.why]), [["big.bin", "too-large"], ["late.zip", "too-late"]]);
	assert.equal(be.calls.length, 4);
	assert.equal(be.calls[0].init.method, "POST");
	assert.equal(be.calls[0].init.headers["Content-Type"], "application/json");
	const f = be.calls[1];
	assert.equal(f.url.pathname, "/v1/reports/R7K2/files");
	assert.deepEqual(Object.fromEntries(f.url.searchParams), { kind: "stock", name: "stock.bin", token: "tok" });
	assert.equal(f.init.headers["Content-Type"], "application/octet-stream");
	assert.deepEqual([...f.init.body], [1, 2, 3]);
	// the report itself refused: that is an error
	await assert.rejects(sendProblemReport({ api: "https://api.radiofoundry.org/v1/", body: reportBody(META), fetchFn: backend({ report: 429 }).fetchFn }), /rate limited/);
	// a 201 whose answer has no report ID: an error that says so, never "Report sent: undefined"
	const noId = async () => ({ status: 201, ok: true, json: async () => ({}) });
	await assert.rejects(sendProblemReport({ api: "https://api.radiofoundry.org/v1/", body: reportBody(META), fetchFn: noId }), /no report ID/);
	const badJson = async () => ({ status: 201, ok: true, json: async () => { throw new SyntaxError("bad json"); } });
	await assert.rejects(sendProblemReport({ api: "https://api.radiofoundry.org/v1/", body: reportBody(META), fetchFn: badJson }), /no report ID/);
	// practice mode answers here
	const p = await sendProblemReport({ api: "https://api.radiofoundry.org/v1/", body: reportBody(META), files: files.slice(0, 1), fetchFn: practiceFetch });
	assert.deepEqual([p.id, p.sent], ["practice", ["stock.bin"]]);
});

test("Report a Problem: what is sent, the files checked by default, both fields optional, the 90 days; Send posts it all", async () => {
	const be = backend({ files: { "internal-flash.bin": 413 } });
	globalThis.fetch = be.fetchFn;
	diag.reset();
	diag.note("file picked", { name: "stock.bin", size: 3 });
	diag.note("write plan merge: erase 3,4; write 3:app; keep -; 9 blocks");
	diag.setCrash(["radio crash record: fault in audio at 0x00012345"]);
	const attachments = () => [
		{ name: "stock.bin", kind: "stock", size: 3, checked: true, label: "The stock firmware file: stock.bin", data: () => new Uint8Array([1, 2, 3]) },
		{ name: "internal-flash.bin", kind: "readout", size: 2048, checked: true, label: "The firmware read from the radio", data: () => new Uint8Array(2048) },
		{ name: "radio.zip", kind: "backup", size: 4096, checked: true, label: "The backup: radio.zip", data: () => new Uint8Array(4096) },
	];
	await initReporting({ tool: "flasher", context: () => ({}), attachments, backend: { api: "https://api.radiofoundry.org/v1/", meta: () => META } });
	const d = reportDialog();
	const text = d.textContent;
	assert.ok(!text.includes("null") && !text.includes("undefined"), "no empty part written out");
	assert.ok(text.includes(en["report.text_backend"]), "the lead says what is sent automatically");
	assert.ok(text.includes("Message (optional)"));
	assert.ok(text.includes("Email, if you'd like a reply (optional)"));
	assert.ok(text.includes("Attached files and your email address are deleted within 90 days."));
	assert.ok(text.includes("A backup holds your channels, contacts and the radio's calibration."));
	const boxes = find(d, (e) => e.tagName === "INPUT" && e.type === "checkbox");
	assert.equal(boxes.length, 3);
	assert.ok(boxes.every((b) => b.checked), "every file checked by default");
	for (const [label, size] of [["stock.bin", "1 KB"], ["The firmware read from the radio", "2 KB"], ["radio.zip", "4 KB"]]) {
		assert.ok(text.includes(label) && text.includes(size), `${label} with its size`);
	}
	boxes[2].checked = false;	// the backup left out
	const [message] = find(d, (e) => e.tagName === "TEXTAREA");
	const [email] = find(d, (e) => e.tagName === "INPUT" && e.type === "email");
	message.value = "Stopped at 40%.";
	email.value = "ham@example.org";
	const send = find(d, (e) => e.tagName === "BUTTON" && e.textContent === en["report.send"])[0];
	await press(send);
	const posts = be.calls.filter((c) => c.url.pathname.startsWith("/v1/reports"));
	assert.equal(posts.length, 3, "the report and the two checked files");
	const body = JSON.parse(posts[0].init.body);
	assert.equal(body.result, "failed");
	assert.equal(body.tool, "web");
	assert.equal(body.flash_id, "f-123");
	assert.equal(body.message, "Stopped at 40%.");
	assert.equal(body.contact, "ham@example.org");
	assert.deepEqual(body.adapter, META.adapter);
	assert.deepEqual(body.decisions, META.decisions);
	assert.ok(body.trail.some((l) => l.includes("write plan merge")), "the trail");
	assert.equal(body.trail.at(-1), "radio crash record: fault in audio at 0x00012345");
	assert.deepEqual(posts.slice(1).map((c) => c.url.searchParams.get("kind")), ["stock", "readout"]);
	const after = d.textContent;
	assert.ok(after.includes("Report sent: R7K2. Quote it if you write to us."));
	assert.ok(after.includes("internal-flash.bin was not sent: the file is larger than a report can take"), "the refused file is named");

	// an address that isn't one stops the send; an empty one is fine
	const d2 = reportDialog();
	find(d2, (e) => e.tagName === "INPUT" && e.type === "email")[0].value = "ham@";
	const n = be.calls.length;
	await press(find(d2, (e) => e.tagName === "BUTTON" && e.textContent === en["report.send"])[0]);
	assert.equal(be.calls.length, n, "nothing sent");
	assert.ok(d2.textContent.includes(en["report.email_bad"]));
});

// The rendered text of every state of the dialog: never an empty part written out as "null" or "undefined"
const clean = (el, what) => {
	const s = el.textContent;
	assert.ok(!/null|undefined/.test(s), `${what}: ${s}`);
	return s;
};

// A failure says what to do next and offers Try Again in the notice itself: pressing it takes the notice away first,
// so a second failure replaces the first rather than stacking a second card under it
test("an error notice gives the way on and a Try Again that removes it before retrying", async () => {
	const { errorNotice } = await import("../static/js/report.js?retry");
	const plain = errorNotice("It failed.");
	assert.equal(find(plain, (e) => e.tagName === "BUTTON" && e.textContent === en["report.try_again"]).length, 0, "no retry, no button");
	const order = [];
	const el = errorNotice("It failed.", { next: "Turn it off and on.", retry: () => order.push("retry") });
	el.remove = () => order.push("removed");
	assert.ok(clean(el, "notice with retry").includes("Turn it off and on."));
	const [again] = find(el, (e) => e.tagName === "BUTTON" && e.textContent === en["report.try_again"]);
	assert.ok(again, "Try Again in the notice");
	await press(again);
	assert.deepEqual(order, ["removed", "retry"]);
});

test("Report a Problem renders cleanly in every state: no files, some files, sending, sent, a refused file, failed", async () => {
	// the plain dialog (no backend, no Sentry: the editor with reporting off): a fresh module
	const plain = await import("../static/js/report.js?plain");
	await plain.initReporting({ tool: "editor", context: () => ({}) });
	clean(plain.reportDialog(), "download only, no files");
	await plain.initReporting({ tool: "editor", context: () => ({}), attachments: () => [{ name: "a.bin", label: "Include the codeplug I am editing", data: () => new Uint8Array(1) }] });
	clean(plain.reportDialog(), "download only, one file");
	clean(plain.reportLine(), "report line");
	clean(plain.errorNotice("It failed."), "error notice");

	const fresh = await import("../static/js/report.js?backend");
	let release;
	const gate = new Promise((r) => { release = r; });
	const be = backend({ files: { "late.zip": 410 } });
	globalThis.fetch = async (url, init) => {
		if (String(url).includes("/v1/reports")) await gate;
		return be.fetchFn(url, init);
	};
	const meta = { api: "https://api.radiofoundry.org/v1/", meta: () => META };
	await fresh.initReporting({ tool: "flasher", context: () => ({}), attachments: () => [], backend: meta });
	clean(fresh.reportDialog(), "backend, no files");
	const files = [
		{ name: "stock.bin", kind: "stock", size: 3, checked: true, label: "The stock firmware file: stock.bin", data: () => new Uint8Array(3) },
		{ name: "late.zip", kind: "backup", size: 5, checked: true, label: "The backup: late.zip", data: () => new Uint8Array(5) },
	];
	await fresh.initReporting({ tool: "flasher", context: () => ({}), attachments: () => files, backend: meta });
	const d = fresh.reportDialog();
	clean(d, "backend, two files");
	const sending = press(find(d, (e) => e.tagName === "BUTTON" && e.textContent === en["report.send"])[0]);
	await new Promise((r) => setTimeout(r, 5));
	assert.ok(clean(d, "sending").includes(en["report.sending"]));
	release();
	await sending;
	const sent = clean(d, "sent, one file refused");
	assert.ok(sent.includes("Report sent: R7K2.") && sent.includes("late.zip was not sent"));
	// the report itself refused
	globalThis.fetch = backend({ report: 429 }).fetchFn;
	const d2 = fresh.reportDialog();
	await press(find(d2, (e) => e.tagName === "BUTTON" && e.textContent === en["report.send"])[0]);
	assert.ok(clean(d2, "failed").includes("rate limited"));
	// the other parts this work added
	clean(fresh.reportLine(), "report line");
	clean(fresh.errorNotice("It failed."), "error notice");
	clean(cableBanner(adapter.fromSerialInfo({ usbVendorId: 0x1A86, usbProductId: 0x7523 })), "CH340 banner");
});

test("a Sentry event's context is scrubbed value by value: an ID in a list stays valid, a callsign and an email go", () => {
	const ev = scrubEvent({ message: "Q0TST failed", contexts: { rfoundry: { iddb: [9991234, 12], dirty: false, step: 0,
		trail: ["0.1s contact a@b.com, call W1AW", { n: 7 }] } } });
	assert.equal(ev.message, "[call] failed");
	assert.deepEqual(ev.contexts.rfoundry, { iddb: ["[id]", 12], dirty: false, step: 0, trail: ["0.1s contact [email], call [call]", { n: 7 }] });
});

test("a Sentry event keeps a file's size: a picked stock file's size is not taken for a DMR ID", () => {
	const ev = scrubEvent({ contexts: { rfoundry: { vendor_file: { picked: { name: "Stock-V02.06.bin", size: 1048832 }, id: 9991234 },
		trail: ['113.6s file picked {"name":"Stock-V02.06.bin","size":1048832}'] } } });
	assert.equal(ev.contexts.rfoundry.vendor_file.picked.size, 1048832);
	assert.equal(ev.contexts.rfoundry.vendor_file.id, "[id]");
	const line = ev.contexts.rfoundry.trail[0];
	assert.equal(JSON.parse(line.slice(line.indexOf("{"))).size, 1048832);
});

test("an error with a catalog key is grouped by the key, so a translated message is the same issue as the English one", () => {
	const rec = { stage: "update/update", params: { kind: "silent" } };
	const es = Object.assign(new Error("La radio no respondió."), { key: "flash.err.no_answer" });
	const en = Object.assign(new Error("The radio did not respond."), { key: "flash.err.no_answer" });
	const a = captureOptions(rec, es, { radio: "r1" }), b = captureOptions(rec, en, { radio: "r1" });
	assert.deepEqual(a.fingerprint, ["msg_key", "flash.err.no_answer"]);
	assert.deepEqual(a.fingerprint, b.fingerprint);
	assert.equal(a.tags.msg_key, "flash.err.no_answer");
	assert.deepEqual(a.contexts.rfoundry, { radio: "r1", params: { kind: "silent" } });
	// any other error keeps Sentry's own grouping
	const plain = captureOptions({ stage: "x", code: 5 }, new Error("boom"), {});
	assert.equal(plain.fingerprint, undefined);
	assert.deepEqual(plain.tags, { stage: "x", code: "5" });
});

test("the report line under a failure links Discord, the community group and the GitHub issues, when the site names them", async () => {
	const withLinks = await import("../static/js/report.js?community");
	globalThis.fetch = async () => ({ ok: true, status: 200, json: async () => ({ discord: "https://discord.gg/V5qZWtJwXk", community: "https://www.facebook.com/groups/radiofoundry/", repo: "https://github.com/radiofoundry/radiofoundry" }) });
	await withLinks.initReporting({ tool: "flasher", context: () => ({}) });
	const links = find(withLinks.reportLine(), (e) => e.tagName === "A");
	assert.deepEqual(links.map((a) => [a.attrs.href, a.textContent]), [
		["https://discord.gg/V5qZWtJwXk", en["report.discord"]],
		["https://www.facebook.com/groups/radiofoundry/", en["report.community"]],
		["https://github.com/radiofoundry/radiofoundry/issues/new/choose", en["report.issue"]]]);
	assert.equal(find(links[0], (e) => e.tagName === "SPAN")[0]?.className, "icon icon-discord");
	// a site without them: the report button alone, no empty "Get help:"
	const bare = await import("../static/js/report.js?bare");
	globalThis.fetch = async () => ({ ok: true, status: 200, json: async () => ({}) });
	await bare.initReporting({ tool: "flasher", context: () => ({}) });
	assert.ok(!bare.reportLine().textContent.includes(en["report.help_lead"]));
});

// The editor's Report a Problem posts the report as the installer's does. A codeplug has no kind that is sent, so it
// goes only in the downloaded zip, and the dialog says so
test("the editor's report goes to the backend without the codeplug; the dialog says how to share one", async () => {
	const ed = await import("../static/js/report.js?editor-backend");
	const be = backend();
	globalThis.fetch = be.fetchFn;
	diag.reset();
	diag.error("read", new Error("The radio did not answer through the programming cable."));
	const files = () => [{ name: "codeplug-edited.bin", label: en["report.attach_codeplug"], checked: true, data: () => new Uint8Array(8) }];
	const meta = () => ({ tool: "editor", board: "board-a", task: "codeplug", step: "read", result: "failed", error: "read: no answer" });
	await ed.initReporting({ tool: "editor", context: () => ({}), attachments: files, backend: { api: "https://api.radiofoundry.org/v1/", meta, lead: "report.text_backend_editor" } });
	const d = ed.reportDialog();
	const text = clean(d, "editor, backend");
	assert.ok(text.includes(en["report.text_backend_editor"]));
	assert.ok(text.includes(en["report.attach_note_download"]));
	await press(find(d, (e) => e.tagName === "BUTTON" && e.textContent === en["report.send"])[0]);
	const posts = be.calls.filter((c) => c.url.pathname.startsWith("/v1/reports"));
	assert.equal(posts.length, 1, "the report only, no codeplug");
	const body = JSON.parse(posts[0].init.body);
	assert.deepEqual([body.tool, body.board, body.task, body.step], ["editor", "board-a", "codeplug", "read"]);
	assert.ok(body.trail.some((l) => l.includes("read: ")), "the trail");
	assert.ok(d.textContent.includes("Report sent: R7K2."));
});

// A stand-in for the Sentry browser bundle: event ids in order, the ingest's answers given by the test
function fakeSentry() {
	const S = { hooks: {}, n: 0, onFlush: null };
	Object.assign(S, {
		init() {}, setTag() {},
		getClient: () => ({ on: (ev, f) => { S.hooks[ev] = f; } }),
		captureException: () => `e${++S.n}aaaaaaaaaaaaaa`,
		captureMessage: () => `m${++S.n}aaaaaaaaaaaaaa`,
		withScope: (fn) => fn({ addAttachment() {}, setTag() {}, setContext() {} }),
		flush: async () => { S.onFlush?.(); return true; },
		answer: (id, statusCode) => S.hooks.afterSendEvent({ event_id: id }, statusCode ? { statusCode } : {}),
	});
	return S;
}

// "Reported" only once the error tracker took the event: the SDK can drop an event in the browser, and nothing
// answers, and the user must not be told the error was reported (#1955: a reference that reached no one)
test("an error says it was reported only after the error tracker took it; otherwise the report line stays", async () => {
	const S = fakeSentry();
	const saved = { Sentry: globalThis.Sentry, location: globalThis.location, head: document.head };
	const store = new Map(), storage = Object.getOwnPropertyDescriptor(globalThis, "localStorage");
	Object.defineProperty(globalThis, "localStorage", { configurable: true, value: { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v) } });
	globalThis.Sentry = S;
	globalThis.location = { search: "", hostname: "test", hash: "" };
	document.head = { append: (el) => el.onload?.() };
	globalThis.fetch = async () => ({ ok: true, status: 200, json: async () => ({ reports: { sentry_dsn: "https://k@example.org/1" } }) });
	try {
		const r = await import("../static/js/report.js?sentry");
		await r.initReporting({ tool: "editor", context: () => ({}) });
		const reported = (id) => en["report.reported"].replace("{id}", id);

		// taken: the report line first, then the reported box in its place
		const ok = diag.error("read", new Error("no answer"));
		const line = r.reportedLine(ok);
		assert.ok(line.textContent.includes(en["report.lead"]) && !line.textContent.includes(reported("e1aaaaaa")));
		S.answer(ok.eventId, 200);
		assert.ok(line.replacedBy?.textContent.includes(reported("e1aaaaaa")), "reported once taken");
		assert.ok(r.reportedLine(ok).textContent.includes(reported("e1aaaaaa")), "shown again: reported right away");

		// dropped in the browser (no answer) or refused (429): never "reported"
		const held = diag.error("read", new Error("held back"));
		const heldLine = r.reportedLine(held);
		assert.equal(heldLine.replacedBy, undefined);
		assert.ok(!r.reportedLine(held).textContent.includes(reported("e2aaaaaa")));
		const refused = diag.error("read", new Error("refused"));
		const refusedLine = r.reportedLine(refused);
		S.answer(refused.eventId, 429);
		assert.equal(refusedLine.replacedBy, undefined);

		// once per page visit: the same failure again keeps the delivered reference, whatever its numbers; an event that
		// was refused is not counted as sent
		const events = S.n;
		assert.equal(diag.error("read", new Error("no answer")).eventId, ok.eventId);
		assert.equal(S.n, events, "nothing sent for the repeat");
		const at = (a) => diag.error("write", new Error(`stopped at ${a}: no answer after 5 tries`)).eventId;
		assert.equal(at("0x0001F570"), at("0x0002554C"));
		assert.equal(S.n, events + 1);
		assert.notEqual(diag.error("read", new Error("refused")).eventId, refused.eventId, "refused before: sent now");

		// no more than five in a page visit; the line under the error still offers the report. Another visit starts again
		const full = S.n, sixth = diag.error("read", new Error("a sixth one"));
		assert.equal(full, 5);
		assert.ok(sixth.eventId === undefined && S.n === full);
		assert.ok(r.reportedLine(sixth).textContent.includes(en["report.lead"]));
		assert.equal(diag.error("read", new Error("no answer")).eventId, ok.eventId, "a repeat keeps its reference");
		const again = async (tag) => {
			const m = await import(`../static/js/report.js?${tag}`), hooks = { ...S.hooks };
			await m.initReporting({ tool: "editor", context: () => ({}) });
			S.hooks = hooks;	// the answers below are for the first visit
			return diag.error("read", new Error("no answer")).eventId;
		};
		assert.equal(await again("visit1b"), ok.eventId);
		assert.notEqual(diag.error("write", new Error("no answer")).eventId, ok.eventId, "another step is another error");

		// a failure the flash log takes is not sent as well; one of the script itself is, for its stack
		const n = S.n;
		const cable = new Error("the connection was lost"), bug = new TypeError("x is null");
		diag.inFlashLog(cable);
		diag.inFlashLog(bug);
		const rec = diag.error("install/write", cable);
		assert.ok(rec.logged && !rec.eventId && S.n === n);
		assert.ok(r.reportedLine(rec).textContent.includes(en["report.lead"]), "the report line, no reference");
		assert.ok(diag.error("install/write", bug).eventId && S.n === n + 1);

		// a radio that couldn't be connected and a wrong file are not sent; the report line is still there
		const { TransportError } = await import("../static/js/codeplug/transport.js");
		const { FileError } = await import("../static/js/editor/files.js");
		const { CableError } = await import("../static/js/flasher/link.js");
		const { keyedError } = await import("../static/js/flasher/dom.js");
		const dom = (name, message) => Object.assign(new Error(message), { name });
		const count = S.n;
		for (const e of [dom("NetworkError", "Failed to open serial port."), dom("NetworkError", "The device has been lost."),
			dom("SecurityError", "Failed to execute 'open' on 'USBDevice': Access denied."), new TransportError("no_answer_cable"), new TransportError("not_rfoundry"),
			new CableError("stalled", "the cable took nothing"), keyedError("flash.err.no_serial"), new FileError("unknown_file")]) {
			const x = diag.error("connect", e);
			assert.equal(x.eventId, undefined, e.message);
			assert.ok(r.reportedLine(x).textContent.includes(en["report.lead"]));
		}
		assert.equal(S.n, count);
		// a port the page itself left open, and a failure past the connection, are
		assert.ok(diag.error("connect", dom("InvalidStateError", "The port is already open.")).eventId);
		assert.ok(diag.error("write codeplug", new TransportError("verify_failed")).eventId);
		assert.equal(S.n, count + 2);

		// once a day from this browser: another page visit the same day keeps the delivered reference; one not
		// delivered, another day or another version of the site sends again
		assert.equal(await again("visit2"), ok.eventId);
		assert.ok(diag.error("write codeplug", new TransportError("verify_failed")).eventId.startsWith(`e${S.n}a`), "never delivered: sent now");
		const kept = JSON.parse(store.get("rfoundry-errors-sent"));
		store.set("rfoundry-errors-sent", JSON.stringify({ ...kept, for: "2000-01-01 " }));
		assert.notEqual(await again("visit3"), ok.eventId, "another day");
		store.set("rfoundry-errors-sent", "{broken");
		assert.ok(await again("visit4"), "storage that can't be read: sent");

		// Report a Problem without a backend: "sent" only when the ingest took it
		const send = async () => {
			const d = r.reportDialog();
			await press(find(d, (e) => e.tagName === "BUTTON" && e.textContent === en["report.send"])[0]);
			return d.textContent;
		};
		S.onFlush = null;
		assert.ok((await send()).includes(en["report.send_failed"]), "no answer: not sent");
		S.onFlush = () => S.answer(`m${S.n}aaaaaaaaaaaaaa`, 200);
		assert.ok((await send()).includes(en["report.sent"].replace("{id}", `m${S.n}aaaaaa`.slice(0, 8))), "taken: sent with its reference");
	} finally {
		Object.assign(globalThis, { Sentry: saved.Sentry, location: saved.location });
		document.head = saved.head;
		storage ? Object.defineProperty(globalThis, "localStorage", storage) : delete globalThis.localStorage;
	}
});

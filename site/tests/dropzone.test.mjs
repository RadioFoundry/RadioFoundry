// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dom.js dropZone(): a file dragged from the desktop onto a region goes to its handler; other drags, and a file dropped
// on a file picker inside the region, or a file that is not a .bin, don't. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";

// ---- just enough DOM for dropZone()
class El {
	constructor(tag) { Object.assign(this, { tagName: tag.toUpperCase(), listeners: {}, classes: new Set(), parent: null, attrs: {}, dataset: {} }); }
	get classList() { return { add: (c) => this.classes.add(c), remove: (c) => this.classes.delete(c) }; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	closest(sel) {
		for (let e = this; e; e = e.parent) {
			if (e.tagName === "INPUT" && e.attrs.type === "file") return e;
			if (sel.includes("label.file-pick") && e.tagName === "LABEL" && e.classes.has("file-pick")) return e;
		}
		return null;
	}
	contains(x) {
		for (let e = x; e; e = e.parent) if (e === this) return true;
		return false;
	}
}
globalThis.document = { createElement: (t) => new El(t), getElementById: () => null, body: new El("body") };
const { dropZone } = await import("../static/js/flasher/dom.js");

const file = (name, bytes) => ({ name, arrayBuffer: async () => new Uint8Array(bytes).buffer });
// Fires ev at zone as if it happened on target; resolves when the handlers have, says whether the default was stopped
async function fire(zone, ev, { target = zone, types = ["Files"], files = [], relatedTarget = null } = {}) {
	let stopped = false;
	const e = { target, relatedTarget, preventDefault() { stopped = true; }, dataTransfer: { types, files, dropEffect: "none" } };
	for (const f of zone.listeners[ev] || []) await f(e);
	return stopped;
}

function zone() {
	const got = [], rejected = [];
	const el = dropZone(new El("details"), (f) => got.push(f), { accept: [".bin"], onReject: (name) => rejected.push(name) });
	return { el, got, rejected };
}

test("a dropped file goes to the handler with its name and bytes", async () => {
	const { el, got } = zone();
	assert.equal(await fire(el, "dragover"), true, "a file drag is allowed over the zone");
	assert.equal(await fire(el, "drop", { files: [file("rfoundry_md380.bin", [1, 2, 3])] }), true);
	assert.equal(got.length, 1);
	assert.equal(got[0].name, "rfoundry_md380.bin");
	assert.deepEqual([...got[0].data], [1, 2, 3]);
});

test("only the first of several files is taken", async () => {
	const { el, got } = zone();
	await fire(el, "drop", { files: [file("a.bin", [1]), file("b.bin", [2])] });
	assert.deepEqual(got.map((f) => f.name), ["a.bin"]);
});

test("text or a link dragged across the page is not taken", async () => {
	const { el, got } = zone();
	assert.equal(await fire(el, "dragenter", { types: ["text/plain"] }), false);
	assert.equal(el.classes.has("drop-over"), false);
	assert.equal(await fire(el, "dragover", { types: ["text/uri-list"] }), false);
	assert.equal(await fire(el, "drop", { types: ["text/plain"] }), false);
	assert.equal(got.length, 0);
});

test("the zone is lit while a file is over it or its children", async () => {
	const { el } = zone();
	const child = new El("p");
	child.parent = el;
	await fire(el, "dragenter");
	await fire(el, "dragenter", { target: child });
	await fire(el, "dragleave", { relatedTarget: child });	// onto a child: still in the zone
	assert.equal(el.classes.has("drop-over"), true, "still over a child");
	await fire(el, "dragleave", { target: child, relatedTarget: null });
	assert.equal(el.classes.has("drop-over"), false, "left the zone");
	await fire(el, "dragenter");
	await fire(el, "drop", { files: [file("x.bin", [0])] });
	assert.equal(el.classes.has("drop-over"), false, "a drop ends it");
});

test("the outline goes off when a redraw removed the element the drag was over", async () => {
	const { el } = zone();
	const child = new El("p");
	child.parent = el;
	await fire(el, "dragenter", { target: child });
	child.parent = null;	// redrawn away: its dragleave never comes, the zone's comes with the page outside it
	await fire(el, "dragleave", { relatedTarget: new El("body") });
	assert.equal(el.classes.has("drop-over"), false);
});

test("a file that is not a .bin, or a folder, is not taken and is reported", async () => {
	const { el, got, rejected } = zone();
	assert.equal(await fire(el, "drop", { files: [file("manifest.json", [1])] }), true);
	assert.equal(await fire(el, "drop", { files: [file("build.zip", [1])] }), true);
	const folder = { name: "build_dm1701.bin", arrayBuffer: async () => { throw new Error("a folder"); } };
	await fire(el, "drop", { files: [folder] });
	assert.equal(got.length, 0);
	assert.deepEqual(rejected, ["manifest.json", "build.zip", "build_dm1701.bin"]);
	await fire(el, "drop", { files: [file("RFOUNDRY_MD380.BIN", [1])] });
	assert.equal(got.length, 1, "the ending in any case");
});

test("a file dropped on a file picker inside the zone is the picker's", async () => {
	const { el, got } = zone();
	const label = new El("label");
	label.parent = el;
	const input = new El("input");
	input.attrs.type = "file";
	input.parent = label;
	await fire(el, "dragenter");
	assert.equal(await fire(el, "dragover", { target: input }), false, "the picker's own dragover goes on, so its drop does");
	assert.equal(el.classes.has("drop-over"), false, "the zone is not lit over the picker");
	assert.equal(await fire(el, "drop", { target: input, files: [file("second.bin", [9])] }), false, "the picker's own drop goes on");
	assert.equal(got.length, 0);
	assert.equal(el.classes.has("drop-over"), false);
});

test("a file dropped on a picker's label text is not taken either", async () => {
	const { el, got } = zone();
	const label = new El("label");
	label.classes.add("file-pick");
	label.parent = el;
	const span = new El("span");
	span.parent = label;
	assert.equal(await fire(el, "dragenter", { target: span }), false);
	assert.equal(await fire(el, "drop", { target: span, files: [file("manifest.json", [1])] }), false);
	assert.equal(got.length, 0);
});

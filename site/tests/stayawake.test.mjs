// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The computer kept awake during a long read (dom.js stayAwake). Run with site/tests/run.sh.
import { test } from "node:test";
import assert from "node:assert/strict";
import { stayAwake } from "../static/js/flasher/dom.js";

const tick = () => new Promise((r) => setTimeout(r, 1));

// A page and its wake lock: holds are the locks given, open the requests not answered yet
function page(t, { slow = false } = {}) {
	const kept = ["document", "window", "navigator"].map((k) => [k, Object.getOwnPropertyDescriptor(globalThis, k)]);
	t.after(() => { for (const [k, d] of kept) if (d) Object.defineProperty(globalThis, k, d); else delete globalThis[k]; });
	const listeners = () => {
		const on = new Map();
		return { on, addEventListener: (k, f) => on.set(k, f), removeEventListener: (k, f) => { if (on.get(k) === f) on.delete(k); } };
	};
	const doc = Object.assign(listeners(), { visibilityState: "visible" }), win = listeners(), holds = [], open = [];
	const give = () => { const w = { released: false, release: async () => { w.released = true; } }; holds.push(w); return w; };
	const wakeLock = { request: () => (slow ? new Promise((r) => open.push(() => r(give()))) : Promise.resolve(give())) };
	for (const [k, value] of [["document", doc], ["window", win], ["navigator", { wakeLock }]]) Object.defineProperty(globalThis, k, { value, configurable: true, writable: true });
	return { doc, win, holds, open };
}

test("the computer stays awake while the read runs, also after the page was hidden, and no longer", async (t) => {
	const { doc, win, holds } = page(t);
	const r = await stayAwake(async () => {
		await tick();
		assert.equal(holds.filter((w) => !w.released).length, 1);
		assert.ok(win.on.has("beforeunload"));
		holds[0].released = true;	// the browser takes it when the page is hidden
		doc.on.get("visibilitychange")();
		await tick();
		assert.equal(holds.filter((w) => !w.released).length, 1, "taken again");
		return 7;
	});
	assert.equal(r, 7);
	assert.ok(holds.every((w) => w.released));
	assert.equal(doc.on.size + win.on.size, 0);
	await assert.rejects(stayAwake(async () => { await tick(); throw new Error("no"); }), /no/);
	assert.ok(holds.every((w) => w.released) && doc.on.size + win.on.size === 0, "after a failure too");
});

test("two requests at once leave one hold, and one given after the end is let go", async (t) => {
	const { doc, holds, open } = page(t, { slow: true });
	await stayAwake(async () => {
		doc.on.get("visibilitychange")();
		open.splice(0).forEach((f) => f());
		await tick();
		assert.equal(holds.length, 2);
		assert.equal(holds.filter((w) => !w.released).length, 1);
		doc.on.get("visibilitychange")();
	});
	open.splice(0).forEach((f) => f());
	await tick();
	assert.ok(holds.length === 3 && holds.every((w) => w.released));
});

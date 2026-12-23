// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// bytes.js sleep(): the page's timer in front, a worker's in a background tab, and the page's again without a worker
import { test } from "node:test";
import assert from "node:assert/strict";
import { sleep } from "../static/js/flasher/bytes.js";

test("sleep: a background tab waits on a worker's timer, and a worker that fails leaves nothing waiting", async (t) => {
	const real = globalThis.setTimeout;
	let made = 0, posted = 0, worker = null;
	globalThis.Worker = class {
		constructor() { made++; worker = this; }
		postMessage([id, ms]) { posted++; if (!this.dead) real(() => this.onmessage({ data: id }), ms); }
	};
	globalThis.document = { hidden: false };
	t.after(() => {
		globalThis.setTimeout = real;
		delete globalThis.Worker;
		delete globalThis.document;
	});
	await sleep(1);
	assert.equal(made, 0, "in front: the page's timer");
	document.hidden = true;
	globalThis.setTimeout = (fn, ms) => real(fn, Math.max(ms, 1000));	// the browser's pace in the background
	const t0 = Date.now();
	for (let i = 0; i < 20; i++) await sleep(2);
	assert.ok(Date.now() - t0 < 900, "twenty waits keep their pace");
	assert.deepEqual([made, posted], [1, 20], "one worker");
	worker.dead = true;
	const waiting = sleep(2);
	worker.onerror();
	await waiting;
	globalThis.setTimeout = real;
	await sleep(1);
	assert.equal(posted, 21, "the page's timer from then on");
});

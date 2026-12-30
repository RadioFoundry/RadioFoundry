// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the installer and the codeplug editor show while their scripts load, and when one of them doesn't arrive: from the
// page alone, without any of those scripts.
import test from "node:test";
import assert from "node:assert/strict";
import vm from "node:vm";
import { readFileSync } from "node:fs";

const read = (p) => readFileSync(new URL(`../${p}`, import.meta.url), "utf8");
const partial = read("templates/partials/load_state.html");

function page() {
	const loading = { hidden: false }, failed = { hidden: true, previousElementSibling: loading }, timers = [];
	const doc = { there: true, getElementById: (id) => (id === "load-failed" && doc.there ? failed : null) };
	const ctx = vm.createContext({ document: doc, setTimeout: (f, ms) => timers.push([f, ms]) });
	vm.runInContext(partial.match(/<script>([\s\S]*?)<\/script>/)[1], ctx);
	return { loading, failed, timers, doc, ctx };
}

test("a script that doesn't arrive: the page says so instead of Loading", () => {
	const p = page();
	assert.deepEqual([p.loading.hidden, p.failed.hidden], [false, true]);
	vm.runInContext("loadFailed()", p.ctx);
	assert.deepEqual([p.loading.hidden, p.failed.hidden], [true, false]);
});

test("a load that hangs says so too, and a page that runs is left alone", () => {
	const p = page();
	assert.equal(p.timers.length, 1);
	assert.ok(p.timers[0][1] <= 30000);
	p.timers[0][0]();
	assert.equal(p.failed.hidden, false);
	const ran = page();
	ran.doc.there = false;	// the scripts replaced it
	ran.timers[0][0]();
	assert.equal(ran.failed.hidden, true);
});

test("both pages have it, and their scripts report a failed load", () => {
	assert.match(partial, /<p class="muted">[^\n]*<\/p>\n<div id="load-failed"/, "Loading comes right before it");
	for (const name of ["flash", "codeplug"]) assert.match(read(`templates/${name}.html`), /\{\{\{ load_state \}\}\}/, name);
	const build = read("rfoundrysite/build.py");
	for (const js of ["flasher/app.js", "editor/app.js"])
		assert.match(build, new RegExp(`static/js/${js.replace(".", "\\.")}\\?v=%s" onerror="loadFailed\\(\\)"`), js);
});

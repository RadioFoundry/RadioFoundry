// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Privacy Requests page's two forms (privacy.js) in Node, on the flasher page tests' stand-in for the DOM. Run with
// site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { El } from "./flasherpage.mjs";
import { STORE, ERASE_MAX } from "../static/js/privacydata.js";

const STRINGS = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
const id = (n) => `00000000-0000-4000-8000-${String(n).padStart(12, "0")}`;
let loads = 0;

// The page with these remembered IDs; reply(body) gives the API's answer: [status, JSON]
async function open(saved, reply) {
	const els = {}, calls = [];
	for (const [name, tag] of Object.entries({ "privacy-erase": "form", "privacy-saved-list": "div", "privacy-ids": "textarea", "privacy-my-ip": "input",
		"privacy-erase-go": "button", "privacy-erase-result": "div", "privacy-ask": "form", "privacy-kind": "select", "privacy-message": "textarea",
		"privacy-email": "input", "privacy-ask-go": "button", "privacy-ask-result": "div" })) els[name] = new El(tag);
	const stored = new Map([[STORE, JSON.stringify(saved.map((n) => ({ id: id(n), kind: "use", task: "install", radio: "Radio A", date: "2026-01-01T00:00:00Z" })))]]);
	Object.assign(globalThis, { Node: El,
		document: { body: new El("body"), documentElement: { lang: "en" }, createElement: (t) => new El(t), addEventListener() {},
			getElementById: (n) => (n === "i18n" ? { textContent: STRINGS } : els[n] || null), querySelector: () => null },
		localStorage: { getItem: (k) => stored.get(k) ?? null, setItem: (k, v) => { stored.set(k, String(v)); } },
		fetch: async (url, init) => {
			const body = JSON.parse(init.body);
			calls.push(body);
			const [status, j] = reply(body);
			return { status, ok: status < 300, json: async () => j };
		} });
	await import(`../static/js/privacy.js?page=${++loads}`);
	return { els, calls, left: () => JSON.parse(stored.get(STORE)).map((x) => x.id), boxes: () => els["privacy-saved-list"].querySelectorAll("input"),
		erase: async () => { await els["privacy-erase"].fire("submit"); return els["privacy-erase-result"].textContent; },
		ask: async () => { await els["privacy-ask"].fire("submit"); return els["privacy-ask-result"].textContent; } };
}

test("only the checked IDs are deleted, and they leave the list", async () => {
	const p = await open([1, 2], () => [200, { uses: 1, reports: 1, addressed: 0 }]);
	assert.deepEqual(p.boxes().map((x) => x.checked), [false, false]);
	p.boxes()[1].checked = true;
	p.boxes()[1].value = id(2);
	assert.equal(await p.erase(), "Deleted 1 problem report. Removed the identifying details from 1 task record.");
	assert.deepEqual(p.calls, [{ ids: [id(2)] }]);
	assert.deepEqual(p.left(), [id(1)]);
});

test("nothing picked, or an entry that is no ID: nothing is sent", async () => {
	const p = await open([1], () => [200, {}]);
	assert.match(await p.erase(), /at least one ID/);
	p.els["privacy-ids"].value = "abc";
	assert.match(await p.erase(), /aren't valid IDs: abc/);
	assert.deepEqual(p.calls, []);
});

test("nothing matched: the typed ID and the list stay", async () => {
	const p = await open([1], () => [200, { uses: 0, reports: 0, addressed: 0 }]);
	p.els["privacy-ids"].value = id(9);
	p.boxes()[0].checked = true;
	p.boxes()[0].value = id(1);
	assert.match(await p.erase(), /No data matched/);
	assert.equal(p.els["privacy-ids"].value, id(9));
	assert.deepEqual(p.left(), [id(1)]);
	assert.equal(p.els["privacy-erase-go"].disabled, false);
});

test("a later request fails: what was deleted is said, and only the rest is left to send", async () => {
	const p = await open([], (body) => (body.ids.length === ERASE_MAX ? [200, { uses: ERASE_MAX }] : [429, {}]));
	p.els["privacy-ids"].value = Array.from({ length: ERASE_MAX + 2 }, (_, i) => id(i)).join("\n");
	assert.match(await p.erase(), /from 50 task records\. Too many requests/);
	assert.equal(p.els["privacy-ids"].value, [id(ERASE_MAX), id(ERASE_MAX + 1)].join("\n"));
});

test("a request for a copy needs a message and an address, and shows its reference", async () => {
	const p = await open([], () => [201, { id: "r-1" }]);
	p.els["privacy-kind"].value = "copy";
	assert.match(await p.ask(), /Write a message/);
	p.els["privacy-message"].value = "My data, please";
	assert.match(await p.ask(), /Enter an email address/);
	assert.deepEqual(p.calls, []);
	p.els["privacy-email"].value = "user@example.org";
	assert.match(await p.ask(), /reference r-1/);
	assert.deepEqual(p.calls, [{ kind: "copy", message: "My data, please", reply_to: "user@example.org" }]);
});

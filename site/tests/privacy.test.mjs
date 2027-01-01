// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The privacy page's data (privacydata.js): the IDs this browser remembers, the IDs typed, and the erase and request
// calls against a stand-in for the API. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

import { STORE, KEEP, ERASE_MAX, rememberedIds, rememberId, forgetIds, parseIds, eraseData, sendRequest, PrivacyError } from "../static/js/privacydata.js";
import { API } from "../static/js/api.js";

const id = (n) => `00000000-0000-4000-8000-${String(n).padStart(12, "0")}`;

function memory() {
	const m = new Map();
	return { getItem: (k) => (m.has(k) ? m.get(k) : null), setItem: (k, v) => m.set(k, String(v)), removeItem: (k) => m.delete(k), m };
}

test("remembered newest first, at most KEEP, no repeats", () => {
	const s = memory();
	for (let i = 0; i < KEEP + 5; i++) rememberId({ id: id(i), kind: "use", task: "install", radio: "Radio A" }, s, new Date(2026, 0, 1, 0, i));
	rememberId({ id: id(3).toUpperCase(), kind: "report", task: "backup" }, s);
	const list = rememberedIds(s);
	assert.equal(list.length, KEEP);
	assert.deepEqual(list.slice(0, 2).map((x) => x.id), [id(3), id(KEEP + 4)]);
	assert.equal(list[0].kind, "report");
	assert.equal(list.filter((x) => x.id === id(3)).length, 1);
	assert.equal(list[1].radio, "Radio A");
	assert.match(list[1].date, /^2026-01-01T/);
});

test("an id that is no UUID (a practice report) is not kept", () => {
	const s = memory();
	rememberId({ id: "practice", kind: "report" }, s);
	rememberId({ id: undefined, kind: "use" }, s);
	assert.deepEqual(rememberedIds(s), []);
});

test("forgotten ids leave the list", () => {
	const s = memory();
	for (const n of [1, 2, 3]) rememberId({ id: id(n), kind: "use" }, s);
	forgetIds([id(2), id(9)], s);
	assert.deepEqual(rememberedIds(s).map((x) => x.id), [id(3), id(1)]);
});

test("storage that fails or holds junk is quiet", () => {
	const broken = { getItem() { throw new Error("denied"); }, setItem() { throw new Error("full"); } };
	assert.deepEqual(rememberedIds(broken), []);
	rememberId({ id: id(1), kind: "use" }, broken);
	forgetIds([id(1)], broken);
	const s = memory();
	s.setItem(STORE, "{not json");
	assert.deepEqual(rememberedIds(s), []);
	s.setItem(STORE, JSON.stringify([{ id: "x" }, null, { id: id(4), kind: "use" }]));
	assert.deepEqual(rememberedIds(s).map((x) => x.id), [id(4)]);
});

test("typed ids: lines, spaces, commas; bad entries listed", () => {
	assert.deepEqual(parseIds(`${id(1)}\n${id(2).toUpperCase()}, ${id(3)};${id(1)}  `), { ids: [id(1), id(2), id(3)], bad: [] });
	assert.deepEqual(parseIds(`${id(1)} abc 1234`), { ids: [id(1)], bad: ["abc", "1234"] });
	assert.deepEqual(parseIds(""), { ids: [], bad: [] });
});

// The API's stand-in: each call recorded, answered by reply(path, body)
function api(reply) {
	const calls = [];
	const fetchFn = async (url, init) => {
		const body = JSON.parse(init.body);
		calls.push({ url: String(url), method: init.method, body });
		const [status, j] = reply(String(url).slice(API.length), body);
		return { status, ok: status < 300, json: async () => j };
	};
	return { calls, fetchFn };
}

test("erase: ids in batches of ERASE_MAX, my_ip once, counts added", async () => {
	const a = api(() => [200, { uses: 2, reports: 1, addressed: 1 }]);
	const ids = Array.from({ length: ERASE_MAX + 3 }, (_, i) => id(i));
	const c = await eraseData({ api: API, ids, myIp: true, fetchFn: a.fetchFn });
	assert.deepEqual(c, { uses: 4, reports: 2, addressed: 2 });
	assert.equal(a.calls.length, 2);
	assert.equal(a.calls[0].url, `${API}privacy/erase`);
	assert.equal(a.calls[0].method, "POST");
	assert.deepEqual(a.calls[0].body, { ids: ids.slice(0, ERASE_MAX), my_ip: true });
	assert.deepEqual(a.calls[1].body, { ids: ids.slice(ERASE_MAX) });
});

test("erase by address alone", async () => {
	const a = api(() => [200, { uses: 0, reports: 0, addressed: 0 }]);
	await eraseData({ api: API, myIp: true, fetchFn: a.fetchFn });
	assert.deepEqual(a.calls.map((x) => x.body), [{ my_ip: true }]);
});

test("errors: 422 with its detail, 429, a server error, no network", async () => {
	const fail = async (reply) => {
		try {
			await eraseData({ api: API, ids: [id(1)], fetchFn: api(reply).fetchFn });
		} catch (e) {
			assert.ok(e instanceof PrivacyError);
			return e;
		}
		assert.fail("no error");
	};
	assert.deepEqual(({ ...await fail(() => [422, { detail: "not a UUID" }]) }), { why: "refused", detail: "not a UUID", status: 422 });
	assert.equal((await fail(() => [422, { detail: [{ msg: "field required" }] }])).detail, "field required");
	assert.equal((await fail(() => [429, {}])).why, "rate");
	assert.deepEqual(({ ...await fail(() => [500, null]) }), { why: "server", detail: "", status: 500 });
	const e = await eraseData({ api: API, ids: [id(1)], fetchFn: async () => { throw new TypeError("Failed to fetch"); } }).catch((x) => x);
	assert.equal(e.why, "network");
});

test("a later batch fails: the counts and the IDs of the earlier ones are on the error", async () => {
	const ids = Array.from({ length: ERASE_MAX + 3 }, (_, i) => id(i));
	const a = api((path, body) => (body.ids.length === ERASE_MAX ? [200, { uses: 50 }] : [429, {}]));
	const e = await eraseData({ api: API, ids, fetchFn: a.fetchFn }).catch((x) => x);
	assert.equal(e.why, "rate");
	assert.deepEqual(e.done, { uses: 50, reports: 0, addressed: 0 });
	assert.deepEqual(e.erased, ids.slice(0, ERASE_MAX));
});

test("a request: kind, message trimmed, reply_to; its id back", async () => {
	const a = api(() => [201, { id: "r-1" }]);
	assert.equal(await sendRequest({ api: API, kind: "copy", message: "  my data please \n", replyTo: " a@b.org ", fetchFn: a.fetchFn }), "r-1");
	assert.deepEqual(a.calls[0], { url: `${API}privacy/requests`, method: "POST", body: { kind: "copy", message: "my data please", reply_to: "a@b.org" } });
	await sendRequest({ api: API, kind: "nonsense", message: "x", fetchFn: a.fetchFn });
	assert.deepEqual(a.calls[1].body, { kind: "other", message: "x", reply_to: "" });
});

test("one API base: the flasher and report.js import it, nobody writes it out again", () => {
	const src = (p) => readFileSync(fileURLToPath(new URL(p, import.meta.url)), "utf8");
	assert.match(src("../static/js/flasher/app.js"), /import \{ API \} from "\.\.\/api\.js"/);
	assert.match(src("../static/js/privacy.js"), /import \{ API \} from "\.\/api\.js"/);
	for (const p of ["../static/js/flasher/app.js", "../static/js/privacy.js", "../static/js/report.js"]) assert.doesNotMatch(src(p), /api\.radiofoundry\.org/, p);
});

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Codeplug Editor's service worker (site/templates/sw.js) against a cache and a network made here, and the
// page's side that registers it (static/js/offline.js). Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import vm from "node:vm";

import { keepOffline } from "../static/js/offline.js";

const SOURCE = await readFile(new URL("../templates/sw.js", import.meta.url), "utf8");
// under a sub-path, as a preview or a mirror serves the site
const SITE = "https://site.example/sub/";
const BUILD = {
	version: "v2",
	fixed: ["static/js/editor/app.js?v=abc", "static/css/site.css?v=abc"],
	fresh: ["codeplug/", "es/codeplug/", "data/radios.json"],
};
const CACHE = "rfoundry-editor-v2";
const at = (rel) => SITE + rel;
const body = (text, init) => new Response(text, init);

// The worker, run as the browser would: its events come back as functions, its caches as maps of name -> url -> Response.
// net(url, init) answers a fetch; kept: what the caches hold at the start; delay: the worker's timer, in real ms.
function worker({ net = async () => { throw new TypeError("offline"); }, kept = {}, delay = 5 } = {}) {
	const stores = new Map(Object.entries(kept).map(([name, entries]) => [name, new Map(Object.entries(entries))]));
	const calls = [], on = {}, did = [];
	const caches = {
		async open(name) {
			if (!stores.has(name)) stores.set(name, new Map());
			const store = stores.get(name);
			// a real cache hands out a new response each time
			return { match: async (url) => store.get(url)?.clone(), put: async (url, response) => { store.set(url, response); } };
		},
		keys: async () => [...stores.keys()],
		delete: async (name) => stores.delete(name),
	};
	const fetch = (request, init = {}) => {
		const url = typeof request === "string" ? request : request.url;
		calls.push({ url, init });
		return new Promise((resolve, reject) => {
			init.signal?.addEventListener("abort", () => reject(new DOMException("aborted", "AbortError")));
			Promise.resolve().then(() => net(url, init)).then(resolve, reject);
		});
	};
	const self = {
		location: new URL("sw.js", SITE),
		addEventListener: (type, fn) => { on[type] = fn; },
		skipWaiting: async () => { did.push("skipWaiting"); },
		clients: { claim: async () => { did.push("claim"); } },
	};
	vm.runInNewContext(`const BUILD = ${JSON.stringify(BUILD)};\n${SOURCE}`, {
		self, caches, fetch, URL, Response, AbortController, clearTimeout, setTimeout: (fn) => setTimeout(fn, delay),
	});
	const lifecycle = (type) => new Promise((resolve, reject) => on[type]({ waitUntil: (p) => p.then(resolve, reject) }));
	// what the worker answers a request with: undefined when it leaves the request to the browser
	const answer = (url, method = "GET") => {
		let reply;
		on.fetch({ request: { url, method }, respondWith: (p) => { reply = p; } });
		return reply;
	};
	return { stores, calls, did, install: () => lifecycle("install"), activate: () => lifecycle("activate"), answer };
}

const full = () => ({ [CACHE]: Object.fromEntries([...BUILD.fixed, ...BUILD.fresh].map((rel) => [at(rel), body("kept " + rel)])) });

test("install keeps every listed file, past the browser's cache, then takes over", async () => {
	const w = worker({ net: async (url) => body("net " + url) });
	await w.install();
	assert.deepEqual([...w.stores.get(CACHE).keys()].sort(), [...BUILD.fixed, ...BUILD.fresh].map(at).sort());
	assert.ok(w.calls.every((c) => c.init.cache === "no-cache"));
	assert.equal(await w.stores.get(CACHE).get(at("codeplug/")).text(), "net " + at("codeplug/"));
	assert.deepEqual(w.did, ["skipWaiting"]);
});

test("install fails whole when one file does: an incomplete copy never takes over", async () => {
	for (const net of [
		async (url) => (url.endsWith("site.css?v=abc") ? body("gone", { status: 404 }) : body("ok")),
		async (url) => { if (url.endsWith("radios.json")) throw new TypeError("offline"); return body("ok"); },
	]) {
		const w = worker({ net });
		await assert.rejects(w.install());
		assert.deepEqual(w.did, []);
	}
});

test("a file that came through a redirect is kept as a plain response", async () => {
	const redirected = body("page");
	Object.defineProperty(redirected, "redirected", { value: true });
	const w = worker({ net: async (url) => (url === at("codeplug/") ? redirected : body("ok")) });
	await w.install();
	const kept = w.stores.get(CACHE).get(at("codeplug/"));
	assert.equal(kept.redirected, false);
	assert.equal(await kept.text(), "page");
});

test("activate drops the earlier builds' caches and no one else's", async () => {
	const w = worker({ kept: { "rfoundry-editor-v1": {}, [CACHE]: {}, "another-app": {} } });
	await w.activate();
	assert.deepEqual([...w.stores.keys()].sort(), ["another-app", CACHE]);
	assert.deepEqual(w.did, ["claim"]);
});

test("a request that isn't the editor's is left to the browser", () => {
	const w = worker({ kept: full() });
	for (const url of ["index.html", "flash/", "docs/user/04-programming.html", "static/js/flasher/app.js?v=abc",
		"static/js/editor/app.js?v=older", "static/js/editor/app.js", "data/features.json"]) {
		assert.equal(w.answer(at(url)), undefined, url);
	}
	assert.equal(w.answer("https://radioid.example/api"), undefined);
	assert.equal(w.answer(at("codeplug/"), "POST"), undefined);
	assert.deepEqual(w.calls, []);
});

test("a stamped file comes from the kept copy, with no request", async () => {
	const w = worker({ kept: full(), net: async () => body("net") });
	assert.equal(await (await w.answer(at("static/js/editor/app.js?v=abc"))).text(), "kept static/js/editor/app.js?v=abc");
	assert.deepEqual(w.calls, []);
});

test("a page and a data file come from the network when it answers", async () => {
	const w = worker({ kept: full(), net: async (url) => body("net " + url) });
	assert.equal(await (await w.answer(at("codeplug/"))).text(), "net " + at("codeplug/"));
	assert.equal(await (await w.answer(at("data/radios.json"))).text(), "net " + at("data/radios.json"));
	// a missing page is the host's answer, and so is a redirect the browser follows itself (status 0)
	const gone = worker({ kept: full(), net: async () => body("no", { status: 404 }) });
	assert.equal((await gone.answer(at("codeplug/"))).status, 404);
	const moved = worker({ kept: full(), net: async () => ({ status: 0, type: "opaqueredirect" }) });
	assert.equal((await moved.answer(at("codeplug/index.html"))).type, "opaqueredirect");
});

test("with no network the kept page answers, under each of its names", async () => {
	const w = worker({ kept: full() });
	for (const url of ["codeplug/", "codeplug/index.html", "codeplug/?from=menu", "codeplug/index.html#sim"]) {
		assert.equal(await (await w.answer(at(url))).text(), "kept codeplug/", url);
	}
	assert.equal(await (await w.answer(at("es/codeplug/index.html"))).text(), "kept es/codeplug/");
	assert.equal(await (await w.answer(at("data/radios.json"))).text(), "kept data/radios.json");
});

test("a slow network or a failing host gets the kept copy", async () => {
	const slow = worker({ kept: full(), net: () => new Promise(() => {}), delay: 5 });
	assert.equal(await (await slow.answer(at("codeplug/"))).text(), "kept codeplug/");
	assert.ok(slow.calls[0].init.signal.aborted);
	const failing = worker({ kept: full(), net: async () => body("bad gateway", { status: 502 }) });
	assert.equal(await (await failing.answer(at("codeplug/"))).text(), "kept codeplug/");
});

test("a fast answer is not cut short by the timer", async () => {
	const w = worker({ kept: full(), net: async () => body("net"), delay: 20 });
	const reply = await w.answer(at("codeplug/"));
	await new Promise((r) => setTimeout(r, 40));
	assert.equal(await reply.text(), "net");
	assert.equal(w.calls[0].init.signal.aborted, false);
});

test("with the cache gone the worker gets out of the way", async () => {
	const w = worker({ net: async (url) => body("net " + url) });
	assert.equal(await (await w.answer(at("static/js/editor/app.js?v=abc"))).text(), "net " + at("static/js/editor/app.js?v=abc"));
	assert.equal(await (await w.answer(at("codeplug/"))).text(), "net " + at("codeplug/"));
});

test("the page registers the worker at the site's root", async () => {
	const asked = [];
	const registration = { scope: SITE };
	assert.equal(await keepOffline("../", { register: async (url) => { asked.push(url); return registration; } }), registration);
	assert.deepEqual(asked, ["../sw.js"]);
});

test("a browser without service workers, or one that refuses, leaves the editor as it was", async () => {
	const debug = console.debug;
	console.debug = () => {};
	try {
		assert.equal(await keepOffline("../", undefined), null);
		assert.equal(await keepOffline("../", { register: async () => { throw new Error("SecurityError"); } }), null);
	} finally {
		console.debug = debug;
	}
});

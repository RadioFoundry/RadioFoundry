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

// what a host answers: a data file as JSON, the rest as HTML
const served = async (url) => body("net " + url, { headers: { "content-type": url.endsWith(".json") ? "application/json" : "text/html" } });

test("a page and a data file come from the network when it answers", async () => {
	const w = worker({ kept: full(), net: served });
	assert.equal(await (await w.answer(at("codeplug/"))).text(), "net " + at("codeplug/"));
	assert.equal(await (await w.answer(at("data/radios.json"))).text(), "net " + at("data/radios.json"));
	// a missing page is the host's answer
	const gone = worker({ kept: full(), net: async () => body("no", { status: 404 }) });
	assert.equal((await gone.answer(at("codeplug/"))).status, 404);
});

test("a captive portal's redirect for a page gets the kept copy", async () => {
	// a page load doesn't follow a redirect: the worker sees it as status 0
	const w = worker({ kept: full(), net: async () => ({ status: 0, type: "opaqueredirect", redirected: false }) });
	assert.equal(await (await w.answer(at("codeplug/"))).text(), "kept codeplug/");
	assert.equal(await (await w.answer(at("codeplug/index.html"))).text(), "kept codeplug/");
});

test("a captive portal's login page in place of a file gets the kept copy", async () => {
	// a data file's request follows the redirect and gets the portal's page
	const login = () => {
		const r = body("<html>Accept the terms</html>", { headers: { "content-type": "text/html" } });
		Object.defineProperty(r, "redirected", { value: true });
		return r;
	};
	const followed = worker({ kept: full(), net: async () => login() });
	assert.equal(await (await followed.answer(at("data/radios.json"))).text(), "kept data/radios.json");
	assert.equal(await (await followed.answer(at("codeplug/"))).text(), "kept codeplug/");
	// a portal that answers in place, with no redirect at all
	const inPlace = worker({ kept: full(), net: async () => body("<html>Accept the terms</html>", { headers: { "content-type": "text/html" } }) });
	assert.equal(await (await inPlace.answer(at("data/radios.json"))).text(), "kept data/radios.json");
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

// The page's side of a browser: a service worker container, a window and its document, each with events to fire by hand
function page({ controller = null, refuse = false, standalone = false } = {}) {
	const events = (target) => {
		const on = {};
		target.addEventListener = (type, fn) => { (on[type] ||= []).push(fn); };
		target.fire = (type, event = {}) => { for (const fn of on[type] || []) fn(event); };
		return target;
	};
	const asked = [], timers = [];
	const reg = { scope: SITE, updates: 0, offline: false };
	reg.update = async () => { reg.updates++; if (reg.offline) throw new TypeError("offline"); return reg; };
	const workers = events({ controller, register: async (url) => { asked.push(url); if (refuse) throw new Error("SecurityError"); return reg; } });
	const document = events({ visibilityState: "visible" });
	const win = events({ document, setInterval: (fn, ms) => timers.push({ fn, ms }), matchMedia: (q) => ({ matches: standalone && q === "(display-mode: standalone)" }) });
	return { workers, win, reg, asked, timers };
}

const quiet = async (fn) => {
	const debug = console.debug;
	console.debug = () => {};
	try {
		return await fn();
	} finally {
		console.debug = debug;
	}
};

test("the page registers the worker at the site's root", async () => {
	const p = page();
	assert.equal(await keepOffline("../", { workers: p.workers, win: p.win }), p.reg);
	assert.deepEqual(p.asked, ["../sw.js"]);
});

test("a browser without service workers, or one that refuses, leaves the editor as it was", async () => {
	await quiet(async () => {
		assert.equal(await keepOffline("../", { workers: null, win: page().win }), null);
		const p = page({ refuse: true });
		assert.equal(await keepOffline("../", { workers: p.workers, win: p.win }), null);
		assert.deepEqual(p.timers, []);
	});
});

test("an open page looks for a newer build when it's shown, back online, and hourly", async () => {
	const p = page();
	await keepOffline("../", { workers: p.workers, win: p.win });
	assert.equal(p.reg.updates, 0);
	p.win.document.fire("visibilitychange");
	p.win.fire("online");
	assert.deepEqual(p.timers.map((x) => x.ms), [60 * 60 * 1000]);
	p.timers[0].fn();
	assert.equal(p.reg.updates, 3);
	// hidden: nothing to look for until it's shown again
	p.win.document.visibilityState = "hidden";
	p.win.document.fire("visibilitychange");
	assert.equal(p.reg.updates, 3);
	// with no network the check fails quietly
	p.reg.offline = true;
	p.win.fire("online");
	await new Promise((r) => setImmediate(r));
	assert.equal(p.reg.updates, 4);
});

test("a newer build taking over says so, and a page's first worker doesn't", async () => {
	const updated = [];
	const first = page();
	await keepOffline("../", { workers: first.workers, win: first.win, onUpdate: () => updated.push("first") });
	first.workers.fire("controllerchange");
	assert.deepEqual(updated, []);
	// the same page, open when the next build comes
	first.workers.fire("controllerchange");
	assert.deepEqual(updated, ["first"]);
	const later = page({ controller: {} });
	await keepOffline("../", { workers: later.workers, win: later.win, onUpdate: () => updated.push("later") });
	later.workers.fire("controllerchange");
	assert.deepEqual(updated, ["first", "later"]);
});

test("the install button comes with the browser's offer and goes once used or installed", async () => {
	const p = page();
	const offers = [];
	await keepOffline("../", { workers: p.workers, win: p.win, onInstall: (fn) => offers.push(fn) });
	assert.deepEqual(offers, []);
	let stopped = false, prompted = 0;
	p.win.fire("beforeinstallprompt", { preventDefault: () => { stopped = true; }, prompt: async () => { prompted++; return { outcome: "dismissed" }; } });
	assert.ok(stopped);
	assert.equal(typeof offers[0], "function");
	await offers[0]();
	assert.equal(prompted, 1);
	assert.equal(offers[1], null);
	p.win.fire("beforeinstallprompt", { preventDefault() {}, prompt: async () => {} });
	assert.equal(typeof offers[2], "function");
	p.win.fire("appinstalled");
	assert.equal(offers[3], null);
});

test("the installed app, or a browser with no service workers, still gets what it can", async () => {
	const app = page({ standalone: true });
	const offers = [];
	await keepOffline("../", { workers: app.workers, win: app.win, onInstall: (fn) => offers.push(fn) });
	app.win.fire("beforeinstallprompt", { preventDefault() {}, prompt: async () => {} });
	assert.deepEqual(offers, []);
	assert.equal(app.timers.length, 1);
	const bare = page();
	await quiet(() => keepOffline("../", { workers: null, win: bare.win, onInstall: (fn) => offers.push(fn) }));
	bare.win.fire("beforeinstallprompt", { preventDefault() {}, prompt: async () => {} });
	assert.equal(offers.length, 1);
});

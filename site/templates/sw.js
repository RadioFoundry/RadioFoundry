// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Codeplug Editor's service worker (docs/dev/website.md, Offline editor). The site build writes this text to
// sw.js at the site's root behind one line: BUILD = { version, fixed, fresh }, the editor's files as
// site/rfoundrysite/offline.py lists them. The editor page registers it (static/js/offline.js).
//
// It keeps one build's files, whole: all of them are fetched when the worker installs, and nothing is added later,
// so the cache never holds files of two builds. A request for anything not in the list is left to the browser.
//   fixed   URLs stamped with the build (?v=...): one URL, one content, so the kept copy is always right
//   fresh   the pages and data files: the network first, the kept copy when it fails or takes too long

const CACHE_PREFIX = "rfoundry-editor-";
const CACHE = CACHE_PREFIX + BUILD.version;
// how long a page or data file may take before the kept copy is shown instead
const TIMEOUT_MS = 4000;

// the list is relative to the site's root, which is where this file is: the site also runs under a sub-path
const absolute = (rel) => new URL(rel, self.location).href;
const FIXED = new Set(BUILD.fixed.map(absolute));
const FRESH = new Set(BUILD.fresh.map(absolute));

// The URL a request is listed under, or null when it isn't the editor's. A page is listed as its directory and
// matches with any query, and as .../index.html too.
function listed(request) {
	if (request.method !== "GET") return null;
	const url = new URL(request.url);
	url.hash = "";
	if (FIXED.has(url.href)) return url.href;
	url.search = "";
	if (url.pathname.endsWith("/index.html")) url.pathname = url.pathname.slice(0, -"index.html".length);
	return FRESH.has(url.href) ? url.href : null;
}

async function install() {
	const cache = await caches.open(CACHE);
	await Promise.all([...FIXED, ...FRESH].map(async (url) => {
		// past the browser's own cache, which may hold an earlier build's page
		const got = await fetch(url, { cache: "no-cache" });
		if (!got.ok) throw new Error(`${url}: ${got.status}`);
		// a response that followed a redirect can't answer a page load: keep a plain copy of it
		await cache.put(url, got.redirected ? new Response(await got.blob(), { status: got.status, statusText: got.statusText, headers: got.headers }) : got);
	}));
	// take over from an earlier build's worker now. A page open on that build has loaded its scripts already, and
	// the next load, online or not, gets this build whole
	await self.skipWaiting();
}

async function activate() {
	for (const name of await caches.keys()) {
		if (name.startsWith(CACHE_PREFIX) && name !== CACHE) await caches.delete(name);
	}
	await self.clients.claim();
}

function fromNetwork(request) {
	const stop = new AbortController();
	const timer = setTimeout(() => stop.abort(), TIMEOUT_MS);
	return fetch(request, { signal: stop.signal }).finally(() => clearTimeout(timer));
}

async function respond(request, url) {
	const kept = await (await caches.open(CACHE)).match(url);
	// the browser dropped the cache (storage pressure, the user cleared it): as if there were no worker
	if (!kept) return fetch(request);
	if (FIXED.has(url)) return kept;
	try {
		const got = await fromNetwork(request);
		// the host's own error page, or a captive portal's redirect or login page, is no better than no answer. The host
		// redirects none of the listed files but .../index.html, where the kept page is as good an answer
		const portal = got.type === "opaqueredirect" || got.redirected ||
			(url.endsWith(".json") && !/json/i.test(got.headers.get("content-type") || ""));
		return got.status >= 500 || portal ? kept : got;
	} catch (e) {
		return kept;
	}
}

self.addEventListener("install", (event) => event.waitUntil(install()));
self.addEventListener("activate", (event) => event.waitUntil(activate()));
self.addEventListener("fetch", (event) => {
	const url = listed(event.request);
	if (url) event.respondWith(respond(event.request, url));
});

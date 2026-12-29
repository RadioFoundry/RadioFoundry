// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The docs search (search.js): its order and dialog against a stand-in for Pagefind and the DOM, then real queries
// against the index of a built site (RFOUNDRY_SITE_BUILD, which tools/ci.sh sets; build/site when it is there).

import { test } from "node:test";
import assert from "node:assert/strict";
import { existsSync, readFileSync } from "node:fs";
import { readFile } from "node:fs/promises";
import { join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const strings = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");

class El {
	constructor(tag = "div") {
		Object.assign(this, { tag, children: [], listeners: {}, className: "", hidden: false, value: "", href: "", text: "", open: false });
	}
	append(...c) { this.children.push(...c); }
	replaceChildren(...c) { this.children = c; }
	addEventListener(ev, f) { this.listeners[ev] = f; }
	set textContent(v) { this.text = v; this.children = []; }
	get textContent() { return this.text + this.children.map((c) => c.textContent ?? c).join(""); }
	all() { return this.children.flatMap((c) => (c instanceof El ? [c, ...c.all()] : [])); }
	querySelectorAll(sel) { return this.all().filter((e) => (sel[0] === "." ? e.className.split(" ").includes(sel.slice(1)) : e.tag === sel)); }
	querySelector(sel) { return this.querySelectorAll(sel)[0] ?? null; }
	closest(sel) { return this.tag === sel ? this : null; }
	focus() { document.activeElement = this; }
	select() { this.focus(); }
	click() { this.clicked = true; }
	showModal() { this.open = true; }
	close() { this.open = false; }
}
globalThis.document = {
	createElement: (tag) => new El(tag),
	getElementById: (id) => (id === "i18n" ? { textContent: strings } : null),
	querySelector: () => null,
	documentElement: { lang: "en" },
};
const { createSearch, excerptParts, initSearch } = await import("../static/js/search.js");

// a result of Pagefind's; sections: [title, matches]
const hit = (id, ...sections) => ({ id, data: async () => ({ url: `/${id}`, meta: { title: id }, excerpt: "page",
	sub_results: sections.map(([title, n]) => ({ title, url: `/${id}#${title}`, excerpt: `<mark>${title}</mark>`, locations: Array(n).fill(0) })) }) });
// as Pagefind does, a page's record is one object, rewritten by each search's data()
const finder = (answers, records = {}) => ({ search: async (q) => ({ results: (answers[q] ?? []).map((r) => ({ id: r.id,
	data: async () => Object.assign(records[r.id] ??= {}, await r.data()) })) }) });
const loaded = async (rows) => Promise.all(rows.map((r) => r()));

test("pages with the words as typed come first, in Pagefind's order", async () => {
	const search = createSearch(finder({ ars: [hit("areas", ["Area", 9]), hit("messages", ["Reading", 9], ["Registration", 1]), hit("glossary", ["Terms", 1])],
		'"ars"': [hit("glossary", ["Terms", 1]), hit("messages", ["Registration", 1])] }));
	const rows = await loaded(await search(" ars "));
	assert.deepEqual(rows.map((r) => r.url), ["/messages#Registration", "/glossary#Terms", "/areas#Area"]);
});

test("a section whose heading has the query wins, else the one with the most matches", async () => {
	const search = createSearch(finder({ scan: [hit("a", ["Other", 9], ["Scanning lists", 1]), hit("b", ["One", 1], ["Two", 2])],
		扫描: [hit("c", ["其他", 9], ["编辑扫描列表", 1])] }));
	assert.deepEqual((await loaded(await search("scan"))).map((r) => r.section), ["Scanning lists", "Two"]);
	assert.deepEqual((await loaded(await search("扫描"))).map((r) => r.section), ["编辑扫描列表"]);
});

test("quotes typed by the user are searched once, as typed", async () => {
	const asked = [];
	await createSearch({ search: async (q) => (asked.push(q), { results: [] }) })('"scan list"');
	assert.deepEqual(asked, ['"scan list"']);
});

test("an excerpt is text with its matches marked, never markup", () => {
	assert.deepEqual(excerptParts("use &lt;b&gt; &amp;lt; <mark>ARS</mark> now"),
		[{ text: "use <b> &lt; ", hit: false }, { text: "ARS", hit: true }, { text: " now", hit: false }]);
});

function dialogPage(load) {
	const open = new El("button"), dialog = new El("dialog"), parts = {};
	open.disabled = true;
	for (const [name, tag] of [["input", "input"], ["status", "p"], ["results", "ol"], ["more", "button"], ["close", "button"]]) {
		parts[name] = new El(tag);
		parts[name].className = `search-${name}`;
	}
	parts.form = new El("form");
	dialog.append(...Object.values(parts));
	initSearch(open, dialog, load);
	const submit = () => parts.form.listeners.submit({ preventDefault() {} });
	return { open, dialog, ...parts, submit, type: (text) => { parts.input.value = text; return submit(); } };
}
const key = (p, k) => p.dialog.listeners.keydown({ key: k, preventDefault() {} });

test("nothing loads until the dialog opens; an empty query shows the hint", async () => {
	let loads = 0;
	const p = dialogPage(async () => (loads++, finder({})));
	assert.equal(p.open.disabled, false);
	assert.equal(loads, 0);
	p.open.listeners.click();
	assert.equal(loads, 1);
	assert.ok(p.dialog.open);
	await p.type("nothing");
	assert.equal(p.status.textContent, "No pages found for “nothing”. Try a different word.");
	await p.type("   ");
	assert.match(p.status.textContent, /^Type a word/);
});

test("ten results at a time, the arrow keys and Enter", async () => {
	const many = Array.from({ length: 12 }, (_, i) => hit(`p${i}`, ["S", 1]));
	const p = dialogPage(async () => finder({ x: many }));
	p.open.listeners.click();
	await p.type("x");
	assert.equal(p.status.textContent, "12 pages found");
	assert.equal(p.results.children.length, 10);
	assert.ok(p.results.querySelector("a").clicked);	// Enter opened the first
	p.input.focus();
	key(p, "ArrowDown");
	assert.equal(document.activeElement, p.results.querySelector("a"));
	key(p, "ArrowUp");
	assert.equal(document.activeElement, p.input);
	await p.more.listeners.click();
	assert.equal(p.results.children.length, 12);
	assert.ok(p.more.hidden);
	assert.equal(document.activeElement, p.results.querySelectorAll("a")[10]);
	p.results.listeners.click({ target: p.results.querySelector("a") });
	assert.equal(p.dialog.open, false);
	p.open.listeners.click();
	key(p, "Escape");
	assert.equal(p.dialog.open, false);
});

test("a late answer to an older query is dropped", async () => {
	let release;
	const slow = new Promise((r) => { release = r; });
	const p = dialogPage(async () => ({ search: async (q) => {
		if (q.includes("old")) await slow;
		return { results: [hit(q.includes("old") ? "old" : "new", ["S", 1])] };
	} }));
	p.open.listeners.click();
	const first = p.type("old");
	await p.type("new");
	release();
	await first;
	assert.deepEqual(p.results.querySelectorAll("a").map((a) => a.href), ["/new#S"]);
});

test("a search that can't load says so, and the next query tries again", async () => {
	let up = false;
	const p = dialogPage(async () => { if (!up) throw new TypeError("offline"); return finder({ x: [hit("a", ["S", 1])] }); });
	p.open.listeners.click();
	await p.type("x");
	assert.match(p.status.textContent, /^The search could not load/);
	up = true;
	await p.type("x");
	assert.equal(p.status.textContent, "1 page found");
});

// ---- the index of a built site
const SITE = resolve(process.env.RFOUNDRY_SITE_BUILD || "build/site");
const have = process.env.RFOUNDRY_SITE_BUILD || existsSync(join(SITE, "pagefind", "pagefind.js"));
const real = { skip: have ? false : "no built site: python3 site/build.py, or set RFOUNDRY_SITE_BUILD" };

// Pagefind keeps the page's language from its first load: one copy of the module per language
async function siteSearch(lang) {
	document.documentElement.lang = lang;
	document.querySelector = (sel) => (sel === "html" ? { getAttribute: () => lang } : null);
	globalThis.window ??= globalThis;
	globalThis.location ??= new URL("http://site/");
	globalThis.fetch = async (url) => new Response(await readFile(join(SITE, new URL(url, "http://site/").pathname)));
	const pagefind = await import(`${pathToFileURL(join(SITE, "pagefind", "pagefind.js"))}?${lang}`);
	await pagefind.options({ basePath: "/pagefind/", baseUrl: "/", noWorker: true });
	await pagefind.init();
	const search = createSearch(pagefind);
	return async (query) => (await loaded(await search(query))).map((r) => r.url);
}

test("real queries on the built site", real, async (s) => {
	const en = await siteSearch("en");
	await s.test("ARS (#2354): its own section first, the other places near the top", async () => {
		const urls = (await en("ARS")).slice(0, 10);
		assert.equal(urls[0], "/docs/user/10-messages-and-signaling.html#registration-ars-and-location-lrrp");
		assert.ok(urls.includes("/docs/user/22-glossary.html#vendor-terms"), urls.join("\n"));
		assert.ok(urls.includes("/docs/user/06-home-screen.html#transmitting"), urls.join("\n"));
	});
	for (const [query, chapter] of [["emergency", "11-emergency"], ["scan list", "12-scan"], ["batter", "16-battery-and-power"], ["hotspot", "14-hotspot"]]) {
		await s.test(`${query}: ${chapter} first`, async () => {
			assert.ok((await en(query))[0]?.startsWith(`/docs/user/${chapter}.html`), (await en(query)).slice(0, 3).join("\n"));
		});
	}
	await s.test("no match", async () => assert.deepEqual(await en("zzqqxx"), []));
	await s.test("each language finds its own pages, Chinese without spaces too", async () => {
		const zh = await (await siteSearch("zh"))("扫描列表");
		assert.ok(zh[0]?.startsWith("/zh/docs/user/12-scan.html"), zh.join("\n"));
		assert.ok(zh.every((u) => u.startsWith("/zh/")));
		const es = await (await siteSearch("es"))("ARS");
		assert.ok(es.length && es.every((u) => u.startsWith("/es/")));
	});
});

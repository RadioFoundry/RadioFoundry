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
	contains(e) { return this === e || this.all().includes(e); }
	closest(sel) { return this.tag === sel ? this : null; }
	focus() { document.activeElement = this; }
	select() { this.focus(); }
	click() { this.clicked = true; }
	showModal() { this.open = true; }
	close() { this.open = false; }
}
globalThis.document = {
	createElement: (tag) => new El(tag),
	getElementById: (id) => (id === "search-i18n" ? { textContent: strings } : null),
	querySelector: () => null,
	documentElement: { lang: "en" },
};
const { createSearch, excerptParts, initSearch } = await import("../static/js/search.js");

// a result of Pagefind's; sections: [title, matches]
const hit = (id, ...sections) => ({ id, data: async () => ({ url: `/${id}`, meta: { title: id }, excerpt: "page",
	sub_results: sections.map(([title, n]) => ({ title, url: `/${id}#${title}`, excerpt: `<mark>${title}</mark>`, locations: Array(n).fill(0) })) }) });
// as Pagefind does, a page's record is one object, rewritten by each search's data(). A result's found is the word it
// matched, users the pages for users (search.py), score by place unless it has one
const finder = (answers, records = {}) => ({ search: async (q, { filters } = {}) => ({ results: (answers[q] ?? [])
	.map((r, i) => ({ id: r.id, score: r.score ?? 1 - i / 1000, users: r.users,
		data: async () => Object.assign(records[r.id] ??= {}, { content: `The ${r.found ?? q}`, locations: [1] }, await r.data()) }))
	.filter((r) => !filters || r.users) }) });
// every row of a query
async function all(search, query) {
	const next = await search(query), rows = [];
	for (let got = { more: true }; got.more;) rows.push(...(got = await next()).rows);
	return rows;
}

test("pages with the words as typed come first, in Pagefind's order", async () => {
	const search = createSearch(finder({ ars: [hit("areas", ["Area", 9]), hit("messages", ["Reading", 9], ["Registration", 1]), hit("glossary", ["Terms", 1])],
		'"ars"': [hit("glossary", ["Terms", 1]), hit("messages", ["Registration", 1])] }));
	const rows = await all(search, " ars ");
	assert.deepEqual(rows.map((r) => r.url), ["/messages#Registration", "/glossary#Terms", "/areas#Area"]);
});

test("a page for users counts double, and one with the query in a heading comes before the others it loads with", async () => {
	const search = createSearch(finder({ scan: [{ ...hit("spec", ["Registers", 1]), score: 9 }, { ...hit("weak", ["Other", 1]), score: 2, users: true },
		{ ...hit("manual", ["Other", 1]), score: 5, users: true }, { ...hit("deep", ["Scan lists", 1]), score: 1 }] }));
	assert.deepEqual((await all(search, "scan")).map((r) => r.page), ["deep", "manual", "spec", "weak"]);
});

test("pages load as they are asked for, and a query without a fitting page stops after ten", async () => {
	let loads = 0;
	const pages = (found) => Array.from({ length: 100 }, (_, i) => ({ id: `p${i}`, found,
		data: async () => (loads++, hit(`p${i}`, ["S", 1]).data()) }));
	const search = createSearch(finder({ radio: pages("radio"), bananas: pages("B.") }));
	const next = await search("radio");
	assert.equal(loads, 0);
	assert.equal((await next()).rows.length, 10);
	assert.equal(loads, 20);	// ten to show, and the next ten to know that there are more
	loads = 0;
	assert.deepEqual(await all(search, "bananas"), []);
	assert.equal(loads, 10);
});

test("a page found only by a much shorter word, as Pagefind does for a word it doesn't have, is left out", async () => {
	const page = (id, found) => ({ ...hit(id, ["S", 1]), found });
	const search = createSearch(finder({ bananas: [page("a", "B.")], pineapple: [page("a", "pin")], scanning: [page("a", "scan")], ars: [page("a", "are"), page("b", "(ARS),")], batería: [page("a", "battery")],
		batteries: [page("a", "battery")], "tx x": [page("a", "TX")] }));
	const urls = async (q) => (await all(search, q)).map((r) => r.url);
	assert.deepEqual(await urls("bananas"), []);
	assert.deepEqual(await urls("pineapple"), []);
	assert.deepEqual(await urls("scanning"), ["/a#S"]);
	assert.deepEqual(await urls("ars"), ["/b#S"]);
	assert.deepEqual(await urls("batería"), ["/a#S"]);
	assert.deepEqual(await urls("batteries"), ["/a#S"]);
	assert.deepEqual(await urls("tx x"), []);
});

test("a section whose heading has the query wins, else the one with the most matches", async () => {
	const search = createSearch(finder({ scan: [hit("a", ["Other", 9], ["Scanning lists", 1]), hit("b", ["One", 1], ["Two", 2])],
		扫描: [hit("c", ["其他", 9], ["编辑扫描列表", 1])] }));
	assert.deepEqual((await all(search, "scan")).map((r) => r.section), ["Scanning lists", "Two"]);
	assert.deepEqual((await all(search, "扫描")).map((r) => r.section), ["编辑扫描列表"]);
});

test("quotes typed by the user are searched as typed, not quoted again", async () => {
	for (const typed of ['"scan list"', "“scan list”"]) {
		const asked = new Set();
		await createSearch({ search: async (q) => (asked.add(q), { results: [] }) })(typed);
		assert.deepEqual([...asked], ['"scan list"']);
	}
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
	assert.equal(p.status.textContent, "Showing the best 10 pages");
	assert.equal(p.results.children.length, 10);
	assert.ok(p.results.querySelector("a").clicked);	// Enter opened the first
	p.input.focus();
	key(p, "ArrowDown");
	assert.equal(document.activeElement, p.results.querySelector("a"));
	key(p, "ArrowUp");
	assert.equal(document.activeElement, p.input);
	await p.more.listeners.click();
	assert.equal(p.results.children.length, 12);
	assert.equal(p.status.textContent, "12 pages found");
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

// a search whose results' data() waits for release()
function held(ids) {
	let release;
	const gate = new Promise((r) => { release = r; });
	return { release, rows: ids.map((id) => ({ ...hit(id, ["S", 1]), data: async () => (await gate, hit(id, ["S", 1]).data()) })) };
}
const ids = (n, name = "p") => Array.from({ length: n }, (_, i) => `${name}${i}`);
const hrefs = (p) => p.results.querySelectorAll("a").map((a) => a.href);

test("Show more, clicked twice or during a new query, never repeats or mixes results", async () => {
	const second = held(ids(25).slice(20));	// the first ten load with the ten after them
	const fresh = held(["new"]);
	const p = dialogPage(async () => finder({ '"x"': [...ids(20).map((id) => hit(id, ["S", 1])), ...second.rows], y: fresh.rows }));
	p.open.listeners.click();
	await p.type("x");
	const clicks = [p.more.listeners.click(), p.more.listeners.click()];
	second.release();
	await Promise.all(clicks);
	assert.equal(new Set(hrefs(p)).size, 20);
	assert.equal(hrefs(p).length, 20);
	await p.type("");
	await p.type("x");
	const typed = p.type("y");
	await p.more.listeners.click();
	fresh.release();
	await typed;
	assert.deepEqual(hrefs(p), ["/new#S"]);
	assert.ok(p.more.hidden);
});

test("Enter, then closed before the answer: stays on the page", async () => {
	const slow = held(["a"]);
	const p = dialogPage(async () => finder({ x: slow.rows }));
	p.open.listeners.click();
	const typed = p.type("x");
	p.close.listeners.click();
	slow.release();
	await typed;
	assert.equal(p.results.querySelector("a").clicked, undefined);
});

test("text changed before the answer: the old one is neither shown nor opened", async () => {
	const slow = held(["old"]);
	const p = dialogPage(async () => finder({ old: slow.rows, new: [hit("new", ["S", 1])] }));
	p.open.listeners.click();
	const entered = p.type("old");
	p.input.value = "new";
	p.input.listeners.input();
	slow.release();
	await entered;
	assert.deepEqual(hrefs(p), []);
	await new Promise((r) => setTimeout(r, 300));	// longer than the wait for more typing
	assert.deepEqual(hrefs(p), ["/new#S"]);
	assert.equal(p.results.querySelector("a").clicked, undefined);
});

test("an earlier Enter doesn't open a later query's result", async () => {
	const slow = held(["old"]);
	const p = dialogPage(async () => finder({ old: slow.rows, new: [hit("new", ["S", 1])] }));
	p.open.listeners.click();
	const entered = p.type("old");
	p.input.value = "new";
	p.input.listeners.input();
	await new Promise((r) => setTimeout(r, 300));
	assert.deepEqual(hrefs(p), ["/new#S"]);
	slow.release();
	await entered;
	assert.equal(p.results.querySelector("a").clicked, undefined);
});

test("focus on a result that a new query replaces moves to the field", async () => {
	const p = dialogPage(async () => finder({ x: [hit("a", ["S", 1])], y: [hit("b", ["S", 1])] }));
	p.open.listeners.click();
	await p.type("x");
	p.results.querySelector("a").focus();
	await p.type("y");
	assert.equal(document.activeElement, p.input);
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
	return async (query) => (await all(search, query)).map((r) => r.url);
}

test("real queries on the built site", real, async (s) => {
	const en = await siteSearch("en");
	await s.test("ARS (#2354): its own section first, the other places found too", async () => {
		const urls = await en("ARS");
		assert.equal(urls[0], "/docs/user/10-messages-and-signaling.html#registration-ars-and-location-lrrp");
		assert.ok(urls.includes("/docs/user/22-glossary.html#vendor-terms"), urls.join("\n"));
		assert.ok(urls.slice(0, 10).includes("/docs/user/06-home-screen.html#transmitting"), urls.join("\n"));
	});
	for (const [query, chapter] of [["emergency", "11-emergency"], ["scan list", "12-scan"], ["batter", "16-battery-and-power"], ["hotspot", "14-hotspot"]]) {
		await s.test(`${query}: ${chapter} first`, async () => {
			assert.ok((await en(query))[0]?.startsWith(`/docs/user/${chapter}.html`), (await en(query)).slice(0, 3).join("\n"));
		});
	}
	await s.test("the editor's own page for its name, a technical page for a technical word", async () => {
		assert.equal((await en("codeplug editor"))[0], "/codeplug/index.html");
		assert.ok((await en("HRC6000")).some((u) => u.startsWith("/docs/spec/modem-hrc6000.html")));
	});
	for (const query of ["zzqqxx", "umbrella", "bicycle"]) {
		await s.test(`${query}: no match`, async () => assert.deepEqual(await en(query), []));
	}
	await s.test("each language finds its own pages, Chinese without spaces too", async () => {
		const zh = await (await siteSearch("zh"))("扫描列表");
		assert.ok(zh[0]?.startsWith("/zh/docs/user/12-scan.html"), zh.join("\n"));
		assert.ok(zh.every((u) => u.startsWith("/zh/")));
		const es = await (await siteSearch("es"))("ARS");
		assert.ok(es.length && es.every((u) => u.startsWith("/es/")));
		const it = await (await siteSearch("it"))("ARS");
		assert.ok(it.length && it.every((u) => u.startsWith("/it/")));
	});
});

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The site's search (docs/dev/website.md "Search"): a dialog over the index Pagefind made of the built pages
// (site/rfoundrysite/search.py). Everything runs in the browser, and nothing of Pagefind loads until the dialog opens.
// The search itself (createSearch) needs no DOM, so the tests run it against a built site.

import { catalog } from "./i18n.js";

const PAGE_SIZE = 10;
const TYPING_MS = 150;
const FOR_USERS = 2;	// how much more a page for users counts than a technical one
const USER_SECTIONS = ["user", "site"];	// their sections in the index (search.py)

const words = (text) => text.toLowerCase().split(/[^\p{L}\p{N}]+/u).filter(Boolean);
// scripts written without spaces: a word can start anywhere in the text
const UNSPACED = /[\p{Script=Han}\p{Script=Hiragana}\p{Script=Katakana}\p{Script=Thai}]/u;

// Without accents, as Pagefind compares words
const bare = (word) => word.normalize("NFD").replace(/\p{M}/gu, "");

// The heading has every word of the query, or a word that starts with it
function headingHas(title, query) {
	const have = words(title).map(bare);
	return query.length > 0 && query.every((q) => (UNSPACED.test(q) ? title.toLowerCase().includes(q) : have.some((w) => w.startsWith(bare(q)))));
}

// The section of a page a result leads to: one whose heading has the query, else the one with the exact match, else
// the one with the most matches
function bestSection(exact, any, query) {
	const q = words(query);
	const inExact = exact?.sub_results ?? [], inAny = any?.sub_results ?? [];
	return inExact.find((s) => headingHas(s.title, q)) ?? inAny.find((s) => headingHas(s.title, q)) ?? inExact[0]
		?? inAny.reduce((best, s) => (best && best.locations.length >= s.locations.length ? best : s), undefined);
}

// For a word the site doesn't have, Pagefind falls back to a shorter one that starts it: "pin" for "pineapple". A page
// counts when each word of the query starts like a word found there, for half its length and at least three letters.
function related(data, query) {
	const content = data.content.split(/\s+/);
	const found = data.locations.flatMap((at) => words(content[at] ?? "")).map(bare);
	return words(query).every((word) => {
		const q = bare(word), start = q.slice(0, Math.max(3, Math.floor(q.length / 2)));
		return UNSPACED.test(q) || found.some((w) => w.startsWith(start));
	});
}

// A search over a loaded Pagefind: async (query, section to search or "" for all) => next, and next() gives the next
// { rows, more }, best first, a row being { url, page, section, excerpt }. Pages load as they are asked for: a common
// word is on most of them, and each is a file of its own. The order: pages with the words as typed (the English stem of
// "ARS" also starts "are" and "area"), by Pagefind's score, and among those that load together the ones with the words
// in a heading first.
export function createSearch(pagefind) {
	// Pagefind may keep one record per page and rewrite it for each search: read one at a time per page, and copied
	const reading = new Map();
	const read = (r) => {
		const data = (reading.get(r.id) ?? Promise.resolve()).catch(() => {}).then(async () => ({ ...await r.data() }));
		reading.set(r.id, data);
		return data;
	};
	return async (text, section = "") => {
		let query = text.replace(/[“”„«»]/g, '"').trim();	// phones type curly quotes
		// Pagefind searches for exact text only when all of the query is in quotes; it isn't yet while someone types it
		const quoted = /^".+"$/.test(query);
		if (!quoted) query = query.replace(/"/g, " ").trim();
		if (!query) return async () => ({ rows: [], more: false });
		const asked = words(query);
		const find = (q, sections) => pagefind.search(q, sections.length ? { filters: { section: { any: sections } } } : {});
		const within = section ? [section] : [];
		const [any, exact, users] = (await Promise.all([find(query, within), quoted ? { results: [] } : find(`"${query}"`, within),
			section ? { results: [] } : find(query, USER_SECTIONS)])).map((found) => new Map(found.results.map((r) => [r.id, r])));
		const score = (id) => (any.get(id)?.score ?? 0) * (users.has(id) ? FOR_USERS : 1);
		const pages = [...new Set([...exact.keys(), ...any.keys()])]
			.sort((a, b) => exact.has(b) - exact.has(a) || score(b) - score(a));
		const row = async (id) => {
			const [exactData, anyData] = await Promise.all([exact, any].map((found) => found.has(id) && read(found.get(id))));
			if (!quoted && !exactData && !related(anyData, query)) return null;
			const data = exactData || anyData;
			const section = bestSection(exactData, anyData, query);
			return { url: section?.url ?? data.url, page: data.meta.title, section: section?.title ?? data.meta.title,
				excerpt: section?.excerpt ?? data.excerpt };
		};
		let at = 0, ready = [], misses = 0;
		return async () => {
			while (ready.length <= PAGE_SIZE && at < pages.length) {
				const rows = (await Promise.all(pages.slice(at, at + PAGE_SIZE).map(row))).filter(Boolean);
				misses = rows.length ? 0 : misses + 1;
				at = misses < 3 ? at + PAGE_SIZE : pages.length;	// an unknown word: don't load every page to find none
				const inHeading = (r) => headingHas(r.section, asked);
				ready.push(...rows.filter(inHeading), ...rows.filter((r) => !inHeading(r)));
			}
			return { rows: ready.splice(0, PAGE_SIZE), more: ready.length > 0 };
		};
	};
}

// Pagefind's excerpt (escaped HTML with <mark> around the matches) as [{ text, hit }], to be shown as text
export function excerptParts(excerpt) {
	const chars = { "&lt;": "<", "&gt;": ">", "&quot;": '"', "&#39;": "'", "&#x27;": "'", "&amp;": "&" };
	return excerpt.split(/<\/?mark>/).map((s, i) => ({ text: s.replace(/&(?:lt|gt|quot|amp|#39|#x27);/g, (c) => chars[c]), hit: i % 2 === 1 }))
		.filter((p) => p.text);
}

export async function loadPagefind(root) {
	const { createInstance } = await import(new URL(`${root}pagefind/pagefind.js`, document.baseURI));
	const pagefind = createInstance();
	try {
		await pagefind.filters();	// the first answer comes once the index is there; init() doesn't wait for it
	} catch (e) {
		await pagefind.destroy();
		throw e;
	}
	// Pagefind answers "nothing found" when a part of the index doesn't arrive
	pagefind.reachable = async () => (await fetch(new URL(`${root}pagefind/pagefind-entry.json`, document.baseURI), { cache: "no-store" })).ok;
	return pagefind;
}

function resultItem(r) {
	const el = (tag, cls, text = "") => {
		const e = document.createElement(tag);
		e.className = cls;
		e.textContent = text;
		return e;
	};
	const li = document.createElement("li");
	const a = el("a", "search-result");
	a.href = r.url;
	a.append(el("strong", "", r.section));
	if (r.section !== r.page) a.append(" ", el("span", "small muted", r.page));
	const excerpt = el("span", "search-excerpt small");
	for (const p of excerptParts(r.excerpt)) excerpt.append(p.hit ? el("mark", "", p.text) : p.text);
	a.append(excerpt);
	li.append(a);
	return li;
}

export function initSearch(open, dialog, load = () => loadPagefind(document.body.dataset.root)) {
	const { t } = catalog(JSON.parse(document.getElementById("search-i18n").textContent));
	const $ = (cls) => dialog.querySelector("." + cls);
	const input = $("search-input"), status = $("search-status"), list = $("search-results"), more = $("search-more");
	const section = $("search-section"), everywhere = $("search-all");
	let search = null;	// the promise of { find: createSearch(), reachable }, once the dialog opened
	let latest = 0;		// the newest query's number: an older one's answer is dropped
	let shownFor = "";	// the query and section the list answers
	let next = null;	// loads the results after those shown
	let adding = null;	// the next() that Show more waits for
	let timer;

	const start = () => {
		search ??= load().then((pagefind) => ({ find: createSearch(pagefind), reachable: pagefind.reachable ?? (async () => true) }));
		search.catch(() => { search = null; });	// the next query tries again
		return search;
	};
	const count = (n, left) => (left ? t("search.some", { n }) : t("search.count", { n }));
	// Replace the list; focus on a result that goes moves to the field
	const asking = () => input.value.trim() && `${section.value}:${input.value.trim()}`;
	const show = (rows, left, asked, text) => {
		if ([list, more, everywhere].some((e) => e.contains(document.activeElement))) input.focus();
		list.replaceChildren(...rows.map(resultItem));
		next = left;
		more.hidden = !left;
		everywhere.hidden = true;
		shownFor = asked;
		status.textContent = text;
	};
	const run = async () => {
		clearTimeout(timer);
		next = null;	// Show more was for the list before
		const turn = ++latest, query = input.value.trim(), asked = asking(), part = section.value;
		if (!query) return show([], null, "", t("search.hint"));
		try {
			if (!list.children.length) status.textContent = t("search.loading");
			const { find, reachable } = await start();
			const load = await find(query, part);
			const found = await load();
			const n = found.rows.length;
			if (!n && !await reachable()) throw new Error("the index is out of reach");
			if (turn !== latest) return;
			// nothing found: Enter looks again
			show(found.rows, found.more ? load : null, n ? asked : "",
				n ? count(n, found.more) : t(part ? "search.none_here" : "search.none", { query }));
			everywhere.hidden = n > 0 || !part;
		} catch (e) {
			if (turn === latest) show([], null, "", t("search.failed"));
		}
	};

	open.addEventListener("click", () => {
		dialog.showModal();
		input.select();
		start().catch(() => {});	// reported with the first query
	});
	$("search-close").addEventListener("click", () => dialog.close());
	input.addEventListener("input", () => {
		latest++;	// an answer still on its way is for the text before, and so is Show more
		next = null;
		clearTimeout(timer);
		timer = setTimeout(run, TYPING_MS);
	});
	section.value = "";	// some browsers keep a choice through a reload
	section.addEventListener("change", run);
	everywhere.addEventListener("click", () => {
		section.value = "";
		input.focus();
		return run();
	});
	// Enter opens the first result
	dialog.querySelector("form").addEventListener("submit", async (e) => {
		e.preventDefault();
		const asked = asking();
		if (!asked || asked !== shownFor) await run();
		if (dialog.open && asked && asked === shownFor && asked === asking()) list.querySelector("a")?.click();
	});
	more.addEventListener("click", async () => {
		const from = next;	// a new query replaces it
		if (!from || adding === from) return;
		adding = from;
		try {
			const found = await from();
			if (next !== from) return;
			const added = found.rows.map(resultItem);
			const hadFocus = document.activeElement === more;	// it may have moved on meanwhile
			list.append(...added);
			if (!found.more) next = null;
			more.hidden = !found.more;
			status.textContent = count(list.children.length, found.more);
			if (hadFocus) added[0].querySelector("a").focus();
		} catch (e) {
			if (next === from) status.textContent = t("search.failed");
		} finally {
			if (adding === from) adding = null;
		}
	});
	// a result on this page may only move the page, which the dialog would hide
	list.addEventListener("click", (e) => {
		if (e.target.closest("a") && !e.ctrlKey && !e.metaKey && !e.shiftKey) dialog.close();
	});
	dialog.addEventListener("keydown", (e) => {
		if (e.isComposing) return;
		if (e.key === "Escape") {	// Chromium's search field would take the first one to clear itself
			e.preventDefault();
			e.stopPropagation();	// the page has uses of its own for it
			dialog.close();
		}
		if (e.key !== "ArrowDown" && e.key !== "ArrowUp") return;
		const stops = [input, ...list.querySelectorAll("a"), ...(more.hidden ? [] : [more])];
		const at = stops.indexOf(document.activeElement);
		if (at < 0) return;
		e.preventDefault();
		stops[Math.max(0, Math.min(stops.length - 1, at + (e.key === "ArrowDown" ? 1 : -1)))].focus();
	});
	open.disabled = false;
}

const button = globalThis.document?.querySelector?.(".search-open");
if (button) initSearch(button, document.querySelector(".search-dialog"));

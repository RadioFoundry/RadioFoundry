// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The docs pages' search (docs/dev/website.md "Search"): a dialog over the index Pagefind made of the built pages
// (site/rfoundrysite/search.py). Everything runs in the browser, and nothing of Pagefind loads until the dialog opens.
// The search itself (createSearch) needs no DOM, so the tests run it against a built site.

import { page } from "./i18n.js";

const PAGE_SIZE = 10;
const TYPING_MS = 150;

const words = (text) => text.toLowerCase().split(/[^\p{L}\p{N}]+/u).filter(Boolean);
// scripts written without spaces: a word can start anywhere in the text
const UNSPACED = /[\p{Script=Han}\p{Script=Hiragana}\p{Script=Katakana}\p{Script=Thai}]/u;

// The heading has every word of the query, or a word that starts with it
function headingHas(title, query) {
	const have = words(title);
	return query.length > 0 && query.every((q) => (UNSPACED.test(q) ? title.toLowerCase().includes(q) : have.some((w) => w.startsWith(q))));
}

// The section of a page a result leads to: one whose heading has the query, else the one with the exact match, else
// the one with the most matches
function bestSection(exact, any, query) {
	const q = words(query);
	const inExact = exact?.sub_results ?? [], inAny = any?.sub_results ?? [];
	return inExact.find((s) => headingHas(s.title, q)) ?? inAny.find((s) => headingHas(s.title, q)) ?? inExact[0]
		?? inAny.reduce((best, s) => (best && best.locations.length >= s.locations.length ? best : s), undefined);
}

// A search over a loaded Pagefind: async (query) => [load], one per page, best first; load() gives its { url, page,
// section, excerpt }. Pagefind compares word stems, and the English stem of "ARS" also starts "are" and "area", so
// pages with the words as typed come before the others.
export function createSearch(pagefind) {
	return async (text) => {
		const query = text.trim();
		if (!query) return [];
		const quoted = query.includes('"');
		const [any, exact] = await Promise.all([pagefind.search(query), quoted ? null : pagefind.search(`"${query}"`)]);
		const rank = new Map(any.results.map((r, i) => [r.id, i]));
		const place = (r) => rank.get(r.id) ?? rank.size;
		const first = [...(exact?.results ?? [])].sort((a, b) => place(a) - place(b));
		const isFirst = new Set(first.map((r) => r.id));
		const rows = [...first.map((r) => [r, any.results[rank.get(r.id)]]),
			...any.results.filter((r) => !isFirst.has(r.id)).map((r) => [null, r])];
		return rows.map(([e, a]) => async () => {
			// one after the other, the first copied: Pagefind keeps one record per page and rewrites it for each search
			const exactData = e && { ...await e.data() };
			const anyData = await a?.data();
			const data = exactData ?? anyData;
			const section = bestSection(exactData, anyData, query);
			return { url: section?.url ?? data.url, page: data.meta.title, section: section?.title ?? data.meta.title,
				excerpt: section?.excerpt ?? data.excerpt };
		});
	};
}

// Pagefind's excerpt (escaped HTML with <mark> around the matches) as [{ text, hit }], to be shown as text
export function excerptParts(excerpt) {
	const chars = { "&lt;": "<", "&gt;": ">", "&quot;": '"', "&#39;": "'", "&#x27;": "'", "&amp;": "&" };
	return excerpt.split(/<\/?mark>/).map((s, i) => ({ text: s.replace(/&(?:lt|gt|quot|amp|#39|#x27);/g, (c) => chars[c]), hit: i % 2 === 1 }))
		.filter((p) => p.text);
}

export async function loadPagefind(root) {
	const pagefind = await import(new URL(`${root}pagefind/pagefind.js`, document.baseURI));
	await pagefind.init();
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
	if (r.section !== r.page) a.append(el("span", "small muted", r.page));
	const excerpt = el("span", "search-excerpt small");
	for (const p of excerptParts(r.excerpt)) excerpt.append(p.hit ? el("mark", "", p.text) : p.text);
	a.append(excerpt);
	li.append(a);
	return li;
}

export function initSearch(open, dialog, load = () => loadPagefind(document.body.dataset.root)) {
	const { t } = page;
	const $ = (cls) => dialog.querySelector("." + cls);
	const input = $("search-input"), status = $("search-status"), list = $("search-results"), more = $("search-more");
	let search = null;	// the promise of createSearch(), once the dialog opened
	let latest = 0;		// the newest query's number: an older one's answer is dropped
	let shownFor = "";	// the query the list answers
	let rest = [];		// results not shown yet
	let timer;

	const start = () => {
		search ??= load().then(createSearch);
		search.catch(() => { search = null; });	// the next query tries again
		return search;
	};
	const show = async (rows, turn) => {
		const items = (await Promise.all(rows.slice(0, PAGE_SIZE).map((r) => r()))).map(resultItem);
		if (turn !== latest) return null;
		rest = rows.slice(PAGE_SIZE);
		more.hidden = !rest.length;
		return items;
	};
	const run = async () => {
		clearTimeout(timer);
		const turn = ++latest, query = input.value.trim();
		if (!query) {
			list.replaceChildren();
			more.hidden = true;
			shownFor = "";
			status.textContent = t("search.hint");
			return;
		}
		try {
			if (!list.children.length) status.textContent = t("search.loading");
			const rows = await (await start())(query);
			const items = await show(rows, turn);
			if (!items) return;
			list.replaceChildren(...items);
			shownFor = query;
			status.textContent = rows.length ? t("search.count", { n: rows.length }) : t("search.none", { query });
		} catch (e) {
			if (turn !== latest) return;
			list.replaceChildren();
			more.hidden = true;
			shownFor = "";
			status.textContent = t("search.failed");
		}
	};

	open.addEventListener("click", () => {
		dialog.showModal();
		input.select();
		start().catch(() => {});	// reported with the first query
	});
	$("search-close").addEventListener("click", () => dialog.close());
	input.addEventListener("input", () => {
		clearTimeout(timer);
		timer = setTimeout(run, TYPING_MS);
	});
	// Enter opens the first result
	dialog.querySelector("form").addEventListener("submit", async (e) => {
		e.preventDefault();
		if (input.value.trim() !== shownFor) await run();
		if (shownFor && input.value.trim() === shownFor) list.querySelector("a")?.click();
	});
	more.addEventListener("click", async () => {
		const items = await show(rest, latest).catch(() => null);
		if (!items) return;
		list.append(...items);
		items[0].querySelector("a").focus();
	});
	// a result on this page only moves the page, which the dialog would hide
	list.addEventListener("click", (e) => {
		if (e.target.closest("a") && !e.ctrlKey && !e.metaKey && !e.shiftKey) dialog.close();
	});
	dialog.addEventListener("keydown", (e) => {
		if (e.isComposing) return;
		if (e.key === "Escape") {	// Chromium's search field would take the first one to clear itself
			e.preventDefault();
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

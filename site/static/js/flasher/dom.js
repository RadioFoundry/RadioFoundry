// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The flasher page's DOM helpers and strings, shared by app.js and the views beside it (c7000ui.js).

import { note } from "../diag.js";
import { page, LANG } from "../i18n.js";

// the page's strings (../i18n.js): t(key, fmt), tOr(key, repository text), num(n) and date(d, options) in its language
export const { t, num } = page;
export const tOr = page.opt;
export const date = page.date;
export { LANG };
export const ROOT = globalThis.document?.body.dataset.root || "";
// the root of the page's language (data-home): links to other pages, so they stay in the visitor's language
export const HOME = globalThis.document?.body.dataset.home ?? ROOT;
// The project's backend: custom builds, the flash log and problem reports
export const API = "https://api.radiofoundry.org/v1/";

// An error with a catalog text that keeps its key: reports group by the key, not by the translated text
export const keyedError = (key, args) => Object.assign(new Error(t(key, args)), { key });

// A string with nodes in it (a link inside a sentence): nodes {name: node, text or a list of them} for its {name}
// placeholders, fmt as for t(). A list for h()
export function tNodes(key, nodes, fmt = {}) {
	return t(key, fmt).split(/(\{\w+\})/).flatMap((part) => nodes[part.slice(1, -1)] ?? [part]);
}

export function h(tag, attrs = {}, ...children) {
	const el = document.createElement(tag);
	for (const [k, v] of Object.entries(attrs || {})) {
		if (v === false || v === null || v === undefined) continue;
		if (k.startsWith("on")) el.addEventListener(k.slice(2), v);
		else if (k === "class") el.className = v;
		else el.setAttribute(k, v === true ? "" : v);
	}
	for (const c of children.flat()) if (c !== null && c !== undefined && c !== false) el.append(c instanceof Node ? c : String(c));
	return el;
}

// An SVG element (createElement would make an HTML one that doesn't draw)
export function svg(tag, attrs = {}, ...children) {
	const el = document.createElementNS("http://www.w3.org/2000/svg", tag);
	for (const [k, v] of Object.entries(attrs || {})) if (v !== false && v !== null && v !== undefined) el.setAttribute(k, v);
	for (const c of children.flat()) if (c) el.append(c);
	return el;
}

// The computer kept awake while run() lasts, and a question before the page is closed. The browser drops the hold when the
// page is hidden, so it is taken again when the page comes back
export async function stayAwake(run) {
	const doc = globalThis.document, win = globalThis.window;
	let wake = null, on = true;
	const hold = async () => {
		if (!on || doc?.visibilityState === "hidden") return;
		try {
			const w = await globalThis.navigator?.wakeLock?.request("screen");
			const old = on ? wake : w;	// one hold at a time, and none given after the end
			if (on) wake = w;
			await old?.release();
		} catch (e) { /* not offered */ }
	};
	const leaving = (e) => { e.preventDefault(); e.returnValue = ""; };
	doc?.addEventListener?.("visibilitychange", hold);
	win?.addEventListener?.("beforeunload", leaving);
	hold();
	try {
		return await run();
	} finally {
		on = false;
		doc?.removeEventListener?.("visibilitychange", hold);
		win?.removeEventListener?.("beforeunload", leaving);
		wake?.release?.().catch(() => {});
	}
}

export function download(name, bytes, type = "application/octet-stream") {
	const url = URL.createObjectURL(new Blob([bytes], { type }));
	const a = h("a", { href: url, download: name });
	document.body.append(a);
	a.click();
	a.remove();
	setTimeout(() => URL.revokeObjectURL(url), 10000);
}

// A bundle's ISO time as people read it, in their own time zone
export function localTime(iso) {
	const d = new Date(iso);
	return isNaN(d) ? String(iso || "") : date(d, { dateStyle: "medium", timeStyle: "short" });
}

// What a backup holds, in words: one name per part, its file name when there's no word for it
export function partNames(parts) {
	return [...parts.values()].map((p) => {
		const k = `flash.part.${p.what}`;
		return (t(k) !== k ? t(k) : p.file) + (p.complete ? "" : ` (${t("flash.part.incomplete")})`);
	}).join(", ");
}

// A File as the pickers hand it on: its name and its bytes
const fileData = async (f) => ({ name: f.name, data: new Uint8Array(await f.arrayBuffer()) });

export async function readFile(input) {
	const f = input.files?.[0];
	return f ? fileData(f) : null;
}

// Makes el a target for a file dragged from the desktop: the dropped file goes to onFile as readFile() gives it. While a
// file is over el it has the class drop-over. Only drags that carry files count, so text or a link dragged across the
// page neither lights it up nor is taken. A file picker inside el (its input or its label) keeps its own drop: el doesn't
// take the drag there, so the input's change event gets the file. accept: the file name endings taken (".bin"); another
// file goes to onReject. The outline goes off when the drag leaves el itself, checked with relatedTarget, so a redraw
// that removes the element under the cursor can't leave it on
export function dropZone(el, onFile, { accept = [], onReject = () => {} } = {}) {
	const hasFiles = (e) => [...(e.dataTransfer?.types || [])].includes("Files");
	const onPicker = (e) => !!e.target?.closest?.('input[type="file"], label.file-pick');
	const off = () => el.classList.remove("drop-over");
	const over = (e) => {
		if (!hasFiles(e) || onPicker(e)) {
			off();
			return;
		}
		e.preventDefault();
		e.dataTransfer.dropEffect = "copy";
		el.classList.add("drop-over");
	};
	el.addEventListener("dragenter", over);
	el.addEventListener("dragover", over);
	el.addEventListener("dragleave", (e) => { if (!e.relatedTarget || !el.contains(e.relatedTarget)) off(); });
	el.addEventListener("drop", async (e) => {
		if (!hasFiles(e)) return;
		off();
		if (onPicker(e)) return;
		e.preventDefault();
		const f = e.dataTransfer.files?.[0];
		if (!f) return;
		if (accept.length && !accept.some((x) => f.name.toLowerCase().endsWith(x))) {
			onReject(f.name);
			return;
		}
		let data;
		try {
			data = await fileData(f);
		} catch {
			onReject(f.name);	// a folder: its bytes can't be read
			return;
		}
		onFile(data);
	});
	return el;
}

export function filePicker(label, accept, onFile) {
	const input = h("input", { type: "file", accept });
	input.addEventListener("change", async () => {
		const f = await readFile(input);
		if (f) onFile(f);
	});
	return h("label", { class: "file-pick" }, h("span", {}, label), input);
}

// A bar that never looks frozen: it shimmers while work is under way (set() below 100%), and once nothing has changed
// for STALL_S seconds it says how long it has been waiting. Work that ends short of 100% (an error, a flash task
// finished) ends it with stopBars(): a failed step must not keep saying it waits for the radio.
const STALL_S = 4;
const running = new Set();

// Whether a bar is moving: work on the radio or a build is under way
export const barsRunning = () => running.size > 0;

// Ends every bar's shimmer and wait line, wherever it stopped: errorNotice(), a "bad" notice() and flashFinished() call it
export function stopBars() {
	for (const stop of [...running]) stop();
}

// stay: the warning to keep the page in front, shown only while the bar moves (a radio transfer; false for a download)
export function progressBar({ stay = true } = {}) {
	const bar = h("span");
	const text = h("span", { class: "small muted" });
	const wait = h("span", { class: "small muted progress-wait", role: "status", hidden: true });
	const track = h("div", { class: "progress", role: "progressbar", "aria-valuemin": 0, "aria-valuemax": 100 }, bar);
	const warn = stay ? h("p", { class: "notice bad progress-stay", hidden: true }, h("strong", {}, t("flash.stay_on_page"))) : null;
	const el = h("div", {}, track, text, wait, warn);
	let timer = null, changed = 0, key = "";
	const stop = () => {
		clearInterval(timer);
		timer = null;
		running.delete(stop);
		wait.hidden = true;
		if (warn) warn.hidden = true;
		track.className = "progress";
	};
	const tick = () => {
		if (!el.isConnected) return stop();
		const s = Math.floor((Date.now() - changed) / 1000);
		wait.hidden = s < STALL_S;
		if (!wait.hidden) wait.textContent = t("flash.progress.waiting", { s });
	};
	return {
		el,
		set(done, total, label = "") {
			const pct = total ? Math.round((100 * done) / total) : 0;
			bar.style.width = pct + "%";
			track.setAttribute("aria-valuenow", pct);
			text.textContent = `${label} ${pct}%`.trim();
			// any new position or wording counts as life
			const now = `${done}/${total}/${label}`;
			if (now !== key) { key = now; changed = Date.now(); wait.hidden = true; }
			if (pct >= 100) return stop();
			track.className = "progress active";
			if (warn) warn.hidden = false;
			if (!timer) { timer = setInterval(tick, 1000); running.add(stop); }
		},
	};
}

export function logBox() {
	const el = h("pre", { class: "log", "aria-live": "off" });
	return { el, add(line) { el.textContent += line + "\n"; el.scrollTop = el.scrollHeight; note(line); } };
}

export const notice = (text, kind = "") => {
	if (kind === "bad") stopBars();
	return h("p", { class: `notice ${kind}` }, text);
};
// A turning circle for a wait with no progress to show. A redraw makes a new one: the delay keeps it at the angle the old
// one had, so a redraw every few seconds doesn't make it jump.
export const spinner = () => {
	const period = globalThis.matchMedia?.("(prefers-reduced-motion: reduce)").matches ? 2400 : 800;	// as in site.css
	return h("span", { class: "spinner", "aria-hidden": "true", style: `animation-delay: -${Date.now() % period}ms` });
};
// A handler that waits (a connection, a file) takes no second click until it is done: on Connect, the second one opened
// the port the first was still opening
const oneAtATime = (f) => {
	let running = false;
	return f && ((ev) => {
		if (running) return undefined;
		const r = f(ev);
		if (typeof r?.then !== "function") return r;
		running = true;
		return r.finally(() => { running = false; });
	});
};

export const button = (label, onclick, { primary = false, disabled = false, danger = false, quiet = false } = {}) =>
	h("button", { class: `btn${primary ? " btn-primary" : ""}${danger ? " btn-danger" : ""}${quiet ? " btn-quiet" : ""}`, type: "button", onclick: oneAtATime(onclick), disabled }, label);

export function panel(title, ...children) {
	return h("section", { class: "panel" }, h("h2", {}, title), ...children);
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The whole flasher page (app.js) in Node, for the tests that walk its steps: a small stand-in for the DOM, the site's
// data from the fixtures (site/tests/fixtures.py), and a browser whose serial and USB APIs only count what the page asks
// of them. Every openPage() loads a fresh copy of the page with its own address (#sim=..., #update); one page at a time.

import { readFileSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { RFOUNDRY_USB } from "../static/js/flasher/link.js";

class El {
	constructor(tag) {
		Object.assign(this, { tagName: tag.toUpperCase(), children: [], attrs: {}, listeners: {}, className: "", dataset: {}, style: {},
			parent: null, hidden: false, checked: false, value: "", open: false });
	}
	get isConnected() { return true; }
	get childNodes() { return [...this.children]; }
	get firstChild() { return this.children[0]; }
	get disabled() { return !!this._disabled; }
	set disabled(v) { this._disabled = !!v; }
	get classList() {
		const names = () => new Set(this.className.split(/\s+/).filter(Boolean));
		const put = (s) => { this.className = [...s].join(" "); };
		return { contains: (c) => names().has(c), add: (c) => put(names().add(c)), remove: (c) => { const s = names(); s.delete(c); put(s); },
			toggle: (c, on) => { const s = names(); if (on ?? !s.has(c)) s.add(c); else s.delete(c); put(s); } };
	}
	adopt(c) {
		const n = c instanceof El ? c : new Text(String(c));
		n.parent?.children.splice(n.parent.children.indexOf(n), 1);
		n.parent = this;
		return n;
	}
	append(...cs) { for (const c of cs) this.children.push(this.adopt(c)); }
	prepend(...cs) { this.children.unshift(...cs.map((c) => this.adopt(c))); }
	appendChild(c) { this.append(c); return c; }
	replaceChildren(...cs) { for (const c of this.children) c.parent = null; this.children = []; this.append(...cs); }
	before(...cs) { const p = this.parent; if (!p) return; const ns = cs.map((c) => p.adopt(c)); p.children.splice(p.children.indexOf(this), 0, ...ns); }
	replaceWith(...cs) { const p = this.parent; if (!p) return; const ns = cs.map((c) => p.adopt(c)); p.children.splice(p.children.indexOf(this), 1, ...ns); this.parent = null; }
	remove() { if (this.parent) { this.parent.children.splice(this.parent.children.indexOf(this), 1); this.parent = null; } }
	setAttribute(k, v) { this.attrs[k] = v; if (k === "disabled") this.disabled = true; if (k === "checked") this.checked = true; if (k === "hidden") this.hidden = true; }
	setAttributeNS(ns, k, v) { this.attrs[k] = v; }
	getAttribute(k) { return this.attrs[k] ?? null; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	removeEventListener() {}
	async fire(ev) { for (const f of this.listeners[ev] || []) await f({ preventDefault() {}, target: this, currentTarget: this }); }
	click() { this.fire("click"); }
	focus() {}
	scrollIntoView() {}
	showModal() { this.open = true; }
	close() { this.open = false; this.fire("close"); }
	all() { return [this, ...this.children.flatMap((c) => (c instanceof El ? c.all() : []))]; }
	querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
	querySelectorAll(sel) {
		const tags = sel.split(",").map((x) => x.trim().toUpperCase());
		return this.all().slice(1).filter((e) => tags.includes(e.tagName));
	}
	get textContent() { return this.children.map((c) => c.textContent).join(""); }
	set textContent(v) { this.replaceChildren(String(v)); }
}
class Text {
	constructor(text) { this.text = text; this.parent = null; }
	get textContent() { return this.text; }
	remove() { this.parent?.children.splice(this.parent.children.indexOf(this), 1); this.parent = null; }
}

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const STRINGS = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
const DATA = {
	"radios.json": () => readFileSync(join(DIR, "radios.json"), "utf8"),
	// the fixture has no groups; the site's file also lists their groups in order
	"features.json": () => {
		const f = JSON.parse(readFileSync(join(DIR, "features.json"), "utf8"));
		return JSON.stringify({ groups: [...new Set(f.features.map((x) => x.group))], ...f });
	},
	"c7000-stub.json": () => readFileSync(join(DIR, "c7000-stub.json"), "utf8"),
	"variants.json": () => readFileSync(join(DIR, "variants.json"), "utf8"),
	"flash-boards.json": () => readFileSync(join(DIR, "flash-boards.json"), "utf8"),
	"releases.json": () => JSON.stringify({ releases: [] }),
	"site.json": () => JSON.stringify({ branch: "main", repo: "" }),
};
export const fixture = (name) => JSON.parse(DATA[name]());

export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let loads = 0;

// a page left open doesn't keep the test process running (the practice radio's screen is redrawn for as long as it shows)
const pageInterval = globalThis.setInterval;
globalThis.setInterval = (...args) => pageInterval(...args).unref();

// A serial port as Web Serial gives it, its radio's answer(bytes) giving what comes back on it; without a radio,
// opening it fails. listen(f), if it has one: f(bytes) for what it sends later;
// usb: the port's USB IDs, a programming cable's
function grantedPort(radio, count) {
	const port = { getInfo: () => ({ ...(radio?.usb || RFOUNDRY_USB) }), readable: null, writable: null, async close() {
		if (port.readable?.locked || port.writable?.locked) throw new TypeError("The port's streams are in use.");	// as a browser does
		port.readable = port.writable = null;
	} };
	port.open = count("port.open", async () => {
		if (!radio) throw new Error("a real port was opened");
		if (port.readable) throw Object.assign(new Error("The port is already open."), { name: "InvalidStateError" });
		let ctl;
		port.readable = new ReadableStream({ start(c) { ctl = c; } });
		radio.listen?.((b) => ctl.enqueue(b));
		port.writable = new WritableStream({ write(chunk) { const r = radio.answer(new Uint8Array(chunk)); if (r.length) ctl.enqueue(r); } });
	});
	return port;
}

// The page at address hash. Returns the page's root and helpers; calls lists every serial and USB call the page made
// (the APIs stand for a browser where a RadioFoundry radio's port was granted to the site before: radio answers on it,
// as fake.js FakeVersionRadio does). service(url, init): the build service's answer (JSON) to a request, or undefined to
// refuse it; search: the page address's query (a version link); radios(data): radios.json as the page gets it, made
// from the fixture's (board data no board has yet); data: other site data in place of the fixture's ({"site.json": {...}})
export async function openPage(hash, { radio = null, service = null, search = "", radios = null, data = {} } = {}) {
	const calls = [];
	const count = (name, ret) => (...args) => { calls.push(name); return ret(...args); };
	const port = grantedPort(radio, count);
	const serial = { getPorts: count("serial.getPorts", async () => [port]), requestPort: count("serial.requestPort", async () => port),
		addEventListener() {} };
	const usb = { getDevices: count("usb.getDevices", async () => []), requestDevice: count("usb.requestDevice", async () => { throw new Error("a real USB device was asked for"); }),
		addEventListener() {} };
	const root = new El("div");
	const body = new El("body");
	body.dataset.root = "";
	const listeners = {};
	const win = {
		history: { replaceState() {}, pushState() {}, go() { setTimeout(() => (listeners.popstate || []).forEach((f) => f({ state: null })), 0); } },
		addEventListener: (ev, f) => (listeners[ev] ||= []).push(f),
		removeEventListener: (ev, f) => { listeners[ev] = (listeners[ev] || []).filter((x) => x !== f); },
	};
	Object.assign(globalThis, {
		window: win, history: win.history, Node: El, addEventListener() {}, removeEventListener() {},
		document: { body, head: new El("head"), documentElement: { lang: "en" }, addEventListener() {}, removeEventListener() {}, createElement: (t) => new El(t), createElementNS: (ns, t) => new El(t),
			querySelector: () => null, getElementById: (id) => (id === "flasher" ? root : id === "i18n" ? { textContent: STRINGS } : null) },
		location: { hash, search, pathname: "/flash/", href: `https://example.org/flash/${search}${hash}`, reload() { calls.push("reload"); } },
		localStorage: { getItem: () => null, setItem() {}, removeItem() {} },
		// the site's data; anything else (the build service) is only counted, with what was sent, and refused
		fetch: async (url, init = {}) => {
			const name = String(url).replace(/^.*data\//, "");
			if (data[name]) return { ok: true, json: async () => data[name] };
			if (DATA[name]) return { ok: true, json: async () => (name === "radios.json" && radios ? radios : (x) => x)(JSON.parse(DATA[name]())) };
			calls.push(`fetch ${init.method || "GET"} ${url}${init.body ? ` ${init.body}` : ""}`);
			const answer = service?.(String(url), init);
			if (answer !== undefined) return { ok: true, json: async () => answer, arrayBuffer: async () => new ArrayBuffer(answer.size || 0) };
			return { ok: false, status: 503, json: async () => ({ detail: "not in the tests" }), text: async () => "" };
		},
	});
	Object.defineProperty(globalThis, "navigator", { configurable: true, value: { serial, usb, languages: ["en"], language: "en", userAgent: "node", platform: "test" } });
	console.debug = () => {};
	await import(`../static/js/flasher/app.js?page=${++loads}`);
	const page = { root, body, calls, text: () => root.textContent };
	// Every button or link under the page (and its dialogs) whose text has `label`
	page.find = (label) => [...root.all(), ...body.all()].filter((e) => (e.tagName === "BUTTON" || e.tagName === "A") && e.textContent.includes(label));
	page.button = (label) => {
		const b = page.find(label).filter((e) => !e.disabled);
		if (!b.length) throw new Error(`no button "${label}" on the page: ${page.text().slice(0, 600)}`);
		return b.at(-1);
	};
	// Press the (last) button with this label and let the page settle
	// (a handler that waits for the user, a dialog, is left waiting after ms: the test answers it)
	page.press = async (label, ms = 60) => {
		const done = page.button(label).fire("click");
		await Promise.race([done, sleep(Math.max(ms, 2000))]);
		await sleep(ms);
	};
	// Wait until the page's text matches re
	page.until = async (re, ms = 8000) => {
		const end = Date.now() + ms;
		while (Date.now() < end) {
			if (re.test(page.text()) || re.test(body.textContent)) return;
			await sleep(20);
		}
		throw new Error(`the page never showed ${re}: ${page.text().slice(0, 1500)}`);
	};
	// The page's own state is not reachable from here; what it shows is: the stepper's current step
	page.step = () => root.all().find((e) => e.tagName === "LI" && e.attrs["aria-current"] === "step")?.textContent || null;
	await page.until(/./);
	return page;
}

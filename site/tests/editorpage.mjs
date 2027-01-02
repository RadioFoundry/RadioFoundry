// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The whole Codeplug Editor page (editor/app.js) in Node, for the tests that walk through several actions: a small
// stand-in for the DOM, and radios that are the firmware's own code. A SimRadio is one tests/host/cpsSim process
// (cps-serial and the fast protocol, the settings area's transfer rule included), wrapped to give a board name, a chip
// UID, a storage region, a base address and a memory size. A Cable is the page's port: the radio on it can be swapped
// or unplugged at any moment. Every openEditor() loads a fresh copy of the page; one page at a time.

import assert from "node:assert/strict";
import { test } from "node:test";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { spawn } from "node:child_process";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { fileURLToPath } from "node:url";
import { CMD, Link, frame, parseFrames } from "../static/js/flasher/link.js";
import { concat } from "../static/js/flasher/bytes.js";
import { FAST_CMD, FAST_OP } from "../static/js/codeplug/fastlink.js";
import { CodeplugImage } from "../static/js/codeplug/image.js";
import { decode, encode, empty, newChannel, newContact } from "../static/js/codeplug/model.js";
import { newSystem, setKind } from "../static/js/codeplug/channelmodes.js";
import { writeIddb } from "../static/js/codeplug/sources/output.js";
import { decodeArea, encodeArea, setValue, KV_ADDR, KV_SIZE } from "../static/js/codeplug/kv.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const FX = JSON.parse(readFileSync(join(DIR, "codeplug.json"), "utf8"));
const STRINGS = readFileSync(fileURLToPath(new URL("../i18n/en.json", import.meta.url)), "utf8");
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// --- The DOM ---

const kebab = (k) => `data-${k.replace(/[A-Z]/g, (c) => `-${c.toLowerCase()}`)}`;

// One compound selector (tag, .class, #id, [attr], [attr="value"], :checked) against an element
function matchesOne(el, sel) {
	for (const [tok] of sel.matchAll(/[.#]?[\w-]+|\[[^\]]+\]|:\w+/g)) {
		if (tok[0] === ".") {
			if (!el.classList.contains(tok.slice(1))) return false;
		} else if (tok[0] === "#") {
			if (el.id !== tok.slice(1)) return false;
		} else if (tok[0] === "[") {
			const [, k, v] = tok.match(/^\[([\w-]+)(?:="?([^"\]]*)"?)?\]$/);
			if (!(k in el.attrs) || (v !== undefined && String(el.attrs[k]) !== v)) return false;
		} else if (tok === ":checked") {
			if (!el.checked) return false;
		} else if (el.tagName !== tok.toUpperCase()) return false;
	}
	return true;
}

function matches(el, selector) {
	return selector.split(",").some((one) => {
		const parts = one.trim().split(/\s+/);
		if (!matchesOne(el, parts.pop())) return false;
		let up = el.parentNode;
		while (parts.length) {
			while (up && !matchesOne(up, parts.at(-1))) up = up.parentNode;
			if (!up) return false;
			parts.pop();
			up = up.parentNode;
		}
		return true;
	});
}

const QUIET = new Set(["close", "focus", "blur"]);	// events that don't bubble

class El {
	constructor(tag) {
		Object.assign(this, { tagName: tag.toUpperCase(), children: [], attrs: {}, listeners: {}, className: "", style: {},
			parentNode: null, hidden: false, checked: false, open: false, disabled: false, id: "" });
		this.dataset = new Proxy({}, { get: (_, k) => this.attrs[kebab(k)], set: (_, k, v) => { this.attrs[kebab(k)] = String(v); return true; } });
	}
	get isConnected() {
		for (let e = this; e; e = e.parentNode) if (e === globalThis.document.body || e === globalThis.document.root) return true;
		return false;
	}
	get childNodes() { return [...this.children]; }
	get firstChild() { return this.children[0] ?? null; }
	get classList() {
		const names = () => new Set(this.className.split(/\s+/).filter(Boolean));
		const put = (s) => { this.className = [...s].join(" "); };
		return { contains: (c) => names().has(c), add: (c) => put(names().add(c)), remove: (c) => { const s = names(); s.delete(c); put(s); },
			toggle: (c, on) => { const s = names(); if (on ?? !s.has(c)) s.add(c); else s.delete(c); put(s); } };
	}
	adopt(c) {
		const n = c instanceof El || c instanceof Text ? c : new Text(String(c));
		n.remove();
		n.parentNode = this;
		return n;
	}
	append(...cs) { for (const c of cs) this.children.push(this.adopt(c)); }
	prepend(...cs) { this.children.unshift(...cs.map((c) => this.adopt(c))); }
	replaceChildren(...cs) { for (const c of this.children) c.parentNode = null; this.children = []; this.append(...cs); }
	beside(d, cs) { const p = this.parentNode; if (p) for (const n of cs.map((c) => p.adopt(c))) p.children.splice(p.children.indexOf(this) + d++, 0, n); }
	before(...cs) { this.beside(0, cs); }
	after(...cs) { this.beside(1, cs); }
	remove() { if (this.parentNode) { this.parentNode.children.splice(this.parentNode.children.indexOf(this), 1); this.parentNode = null; } }
	setAttribute(k, v) {
		this.attrs[k] = String(v);
		if (["disabled", "checked", "hidden"].includes(k)) this[k] = true;
		if (k === "id") this.id = String(v);
	}
	setAttributeNS(ns, k, v) { this.setAttribute(k, v); }
	getAttribute(k) { return this.attrs[k] ?? null; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	removeEventListener(ev, f) { this.listeners[ev] = (this.listeners[ev] || []).filter((x) => x !== f); }
	// The event on this element and up through its parents; resolves once every handler has
	async fire(type, init = {}) {
		let stop = false;
		const ev = { type, target: this, preventDefault() {}, stopPropagation() { stop = true; }, ...init };
		const done = [];
		for (let e = this; e && !stop; e = QUIET.has(type) ? null : e.parentNode)
			for (const f of [...(e.listeners[type] || [])]) done.push(f.call(e, Object.assign(ev, { currentTarget: e })));
		await Promise.all(done);
	}
	click() { return this.fire("click"); }
	focus() {
		const was = globalThis.document.activeElement;
		if (was === this) return;
		globalThis.document.activeElement = this;
		was?.fire?.("blur");
	}
	select() {}
	setSelectionRange() {}
	scrollIntoView() {}
	showModal() { this.open = true; }
	close() { if (!this.open) return; this.open = false; this.fire("close"); }
	get options() { return this.querySelectorAll("option"); }
	get selectedOptions() { return this.options.filter((o) => o.selected); }
	get selectedIndex() { return this.pick ?? (this.options.length ? 0 : -1); }
	set selectedIndex(i) { this.pick = i; }
	get value() {
		if (this.tagName === "SELECT") return this.options[this.selectedIndex]?.value ?? "";
		return this.typed ?? this.attrs.value ?? (this.tagName === "OPTION" ? this.textContent : "");
	}
	set value(v) {
		if (this.tagName === "SELECT") this.pick = this.options.findIndex((o) => o.value === String(v));
		else this.typed = String(v);
	}
	set innerHTML(v) { this.replaceChildren(); }
	all() { return [this, ...this.children.flatMap((c) => (c instanceof El ? c.all() : []))]; }
	matches(sel) { return matches(this, sel); }
	closest(sel) { for (let e = this; e; e = e.parentNode) if (matches(e, sel)) return e; return null; }
	querySelectorAll(sel) { return this.all().slice(1).filter((e) => matches(e, sel)); }
	querySelector(sel) { return this.querySelectorAll(sel)[0] ?? null; }
	get textContent() { return this.children.map((c) => c.textContent).join(""); }
	set textContent(v) { this.replaceChildren(String(v)); }
}
class Text {
	constructor(text) { this.textContent = text; this.parentNode = null; }
}
Text.prototype.remove = El.prototype.remove;

// IndexedDB as files.js uses it: whole values by key in named stores, answered on a later turn
function memoryDb() {
	const stores = new Map();
	const later = (f) => setTimeout(f, 0);
	const names = { contains: (n) => stores.has(n) };
	const database = {
		objectStoreNames: names, createObjectStore: (n) => stores.set(n, new Map()),
		transaction(name) {
			const tx = {}, s = stores.get(name);
			const ask = (f) => { const r = { result: structuredClone(f()) }; later(() => tx.oncomplete?.()); return r; };
			tx.objectStore = () => ({ get: (k) => ask(() => s.get(k)), put: (v, k) => ask(() => { s.set(k, structuredClone(v)); }), delete: (k) => ask(() => { s.delete(k); }) });
			return tx;
		},
	};
	return { stores, open() { const r = { result: database }; later(() => { r.onupgradeneeded?.(); r.onsuccess?.(); }); return r; } };
}

// --- Radios ---

const FAST_WRITES = new Set([FAST_OP.BEGIN, FAST_OP.BLOCK, FAST_OP.DATA, FAST_OP.END, FAST_OP.COMMIT]);
const sims = new Set();

// Radios of the registry by what their codeplug's place is like: {board: the name one reports, base}
const places = JSON.parse(readFileSync(join(DIR, "radios.json"), "utf8")).radios.filter((r) => r.codeplug)
	.map(({ codeplug: { names, base, end } }) => ({ board: names[0], base, room: end - base })).sort((a, b) => a.room - b.room);
const place = ({ board, base }) => ({ board, base });
export const atStart = place(places.find((r) => !r.base));
export const atOffset = place(places.findLast((r) => r.base));
export const smallRoom = place(places[0]);

export class SimRadio {
	// image: its codeplug's bytes. fast, compact, aprsCps: lists CPS_FAST, IDDB_COMPACT, APRS_CPS. uid: the byte its
	// chip UID is filled with, null for firmware that doesn't say. base: where its codeplug sits in the memory chip.
	// flash: the chip's size (null: as cpsSim says); end: the image's end as the fast protocol's INFO gives it. foreign:
	// its settings region holds another firmware's data
	constructor({ image = null, fast = true, compact = true, aprsCps = true, uid = 0x11, board = atStart.board, base = 0, flash = null, end = null, staging = true, foreign = false } = {}) {
		Object.assign(this, { fast, uid, board, base, flash, end, foreign, requests: [], claims: 0, sink: () => {} });
		this.features = ["FM", "DMR", ...(fast ? ["CPS_FAST"] : []), ...(compact ? ["IDDB_COMPACT"] : []), ...(aprsCps ? ["APRS_CPS"] : []), "DMR_TRUNK", "P25", "P25_TRUNK", "NXDN"].join(",");
		this.dir = mkdtempSync(join(tmpdir(), "rfoundry-ed-"));
		const args = ["--features", this.features];
		if (!staging) args.push("--no-staging");
		if (image) {
			writeFileSync(join(this.dir, "image.bin"), image.bytes ?? image);
			args.push("--image", join(this.dir, "image.bin"));
		}
		this.p = spawn(FX.cpssim, args, { stdio: ["pipe", "pipe", "ignore"] });
		this.p.stdin.on("error", () => {});
		this.held = null;	// an INFO answer being collected, to change its limits
		this.p.stdout.on("data", (b) => this.out(new Uint8Array(b)));
		// never what keeps a test file running: a failed or stuck test ends, and the simulator with it
		this.p.unref();
		for (const s of this.p.stdio) s?.unref?.();
		sims.add(this);
	}

	out(b) {
		if (!this.held) return this.sink(b);
		this.held.buf = concat(this.held.buf, b);
		const f = parseFrames(this.held.buf).find((x) => x.seq === this.held.seq);
		if (!f) return undefined;
		this.held = null;
		const p = f.payload, v = new DataView(p.buffer, p.byteOffset);
		if (p[0] === 0 && p.length > 24) {
			if (this.end !== null) v.setUint32(17, this.end, true);
			v.setUint32(21, this.base, true);
		}
		return this.sink(frame(f.cmd, f.seq, p));
	}

	// Whether a request writes to the radio: a CPS sector write, a fast write session or a storage claim
	static writes(d) {
		if (d[0] === 0x58) return true;
		if (d[0] !== 0xA5) return false;
		return parseFrames(d).some((f) => (f.cmd === FAST_CMD && FAST_WRITES.has(f.payload[0])) || (f.cmd === CMD.STORAGE && f.payload[0] === 2));
	}

	get written() { return this.requests.filter(SimRadio.writes); }

	send(d) {
		this.requests.push(d);
		if (d[0] === 0xA5) return this.debug(d);
		const v = new DataView(d.buffer, d.byteOffset);
		if (d[0] === 0x52 && d[1] === 9 && this.flash !== null) {
			const info = new Uint8Array(46);
			info[0] = 3;
			info.set(new TextEncoder().encode("0123abcd"), 8);
			info[40] = Math.log2(this.flash);
			info[41] = 0x40;
			return this.sink(concat(Uint8Array.of(0x52, 0, 46), info));
		}
		// the radio's address is the image's plus its base
		if (this.base && ((d[0] === 0x52 && d[1] === 1) || (d[0] === 0x58 && d[1] === 2))) {
			const at = v.getUint32(2);
			if (at < this.base) return this.sink(Uint8Array.of(0x2D));
			v.setUint32(2, at - this.base);
		} else if (this.base && d[0] === 0x58 && d[1] === 1) {
			const at = ((d[2] << 16) | (d[3] << 8) | d[4]) - this.base / 4096;
			if (at < 0) return this.sink(Uint8Array.of(0x2D));
			d.set([at >> 16, (at >> 8) & 0xFF, at & 0xFF], 2);
		}
		if (d[0] === 0x58 && this.foreign) return this.sink(Uint8Array.of(0x2D));
		return this.p.stdin.write(d);
	}

	debug(d) {
		const f = parseFrames(d)[0];
		const answer = (...b) => this.sink(frame(f.cmd | 0x80, f.seq, Uint8Array.from(b)));
		if (f.cmd === CMD.VERSION) return answer(0, ...new TextEncoder().encode(`proto=1\ngit=0123abcd\nboard=${this.board}\nfeatures=${this.features}\ncodec=present\n`));
		if (f.cmd === CMD.INFO_CHIP) return this.uid === null ? answer(1) : answer(0, ...new Uint8Array(28).fill(this.uid));
		if (f.cmd === CMD.STORAGE && f.payload[0] === 0) return answer(0, this.foreign ? 2 : 1, 0, ...new Uint8Array(24));
		if (f.cmd === CMD.STORAGE) {
			this.foreign = false;
			this.claims++;
			return answer(0);
		}
		if (f.cmd === FAST_CMD && f.payload[0] === FAST_OP.INFO) this.held = { seq: f.seq, buf: new Uint8Array(0) };
		return this.p.stdin.write(d);
	}

	// fn(link) with cpsSim itself, beside the page (which must be waiting for the user): image addresses, nothing logged
	async aside(fn) {
		const was = this.sink;
		const s = { buf: new Uint8Array(0), clear() { s.buf = new Uint8Array(0); }, take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
			write: async (d) => { this.p.stdin.write(d); } };
		this.sink = (b) => { s.buf = concat(s.buf, b); };
		try {
			return await fn(new Link(s, { timeout: 5000 }));
		} finally {
			this.sink = was;
		}
	}

	bytes(at, n) { return this.aside(async (l) => (await l.cpsDump(1, at, n)).data); }
	async image(n = 0x120000) { return CodeplugImage.from(await this.bytes(0, n)); }
	async model() { return decode(await this.image()); }
	async area() { return decodeArea(await this.image(KV_ADDR + KV_SIZE).then((x) => x.bytes)); }
	// Bytes stored as the radio's own menu would leave them
	store(at, d) {
		return this.aside(async (l) => {
			if (!await l.cpsWriteParts(at & ~4095, [[at, d]])) throw new Error("the radio refused the test's own write");
			await l.cpsClose();
		});
	}
	// Its settings area with these keys set (a value) or removed (null)
	async menu(keys) {
		const bytes = (await this.image(KV_ADDR + KV_SIZE)).bytes;
		await this.store(KV_ADDR, areaBytes(keys, decodeArea(bytes).entries));
	}
	close() {
		this.p.kill("SIGKILL");
		rmSync(this.dir, { recursive: true, force: true });
		sims.delete(this);
	}
}

// Whether two memory images are the same. Never deepEqual on them: its diff of two that differ takes gigabytes
export function sameBytes(a, b, what = "the bytes") {
	const at = a.length === b.length ? a.findIndex((x, i) => x !== b[i]) : Math.min(a.length, b.length);
	assert.ok(at < 0, `${what}: ${a.length} and ${b.length} bytes, different from 0x${at.toString(16)}`);
}

// Every radio a test left behind
export function closeRadios() {
	for (const r of [...sims]) r.close();
}
process.on("exit", closeRadios);
for (const sig of ["SIGINT", "SIGTERM"]) process.on(sig, () => process.exit(1));

// A test with the page: a time limit, and its radios closed whether it passes, fails or runs out of time
export const pageTest = (name, fn) => test(name, { timeout: 60000 }, async (t) => {
	t.after(closeRadios);
	await fn(t);
});
// The same over the CPS and over the fast protocol: fn(fast)
export function both(name, fn) {
	for (const fast of [false, true]) pageTest(`${fast ? "fast" : "CPS"}: ${name}`, () => fn(fast));
}

export class Cable {
	// before(request, radio): called ahead of every request the page sends; "drop" loses it
	constructor(on) { Object.assign(this, { on, before: null, last: 0 }); }
	plug(radio) { this.on = radio; }
	// The port goes away, as a USB radio's does; the page finds the radio on a new port
	unplug() { this.on = null; if (this.port) this.port.lost = true; }
	// The radio back on a new port, a write session the page left open there ended (the radio ends it 10 s after its last
	// request, cps-fast.md 3.4: not waited for here)
	async replug(radio) {
		this.unplug();
		await radio.aside((l) => l.request(FAST_CMD, Uint8Array.of(FAST_OP.ABORT))).catch(() => {});
		this.on = radio;
	}
	stream() {
		const cable = this;
		const s = { buf: new Uint8Array(0), lost: false, clear() { s.buf = new Uint8Array(0); },
			take(n) { const o = s.buf.slice(0, n); s.buf = s.buf.slice(n); return o; },
			async write(d) {
				d = Uint8Array.from(d);
				cable.last = Date.now();
				if (cable.before && (await cable.before(d, cable.on)) === "drop") return;
				if (s.lost) throw new DOMException("The device has been lost.", "NetworkError");
				const r = cable.on;
				if (!r) return;
				r.sink = (b) => { if (cable.on === r && cable.port === s) s.buf = concat(s.buf, b); };
				r.send(d);
			},
			async close() {} };
		return (this.port = s);
	}
}

// --- Codeplugs ---

const bytesOf = (v) => (typeof v === "number" ? Uint8Array.of(v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, 0) : Uint8Array.from(v));
export function areaBytes(keys, entries = []) {
	for (const [k, v] of Object.entries(keys)) entries = v === null ? entries.filter((e) => e.key !== Number(k)) : setValue(entries, Number(k), bytesOf(v));
	return encodeArea(entries);
}

// A codeplug's image: tag names its channels and contacts, make(model) adds to it, keys go into its settings area
// ({key: bytes, or a number for an ID})
export function codeplug(tag, { channels = 4, id = 9990001, make = null, keys = null } = {}) {
	const m = empty();
	Object.assign(m.general, { radioName: tag.toUpperCase().slice(0, 8), dmrId: id, bootLine1: tag });
	m.contacts.push(newContact({ name: `${tag} TG`, id: 9 + tag.length }));
	for (let i = 1; i <= channels; i++) m.channels.push(newChannel({ name: `${tag} ${i}`, rxHz: 446000000 + i * 12500, txHz: 446000000 + i * 12500 }));
	make?.(m);
	const img = encode(m);
	if (keys) img.bytes.set(areaBytes(keys, decodeArea(img.bytes).entries), KV_ADDR);
	return img;
}

// A trunked system (P25) with one control channel and a secret-free tag on channel, added to a model
export function addSystem(m, name, { wacn = 0xA4321, sysid = 0x2A1, hz = 441200000, channel = null } = {}) {
	const s = newSystem(m, 3, name);
	Object.assign(s.fields, { wacn, sysid });
	s.entries.push({ cls: 0, group: 0, control: true, rxHz: hz, txHz: 0, iden: 0, chanNo: 0, flags: 0 });
	m.systems.push(s);
	if (channel) {
		setKind(m, channel, 3);
		channel.system = s;
	}
	return s;
}

// --- The page ---

let loads = 0;

// db: an earlier page's browser storage (page.db): the page loaded again
export async function openEditor(radio = null, { db = memoryDb() } = {}) {
	const root = new El("div"), body = new El("body");
	body.dataset.root = "";
	const local = new Map(), session = new Map();
	const storage = (m) => ({ getItem: (k) => m.get(k) ?? null, setItem: (k, v) => m.set(k, String(v)), removeItem: (k) => m.delete(k) });
	const saved = [];
	console.debug = () => {};
	console.error = () => {};
	Object.assign(globalThis, {
		window: globalThis, Node: El, indexedDB: db, addEventListener() {}, removeEventListener() {},
		document: { body, root, head: new El("head"), documentElement: { lang: "en" }, activeElement: null, addEventListener() {}, removeEventListener() {},
			createElement: (x) => new El(x), createElementNS: (ns, x) => new El(x),
			getElementById: (id) => (id === "editor" ? root : id === "i18n" ? { textContent: STRINGS } : null) },
		location: { hash: "#sim", search: "", pathname: "/codeplug/", href: "https://example.org/codeplug/#sim" },
		localStorage: storage(local), sessionStorage: storage(session),
		fetch: async (url) => {
			const name = String(url).replace(/^.*data\//, "");
			const data = name === "radios.json" ? readFileSync(join(DIR, name), "utf8") : name === "releases.json" ? '{"releases":[]}' : name === "site.json" ? "{}" : null;
			if (data === null) throw new Error(`the page asked for ${url}`);
			return { ok: true, json: async () => JSON.parse(data) };
		},
	});
	URL.createObjectURL = (blob) => { saved.push(blob); return "blob:test"; };
	URL.revokeObjectURL = () => {};
	Object.defineProperty(globalThis, "navigator", { configurable: true, value: { languages: ["en"], language: "en", userAgent: "node", platform: "test" } });

	const { S } = await import(`../static/js/editor/app.js?page=${++loads}`);
	const cable = new Cable(radio);
	S.fake = cable;
	const until = async (test, what, ms = 40000) => {
		const end = Date.now() + ms;
		for (;;) {
			const r = test();
			if (r) return r;
			if (Date.now() > end) throw new Error(`the page never showed ${what}: ${page.message()} | ${page.dialogText()}`);
			await sleep(4);
		}
	};
	const find = (at, label) => at.querySelectorAll("button").find((b) => b.textContent === label && !b.disabled);
	const messages = () => root.querySelector(".ed-messages");
	const page = {
		S, cable, root, body, saved, db, local,
		get model() { return S.model; },
		message: () => (messages()?.textContent ?? "").replace(/^×/, ""),
		clear: () => messages().replaceChildren(),
		dialogs: () => body.children.filter((d) => d.tagName === "DIALOG" && d.open),
		dialogText: () => page.dialogs().map((d) => d.textContent).join(" | "),
		title: () => page.dialogs().at(-1)?.querySelector("h2")?.textContent ?? null,
		press(label, at = root) {
			const b = find(at, label);
			if (!b) throw new Error(`no button "${label}": ${at.querySelectorAll("button").map((x) => x.textContent).join(", ")}`);
			b.click();
		},
		answer(label) {
			const d = page.dialogs().at(-1);
			if (!d) throw new Error(`no question to answer "${label}"`);	// never a toolbar button of that name
			page.press(label, d);
		},
		tab(name) { root.querySelectorAll("button").find((b) => b.attrs.role === "tab" && b.textContent.startsWith(name)).click(); },
		// Until the page has a message or a question, and no work is under way (a progress dialog has only Stop)
		async settled() {
			await until(() => (page.dialogs().length ? !find(page.dialogs().at(-1), "Stop") : page.message()) && Date.now() - cable.last > 60, "a result");
		},
		async open(name, bytes) {
			page.clear();
			const input = root.querySelector('input[type="file"]');
			const data = typeof bytes === "string" ? new TextEncoder().encode(bytes) : bytes.bytes ?? bytes;
			input.files = [{ name, arrayBuffer: async () => data.slice().buffer }];
			await input.fire("change");
			if (page.title() === "Open File") page.answer("Open File");	// over unsaved changes the page asks
			while (page.dialogs().length) page.answer("Close");
		},
		async create() {
			page.press("New");
			if (page.dialogs().length) page.answer("New");
		},
		// Read from Radio to its end; iddb: the answer to the offer to read a long database
		async read({ iddb = "Skip" } = {}) {
			page.clear();
			page.press("Read from Radio");
			if (page.title() === "Read from Radio") page.answer("Read from Radio");
			await page.settled();
			if (page.title() === "Read the DMR ID Database Too?") {
				page.answer(iddb);
				await page.settled();
			}
			return page.message();
		},
		// Write to Radio up to its dialog (its text), or to a message when there is nothing to ask
		async plan() {
			page.clear();
			page.press("Write to Radio");
			await page.settled();
			return page.dialogText();
		},
		async confirm(label = "Write to Radio") {
			page.clear();
			page.answer(label);
			await page.settled();
			return page.message();
		},
		// The whole write: what the page says at its end
		async write() {
			await page.plan();
			return page.dialogs().length ? page.confirm() : page.message();
		},
		cancel() { page.answer("Cancel"); },
		undo: () => page.press("Undo"),
		redo: () => page.press("Redo"),
		// A column of the table shown, and a value put into it as the table does
		column: (key) => S.grid.g.columns.find((c) => c.key === key),
		choices: (row, key) => page.column(key).options(row).map(([, label]) => label),
		set(row, key, value) {
			const err = S.grid.g.commit(row, page.column(key), value);
			if (err) throw new Error(err);
		},
		rename: (i, name) => { page.tab("Channels"); page.set(S.model.channels[i], "name", name); },
		// A general setting changed on the Radio tab: a list's value, or a text field's
		setting(id, value) {
			page.tab("Radio");
			const el = root.all().find((e) => e.id === `g-${id}`);
			el.value = value;
			el.fire("change");
		},
		// An undoable change of the model, as a form or an import makes it
		edit(fn) {
			S.history.record(S.model, "test");
			fn(S.model);
			S.dirty = true;
			page.tab("Channels");
		},
		// A new ID database of n names, as the DMR ID Database tab's Build does
		database(n, tag, fmt = "N") {
			page.edit((m) => writeIddb(m, Array.from({ length: n }, (_, i) => ({ id: 9900000 + i, call: `${tag}${i}`, name: tag })), { template: "{call} {name}", fmt }));
			S.iddbChanged = true;
			S.iddbSkipped = null;
		},
		keep: (on) => local.set("rfoundry-editor-keep-identity", on ? "1" : "0"),
		async savedImage() { return CodeplugImage.from(new Uint8Array(await saved.at(-1).arrayBuffer())); },
	};
	await until(() => S.model && page.message(), "its start");
	await sleep(5);
	return page;
}

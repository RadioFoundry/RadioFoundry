// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01 mic's page: install its firmware from the page, over the mic's own update mode (mic off, hold PTT + PF3,
// then power). The mic's bootloader speaks AnyTone's update protocol (flasher/anytone.js, the same frames as the
// radios): hello, identify, which must answer BT-MIC, then the image from 0x08004000, the address its startup program
// starts the application at. The 16 KB startup program below it is never written, so the update mode always comes back
// and a failed install is simply run again. The files are the AnyTone updater's set (.spi, .CDI, .CDD): this page's
// RadioFoundry build, or a set the user picks (AnyTone's own V1.03 to go back). Nothing leaves the page.
//
// A mic that already runs RadioFoundry's mic firmware (USB 1209:0001) takes an update over its own USB
// connection with no keys to hold, as flash_mic.py does: the image goes to its spare flash bank over the debug link
// (its command 0x42: begin, data, check), the mic checks length, CRC-32 and the vector table there, and only then
// copies it over the running program (selfupd.c). A cut-short copy still leaves the update mode.

import { AnytoneUpdate, AnytoneError, stockSet, sortSet } from "./flasher/anytone.js";
import { serialSupported, serialApi, SerialStream, Link, LinkError } from "./flasher/link.js";
import { crc32 } from "./flasher/bytes.js";
import { page } from "./i18n.js";

export const MIC = {
	model: "BT-MIC",
	base: 0x08004000,		// the application's start: the startup program below it is never written
	end: 0x08100000,		// the end of the chip's flash (1 MB)
	filters: [{ usbVendorId: 0x2e3c, usbProductId: 0x5740 }],	// the mic in update mode
	running: { usbVendorId: 0x1209, usbProductId: 0x0001 },	// the mic running RadioFoundry's mic firmware
	maxRunning: 0x08040000 - 0x08004000,	// what its USB update takes (selfupd.c APP_MAX)
	baud: 921600,
};

// A set of {cdd, cdi, spi} bytes as {addr, image, models}, checked for the mic: its model in the .spi, the image in the
// application area. Throws AnytoneError with why
export function micSet(files) {
	const set = stockSet(files);
	if (!set.models.includes(MIC.model))
		throw new AnytoneError(`this firmware is for ${set.models.join(" or ")}, not the BT01 (${MIC.model})`);
	if (set.addr !== MIC.base || set.addr + set.image.length > MIC.end)
		throw new AnytoneError(`the image (${set.image.length} bytes at 0x${set.addr.toString(16)}) is not inside the mic's application area`);
	return set;
}

// Write a checked set to a mic in update mode on stream: the identity first, which must be the BT01's. Returns
// {model, hw, version, frames}
export async function install(stream, set, { onFrame = () => {}, log = () => {}, signal } = {}) {
	const u = new AnytoneUpdate(stream, { log });
	await u.hello();
	const id = await u.identify();
	log(`identify: model ${id.model}, hardware ${id.hw}, protocol ${id.version}`);
	if (id.model !== MIC.model) throw new AnytoneError(`the device says it is ${JSON.stringify(id.model)}, not the BT01 (${MIC.model}): nothing written`);
	const frames = await u.write(set.addr, set.image, { onFrame, signal });
	return { ...id, frames };
}

const UPDATE = 0x42, CHUNK = 56;	// the mic's update command; image bytes a request (64-byte requests)
const SU = { 1: "size refused", 2: "flash erase or write failed", 3: "out of order", 4: "CRC mismatch", 5: "not an image for 0x08004000" };

// The update over a running mic's debug link (stream at any rate: USB). Returns its build line before the update.
// onBytes(done, total). Throws LinkError / AnytoneError with why; the running build stays until the install step
export async function usbUpdate(stream, set, { onBytes = () => {}, log = () => {} } = {}) {
	const link = new Link(stream, { timeout: 3000 });
	const v = await link.version();
	if (v.board !== "BT01") throw new AnytoneError(`the device says it is ${JSON.stringify(v.board || "?")}, not the BT01: nothing written`);
	log(`running: ${v.build}`);
	if (set.image.length > MIC.maxRunning) throw new AnytoneError(`this image (${set.image.length} bytes) is larger than the mic's USB update takes: use the update mode`);
	const data = new Uint8Array(set.image.length + (-set.image.length & 3)).fill(0xff);
	data.set(set.image);
	const step = async (payload, timeout = 3000) => {
		link.timeout = timeout;
		let r;
		try {
			r = await link.request(UPDATE, payload);
		} catch (e) {
			if (e instanceof LinkError && (e.status === 1 || e.status === 2)) throw new AnytoneError("this mic's build has no USB update (older than Alpha 14): use the update mode once");
			throw e;
		}
		if (r[0] !== 0) throw new AnytoneError(`the mic said: ${SU[r[0]] || r[0]}. Nothing installed, the running build stays`);
	};
	const u32 = (n) => [n & 0xff, (n >>> 8) & 0xff, (n >>> 16) & 0xff, (n >>> 24) & 0xff];
	await step(Uint8Array.of(0, ...u32(data.length), ...u32(crc32(data))), 15000);
	for (let off = 0; off < data.length; off += CHUNK) {
		const part = data.subarray(off, off + CHUNK);
		const p = new Uint8Array(5 + part.length);
		p.set([1, ...u32(off)]);
		p.set(part, 5);
		await step(p);
		onBytes(Math.min(off + CHUNK, data.length), data.length);
	}
	await step(Uint8Array.of(2), 10000);
	const chip = await link.chip();
	await step(Uint8Array.of(3, ...u32(chip.token)));
	return v.build;
}

// The mic's log (its boot log: since it was turned on, the link and audio events from Alpha 69 on) and its state, as
// one text for a tester to send: over a running mic's debug link (VERSION, VIEW, LOG from the oldest line kept)
const LOG = 0x08, VIEW = 0x09;
export async function micLog(stream) {
	const link = new Link(stream, { timeout: 3000 });
	const v = await link.version();
	if (v.board !== "BT01") throw new AnytoneError(`the device says it is ${JSON.stringify(v.board || "?")}, not the BT01`);
	const dec = new TextDecoder();
	let view = "";
	try { view = dec.decode(await link.request(VIEW)); } catch (e) { view = `(no state: ${e.message})\n`; }
	let text = "", from = Uint8Array.of(1);
	for (let i = 0; i < 64; i++) {
		const r = await link.request(LOG, from);
		from = new Uint8Array(0);
		if (r.length < 5) break;
		if (i === 0 && (r[0] | r[1] | r[2] | r[3]) !== 0) text += "(older lines dropped: the log keeps the newest)\n";
		text += dec.decode(r.subarray(5)).replace(/\r/g, "");
		if (r[4] === 0) break;
	}
	return `RadioFoundry BT01 mic log, saved ${new Date().toISOString()}\nbuild: ${v.build || "?"}\n\n---- state ----\n${view.trim()}\n\n---- log ----\n${text}`;
}

// ---------------------------------------------------------------------------------------------------------------
// the page

const root = globalThis.document?.getElementById("bt01-install");
if (root) setup(root, page.t, JSON.parse(root.dataset.files || "[]"));

// The installer as an element, for the Install page's Accessories (flasher/app.js): the same steps, button and
// checks as the mic's own page. urls: this site's three files
export function micInstaller({ t, build, urls }) {
	const el = document.createElement("div");
	const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);
	el.innerHTML = `<p>${esc(t("bt01.web.lead"))}</p>
		<ol><li>${esc(t("bt01.web.step_running"))}</li><li>${esc(t("bt01.web.step_stock"))}</li><li>${esc(t("bt01.web.step3"))}</li></ol>
		<p><button type="button" class="btn btn-primary" id="bt01-go">${esc(t("bt01.web.button"))} ${esc(build)}</button>
		<a href="#" id="bt01-all" class="small">${esc(t("bt01.web.all_link"))}</a></p>
		<p class="small">${esc(t("bt01.web.log_text"))} <button type="button" class="btn btn-quiet" id="bt01-log">${esc(t("bt01.web.log_button"))}</button></p>
		<progress id="bt01-bar" hidden value="0" max="1"></progress>
		<div id="bt01-status" role="status" aria-live="polite" hidden></div>
		<details><summary>${esc(t("bt01.web.other_title"))}</summary><p class="small">${esc(t("bt01.web.other_text"))}</p>
		<input type="file" id="bt01-files" multiple accept=".spi,.CDI,.CDD,.cdi,.cdd"></details>
		<p class="small muted">${esc(t("bt01.web.browsers"))}</p>`;
	setup(el, t, urls);
	return el;
}

function setup(root, t, urls) {
	const $ = (id) => root.querySelector(`#${id}`);
	const go = $("bt01-go"), status = $("bt01-status"), bar = $("bt01-bar"), pick = $("bt01-files"), all = $("bt01-all");
	const logBtn = $("bt01-log");
	const say = (text, kind = "info") => { status.className = `notice ${kind}`; status.textContent = text; status.hidden = false; };
	let everyPort = false, chosen = null;

	if (!serialSupported()) {
		say(t("bt01.web.no_serial"), "bad");
		go.disabled = true;
		if (logBtn) logBtn.disabled = true;
		return;
	}
	all?.addEventListener("click", (e) => { e.preventDefault(); everyPort = true; say(t("bt01.web.all_ports")); });
	pick?.addEventListener("change", async () => {
		chosen = null;
		const files = await Promise.all([...pick.files].map(async (f) => ({ name: f.name, data: new Uint8Array(await f.arrayBuffer()) })));
		try {
			const s = sortSet(files);
			chosen = { set: micSet(s), name: s.names.spi };
			say(t("bt01.web.picked", { name: chosen.name }), "ok");
		} catch (e) {
			say(t("bt01.web.bad_files", { why: e.message }), "bad");
		}
	});

	// this page's build: its three files, fetched from the site
	async function ours() {
		const files = await Promise.all(urls.map(async (u) => {
			const r = await fetch(u);
			if (!r.ok) throw new Error(`${u}: HTTP ${r.status}`);
			return { name: u.split("/").pop(), data: new Uint8Array(await r.arrayBuffer()) };
		}));
		return micSet(sortSet(files));
	}

	// The mic's log, saved as a file to send in (the mic on, its USB cable in: no keys)
	logBtn?.addEventListener("click", async () => {
		logBtn.disabled = go.disabled = true;
		let stream = null;
		try {
			say(t("bt01.web.choose_port"));
			const port = await serialApi().requestPort(everyPort ? {} : { filters: [MIC.running] });
			stream = await SerialStream.open(port, 115200);
			say(t("bt01.web.connecting"));
			const text = await micLog(stream);
			const a = document.createElement("a");
			a.href = URL.createObjectURL(new Blob([text], { type: "text/plain" }));
			a.download = `bt01-log-${new Date().toISOString().slice(0, 16).replace(/[:T]/g, "-")}.txt`;
			document.body.append(a);
			a.click();
			a.remove();
			setTimeout(() => URL.revokeObjectURL(a.href), 10000);
			say(t("bt01.web.log_saved", { name: a.download }), "ok");
		} catch (e) {
			if (e?.name === "NotFoundError") say(t("bt01.web.log_no_port"), "warn");
			else say(t("bt01.web.log_failed", { why: e?.message || String(e) }), "bad");
		} finally {
			try { await stream?.close(); } catch (e) { /* gone */ }
			logBtn.disabled = go.disabled = false;
		}
	});

	go.addEventListener("click", async () => {
		go.disabled = true;
		bar.hidden = true;
		let stream = null;
		try {
			const set = chosen ? chosen.set : await ours();
			say(t("bt01.web.choose_port"));
			const port = await serialApi().requestPort(everyPort ? {} : { filters: [...MIC.filters, MIC.running] });
			const info = port.getInfo?.() || {};
			const running = info.usbVendorId === MIC.running.usbVendorId && info.usbProductId === MIC.running.usbProductId;
			stream = await SerialStream.open(port, running ? 115200 : MIC.baud);
			say(t("bt01.web.connecting"));
			bar.value = 0;
			let shown = false;
			const progress = (i, n) => {
				if (!shown) { shown = true; bar.hidden = false; say(t("bt01.web.writing")); }
				bar.max = n;
				bar.value = i;
				if (i === n) say(t("bt01.web.finishing"));
			};
			if (running) {
				await usbUpdate(stream, set, { log: (l) => console.info("bt01:", l), onBytes: progress });
				bar.value = bar.max;
				say(t("bt01.web.done_usb"), "ok");
			} else {
				const id = await install(stream, set, { log: (l) => console.info("bt01:", l), onFrame: progress });
				bar.value = bar.max;
				say(t("bt01.web.done", { frames: id.frames }), "ok");
			}
		} catch (e) {
			if (e?.name === "NotFoundError") say(t("bt01.web.no_port"), "warn");
			else say(t("bt01.web.failed", { why: e?.message || String(e) }), "bad");
		} finally {
			try { await stream?.close(); } catch (e) { /* the mic restarted */ }
			go.disabled = false;
		}
	});
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// IAP, a vendor loader's update mode on the programming cable (a board's radios.json flash.update_mode "iap"; the
// DB25-D PRO's, entered with P1 held at power-on, docs/spec/hardware-db25d.md 7). It writes an image to the
// application area: the recovery route when neither a factory console, RadioFoundry nor the BL2's power-on window answers.
// The loader starts what it wrote at a power-on when it begins with the board's BL2 signature
// (flash.bl2, from board.mk BOOT_SIZE and BOOT_SIGNATURE).

import { be32, concat, sleep } from "./bytes.js";
import * as protect from "./protect.js";

export class IapError extends Error {}

// one char per byte (TextDecoder("latin1") is windows-1252 and would change the checksum bytes)
const latin = (b) => {
	let s = "";
	for (let i = 0; i < b.length; i++) s += String.fromCharCode(b[i]);
	return s;
};

const hex8 = (n) => (n >>> 0).toString(16).padStart(8, "0");
// RadioFoundry's application starts with its reset handler (psrclr ie), right after the BL2
export const APP_ENTRY = [0x80, 0xC0, 0x20, 0x70];
const headBytes = (fs) => fs.head.match(/../g).map((x) => parseInt(x, 16));

// The protocol (notes: db25d-iap-protocol.md):
//   banner       the loader prints its state at entry, ending "IAPReady"
//   Erase        "Erase      " + u32 BE address (0) + u32 BE N, N = length / 2048 (integer division)
//                the loader answers its version string at once and "Erase ok" about 1.5 s later
//   pages        N + 1 raw 2048-byte pages (the last one padded with 0xFF), each answered "kyd"
//   ChecksumI    + u32 BE additive sum of every byte sent, about 1.4 s after the last page; the loader then starts
//                the application at once

export const PAGE = 2048;
export const APP_MAX = 0x0310C000 - 0x0300C000;	// the application region ends where the stock data area starts
const ERASE_FROM = 0x0300C000 - 0x03000000;	// the loader's erase starts here, as a program flash offset

// The install image as pages: {n, pages, sum}. The pad byte fills the last page.
export function iapPlan(image, pad = 0xFF) {
	if (!image.length || image.length > APP_MAX) throw new IapError(`the image is ${image.length} bytes; it must be 1 to ${APP_MAX}`);
	const n = Math.floor(image.length / PAGE);
	const pages = [];
	let sum = 0;
	for (let i = 0; i <= n; i++) {
		const p = new Uint8Array(PAGE).fill(pad);
		p.set(image.subarray(i * PAGE, (i + 1) * PAGE));
		for (const b of p) sum = (sum + b) >>> 0;
		pages.push(p);
	}
	return { n, pages, sum };
}

// The loader's read request: "Flash Read " + u32 BE address + u32 BE page count. It answers the version string, the pages
// and ChecksumR. Read only; the page flasher uses one page of it to tell that the loader is the one answering.
export const readPacket = (addr, pages) => concat(new TextEncoder().encode("Flash Read "), be32(addr), be32(pages));

// The NAND pages whose checksums tell one SoC from the other (Iap.whose): the factory block map and the first page of
// the calibration's block and the two after it (where it moves past unusable blocks). cal: the board's calibration
export const socPages = (cal) => [0, ...(cal?.nand != null ? [0, 1, 2].map((k) => cal.nand + k * 0x20000) : [])];

// Whether a print (Iap.whose) can tell its SoC from the other: one calibration page at least holds data, neither erased
// (2048 × 0xFF) nor zero. Page 0 doesn't count: both SoCs may hold the same there
export const telling = (print) => !!print && print.split(".").slice(1).some((s) => s !== hex8(0) && s !== hex8(2048 * 0xFF));
export const erasePacket = (n) => concat(new TextEncoder().encode("Erase      "), be32(0), be32(n));

// What the loader takes: the BL2 (bl2.size bytes, starting with its signature so the loader boots it at
// a normal power-on) and RadioFoundry's application (starting with its reset handler), as the image builder checks
export function checkInstallImage(image, bl2) {
	const { size } = bl2, head = headBytes(bl2);
	if (image.length <= size) throw new IapError("this file holds only the BL2; the install image is the BL2 and the application");
	if (!head.every((b, i) => image[i] === b)) throw new IapError(`this is not an install image for this radio (it does not start with the BL2's ${bl2.head.toUpperCase()})`);
	if (!APP_ENTRY.every((b, i) => image[size + i] === b)) throw new IapError("the application after the BL2 does not start with RadioFoundry's reset handler");
}

// A program memory backup's application area put back through the loader (a backup of the original firmware, or of
// RadioFoundry): it must start with the entry the loader checks at power-on, or the radio would stay in update mode
export function checkRestoreImage(image, bl2) {
	if (image.length <= bl2.size || !headBytes(bl2).every((b, i) => image[i] === b))
		throw new IapError("the backup's application area does not start with an application the loader would start");
}

// The loader writes as far as the image reaches, so the 0xFF tail target() pads on is dropped (rounded up to whole words)
export function trimTail(data) {
	let end = data.length;
	while (end > PAGE && data[end - 1] === 0xFF) end--;
	return data.subarray(0, Math.min(data.length, (end + 3) & ~3));
}

const isBanner = (t) => t.includes("IAPReady");

// The loader's UART runs from a clock that can sit several percent off its nominal 115200, and drift (measured): a
// cable whose receiver tolerates less (CH340) then garbles the replies and loses bytes of the pages. tune() measures the rates a read comes back whole at
// (its page adds up to the loader's checksum) over GRID, shares of the nominal, outward from it, until a run of them has
// a rate that isn't on each side. A rate at the edge of the loader's passes now and then, but at a run's end, where a
// second read drops it, or alone, where the read at the run's middle fails. The run's ends are then found to EDGE_STEP
// and the cable runs at the middle. Each read takes over a second (the loader is busy that long after a page)
const GRID = [0.88, 0.92, 0.96, 1, 1.04, 1.08, 1.12];	// steps under the width of a run (about 5 %, measured)
const TUNE_TIMEOUT = 500, EDGE_STEP = 0.02;
// endRead's "Read" again, how long the loader can stay busy, and how long a read that was never open stays silent (ms)
const READ_AGAIN = 250, READ_BUSY = 3000, READ_SILENT = 800;
// While the page waits for update mode, every HUNT_EVERY-th probe that finds nothing also asks at another GRID rate, for a
// loader too far off to answer at the nominal one
const HUNT_EVERY = 3;
// A page the loader gets only part of: it reports "TimeOut!" about 7 s later, then "ChecksumI" 0 and "Flash operation
// fail!", and waits for a new Erase. A write that fails starts again from Erase, up to WRITE_TRIES runs in all
const WRITE_TRIES = 3, RESET_WAIT = 12000;
const LOADER_ERROR = /TimeOut|fail/;
// A page's acknowledgement is short ("kyd", or "Write" from some loaders): a longer reply is the loader's error,
// even where it arrived too garbled to read. Its reset message is longer than RESET_BYTES
const ACK_MAX = 8, RESET_BYTES = 30;
// The erase's end, "Erase ok", read with at most ERASED_MISS bytes garbled
const ERASED = "Erase ok", ERASED_MISS = 2;
const erased = (t) => {
	for (let i = 0; i + ERASED.length <= t.length; i++) {
		let miss = 0;
		for (let j = 0; j < ERASED.length && miss <= ERASED_MISS; j++) if (t[i + j] !== ERASED[j]) miss++;
		if (miss <= ERASED_MISS) return true;
	}
	return false;
};
const VERSION = /Read_\w+_V\d+\.\d+[A-Z]?/;
// Fewer bytes than this, matching nothing, are line noise rather than a garbled reply
const NOISE = 8;

export class Iap {
	// bl2: the board's flash.bl2, which every image the loader takes starts with
	// protect: the board's protected regions (board.toml [[flash.protect]]); a write whose erase reaches one is refused
	constructor(stream, { log = () => {}, bl2 = null, protect = [] } = {}) {
		this.s = stream;
		this.log = log;
		this.bl2 = bl2;
		this.protect = protect || [];
	}

	text() { return latin(this.s.buf); }

	// Everything received until done(text) holds and `quiet` ms pass with nothing more, or `timeout` ms in all
	async until(done, timeout, quiet = 150) {
		const t0 = Date.now();
		let last = Date.now(), n = this.s.buf.length;
		for (;;) {
			// a cable pulled out answers nothing more: said at once, not after the timeout
			if (this.s.lost) throw new DOMException("The device has been lost.", "NetworkError");
			const now = Date.now();
			if (this.s.buf.length !== n) {
				n = this.s.buf.length;
				last = now;
			} else if ((done(this.text()) && now - last > quiet) || now - t0 > timeout) return this.text();
			await sleep(2);
		}
	}

	// Is the loader's update mode on the cable now (a radio whose application is missing or incomplete stays in it at
	// every power-on)? Asks for one page of a read, which changes nothing, and never sends Erase. Returns {version, sum}
	// when the loader answers (version null when only the banner or the checksum was seen; sum the page's ChecksumR), else
	// null. Outside update mode the radio replies to the same request on the cable with
	// "Read_2M_", no loader version, then its version string (hardware-db25d.md 7). That returns
	// {version: null, stock: text}, the reply as text, which still changes nothing; the radio then shows
	// "Flash Read" and waits for the read to go on until it is switched off and on.
	// all: end that read too ({version: null, stock: text, sum}), so it answers the next request.
	// A reply that arrives garbled (a page that doesn't add up to its checksum too) is the loader at another rate: the probe
	// tunes the cable to it (tune) and asks again. Where no rate reads a page whole, a version string that came whole is
	// enough: {version, sum: null}. Only then: a cable that reads the loader whole stays at the nominal rate.
	// hunt: a probe that finds nothing now and then also asks at another rate (HUNT_EVERY), for a loader too far off to
	// answer at all, from the nominal rate or from one measured before (the other SoC's loader, a clock that drifted)
	async probe(timeout = 1500, addr = 0, { all = false, hunt = false } = {}) {
		return this.atRate(async () => {
			let r = await this.ask(timeout, addr, { all });
			if (r?.garbled && !this.s.iapNoRate && await this.tune()) r = await this.ask(timeout, addr, { all });
			else if (!r && hunt && this.s.setBaud && ++this.s.iapMisses % HUNT_EVERY === 0) {
				// the nominal rate first: only a rate measured before takes the cable off it
				const at = this.s.baud;
				const far = [1, ...GRID.filter((f) => f !== 1)].map((f) => Math.round(this.s.iapHome * f)).filter((b) => Math.abs(b / at - 1) > EDGE_STEP);
				await this.s.setBaud(far[(this.s.iapMisses / HUNT_EVERY - 1) % far.length]);
				const heard = await this.ask(TUNE_TIMEOUT, addr, { all: true });
				await this.s.setBaud(at);
				if (heard?.stock) r = heard;	// the normal firmware, at its own rate
				else if (heard && !this.s.iapNoRate && await this.tune()) r = await this.ask(timeout, addr, { all });
			}
			// a loader that answered but whose page never read whole at any rate is update mode all the same, without a sum
			if (r?.garbled) return r.version ? { version: r.version, sum: null } : null;
			return r;
		});
	}

	// One probe at the cable's rate, as probe() describes; {garbled: true} for bytes that are neither
	async ask(timeout, addr, { all }) {
		this.s.clear();
		await this.s.write(readPacket(addr, 1));
		const loader = /Read_\w+_V\d+\.\d+[A-Z]?|ChecksumR|IAPReady/, stock = /Read_\w+_\0/;
		const seen = (t) => loader.test(t) || stock.test(t);
		// a reply of some length that matches neither ends at its first quiet gap, not at the timeout
		const text = await this.until((t) => seen(t) || t.length >= 20, timeout);
		if (!seen(text)) {
			if (!text.length) return null;
			await this.closeRead();
			// a few bytes are line noise (a radio switched off or on), not a reply
			return text.length < NOISE ? null : { garbled: true };
		}
		this.s.clear();
		if (!loader.test(text)) return all ? { version: null, stock: text, sum: await this.endRead(timeout) } : { version: null, stock: text };
		const v = VERSION.exec(text);
		// the loader then waits for one "Read" per page and one for the checksum; a read left open makes the next Erase
		// fail ("Flash operation fail!"), so the probe ends it before anything else is sent
		const read = v && !/IAPReady/.test(text);
		const sum = read ? await this.endRead(timeout) : null;
		// the checksum or the banner without the version, or a page that doesn't add up to its checksum: garbled
		if (!v) {
			await this.closeRead();
			return { garbled: true };
		}
		if (read && sum === null) return { garbled: true, version: v[0], sum: null };
		return { version: v[0], sum };
	}

	// End a read whose reply came garbled: the loader still waits for its "Read"s and takes the next request for one
	async closeRead() {
		await this.endRead(TUNE_TIMEOUT, { quiet: true });
		this.s.clear();
	}

	// Run fn with the cable at the loader's rate (the stream's iapRate, which tune() found), and back at the cable's own
	// after: the rest of the page talks to the application, the console and the stub at the nominal rate. Nested calls
	// switch once
	async atRate(fn) {
		const s = this.s;
		if (!s.setBaud) return fn();
		const outer = !s.iapDepth;
		s.iapDepth = (s.iapDepth || 0) + 1;
		try {
			if (outer) {
				s.iapHome ||= s.baud || 115200;
				s.iapMisses ||= 0;
				if (s.iapRate && s.baud !== s.iapRate) await s.setBaud(s.iapRate);
			}
			return await fn();
		} finally {
			s.iapDepth--;
			if (outer && !s.lost && !s.fault && s.baud !== s.iapHome) await s.setBaud(s.iapHome).catch(() => {});
		}
	}

	// Find the rate the loader's UART runs at (GRID): the middle of the run of rates a read comes back whole at.
	// The stream keeps it (iapRate) for every later call on this cable. Returns the rate, or null when no rate stayed
	// whole (the cable then stays at the rate it had). It takes 10-15 s: onTune(true) and onTune(false) around it let
	// the page say so
	async tune({ signal } = {}) {
		if (!this.s.setBaud) return null;
		this.onTune?.(true);
		try {
			const { rate, heard } = await this.measure(signal);
			// a loader that answered at some rate but never whole: the probe doesn't measure again (a failed write run does).
			// Nothing heard at all is no loader on the cable yet, which a later probe may find
			this.s.iapNoRate = !rate && heard;
			return rate;
		} finally {
			this.onTune?.(false);
		}
	}

	async measure(signal) {
		const s = this.s;
		const home = s.iapHome || s.baud || 115200, was = s.baud;
		let heard = false;
		const whole = async (rate) => {
			if (signal?.aborted) throw new IapError("stopped");
			if (s.baud !== rate) await s.setBaud(rate);
			const r = await this.ask(TUNE_TIMEOUT, 0, { all: true });
			heard ||= !!r?.version;
			return !!r?.version && r.sum !== null;
		};
		const rates = GRID.map((f) => Math.round(home * f)), ok = rates.map(() => undefined);
		// GRID outward from the nominal rate, until a run of whole reads has a rate that wasn't on each side
		const order = rates.map((_, i) => i).sort((x, y) => Math.abs(GRID[x] - 1) - Math.abs(GRID[y] - 1));
		const bounded = () => {
			for (let i = 0; i < rates.length; i++) {
				if (ok[i] !== true || ok[i - 1] === true) continue;
				let j = i;
				while (ok[j + 1] === true) j++;
				if (ok[i - 1] !== undefined || i === 0) if (ok[j + 1] !== undefined || j === rates.length - 1) return [i, j];
			}
			return null;
		};
		// each edge halved down to EDGE_STEP between the last rate that read whole and the first that didn't
		const edge = async (good, bad) => {
			while (Math.abs(bad - good) > good * EDGE_STEP) {
				const mid = Math.round((good + bad) / 2);
				if (await whole(mid)) good = mid;
				else bad = mid;
			}
			return good;
		};
		for (const k of order) {
			ok[k] = await whole(rates[k]);
			let run = bounded();
			while (run) {
				let [a, b] = run;
				// a run's ends read again: a rate the loader passes only now and then drops out
				while (a < b && !(await whole(rates[a]))) ok[a++] = false;
				while (b > a && !(await whole(rates[b]))) ok[b--] = false;
				const lo = a > 0 ? await edge(rates[a], rates[a - 1]) : rates[a];
				const hi = b < rates.length - 1 ? await edge(rates[b], rates[b + 1]) : rates[b];
				const rate = Math.round((lo + hi) / 2);
				if (await whole(rate)) {
					s.iapRate = rate;
					this.log(`update mode answers whole from ${lo} to ${hi} baud: the cable runs at ${rate}`);
					return { rate, heard };
				}
				// its middle didn't read whole: a rate that passed by luck; the sweep goes on without it
				for (let i = a; i <= b; i++) ok[i] = false;
				run = bounded();
			}
		}
		if (s.baud !== was) await s.setBaud(was);
		this.log("update mode: no rate stayed whole");
		return { rate: null, heard };
	}


	// Ask for the probe's one page and its checksum (the loader then says IAPReady again). Returns the ChecksumR value,
	// or null when it did not come whole.
	// The loader takes no "Read" while it is busy: for a moment after its version, and about a second after the page
	// (measured), and a second SoC's bytes go through the first, which can lose one. So "Read" goes again every
	// READ_AGAIN ms until the checksum comes or `timeout` + READ_BUSY ms pass; with no read open the loader ignores it.
	// quiet: stop when nothing at all comes in READ_SILENT ms (no read was open)
	async endRead(timeout, { quiet = false } = {}) {
		const READ = new TextEncoder().encode("Read");
		const done = (t) => /ChecksumR[\s\S]{4}/.test(t);
		this.s.clear();
		const t0 = Date.now(), end = t0 + timeout + READ_BUSY;
		while (!done(this.text()) && Date.now() < end) {
			if (quiet && !this.s.buf.length && Date.now() - t0 > READ_SILENT) return null;
			await this.s.write(READ);
			await this.until(done, READ_AGAIN, 50);
		}
		const text = await this.until(() => true, 300, 100);	// the "IAPReady" after the checksum
		this.s.clear();
		const k = text.indexOf("ChecksumR");
		if (k < 0 || text.length < k + 13) return null;
		const sum = ((text.charCodeAt(k + 9) << 24) | (text.charCodeAt(k + 10) << 16) | (text.charCodeAt(k + 11) << 8) | text.charCodeAt(k + 12)) >>> 0;
		// the page came before it: a page of another length, or whose bytes don't add up to it, arrived garbled
		if (k !== PAGE) return null;
		let mine = 0;
		for (let i = 0; i < PAGE; i++) mine = (mine + text.charCodeAt(i)) >>> 0;
		return mine === sum ? sum : null;
	}

	// Which SoC's loader answers, on a radio with two (each has its own NAND, read through its own loader): the checksums of
	// a few NAND pages that differ between any two radios' SoCs (the factory block map, the calibration's blocks).
	// Outside update mode the same read returns the main SoC's NAND, so the radio's main SoC is known before any write.
	// A string to compare, or null when a read did not answer
	async whose(pages, timeout = 1500) {
		return this.atRate(async () => {
			const sums = [];
			for (const a of pages) {
				const r = await this.probe(timeout, a, { all: true });
				if (!r || r.sum === null) return null;
				sums.push(hex8(r.sum));
			}
			return sums.join(".");
		});
	}

	// Listen for the banner the loader prints when it starts in update mode
	async waitBanner(timeout, { signal } = {}) {
		this.s.clear();
		const until = Date.now() + timeout;
		while (Date.now() < until) {
			if (signal?.aborted) throw new IapError("stopped");
			if (isBanner(this.text())) {
				await this.until(() => false, 400);	// the rest of the banner
				this.s.clear();
				return;
			}
			// bytes but no banner: the banner garbled by a loader at another rate, which the probe tunes to
			if (this.s.buf.length >= 8 && this.s.setBaud) {
				await this.until(() => true, 1000, 300);
				if (!isBanner(this.text())) {
					if ((await this.probe(TUNE_TIMEOUT))?.version) return;
					this.s.clear();
				}
				continue;
			}
			if (this.s.buf.length > 4096) this.s.take(this.s.buf.length - 64);
			await sleep(20);
		}
		throw Object.assign(new IapError("the radio did not report update mode"), { code: "no-update-mode" });
	}

	// The factory route waits for a loader the same way whatever its protocol (bfloader.js listen): here, its banner
	listen(timeout, opts) {
		return this.waitBanner(timeout, opts);
	}

	// Erase and write `image`. onPage(i, total). Returns the checksum the radio reported (it matches ours or this throws).
	// restore: the image is a backup's application area (checkRestoreImage), not an install image.
	// The cable runs at the loader's rate where a garbled reply made the page measure it (tune), else at the nominal one.
	// Any short reply after a page acknowledges it, garbled or not (ACK_MAX):
	// the loader answers only once it has the whole page, and the checksum at the end covers every byte it took. A run that
	// fails (a page left unanswered, the loader's error, a checksum that differs) waits for the loader to start over, tunes
	// again and, once the loader answers a read, repeats from the Erase, WRITE_TRIES runs in all
	async write(image, { onPage = () => {}, onPhase = () => {}, signal, eraseTimeout = 60000, pageTimeout = 10000, restore = false, tries = WRITE_TRIES, resetWait = RESET_WAIT } = {}) {
		if (!this.bl2) throw new IapError("this radio has no BL2: the loader would not start the image");
		(restore ? checkRestoreImage : checkInstallImage)(image, this.bl2);
		const plan = iapPlan(image);
		// the loader erases n + 1 pages from the application's start: no carving there, so a protected one refuses it
		try {
			protect.check(this.protect, "progmem", ERASE_FROM, ERASE_FROM + plan.pages.length * PAGE, "let the loader erase");
		} catch (e) {
			throw new IapError(e.message);
		}
		return this.atRate(async () => {
			for (let k = 1; ; k++) {
				try {
					return await this.writeOnce(plan, { onPage, onPhase, signal, eraseTimeout, pageTimeout });
				} catch (e) {
					if (!(e instanceof IapError) || e.final || e.message === "stopped" || k >= tries || this.s.lost) throw e;
					this.log(`update mode write, run ${k}: ${e.message} Starting again from the erase.`);
					// the loader's last word as it starts over (its "fail", or that much of it garbled)
					await this.until((t) => /fail/.test(t) || t.length >= RESET_BYTES, resetWait, 300);
					this.s.clear();
					this.s.iapRate = 0;
					await this.tune({ signal });
					// nothing goes to a radio whose loader doesn't answer a read (one that started the application, or was switched
					// off); garbled is an answer, from a loader whose rate this cable can't follow
					const r = await this.ask(TUNE_TIMEOUT, 0, { all: true });
					if (!r?.version && !r?.garbled) throw e;
				}
			}
		});
	}

	async writeOnce({ n, pages, sum }, { onPage, onPhase, signal, eraseTimeout, pageTimeout }) {
		onPhase("erase");
		this.s.clear();
		await this.s.write(erasePacket(n));
		// the loader answers its version at once and "Erase ok" when the erase ends, over a second later
		const er = await this.until((t) => erased(t) || LOADER_ERROR.test(t), eraseTimeout, 150);
		if (LOADER_ERROR.test(er) || !erased(er)) throw new IapError("the radio did not confirm the erase.");
		onPhase("write");
		let sent = 0, reply = "";
		const theirs = (t) => {
			const k = t.indexOf("ChecksumI");
			if (k >= 0 && t.length >= k + 13) return ((t.charCodeAt(k + 9) << 24) | (t.charCodeAt(k + 10) << 16) | (t.charCodeAt(k + 11) << 8) | t.charCodeAt(k + 12)) >>> 0;
			return null;
		};
		// our sum anywhere in the reply: the checksum arrived whole even where its label did not
		const ours = (t) => t.includes(latin(be32(sent)));
		for (let i = 0; i < pages.length; i++) {
			if (signal?.aborted) throw new IapError("stopped");
			this.s.clear();
			await this.s.write(pages[i]);
			for (const b of pages[i]) sent = (sent + b) >>> 0;
			const last = i === pages.length - 1;
			// after the last page wait for the checksum itself: the new application starts right after it and may talk
			reply = await this.until(last ? (t) => theirs(t) !== null || ours(t) || LOADER_ERROR.test(t) : (t) => t.length > 0, pageTimeout, 50);
			onPage(i + 1, pages.length);
			if (last) break;
			// nothing at all: switched off, or bytes of the page lost on the cable
			if (!reply.length) throw new IapError(`the radio stopped answering at part ${i + 1} of the write.`);
			if (LOADER_ERROR.test(reply) || reply.length > ACK_MAX) throw new IapError(`the radio reported an error at part ${i + 1} of the write.`);
		}
		if (sent !== sum) throw Object.assign(new IapError("internal checksum error"), { final: true });
		const got = theirs(reply);
		if (!LOADER_ERROR.test(reply) && (got === sent || ours(reply))) return sent;
		if (LOADER_ERROR.test(reply)) throw new IapError("the radio reported an error after the last page.");
		if (got === null) throw new IapError("the radio did not report a checksum after the last page.");
		throw new IapError(`the radio's checksum 0x${hex8(got)} does not match the file's 0x${hex8(sent)}.`);
	}
}

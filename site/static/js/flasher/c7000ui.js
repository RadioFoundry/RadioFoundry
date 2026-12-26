// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The flasher's steps for the HR_C7000 radios, which install through the C7 stub over the
// programming cable instead of a bootloader (stub.js, c7000.js):
//
//   connect   choose the cable; the page finds what answers: a stub left running, RadioFoundry (which hands over to the stub, no
//             buttons), or nothing, and then asks for the radio to be switched off and on to meet its boot ROM
//   check     back up the program memory (and the data memory), find out what the radio runs, decide the codec
//   write     write only the sectors that differ, each read back by CRC; the first sector last
//   done      restart the radio and ask RadioFoundry on it for its version and codec
//
// Redundancy, in order: the boot ROM is in the chip and the bootloader is never written (on a board the boot ROM starts
// directly only its flag sector, last), so the radio can always be loaded again; before a first install the whole
// program memory is read, kept in this browser and saved as a download; the codec slot is kept in this browser before anything is written; every sector is checked by CRC after
// it is written, and a second pass checks them all; a failed or interrupted install is resumed by running it again
// (only what still differs is written).

import { h, t, HOME, notice, button, panel, progressBar, logBox, download, filePicker, localTime, partNames, spinner, keyedError } from "./dom.js";
import { hex, sha256, sleep, u32le } from "./bytes.js";
import { SerialStream, Link, CableError, probe, parseFrames, serialSupported, choosePort, knownRadioPort, grantedPorts, returnedPorts, CABLES } from "./link.js";
import { CABLE_UARTS, OK, Stub, stubImages, univForBoard, StubError, DONE_LED, MEM, RX2_F, ROM_REPEAT, SECTOR, hasRomFlag, keepWriting, romFlagSector } from "./stub.js";
import * as c7 from "./c7000.js";
import { nandSize } from "./nandparts.js";
import { openVendorFile, describe as describeVendorFile, analysisCandidate, whyNot } from "./vendorfile.js";
import { pickProblem } from "./explain.js";
import { upgradeSlot } from "./c7000v1.js";
import { radioTop, hasNoScreen, offKey } from "./radiotop.js";
import { putBlob, getBlob } from "./codecsave.js";
import { makeBundle, describeFirmware, bundleName } from "./backup.js";
import { register } from "./backends.js";
import { makeStockRoutes, variantVerdict, noCodecNotice } from "./iapui.js";
import { confirmNoCodec } from "./nocodec.js";
import { acceptVariant } from "./variantdialogs.js";
import { versionText, writable } from "./variant.js";
import { Usmart, stockVersion, stockName } from "./usmart.js";
import { Iap, socPages, checkInstallImage } from "./iap.js";
import { BfLoader } from "./bfloader.js";
import { errorNotice, reportLine, reportButton } from "../report.js";
import * as diag from "../diag.js";
import { fromSerialInfo, isCh340, isRadioUsb } from "./adapter.js";
import * as crumbs from "./trail.js";
import { stampedImage } from "./stamp.js";

const CH340 = 0x1A86;
const ROM_WAIT = 180000;		// how long the page listens for the boot ROM per try
// how long the page goes on listening once the radio restarted during a load: a radio switched off can greet on power
// it draws through some cables, and restarts at the load (#1802), until the user switches it on
export const connectLimits = { restartWait: 60000 };
const BOOT_MS = 9000;			// a soft reset to RadioFoundry answering its debug link (bench 2026-10-15: 8-9 s)
// the user switching the radio off and on after an update mode install, then its boot. cycle: nothing heard until then, and
// the page goes on asking; heard: how long a radio that made itself heard has to answer after that
export const doneLimits = { cycle: 180000, heard: 20000, reopen: 1000 };

let ctx = null;				// from app.js: {S, next, render, fb, flashStarted, flashFinished, flashMark, errorText, analysisOffer,
					// problemNotice, failureNotice, stubJson, toSecond, stepName}; next and back know the
					// stages of a radio with a second chip (chainNext)
const S = () => ctx.S;
const C = () => ctx.fb().c7000;
const boardId = () => S().radio.flash.board;
const store = (what, board = boardId()) => `c7000-${what}-${board}`;

// What a board's radios.json flash data adds (iapui.js): stock_console, the stub started through the stock firmware's
// debug console (usmart.js); update_mode, the radio's own factory update mode, by protocol: the way in when nothing
// else answers or the boot ROM load fails
let routes = null;
const flash = () => S().radio.flash;
// The radio's data memory, from its board profile: the SPI NOR data flash (q128), or an SPI NAND (nand) on the same bus.
// Where the factory calibration sits is the profile's too (board.toml [flash.stub] calibration): a page of the data
// flash's stock codeplug area ({area, page_id}), or two 4 KB copies, in the program memory and the NAND ({progmem,
// nand, magic})
const dataMem = () => (C().boards[boardId()].data_flash === false ? "nand" : "q128");
const calLayout = () => C().boards[boardId()].calibration || null;
const hasCal = () => !!calLayout();
const FIND_MS = 20000;	// the longest the connect step searches before it says nothing answered
const CONSOLES = { usmart: Usmart };	// flash.stock_console: the console's protocol
const stockRadio = () => !!CONSOLES[flash().stock_console];
// flash.update_mode: iap, a vendor IAP loader (iap.js) that a radio without a complete application stays in at every
// power-on (stuck), so the page looks for it when nothing else answers; baofeng, the Baofeng updater (bfloader.js),
// entered only with the keys held, which erases the whole application area. Neither loader is ever written.
const LOADERS = {
	iap: { stuck: true, make: (c) => new Iap(c.stream, { log: (l) => c.log.add(l), bl2: flash().bl2,
		protect: C().boards[boardId()].protect }) },
	baofeng: { stuck: false, make: (c) => new BfLoader(c.stream, { log: (l) => c.log.add(l), id: C().boards[boardId()].bootloader_id,
		appMax: C().app_end - C().app_start, appStart: C().app_start, protect: C().boards[boardId()].protect }) },
};
const updateMode = () => !!LOADERS[flash().update_mode];
const stuckMode = () => !!LOADERS[flash().update_mode]?.stuck;
const iap = (c) => LOADERS[flash().update_mode].make(c);
// whether the chip the cable reaches has a status LED the stub drives (its LED pins 255, 255: none), and the radio's
// steps describe it (flash.led_hints false: the screen only)
const hasLed = () => flash().led_hints !== false && Object.values(ledFor(C(), boardId())).some((p) => p !== 255);
// A second SoC with no cable of its own (stub_board.bridge, a board's flash.second): reached through the stub on the
// first (PASS, docs/spec/rx2-link.md 4.2), whose board the radio entry names (flash.via)
const bridged = () => !!C().boards[boardId()].stub_board?.bridge;
const answersAs = () => (bridged() ? ctx.fb().boards[S().radio.flash.via] : S().board).debuglink_names;
const BRIDGE_ROM_WAIT = 70000;		// the second SoC's BL2 offers for about a minute
const BRIDGE_LISTEN_MS = 800;		// its BL2 greets more often than this; a stub left from an earlier run is silent
// A radio's own update-mode texts where en.json has them (flash.help.s.iap_<radio id>: what its screen shows), else
// the common ones. A second SoC's are its radio's
const iapSuffix = (radio) => {
	const id = radio.second_of || radio.id;
	return t(`flash.help.s.iap_${id}`) !== `flash.help.s.iap_${id}` ? `_${id}` : "";
};
const progSize = () => c7.totalSize(C(), boardId());
const viaIap = () => session().how === "iap";
// What the radio's screen shows while the stub runs: RadioFoundry's loader screen, whatever the original firmware last drew, or
// nothing after a boot ROM load
// A radio without a display: what the page tells the user to look at can't be its screen
const noScreen = () => hasNoScreen(S().radio);
// A second SoC is reached through the first's stub, which RadioFoundry on the first started: the screen (the first's)
// shows its loader screen whatever reached the second
const screenNow = () => {
	const how = session().how;
	return bridged() && how !== "iap" && how !== "usmart" ? "loader" : ({ rfoundry: "loader", usmart: "any" })[how] || "off";
};

export function init(context) {
	ctx = { ...context, next: () => chainNext(context), back: (n = 1) => chainBack(context, n) };
	routes = makeStockRoutes({ S, ctx, C, boardId, session, busy: (on) => { holdBack(on); return busy(on); }, loader: iap, fill: (el, ...p) => fill(el, ...p), stubImage: boardStub,
		cableBanner: () => cableBanner(), reopen: async () => { await dropC7(); return openCable(); } });
}

// The factory update mode route of a radio (radios.json flash.update_mode), or null: its protocol, and what the install
// needs for the codec, since nothing can be read from the radio that way: "file", the radio's stock firmware file (a
// profile of the board names one), else "backup", a program memory backup of the radio (or a slot this browser kept).
// fb: the site's own data, not a practice radio's (whose made-up profile has no file)
export function factoryRoute(radio, fb) {
	const kind = LOADERS[radio?.flash.update_mode];
	if (!kind) return null;
	const file = !!fb.c7000 && c7.profilesFor(fb.c7000, radio.flash.board).some((p) => p.stock_file);
	return { protocol: radio.flash.update_mode, stuck: kind.stuck, needs: file ? "file" : "backup" };
}

// Radios the page flashes this way
export const isC7000 = (radio, fb) => radio?.flash.backend === "c7000-stub" && !!fb.c7000?.boards[radio.flash.board];

// The universal stub image, loaded once (data/c7000-stub.json), with this board's pins in its parameter block
let images = null;
async function stubs() {
	if (!images) images = stubImages(await ctx.stubJson());
	return images;
}
// A board's status LED pins (its stub profile, from pins.h), else the stub's own
export const ledFor = (c, board) => c.boards[board]?.stub_board?.led || c.led;
// The stub image sent to a board's radio: its LED pins in the parameter block, so the stub never drives another pin,
// not even before CONFIG (and a SoC of a radio with two: its UART, latch and key)
export const stubFor = (c, board, image) => univForBoard(image, ledFor(c, board), c.boards[board]?.stub_board);
const boardLed = () => ledFor(C(), boardId());
const boardStub = async () => stubFor(C(), boardId(), (await stubs()).image);

// Keep the computer awake and warn before the page is closed while the radio is being read or written
let wake = null;
const leaving = (e) => { e.preventDefault(); e.returnValue = ""; };
// The nav bar's Back while a write runs: a step drawn behind the write could start a second one
// (nor between two receivers written in update mode)
const holdBack = (on) => { if (S().navBack) S().navBack.disabled = on || !!S().c7?.oneWritten; };

async function busy(on) {
	// a write under way holds the browser's Back button even while no bar moves (an erase that reports nothing until
	// it ends): a Back then left a write running behind a fresh step, whose Install started a second one
	S().writing = !!on;
	if (on) {
		window.addEventListener("beforeunload", leaving);
		try { wake ||= await navigator.wakeLock?.request("screen"); } catch (e) { /* not offered */ }
	} else {
		window.removeEventListener("beforeunload", leaving);
		const held = wake;
		wake = null;
		try { await held?.release(); } catch (e) { /* gone */ }
	}
}

function session() {
	return (S().c7 ||= { stream: null, stub: null, how: null, rfoundry: null, progmem: null, q128: null, slot: null, analysis: null,
		decision: null, fileCodec: null, backupSaved: false, rate: null, log: logBox() });
}

// ---------------------------------------------------------------------------------------------------------------
// A radio with a second chip (flash.second) whose image came with the radio's (S.firmware.second): both are installed
// in the write step, one after the other, with nothing to select in between. S.chain = {stage, first, firstCodec}:
//   write    the radio's own chip is written (the step as on any radio); its stub stays
//   connect, check, write2   the second chip, now the radio on the page (ctx.toSecond): reached through the first chip's
//            stub (PASS), its codec slot read and decided, written. Nothing asks: a second chip that runs RadioFoundry is
//            not backed up, and one that doesn't is backed up as the user chose for the radio's own chip (S.chain.want),
//            without its data memory (the radio's channels and settings are the first chip's). Then the second chip
//            restarts, the first chip's stub takes the cable back and restarts it
//   done     the done step: the first chip says what it runs and whether the second answers it; first = that
// The steps' own ways on and back (ctx.next, ctx.back) move through the stages while the write step shows.
const CHAIN = ["write", "connect", "check", "write2", "done"];
// [red, green, ms] steps, repeated: the LEDs in turn at 2 Hz
const ALT_LED = [[255, 0, 250], [0, 255, 250]];
// one receiver of two written, the other one not yet: over the cable (S.chain) or in update mode (iapui.js iapBothView)
const pastFirst = () => !!S().chain && S().chain.stage !== "write";
const halfInstalled = () => pastFirst() || !!S().c7?.oneWritten;
const inChain = (...stages) => !!S().chain && ctx.stepName?.() === "write" && stages.includes(S().chain.stage);
// the second chip's part of a chain: nothing waits for a click that the page can decide
const secondPart = () => !!S().radio.second_of && !!S().chain;

function chainNext(base) {
	const ch = S().chain;
	if (!ch || base.stepName?.() !== "write") return base.next();
	ch.stage = CHAIN[CHAIN.indexOf(ch.stage) + 1];
	if (ch.stage === "done") return base.next();
	base.render();
}

// n steps back: within the second chip's stages no further than its connect stage
function chainBack(base, n) {
	const ch = S().chain;
	if (ch && base.stepName?.() === "write" && ["check", "write2"].includes(ch.stage)) ch.stage = CHAIN[Math.max(CHAIN.indexOf("connect"), CHAIN.indexOf(ch.stage) - n)];
	else S().step -= n;
	base.render();
}

// The chain starts over whenever the radio's own write step is drawn: with a second image there is one
function chainStart() {
	if (S().radio.second_of || (S().chain && S().chain.stage !== "write")) return;
	S().chain = flash().second && S().firmware?.second ? { stage: "write", first: null } : null;
}

// The radio's own chip is written: the second chip takes its place on the page, with the same cable, reached through the
// first chip's stub (main), which stays until the end
function chainToSecond(c) {
	if (!ctx.toSecond()) return ctx.render();
	S().chain.firstCodec = c.decision?.mode !== "none";
	// the backup the user chose for the radio's own chip, for the second one's (checkView)
	const w = S().c7want || {};
	S().chain.want = { progmem: !!w.progmem && !c.skippedFirmware, cal: !!w.cal || !!w.q128, q128: false };
	S().c7 = { stream: c.stream, stub: null, main: c.stub, how: null, rfoundry: null, progmem: null, q128: null, slot: null, analysis: null, decision: null,
		fileCodec: null, backupSaved: false, rate: null, log: c.log, portInfo: c.portInfo };
	S().c7want = null;	// checkView takes the second chip's from S.chain.want
	S().chain.stage = "connect";
	ctx.render();
}

// A radio with a second chip, in its write step and the done step: one card for the whole install. The radio's own
// blocks, what happens in between (its restart, the way to the second chip), the second chip's blocks, then the end.
// left: the stage's own content, drawn in its place. null outside a chain. first(text), second(text): the done step's
// results for the two chips
function chainSlots(left) {
	const ch = S().chain;
	if (!ch || !(inChain(...CHAIN) || (ch.stage === "done" && ctx.stepName?.() === "done"))) return null;
	const at = CHAIN.indexOf(ch.stage);
	const first = S().first || { radio: S().radio, firmware: S().firmware };
	const maps = ch.maps || {};
	const kb = (fw) => `${fw.source} (${Math.round(fw.image.length / 1024)} KB)`;
	const head = (title, text) => {
		const note = h("span", { class: "small muted" }, text);
		return { el: h("h3", { class: "chain-head" }, title, " ", note), note };
	};
	const a = head(t("flash.second.part.first"), at === 0 ? kb(first.firmware) : !ch.first ? t("flash.second.part.first_written")
		: t(ch.first.good === false ? "flash.second.part.first_bad" : "flash.second.part.first_done", { git: ch.first.git || "" }));
	const b = head(t("flash.second.part.second"), at < 1 ? kb(first.firmware.second) : t(ch.stage === "done" && S().c7?.byHand ? "flash.c7.write.verified" : `flash.second.part.second_${ch.stage}`));
	const el = h("div", { class: "chain-parts" },
		ch.stage === "done" ? null : h("p", {}, t("flash.second.part.intro")),
		a.el, at === 0 ? left : maps.a?.el,
		at >= 1 && at <= 2 ? left : null,
		b.el, at === 3 ? left : maps.b?.el,
		at === 4 ? left : null);
	el.first = (text) => { a.note.textContent = text; };
	el.second = (text) => { b.note.textContent = text; };
	return el;
}

// The first SoC's stub takes the cable back from the second (PASS ends). Nothing restarts: restartAll does that. False
// when it didn't answer
async function endPass() {
	const c = S().c7;
	if (!c?.passing) return true;
	c.passing = false;
	const main = c.main || new Stub(c.stream, { log: (l) => c.log.add(l) });
	try {
		if (await main.passExit()) {
			c.stuck = 0;
			return true;
		}
		c.passing = true;	// it may still be on: whoever asks next ends it first
		return false;
	} catch (e) {
		return false;	// the cable is gone
	}
}

const NO_CABLE_BACK = "the first chip's loader did not take the cable back. Leave the radio on, check the cable, then try again";

// The page was left while the second SoC (board: its id) was in its loader: stub is the second's, and the first's still
// passes the cable. The first's stub (main, when the page has it) takes the cable back and is resolved. A second SoC with
// complete firmware is started first, since nothing reaches it afterwards; one without stays in its loader, where the
// install of both finds it (passThrough)
async function backToFirst(c, stub, board, main = mkStub()) {
	if (c.second !== "stopped") c.second = "unknown";
	c.passing = true;
	await stub.passRate();	// a fresh stream starts at 115200: back to the UARTs' rate
	stub.romEntry = romEntry(C(), board);
	const complete = await stub.committed(C().app_start);
	if (!complete) c.second = "stopped";	// known, also when the cable doesn't come back
	if (complete) await stub.restartFirmware(C().app_start);
	c.log.add(`the second chip was still in its loader${complete ? ": restarted" : ", without complete firmware"}`);
	if (!(await endPass()) || !(await main.attach({ retries: main.retries }))) throw new StubError(NO_CABLE_BACK);
	c.second = complete ? "complete" : "stopped";
	S().secondOurs = true;
	return main;
}

// A restart of the first SoC needs to know the second one: which board that is, or null (one chip, or the page works on
// the second one itself)
const otherChip = () => (bridged() ? null : flash().second?.board || null);

// What the second SoC holds, asked through a short pass of the first one's loader (main), into c.second: "complete" (its
// RadioFoundry answers, or its loader read complete firmware and restarted it), "stopped" (its loader read none), or
// "unknown": anything else, silence and a damaged or lost answer included, unless it was read as stopped before. c.second is good for this connection only
async function askSecond(c, main) {
	const board = otherChip(), bridge = C().boards[board].stub_board.bridge;
	const here = () => { if (!c.stream) throw new StubError("the cable was closed"); };
	let done = false;
	if (c.second !== "stopped") c.second = "unknown";
	c.main = main;		// ends the pass, also when the user leaves meanwhile (dropC7)
	try {
		for (let k = 0; k < 2 && !done; k++) {
			here();
			c.passing = true;
			try {
				await main.passTo(bridge, { ask: true });
				here();
				const runs = await main.secondRuns(BRIDGE_LISTEN_MS);
				if (runs) {
					c.second = "complete";
					S().secondOurs = done = true;
				}
				else if (runs === null) k = 2;		// its BL2 waits for a loader: asking again changes nothing
				else {
					here();
					const stub = mkStub();
					if (await stub.attach({ retries: 1 }) && await runsOn(stub, board)) return await backToFirst(c, stub, board, main);
				}
			} catch (e) {
				here();
				c.log.add(`the second chip was not checked: ${e.message}`);
			}
			here();
			if (!(await endPass())) throw new StubError(NO_CABLE_BACK);
		}
	} finally {
		c.main = null;
	}
	return main;
}

// The page's one way to restart a radio out of its loader. The loader (c.stub) reads its own SoC's firmware first; on the
// first SoC of two, the second one's must be confirmed in this connection as well. Throws without a restart otherwise
// (no request to restart went out, or the first SoC still waits: c.firstLeft). The second SoC's loader: the first one
// takes the cable back and restarts after it
async function restartAll() {
	const c = S().c7;
	if (c.firstLeft) return restartFirst(c);
	// an earlier check whose cable didn't come back: this loader hears nothing until it does
	if (otherChip() && c.passing && !(await endPass())) throw new StubError(NO_CABLE_BACK);
	if (otherChip() && c.second !== "complete" && await c.stub.committed(C().app_start)) {
		const st = c.stub;
		try {
			c.stub = await askSecond(c, st);
		} finally {
			if (c.stream) c.stub ||= st;	// asking makes loader objects of its own: this one is still the session's
		}
		if (c.second !== "complete") throw new StubError("the second chip's firmware is not confirmed, so the radio was not restarted");
	}
	const st = c.stub;
	await st.restartFirmware(C().app_start);
	if (!c.passing) return;
	c.firstLeft = c.main || mkStub();
	c.stub = st;
	await restartFirst(c);
}

// After a restart whose result the page states itself: the request to restart has no answer, and one that was damaged can
// be lost without a word. A loader that still answers wasn't restarted, and a cable lost meanwhile leaves it open
async function loaderGone(c) {
	const s = c.stream;
	await sleep(S().fakeC7 ? 300 : 1500);
	const lost = () => {
		if (!s || c.stream !== s) throw new StubError("the cable was closed");
		if ((s.lost || s.fault) && !isRadioUsb(s.port?.getInfo?.())) throw new StubError("the cable was lost before the restart was confirmed");
	};
	lost();
	const stub = new Stub(s, { log: (l) => c.log.add(l) });
	await stub.drain(100, 1000);
	// a reply frame is the loader's, also with a damaged status; other bytes can be the radio starting. A cable that echoes
	// the request sends its op back where a status goes
	const HELLO = 0x01;
	const status = await stub.request(HELLO, new Uint8Array(0), { retries: 3, timeout: 400 }).then(() => OK, (e) => {
		if (!e.transport && !e.status) throw e;		// the request didn't go out: silence would say nothing
		return e.status || e.answered;
	});
	lost();
	const runs = !!status && status !== HELLO;
	if (runs) throw new StubError("the loader still answers, so the radio was not restarted");
}

// The first SoC's restart, after the second one's (c.firstLeft: its loader)
async function restartFirst(c) {
	const first = c.firstLeft;
	if (!(await endPass())) throw new StubError(NO_CABLE_BACK);
	first.romEntry = romEntry(C(), bridged() ? flash().via : boardId());
	await first.restartFirmware(C().app_start);
	c.main = c.firstLeft = null;
}
const runsOn = async (stub, board) => (await stub.listensOn()) === C().boards[board].stub_board.uart;
// Nothing answered on a radio with two SoCs: a reply was lost, or the first one's stub still passes the cable, to a second
// one that is in its BL2 (a load that broke off, or one that still greets, which would pass for the first's boot ROM).
// The exit sequence ends that. True when a loader answers
async function endLeftPass(stub) {
	if (!bridged() && !flash().second) return false;
	if (await stub.attach({ retries: 2 })) return true;
	if (!(await stub.passExit({ wait: 500 }).catch(() => false))) return false;
	session().log.add("the first chip's loader still passed the cable to the second one: it has the cable back");
	return true;
}
const secondLeft = async (stub) => {
	const board = bridged() ? null : flash().second?.board;
	return board && (await runsOn(stub, board)) ? board : null;
};

// Whether an earlier installation already replaced the original firmware, in whole or in part. The end of the application's
// first sector is erased: RadioFoundry's BL2 fills only its start, and an install that stopped leaves it blank. Or the
// codec's slot is there, which only RadioFoundry has
async function originalReplaced(st) {
	const at = (a, n) => st.spi("progmem", new Uint8Array([0x03, (a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF]), n);
	if ((await at(C().app_start + SECTOR - 256, 256)).every((b) => b === 0xFF)) return true;
	return u32le(await at(C().boards[boardId()].slot[0], 4), 0) === C().slot_magic;
}

// The loader an earlier visit left running on this programming cable, for a page that doesn't know the radio yet: the
// {card, board} it serves by the UART it listens on (a second SoC's: the radio it is part of) or the id in its HELLO,
// {card: null} when the loader doesn't say, or null when none answers. Nothing is written
export async function leftRunning(stream, radios, boards) {
	const stub = new Stub(stream);
	if (!(await stub.attach({ retries: 1 }))) {
		// silent: the first SoC's loader may still pass the cable to a second one that says nothing (endLeftPass)
		if (!(await stub.passExit({ wait: 500 }).catch(() => false))) return null;
	}
	const uart = await stub.listensOn(), ids = Object.keys(boards);
	const at = (uart && ids.find((id) => boards[id].stub_board?.bridge && boards[id].stub_board.uart === uart))
		|| (stub.v6?.board ? ids.find((id) => boards[id].stub_board?.id === stub.v6.board) : null);
	for (const card of at ? radios : []) {
		if (card.flash.board === at || card.flash.second?.board === at) return { card, board: card.flash.board };
		if ((card.variant_boards || []).some((v) => v.id === at)) return { card, board: at };
	}
	return { card: null };
}

// The page takes that loader over, once the radio is selected: whether the radio's firmware is complete, on both SoCs.
// unknown: the first one's is, and the second one didn't say
export async function adoptLeft(stream, portInfo) {
	adoptCable(stream, portInfo, null);
	const c = session();
	c.second = null;
	let stub = mkStub();
	if (!(await stub.attach({ retries: 2 }))) throw keyedError("flash.c7.write.lost");
	const board = await secondLeft(stub);
	if (board) stub = await backToFirst(c, stub, board);
	stub.romEntry = romEntry(C(), boardId());
	const first = await stub.committed(C().app_start);
	if (first && otherChip() && !c.second) stub = await askSecond(c, stub);
	const second = otherChip() ? c.second : "complete";
	return { committed: first && second === "complete", unknown: first && second === "unknown" };
}

// Restart Radio from there: refused (an error) unless the firmware is complete
export async function restartLeft() {
	const c = session(), stub = c.stream && mkStub();
	if (!stub || !(await stub.attach({ retries: 2 }))) throw keyedError("flash.c7.write.lost");
	stub.romEntry = romEntry(C(), boardId());
	c.stub = stub;
	await busy(true);
	try {
		await restartAll();
		await loaderGone(c);
	} finally {
		await busy(false);
	}
	await dropC7();
}

// The session forgets its cable and loader before the port closes, so a view drawn meanwhile already sees none
export async function dropC7() {
	const c = S().c7;
	if (!c) return;
	// started before the session lets go: it takes the loader and the cable now, and ends before the port closes
	const ending = c.stream ? endPass() : null;
	c.stub = c.firstLeft = null;
	c.stuck = 0;
	c.second = null;
	const stream = c.stream;
	if (!stream) return;
	c.stream = null;
	await ending;
	c.main = null;		// a loader object on the cable let go of
	c.passing = false;
	c.stopSizing = true;
	c.size = null;	// the next connection may be another radio
	if (!S().fakeC7) try { await stream.close(); } catch (e) { /* gone */ }
}

// The loader can't be used again: its cable's reading stopped (the device lost), or, with ask, it no longer answers a
// HELLO (the radio switched off or reset meanwhile). The session then drops it, so the next try starts at the connect
// step: asking a dead loader again only fails after seven tries (Sentry OPENDIGITALRADIO-M)
async function stale(c, { ask = false, retries = 0 } = {}) {
	let dead = !c.stub || !!c.stream?.lost;
	if (!dead && ask) dead = !(await c.stub.attach({ retries }).catch(() => null));
	if (dead) {
		await dropC7();
		c.dropped = true;	// the connect step says why it shows again
	}
	return dead;
}

async function openCable(any = false) {
	const c = session();
	if (c.stream) return c.stream;
	if (S().fakeC7) return (c.stream = S().fakeC7.stream);
	if (!serialSupported()) throw keyedError("flash.err.no_serial");
	// no chooser for a cable granted before: the one where this radio answers as RadioFoundry, else the only one plugged
	// in (the radio may be off or on its original firmware: the connect step finds out)
	const known = any ? null : await knownRadioPort(CABLES, (p) => answersAs().includes(p.board));
	const granted = any || known ? [] : await grantedPorts(CABLES);
	const again = known?.port || (granted.length === 1 ? granted[0] : null);
	const port = again || await choosePort(any ? {} : { filters: CABLES });
	if (!again) newCable();
	c.portInfo = port.getInfo();
	ctx.useAdapter?.(fromSerialInfo(c.portInfo));
	c.stream = known?.stream || await SerialStream.open(port);
	return c.stream;
}

// The update task's connection: the cable it opened and RadioFoundry's answer on it. The connect step goes on from there
// without asking for the port again
// Another radio may be on a cable just chosen, except within one installation of both chips
const newCable = () => { if (!S().chain) S().secondOurs = false; };

export function adoptCable(stream, portInfo, probe) {
	const c = session();
	newCable();
	c.stream = stream;
	c.portInfo = portInfo;
	c.rfoundry = probe;
	ctx.useAdapter?.(fromSerialInfo(portInfo));
}

// A CH340 cable (adapter.js): the warning on every step that works through it
export function cableBanner(a = S().adapter) {
	return isCh340(a) ? h("div", { class: "notice action cable-warning" }, h("p", {}, h("b", {}, t("flash.cable.ch340_title"))),
		h("p", {}, t("flash.cable.ch340_text"))) : null;
}

// replaceChildren() would print a null part as "null"
const fill = (el, ...parts) => el.replaceChildren(...parts.filter(Boolean));

// The cable's port again after its device went away mid-install (Stub.reconnect), no chooser: each try takes the next
// granted port it can be, and Stub.reconnect keeps the one where this radio's loader answers. Throws until it is back
async function reopenCable(c) {
	c.second = null;	// another connection: the second chip is asked again
	c.stuck = 0;
	if (S().fakeC7) return (c.stream = S().fakeC7.stream);
	c.cablePort ??= c.stream?.port;		// the radio's own, not another one a try opened
	const ports = await returnedPorts(CABLES, { port: c.cablePort, info: c.portInfo || {} });
	if (!ports.length) throw new Error("the cable's port is not back yet");
	c.reopens = (c.reopens ?? -1) + 1;
	c.stream = await SerialStream.open(ports[c.reopens % ports.length]);
	return c.stream;
}

// the chips a programming cable has: the boot ROM errors name the cable by it (never "radio USB")
const USB_SERIAL = new Set(["FTDI", "CH340", "CP210x", "PL2303", "AIOC"]);

// A loader for the next way in. The session holds it only once it answered (connectPanel ready()): a stub made for a
// boot ROM load that failed was taken for a running one, and the backup step then asked it seven times for every
// request (Sentry OPENDIGITALRADIO-M)
const mkStub = () => {
	const c = session();
	c.stub = null;
	const stub = new Stub(c.stream, { log: (l) => c.log.add(l), cable: USB_SERIAL.has(S().adapter?.chip) ? S().adapter.chip : "", reopen: () => reopenCable(c) });
	stub.size.progmem = progSize();
	stub.size[dataMem()] = c7.dataMemSize(S().radio, dataMem(), MEM[dataMem()].size);
	return stub;
};

// ---------------------------------------------------------------------------------------------------------------
// connect: the cable, then whatever answers; ends with the stub running and the radio identified

// onUpdateMode: what the task does with a radio reached through the vendor update mode (null: the task can't use it)
// restart: the Restart task, which ends the visit by leaving loader mode instead of going on
function connectPanel(onReady, { onUpdateMode = null, restart = false } = {}) {
	const c = session();
	const radio = S().radio;
	const top = radioTop(radio, { led: "off", screen: "any" }, { hasLed: hasLed() });
	const body = h("div");
	const slots = chainSlots(body);
	const box = panel(slots ? t("flash.c7.write.title") : t("flash.c7.connect.title", { name: radio.name }), h("div", { class: "c7-grid" }, slots || body, top.el));
	let abort = null;
	// The user left this panel (Start over, Back) while a wait or a load still runs: when it ends, it must not draw
	// into the step that replaced it. Start over drops the session (S().forward goes with it); Back takes the panel off
	// the page.
	let attached = false;
	const gone = () => {
		if (box.isConnected) attached = true;
		const left = S().c7 !== c || typeof S().forward !== "function" || (attached && !box.isConnected);
		if (left) abort?.abort();
		return left;
	};
	// each state shows its parts and, through act(), its one action in the nav bar
	const show = (state, ...parts) => {
		if (gone()) return;
		top.set(state);
		fill(body, cableBanner(), ...parts);
		S().forward(null);
	};
	const act = (...all) => {
		if (gone()) return;
		const btns = all.filter(Boolean);
		S().forward(btns.length > 1 ? btns : btns[0] || null);
	};

	// err: an error's text (errorText: reported) or {text} for a message that is no error of the page's
	const cableStep = (err = null) => {
		show({ led: "off", screen: "any", note: t(bridged() ? "flash.second.bridge.cable" : "flash.c7.visual.cable") },
			h("ol", { class: "steps c7-big" },
				h("li", {}, t("flash.c7.connect.step_cable")),
				h("li", {}, t("flash.c7.connect.step_choose"))),
			!err ? null : typeof err === "string" ? errorNotice(err) : notice(err.text, "bad"),
			h("p", { class: "small muted" }, t("flash.c7.connect.no_cable"), " ",
				h("a", { href: "#", onclick: (e) => { e.preventDefault(); start(true); } }, t("flash.c7.connect.all_ports"))),
			h("details", { class: "small" }, h("summary", {}, t("flash.c7.connect.which_port")), h("p", {}, t("flash.c7.connect.which_port_text"))));
		act(button(t("flash.c7.connect.choose"), () => start(false), { primary: true }));
	};

	const start = async (any) => {
		try {
			await openCable(any);
		} catch (e) {
			if (e?.name === "NotFoundError") return cableStep();
			// the send check found an adapter that takes no data (link.js sendsData), or the port never opened: the
			// cable's own fault, with what to do and Try Again
			if (e instanceof CableError) return cableFaulty({ code: e.code });
			return cableStep(ctx.errorText(e));
		}
		// Troubleshooting asked for update mode: nothing else is tried
		if (c.forceIap && toIap) {
			c.forceIap = false;
			// a radio already in update mode printed its banner at power-on: remember that, so the install doesn't wait for it.
			// A loader entered only with the keys held is listened for in the install's own step
			const um = stuckMode() && await iap(c).probe();
			c.iapReady = !!um && !um.stock;
			if (um) diag.note(um.stock ? "identify answered" : "update mode loader", { version: um.stock ? versionText(S().radio, um.stock) : um.version });
			return toIap();
		}
		await find();
	};

	// What is wrong with the cable itself, where a step found nothing or failed: it left the computer's USB, its
	// adapter stopped taking data, or (stub: the loader object that listened) data keeps coming that nothing asked
	// for. Null for a cable that is only silent, as one on a radio that is off is. A fourth fault shows only in the
	// boot ROM wait (listen): "oneway", the radio is heard and hears nothing
	const cableTrouble = (stub = null) => {
		const s = c.stream;
		if (s?.lost) return { code: "dropped" };
		if (s?.fault instanceof CableError) return { code: s.fault.code };
		if (stub?.noise) return { code: "noise", bytes: stub.noise.bytes, s: Math.max(1, Math.round(stub.noise.ms / 1000)) };
		return null;
	};
	// The cable's fault in words, and what to do about it. Try Again opens the cable afresh (one that was unplugged
	// and plugged back in is a new port). onAnyway: the search goes on with this cable (a line that only carries
	// data nobody asked for may still reach a radio)
	const cableFaulty = async (trouble, onAnyway = null) => {
		diag.note("cable fault", trouble);
		// a cable that left the USB or hung is of no more use: the session forgets it before the user's next click
		if (!onAnyway) await dropC7();
		show({ led: "off", screen: "any", note: t("flash.c7.visual.cable") },
			h("div", { class: "notice bad" }, h("p", {}, h("b", {}, t("flash.cable.fault_title"))), h("p", {}, t(`flash.cable.${trouble.code}`, trouble))),
			h("p", {}, t("flash.cable.fix")), reportLine());
		act(onAnyway ? button(t("flash.cable.anyway"), onAnyway, { quiet: true }) : null,
			button(t("flash.c7.connect.try_again"), async () => { await dropC7(); start(false); }, { primary: true }));
	};
	// A step failed: a cable fault is said as one, anything else as the step says it. Nothing once the user left the panel:
	// Start over cleared the radio the next step would read
	const failed = (otherwise) => {
		if (gone()) return;
		const trouble = cableTrouble();
		return trouble ? cableFaulty(trouble) : otherwise();
	};

	// a stub from an earlier run, then RadioFoundry, then the boot ROM
	const find = async () => {
		const looking = h("p", { class: "muted c7-big" }, spinner(), " ", t("flash.c7.connect.looking"));
		show({ led: "off", screen: "any", note: t(bridged() ? "flash.second.bridge.cable" : "flash.c7.visual.cable") }, looking);
		// every probe has its own timeout, but a cable whose reading hangs never ends the search: after FIND_MS the step
		// says nothing answered, with the same ways on as an empty search. A probe that ends later still draws its result
		const watchdog = setTimeout(() => {
			if (!looking.isConnected) return;
			diag.note("search timed out", { s: FIND_MS / 1000 });
			if (stockRadio() || stuckMode()) routes.nothing({ show, act, onAgain: () => find(), onPowerOn: () => powerCycle(), onUpdateMode: toIap });
			else powerCycle();
		}, FIND_MS);
		try {
			await findOnce();
		} finally {
			clearTimeout(watchdog);
		}
	};
	// a loader answers: which SoC's it is, and the way on through it
	const fromLoader = async (stub) => {
		const second = await secondLeft(stub);
		if (second) stub = await backToFirst(c, stub, second);
		// a second chip's: the stub that answers is the first chip's (left by an earlier visit), unless it is the
		// second chip's own, reached through a pass that is still on
		if (bridged() && !(await runsOn(stub, boardId()))) return passThrough(stub);
		if (bridged()) {
			c.passing = true;
			await stub.passRate();	// a fresh stream starts at 115200: back to the UARTs' rate
		}
		c.how = "attach";	// whether its flash is complete is read from the radio (committed), not assumed
		return ready(t("flash.c7.connect.found_stub"), stub);
	};
	// A restore's file that isn't for the version just read: the step is drawn again with the refusal, before any loader
	// is started, so the radio keeps running its firmware and the next file is checked against it again
	const wrongFile = () => {
		const made = S().bundle?.meta.made_for;
		if (!made || !routes.restoreMismatch(made)) return false;
		ctx.render();
		return true;
	};
	const findOnce = async () => {
		c.second = null;	// a new search: what the second chip held before may be old
		c.chips = null;	// read again from the radio that answers (readChips)
		if (S().bundle?.meta.made_for) S().variant = null;	// the radio read last may be another one
		// the first chip's stub from its write a moment ago (an install of both): no restart of the first chip in between
		if (bridged() && c.main && !c.passing) return passThrough(c.main);
		try {
			const stub = mkStub();
			if (await stub.attach()) return await fromLoader(stub);
			const link = new Link(c.stream, { timeout: 1200 });
			const p = await probe(link);
			if (!p && await endLeftPass(stub)) return await fromLoader(stub);
			if (p) {
				c.rfoundry = p;
				if (!answersAs().includes(p.board))
					return cableStep({ text: t("flash.err.wrong_board", { board: p.board, name: S().radio.name }) });
				if (bridged()) return await secondState(link);
				if (S().bundle?.meta.made_for) await readChips(link);
				if (wrongFile()) return;
				const offer = await Stub.rfoundryOffer(link);
				if (offer) return fromRFoundry(offer);
				return await restartRFoundry();
			}
			// nothing answered. A cable fault is the reason then, not a radio that is off: asking for a power cycle
			// through such a cable only fails later, with less to go on
			const next = () => (bridged() ? noFirst() : stockRadio() || stuckMode() ? stockOrNothing() : powerCycle());
			const trouble = cableTrouble(stub);
			// a radio can print a steady log on the cable: no fault if its console answers
			if (trouble?.code === "noise" && !bridged() && await consoleAnswers()) return await consoleFound();
			if (trouble) return await cableFaulty(trouble, trouble.code === "noise" ? next : null);
			return await next();
		} catch (e) {
			if (gone()) return;
			await failed(() => cableStep(ctx.errorText(e)));
		}
	};

	// The second SoC behind RadioFoundry on the first: a second SoC that does not answer the first may still run its original
	// firmware, which has no bridge end; its first installation goes through the loader's update mode (IAP_B)
	// secondOurs: this page wrote to it, or found RadioFoundry on it, whole or in part. Never the original firmware then
	const secondIap = () => (S().secondOurs ? null : toIap);
	const secondState = async (link) => {
		const flags = await Stub.secondState(link);
		c.secondUp = flags !== null && !!(flags & RX2_F.up);	// it answers the first: it runs RadioFoundry, nothing to back up
		if (flags === null || !(flags & RX2_F.present) || (flags & RX2_F.up) || !secondIap()) return throughFirst();
		// what answered is the first chip, not the one being installed (as throughFirst)
		c.via = c.rfoundry;
		c.rfoundry = null;
		show({ led: "off", screen: "rfoundry" }, h("p", { class: "c7-big" }, h("b", {}, t("flash.c7.connect.rfoundry_found", { git: c.via.git }))),
			notice(t("flash.second.bridge.second_down"), "info"), h("p", {}, t("flash.second.bridge.second_down_iap")));
		act(button(t("flash.iap.none.update_mode"), toIap, { primary: true }),
			button(t("flash.second.bridge.try_anyway"), () => throughFirst(), { quiet: true }));
	};

	// RadioFoundry does not answer on the cable: the second SoC is reached only through it, or through the update mode
	const noFirst = () => {
		if (!secondIap()) return cableStep(t("flash.second.bridge.need_rfoundry"));
		show({ led: "off", screen: "any" }, notice(t("flash.second.bridge.need_rfoundry"), "info"), h("p", {}, t("flash.second.bridge.need_rfoundry_iap")));
		act(button(t("flash.iap.none.again"), () => find(), { primary: true }), button(t("flash.iap.none.update_mode"), toIap, { quiet: true }));
	};

	// The second SoC: RadioFoundry on the first hands over to the first's stub, which passes the cable to the second. No
	// power cycle: the first SoC restarts at the end
	const throughFirst = async () => {
		// what answered is the first chip; what the second one runs is only known from its own flash, so it is read and
		// backed up as on a first install (secondState may have moved it already)
		if (c.rfoundry) {
			c.via = c.rfoundry;
			c.rfoundry = null;
		}
		const prog = progressBar();
		show({ led: "off", screen: "rfoundry" }, h("p", { class: "c7-big" }, h("b", {}, t("flash.c7.connect.rfoundry_found", { git: c.via.git }))),
			h("p", {}, t("flash.c7.connect.rfoundry_loading")), prog.el);
		const via = S().radio.flash.via;
		const main = mkStub();
		try {
			await main.enterFromRFoundry(stubFor(C(), via, (await stubs()).image), (d, n) => prog.set(d, n, t("flash.c7.connect.loader")));
			await main.configure({ ...C().boards[via].stub_board, protect: C().boards[via].protect || [] }, ledFor(C(), via));
		} catch (e) {
			show({ led: "off", screen: "rfoundry" }, notice(t("flash.second.bridge.failed", { error: ctx.errorText(e) }), "bad"));
			return act(button(t("flash.c7.connect.try_again"), () => find(), { primary: true }));
		}
		await passThrough(main);
	};

	// The first SoC's stub (main) passes the cable to the second, whose RadioFoundry starts its BL2; that takes the
	// stub as the boot ROM would. A second SoC still in a stub from an earlier visit answers at once instead, and a BL2
	// that took the answer in an earlier try takes the blocks at once
	const passThrough = async (main) => {
		show({ led: "off", screen: "loader" }, h("p", { class: "c7-big" }, t("flash.second.bridge.asking")));
		c.main = main;
		const stub = mkStub();
		let answered = false;
		try {
			await main.passTo(C().boards[boardId()].stub_board.bridge);
			c.passing = true;
			try {
				await stub.waitForRom(BRIDGE_LISTEN_MS);
			} catch (e) {
				if (await stub.attach()) {
					c.how = "attach";
					return ready(t("flash.c7.connect.found_stub"), stub);
				}
				answered = await stub.tookAnswer(await boardStub(), (await stubs()).load);
				if (answered) c.log.add("the second chip's bootloader was still waiting for the loader from an earlier try");
				else await stub.waitForRom(S().fakeC7 ? 3000 : BRIDGE_ROM_WAIT);
			}
		} catch (e) {
			c.passing ||= main.passing;	// PASS may have started with its reply lost
			await endPass();
			c.main = null;		// Try Again finds out what answers, and ends a pass still on
			show({ led: "off", screen: "rfoundry" }, notice(t("flash.second.bridge.failed", { error: ctx.errorText(e) }), "bad"),
				secondIap() ? h("p", {}, t("flash.second.bridge.failed_iap")) : null);
			return act(button(t("flash.c7.connect.try_again"), () => find(), { primary: true }),
				secondIap() && button(t("flash.iap.none.update_mode"), toIap, { quiet: true }));
		}
		await load(stub, { bridge: true, answered });
	};

	// A radio with a stock console or an update mode that is not RadioFoundry: the original firmware answers its debug console
	// (the stub goes in through it), or nothing answers (update mode, or the BL2's power-on window for a RadioFoundry
	// that does not answer)
	// A radio with two SoCs leaves for update mode with its main SoC's NAND pages read (Iap.whose), while its application
	// still answers on the cable: only it can say which loader is the main SoC's (iapBothView). The read silences a stock
	// console until the next power-on, so it waits for this choice
	const toIap = onUpdateMode && updateMode() && (async () => {
		c.how = "iap";
		if (flash().second && !c.mainPrint) {
			show({ led: "off", screen: "on" }, h("p", { class: "muted c7-big" }, spinner(), " ", t("flash.both.reading_a")));
			act();
			c.mainPrint = await readMain(c);
		}
		onUpdateMode();
	});
	// The main SoC's pages through its application, a few tries (a reply lost on the cable); null when the application
	// doesn't answer (the radio in update mode, off, or RadioFoundry)
	const readMain = async (c) => {
		for (let k = 0; k < 3; k++) {
			const um = await iap(c).probe(1500, 0, { all: true }).catch(() => null);
			if (!um?.stock) return null;
			const who = await iap(c).whose(socPages(C().boards[boardId()].calibration)).catch(() => null);
			if (who) return who;
		}
		return null;
	};
	const consoleAnswers = async () => {
		const Console = CONSOLES[flash().stock_console];
		return !!Console && await new Console(c.stream, { log: (l) => c.log.add(l) }).probe();
	};
	const consoleFound = () => routes.stockFound({ show, act, onLoaded: fromStock, onAgain: () => find(), onUpdateMode: toIap, wrongFile });
	const stockOrNothing = async () => {
		if (await consoleAnswers()) return consoleFound();
		// the loader's update mode answers a read-only probe: a radio whose application won't start stays in it
		c.iapReady = false;
		// a radio with two SoCs: the read is ended, and the main SoC's NAND pages read through its own application, so the
		// update mode install can tell its loader from the second SoC's (Iap.whose)
		const two = !!flash().second;
		const um = stuckMode() && await iap(c).probe(1500, 0, { all: two });
		if (two && um?.stock) c.mainPrint = await readMain(c);
		// the stock application answered as it answers the vendor software: its console is silent or missing
		const version = um?.stock ? versionText(S().radio, um.stock) : null;
		if (um) diag.note(um.stock ? "identify answered" : "update mode loader", { version: um.stock ? version : um.version });
		if (version) return routes.stockIdentified({ show, act, onUpdateMode: toIap, onAgain: () => find(), wrongFile }, version);
		if (um && !um.stock) {
			c.iapReady = true;
			return routes.alreadyUpdateMode({ show, act, onUpdateMode: toIap, onAgain: () => find() }, um.version);
		}
		routes.nothing({ show, act, onAgain: () => find(), onPowerOn: () => powerCycle(), onUpdateMode: toIap });
	};

	// The console started the stub: meet it as RadioFoundry's hand-over does
	const fromStock = async () => {
		const stub = mkStub();
		try {
			await sleep(300);
			await stub.drain(300);
			await stub.helloWithin(3000, t("flash.usmart.no_answer"));
		} catch (e) {
			return routes.stubSilent({ show, act, onAgain: () => find(), onUpdateMode: toIap }, ctx.errorText(e));
		}
		c.how = "usmart";
		await ready(t("flash.usmart.found_stub"), stub);
	};

	const fromRFoundry = async (offer) => {
		const prog = progressBar();
		show({ led: "off", screen: "rfoundry" }, h("p", { class: "c7-big" }, h("b", {}, t("flash.c7.connect.rfoundry_found", { git: c.rfoundry.git }))),
			h("p", {}, t(noScreen() ? "flash.c7.connect.rfoundry_loading_noscreen" : "flash.c7.connect.rfoundry_loading")), prog.el);
		try {
			const stub = mkStub();
			await stub.enterFromRFoundry(await boardStub(), (d, n) => prog.set(d, n, t("flash.c7.connect.loader")));
			c.how = "rfoundry";
			await ready(t("flash.c7.connect.found_rfoundry_stub"), stub);
		} catch (e) {
			failed(() => {
				show({ led: "off", screen: "rfoundry" }, errorNotice(t("flash.c7.connect.rfoundry_failed", { error: ctx.errorText(e) })));
				act(button(t("flash.c7.connect.power_instead"), () => powerCycle(), { primary: true }));
			});
		}
	};

	// RadioFoundry without the stub hand-over: its CPS reboot (C 0, C 6 1) is a soft reset, and a soft reset runs the boot ROM,
	// so the page can meet the ROM without a power cycle. Falls back to the power cycle if the ROM doesn't show.
	const restartRFoundry = async () => {
		show({ led: "off", screen: "rfoundry" }, h("p", { class: "c7-big" }, h("b", {}, t("flash.c7.connect.rfoundry_found", { git: c.rfoundry.git }))),
			h("p", {}, t("flash.c7.connect.rfoundry_restart")));
		const stub = mkStub();
		await c.stream.write(new Uint8Array([0x43, 0x00]));
		await sleep(100);
		await c.stream.write(new Uint8Array([0x43, 0x06, 0x01]));
		try {
			// the answers go out from now on (powerCycle): the ROM greets 0.6 s or more after the reset at the earliest
			const { answered } = await stub.waitForRom(5000, { repeat: ROM_REPEAT });
			await load(stub, { answered });
		} catch (e) {
			failed(() => powerCycle(t("flash.c7.connect.rfoundry_restart_failed")));
		}
	};

	// off: only the off switch (the step that waits for Radio Is Off)
	const simPower = ({ off = false } = {}) => S().fakeC7 ? h("div", { class: "actions" },
		button(t("flash.sim.c7_off"), () => S().fakeC7.powerOff()), off ? null : button(t("flash.sim.c7_on"), () => S().fakeC7.powerOn(), { primary: true })) : null;

	// Wait for the boot ROM while the user switches the radio off and on. The boot ROM waits only about 48 ms for the
	// answer to its greeting, and a slow cable or USB hub can take longer than that, so the page sends the answer every
	// ROM_REPEAT ms all along (stub.js waitForRom repeat). The firmware of a radio still on gets it too: RadioFoundry
	// ignores it (hardware-dm32.md 13.3), other firmware might not, so on any other radio the sending starts only once
	// the user says the radio is off
	const powerCycle = (why = null) => (c.rfoundry ? listen(why, true) : turnOff(why));
	const turnOff = (why) => {
		abort?.abort();
		show({ led: "off", screen: "off" }, why ? notice(why, "info") : null,
			h("ol", { class: "steps c7-big" }, h("li", {}, t("flash.c7.connect.step_off"))),
			notice(t("flash.c7.connect.why_off"), "info"), simPower({ off: true }), slowNote());
		act(button(t("flash.c7.connect.cancel"), () => cableStep(), { quiet: true }),
			button(t("flash.c7.connect.is_off"), () => listen(null, false), { primary: true }));
	};
	// Users knew the slow cable mode as a choice offered after a failed try; it is now how every try works
	const slowNote = () => h("details", { class: "small" }, h("summary", {}, t("flash.c7.connect.slow_title")), h("p", {}, t("flash.c7.connect.slow_text")));
	// on: the radio may still be on (the off step is listed here)
	const listen = async (why, on) => {
		abort?.abort();
		if (!c.stream) return cableStep({ text: t("flash.c7.connect.lost") });	// a cable fault dropped it: chosen again
		const ac = (abort = new AbortController());
		const t0 = Date.now();
		const hints = h("div");
		const clock = h("span", { class: "muted" });
		// what the cable carried since the wait began: a count that stays at zero through a power cycle shows a cable
		// that isn't connected to the radio, long before the wait ends
		const from = heardNow();
		const heard = () => heardSince(from);
		const tick = setInterval(() => {
			if (ac.signal.aborted) return clearInterval(tick);
			const s = Math.round((Date.now() - t0) / 1000);
			const got = heard();
			clock.textContent = [t("flash.c7.connect.listening", { s }), got && s >= 5 ? t("flash.cable.heard", got) : null].filter(Boolean).join(" ");
			// this early only a cable that carried nothing at all is named: line errors come with switching the radio
			// off, before it is on again
			if (s === 25) hints.replaceChildren(powerHints(got && !got.bytes && !got.errors ? got : null));
		}, 1000);
		show({ led: "off", screen: "off", knob: on ? "cycle" : "on" },
			why ? notice(why, "info") : null,
			h("ol", { class: "steps c7-big" },
				on ? h("li", {}, t("flash.c7.connect.step_off")) : null,
				h("li", {}, t("flash.c7.connect.step_on"))),
			h("p", {}, t(noScreen() ? "flash.c7.connect.no_keys_dark" : hasLed() ? "flash.c7.connect.no_keys" : "flash.c7.connect.no_keys_noled")), simPower(), h("p", { class: "small" }, clock), hints, slowNote());
		act(button(t("flash.c7.connect.cancel"), () => { ac.abort(); clearInterval(tick); cableStep(); }, { quiet: true }));
		const stub = mkStub();
		// a pass still on ends first: the second SoC's BL2 behind it greets as the first's boot ROM does
		if (flash().second) {
			await stub.bridgeExit().catch(() => {});
			if (gone() || ac.signal.aborted) return clearInterval(tick);
		}
		// the radio restarted during the load: the page answers the new greeting and loads again, with this step and its
		// instruction to switch the radio on still on screen
		let firstRestart = 0;
		const romRestarted = async () => {
			const now = Date.now();
			firstRestart ||= now;
			diag.note("boot ROM restarted during the load", { after: now - firstRestart });
			if (now - firstRestart >= connectLimits.restartWait) {
				clearInterval(tick);
				return failed(() => romFailed(heard(), notice(t("flash.c7.connect.rom_restarts"), "bad"), reportLine()));
			}
			hints.replaceChildren(notice(t("flash.c7.connect.rom_restarted"), "info"));
			return attempt(true);
		};
		const attempt = async (greeted = false) => {
			const wait = Math.max(5000, t0 + ROM_WAIT - Date.now()), restartsUntil = firstRestart + connectLimits.restartWait;
			const { answered } = await stub.waitForRom(wait, { signal: ac.signal, repeat: ROM_REPEAT, greeted, restartsUntil });
			if (gone()) return clearInterval(tick);
			await load(stub, { answered, held: () => clearInterval(tick), onRestart: romRestarted, signal: ac.signal });
		};
		try {
			await attempt();
		} catch (e) {
			clearInterval(tick);
			if (ac.signal.aborted && e.message === "stopped") return;
			const got = heard();
			diag.note("boot ROM wait ended", { why: e?.code || String(e?.message || e).slice(0, 80), ...(got || {}) });
			// the ROM's greeting came through and it took none of the answers already on their way: no other try over
			// this cable can go better
			if (e?.code === "rom-deaf" && !cableTrouble()) return cableFaulty({ code: "oneway" });
			// its greeting and sign-off came in as other bytes: the cable reads the line wrong, and so a try again
			// with the cable as it is can't go better either
			if (e?.code === "rom-garbled" && !cableTrouble()) return cableFaulty({ code: "rom_garbled", bytes: got?.bytes ?? 0, errors: got?.errors ?? 0 });
			failed(() => romFailed(got, notice(t({ "rom-booted": "flash.c7.connect.rom_booted", "rom-restarts": "flash.c7.connect.rom_restarts" }[e?.code]
				|| "flash.c7.connect.no_rom"), "bad"), reportLine()));
		}
	};
	// The bytes and line errors (breaks, framing errors) the cable's port counted, or null for a port that doesn't count
	const heardNow = () => (typeof c.stream?.received === "number" ? { bytes: c.stream.received, errors: c.stream.lineErrors || 0 } : null);
	const heardSince = (from) => {
		const now = from && heardNow();
		return now ? { bytes: now.bytes - from.bytes, errors: now.errors - from.errors } : null;
	};

	// The boot ROM load failed or never started: try again, or the radio's factory update mode where it has one.
	// got: what the cable carried during the wait (heardSince), or null
	const romFailed = (got, ...parts) => {
		show({ led: "off", screen: "off" }, ...parts, powerHints(got), factoryWay(), ctx.manualKitLine?.(), slowNote());
		const factory = factoryButton({ primary: true });
		// [alternative, main]: the factory update mode is the main action where there is one
		act(button(t("flash.c7.connect.try_again"), () => powerCycle(), { primary: !factory, quiet: !!factory }), factory);
	};

	// When the boot ROM load fails or never starts: the radio's own update mode, which needs no load over the cable.
	// Nothing is read from the radio that way, so the install says what it takes the codec from
	const factoryWay = () => {
		const route = toIap && factoryRoute(S().radio, S().data.fb);
		if (!route) return null;
		const text = S().task === "restore" ? "flash.factory.offer_restore" : `flash.factory.offer_${route.needs}`;
		return h("div", { class: "notice action" }, h("p", {}, h("b", {}, t("flash.factory.offer_title"))), h("p", {}, t(text)));
	};
	const factoryButton = (opts = {}) => toIap && button(t("flash.iap.none.update_mode"), toIap, opts);

	// got: what the cable carried while the page listened (heardSince). Nothing at all, not even the line errors a
	// radio's power switch makes: the cable isn't connected to the radio. Something, but never the greeting: the
	// cable reads the radio badly. Either is said first, since the other hints can't help then
	const powerHints = (got = null) => {
		const ch340 = c.portInfo?.usbVendorId === CH340;
		const cable = !got ? null : got.bytes || got.errors ? t("flash.cable.rom_garbled", got) : t("flash.cable.rom_silent");
		return h("div", { class: "notice info" }, h("p", {}, h("b", {}, t("flash.c7.connect.hints_title"))),
			h("ul", {}, cable ? h("li", {}, h("b", {}, cable)) : null,
				h("li", {}, t("flash.c7.connect.hint_order")), h("li", {}, t("flash.c7.connect.hint_plug")),
				S().radio.kind === "mobile" ? null : h("li", {}, t("flash.c7.connect.hint_battery")), ch340 ? h("li", {}, t("flash.c7.connect.hint_ch340")) : null));
	};

	// answered: an answer sent ahead (waitForRom repeat) reached the boot ROM already; bridge: the second SoC's BL2,
	// through the first SoC's stub. held (from the listening step): that step stays on screen until the ROM took the
	// first block, since a radio switched off can greet too (#1802); held() is called as this one replaces it.
	// onRestart(): the radio restarted before that, and the listening step goes on. signal: that step's Cancel, on screen
	// as long as the step is; a load it stopped draws nothing and goes no further
	const load = async (stub, { answered = false, bridge = false, held = null, onRestart = null, signal = null } = {}) => {
		const prog = progressBar();
		const draw = () => {
			held?.();
			held = null;
			show({ led: "off", screen: "off" }, h("p", { class: "c7-big" }, h("b", {}, t("flash.c7.connect.rom_found"))), prog.el);
		};
		if (!held) draw();
		try {
			// one image for every radio, at the boot ROM's address (a BL2 takes it there too)
			const st = await stubs();
			await stub.loadThroughRom(await boardStub(), st.load, (d, n) => {
				if (held && signal?.aborted) throw new StubError("stopped");
				if (held) draw();
				prog.set(d, n, t("flash.c7.connect.loader"));
			}, { answered });
			if (held) draw();
			c.how = bridge ? "bridge" : answered ? "rom-slow" : "rom";
			await ready(t(bridge ? "flash.second.bridge.found" : "flash.c7.connect.found_rom"), stub);
		} catch (e) {
			if (held && signal?.aborted) return held();
			if (e?.code === "rom-restarted" && held && onRestart && !gone()) return onRestart();
			if (held) draw();
			if (!bridge) return failed(() => romFailed(null, errorNotice(t("flash.c7.connect.load_failed", { error: ctx.errorText(e) }))));
			await endPass();
			// Try Again reaches the second SoC through the first one's loader: no need to switch the radio off, as for a boot ROM
			const why = /not acknowledged/.test(e?.message) ? `${t("flash.second.bridge.no_ack")} (${e.message})` : ctx.errorText(e);
			show({ led: "off", screen: "off" }, errorNotice(t("flash.c7.connect.load_failed", { error: why })));
			act(button(t("flash.c7.connect.try_again"), () => find(), { primary: true }));
		}
	};

	// The radio was reset out of loader mode: the visit ends here, not at the task's connect step again
	const restarted = () => {
		show({ led: "off", screen: c.rfoundry ? "rfoundry" : "any" }, notice(t("flash.c7.restart.done"), "ok"),
			h("p", {}, t(noScreen() ? "flash.c7.restart.wait_noscreen" : "flash.c7.restart.wait"), " ", t(offKey(S().radio))));
		act(button(t("flash.nav.finish"), () => ctx.reset(), { primary: true }));
	};
	// the actions go first: a second click, or Continue, would reach a radio that is already restarting.
	// wrong: the radio is not the one the page was told; a refused restart then stops there, with nothing to go on to
	const restartNow = async (wrong = false) => {
		act();
		show({ led: "wait", screen: "off" }, h("p", { class: "muted" }, t("flash.c7.restart.busy")));
		const ok = await restartRadio();
		if (ok === null) return;
		if (ok) return restarted();
		// refused (no complete firmware) or the state can't be read: the radio stays in loader mode
		show({ led: "wait", screen: "off" }, refusedNotice());
		if (!wrong) act(...refusedRestartActions(restartNow));
	};

	// The stub runs (st answered): the LED, both chips, which radio this is. From here the session holds it
	const ready = async (how, st) => {
		// a wait or a load from a panel the user left ends here (show() draws nothing then, and the session may have
		// dropped its cable)
		if (gone() || !st || !c.stream) return;
		c.stub = st;
		const screen = screenNow();
		show({ led: "wait", screen }, h("p", { class: "c7-big" }, h("b", {}, how)), h("p", { class: "muted" }, t("flash.c7.connect.checking")));
		try {
			const led = boardLed();
			// a radio with two chips: the loader must run on the one whose firmware goes in, or nothing is configured or written
			if (bridged() ? !(await runsOn(st, boardId())) : await secondLeft(st))
				throw new StubError("the loader that answers runs on the radio's other chip: nothing was written. Leave the radio on, then try again");
			// the radio's profile, checked before any write, and its protected regions, which every write checks
			await st.configure({ ...C().boards[boardId()].stub_board, protect: C().boards[boardId()].protect || [],
				rom_entry: romEntry(C(), boardId()) }, led);
			await st.setupLed(led.red, led.green);
			c.jedec = { progmem: await st.checkId("progmem"), [dataMem()]: await st.checkId(dataMem()) };
			// an SPI NAND is read up to its own size, by its ID, not the largest part MEM allows for
			if (MEM[dataMem()].nand) st.size[dataMem()] = nandSize(c.jedec[dataMem()], MEM[dataMem()].size, ctx.fb().nand_parts);
			c.replaced = !c.rfoundry && await originalReplaced(st);
			if (bridged() && c.replaced) S().secondOurs = true;
			// RadioFoundry named the radio already; otherwise the bootloader's ID string does (48 KB, a few seconds). A radio
			// whose loader has no ID string is the one the page was told
			c.model = c.rfoundry || !C().boards[boardId()].bootloader_id ? boardId()
				: c7.bootloaderModel(C(), c.progmem || (await st.dump("progmem", 0, C().app_start)));
			if (c.model && c.model !== boardId()) {
				const other = Object.values(S().data.radios).find((r) => r.flash.board === c.model);
				show({ led: "wait", screen }, notice(t("flash.c7.connect.wrong_radio", { name: S().radio.name, other: other?.name || c.model }), "bad"));
				return act(restart ? button(t("flash.c7.leave"), () => restartNow(true), { primary: true }) : leaveLoaderButton(undefined, null, true));
			}
			// a loader left running by an earlier visit (an interrupted backup, a closed tab): the user may only want the
			// radio back, so nothing goes on by itself. The second chip's part of an install was asked for with the first's
			const asks = c.how === "attach" && !secondPart();
			show({ led: "wait", screen }, h("p", { class: "c7-big" }, h("b", {}, how)),
				h("dl", { class: "kv-list" },
					h("dt", {}, t("flash.c7.radio")), h("dd", {}, c.model ? S().radio.name : t("flash.c7.radio_unconfirmed"))),
				h("p", {}, t(c.how === "usmart" ? "flash.usmart.led" : noScreen() ? "flash.c7.connect.led_rom_noscreen"
					: `flash.c7.connect.led_${{ rfoundry: "rfoundry", bridge: "bridge" }[c.how] || "rom"}${hasLed() ? "" : "_noled"}`),
					...(asks && !restart ? [] : [" ", t("flash.c7.connect.continuing")])));
			if (restart) {
				await sleep(S().fakeC7 ? 400 : 1500);
				if (gone()) return;
				return restartNow();
			}
			if (asks) {
				const wait = otherChip() ? h("p", { class: "muted" }, t("flash.c7.connect.checking")) : null;
				if (wait) body.append(wait);
				const first = !otherChip() || await st.committed(C().app_start);
				if (otherChip() && first && !c.second) c.stub = await askSecond(c, st);
				wait?.remove();
				if (gone()) return;
				if (otherChip() && !(first && c.second === "complete")) {
					body.append(notice(t(first && c.second === "unknown" ? "flash.second.unknown" : "flash.f4.left_incomplete"), "action"));
					return act(button(t("flash.c7.connect.continue"), () => onReady(), { primary: true }));
				}
				return act(button(t("flash.c7.connect.restart"), () => restartNow(), { quiet: true }),
					button(t("flash.c7.connect.continue"), () => onReady(), { primary: true }));
			}
			await sleep(S().fakeC7 ? 400 : 1500);
			onReady();
		} catch (e) {
			await endPass();
			c.stub = null;	// not checked: no later step may use it
			show({ led: "wait", screen }, errorNotice(ctx.errorText(e)));
			act(button(t("flash.c7.connect.try_again"), () => find(), { primary: true }));
		}
	};

	// a cable whose reading stopped (the device lost) is chosen again: the session forgets it before anything uses it
	if (c.stream?.lost) {
		dropC7();
		c.dropped = true;
	}
	if (c.stub && c.stream) {
		// already connected (back from a later step): check the stub still answers
		const st = c.stub;
		c.leaveRead?.abort();	// Back from the check step while it reads: that read stops first
		Promise.resolve(c.readDone).then(() => quiet(c)).then(() => st.attach()).then((ok) => (ok ? ready(t("flash.c7.connect.still"), st) : cableStep()), () => cableStep());
	} else if (c.stream) find();	// the update task opened the cable and met RadioFoundry already (adoptCable)
	else {
		cableStep(c.dropped ? { text: t("flash.c7.connect.lost") } : null);
		c.dropped = false;
	}
	return box;
}

// Past an install that stopped part way the radio has no complete firmware: it stays on, and the loader finishes it
function noFirmwareNotice(text = "flash.stub.no_firmware") {
	return h("div", { class: "notice action" }, h("p", {}, h("b", {}, t("flash.stub.no_firmware_title"))), h("p", {}, t(text)));
}

// What a stop or a refused restart says: the no-firmware notice only after an erase of ours (mayBeIncomplete), never
// for a loader that merely doesn't answer
function stoppedNotice() {
	return S().c7?.stub?.mayBeIncomplete() || (otherChip() && S().c7?.second === "stopped") ? noFirmwareNotice() : retryHelp();
}

// A restart refused: why, where the second chip is the reason
function refusedNotice() {
	const second = S().c7?.second;
	if (second === "stopped") return noFirmwareNotice("flash.second.stopped");
	return second === "unknown" && !S().c7.stub?.mayBeIncomplete() ? notice(t("flash.second.unknown"), "action") : stoppedNotice();
}

// Leave loader mode: the chip restarts into whatever firmware is in flash. The session forgets its loader and cable.
// Never a radio whose application's start sector reads blank (an install stopped part way), nor one whose state can't
// be read (fails closed), nor one whose second chip has no complete firmware: false then, nothing sent
// null: the user left meanwhile (Start Over), so the cable and the page belong to another step now
async function restartRadio() {
	const c = S().c7, s = c.stream, left = () => S().c7 !== c || c.stream !== s;
	if (!c.stub) return false;		// no loader, nothing restarted
	await busy(true);
	holdBack(true);
	try {
		await restartAll();
		await loaderGone(c);
	} catch (e) {
		c.log.add(`the radio was not restarted: ${e.message}`);
		return left() ? null : false;	// refused, or not confirmed
	} finally {
		if (S().c7 === c) holdBack(false);
		if (S().c7 === c || !S().writing) await busy(false);	// not while the next step has a transfer of its own
	}
	if (left()) return null;
	await dropC7();
	return true;
}

// After a verified write of the first chip whose restart was refused: whether the radio must stay as it is, because the
// second one isn't confirmed or what was written is no complete firmware
function secondUnconfirmed(c) {
	if (otherChip() && c.stub?.mayBeIncomplete()) return true;
	if (!otherChip() || c.second === "complete") return false;
	c.second ||= "unknown";
	return true;
}

// Try Again for a refused restart. A loader that is gone (the cable unplugged) is looked for again by the Restart task
async function restartAgain(retry) {
	const c = S().c7;
	if (c.firstLeft && !c.stream?.lost) return retry();	// the second chip's loader is gone by now, as it should be
	await busy(true);	// no other step may use the cable meanwhile
	let gone;
	try {
		// one failed exit can be a poor cable on a radio that is still on: the same refusal again, with its way on. A second
		// one in a row is a radio that was switched off
		const stuck = c.passing && otherChip() && !(await endPass());
		c.stuck = stuck ? (c.stuck || 0) + 1 : 0;	// in this connection, since the cable last came back (endPass)
		gone = !(c.stuck === 1 && !c.stream?.lost) && await stale(c, { ask: true, retries: 6 });
	} finally {
		await busy(false);
	}
	if (!gone) return retry();
	if (!S().radio.second_of) {
		S().task = "restart";
		S().step = ctx.stepsFor()[0] === "radio" ? 1 : 0;
	}
	ctx.render();
}

// A restart refused (no complete firmware, or a state that can't be read): ask again, or install, which the loader
// still running carries out. The install starts with this session's loader, so nothing is looked for again
// go: the way on where the second chip could not be checked (the install's done step), or null: the visit ends
function refusedRestartActions(retry, go = null) {
	const install = button(t("flash.task.install"), () => {
		S().task = "install";
		S().step = ctx.stepsFor()[0] === "radio" ? 1 : 0;	// the radio is known: no other one can be picked by mistake
		ctx.render();
	}, { primary: true });
	// only an installation changes a second chip that stopped part way
	const again = button(t("flash.c7.connect.try_again"), () => {
		for (const b of acts) b.disabled = true;	// none of them may use the loader or leave the step while it is asked
		return restartAgain(retry);
	}, { quiet: true }), second = S().c7?.second;
	const acts = second === "stopped" ? [install] : second === "unknown" && !S().c7.stub?.mayBeIncomplete()
		? [again, go ? button(t("flash.c7.connect.continue"), go, { primary: true }) : button(t("flash.nav.finish"), () => ctx.reset(), { primary: true })] : [again, install];
	return acts;
}

// after: what the task records before the step is drawn again (the backup task's finished screen). wrong: the radio is
// not the one the page was told: a refused restart stops there
function leaveLoaderButton(label = t("flash.c7.leave"), after = null, wrong = false) {
	const b = button(label, async () => {
		b.disabled = true;	// one reset: a second click would reach a radio that is already restarting
		const ok = await restartRadio();
		if (ok === null) return;
		if (!ok) {
			const box = h("div", {}, refusedNotice());
			if (!wrong) box.append(...refusedRestartActions(() => { box.replaceWith(b); b.disabled = false; b.click(); }));
			return b.replaceWith(box);
		}
		after?.();
		ctx.render();
	}, { primary: true });
	return b;
}

// The Restart task: a radio left in loader mode goes back to normal operation, with no backup or install
export function restartView() {
	return connectPanel(() => {}, { restart: true });
}

export function connectView() {
	return connectPanel(() => ctx.next(), { onUpdateMode: () => {
		session().analysis = { firmware: "unknown", slot: null, codec: null };
		ctx.next();
	} });
}

// ---------------------------------------------------------------------------------------------------------------
// check: back up, find out what is installed, decide the codec

// The slot this browser kept for a board this one takes its codec from
async function keptDonorSlot() {
	let slot = null;
	for (const id of c7.codecDonors(C(), boardId())) slot ||= await getBlob(store("slot", id));
	return slot;
}

// Whether an install gets its codec without the program memory, by the rules of decide: from the radio's codec slot, or
// from one this browser kept
async function codecKnown(slot) {
	return !!(await c7.decide(C(), boardId(), { slotInFlash: (await c7.parseSlot(C(), boardId(), slot)) ? slot : null,
		donorSlot: await keptDonorSlot(), savedSlot: await getBlob(store("slot")) }));
}

// The factory calibration, from what was read already where it can be, else read by itself. c.calCopies: the bundle
// parts it gives; c.calFound: whether a copy is the calibration. A data flash radio's is the page the stock codeplug area
// names (c.calArea keeps that area for a backup without the whole data memory); a NAND radio's are the two sectors its
// profile names, each a copy when it starts with the profile's magic.
async function readCalibration(c, prog) {
	const progress = (d, n) => prog.set(d, n, t("flash.c7.check.cal"));
	const lay = calLayout();
	if (!lay) {
		c.calFound = false;
		c.calCopies = [];
		return;
	}
	if (lay.area) {
		c.calArea = c.q128 ? c.q128.subarray(0, lay.area) : await c.stub.dump("q128", 0, lay.area, { progress });
		const at = c7.findCalibration(c.calArea, lay);
		c.calFound = at >= 0;
		c.calCopies = c.calFound ? [{ file: "calibration.bin", what: "c7000-calibration", addr: at, data: c.calArea.slice(at, at + 0x1000) }] : [];
		return;
	}
	const sector = async (mem, addr, whole) => (whole ? whole.slice(addr, addr + 0x1000) : await c.stub.dump(mem, addr, addr + 0x1000, { progress }));
	const inNand = await c7.findNandCalibration((a) => sector("nand", a, c.q128), lay);
	const copies = [
		{ where: "nand", file: "calibration.bin", what: "c7000-calibration-nand", ...inNand },
		{ where: "progmem", file: "calibration-program-memory.bin", what: "c7000-calibration-progmem", addr: C().progmem_base + lay.progmem,
			data: await sector("progmem", lay.progmem, c.progmem) }];
	const { found, missing, keep } = c7.calibrationCopies(copies, lay.magic);
	c.calFound = found;
	c.calMissing = missing;
	c.calCopies = keep.map(({ where, ...p }) => p);
}

// The notice for a calibration found in one copy only, or null
const calOneCopy = (c) => (c.calMissing ? notice(t("flash.c7.backup.cal_one_copy", { where: t(`flash.c7.cal_where_${c.calMissing}`) }), "info") : null);

// The backup choices, shared by the install's first step and the backup task: the program memory, the factory
// calibration and the whole data memory, each with its size from the board profile. The data memory holds the
// calibration (a NAND radio's main copy), so choosing that one includes it; a program memory that holds a calibration
// copy says so. Each says how long it takes; refresh() says it again once the radio has counted its blank sectors
// (sizeUp).
function backupOptions(want, { firstInstall = false, text = (k) => t(`flash.c7.backup.${k}_text`) } = {}) {
	const box = {}, times = {};
	// restore writes back the program memory only (restoreView): without it the backup can't restore the radio's firmware
	const noProgmem = notice(t("flash.c7.backup.no_progmem"), "info");
	const showNote = () => { noProgmem.hidden = !!want.progmem; };
	const opt = (k, title, why, disabled = false) => h("label", { class: "toggle" },
		box[k] = h("input", { type: "checkbox", checked: want[k], disabled, onchange: (e) => {
			want[k] = e.target.checked;
			if (k === "q128" && box.cal) { box.cal.checked = want.cal || want.q128; box.cal.disabled = want.q128; }
			showNote();
		} }),
		h("span", {}, h("b", {}, title), h("span", { class: "why" }, why, " ", times[k] = h("span", { "data-time": k }))), h("span"));
	const mb = (n) => `${n / 0x100000} MB`;
	const calSpan = calLayout()?.area || 0x2000;	// the codeplug area, or the two copies
	const spans = { progmem: ["progmem", progSize()], cal: [dataMem(), calSpan], q128: [dataMem(), dataSize()] };
	const refresh = () => { for (const [k, el] of Object.entries(times)) el.textContent = readTime(...spans[k]); };
	const calInProgmem = calLayout()?.progmem !== undefined;
	const el = h("div", {},
		calInProgmem ? opt("progmem", t("flash.c7.check.opt_progmem_whole", { size: mb(progSize()) }), t("flash.c7.check.opt_progmem_whole_text"), firstInstall)
			: opt("progmem", t("flash.c7.check.opt_progmem", { size: mb(progSize()) }), text("progmem"), firstInstall),
		hasCal() ? opt("cal", t("flash.c7.check.opt_cal"), t(calInProgmem ? "flash.c7.check.opt_cal_copies_text" : "flash.c7.check.opt_cal_text"), want.q128) : null,
		opt("q128", t("flash.c7.check.opt_q128", { size: mb(dataSize()) }), text("q128")), noProgmem);
	if (box.cal) box.cal.checked = want.cal || want.q128;
	showNote();
	refresh();
	el.refresh = refresh;
	return el;
}

// What the install's first step reads unless the user changes it: on a first install the program memory (required) and
// the calibration, on a RadioFoundry update only what it needs (the codec slot) and the calibration. All channels and
// settings only when asked: the whole data memory at 115200 baud can take many minutes.
export const backupChoices = (firstInstall, cal) => ({ progmem: firstInstall, cal, q128: false });

const dataSize = () => session().stub?.size?.[dataMem()] || c7.dataMemSize(S().radio, dataMem(), MEM[dataMem()].size);	// a whole data memory read (Stub.dump)

// How long reading bytes of a memory takes (c7.readSeconds): from the radio's own count of its blank sectors once
// there is one, the cable's rate measured on this radio once something was read, else the board's stated rate or the
// worst case (every sector used)
const estimateFor = (mem, bytes) => c7.readSeconds(bytes, { sizing: session().size?.[mem], rate: session().rate,
	plainRate: mem === "progmem" ? flash().read_rate : null });
const secondsFor = (mem, bytes) => estimateFor(mem, bytes).seconds;

// A range where packing makes a minute or more of difference: how much of a memory is used is counted, how well it
// packs is not (a full contacts list may take three times as long as the short end)
function readTime(mem, bytes) {
	const { seconds: s, least, upTo } = estimateFor(mem, bytes);
	if (upTo) return t("flash.c7.time_upto_min", { n: Math.max(1, Math.ceil(s / 60)) });
	const lo = Math.max(1, Math.round((least ?? s) / 60)), hi = Math.round(s / 60);
	if (s - (least ?? s) >= 60 && lo < hi) return t("flash.c7.time_range_min", { lo, hi });
	return s < 60 ? t("flash.c7.time_s", { n: Math.max(5, Math.round(s / 5) * 5) }) : t("flash.c7.time_min", { n: Math.round(s / 60) });
}

// Count the blank sectors of the memories the choices read, once per connection, so their times are this radio's
// (a few seconds; capped by c7.blankCount's deadline). Nothing else may use the stub meanwhile: quiet() ends it first.
function sizeUp(c) {
	if (!c.stub || viaIap()) return Promise.resolve();
	c.stopSizing = false;
	return (c.sizing ||= (async () => {
		c.size ||= {};
		const stop = () => c.stopSizing;
		try {
			c.size.progmem ||= await c7.blankCount(c.stub, "progmem", 0, progSize(), { stop });
			if (!stop()) c.size[dataMem()] ||= await c7.blankCount(c.stub, dataMem(), 0, dataSize(), { stop });
		} catch (e) {
			c.log.add(`counting blank sectors: ${e.message}`);	// the estimates stay the fixed ones
		} finally {
			c.sizing = null;
		}
	})());
}

// After sizeUp: whether the step that asked still has its radio. Start over during the count (a lost cable makes it
// slow) clears the radio and the session, and the late refresh threw on the radio's read rate (OPENDIGITALRADIO-39)
const sizedFor = (c) => S().c7 === c && !!S().radio;

// Before anything else talks to the stub: the count stops after the window it is on
async function quiet(c) {
	c.stopSizing = true;
	await c.sizing;
	// the connection may have dropped meanwhile (the cable pulled, the count failing on a lost device): said plainly
	if (!c.stub) throw new StubError(t("flash.c7.write.lost"));
}

export function checkView() {
	const c = session();
	const out = h("div", { class: "flasher" });
	const forward = S().forward;
	// through the factory update mode nothing of the stub runs: the radio is off until the install's own step
	const top = radioTop(S().radio, viaIap() ? { led: "off", screen: "any", note: t("flash.iap.check_top") }
		: { led: "wait", screen: screenNow() }, { hasLed: hasLed() });
	// a second chip that answers the first (connectPanel secondState) runs RadioFoundry, though nothing named its build
	const firstInstall = !c.rfoundry && !c.secondUp;
	// what is read may be the radio's only copy of its original firmware (originalReplaced)
	const original = firstInstall && !c.replaced;
	// an update reads nothing but the codec slot unless the user asked for a backup (S.updateBackup); so does the second
	// chip's part of an install that follows the first's by itself, when that chip runs RadioFoundry already
	const update = (S().task === "update" && !S().updateBackup) || (secondPart() && !!c.secondUp);
	// a second chip's part of an install reads what the user chose for the radio's own chip, without asking again
	const carried = secondPart() && !update && S().chain.want ? S().chain.want : null;
	const want = (S().c7want ||= update ? { progmem: false, cal: false, q128: false }
		: carried ? { ...carried, cal: carried.cal && hasCal() } : backupChoices(firstInstall, hasCal()));
	if (viaIap() && !c.analysis) c.analysis = { firmware: "unknown", slot: null, codec: null };
	const items = {};
	const item = (key, title) => (items[key] = h("li", { "data-state": "" }, h("span", {}, h("b", {}, title), h("span", { class: "small muted" }))));
	const say = (key, state, text = "") => {
		items[key].dataset.state = state;
		items[key].querySelector(".small").textContent = text;
	};
	const checks = h("ul", { class: "c7-checks" }, item("progmem", t("flash.c7.check.progmem")), item("cal", t("flash.c7.check.cal")),
		item("q128", t("flash.c7.check.q128")), item("what", t("flash.c7.check.what")), item("codec", t("flash.c7.check.codec")), item("saved", t("flash.c7.check.saved")));
	const prog = progressBar();
	const status = h("div");
	const options = backupOptions(want, { firstInstall,
		text: (k) => t(k === "q128" ? "flash.c7.check.opt_q128_text" : original ? "flash.c7.check.opt_progmem_first" : "flash.c7.check.opt_progmem_text") });
	const run = button(t("flash.c7.check.run"), () => go(), { primary: true });
	// A first install may take the codec from the stock file instead of the program memory read: before the reading
	// starts, or by stopping it. The firmware in the radio is then not backed up; the stock file restores it.
	const canSkip = firstInstall && !viaIap() && !!c.stub && !carried;
	let reading = null;	// the program memory read's AbortController, while it runs
	const skipTitle = h("b");
	const skip = canSkip ? h("div", { class: "notice action" }, h("p", {}, skipTitle),
		h("p", {}, t("flash.c7.check.skip_text")), button(t("flash.c7.check.skip_button"), () => go({ skipFirmware: true }))) : null;
	// the time the way out saves: the program memory read, less the codec area it still reads
	const refreshSkip = () => {
		const lay = C().boards[boardId()];
		const saved = secondsFor("progmem", progSize()) - secondsFor("progmem", lay.slot[1] - lay.slot[0]);
		skipTitle.textContent = saved < 90 ? t("flash.c7.check.skip_title_s", { n: Math.max(10, Math.round(saved / 10) * 10) })
			: t("flash.c7.check.skip_title", { n: Math.round(saved / 60) });
	};
	if (skip) refreshSkip();
	const stopRead = canSkip ? button(t("flash.c7.check.skip_stop"), () => reading?.abort()) : null;
	if (stopRead) stopRead.hidden = true;
	// through update mode the step only chooses the codec (nothing can be read): no backup list, no lead
	const onlyCopy = original && !viaIap() && !carried && !S().radio.flash.stock_download ? h("div", { class: "notice action" },
		h("p", {}, h("b", {}, t("flash.c7.check.only_copy"))), h("p", {}, t("flash.c7.check.only_copy_text"))) : null;
	const checkLeft = h("div", {}, cableBanner(), viaIap() || carried ? null : h("p", {}, t(original ? "flash.c7.check.lead_first" : firstInstall ? "flash.c7.check.lead_replaced" : "flash.c7.check.lead_update")),
		onlyCopy,
		skip, options,
		checks, prog.el, stopRead, status);
	const checkSlots = chainSlots(checkLeft);
	out.append(panel(checkSlots ? t("flash.c7.write.title") : t(viaIap() ? "flash.iap.codec_title" : "flash.c7.check.title"), h("div", { class: "c7-grid" }, checkSlots || checkLeft, top.el)));
	// before the reading the choices say what happens; once it starts the progress list takes their place
	checks.hidden = prog.el.hidden = true;
	if (viaIap() || carried) options.hidden = true;
	const started = () => {
		checks.hidden = prog.el.hidden = viaIap();
		options.hidden = true;
		if (skip) skip.hidden = true;
	};
	forward(run);
	// an update without a backup has nothing to choose: the codec slot is read at once, once per cable session (after a
	// failed read the button retries; go() refuses a second read while one runs)
	if ((update || carried) && !c.analysis) {
		if (!c.autoRead) setTimeout(() => go({ skipFirmware: !!carried && !carried.progmem }), 0);
		c.autoRead = true;
	}
	// this radio's own times for the choices, counted while the user reads them
	else if (!c.analysis) sizeUp(c).then(() => { if (!sizedFor(c)) return; options.refresh(); if (skip) refreshSkip(); });

	async function go({ skipFirmware = false } = {}) {
		if (c.reading) return;	// a read started from an earlier drawing of this step still runs on the cable
		// the loader went away (a failed try below dropped it): back to the connect step, which finds the radio again
		if (!viaIap() && await stale(c)) return ctx.back();
		c.reading = true;
		if (skipFirmware) c.skippedFirmware = true;	// the stock file's way: the second chip's part goes the same way
		// Back to the connect step while this read runs: that step stops it (leaveRead) and waits for it (readDone)
		// before it talks to the stub. Both on the cable at once broke each other's frames (Sentry OPENDIGITALRADIO-1F)
		const left = (c.leaveRead = new AbortController());
		let ended;
		c.readDone = new Promise((r) => { ended = r; });
		run.disabled = true;
		diag.note(...crumbs.c7Check(want, { skipFirmware, firstInstall, how: c.how || null, rate: c.rate ? Math.round(c.rate) : null }));
		started();
		await busy(true);
		top.set({ led: "busy", screen: screenNow() });
		const lay = C().boards[boardId()];
		// a read that keeps failing says so from the second try, in the progress line, until a sector comes through
		let last = [0, 1];
		const bar = (label) => (d, n) => { last = [d, n]; prog.set(d, n, label); };
		const retrying = (fails, max) => prog.set(last[0], last[1], t("flash.c7.check.retrying", { n: fails, max }));
		try {
			await quiet(c);
			const st = c.stub;
			let t0 = performance.now();
			// firmware that an installation left incomplete is no backup worth stopping a repair for: it is read only when the
			// codec is known from nowhere else, and a read that fails doesn't end the step. Never the original firmware
			const half = want.progmem && !skipFirmware && !original && !(await st.committed(C().app_start));
			// a repair goes on past a read that failed only while the loader still answers, never past a lost cable
			const goesOn = async () => half && !left.signal.aborted && !c.stream?.lost && !!(await st.attach({ retries: 2 }).catch(() => null)) && !left.signal.aborted;
			if (half) {
				c.slot = await st.dump("progmem", lay.slot[0], lay.slot[1], { signal: left.signal, onRetry: retrying, progress: bar(t("flash.c7.check.slot")) });
				skipFirmware = await codecKnown(c.slot);
			}
			if (want.progmem && !skipFirmware) {
				say("progmem", "run", t("flash.c7.check.reading"));
				reading = canSkip ? new AbortController() : null;
				if (reading) left.signal.addEventListener("abort", () => reading?.abort(), { once: true });
				if (stopRead) stopRead.hidden = false;
				try {
					c.progmem = await st.dump("progmem", 0, progSize(), { signal: reading?.signal || left.signal, onRetry: retrying, progress: (d, n, s) => {
						bar(t("flash.c7.check.progmem"))(d, n);
						c.rate = s.wire / Math.max(0.5, (performance.now() - t0) / 1000);
					} });
				} catch (e) {
					if (left.signal.aborted || !(reading?.signal.aborted || await goesOn())) throw e;
					skipFirmware = true;	// stopped by the user, or incomplete and unreadable: on to the stock file
					if (reading?.signal.aborted) c.skippedFirmware = true;
					diag.note(reading?.signal.aborted ? "firmware read stopped for the stock file" : "incomplete firmware not read");
					c.progmem = null;
					await st.drain();
				} finally {
					reading = null;
					if (stopRead) stopRead.hidden = true;
				}
			}
			if (c.progmem) {
				c.slot = c.progmem.subarray(lay.slot[0], lay.slot[1]);
				await ctx.noteReadout(c.progmem);
				say("progmem", "ok", t("flash.c7.check.progmem_done", { sha: (await sha256(c.progmem)).slice(0, 12) }));
			} else {
				say("progmem", "run", t("flash.c7.check.reading_slot"));
				c.slot = (half && c.slot) || await st.dump("progmem", lay.slot[0], lay.slot[1], { signal: left.signal, onRetry: retrying, progress: bar(t("flash.c7.check.slot")) });
				say("progmem", "skip", t(half ? "flash.c7.check.progmem_incomplete" : skipFirmware ? "flash.c7.check.progmem_stock" : "flash.c7.check.progmem_skipped"));
			}
			if (want.q128) {
				say("q128", "run", t("flash.c7.check.reading"));
				t0 = performance.now();
				c.q128 = await st.dump(dataMem(), 0, dataSize(), { signal: left.signal, onRetry: retrying, progress: bar(t("flash.c7.check.q128")) });
				c.nandEcc = st.ecc;
				say("q128", "ok", t("flash.c7.check.q128_done", { sha: (await sha256(c.q128)).slice(0, 12) }));
			} else say("q128", "skip", t("flash.c7.check.q128_skipped"));
			// the program memory holds a copy of the calibration: without it the calibration is read by itself
			let calFailed = null;
			if (want.cal || want.q128 || (half && !c.progmem && hasCal())) {
				say("cal", "run", t("flash.c7.check.reading"));
				try {
					await readCalibration(c, prog);
				} catch (e) {
					if (!(await goesOn())) throw e;
					calFailed = e;
					c.log.add(`the calibration was not read: ${e.message}`);
				}
				if (calFailed) say("cal", "bad", t("flash.c7.check.cal_failed"));
				else say("cal", c.calFound ? "ok" : "bad", !c.calFound ? t("flash.c7.check.cal_missing")
					: c.calMissing ? t("flash.c7.check.cal_one_copy", { where: t(`flash.c7.cal_where_${c.calMissing}`) }) : t("flash.c7.check.cal_done"));
			} else say("cal", "skip", t("flash.c7.check.q128_skipped"));
			prog.set(1, 1, t("flash.c7.check.done"));
			top.set({ led: "wait", screen: screenNow() });

			// what runs on the radio, and its codec
			const slotInfo = await c7.parseSlot(C(), boardId(), c.slot);
			// without the program memory: RadioFoundry (an update), or a first install whose codec comes from the stock file
			c.analysis = c.progmem ? await c7.analyze(c.progmem, C(), boardId())
				: { firmware: firstInstall ? "unknown" : "rfoundry", notRead: firstInstall, slot: slotInfo, codec: null };
			const fw = c.analysis.firmware;
			if (firstInstall && fw === "rfoundry" && onlyCopy) onlyCopy.hidden = true;
			c.replaced ||= firstInstall && fw === "rfoundry";
			say("what", c.analysis.notRead ? "skip" : fw === "unknown" ? "bad" : "ok", runsNow());
			if (slotInfo) {
				c.slotBytes = c.slot.slice(0, slotInfo.length);
				await putBlob(store("slot"), c.slotBytes);
			}
			// redundancy: before anything is written, this browser keeps the program memory and the codec
			if (c.progmem) {
				const kept = await putBlob(store(original && fw !== "rfoundry" ? "progmem-before-rfoundry" : "progmem"), c.progmem);
				if (c.analysis.codec) await putBlob(store("slot"), c7.slotBytes(C(), boardId(), c.analysis.codec));
				await saveBundle();
				say("saved", "ok", t(kept ? "flash.c7.check.saved_both" : "flash.c7.check.saved_download", { name: c.backupName }));
			} else if (c.q128 || ((c.analysis.notRead || half) && c.calCopies?.length)) {
				// what was read is saved even without the program memory: the data memory chosen, or the calibration
				await saveBundle();
				say("saved", "ok", t("flash.c7.check.saved_as", { name: c.backupName }));
			} else say("saved", c.slotBytes ? "ok" : "skip", c.slotBytes ? t("flash.c7.check.saved_slot") : "");
			await decideView();
		} catch (e) {
			if (left.signal.aborted) return;	// the user left the step: nothing to say here, and the stub is the connect step's
			say("progmem", items.progmem.dataset.state === "run" ? "bad" : items.progmem.dataset.state);
			fill(status, errorNotice(t("flash.c7.check.failed", { error: ctx.errorText(e) })), stoppedNotice());
			if (!viaIap()) await stale(c, { ask: true });	// Try Again then starts at the connect step
			run.disabled = false;
		} finally {
			c.reading = false;
			c.leaveRead = null;
			await busy(false);
			ended();
		}
	}

	// The codec: kept, carried over from the stock firmware, taken from this browser or a file, or (if asked) none
	async function decideView() {
		const saved = await getBlob(store("slot"));
		const slotInFlash = c.slotBytes && (await c7.parseSlot(C(), boardId(), c.slotBytes)) ? c.slotBytes : null;
		// a version 1 slot from before the codec moved, on the radio or saved here, rebuilt (c7000v1.js, temporary)
		const movedSlot = slotInFlash ? null : (await upgradeSlot(C(), boardId(), c.slot)) || (saved ? await upgradeSlot(C(), boardId(), saved) : null);
		// a board that runs another board's codec (a second SoC, the main SoC's): the slot this browser kept for that board, from its
		// own install moments ago, goes on as it is, so the user gives no file for it
		const donorSlot = await keptDonorSlot();
		c.decision = await c7.decide(C(), boardId(), { slotInFlash, movedSlot, donorSlot, savedSlot: saved, flashCodec: c.analysis.codec,
			fileCodec: c.fileCodec, allowNone: S().c7none });
		const d = c.decision;
		// a slot made from a file (or taken from the first SoC) is kept here too, as one from the radio's own read is
		// above: a later install, or a second SoC that takes this one's codec, finds it
		if (d?.mode === "write" && d.slot && ["file", "image", "first"].includes(d.source)) await putBlob(store("slot"), d.slot);
		diag.note(...crumbs.c7Decision(d, c.analysis, c.fileCodec));
		const text = !d ? t("flash.c7.codec.missing") : d.mode === "keep" ? t("flash.c7.codec.keep")
			: d.mode === "none" ? t("flash.c7.codec.none") : t(`flash.c7.codec.from_${d.source}`, { name: d.name || "", tag: String(d.tag ?? "").padStart(3, "0") });
		// a first install that skipped the program memory read expects the codec from the stock file: not a problem yet
		const waiting = !d && c.analysis.notRead;
		say("codec", d ? (d.mode === "none" ? "bad" : "ok") : waiting ? "skip" : "bad", waiting ? t("flash.c7.codec.from_stock_next") : text);
		// any vendor file: a .bin, a readout or the vendor's zip, opened as on every radio's page (vendorfile.js)
		// a file that gives no codec is explained (explain.js), with what each file in the pick is; what was picked goes into
		// error reports (S.vendorPick)
		// a file that fails leaves a fresh picker under its notice, so another file can be tried
		const makePick = () => filePicker(t("flash.c7.codec.pick"), ".bin,.zip", async (f) => {
			let opened = null;
			try {
				S().vendorPick = { picked: { name: f.name, size: f.data.length, sha256: await sha256(f.data) }, opened: null, problem: null };
				opened = await openVendorFile(f.name, f.data, ctx.fb(), boardId());
				S().vendorPick.opened = opened;
				// the file for a problem report and the trail, as on the other radios' codec step
				S().picked = { name: f.name, data: f.data };
				// a pick with no file for this radio logs why, not an empty record
				diag.note(...crumbs.filePicked(S().vendorPick.picked, opened.best || { problem: pickProblem(opened, boardId()), why: whyNot(opened) }));
				const got = opened.best?.match;
				if (got?.kind !== "codec") {
					const lines = describeVendorFile(opened, ctx.fb(), boardId());
					// the file picker and the install without the codec stay under the problem: another file is one click away
					fill(status, ctx.problemNotice(pickProblem(opened, boardId()), { offer: analysisCandidate(opened, ctx.fb(), boardId()) }),
						h("details", { class: "small" }, h("summary", {}, t("flash.codec.stock_report")), h("ul", {}, lines.map((l) => h("li", {}, l)))), action());
					return;
				}
				c.fileCodec = got.codec;
				S().vendorPick.decision = { mode: "write", source: "file" };
				await decideView();
			} catch (e) {
				// a codec the page identified but can't put in the slot (no map, a check failing): the file is offered
				c.fileCodec = null;
				const used = opened?.best;
				fill(status, ctx.failureNotice(e, used ? { name: used.path.split("/").pop(), data: used.data } : null), action());
			}
		});
		// the way to a codec: pick a file, or go on without one. Drawn again, with a fresh picker, under a pick that gave none
		const action = () => d ? null : h("div", { class: "notice action" }, h("strong", {}, t("flash.c7.codec.action")), h("p", {}, codecActionText()), makePick(),
			h("p", { class: "small" }, h("a", { href: "#", onclick: async (e) => { e.preventDefault(); S().c7none = true; await decideView(); } }, t("flash.c7.codec.without"))));
		fill(status, viaIap() && d ? h("p", { class: "c7-big" }, h("b", {}, text)) : null, untriedOffer(c) || mapOffer(c), action(),
			// through update mode the user chose this a moment ago, on this step: the way back to the file, not the why
			d && d.mode === "none" ? (viaIap() ? h("p", { class: "small" }, h("a", { href: "#", onclick: async (e) => { e.preventDefault(); S().c7none = false; await decideView(); } }, t("flash.c7.codec.with_file")))
				: noCodecNotice(c.analysis?.notRead)) : null,
			c.progmem ? h("p", { class: "small" }, h("a", { href: "#", onclick: (e) => { e.preventDefault(); saveBundle(); } }, t("flash.c7.check.download_again"))) : null,
			h("details", { class: "small" }, h("summary", {}, t("flash.c7.log")), c.log.el));
		forward(button(t("flash.nav.to_write"), () => ctx.next(), { primary: true, disabled: !d }));
		// an update that keeps the codec has nothing to decide here: on to the write, once (Back still shows this step).
		// The second chip's part of an install goes on with any codec the page found for it (none only when the user
		// chose an install without one)
		if (!c.autoNext && ((update && d?.mode === "keep") || (secondPart() && d && (d.mode !== "none" || S().c7none)))) {
			c.autoNext = true;
			ctx.next();
		}
	}


	// Why no codec was found, and what to select instead. A stock radio whose codec is a build without a recipe is
	// named, so the message says that the backup is fine and only the codec needs a file
	function codecActionText() {
		// a board that runs another board's codec, with no slot of that board saved here: that board's file
		if (c7.codecDonors(C(), boardId()).length) return t("flash.c7.codec.action_first", { codec_version: flash().codec_version || "" });
		if (viaIap()) return t(`flash.factory.codec_${factoryRoute(S().radio, S().data.fb).needs}`);
		if (c.analysis?.notRead) return t("flash.c7.codec.action_stock");
		if (!stockRadio()) return t("flash.c7.codec.action_text");
		const file = { model: S().radio.model, codec_version: flash().codec_version || "" };
		if (!c.analysis?.otherCodec) return t("flash.usmart.codec.action_text", file);
		// named as flash.stock_versions name it (iapui.js too); the image's own string carries another batch code
		// as the radio reported it (the variant filled in), else the image's own string by the build's number
		const v = c.progmem && stockVersion(c.progmem, flash().stock_versions);
		const version = S().variant?.version || (v ? stockName(flash(), v.slice(-3)) : t("flash.usmart.codec.version_unknown"));
		return t("flash.usmart.codec.action_other", { ...file, version });
	}

	// what the radio runs, as the list says it
	function runsNow() {
		return c.rfoundry ? t("flash.c7.check.is_rfoundry", { git: c.rfoundry.git }) : c.secondUp ? t("flash.second.check.is_rfoundry") : fwName(c);
	}

	// Coming back to this step: what was read is still here
	if (c.analysis) {
		say("progmem", c.progmem ? "ok" : "skip");
		say("q128", c.q128 ? "ok" : "skip");
		say("cal", c.calCopies ? (c.calFound ? "ok" : "bad") : "skip");
		say("what", "ok", runsNow());
		if (c.backupName) say("saved", "ok", t("flash.c7.check.saved_as", { name: c.backupName }));
		run.disabled = true;
		started();
		prog.el.hidden = true;
		decideView();
	}
	return out;
}

async function saveBundle() {
	const c = session();
	const parts = [];
	if (c.progmem) parts.push({ file: "program-memory.bin", what: "c7000-progmem", addr: C().progmem_base, data: c.progmem, complete: true });
	if (c.q128) parts.push(dataMem() === "nand" ? { file: "nand.bin", what: "c7000-nand", addr: 0, data: c.q128, complete: true }
		: { file: "data-memory.bin", what: "c7000-data", addr: 0, data: c.q128, complete: true });
	else if (c.calArea) parts.push({ file: "original-channels.bin", what: "c7000-data-start", addr: 0, data: c.calArea, complete: true });
	for (const p of c.calCopies || []) parts.push({ ...p, complete: true });
	if (!parts.length) return;
	const fwNow = c.rfoundry ? { kind: "rfoundry", git: c.rfoundry.git, codec: c.rfoundry.codec, features: c.rfoundry.features } : { kind: c.analysis?.firmware === "stock" ? "stock" : "unknown",
		version: c.analysis?.codec ? `with the ${String(c.analysis.codec.profile.tag).padStart(3, "0")} codec` : null };
	const meta = { radio: { board: S().radio.id, name: S().radio.name, model: S().radio.model, chip: null, jedec: c.jedec }, firmware_now: fwNow, contents: parts.map((p) => p.what).join("+"),
		notes: [t(dataMem() === "nand" ? "flash.c7.bundle_note_nand" : "flash.c7.bundle_note", { progmem: `${progSize() / 0x100000} MB`, data: `${dataSize() / 0x100000} MB` })],
		// the NAND sectors whose ECC failed: nand.bin holds them as the chip does, uncorrected (Stub.dump)
		...(c.q128 && c.nandEcc?.length ? { nand_ecc: c.nandEcc.map((a) => `0x${a.toString(16)}`) } : {}) };
	const bytes = await makeBundle(meta, parts, { git: S().data.site.git, url: location.origin });
	c.backupName = bundleName(meta);
	download(c.backupName, bytes, "application/zip");
	S().lastBackup = { name: c.backupName, data: bytes };
	c.backupSaved = true;
}

// What the check step calls the firmware found. A radio read through its debug console may run a stock version this
// page has no codec recipe for, and one reached only through update mode was not read at all.
function fwName(c) {
	if (c.analysis?.notRead) return t("flash.c7.check.is_not_read");
	if (c.how === "iap" && !c.progmem) return t("flash.iap.check_is");
	if (stockRadio() && c.analysis.firmware === "unknown") return t("flash.usmart.check_is_other");
	// RadioFoundry found in the flash read, with no answer from it to name the build (a radio reached in update mode)
	if (c.analysis.firmware === "rfoundry") return t("flash.c7.check.is_rfoundry_read");
	return t(`flash.c7.check.is_${c.analysis.firmware}`);
}

function retryHelp() {
	return h("div", { class: "notice info" }, h("p", {}, t(romEntry(C(), boardId()) === null ? "flash.c7.retry_safe" : "flash.c7.retry_safe_rom")),
		h("p", { class: "small" }, t("flash.c7.retry_how")));
}

// ---------------------------------------------------------------------------------------------------------------
// write

// What a sector's square shows before the write. Below the application: the bootloader, never written; on a board
// the boot ROM starts directly there is none, so the flag sector is to write (last) and the rest is unused space
export const startState = (c, board, addr) => addr >= c.app_start ? "" : addr === 0 && romEntry(c, board) !== null ? "todo" : "boot";

// The program memory as a grid of 4 KB sectors: not written, unchanged, to write, written
function sectorMap(c) {
	const n = c.progmem_size / c.sector;
	const cells = Array.from({ length: n }, (_, i) => h("span", { "data-s": startState(c, boardId(), i * c.sector) }));
	const slot0 = c.boards[boardId()].slot[0] / c.sector;
	for (let i = slot0; i < n; i++) cells[i].classList.add("slot");
	const legend = (s, label) => h("li", {}, h("span", { class: "c7-map" }, h("span", { "data-s": s })), label);
	return {
		el: h("div", {}, h("div", { class: "c7-map", role: "img", "aria-label": t("flash.c7.write.map_label") }, cells),
			h("ul", { class: "c7-legend" }, legend("boot", t(romEntry(c, boardId()) === null ? "flash.c7.write.map_boot" : "flash.c7.write.map_unused")), legend("same", t("flash.c7.write.map_same")),
				legend("todo", t("flash.c7.write.map_todo")), legend("written", t("flash.c7.write.map_written")), legend("", t("flash.c7.write.map_untouched")),
				h("li", {}, t("flash.c7.write.map_slot", { addr: hex(C().progmem_base + c.boards[boardId()].slot[0]) })))),
		set(addr, state) { cells[addr / c.sector].dataset.s = state; },
	};
}

// A board the boot ROM starts directly, with no vendor loader (board.toml [flash.stub] rom_entry): the entry address its
// flag sector at program flash 0 must name for the installed application to run, else null
export const romEntry = (c, board) => c.boards[board]?.rom_entry ?? null;

// The SHA-256 of the bootloader's area (the program flash below app_start), or null when it can't be read (the write
// goes on: this is a check, not a gate). On a board the boot ROM starts directly the area's first sector, the boot
// ROM's flag, is left out: the install and the restore write that one sector (Stub.writeRomFlag), nothing else there
async function bootloaderHash(stub, c, board) {
	try {
		return await sha256(await stub.dump("progmem", romEntry(c, board) === null ? 0 : c.sector, c.app_start));
	} catch (e) {
		return null;
	}
}

// A program flash write (install or restore) framed by the bootloader check: the stub refuses writes there (protect),
// and the bootloader's bytes read before and after show it held. The trail's "write range" line says which flash was
// written, for a report of a radio that stopped working: also when the write fails part way (bootloader "not checked").
// write(onWritten) runs the write and calls onWritten(addr) for each sector written
async function guardedWrite(stub, c, board, write) {
	const sectors = [];
	const range = (bootloader) => diag.note("write range", { sectors: sectors.length, first: sectors.length ? hex(Math.min(...sectors)) : null,
		last: sectors.length ? hex(Math.max(...sectors)) : null, bootloader });
	const before = await bootloaderHash(stub, c, board);
	let res;
	try {
		res = await write((a) => sectors.push(a));
	} catch (e) {
		range("not checked");
		throw e;
	}
	const after = before ? await bootloaderHash(stub, c, board) : null;
	range(!before ? "not checked" : after === before ? "unchanged" : "changed");
	if (before && after !== before) throw new StubError(t("flash.c7.boot.changed"));
	return res;
}

// On a board the boot ROM starts directly, the flag sector writeProgram puts in while the application's start sector
// is blank (romFlag): made to name the entry, or a restore's own sector. null on any other board
function romFlagFor(stub, c, board, sector = null) {
	const entry = romEntry(c, board);
	if (entry === null) return null;
	// planned once per install (stub.flagPlan): a rerun after a drop between sector 0's erase and its program would read
	// it blank and lose the bytes past the flag
	return async () => {
		if (sector) return sector;
		if (stub.flagPlan?.entry !== entry) stub.flagPlan = { entry, sector: romFlagSector(await stub.dump("progmem", 0, SECTOR), entry) };
		return stub.flagPlan.sector;
	};
}

// An install's program flash write: the application (and the codec slot) in the application area, each sector
// verified (Stub.writeProgram), and on a board the boot ROM starts directly its flag sector, made to name the
// application's entry, before the start sector, which comes back last: the radio reads committed only with both in.
// onSector(addr, state) as writeProgram's. Resolves {written, same}
export function installWrite(stub, c, board, start, data, onSector = () => {}) {
	return guardedWrite(stub, c, board, async (written) => {
		const each = (a, st) => {
			if (st === "written") written(a);
			onSector(a, st);
		};
		return stub.writeProgram(data, start, { appStart: c.app_start, appEnd: c.app_end, onSector: each, romFlag: romFlagFor(stub, c, board) });
	});
}

// A restore's program flash write: a whole program memory backup's application area exactly (carve: a protected
// sector keeps what the radio has). On a board the boot ROM starts directly the original firmware starts below the
// application, where nothing is written but the flag sector: the backup must start with the boot ROM's flag, the
// rest of that area on the radio must already be the backup's (checked by CRC before anything is written), and the
// backup's flag sector goes back before the start sector, so the radio starts its original firmware again
export async function restoreWrite(stub, c, board, pm, onSector = () => {}) {
	const [start, data] = c7.restoreTarget(c, pm);
	if (romEntry(c, board) !== null) {
		if (!hasRomFlag(pm)) throw new StubError(t("flash.c7.restore.no_rom_flag"));
		const below = pm.subarray(c.sector, c.app_start);
		if ((await stub.verify("progmem", below, c.sector)).length) throw new StubError(t("flash.c7.restore.boot_differs"));
	}
	return guardedWrite(stub, c, board, async (written) => {
		const each = (a, st) => {
			if (st === "written") written(a);
			onSector(a, st);
		};
		return stub.writeProgram(data, start, { appStart: c.app_start, appEnd: c.app_end, carve: true, onSector: each,
			romFlag: romFlagFor(stub, c, board, pm.slice(0, c.sector)) });
	});
}

// The write step. A radio with a second chip goes through the second chip's stages here (S.chain), each drawn by its
// own step's view into the one card of both (chainSlots)
export function writeView() {
	chainStart();
	// both SoCs through update mode: one card of its own (iapui.js iapBothView), no stages in between
	if (viaIap() && flash().second && S().firmware?.second && !S().radio.second_of) {
		S().chain = null;
		return routes.iapBothView();
	}
	if (S().c7 && S().firmware && !S().firmware.second) S().c7.oneWritten = false;	// this installation has one part
	const view = inChain("connect") ? connectView() : inChain("check") ? checkView() : writeOne();
	return view;
}

function writeOne() {
	if (viaIap()) return routes.iapWriteView();
	const c = session();
	const fw = S().firmware;
	const d = c.decision;
	const top = radioTop(S().radio, { led: "wait", screen: screenNow() }, { hasLed: hasLed() });
	const map = sectorMap(C());
	// a radio with a second chip: each chip's blocks stay in the card through the stages after its write
	if (S().chain) S().chain.maps = { ...S().chain.maps, [S().radio.second_of ? "b" : "a"]: map };
	const prog = progressBar({ stay: false })	// the careful notice says it;
	const status = h("div");
	// a variant read on the way here (the stock console) that the chosen image doesn't run: nothing is written (one in
	// development: app.js shows its notice above the step)
	const vd = variantVerdict(S(), boardId());
	if (vd && !writable(vd)) return panel(t("flash.write.title"), routes.variantStop(vd));
	let start, data;
	try {
		// an image that starts with a BL2: the application alone would be written over it
		// the radio's model in the image stamp; RadioFoundry running on the cable keeps its own
		const image = stampedImage(S(), fw, { running: c.rfoundry?.version?.model }).image;
		if (flash().bl2) checkInstallImage(image, flash().bl2);
		[start, data] = c7.target(C(), boardId(), image, d.mode === "write" ? d.slot : null);
	} catch (e) {
		return panel(t("flash.write.title"), errorNotice(ctx.errorText(e)));
	}
	const what = d.mode === "keep" ? t("flash.c7.codec.keep") : d.mode === "none" ? t("flash.c7.codec.none") : t(`flash.c7.codec.from_${d.source}`, { name: d.name || "", tag: String(d.tag ?? "").padStart(3, "0") });
	// no codec: asked once more where the click is, with the way back to the check step's file picker (which shows only
	// while "install without the codec" isn't chosen)
	const go = button(t("flash.c7.write.go"), async () => {
		if (!(await acceptVariant(variantVerdict(S(), boardId())))) return;
		if (d.mode === "none" && !(await confirmNoCodec(() => { S().c7none = false; ctx.back(); }))) return;
		write();
	}, { primary: true });
	const writeLeft = h("div", {}, cableBanner(),
			h("dl", { class: "kv-list" },
				h("dt", {}, t("flash.c7.write.firmware")), h("dd", {}, `${fw.source} (${Math.round(fw.image.length / 1024)} KB)`),
				h("dt", {}, t("flash.c7.write.codec")), h("dd", {}, what)),
			d.mode === "none" ? noCodecNotice(c.analysis?.notRead) : null,
			h("div", { class: "notice" }, h("p", {}, h("b", {}, t("flash.c7.write.careful"))), h("p", {}, t(hasLed() ? "flash.c7.write.careful_text" : "flash.c7.write.careful_text_noled"))),
			romEntry(C(), boardId()) !== null ? h("p", { class: "small muted" }, t("flash.c7.write.rom_flag")) : null,
			prog.el, status, map.el);
	const box = panel(t("flash.c7.write.title"), h("div", { class: "c7-grid" }, chainSlots(writeLeft) || writeLeft, top.el),
		h("details", { class: "small" }, h("summary", {}, t("flash.c7.log")), c.log.el));
	S().forward(go);
	// an update was asked for with its button: it writes at once, once per cable session (a failed write retries by hand).
	// So does the second chip's part of an install: the radio's own Install button started both
	if (((S().task === "update" && d.mode === "keep") || secondPart()) && !c.autoWrite) {
		c.autoWrite = true;
		setTimeout(() => write(), 0);
	}

	async function write() {
		go.disabled = true;
		S().forward(go);	// in place of Try Again: one write at a time
		holdBack(true);
		fill(status, );
		await busy(true);
		top.set({ led: "busy", screen: screenNow() });
		const started = ctx.flashStarted({ task: "install", source: fw.origin || "", radio: boardId(), firmware: String(fw.manifest.version || ""),
			variant: fw.variant || fw.manifest.variant || (fw.manifest.dev_build ? "dev" : ""), features: fw.manifest.features || "", build: fw.build || null });
		let todo = 0, done = 0;
		try {
			await quiet(c);	// a size count still running (backupView) ends before the write uses the stub
			// writeProgram reads the radio's state before any step that can fail: every message below decides from it
			if (!(await c.stub.attach({ retries: c.stub.retries }))) throw new StubError(t("flash.c7.write.lost"));
			// the stub that answers must be the one this chip's profile went to (a pass to the second chip that ended
			// leaves the first chip's stub on the cable)
			if (c.stub.configured && c.stub.v6 && c.stub.v6.board !== c.stub.configured.id) throw new StubError(t("flash.c7.write.lost"));
			// the second chip drives the radio's LEDs: red and green in turn while it writes, as they go while the radio's
			// own chip writes (its stub alone would blink both together)
			if (S().radio.second_of) await c.stub.ledSequence(ALT_LED, { repeat: true }).catch(() => {});
			// the link check before the first erase, then the one write path; a stop past the first erase carries on
			// through the same loader (keepWriting), writing only what still differs
			const res = await keepWriting(c.stub, () => {
				todo = done = 0;
				return installWrite(c.stub, C(), boardId(), start, data, (a, st) => {
					map.set(a, st);
					if (st === "todo") todo++;
					if (st === "written") { done++; ctx.flashMark(started, "first_byte"); }
					prog.set(done, todo, t("flash.c7.write.writing", { done, todo }));
				});
			}, { log: c.log.add });
			ctx.flashMark(started, "last_byte");
			prog.set(1, 1, t("flash.c7.write.verified"));
			c.log.add(`written ${res.written} sectors, ${res.same} unchanged, all verified by CRC`);
			ctx.flashFinished(started);
			c.result = res;
		} catch (e) {
			ctx.flashFinished(started, e);
			if (S().radio.second_of) await c.stub?.ledSequence([], { retries: 1 }).catch(() => {});	// the status blink again
			// the second SoC: its stub stays reachable through the first's, for a retry
			await busy(false);
			holdBack(false);
			top.set({ led: "wait", screen: "off" });
			// past the first erase the radio has no complete firmware: the loader still runs and holds its power, so the
			// radio stays on and Try Again carries on through the same loader
			const noFirmware = stoppedNotice();
			fill(status, errorNotice(t("flash.c7.write.failed", { error: ctx.errorText(e) })), noFirmware, ctx.helpLink());
			const again = button(t("flash.c7.write.again"), async () => {
					again.disabled = true;
					if (!c.stub || !(await c.stub.attach({ retries: c.stub.retries }).catch(() => false))) {
						await dropC7();
						return ctx.back(2);	// to connect: the radio has to be found again
					}
					write();
				}, { primary: true });
			S().forward(again);
			go.disabled = false;
			return;
		}
		holdBack(false);
		// The install is verified: the LED and a restart whose read fails here are no failed install
		await c.stub.ledSequence(DONE_LED).catch(() => {});
		top.set({ led: "done", screen: screenNow() });
		// with two chips the restart waits for the check of the second one
		fill(status, notice(t(otherChip() ? "flash.c7.write.verified" : "flash.c7.write.ok", { written: c.result.written, same: c.result.same }), "ok"));
		await sleep(1200);
		// the radio's own chip of two: its stub stays and takes the second chip's install through to it
		if (S().chain && !S().radio.second_of) {
			await busy(false);
			return chainToSecond(c);
		}
		await end();
	}

	async function end() {
		await busy(true);
		c.byHand = false;
		try {
			await restartAll();	// read from the radio first: never a restart without firmware
		} catch (e) {
			c.byHand = true;	// the done step asks for the off and on
			c.log.add(`the radio was not restarted: ${ctx.errorText(e)}`);
			await busy(false);
			if (secondUnconfirmed(c)) {
				fill(status, notice(t("flash.c7.write.verified"), "ok"), refusedNotice());
				S().forward(refusedRestartActions(end, () => ctx.next()));
				return;
			}
			fill(status, notice(t("flash.stub.verified_no_restart"), "ok"));
			S().forward(button(t("flash.c7.connect.continue"), () => ctx.next(), { primary: true }));
			return;
		}
		c.resetAt = Date.now();
		await busy(false);
		ctx.next();
	}
	return box;
}

// ---------------------------------------------------------------------------------------------------------------
// done: the radio restarts; RadioFoundry on it says what it runs

export function doneView() {
	const c = session();
	const top = radioTop(S().radio, { led: "off", screen: "off" }, { hasLed: hasLed() });
	// a serial update mode loader (flash.update_mode "iap") keeps the radio in update mode after the write, until the user
	// switches it off: the page says so and waits for RadioFoundry, not for a restart that doesn't come
	// So is a restart that was refused (c.byHand)
	const cycles = c.byHand || (viaIap() && flash().update_mode === "iap");
	const waiting = (ask = cycles && !tries) => h("div", {}, h("p", { class: "muted c7-big" }, spinner(), " ", t(ask ? "flash.c7.done.power_cycle" : "flash.c7.done.restarting")),
		ask ? h("p", { class: "small muted" }, t(offKey(S().radio))) : null);
	let tries = 0;
	const status = h("div", {}, waiting());
	const quiet = h("p", { class: "small muted" }, t("report.something_wrong"), " ", reportButton());
	const noAnswer = () => (noScreen() ? "flash.c7.done.no_answer_noscreen" : "flash.c7.done.no_answer");
	const doneLeft = h("div", {}, h("p", {}, t(S().chain ? "flash.second.done.lead" : "flash.c7.done.lead")), status, quiet);
	const parts = chainSlots(doneLeft);
	const box = panel(t("flash.done.title"), h("div", { class: "c7-grid" }, parts || doneLeft, top.el));
	// The user left this step (Start over, Back) while a check still runs: it must not draw into the step that replaced
	// it (as connectPanel's gone())
	let attached = false;
	const left = () => {
		if (box.isConnected) attached = true;
		return S().c7 !== c || typeof S().forward !== "function" || (attached && !box.isConnected);
	};
	const check = async () => {
		if (left()) return;
		S().forward(null);
		top.set(cycles && !tries ? { led: "off", screen: "off", knob: "cycle" } : { led: "off", screen: "off" });
		fill(status, waiting());
		// After the stub's reset RadioFoundry boots, but its host link often stays silent until a power cycle (DM-32UV every
		// time, DM-1801 Pro most times; dm32-bringup.md open items). So the first check waits only a little past the
		// boot and then asks for the power cycle; a check after one allows for the boot it starts. After the Baofeng
		// updater's end of transfer the radio starts RadioFoundry by itself with its link up (DM-32UV, hardware-dm32.md
		// 13.2), so the first check there waits as long, and the power cycle is only the fallback. The second SoC behind
		// the first: the first restarted right after it, then it reports it
		await sleep(Math.max(0, (c.resetAt || 0) + (S().fakeC7 ? 1500 : BOOT_MS) - Date.now()));
		const restartsItself = viaIap() && flash().update_mode === "baofeng";
		const asked = cycles && !tries;		// the radio is still in update mode: only the user can restart it
		let until = Date.now() + (asked ? doneLimits.cycle : tries || restartsItself ? 20000 : 6000);
		tries++;
		let p = null, heard = false, late = false, shut = null;
		while (!p && c.stream && !left()) {
			const s = c.stream;
			if (s.lost || s.fault) {	// pulled out to reach the switch, say: opened again once it is back
				if (!asked && Date.now() >= until) break;
				await sleep(doneLimits.reopen);
				if (shut !== s) try { await s.close?.(); } catch (e) { /* gone */ }
				shut = s;
				if (!left()) await reopenCable(c).catch(() => {});
				if (left() && c.stream !== s) await c.stream?.close?.();	// the user left while the port opened
				continue;
			}
			const was = (s.received || 0) + (s.lineErrors || 0);
			p = await probe(new Link(s, { timeout: 1000 }));
			// a cable that sends the page's own request back says nothing about the radio
			const echo = parseFrames(s.buf || new Uint8Array(0)).some((f) => !(f.cmd & 0x80));
			if (!heard && !echo && (s.received || 0) + (s.lineErrors || 0) > was) {
				heard = true;
				until = Math.max(until, Date.now() + doneLimits.heard);
			}
			if (Date.now() < until) continue;
			if (!asked || heard) break;
			if (!late && !p) {
				late = true;
				diag.note("verify: nothing heard, still waiting for the off and on");
				fill(status, waiting(true), ctx.helpLink());
			}
		}
		if (left()) return;
		if (!p) {
			diag.note("verify: no answer", { tries });
			top.set({ led: "off", screen: "rfoundry", knob: "cycle" });
			fill(status, notice(asked && !heard ? t("flash.err.disconnected") : `${t(noAnswer())} ${t(offKey(S().radio))}`, tries > 1 ? "bad" : ""),
				S().fakeC7 && !S().fakeC7.iap ? h("div", { class: "actions" }, button(t("flash.sim.c7_off"), () => S().fakeC7.powerOff()),
					button(t("flash.sim.c7_on"), () => S().fakeC7.powerOn())) : null,
				tries > 1 ? ctx.helpLink() : null, tries > 1 ? reportLine() : null);
			return S().forward(button(t("flash.c7.done.check"), check, { primary: true }));
		}
		if (bridged()) return secondDone(p);
		const wantCodec = c.decision?.mode !== "none";
		const good = !wantCodec || (p.codec && !["absent", "none"].includes(p.codec));
		diag.note(...crumbs.verify(p, good));
		S().reportResult = good ? "problem" : "failed";
		top.set({ led: "off", screen: "rfoundry" });
		fill(status,
			h("dl", { class: "kv-list" }, h("dt", {}, t("flash.now.firmware")), h("dd", {}, p.git)),
			notice(t(!good ? "flash.c7.done.no_codec" : wantCodec ? "flash.c7.done.ready" : "flash.c7.done.ready_fm"), good ? "ok" : "bad"), good ? null : ctx.helpLink(), good ? null : reportLine(),
			// a backup taken from a radio that ran RadioFoundry holds that RadioFoundry build, not the original firmware
			c.backupSaved ? h("p", { class: "small muted" }, t(c.rfoundry ? "flash.c7.done.backup_kept_rfoundry" : c.replaced ? "flash.c7.done.backup_kept_replaced" : "flash.c7.done.backup_kept")) : null,
			// not asked of the radio: any STUB command parks RadioFoundry's codec until the next restart (platform stub_region, core/stubentry)
			h("p", { class: "small muted" }, t(hasStubEntry() ? "flash.c7.done.next_time" : "flash.c7.done.next_time_power")),
			// a radio with a second chip and no image for it (the user's own file for the radio alone)
			S().radio.flash.second && !c.bothDone ? notice(t("flash.second.not_installed"), "info") : null);
		if (["install", "update"].includes(S().task) && !S().fakeC7) {
			const features = new Set([...String(p.features || "").split(","), ...String(S().firmware?.manifest?.features || "").split(",")]);
			if (features.has("SATELLITE_TLE"))
				status.append(h("div", { class: "notice info" }, h("p", {}, t("flash.done.satellite_tle_offer")),
					h("div", { class: "actions" }, button(t("flash.done.satellite_tle_load"), async () => {
						await dropC7();
						location.assign(`${HOME}tools/satellite/index.html`);
					}, { primary: true }))));
		}
		if (good) await bringChannels(c, status, left);
		if (left()) return;
		S().forward(button(t("flash.nav.finish"), () => ctx.reset(), { primary: true }));
		await dropC7();
	};
	// The second SoC: RadioFoundry on the first says whether it answers on the link again
	const secondDone = async (p) => {
		let flags = null;
		for (let i = 0; i < 5 && !(flags & 2); i++) {
			flags = await Stub.secondState(new Link(c.stream, { timeout: 1000 }));
			if (!(flags & 2)) await sleep(S().fakeC7 ? 100 : 1000);
		}
		const good = !!(flags & 2);
		// the radio's own chip: what it runs now, with its codec where one was installed
		const firstGood = S().chain?.firstCodec === false || (p.codec && !["absent", "none"].includes(p.codec));
		if (S().chain) S().chain.first = { git: p.git, good: firstGood };
		parts?.first(t(firstGood ? "flash.second.part.first_done" : "flash.second.part.first_bad", { git: p.git }));
		parts?.second(t(good ? "flash.second.part.second_ok" : "flash.second.part.second_failed"));
		top.set({ led: "off", screen: "rfoundry" });
		fill(status, h("dl", { class: "kv-list" }, h("dt", {}, t("flash.now.firmware")), h("dd", {}, p.git)),
			notice(t(good ? "flash.second.done.second_up" : "flash.second.done.second_down"), good ? "ok" : "bad"), good ? null : ctx.helpLink());
		S().forward(button(t("flash.nav.finish"), () => ctx.reset(), { primary: true }));
		await dropC7();
	};
	check();
	return box;
}

// After an install over the stock firmware, its channels (migrate.js convertPagedStock, writeConverted): the stock
// codeplug from the area this visit's check step read, else read from the radio now (RadioFoundry never writes there),
// converted and written through the codeplug interface. A radio whose codeplug has channels already is asked first.
// A failure leaves RadioFoundry running as it was, and the stock codeplug where it is
async function bringChannels(c, status, left) {
	const lay = calLayout();
	if (S().task !== "install" || c.rfoundry || !lay?.area || !S().radio.codeplug || !c.stream) return;
	const box = h("div");
	status.append(box);
	const prog = progressBar();
	let m, tr, conv;
	const from = c.calArea ? "backup" : "radio";
	try {
		m = await import("./migrate.js");
		const { CpsSerial } = await import("../codeplug/transport.js");
		tr = new CpsSerial(c.stream, { cable: true });
		let stock = c.calArea;
		if (!stock) {
			box.append(prog.el);
			const r = await tr.link.cpsDump(1, 0, lay.area, { chunk: tr.chunk, progress: (d, n) => prog.set(d, n, t("flash.channels.reading")) });
			if (!r.complete) throw new Error(`stock area read stopped at ${r.data.length}`);
			stock = r.data;
		}
		conv = m.convertPagedStock(stock);
	} catch (e) {
		diag.error("flash/c7 channels read", e);
		prog.el.remove();
		box.append(notice(t("flash.channels.read_failed"), "bad"), reportLine());
		return;
	}
	prog.el.remove();
	diag.note("channels", { from, ...(conv ? conv.counts : { layout: null }) });
	if (!conv || left()) return;
	if (!conv.counts.channels) {
		box.append(notice(t("flash.channels.none"), "info"));
		return;
	}
	const counts = (x) => t("flash.channels.counts", x);
	const notes = conv.notes.length ? h("ul", { class: "small" }, conv.notes.map((x) => h("li", {}, t(`editor.qdmr.note.${x.code}`, { n: x.n })))) : "";
	// the user decides when the radio's own codeplug would be replaced
	const ask = (now) => new Promise((done) => {
		box.append(h("p", {}, t("flash.c7.channels.replace", { have: counts(now), want: counts(conv.counts) })));
		S().forward([button(t("flash.c7.channels.keep"), () => done(false), { quiet: true }),
			button(t("flash.c7.channels.go"), () => done(true), { primary: true })]);
	});
	try {
		box.append(prog.el);
		const r = await ctx.whileWriting(() => m.writeConverted(tr, Object.values(S().data.radios), conv, {
			ask: async (now) => {
				prog.el.remove();
				S().writing = false;	// nothing is written while the user decides
				holdBack(false);
				const yes = await ask(now);
				S().writing = true;
				holdBack(true);
				S().forward(null);
				if (yes) box.append(prog.el);
				return yes;
			},
			progress: (what, d, n) => prog.set(d, n, t(`flash.channels.${what}`)) }));
		prog.el.remove();
		diag.note("channels written", { written: r.written, ok: r.ok, have: r.have });
		if (!r.written) return;
		if (!r.ok) {
			S().reportResult = "problem";
			box.append(notice(t("flash.c7.channels.check_failed", { want: counts(conv.counts), have: r.have ? counts(r.have) : "?" }), "bad"), reportLine());
		} else box.append(notice(t("flash.channels.done", { counts: counts(conv.counts) }), "ok"), notes);
	} catch (e) {
		diag.error("flash/c7 channels write", e);
		prog.el.remove();
		S().reportResult = "problem";
		box.append(notice(t("flash.c7.channels.failed"), "bad"), reportLine());
	}
}

// Whether the installed build hands over to the loader by itself (CONFIG_STUB_ENTRY), from its manifest or selection
function hasStubEntry() {
	const f = S().firmware;
	const list = String(f?.manifest?.features || "").split(/[ ,]+/);
	return list.includes("STUB_ENTRY") || !!S().selection?.on.has("STUB_ENTRY");
}

// ---------------------------------------------------------------------------------------------------------------
// backup task: both memories, any firmware, then back to normal

// A backup through a stock build whose stub load was not proven before (install's check step, the backup task): the
// project wants that firmware. The program memory read goes with a problem report (report.js attaches S.stockRead);
// the backup stays the user's
function untriedOffer(c) {
	if (!c.stockUntried || !c.progmem) return null;
	const v = c.stockUntried.version || stockVersion(c.progmem) || "unknown";
	S().stockRead = { name: `program-memory-${S().radio.id}-${v.replace(/[^\w.-]/g, "_")}.bin`, data: c.progmem };
	return h("div", { class: "notice report-offer" }, h("strong", {}, t("flash.variant.send_title")), h("p", {}, t("flash.variant.send", { version: v })),
		reportButton({ quiet: false }));
}

// The firmware just read from the radio, when RadioFoundry can't take its codec: offered for mapping here, on every
// radio, so the user doesn't have to find the read in a backup. Drawn once per read, so a redraw keeps "Sent"
export function mapOffer(c) {
	if (!c.progmem || c.analysis?.codec || !["stock", "unknown"].includes(c.analysis?.firmware)) return null;
	if (c.mapOffer?.data !== c.progmem) {
		const version = S().variant?.version || stockVersion(c.progmem) || "";
		c.mapOffer = { data: c.progmem, el: ctx.analysisOffer({ file: { path: `program-memory-${boardId()}.bin`, data: c.progmem },
			reason: "progmem-dump", note: `read by the page${version ? `, version ${version}` : ""}` }, boardId()) };
	}
	return c.mapOffer.el;
}

// The backup is saved and the radio restarted: the task ends here, with the ways on (Update only for a radio that runs
// RadioFoundry). The next task starts with a new session, as from the start page: its check step reads the radio again.
// The backup's reads can't stand in for that one: they set no codec slot and keep no copy in this browser before a write
function backupDoneView() {
	const c = session();
	const out = h("div", { class: "flasher" });
	const go = (task) => async () => {
		await dropC7();	// the next task opens the port itself
		S().c7 = null;
		S().secondOurs = false;	// the next radio on the cable may be another one
		S().task = task;
		S().step = 0;
		ctx.render();
	};
	out.append(panel(t("flash.backup.task_title", { name: S().radio.name }),
		notice(t("flash.c7.backup.done", { name: c.backupName }), "ok"), notice(t("flash.c7.backup.restarted"), "info"),
		h("p", {}, t("flash.c7.backup.next"))));
	const rfoundry = c.rfoundry || c.analysis?.firmware === "rfoundry";
	S().forward([button(t("flash.task.install"), go("install"), { quiet: true }), rfoundry ? button(t("flash.task.update"), go("update"), { quiet: true }) : null,
		button(t("flash.nav.finish"), () => ctx.reset(), { primary: true })].filter(Boolean));
	return out;
}

export function backupView() {
	const c = session();
	// backupDone: the radio whose backup ended with Restart Radio (another radio picked meanwhile starts its own)
	if (c.backupDone === S().radio.id) return backupDoneView();
	const out = h("div", { class: "flasher" });
	if (!c.stub || c.stream?.lost) {
		out.append(connectPanel(() => ctx.render()));
		return out;
	}
	const top = radioTop(S().radio, { led: "wait", screen: screenNow() }, { hasLed: hasLed() });
	const prog = progressBar();
	const status = h("div");
	const want = { progmem: true, cal: hasCal(), q128: true };
	const options = backupOptions(want);
	const go = button(t("flash.backup.run"), async () => {
		// the loader went away after the step was drawn (a failed try below dropped it): the connect step finds it again
		if (await stale(c)) return ctx.render();
		go.disabled = true;
		await busy(true);
		top.set({ led: "busy", screen: screenNow() });
		S().readout = null;	// this use's own readout, not an earlier one's
		const started = ctx.flashStarted({ task: "backup", source: Object.keys(want).filter((k) => want[k]).join("+"), radio: boardId(), firmware: c.rfoundry?.git || "", features: c.rfoundry?.features || "" });
		try {
			await quiet(c);
			if (want.progmem) c.progmem = await c.stub.dump("progmem", 0, progSize(), { progress: (d, n) => prog.set(d, n, t("flash.c7.check.progmem")) });
			if (want.progmem) await ctx.noteReadout(c.progmem);
			if (want.q128) {
				c.q128 = await c.stub.dump(dataMem(), 0, dataSize(), { progress: (d, n) => prog.set(d, n, t("flash.c7.check.q128")) });
				c.nandEcc = c.stub.ecc;
			}
			if (want.cal || want.q128) await readCalibration(c, prog);
			if (c.progmem) c.analysis = await c7.analyze(c.progmem, C(), boardId());
			await saveBundle();
			ctx.flashFinished(started);
			await c.stub.ledSequence(DONE_LED);
			top.set({ led: "done", screen: screenNow() });
			fill(status, notice(t("flash.c7.backup.done", { name: c.backupName }), "ok"),
				c.calCopies && !c.calFound ? notice(t("flash.c7.backup.cal_missing"), "bad") : calOneCopy(c), untriedOffer(c) || mapOffer(c));
			S().forward(leaveLoaderButton(t("flash.c7.backup.leave"), () => { c.backupDone = S().radio.id; }));
		} catch (e) {
			ctx.flashFinished(started, e);
			fill(status, errorNotice(ctx.errorText(e)), stoppedNotice());
			// Try Again with a loader that no longer answers goes to the connect step instead
			await stale(c, { ask: true });
			go.disabled = false;
		} finally {
			await busy(false);
		}
	}, { primary: true });
	out.append(panel(t("flash.backup.task_title", { name: S().radio.name }), h("div", { class: "c7-grid" },
		h("div", {}, cableBanner(), h("p", {}, t("flash.c7.backup.lead")), options, prog.el, status), top.el)));
	S().forward(go);
	sizeUp(c).then(() => { if (sizedFor(c)) options.refresh(); });
	return out;
}

// ---------------------------------------------------------------------------------------------------------------
// restore task: the program memory from a backup (the application area and the codec slot; never the bootloader)

export function hasC7Backup(bundle) {
	return !!bundle?.parts.get("c7000-progmem");
}

// The hardware version RadioFoundry read from the RF chips (the support info's hw.board, support-info.md 2), kept for the
// restore of a file made for certain versions. Firmware without the support info leaves it unknown
async function readChips(link) {
	const text = (await link.support().catch(() => null))?.["hw.board"] || "";
	S().c7.chips = (S().radio.variants || []).find((v) => text.split(/\s+/).includes(v.code))?.code || null;
	diag.note("radio chips", { variant: S().c7.chips });
}

// The manufacturer's firmware file (one the page identified for the radio: vendorfile.js kind "codec" or "firmware"), or a program
// memory backup, as a restore bundle: the restore puts it back as it puts back a backup's program memory, so a radio
// returns to its original firmware without the backup from before the first installation (c7.progmemFromFile)
export function vendorBundle(radio, file, c) {
	const name = file.path.split("/").pop();
	// only a file a profile of this radio names (a C-SKY codec signature alone tells no radio), or a whole program memory
	// dump whose bootloader names this radio (vendorfile.js kind "progmem"): it goes back as it is, like a backup's. Not
	// another SoC's file whose codec this one takes (the main SoC's file for a second SoC: vendorfile.js codecFrom): it
	// is not this SoC's firmware
	const dump = file.match.kind === "progmem";
	// the hardware versions the file runs on, where the registry names them: restoreView holds the radio to them
	const named = c7.restoreFile(c, file.match.sha);
	// a file known only by its codec, the codec of a build that runs on certain versions: the file's own versions aren't
	// known, so it isn't written (a program memory backup goes back to the radio it came from)
	const backup = [c.progmem_size, c7.totalSize(c, radio.flash.board)].includes(file.data.length);
	const unsure = !named && !backup && !!c7.restoreFile(c, file.match.codec?.profile?.stock_file?.sha256);
	if (unsure) {
		const key = "flash.restore.err.unsure";
		throw Object.assign(new Error(t(key, { file: name })), { key });
	}
	if ((file.match.kind !== "codec" && file.match.kind !== "firmware" && !dump) || file.match.board !== radio.flash.board || file.match.codecFrom)
		throw new c7.CodecError(`${name} is not identified as the ${radio.name}'s original firmware`, "unmapped");
	const data = c7.progmemFromFile(c, radio.flash.board, file.data, file.match.codec?.profile?.stock_header);
	return { meta: { radio: { board: radio.id, name: radio.name }, created: new Date().toISOString(), vendor_file: name,
		...(named ? { made_for: { variants: named.variants, chips: named.chips || null } } : {}),
		firmware_now: dump ? { kind: "unknown" } : { kind: "stock", version: file.match.known || null } },
	parts: new Map([["c7000-progmem", { what: "c7000-progmem", file: name, complete: true, addr: 0, data }]]) };
}

export function restoreView() {
	const c = session();
	const out = h("div", { class: "flasher" });
	const meta = S().bundle.meta;
	// what the file holds, before and while connecting
	const vendor = meta.vendor_file || null;	// the original firmware from its file (vendorBundle), not a backup
	out.append(panel(t("flash.restore.what"), h("dl", { class: "kv-list" },
		h("dt", {}, t("flash.now.board")), h("dd", {}, meta.radio.name),
		vendor ? [h("dt", {}, t("flash.restore.vendor_file")), h("dd", {}, vendor)] : [h("dt", {}, t("flash.restore.taken")), h("dd", {}, localTime(meta.created))],
		h("dt", {}, t("flash.restore.fw_now")), h("dd", {}, describeFirmware(meta.firmware_now)),
		h("dt", {}, t("flash.restore.parts")), h("dd", {}, partNames(S().bundle.parts)))));
	// what the page writes back is the program memory: a backup of the calibration or the data memory alone is kept,
	// not written (restore.data_note)
	const pm = S().bundle.parts.get("c7000-progmem")?.data;
	if (!pm) {
		diag.note("restore bundle", { progmem: false, parts: [...S().bundle.parts.keys()].join(",") });
		out.append(notice(t("flash.c7.restore.no_progmem", { radio: S().radio.name }), "bad"));
		S().forward(button(t("flash.c7.restore.pick_file"), () => ctx.reset(), { primary: true }));
		return out;
	}
	diag.note("restore bundle", { progmem: true, vendor: !!vendor, parts: [...S().bundle.parts.keys()].join(",") });
	// a file for certain hardware versions only: refused once the radio told another, asked for while it told none
	const guard = meta.made_for ? routes.restoreGuard(vendor, meta.made_for) : null;
	if (guard?.refused) {
		out.append(guard.refused);
		S().forward(button(t("flash.c7.restore.pick_file"), () => ctx.reset(), { primary: true }));
		return out;
	}
	// a radio that answers nothing else gets the backup through the vendor update mode
	if (c.how === "iap" && c.stream) {
		const after = h("div");
		out.append(routes.iapRestoreView(pm, vendor, async () => {
			await dropC7();
			c.how = null;
			fill(after, notice(t("flash.iap.restored_text"), "ok"));
			S().forward(button(t("flash.nav.finish"), () => ctx.reset(), { primary: true }));
		}, guard), after);
		return out;
	}
	if (!c.stub || c.stream?.lost) {
		out.append(connectPanel(() => ctx.render(), { onUpdateMode: () => ctx.render() }));
		return out;
	}
	const top = radioTop(S().radio, { led: "wait", screen: screenNow() }, { hasLed: hasLed() });
	const map = sectorMap(C());
	const prog = progressBar();
	const status = h("div");
	const go = button(t("flash.c7.restore.go"), async () => {
		if (guard && !guard.allowed()) return;
		if (await stale(c)) return ctx.render();	// as the backup's
		go.disabled = true;
		guard?.lock(true);	// a new answer would enable go again, in the middle of the write
		holdBack(true);
		await busy(true);
		top.set({ led: "busy", screen: "off" });
		const started = ctx.flashStarted({ task: "restore", source: vendor ? "stock" : "c7000-progmem", radio: boardId(), firmware: S().bundle.meta.firmware_now?.kind || "" });
		// the codec's space, which a restore right after an install finds as the backup has it: the result says so
		const [slot0, slot1] = C().boards[boardId()].slot;
		let res, slotState;
		try {
			await quiet(c);	// a size count still running (backupView) ends before the restore uses the stub
			const model = c7.bootloaderModel(C(), pm);
			if (model && model !== boardId()) throw new Error(t("flash.c7.restore.other_radio"));
			// the restore erases the start sector as an install does: a stop past the first erase carries on through
			// the same loader (keepWriting), writing only what still differs
			res = await keepWriting(c.stub, () => {
				let todo = 0, done = 0;
				slotState = { todo: 0, same: 0 };
				// a protected sector keeps what the radio has, whatever the backup holds
				return restoreWrite(c.stub, C(), boardId(), pm, (a, st) => {
					map.set(a, st === "kept" ? "boot" : st);
					if (a >= slot0 && a < slot1 && st in slotState) slotState[st]++;
					if (st === "todo") todo++;
					if (st === "written") { done++; ctx.flashMark(started, "first_byte"); }
					prog.set(done, todo, t("flash.c7.write.writing", { done, todo }));
				});
			}, { log: c.log.add });
			ctx.flashMark(started, "last_byte");
			prog.set(1, 1, t("flash.c7.write.verified"));
			ctx.flashFinished(started);
		} catch (e) {
			ctx.flashFinished(started, e);
			// past the first erase the radio may have no complete firmware: the no-firmware notice, as for an install
			fill(status, errorNotice(ctx.errorText(e)), stoppedNotice());
			// Try Again with a loader that no longer answers goes to the connect step instead
			await stale(c, { ask: true });
			go.disabled = false;
			guard?.lock(false);
			holdBack(false);
			await busy(false);
			return;
		}
		holdBack(false);
		// The restore is verified: the LED and a restart whose read fails here are no failed restore
		await c.stub.ledSequence(DONE_LED).catch(() => {});
		top.set({ led: "done", screen: "off" });
		await sleep(1200);
		await end(res, slotState);
	}, { primary: true });
	const end = async (res, slotState) => {
		await busy(true);
		const [slot0, slot1] = C().boards[boardId()].slot;
		let restarted = true;
		try {
			await restartAll();	// read from the radio first: never a restart without firmware
		} catch (e) {
			c.log.add(`the radio was not restarted: ${ctx.errorText(e)}`);
			restarted = false;
		}
		if (restarted) await dropC7();
		const second = !restarted && secondUnconfirmed(c);
		// what was written and what was not, in words: a square left "unchanged" on the map alone reads as skipped
		const slotKept = slotState.same > 0 && !slotState.todo && pm.subarray(slot0, slot1).some((b) => b !== 0xFF);
		// not restarted: verified all the same, the radio switched off and on by hand (as an install)
		fill(status, h("div", { class: "notice ok" }, h("p", {}, second ? t("flash.c7.write.verified") : t(restarted ? "flash.c7.restore.done" : "flash.stub.verified_no_restart")),
				h("p", { class: "small" }, t("flash.c7.restore.counts", { written: res.written, same: res.same })),
				slotKept ? h("p", { class: "small" }, t("flash.c7.restore.slot_same")) : null),
			second ? refusedNotice() : null,
			S().bundle.parts.get("c7000-data") ? notice(t("flash.c7.restore.data_note"), "info") : null);
		await busy(false);
		if (second) S().forward(refusedRestartActions(() => end(res, slotState)));
		else S().forward(go);
	};
	out.append(panel(t("flash.c7.restore.title"), h("div", { class: "c7-grid" },
		h("div", {}, cableBanner(), h("p", {}, romEntry(C(), boardId()) !== null ? t("flash.c7.restore.lead_rom")
			: vendor ? t("flash.c7.restore.lead_vendor", { file: vendor }) : t("flash.c7.restore.lead")), guard?.gate(go), prog.el, status, map.el), top.el)));
	S().forward(go);
	return out;
}

// A merged image (application + codec slot, tools/hrc7000_codec.py output) split into the two, so the page can treat
// the slot like any other codec source. Returns {image, slot} (slot null when the file has none).
export async function splitOwnImage(c, board, data) {
	const off = c.boards[board].slot[0] - c.app_start;
	if (data.length <= off) return { image: data, slot: null };
	const slot = data.subarray(off);
	const info = await c7.parseSlot(c, board, slot);
	let end = off;
	while (end > 0 && data[end - 1] === 0xFF) end--;
	return { image: data.slice(0, Math.ceil(end / 4) * 4), slot: info ? slot.slice(0, info.length) : null };
}

// The backend (backends.js): connect and check take the place of "now" and "codec"; a reinstall from the help task
// skips the radio step. Stock firmware comes back through the restore task: from a backup, or from the radio's
// original firmware file (vendorBundle).
const INSTALL = ["radio", "build", "connect", "check", "write", "done"], RECOVER = ["build", "connect", "check", "write", "done"];
const UPDATE = ["update", "connect", "check", "write", "done"];
register({
	id: "c7000-stub",
	available: (radio, fb) => isC7000(radio, fb),		// install and backup, stock firmware or RadioFoundry
	steps: (task, { recovering }) => (task === "install" ? (recovering ? RECOVER : INSTALL) : task === "update" ? UPDATE : null),
	// through update mode nothing is read or backed up: the check step only chooses the codec
	stepLabel: (step, task) => (task !== "backup" && step === "done" ? "c7_done" : step === "check" && S().c7 && viaIap() ? "codec" : step),
	// the second chip's install follows the first's in the same step: no Back into the first chip's steps from there
	noBack: (step) => (step === "write" && halfInstalled()) || (step === "done" && pastFirst()),
	halfInstalled: () => halfInstalled(),
	views: { restart: restartView, connect: connectView, check: checkView, write: writeView, done: doneView, backup: backupView, restore: restoreView },
	recovery: { first: "fix", stock: "restore", reach: "flash.help.c7_reach", stockText: "flash.help.fix.stock_c7",
		// the factory update mode: a reinstall that needs nothing to answer on the cable but the radio's own loader. stuck:
		// a radio without a complete application stays in it (white screen, red LED), a symptom of its own
		extra: (radio, fb) => {
			const route = factoryRoute(radio, fb);
			return route ? [{ id: "updatemode", title: "flash.help.fix.iap", stuck: route.stuck,
				text: route.stuck ? `flash.help.fix.iap_text${iapSuffix(radio)}` : `flash.help.fix.factory_text_${route.needs}`,
				prepare: () => { session().forceIap = true; } }] : [];
		},
		// the update-mode symptom as this radio shows it
		iapSuffix },
	ownsBundle: hasC7Backup,
	vendorRestore: (radio, file, fb) => vendorBundle(radio, file, fb.c7000),
	ownImage: async (fb, board, data) => {
		const { image, slot } = await splitOwnImage(fb.c7000, board, data);
		if (slot) session().fileCodec = slot;
		return image;
	},
	release: async () => {
		const closed = dropC7();
		// the browser's question on closing goes with the transfer: before the wait, since a new session may start in it
		await busy(false);
		await closed;
	},
});

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The flasher's stock-side steps for an HR_C7000 radio that does not run RadioFoundry yet, as its radios.json flash data names
// them (the DB25-D PRO's: docs/spec/hardware-db25d.md 7). The radio is otherwise handled by c7000ui.js (RadioFoundry's stub
// hand-over, the BL2's power-on window). Two things are added:
//
//   stock    flash.stock_console: the radio runs its original firmware, and the universal stub goes into its RAM
//            through the stock debug console (usmart.js) and starts there. From then on the radio is handled as any
//            HR_C7000 radio with the stub running: the backup, the install and a restore all go through the stub
//   update   flash.update_mode: the radio's own factory update mode, entered at power-on, takes an install image
//            (RadioFoundry and the codec slot; through "iap", iap.js, the BL2 too) or a backup's application
//            area. "baofeng" (bfloader.js) is the Baofeng updater, which erases the whole application area first. The
//            recovery route, for a radio that answers neither the console, RadioFoundry, the BL2's power-on
//            window nor the boot ROM. Nothing is read from the radio this way, so the codec comes from a file
//
// Neither ever writes the vendor loader, so update mode always remains.

import { h, t, notice, button, panel, progressBar, spinner } from "./dom.js";
import { sleep } from "./bytes.js";
import * as c7 from "./c7000.js";
import { Usmart, stockName, buildsFor, fixedVersion, mayTry, UNKNOWN_BUILD } from "./usmart.js";
import { trimTail, Iap, socPages, telling } from "./iap.js";
import { variantCode, verdict, writable, groups } from "./variant.js";
import * as diag from "../diag.js";
import { CodecError } from "./c7000.js";
import { errorNotice, reportLine } from "../report.js";
import { radioPicture, holdKeys, offKey } from "./radiotop.js";
import { confirmNoCodec } from "./nocodec.js";
import { acceptVariant, identifyLink } from "./variantdialogs.js";
import { stampedImage } from "./stamp.js";

const ERASE_TAU_MS = 4000;	// the erase bar's time constant: about 60 % of its way in 4 s

// The erase reports nothing until it ends: the bar creeps toward 90 % meanwhile, so a working radio never sits at 0. A
// write that starts again erases again. Returns the interval, for clearInterval
function eraseBar(prog, text) {
	const t0 = Date.now();
	prog.set(0, 100, text);
	return setInterval(() => prog.set(90 * (1 - Math.exp(-(Date.now() - t0) / ERASE_TAU_MS)), 100, text), 250);
}
const LISTEN_MS = 180000;	// how long the page waits for update mode
const QUIET_HINT_MS = 8000;	// silence on the cable this long while waiting: the page says what to check
const UNREAD_HINT = 3;	// update mode answered, its pages not read whole this many times in a row: the page says so
const UNREAD_GONE = 2;	// then this many asks in a row without update mode: what the page said is out of date

// The main SoC's NAND pages (Iap.whose) of radios installed from this browser, per board: a radio whose main SoC was
// left without an application (a write that stopped) can't answer through it again, and is still known by them. Only
// sums of calibration pages; nothing else about the radio is kept
const MAIN_KEY = "rfoundry.mainPrints";
export function knownMain(board) {
	try {
		return JSON.parse(localStorage.getItem(MAIN_KEY) || "{}")[board] || [];
	} catch (e) {
		return [];
	}
}
export function rememberMain(board, print) {
	if (!print) return;
	try {
		const all = JSON.parse(localStorage.getItem(MAIN_KEY) || "{}");
		all[board] = [print, ...(all[board] || []).filter((x) => x !== print)].slice(0, 8);
		localStorage.setItem(MAIN_KEY, JSON.stringify(all));
	} catch (e) { /* no storage: the connect step's read is needed every time */ }
}

// What each protocol's write step says: an IAP loader checks the whole image by its checksum and starts it; the
// Baofeng updater acknowledges each block by its CRC and may wait for a power cycle (hardware-dm1801pro.md 6.2)
const TEXTS = {
	iap: { careful: "flash.iap.careful_text", ok: "flash.iap.ok", restored: "flash.iap.restored", written: "flash.c7.write.verified" },
	baofeng: { careful: "flash.factory.careful_restart", ok: "flash.factory.ok", restored: "flash.factory.restored", written: "flash.factory.written" },
};
// a loader that erases the whole application area before it writes: a restore needs only what is not erased already
const ERASES_ALL = new Set(["baofeng"]);

// The bytes the factory update mode writes for an install: the image, 0xFF up to the slot, the slot (c7.target), without
// the erased tail. Nothing was read from the radio, so no slot in it is known to be good, and the Baofeng updater erases
// the slot anyway: a decision to keep it is refused
export function factoryInstallImage(c, boardId, image, decision) {
	if (!decision || decision.mode === "keep")
		throw new CodecError("the codec slot can't be kept through the factory update mode: select a file to take the codec from", "internal");
	return trimTail(c7.target(c, boardId, image, decision.mode === "write" ? decision.slot : null)[1]);
}
const WORD_RATE = 14;		// console frames per second, written or read back (radio, 2026-10-18: 3,470 in 242 s)

// The install goes on without a codec: why there is none, and how to get one. skipped: the radio's firmware was not read
// (a first install without a backup, or the factory update mode), else its firmware holds no codec the page knows. Either
// way no supported stock firmware file was selected, which is the one other place the codec can come from
export function noCodecNotice(skipped) {
	return h("div", { class: "notice bad" }, h("p", {}, h("b", {}, t("flash.c7.codec.none_title"))),
		h("p", {}, t(skipped ? "flash.c7.codec.none_text_skipped" : "flash.c7.codec.none_text_missing")),
		h("p", { class: "small" }, t("flash.c7.codec.none_go_back")));
}

// The hardware variant the page knows the radio is (S().variant: {version, code, via}), judged against the image and
// build options chosen now: null when it is not known
export function variantVerdict(state, boardId) {
	const v = state.variant;
	return v?.code ? verdict(state.radio, v.code, boardId, state.buildOptions || {}) : null;
}

// A variant in development (variant.js verdict "dev"), as the pre-release banner shows it: the one sentence every
// radio shares, under the name of the radio picked, then what the board says doesn't work yet; else null
export function variantWarning(vd, radio) {
	return vd?.kind === "dev" ? h("div", { class: "notice prerelease", role: "note" },
		h("p", {}, h("strong", {}, t("flash.variant.dev_text", { radio, variant: `${vd.code} (${vd.variant.name})` })), " ", vd.variant.notice)) : null;
}

// What the connect step says of the variant: its warning, or for one the image doesn't run on (only a backup gets
// that far) that the backup is still safe
function variantNote(vd, radio) {
	if (!vd || writable(vd)) return variantWarning(vd, radio);
	const what = vd.variant?.name ? `${vd.code} (${vd.variant.name})` : vd.code;
	return notice(t("flash.variant.backup_only", { variant: what }), "info");
}

const NO_PIN = 255;	// a pin the board doesn't have (stubtool.py)

// A cable that can still be used: not gone from the computer, and no write on it stalled (SerialStream.lost, fault)
const usable = (stream) => !!stream && !stream.lost && !stream.fault;

// host: what c7000ui.js hands over ({S, ctx, C, boardId, session, busy, loader, fill, stubImage}); loader(session) makes
// the update mode's protocol object (listen, write)
export function makeStockRoutes(host) {
	const { S, ctx, C, boardId, session, busy, loader: makeLoader, fill, stubImage, cableBanner = () => null, reopen } = host;
	// While the loader's rate is measured (Iap.tune, 10-15 s, only after a garbled reply) the status says so, then shows what it showed before
	const tuningIn = (status) => {
		let before = null;
		return (on) => {
			if (on) {
				before = [...status.childNodes];
				fill(status, h("p", { class: "muted c7-big" }, spinner(), " ", t("flash.iap.tuning")));
			} else if (before) {
				fill(status, ...before);
				before = null;
			}
		};
	};
	const protocol = () => S().radio.flash.update_mode;
	// a text in the radio's own words where en.json has one (<key>_<radio id>, what its update mode shows), else the
	// common one. A second SoC takes its own board's text first, then its radio's
	const own = (key) => {
		const r = S().radio;
		for (const id of [r.id, r.second_of]) {
			const k = `${key}_${id}`;
			if (id && t(k) !== k) return k;
		}
		return key;
	};

	const radioName = (id) => S().data?.radios?.find((r) => r.flash.board === id)?.name || id;

	// ---- the hardware variant (board.toml [hardware] variants)

	// A restore of a firmware file made for certain hardware versions (made: {variants, chips}, c7000ui.js vendorBundle).
	// refused: a notice when the radio told another version, or null. Else gate(go): what the step shows, the question
	// for the version while the radio told none; allowed(): whether the write may start; lock(on): no other answer while a
	// write runs. The answer lives as long as the step does, so another radio is asked for again
	function restoreGuard(file, made) {
		const list = made.variants.join(", ");
		const no = (key, code) => h("div", { class: "notice bad" }, h("p", {}, t(key, { file, versions: list, code })), h("p", {}, t("flash.variant.nothing_written")));
		const verdictOf = (code) => made.variants.includes(code);
		const log = (code, via, ok) => diag.note("restore version", { file_for: list, code, via, ok });
		const wrong = restoreMismatch(made), told = toldVersion();
		if (wrong) {
			log(wrong.code, wrong.via, false);
			return { refused: no(wrong.via === "chips" ? "flash.variant.restore_chips" : "flash.variant.restore_other", wrong.code) };
		}
		if (told && verdictOf(told.code)) {
			log(told.code, told.via, true);
			return { refused: null, gate: () => null, allowed: () => true, lock() {} };
		}
		let ok = false, buttons = [];
		const gate = (go) => {
			const say = h("div");
			const choices = [...S().radio.variants.map((x) => ({ code: x.code, label: `${x.code}: ${x.name}` })), { code: null, label: t("flash.variant.restore_unsure") }];
			buttons = choices.map((ch) => h("button", { class: "choice", type: "button", "aria-pressed": "false", onclick: () => {
				buttons.forEach((b, i) => b.setAttribute("aria-pressed", String(choices[i] === ch)));
				ok = verdictOf(ch.code);
				log(ch.code, "user", ok);
				go.disabled = !ok;
				say.replaceChildren(...(ok ? [] : [no(ch.code ? "flash.variant.restore_other" : "flash.variant.restore_unknown", ch.code)]));
			} }, h("strong", {}, ch.label)));
			go.disabled = true;
			return h("div", {}, h("p", {}, h("b", {}, t("flash.variant.pick_title"))), h("p", {}, t("flash.variant.restore_ask", { file, versions: list })),
				h("div", { class: "choice-grid" }, buttons), say);
		};
		return { refused: null, gate, allowed: () => ok, lock: (on) => buttons.forEach((b) => { b.disabled = on; }) };
	}

	// The version the manufacturer's firmware read from the RF chips, or null. An older build's names only the file that
	// was installed (usmart.js fixedVersion), which may have been the wrong one
	const toldVersion = () => (["console", "identify"].includes(S().variant?.via) && !fixedVersion(S().variant.version) ? S().variant : null);

	// Why this radio can't take a file made for certain hardware versions: {code, via}, or null while nothing rules it out.
	// The RF chips can only rule a file out: versions with the same chips read alike, in either firmware
	function restoreMismatch(made) {
		const told = toldVersion(), chips = session().chips;
		if (told) return [...made.variants, ...(made.chips || [])].includes(told.code) ? null : { code: told.code, via: told.via };
		return chips && made.chips && !made.chips.includes(chips) ? { code: chips, via: "chips" } : null;
	}

	// Remember what the radio reported and judge it. via: "console" (the stock console's RAM copy), "identify" (the
	// vendor identify reply), "user" (picked from the Version screen). Returns the verdict, or null when the text names
	// no variant
	function seen(version, via, code = variantCode(S().radio, version)) {
		if (!code) return null;
		S().variant = { version, code, via };
		const vd = variantVerdict(S(), boardId());
		diag.note("radio variant", { version: version || null, code, via, verdict: vd.kind });
		return vd;
	}

	// Whether the variant stops the task here: one the image doesn't run on, unless the task only reads. A backup of
	// any hardware is safe, and its stock firmware is what the project wants for that variant
	const blocks = (vd) => !!vd && !writable(vd) && S().task !== "backup";

	// Why the image can't go on this variant; nothing was written
	function variantStop(vd) {
		const what = vd.variant?.name ? `${vd.code} (${vd.variant.name})` : vd.code;
		const text = vd.kind === "other_board" ? t("flash.variant.other_board", { variant: what, radio: radioName(vd.board) })
			: vd.kind === "options" ? t("flash.variant.options", { variant: what, options: Object.entries(vd.need).map(([n, v]) => `${n} ${v}`).join(", ") })
			: t("flash.variant.unsupported", { variant: what, radio: S().radio.name });
		return h("div", {}, notice(text, "bad"), h("p", {}, t("flash.variant.nothing_written")), howToCheck(), reportLine());
	}

	// How to read the variant on the radio, and which ones RadioFoundry runs on
	function howToCheck(open = false) {
		const radio = S().radio;
		if (!radio.variants?.length) return null;
		const g = groups(radio);
		const line = (key, vs) => (vs.length ? h("li", {}, t(key, { codes: vs.map((v) => `${v.code} (${v.name})`).join(", ") })) : null);
		return h("details", { class: "small", open: open || null }, h("summary", {}, t("flash.variant.how_title")),
			h("p", {}, radio.variant_check), identifyLink(radio),
			h("ul", {}, line("flash.variant.list_supported", g.supported), line("flash.variant.list_dev", g.dev), line("flash.variant.list_none", g.none)));
	}

	// Install through update mode on a radio whose variant the page could not read: the user picks it from the Version
	// screen, or says it can't be read (a radio that doesn't start). onChange(ok) tells the caller whether to allow
	// the install
	function variantPicker(onChange) {
		const radio = S().radio;
		const out = h("div");
		const say = h("div");
		const choices = [...radio.variants.map((v) => ({ code: v.code, label: `${v.code}: ${v.name}` })), { code: null, label: t("flash.variant.pick_unknown") }];
		const buttons = choices.map((ch) => h("button", { class: "choice", type: "button", "aria-pressed": "false", onclick: () => pick(ch) },
			h("strong", {}, ch.label)));
		function pick(ch) {
			buttons.forEach((b, i) => b.setAttribute("aria-pressed", String(choices[i] === ch)));
			if (ch.code === null) {
				S().variant = { version: null, code: null, via: "unknown" };
				diag.note("radio variant", { code: null, via: "unknown" });
				fill(say, notice(t("flash.variant.unknown_risk"), "info"));
				return onChange(true);
			}
			const vd = seen(null, "user", ch.code);
			fill(say, writable(vd) ? variantWarning(vd, S().radio.name) : variantStop(vd));
			onChange(writable(vd));
		}
		out.append(h("p", {}, h("b", {}, t("flash.variant.pick_title"))), h("p", {}, radio.variant_check), identifyLink(radio),
			h("div", { class: "choice-grid" }, buttons), say);
		onChange(false);
		return out;
	}

	// The original firmware answers, but the stub can't go in through its console (a build whose console load is not
	// proven, or a console that does not answer): no backup of it. Two ways on: put a version the page loads the stub
	// through on the radio first (the user's file, the manufacturer's tool), or install through update mode without a backup
	// tryAnyway: offer the stub load all the same (a build whose console has the known command table, or one the page
	// doesn't know); failed: the error of such a try, which this firmware made likely
	function noBackup({ show, act, onUpdateMode, onAgain }, version, vd, { tryAnyway = null, failed = null } = {}) {
		// the builds whose console takes the stub, by the board's names for them
		const versions = buildsFor(S().radio.flash.stock_versions).filter((b) => b.stub).map((b) => `${stockName(S().radio.flash, b.name)} (${b.date})`).join(" or ");
		const ways = [
			tryAnyway ? [h("b", {}, t("flash.variant.try_title")), " ", t("flash.variant.try")] : null,
			versions ? [h("b", {}, t("flash.variant.update_first_title")), " ", t("flash.variant.update_first", { versions })] : null,
			onUpdateMode ? [h("b", {}, t("flash.variant.direct_title")), " ", t("flash.variant.direct")] : null].filter(Boolean);
		// one way on is no choice: the notice doesn't ask for one, and the way is a paragraph, not a list of one
		const one = ways.length === 1;
		const lead = failed ? (one ? "flash.variant.try_failed_one" : "flash.variant.try_failed")
			: tryAnyway ? (one ? "flash.variant.no_backup_known_one" : "flash.variant.no_backup_known")
			: one ? "flash.variant.no_backup_one" : "flash.variant.no_backup";
		show({ led: "off", screen: "on" },
			h("p", { class: "c7-big" }, h("b", {}, t("flash.usmart.found"))),
			version ? h("dl", { class: "kv-list" }, h("dt", {}, t("flash.usmart.version")), h("dd", {}, version)) : null,
			variantNote(vd, S().radio.name),
			notice(t(lead), "info"),
			failed ? h("details", { class: "small" }, h("summary", {}, t("flash.problem.details")), h("pre", { class: "log" }, failed)) : null,
			one ? h("p", {}, ...ways[0]) : h("ol", { class: "steps" }, ...ways.map((w) => h("li", {}, ...w))),
			howToCheck(), reportLine());
		act(tryAnyway ? button(t("flash.variant.try_go"), tryAnyway, { primary: true }) : null,
			onUpdateMode ? button(t("flash.variant.direct_go"), onUpdateMode, { primary: !tryAnyway, quiet: !!tryAnyway }) : null,
			button(t("flash.iap.none.again"), onAgain, { primary: !onUpdateMode && !tryAnyway, quiet: !!onUpdateMode || !!tryAnyway }));
	}

	// The console did not answer but the stock application answered the identify (the cable works): judge the variant,
	// then offer the ways on without a backup
	function stockIdentified(parts, version) {
		const vd = seen(version, "identify");
		if (parts.wrongFile?.()) return;
		if (blocks(vd)) {
			parts.show({ led: "off", screen: "on" }, h("dl", { class: "kv-list" }, h("dt", {}, t("flash.usmart.version")), h("dd", {}, version)), variantStop(vd));
			return parts.act(button(t("flash.iap.none.again"), parts.onAgain, { primary: true }));
		}
		noBackup(parts, version, vd);
	}

	// The page's loader holds the power of a radio with a power latch (board.toml hold_power), so after an installation
	// that stopped the switch may do nothing: how to turn such a radio off, else null. A second SoC's radio is its first's
	const offHint = () => {
		const { via, board } = S().radio.flash;
		const latch = C().boards[via || board]?.stub_board?.latch ?? NO_PIN;
		return latch === NO_PIN ? null : h("p", { class: "small muted" }, t(offKey(S().radio)));
	};

	// update mode steps beside the radio's picture, the keys to hold marked on it (radiotop.js; app.js does the same)
	// screen: what the radio's screen shows once there (radios.json flash.update_screen)
	// keys false: no key marked (the radio is being written, nothing is held)
	const withPicture = (steps, screen = S().radio.flash.update_screen || null, keys = true) => {
		const pic = radioPicture(S().radio, { keys: keys ? holdKeys(S().radio) : [], screen });
		return pic ? h("div", { class: "radio-grid" }, steps, pic) : steps;
	};

	// ---- the original firmware: the stub through its console

	// show(...parts) / act(...buttons) are connect's. onLoaded() meets the stub the console just started; onUpdateMode()
	// and onAgain() are the other ways on
	// wrongFile(): the restore's file isn't for the version just read, and the page says so: true, and nothing is loaded
	async function stockFound({ show, act, onLoaded, onUpdateMode, onAgain, wrongFile = null }) {
		const c = session();
		// the simulated radio answers at once: no need to wait for the original firmware's log lines
		const con = new Usmart(c.stream, { log: (l) => c.log.add(l), quiet: S().fakeC7 ? 2 : 80, versions: S().radio.flash.stock_versions });
		show({ led: "off", screen: "on" }, h("p", { class: "c7-big" }, h("b", {}, t("flash.usmart.found"))),
			h("p", { class: "muted" }, t("flash.usmart.checking")));
		const other = onUpdateMode && button(t("flash.iap.none.update_mode"), onUpdateMode, { quiet: true });
		let build = null, version = null;
		try {
			build = await con.build();
			if (build) version = await con.version(build);
		} catch (e) {
			show({ led: "off", screen: "on" }, errorNotice(t("flash.usmart.failed", { error: ctx.errorText(e) })));
			return act(button(t("flash.iap.none.again"), onAgain, { primary: true }), other);
		}
		// a build this page does not know: its version string looked for in RAM (the identify would silence the console
		// until a power cycle, and the backup is still worth a try)
		// a RAM copy that doesn't read as a version (a build whose RAM differs from what the table says): looked for too
		if (version && !variantCode(S().radio, version)) version = null;
		if (!version) {
			try {
				version = await con.findVersion(S().radio.variant_pattern);
			} catch (e) {
				version = null;
			}
		}
		diag.note("stock firmware", { build: build ? `${build.name} ${build.date}` : null, version: version || null, console_stub: build?.stub ? "proven" : "untried" });
		const vd = version ? seen(version, "console") : null;
		if (wrongFile?.()) return;
		if (blocks(vd)) {
			show({ led: "off", screen: "on" }, version ? h("dl", { class: "kv-list" }, h("dt", {}, t("flash.usmart.version")), h("dd", {}, version)) : null,
				variantStop(vd));
			return act(button(t("flash.iap.none.again"), onAgain, { primary: true }));
		}
		const parts = { show, act, onLoaded, onUpdateMode, onAgain };
		const shown = version || (build && `${stockName(S().radio.flash, build.name)} (${build.date})`);
		if (!build?.stub) {
			const tryAnyway = mayTry(build, S().radio.flash.stock_versions) ? () => loadOffer(parts, con, shown, vd, true, build || UNKNOWN_BUILD) : null;
			return noBackup(parts, shown, vd, { tryAnyway });
		}
		return loadOffer(parts, con, version || stockName(S().radio.flash, build.name), vd, false, build);
	}

	// The stub load through the console, from the user's go. untried: a build whose load is not proven; a failure is
	// then what this firmware made likely, and the page says so and offers the other ways on. Its backup is offered
	// to the project (session().stockUntried)
	// build: the BUILDS entry (UNKNOWN_BUILD for a build the page doesn't know), whose window and hijack word the load uses
	async function loadOffer({ show, act, onLoaded, onUpdateMode, onAgain }, con, version, vd, untried, build) {
		const other = onUpdateMode && button(t("flash.iap.none.update_mode"), onUpdateMode, { quiet: true });
		const image = await stubImage();
		const words = Math.ceil(image.length / 4);
		const prog = progressBar();
		const status = h("div");
		prog.el.hidden = true;
		show({ led: "off", screen: "on" },
			h("p", { class: "c7-big" }, h("b", {}, t("flash.usmart.found"))),
			version ? h("dl", { class: "kv-list" }, h("dt", {}, t("flash.usmart.version")), h("dd", {}, version)) : null,
			variantNote(vd, S().radio.name),
			untried ? notice(t("flash.variant.try_note"), "info") : null,
			h("p", {}, t("flash.usmart.lead", { min: Math.ceil((2 * words) / WORD_RATE / 60) })),
			h("p", { class: "small muted" }, t("flash.usmart.note")), prog.el, status);
		const ac = new AbortController();
		const go = button(t("flash.usmart.go"), async () => {
			go.disabled = true;
			prog.el.hidden = false;
			fill(status);
			await busy(true);
			act(button(t("flash.usmart.stop"), () => ac.abort(), { quiet: true }));
			const t0 = performance.now();
			let sent = 0;
			try {
				session().stockUntried = untried ? { version: version || null } : null;
				await con.loadStub(image, { signal: ac.signal, untried, build, onProgress: (phase, d, n) => {
					if (phase === "start") return prog.set(d, n, t("flash.usmart.starting"));
					sent = (phase === "write" ? 0 : n) + d;
					const rate = sent / Math.max(1, (performance.now() - t0) / 1000);
					const left = Math.max(1, Math.round((2 * n - sent) / Math.max(rate, 1) / 60));
					prog.set(sent, 2 * n, t(phase === "write" ? "flash.usmart.writing" : "flash.usmart.verifying", { min: left }));
				} });
				await busy(false);
				await onLoaded();
			} catch (e) {
				await busy(false);
				const stopped = e.message === "stopped";
				if (untried && !stopped) {
					diag.note("untried stock build: stub load failed", { version: version || null, error: ctx.errorText(e) });
					return noBackup({ show, act, onUpdateMode, onAgain }, version, vd, { failed: ctx.errorText(e) });
				}
				// a stop or a failure before the start leaves the original firmware running; one after it may not
				fill(status, (stopped ? notice(t("flash.usmart.stopped"), "info") : errorNotice(t("flash.usmart.failed", { error: ctx.errorText(e) }))),
					stopped ? null : h("p", {}, t("flash.usmart.retry_how")));
				act(button(t("flash.iap.none.again"), onAgain, { primary: true }), other);
			}
		}, { primary: true });
		act(go, other);
	}

	// The console started the stub but it does not answer: the original firmware may have stopped, so the radio needs
	// a restart before anything else is tried
	function stubSilent({ show, act, onAgain, onUpdateMode }, error) {
		const untried = session().stockUntried;
		if (untried) diag.note("untried stock build: the stub did not answer", { version: untried.version, error });
		show({ led: "off", screen: "any", knob: "cycle" }, untried ? notice(t("flash.variant.try_silent"), "info") : errorNotice(t("flash.usmart.no_stub", { error })),
			h("ol", { class: "steps c7-big" }, h("li", {}, t("flash.usmart.no_stub_off")), h("li", {}, t("flash.usmart.no_stub_on"))));
		act(button(t("flash.iap.none.again"), onAgain, { primary: true }), onUpdateMode && button(t("flash.iap.none.update_mode"), onUpdateMode, { quiet: true }));
	}

	// Nothing on the cable answered: the radio is off, in update mode already, or runs RadioFoundry with a silent link
	function nothing({ show, act, onUpdateMode, onPowerOn, onAgain }) {
		show({ led: "off", screen: "any" },
			notice(t("flash.iap.none.lead"), "info"),
			h("ul", {}, h("li", {}, t("flash.iap.none.on")), h("li", {}, t("flash.iap.none.cable")), h("li", {}, t(own("flash.iap.none.stock")))),
			h("p", { class: "small muted" }, t("flash.iap.none.rfoundry")), offHint(), howToCheck());
		act(button(t("flash.iap.none.again"), onAgain, { primary: true }), onUpdateMode && button(t("flash.iap.none.update_mode"), onUpdateMode),
			button(t("flash.iap.none.power_on"), onPowerOn, { quiet: true }));
	}

	// The loader answered a read-only probe: the radio is in update mode already (its application is missing or incomplete,
	// so it stays there at every power-on, white screen and red LED). The install goes straight on; no keys are needed.
	function alreadyUpdateMode({ show, act, onUpdateMode, onAgain }, version) {
		show({ led: "off", screen: "update" },
			h("p", { class: "c7-big" }, h("b", {}, t("flash.iap.um.found"))),
			version ? h("dl", { class: "kv-list" }, h("dt", {}, t("flash.iap.um.loader")), h("dd", {}, version)) : null,
			h("p", {}, t(own("flash.iap.um.text"))), h("p", { class: "small muted" }, t("flash.iap.um.safe")),
			S().radio.variants?.length ? h("p", { class: "small" }, t("flash.variant.not_read")) : null, howToCheck());
		act(onUpdateMode ? button(t("flash.iap.um.go"), onUpdateMode, { primary: true }) : button(t("flash.iap.none.again"), onAgain, { primary: true }));
	}

	// ---- the vendor update mode: install, or put a backup back

	// The install task's write step when the radio is reached through update mode
	function iapWriteView() {
		const fw = S().firmware;
		const d = session().decision;
		let image;
		try {
			image = factoryInstallImage(C(), boardId(), stampedImage(S(), fw).image, d);
		} catch (e) {
			return panel(t("flash.write.title"), errorNotice(ctx.errorText(e)));
		}
		const what = d.mode === "keep" ? t("flash.c7.codec.keep") : d.mode === "none" ? t("flash.c7.codec.none")
			: t(`flash.c7.codec.from_${d.source}`, { name: d.name || "", tag: String(d.tag ?? "").padStart(3, "0") });
		// the variant: read on the way here (judged again: the build options may have changed since), or picked now.
		// Update mode itself can't tell it
		const vd = variantVerdict(S(), boardId());
		if (vd && !writable(vd)) return panel(t("flash.c7.write.title"), variantStop(vd));
		const gate = vd || S().variant || !S().radio.variants?.length ? null : (go) => variantPicker((ok) => { go.disabled = !ok; });
		// checked again when the write starts: the pick can change while the page listens, and Write Again is not go
		const allowed = () => {
			const now = variantVerdict(S(), boardId());
			return now ? writable(now) : !!S().variant || !S().radio.variants?.length;
		};
		return iapPanel({ title: t("flash.c7.write.title"), image, restore: false, gate, allowed,
			notices: d.mode === "none" ? [noCodecNotice(true)] : [],
			confirm: async () => (await acceptVariant(variantVerdict(S(), boardId())))
				&& (d.mode !== "none" || confirmNoCodec(() => { S().c7none = false; ctx.back(); })),
			rows: [[t("flash.c7.write.firmware"), `${fw.source} (${Math.round(fw.image.length / 1024)} KB)`], [t("flash.c7.write.codec"), what]],
			report: { task: "install", source: fw.origin || "", radio: boardId(), firmware: String(fw.manifest.version || ""),
				variant: fw.variant || fw.manifest.variant || (fw.manifest.dev_build ? "dev" : ""), features: fw.manifest.features || "", build: fw.build || null },
			done: t(TEXTS[protocol()].ok), name: `rfoundry_${boardId()}.bin`, onDone: () => ctx.next() });
	}

	// The install of a radio with two SoCs (flash.second) through update mode: one card, two numbered steps, each SoC
	// written by its own loader in turn. The radio stays in update mode after the first; a long press switches it to the
	// second SoC's loader (flash.both.switch), and the second step starts when the user selects Continue. The page sends
	// nothing while the user switches: a loader that is answering requests doesn't see the long press (seen on the radio).
	//
	// Which SoC answers is checked before each erase (Iap.whose: each SoC reads its own NAND), so an image never goes to
	// the other SoC. The main SoC's pages come from its application in the connect step (c.mainPrint: on the cable only the
	// main SoC's application answers), else from an earlier install on this computer (knownMain). Without a read in the
	// connect step and with no remembered pages matching (a radio found in update mode whose main SoC this page never read,
	// another radio installed from this computer before, or pages that changed since) the user confirms what the screen
	// shows: remembered pages alone never refuse a loader, or that radio could never be installed. Pages that can't
	// tell the SoCs apart (Iap telling) stop the install. The second step takes only a loader whose pages differ.
	//
	// Every wait says what is wrong and what to do: the normal firmware answering, the other SoC's loader, nothing at all,
	// the cable pulled out. A write that stops (cable, power, a checksum) offers Install Again, which opens the cable again
	// if it was lost: the loaders are never written, so both can always be entered again.
	function iapBothView() {
		const c = session();
		const radio = S().radio, fw = S().firmware, d = c.decision;
		const parts = [
			{ key: "a", board: radio.flash.board, bl2: radio.flash.bl2, image: fw.image,
				steps: radio.flash.bootloader || [], screen: radio.flash.update_screen || null },
			{ key: "b", board: radio.flash.second.board, bl2: radio.flash.second.bl2, image: fw.second.image,
				steps: [t(own("flash.both.switch"))], screen: radio.flash.second.update_screen || null },
		];
		try {
			for (const p of parts) p.bytes = factoryInstallImage(C(), p.board, p.image, d);
		} catch (e) {
			return panel(t("flash.c7.write.title"), errorNotice(ctx.errorText(e)));
		}
		const what = d.mode === "none" ? t("flash.c7.codec.none")
			: t(`flash.c7.codec.from_${d.source}`, { name: d.name || "", tag: String(d.tag ?? "").padStart(3, "0") });
		const prog = progressBar({ stay: false });	// the careful notice says it
		const between = h("p", {}, t("flash.both.careful"));	// the first step only: the second follows in the same update mode
		const careful = h("div", { class: "notice", hidden: true }, h("p", {}, h("b", {}, t("flash.c7.write.careful"))), between);
		for (const [i, p] of parts.entries()) {
			p.state = h("span", { class: "small muted" });
			p.body = h("div", { class: "both-body" });
			p.el = h("section", { class: "both-step" }, h("h3", { class: "both-head" }, h("span", { class: "both-n" }, String(i + 1)), " ", t(`flash.both.${p.key}`), " ", p.state), p.body);
		}
		const box = panel(t("flash.c7.write.title"), cableBanner(),
			h("dl", { class: "kv-list" }, h("dt", {}, t("flash.c7.write.firmware")), h("dd", {}, `${fw.source} (${Math.round(fw.image.length / 1024)} KB)`),
				h("dt", {}, t("flash.c7.write.codec")), h("dd", {}, what)),
			...parts.map((p) => p.el), careful, h("details", { class: "small" }, h("summary", {}, t("flash.c7.log")), c.log.el));
		const left = () => S().c7 !== c || !box.isConnected;
		const mark = (p, cls, text = "") => {
			p.el.className = `both-step ${cls}`;
			p.state.textContent = text;
		};
		// the steps, and under them (beside the picture) what is going on: a status, a button
		// one step is a paragraph, not a numbered list of one
		const how = (p, ...under) => withPicture(h("div", {}, p.steps.length === 1 ? h("p", { class: "c7-big" }, p.steps[0])
			: h("ol", { class: "steps c7-big" }, ...p.steps.map((x) => h("li", {}, x))), p === parts[0] ? offHint() : null, ...under), p.screen);
		// the spinner's line: waiting, or (while the pages are read, a few seconds) which receiver it is
		const waitLine = (key = "flash.both.listening") => h("p", { class: "muted c7-big wait-line" }, spinner(), " ", t(key));
		parts[0].print = c.mainPrint || null;
		const known = knownMain(radio.flash.board);
		let confirmed = false;		// the user said the screen shows the main SoC's update mode (no pages to check against)
		let stop = null;

		// step i: Install on the first, Continue on the second
		const open = (i) => {
			const p = parts[i];
			mark(p, "active");
			// the second step waits for the user's switch before it sends anything: a loader that is answering requests
			// doesn't see the long key press that switches it
			const go = i === 1 ? button(t("flash.both.continue"), () => run(1), { primary: true })
				: button(t("flash.iap.go"), async () => { if (d.mode !== "none" || (await confirmNoCodec(() => { S().c7none = false; ctx.back(); }))) run(0); }, { primary: true });
			fill(p.body, how(p, h("div", { class: "actions" }, go)));
			S().forward(null);
		};

		// the cable, opened again when it was pulled out or stopped taking data
		const cable = async () => {
			if (usable(c.stream)) return c.stream;
			return reopen();
		};

		// wait until SoC i's loader answers (never the other SoC's), then write it
		async function run(i) {
			const p = parts[i], other = parts[1 - i];
			const status = h("div", {}, waitLine());
			fill(p.body, how(p, status));
			mark(p, "active");
			stop = new AbortController();
			S().forward(button(t("flash.c7.connect.cancel"), () => stop.abort(), { quiet: true }));
			let wrote = false;	// the erase was sent: a try after a failure needs update mode entered again
			const watch = setInterval(() => { if (!wrote && left()) stop.abort(); }, 250);
			const pages = socPages(C().boards[p.board].calibration);
			let started = null, erasing = null;
			try {
				let loader = new Iap(await cable(), { log: (l) => c.log.add(l), bl2: p.bl2, protect: C().boards[p.board].protect });
				loader.onTune = tuningIn(status);
				// what the user is told while the page waits; said again only when it changes
				let said = null;
				// spin: the page is listening (not while the cable is out)
				const say = (key, extra = null, spin = true) => {
					if (said === key) return;
					said = key;
					diag.note(`update mode wait: ${key}`, { step: i + 1 });
					fill(status, key ? notice(t(key), "info") : null, extra, spin ? waitLine() : null);
				};
				let until = Date.now() + LISTEN_MS;
				let quietSince = Date.now();
				// unread: update mode answered this many times in a row, but no read of its pages arrived whole (the cable);
				// missed: then this many asks in a row without update mode
				let unread = 0, missed = 0;
				// nothing sent until the user selects Continue (or stops); the wait starts again after it
				const pause = async (key) => {
					await new Promise((resolve) => {
						say(key, h("div", { class: "actions" }, button(t("flash.both.continue"), resolve, { primary: true })), false);
						stop.signal.addEventListener("abort", resolve, { once: true });
					});
					said = undefined;
					say(null);
					until = Date.now() + LISTEN_MS;
					quietSince = Date.now();
					unread = missed = 0;
				};
				for (;;) {
					if (stop.signal.aborted) throw new Error("stopped");
					if (Date.now() > until) throw new Error(t(unread >= UNREAD_HINT ? "flash.both.unreadable" : "flash.iap.no_update_mode"));
					if (c.stream?.lost) {
						// pulled out: the port is gone, and only the user's click may open it again
						await new Promise((resolve) => {
							say("flash.both.unplugged", h("div", { class: "actions" }, button(t("flash.both.continue"), resolve, { primary: true })), false);
							stop.signal.addEventListener("abort", resolve, { once: true });
						});
						if (stop.signal.aborted) throw new Error("stopped");
						try {
							loader = new Iap(await cable(), { log: (l) => c.log.add(l), bl2: p.bl2, protect: C().boards[p.board].protect });
							loader.onTune = tuningIn(status);
							said = undefined;	// the plain wait drawn again, in place of the unplugged notice
							quietSince = Date.now();
							unread = missed = 0;	// another cable, maybe
							say(null);
						} catch (e) {
							diag.note("update mode wait: cable not opened", { error: ctx.errorText(e) });
							said = null;
						}
						continue;
					}
					let um = null;
					try {
						um = await loader.probe(1500, 0, { hunt: true });
					} catch (e) {
						// a port whose device went away refuses writes before its reading ends (link.js SerialStream)
						if (e?.name !== "NetworkError" && !c.stream?.lost) throw e;
						if (c.stream) c.stream.lost = true;
						continue;
					}
					if (um?.version) {
						quietSince = Date.now();
						missed = 0;
						// update mode answered: a hint about the radio not answering, or running its normal firmware, is
						// out of date
						if (said && said !== "flash.both.unreadable") {
							said = null;
							fill(status, waitLine());
						}
						status.querySelector(".wait-line")?.replaceWith(waitLine("flash.both.checking"));
						const who = await loader.whose(pages);
						status.querySelector(".wait-line")?.replaceWith(waitLine());
						if (!who) {
							if (++unread >= UNREAD_HINT) say("flash.both.unreadable");
							continue;
						}
						unread = 0;
						if (i === 0 && !telling(who)) throw new Error(t("flash.both.same"));
						const mine = i === 0 ? (p.print ? who === p.print : known.includes(who) || confirmed) : who !== other.print;
						if (mine) {
							p.print = who;
							break;
						}
						if (i === 0 && !p.print) {
							// nothing read from this radio to check against: what the screen shows decides, once
							await new Promise((resolve) => {
								say(own("flash.both.confirm_a"), h("div", { class: "actions" }, button(t(own("flash.both.confirm_yes")), () => { confirmed = true; say(null); resolve(); }, { primary: true })), false);
								stop.signal.addEventListener("abort", resolve, { once: true });
							});
							said = null;
							until = Date.now() + LISTEN_MS;
							continue;
						}
						// the other receiver's loader: silent until the user switched, since a loader that is answering
						// requests doesn't see the long key press
						await pause(own(i === 0 ? "flash.both.not_a" : "flash.both.not_b"));
						continue;
					}
					// update mode gone (one lost reply says nothing on a cable that drops bytes), or the normal firmware
					// answering: what the page said of its pages is out of date
					if (unread && (um?.stock || ++missed >= UNREAD_GONE)) {
						unread = missed = 0;
						if (said === "flash.both.unreadable") say(null);
					}
					if (um?.stock) {
						quietSince = Date.now();
						say("flash.iap.not_update_mode");
					} else if (Date.now() - quietSince > QUIET_HINT_MS) {
						// the second step: the radio may still be on the first loader, which may not answer after its write,
						// so the page goes quiet while the user checks and switches
						if (i === 1) {
							await pause(own("flash.both.silent_b"));
							continue;
						}
						say(own("flash.both.silent_a"));
					}
					await sleep(400);
				}
				diag.note("update mode", { step: i + 1, soc: p.board });
				if (i === 0) rememberMain(radio.flash.board, p.print);
				started = ctx.flashStarted({ task: "install", source: fw.origin || "", radio: p.board, firmware: String(fw.manifest.version || ""),
					variant: fw.variant || fw.manifest.variant || (fw.manifest.dev_build ? "dev" : ""), features: fw.manifest.features || "", build: fw.build || null });
				wrote = true;
				await busy(true);
				between.hidden = i !== 0;
				careful.hidden = false;
				S().forward(null);	// nothing stops a write midway safely
				mark(p, "active", t("flash.iap.erasing"));
				prog.set(0, 100);	// not the last step's bar; the heading says what is going on
				// the bar takes the steps' place beside the picture: the radio stays where it was, so the page doesn't jump
				fill(p.body, withPicture(prog.el, p.screen, false));
				await loader.write(p.bytes, { name: `rfoundry_${p.board}.bin`,
					onPhase: (ph) => {
						clearInterval(erasing);
						if (ph === "erase") erasing = eraseBar(prog);
						mark(p, "active", t(ph === "erase" ? "flash.iap.erasing" : "flash.iap.writing"));
					},
					onPage: (k, n) => { if (k > 0) ctx.flashMark(started, "first_byte"); prog.set(k, n, t("flash.iap.page", { done: k, total: n })); } });
				ctx.flashMark(started, "last_byte");
				ctx.flashFinished(started);
				c.oneWritten = i === 0;	// until the second one is written too, Start Over asks and Back waits
				await busy(false);
				careful.hidden = true;
				mark(p, "done", t("flash.both.done"));
				fill(p.body);
				if (left()) return;
				if (i === 0) return open(1);
				finish();
			} catch (e) {
				if (started) ctx.flashFinished(started, e);
				if (wrote) await busy(false);	// a wait that was left took nothing: the step in its place may be writing
				careful.hidden = true;
				if (left()) return;
				const stopped = e.message === "stopped";
				mark(p, "active", stopped ? "" : t("flash.both.failed"));
				// what to do before trying again: nothing after a stop or a wait that found no update mode; the update mode
				// entered again (this SoC's) after a write that stopped
				const lost = !!c.stream?.lost;
				const why = lost ? t("flash.both.cable_out") : ctx.errorText(e);
				fill(p.body, how(p, stopped ? notice(t("flash.iap.cancelled"), "info") : errorNotice(t(`flash.both.failed_${p.key}`, { error: why })),
					lost && !stopped ? h("p", {}, h("b", {}, t("flash.both.replug"))) : null,
					wrote && !stopped ? h("p", {}, h("b", {}, t(own(`flash.both.again_${p.key}`)))) : null,
					wrote && !stopped ? h("p", { class: "small muted" }, t("flash.iap.retry_safe")) : null));
				S().forward(button(t(stopped ? "flash.iap.go" : "flash.both.again"), () => run(i), { primary: true }));
			} finally {
				clearInterval(erasing);
				clearInterval(watch);
			}
		}

		// both written: the radio starts RadioFoundry at the next power-on
		function finish() {
			c.resetAt = Date.now();
			c.bothDone = true;	// the verify step then says nothing of a second receiver left out
			careful.before(notice(t("flash.both.finished"), "ok"));	// under the steps, above the log
			S().forward(button(t("flash.nav.to_now"), () => ctx.next(), { primary: true }));
		}

		mark(parts[1], "waiting", t("flash.both.waiting"));
		open(0);
		return box;
	}

	// The restore task through update mode: the backup's application area and codec slot, exactly (c7.restoreTarget).
	// vendor: the name of the original firmware file the program memory came from (c7000ui.js vendorBundle), or null
	// guard: restoreGuard's, for a file made for certain hardware versions, or null
	function iapRestoreView(progmem, vendor, onDone, guard = null) {
		let image;
		try {
			// the loader's ID tells the radio at the cable; a backup names the radio it came from by its bootloader's
			const model = c7.bootloaderModel(C(), progmem);
			if (model && model !== boardId()) throw new CodecError("this backup is of another radio model", "internal");
			image = c7.restoreTarget(C(), progmem)[1];
			if (ERASES_ALL.has(protocol())) image = trimTail(image);
		} catch (e) {
			return panel(t("flash.c7.restore.title"), errorNotice(ctx.errorText(e)));
		}
		return iapPanel({ title: t("flash.c7.restore.title"), image, restore: true, rows: [],
			lead: vendor ? t("flash.iap.restore_lead_vendor", { file: vendor }) : null,
			report: { task: "restore", source: vendor ? "stock" : "c7000-progmem", radio: boardId(), firmware: S().bundle?.meta.firmware_now?.kind || "" },
			done: t(TEXTS[protocol()].restored), name: vendor || "restore.bin", onDone,
			...(guard ? { gate: guard.gate, allowed: guard.allowed, lock: guard.lock } : {}) });
	}

	// gate(go): an element that decides when go may be pressed (the variant picker); allowed(): whether the write may
	// start, asked again once the radio answers; lock(on): holds the gate's choices while the page listens or writes;
	// confirm(): asked when go is pressed, false stays on the step
	function iapPanel({ title, rows, image, restore, report, done, onDone, name, lead = null, gate = null, allowed = () => true, lock = () => {}, notices = [], confirm = null }) {
		const c = session();
		const prog = progressBar({ stay: false })	// the careful notice below says it;
		const status = h("div");
		const steps = S().radio.flash.bootloader || [];
		// a loader that prints no banner (flash.update_banner false): the page asks it with the read-only probe instead
		const silent = S().radio.flash.update_banner === false;
		const stepGo = h("li", {}, t(restore ? "flash.iap.restore_step_go" : "flash.iap.step_go"));
		const go = button(t(restore ? "flash.iap.restore_go" : "flash.iap.go"), async () => { if (!confirm || (await confirm())) run(); }, { primary: true });
		const careful = h("div", { class: "notice" }, h("p", {}, h("b", {}, t("flash.c7.write.careful"))), h("p", {}, t(own(TEXTS[protocol()].careful))));
		let retry = null;	// Try Again, once a try ended: the gate holds it as it holds go
		const gated = { set disabled(v) { go.disabled = v; if (retry) retry.disabled = v; } };
		const offerRetry = () => {
			retry = button(t("flash.c7.write.again"), () => run(), { primary: true });
			S().forward(retry);
		};
		const box = panel(title, cableBanner(),	// a CH340 cable: the warning here too (programming through update mode)
			rows.length ? h("dl", { class: "kv-list" }, ...rows.flatMap(([k, v]) => [h("dt", {}, k), h("dd", {}, v)])) : null,
			gate ? gate(gated) : null, ...notices,
			h("p", {}, lead || t(restore ? "flash.iap.restore_lead" : "flash.iap.lead")),
			withPicture(h("ol", { class: "steps c7-big" }, stepGo, ...steps.map((x) => h("li", {}, x)))),
			offHint(),
			simKeys(),
			careful,
			prog.el, status, h("details", { class: "small" }, h("summary", {}, t("flash.c7.log")), c.log.el));
		prog.el.hidden = true;
		S().forward(go);

		// A loader without a banner: ask it with the read-only probe until it answers, so nothing is erased before the
		// radio is in update mode. The normal firmware answers the same request (its identify) and then stays quiet until
		// switched off: the radio was switched on without the keys held
		async function probeUntil(loader, signal) {
			const until = Date.now() + LISTEN_MS;
			let normal = false;
			while (Date.now() < until) {
				if (signal.aborted) throw new Error("stopped");
				const um = await loader.probe(1500, 0, { hunt: true });
				if (um?.version) return;
				if (um?.stock && !normal) {
					normal = true;
					diag.note("probe: normal firmware, not update mode");
					fill(status, notice(t("flash.iap.not_update_mode"), "info"), h("p", { class: "muted c7-big" }, spinner(), " ", t("flash.iap.listening")));
				}
				await sleep(500);
			}
			throw Object.assign(new Error(t("flash.iap.no_update_mode")), { code: "no-update-mode" });
		}

		// What the wait for update mode heard since `from`, as the likely reason it ended without one; null for a port that
		// doesn't count. Nothing at all, not even the line errors a radio's power switch makes: no contact
		function noUpdateMode(from) {
			const s = c.stream;
			if (typeof s?.received !== "number" || typeof from.bytes !== "number") return null;
			const bytes = s.received - from.bytes, errors = (s.lineErrors || 0) - from.errors, echo = !!c.loader?.echoing;
			diag.note("update mode wait ended", { bytes, errors, echo });
			return t(echo ? "flash.iap.echo" : bytes || errors ? "flash.iap.heard" : "flash.cable.rom_silent");
		}

		async function run() {
			go.disabled = true;
			lock(true);
			careful.hidden = false;
			fill(status, h("p", { class: "muted c7-big" }, spinner(), " ", t("flash.iap.listening")));
			prog.el.hidden = true;
			const stop = new AbortController();
			S().forward(button(t("flash.c7.connect.cancel"), () => stop.abort(), { quiet: true }));
			// The session has no cable (a cable fault dropped it before this step) or one that can't be used any more: opened
			// again here, on the user's click, or every try would fail on it
			if (reopen && !usable(c.stream)) {
				c.iapReady = false;
				try {
					await reopen();
				} catch (e) {
					if (S().c7 !== c || !box.isConnected) return;
					careful.hidden = true;
					fill(status, e?.name === "NotFoundError" ? null : errorNotice(ctx.errorText(e)));
					go.disabled = false;
					lock(false);
					offerRetry();
					return;
				}
			}
			// The user left this step (Back, Start over) while the page listens: stop listening, or a radio switched on
			// with its keys later, for anything else, would be erased by a step no longer on the page. Nothing is drawn
			// then. A write that started runs to its end
			const left = () => S().c7 !== c || !box.isConnected;
			let writing = false, erasing = null;
			const watch = setInterval(() => { if (!writing && left()) stop.abort(); }, 250);
			const started = ctx.flashStarted(report);
			const from = { bytes: c.stream?.received, errors: c.stream?.lineErrors || 0 };
			let waited = false;
			try {
				// A loader that identified itself (bfloader.js ready) answers that once per power-on: the session keeps it
				// for the next try. After a write started, a try needs the radio switched off and into update mode again
				// (flash.iap.retry_how), which a new listen waits for
				const loader = c.loader?.ready && c.loader.s === c.stream ? c.loader : (c.loader = makeLoader(c));
				loader.onTune = tuningIn(status);
				loader.onEcho = (on) => fill(status, on ? notice(t("flash.iap.echo"), "info") : null, h("p", { class: "muted c7-big" }, spinner(), " ", t("flash.iap.listening")));
				waited = !c.iapReady && !loader.ready;
				// a loader that answered the probe is waiting already: its banner was printed before the page asked
				if (c.iapReady) c.iapReady = false;
				else if (!loader.ready && silent) await probeUntil(loader, stop.signal);
				else if (!loader.ready) await loader.listen(LISTEN_MS, { signal: stop.signal });
				waited = false;
				if (left()) throw new Error("stopped");
				if (!allowed()) throw new Error(t("flash.variant.nothing_written"));
				writing = true;
				await busy(true);
				fill(status, h("p", { class: "muted c7-big" }, t("flash.iap.erasing")));
				prog.el.hidden = false;
				await loader.write(image, { signal: stop.signal, restore, name,
					onPhase: (p, { run = 1, runs = 1 } = {}) => {
						clearInterval(erasing);
						if (p === "erase") erasing = eraseBar(prog, t("flash.iap.erasing"));
						fill(status, run > 1 ? notice(t("flash.iap.write_again", { n: run, total: runs }), "info") : null, h("p", { class: "muted c7-big" }, t(p === "erase" ? "flash.iap.erasing" : "flash.iap.writing")));
					},
					onPage: (i, n) => { if (i > 0) ctx.flashMark(started, "first_byte"); prog.set(i, n, t("flash.iap.page", { done: i, total: n })); } });
				ctx.flashMark(started, "last_byte");
				prog.set(1, 1, t(TEXTS[protocol()].written));
				ctx.flashFinished(started);
				c.resetAt = Date.now();
				await busy(false);
				fill(status, notice(done, "ok"));
				await sleep(800);
				if (!left()) onDone();
			} catch (e) {
				ctx.flashFinished(started, e);
				if (writing) await busy(false);	// a wait that was left took nothing: the step in its place may be writing
				// a block the radio never took, the loader's retries spent: a second in a row on this cable is the cable,
				// which loses the same data on every try (users repeated one such write 19 times). Counted per stream, so
				// another cable starts again; block numbers wrap, so block 0 counts too. A loader that wrote more than
				// once by itself counts each of them (e.tries)
				const lost = Number.isInteger(e?.block);
				c.blockFails = lost ? (c.blockFailStream === c.stream ? c.blockFails || 0 : 0) + (e.tries ?? 1) : 0;
				c.blockFailStream = c.stream;
				if (left()) return;
				const stopped = e.message === "stopped";
				const cableLoses = c.blockFails >= 2 ? h("div", { class: "notice bad" }, h("p", {}, h("b", {}, t("flash.cable.fault_title"))),
					h("p", {}, t("flash.cable.blocks_lost", { tries: c.blockFails })), h("p", {}, t("flash.cable.blocks_fix"))) : null;
				if (cableLoses) diag.note("cable fault", { code: "blocks_lost", tries: c.blockFails, block: e.block });
				// what the cable carried explains only a wait that ran out, not one ended for a reason it names
				const why = waited && e?.code === "no-update-mode" ? noUpdateMode(from) : null;
				// one notice and one line on what to do: the error notice carries the help links already
				careful.hidden = true;
				fill(status, (stopped ? notice(t("flash.iap.cancelled"), "info") : errorNotice(t("flash.iap.failed", { error: ctx.errorText(e) }))), cableLoses, why ? h("p", {}, why) : null,
					// with the cable at fault, the retry steps come after the cable change the warning asks for
					stopped ? null : h("p", {}, t("flash.iap.retry_safe"), cableLoses ? null : [" ", t("flash.iap.retry_how")]));
				prog.el.hidden = true;
				go.disabled = false;
				lock(false);
				offerRetry();
			} finally {
				clearInterval(erasing);
				clearInterval(watch);
			}
		}
		return box;
	}

	// Practice mode: the simulated radio switched on with its update mode keys held (fakec7000.js), where it has such a loader
	function simKeys() {
		const fake = S().fakeC7;
		if (!fake?.loaderId) return null;
		return h("div", { class: "actions" }, button(t("flash.sim.c7_off"), () => fake.powerOff()),
			button(t("flash.sim.c7_keys_on"), () => fake.powerOn({ keys: true }), { primary: true }));
	}

	return { stockFound, stockIdentified, stubSilent, nothing, alreadyUpdateMode, iapWriteView, iapBothView, iapRestoreView, restoreGuard, restoreMismatch, variantStop, variantPicker, howToCheck };
}


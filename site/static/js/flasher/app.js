// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The web flasher: a step-by-step page over the modules beside it. Three tasks:
//
//   update    a radio that runs RadioFoundry: connect once, keep its build (or edit it), write the current release
//   install   pick the radio and the build, find out what runs on the radio (backing it up if it runs RadioFoundry), decide
//             the codec, write through the bootloader (or, on a radio already running RadioFoundry with stub entry, through
//             the STM32F4 loader: f4stub.js), check the result and complete the backup
//   backup    read everything a radio running RadioFoundry can give into a bundle the user keeps (over the debug link, or
//             through the STM32F4 loader when RadioFoundry offers it: readers.js)
//   restore   put a radio back from a bundle: exactly as it was on RadioFoundry, or back on stock firmware
//
// How a radio is reached (which steps a task takes on it) is its backend's business: backends.js.
//
// Everything runs in the page: release images come from this site, custom images from the build API, stock files
// and backups from the user's disk, which never leave it. Add #sim=<board>-stock to the address for a simulated radio
// on its stock firmware (no hardware; for trying the flow), #sim=<board> for one that already runs RadioFoundry, #sim for the
// first radio on stock firmware. The fake is built from the board's data.

import { hex, sha256, toHex, fromHex, startsWith, sleep } from "./bytes.js";
import { unzip } from "./zip.js";
import * as stockfw from "./stockfw.js";
import { openVendorFile, describe as describeVendorFile, analysisCandidate, offerFile, logId, whyNot } from "./vendorfile.js";
import { pickProblem, errorProblem, vendorContext, supportedFiles, foldSupported, keepNote, nowFor, nowChoice, OFFER } from "./explain.js";
import { confirmNoCodec } from "./nocodec.js";
import { confirmStartOver } from "./startover.js";
import { acceptVariant } from "./variantdialogs.js";
import { makePlan, KEEP, MERGE } from "./plan.js";
import { radioPicture, holdKeys, keyList, hasNoScreen, offKey } from "./radiotop.js";
import { validRef, refShort, firmwareName } from "./version.js";
import { resolveChannel, channelChoices, channelLink, STABLE, NIGHTLY } from "./channel.js";
import { verify, segments, forDevBuild } from "./manifest.js";
import { stampedImage as stampState } from "./stamp.js";
import { Dfu, DfuError, NormalModeError, WebUsbTransport, checkKey, usbSupported } from "./dfu.js";
import { Link, LinkError, CableError, SerialStream, RFOUNDRY_USB, RFOUNDRY_NET, CABLES, probe, whyNoAnswer, noAnswerKey, serialSupported, serialApi, choosePort, browserErrorKey, noDeviceChosen, knownRadioPort } from "./link.js";
import { readRadio, makeBundle, openBundle, bundleFolder, notBundle, bundleName, describeFirmware, CODEPLUG_SPAN } from "./backup.js";
import { targets, planInternal, planStock, codeplugSectors, writeCodeplug, codeplugLayout } from "./restore.js";
import { Selection, secondSelection } from "./select.js";
import { codecPresent, decideCodec, DecisionError } from "./decide.js";
import { tooBig } from "./buildfit.js";
import { suggestPack, packCode, startCode, startLanguages, startLanguage, setStartLanguage, dropOtherPacks } from "./langsuggest.js";
import { readBootKey } from "./bootkey.js";
import { codecSegments, describedCodec, loadCodec, readCodec, saveCodec } from "./codecsave.js";
import { FakeRadio, FakeVersionRadio, simulation, randomBytes, rng } from "./fake.js";
import { t, tOr, num, date, LANG, ROOT, HOME, API, h, tNodes, download, filePicker, progressBar, stopBars, logBox, notice, button, spinner, panel, localTime, partNames, barsRunning, keyedError } from "./dom.js";
import { stepHistory } from "./stephistory.js";
import * as c7ui from "./c7000ui.js";
import * as atui from "./anytoneui.js";
import { variantWarning, variantVerdict } from "./iapui.js";
import { groups as variantGroups, recordFor, cardForName, variantForBoard } from "./variant.js";
import { FakeC7000, c7000Simulation, fakeC7000Options } from "./fakec7000.js";
import { APP_ENTRY } from "./iap.js";
import { slotBytes, locateCodec, lowPart } from "./c7000.js";
import { Stub, StubError, keepWriting } from "./stub.js";
import { F4Stub, f4Image, f4StubEntry, registerShort, withCodec } from "./f4stub.js";
import { f4LoaderReader } from "./readers.js";
import * as openfw from "./openfw.js";
import { register, backendOf, bundleBackend, allBackends } from "./backends.js";
import * as diag from "../diag.js";
import { initReporting, reportLine, reportingActive, errorNotice, reportButton, setAdapter } from "../report.js";
import * as adapter from "./adapter.js";
import * as stockline from "./stockline.js";
import * as crumbs from "./trail.js";
import { missingApi, kitPanel, kitLine, supportNotices } from "./manual.js";
import { showBetaNotice } from "./beta.js";
import { START_KEEP, addedPacks, currentBuild, dropPresetPacks, planUpdate } from "./update.js";
import { readDfuInfo, choiceFor, hwoptAction, pendingHwopt, majorsFor, runsOriginal, BOOTLOADER } from "./origversion.js";
import { readOriginal, deviceKind, spiSeconds, Guard } from "./origbackup.js";
import { toSerial, CLICK_WAIT_MS } from "./netmode.js";

// ---------------------------------------------------------------------------------------------------------------
// strings and DOM

const app = document.getElementById("flasher");

class NetworkModeError extends Error {}
// A refusal from the backend (its "detail", or a build's error): a feature or option the build doesn't know means
// the page and the version it builds are out of step
class ApiError extends Error {}
// a build the service couldn't fit in the radio (buildfit.js): told as what to change, not as a fault to report
class FitError extends Error {
	constructor(fit) { super(`too big: ${fit.region}`); this.fit = fit; }
}

// Every error shown goes through here: it is logged once (console, bug report) with the step it happened in. The
// browser's own USB and serial errors say little ("Failed to open serial port."): they get what to do, with the
// browser's words after it for a bug report
function errorText(e) {
	diag.error(`${S.task || "start"}/${stepsFor()?.[S.step] ?? S.step}`, e);
	const raw = e?.message || String(e);
	if (e instanceof DecisionError && e.key) return said(e.key, e.args) + (e.hint ? " " + t("flash.codec.why_not.hint") : "");
	const withRaw = (key) => `${t(key)} (${raw})`;
	if (e instanceof NetworkModeError) return t("flash.net.found");
	// the cable's own fault (a port that never opened, an adapter that stopped taking data): what it is, then what to do
	if (e instanceof CableError && e.code === "unreliable_usb") return withRaw("flash.cable.unreliable_usb");	// no cable to replace
	if (e instanceof CableError) return `${withRaw(`flash.cable.${e.code}`)} ${t("flash.cable.fix")}`;
	const browser = browserErrorKey(e);
	if (browser) return ["flash.err.no_device", "flash.err.security", "flash.err.gesture"].includes(browser) ? t(browser) : withRaw(browser);
	if (e instanceof DfuError && /^USB transfer/.test(raw)) return withRaw("flash.err.connection_lost");
	if (e instanceof LinkError && /^no answer/.test(raw)) return withRaw("flash.err.no_answer");
	if (e instanceof StubError && /not acknowledged/.test(raw)) return withRaw("flash.err.rom_no_ack");
	if (e instanceof ApiError && /^unknown (feature|option)/i.test(raw)) return withRaw("flash.err.build_mismatch");
	// fetch's own failure: offline, blocked, or the server unreachable
	if (e instanceof TypeError && /fetch/i.test(raw)) return withRaw("flash.err.download");
	return raw;
}

// A catalog string whose args may themselves be catalog strings ({key, args}: decide.js)
function said(key, args = {}) {
	return t(key, Object.fromEntries(Object.entries(args).map(([k, v]) => [k, v?.key ? said(v.key, v.args) : v])));
}

// A language's name in the page's language ("es": "Spanish" on an English page), else its code
function languageName(code) {
	try {
		return new Intl.DisplayNames([LANG], { type: "language" }).of(code) || code;
	} catch (e) {
		return code;
	}
}

// ---------------------------------------------------------------------------------------------------------------
// state

// A fresh start; reset() puts these back (a Set, an array) rather than nulling them
const initialState = () => ({
	task: null, step: 0, data: null, radio: null, board: null, selection: null, sim: null, fakeRadio: null,
	look: null,		// the look card picked (radios.json looks id), null for the radio's own: the model stamped (stampedImage)
	firmware: null,		// {manifest, image, source}
	now: null,		// what runs on the radio: {kind: "rfoundry", probe} | {kind: "stock", version} | {kind: "unknown"}, with
			// openfw: true when the user chose "Another open firmware" (explain.js nowFor), plus radioType and git
			// once a probe recognized it (openfwRecognized): then the step backs it up (openfw.js)
	openfwRead: null,	// another open firmware's backup (openfw.readBackup), kept so a stopped read continues
	openfwFound: null,	// what it found: {key, codec} (booleans; S.key and S.savedCodec hold them)
	openfwSaved: null,	// the bundle it saved: {name, size}
	openfwAbort: null,	// stops a backup that is reading
	stock: null,		// {name, data, info: identify()}
	readout: null,		// the internal flash read from the radio, for the flash log: {len, sha256, id} (noteReadout)
	learned: null,		// what the original firmware's version settles (origversion.js): {version, choice, device, stored}
	key: null,
	keySource: null,	// where the key came from (getKey), for error reports
	vendorPick: null,	// the last vendor file picked and what was found in it (pickedStock), for error reports
	decision: null,
	backupParts: [], backupDone: false,
	bundle: null, restoreTarget: null,
	link: null,
	packsDismissed: new Set(),	// language packs the user said no to on the build step (langsuggest.js)
	startLang: null,	// the Radio language picked on the build step; null: on an installation the page's (langsuggest.js)
	langAdded: null,	// the language pack that pick put in the build, taken out again when the pick changes
	customPicked: false,	// the Custom card picked before any feature changed
	build: null,		// a custom build in progress: {selection, text, error}
	useId: null,		// the flash log's id for this use (see useId)
	openGroups: new Set(),	// feature groups expanded on the build step
	showFeatures: true,	// Edit Build of an update: its list of features is open
	unknownKey: null,	// the selection an update starts from when the radio doesn't say its build: not shown as its build
	planned: null,		// what an update installs without Edit Build: {key, options}, its selection and build options
	editSeen: false,	// the build step was open since Edit Build was pressed
	editFrom: null,		// the selection Edit Build started from: {key, names: the features kept that its preset left out}
	allNames: false,	// the update step lists every feature it names (nameList)
	pick: null,			// the version picked on the page: {task, version}, for that task only (versionNow, changeVersion)
	openedAt: 0,		// the step a radio's own link opened the page at
	openTip: null,		// the feature whose ⓘ bubble is open
});
const S = initialState();

// minimal non-invasive reporting for helping the RadioFoundry project track programming failures; opt out with
// ?reporting=0
const FLASH_LOG = new URLSearchParams(location.search).get("reporting") !== "0";

// A version link (/flash/?version=<tag, full commit hash or branch name>) builds that version instead of the latest release. The tab keeps
// it for the session, so a reload or a visit to another page doesn't lose it; ?version= (empty) or the banner drops it.
const VERSION_STORE = "rfoundry-flash-version";
let VERSION_REF = (() => {
	const q = new URLSearchParams(location.search).get("version");
	const ref = q && /^[0-9A-Fa-f]+$/.test(q) ? q.toLowerCase() : q;
	try {
		if (ref) sessionStorage.setItem(VERSION_STORE, ref);
		else if (ref === "") sessionStorage.removeItem(VERSION_STORE);
		return sessionStorage.getItem(VERSION_STORE);
	} catch (e) { return ref || null; }
})();
const versionShort = () => refShort(VERSION_REF);

// The channel the build comes from (channel.js). An update starts from the one of the radio's build
const boardReleases = () => (S.radio ? S.data.releases.filter((x) => x.board === S.radio.id) : null);
const versionNow = () => (S.pick?.task === S.task ? S.pick?.version : null) || VERSION_REF;
const channelNow = () => resolveChannel({ versionRef: versionNow(), site: S.data.site, boardReleases: boardReleases(),
	running: S.task !== "update" || !S.current ? null : S.current.left ? { left: true } : S.current.probe?.version || {} });
// Whether the build is a developer's version link: the page warns and asks first. A channel was picked on the page
const versionLink = () => channelNow().channel === "link";
// What the page calls a channel's build: "Stable v26.12", "Nightly Nov 21, 2026"; any other by its ref
function channelLabel(c) {
	if (c.channel === "link") return refShort(c.name);
	const d = c.channel === "nightly" ? new Date(S.data.site.nightly.date || "") : NaN;
	return t(`flash.channel.${c.channel}`, { version: isNaN(d) ? c.name : date(d, { dateStyle: "medium" }) });
}

// Another version, without a reload: change() sets it, and nowhere else does. An image built for the version before, or
// being built, goes with it. The features stay as they are, so the keys an update compares them with take the new version
function changeVersion(change) {
	const was = channelNow().ref;
	change();
	const rekey = (key) => (key?.startsWith(`${was}:`) ? channelNow().ref + key.slice(was.length) : key);
	for (const o of [S.planned, S.editFrom]) if (o) o.key = rekey(o.key);
	S.unknownKey = rekey(S.unknownKey);
	S.build = null;
	if (S.firmware?.origin !== "own") S.firmware = null;
}

// A channel picked on the page, for the task it is picked in: the next radio starts from its own. Not while the update's
// first step makes a backup
function useVersion(version, note) {
	if (working()) return note.replaceChildren(t("flash.channel.busy"));
	changeVersion(() => { S.pick = { task: S.task, version }; });
	render();
}

// A link to a channel (not to a developer's version) is a pick for the first task, made before the page opened
function pickFromLink() {
	if (![NIGHTLY, STABLE, S.data.site.beta].includes(VERSION_REF)) return;
	S.pick = { task: null, version: VERSION_REF };
	VERSION_REF = null;
	try { sessionStorage.removeItem(VERSION_STORE); } catch (e) { /* nothing kept */ }
}
// Start Over: the link's channel was for the task that ends
const dropChannelLink = () => VERSION_REF || history.replaceState(history.state, "", channelLink(location.href, null));

// Back to the release. An update picks it: without a version it would take the channel of the radio's build.
// redraw = false: the caller keeps its view (a build about to start), only the banner goes
function dropVersion(redraw = true) {
	changeVersion(() => {
		VERSION_REF = null;
		S.pick = S.task === "update" ? { task: "update", version: STABLE } : null;
	});
	try { sessionStorage.removeItem(VERSION_STORE); } catch (e) { /* nothing kept */ }
	history.replaceState(history.state, "", channelLink(location.href, null));
	if (redraw) render();
	else document.querySelector(".version-banner")?.remove();
}

// Asked once per build, before a version build starts: true builds it, "release" drops the link and builds the
// release, false stays on the step
function confirmVersion() {
	return new Promise((done) => {
		const close = (v) => { dlg.close(); dlg.remove(); done(v); };
		const dlg = h("dialog", { class: "confirm", "aria-labelledby": "version-confirm-title", oncancel: (e) => { e.preventDefault(); close(false); } },
			h("h2", { id: "version-confirm-title" }, t("flash.version.confirm_title", { ref: versionShort() })),
			h("p", {}, t("flash.version.confirm_text", { ref: versionShort() })),
			h("p", { class: "small muted" }, t("flash.version.confirm_back")),
			h("div", { class: "confirm-actions" },
				button(t("flash.version.use_release"), () => close("release"), { quiet: true }),
				button(t("flash.version.confirm_go", { ref: versionShort() }), () => close(true), { primary: true })));
		document.body.append(dlg);
		dlg.showModal();
	});
}

// on every step while a version link is in use: what gets built, and the way back to the release. Beta and Nightly are
// named without the warning a developer's link gets, the default not at all, unless the radio picked has no release and
// the step before it named one
function versionBanner() {
	const c = channelNow();
	if (c.channel === "beta" || c.channel === "nightly" || (c.channel === "dev" && S.radio && S.data.site.release))
		return h("div", { class: "notice info version-banner" }, h("p", {}, h("b", {}, channelLabel(c) + "."), " ", t(`flash.channel.${c.channel}_text`)));
	if (c.channel !== "link") return null;
	const ok = validRef(VERSION_REF);
	return h("div", { class: `notice ${ok ? "warn" : "bad"} version-banner` },
		h("p", {}, ok ? [h("b", {}, t("flash.version.title", { ref: versionShort() })), " ", t("flash.version.text")] : t("flash.version.bad", { ref: VERSION_REF })),
		h("p", {}, h("a", { href: "#", onclick: (e) => {
			e.preventDefault();
			// another version ends an installation under way, so it asks as Start Over does
			return working() ? startOver(() => dropVersion(false)) : dropVersion();
		} }, t("flash.version.use_release"))));
}

async function api(method, path, body) {
	const r = await fetch(new URL(path, API), body ? { method, headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) } : { method });
	const j = await r.json().catch(() => ({}));
	if (!r.ok) throw new ApiError(typeof j.detail === "string" ? j.detail : `HTTP ${r.status}`);
	return j;
}

// "Send this file for further analysis": a vendor firmware file the page couldn't take the codec from, or failed on after
// identifying it, goes to the backend (POST /v1/samples: vendor containers only, size and rate limited, never served
// back), so its build can be mapped or the fault reproduced. Only on the user's click, with what was found; nothing
// from the radio, unless the file is the firmware the page read from it (cand.note then says so, and the user isn't asked
// where it came from). problem (explain.js): what went wrong; for a fault in the page its message goes with the user's
// note. Not offered in a simulation
function analysisOffer(cand, boardId, problem = null) {
	if (!cand || S.sim) return null;
	const internal = problem?.problem === "internal";
	const dump = cand.reason === "progmem-dump";
	const status = h("p", { class: "small" });
	const note = cand.note ? null : h("textarea", { class: "analysis-note", rows: 2, maxlength: 400, placeholder: t("flash.analysis.note") });
	const send = button(t("flash.analysis.send"), async () => {
		send.disabled = true;
		status.textContent = t("flash.analysis.sending");
		const page = internal && problem.raw ? ` [page: ${problem.raw}]` : "";
		const q = new URLSearchParams({ board: boardId, name: cand.file.path?.split("/").pop() || cand.file.name || "", reason: cand.reason,
			version: S.data.site.version || "", note: ((cand.note || note.value.trim()) + page).slice(0, 500) });
		let refused = false;
		try {
			const r = await fetch(new URL(`samples?${q}`, API), { method: "POST", headers: { "Content-Type": "application/octet-stream" }, body: cand.file.data });
			const j = await r.json().catch(() => ({}));
			// FastAPI's own validation errors carry a list, the backend's refusals a string
			if (!r.ok) {
				refused = true;
				const e = new Error(typeof j.detail === "string" ? j.detail : `HTTP ${r.status}`);
				// the page offered a file the backend doesn't take: a fault between the two, not the user's
				if (r.status === 415 || r.status === 422) diag.error("flash/send file", e, { board: boardId, reason: cand.reason });
				throw e;
			}
			status.textContent = t(j.status === "already-have" ? "flash.analysis.have" : "flash.analysis.sent");
		} catch (e) {
			status.textContent = t(refused ? "flash.analysis.refused" : "flash.analysis.failed", { error: e.message });
			send.disabled = false;
		}
	});
	const name = cand.file.path?.split("/").pop() || cand.file.name || "";
	return h("div", { class: "notice" }, h("strong", {}, t(dump ? "flash.analysis.title_dump" : "flash.analysis.title")),
		h("p", {}, t(internal ? "flash.analysis.text_internal" : dump ? (cand.unsure ? "flash.analysis.text_unsure" : "flash.analysis.text_dump") : "flash.analysis.text", { name })), note, send, status);
}

// the board in use by the name of the card picked (asPicked), any other by its own
const radioName = (id) => (S.radio && id && id === S.board?.id ? S.radio.name : null) || fb().boards[id]?.name || S.data?.radios?.find((r) => r.id === id || r.flash?.board === id)?.name || id || "";

// Why a picked vendor file can't be used (explain.js): what happened, why, what to do, the exact message folded away,
// and the send offer where the file can help. offer: the analysis candidate for this problem. A build without a codec
// map also lists every supported file to select instead (in full: the user is choosing one), folded when there are many
// (explain.js foldSupported), and in a sentence of its own what else the codec can come from (a program flash read)
function problemNotice(p, { offer = null, boardId = S.board?.id } = {}) {
	S.vendorPick = { ...(S.vendorPick || {}), problem: p };
	const vars = { file: p.file || t("flash.problem.this_file"), radio: radioName(boardId), other: radioName(p.board),
		what: p.known || t("flash.codec.stock_build", { radio: radioName(boardId) }) };
	const internal = p.problem === "internal";
	const unmapped = p.problem === "unmapped";
	// a dump of this radio's firmware that has no map yet: it restores, and the same supported files give the codec
	const dump = p.problem === "dump";
	const { files, also } = unmapped || dump ? supportedFiles(fb(), boardId) : { files: [], also: [] };
	const download = dump && S.radio?.flash.stock_download
		? h("a", { href: S.radio.flash.stock_download, target: "_blank", rel: "noopener" }, t("flash.problem.dump.download")) : null;
	const list = h("ul", { class: "supported-files" }, files.map((n) => h("li", {}, n)));
	return h("div", { class: "notice bad problem" },
		h("strong", {}, t(`flash.problem.${p.problem}.title`, vars)),
		h("p", {}, t(`flash.problem.${p.problem}.text`, vars), internal ? [" ", t(reportingActive() ? "flash.problem.internal.reported" : "flash.problem.internal.report")] : null,
			unmapped && p.key ? [" ", t("flash.problem.unmapped.key")] : null),
		p.raw ? h("details", { class: "small" }, h("summary", {}, t("flash.problem.details")), h("pre", { class: "log" }, p.raw)) : null,
		OFFER.has(p.problem) || offer?.unsure ? analysisOffer(offer, boardId, p) : null,
		files.length ? h("p", {}, t(dump ? "flash.problem.dump.instead" : "flash.problem.unmapped.instead", vars), download ? [" ", download] : null) : null,
		!files.length ? null : dump || foldSupported(files)
			? h("details", {}, h("summary", {}, t("flash.problem.unmapped.all", { n: files.length })), list) : list,
		also.length && !dump ? h("p", {}, t(files.length ? "flash.problem.unmapped.also" : "flash.problem.unmapped.only", { what: also.join(" or ") })) : null,
		reportLine());	// a file the page can't use may be the page's fault: the user can send it with the report
}

// An error from a step that uses a vendor file: its problem explained when it is one (logged and reported like every
// error), else the plain message. file: the vendor file in use ({name, data}), offered when the fault is the page's
function failureNotice(e, file = null) {
	const text = errorText(e);
	const p = errorProblem(e);
	if (!p) return errorNotice(text);
	return problemNotice({ ...p, file: p.file || file?.name || null },
		{ offer: file ? offerFile({ path: file.name, data: file.data }, fb(), p.problem) : null });
}

// A radio that didn't answer the probe: the message, and what the port gave meanwhile for the report (link.js
// whyNoAnswer(): nothing, another open firmware that gave its radio info, or another firmware's bytes). written: the
// manifest of the build just written, so that a RadioFoundry build without the debug link is named as that
async function noAnswer(link, { written = null } = {}) {
	const why = await whyNoAnswer(link, { written });
	diag.note("no answer", why);
	const key = noAnswerKey(why);
	const e = new Error(t(key));
	e.key = key;	// the report groups by it, not by the translated message (report.js captureOptions)
	e.params = why;
	return e;
}

// One id per use: the custom build requests and the write that follows share it; each write ends the use
const useId = () => (FLASH_LOG && !S.sim ? (S.useId ||= crypto.randomUUID()) : undefined);
// The browser's language preferences, for the flash log only (the backend keeps at most 10 tags of 35 characters)
const browserLanguages = () => (navigator.languages?.length ? [...navigator.languages].slice(0, 5) : (navigator.language ? [navigator.language] : []));

// The vendor firmware involved in this use, as the flash log takes it: lengths, SHA-256 and a short id, never bytes.
// stock: the file used (the inner one for a zip); readout: the internal flash read from the radio
function stockLog() {
	const o = {};
	if (S.stock?.data && S.stock.info?.sha) Object.assign(o, { stock_len: S.stock.data.length, stock_sha256: S.stock.info.sha, stock_id: logId(S.stock) });
	if (S.readout) Object.assign(o, { readout_len: S.readout.len, readout_sha256: S.readout.sha256, readout_id: S.readout.id });
	return o;
}

// Remember an internal-flash readout for the flash log. A failure to hash never stops a backup
async function noteReadout(data) {
	try {
		const info = await stockfw.identify(data, fb(), S.board?.id);
		S.readout = { len: data.length, sha256: info.sha, id: (info.known ? `known:${info.known}` : S.now?.kind || "unidentified").slice(0, 64) };
		S.readoutBytes = data;
	} catch (e) { diag.error("flash/readout hash", e); }
}

// Fire and forget: a flash never waits for these or fails because of them. The vendor firmware known by now goes along
function flashStarted(what) {
	diag.note("flash started", what);
	const id = useId();
	if (!id) return null;
	S.useId = null;
	const sent = fetch(new URL("flashes", API), { method: "POST", keepalive: true, headers: { "Content-Type": "application/json" },
		body: JSON.stringify({ id, tool: "web", tool_version: S.data.site.version || "", languages: browserLanguages(), ...stockLog(), ...(S.adapter ? { adapter: S.adapter } : {}), ...what }) }).catch(() => {});
	S.lastFlashId = id;
	return (S.lastStarted = { id, sent, marked: new Set() });
}

// A milestone of the use: first_byte, last_byte (data on the radio) or verify (the check after, with its outcome). Each is
// sent once; fire and forget like the rest
async function flashMark(started, event, outcome = null) {
	if (!started || started.marked.has(event)) return;
	started.marked.add(event);
	diag.note("flash " + event, outcome);
	await started.sent;
	fetch(new URL(`flashes/${started.id}/events`, API), { method: "POST", keepalive: true, headers: { "Content-Type": "application/json" },
		body: JSON.stringify({ event, ...(outcome ? { result: outcome.ok ? "success" : "fail", reason: (outcome.reason || "").slice(0, 300) } : {}) }) }).catch(() => {});
}

async function flashFinished(started, error = null) {
	stopBars();	// a bar left short of 100% by a failure or a cancel stops saying it waits
	if (error && started) diag.inFlashLog(error);	// before errorText records it
	if (error) errorText(error);
	else diag.note("flash finished");
	if (!started) return;
	await started.sent;
	// the readout may have come after the start (the backup task), so the end carries it too
	const body = { ...stockLog(), ...(error ? { result: "fail", reason: errorText(error).slice(0, 300) } : { result: "success" }),
		...(S.adapter ? { adapter: S.adapter } : {}), trail: diag.trail(200).map((l) => diag.scrub(l).slice(0, 300)) };
	// a keepalive request carries 64 KB at most: the oldest steps go first
	let json = JSON.stringify(body);
	while (new TextEncoder().encode(json).length > 60000 && body.trail.length) {
		body.trail.splice(0, 20);
		json = JSON.stringify(body);
	}
	fetch(new URL(`flashes/${started.id}`, API), { method: "PATCH", keepalive: true, headers: { "Content-Type": "application/json" },
		body: json }).catch(() => {});
}

const STEPS = {
	install: ["radio", "build", "now", "codec", "write", "done"],
	backup: ["radio", "backup"],
	restart: ["radio", "restart"],
	restore: ["bundle", "restore"],
	help: ["radio", "symptom", "recover"],
};
// An update before the radio is known; its backend then says how it is reached (backends.js)
STEPS.update = ["update", "write", "done"];
// A radio running RadioFoundry that updates over the cable has no codec decision to make: the step goes
const STUB_INSTALL = ["radio", "build", "now", "write", "done"];
// Installing again from the help task: what runs on the radio is known to be broken, so that question goes
const RECOVER_INSTALL = ["build", "codec", "write", "done"];
// The radio's backend (backends.js) decides a task's steps; the shared ones otherwise. An update whose build the user
// edits (or whose build the radio doesn't say) takes the build step after its first
function stepsFor() {
	const s = (S.radio && backendOf(S.radio).steps(S.task, { recovering: !!S.recovering })) || STEPS[S.task];
	return S.task === "update" && S.editBuild ? [s[0], "build", ...s.slice(1)] : s;
}
const backend = () => backendOf(S.radio);
// A radio without a display: what the page tells the user to look at can't be its screen
const noScreen = () => hasNoScreen(S.radio);

async function loadData() {
	const get = async (name) => (await fetch(`${ROOT}data/${name}`)).json();
	const [radios, features, variants, fb, releases, site] = await Promise.all(
		["radios.json", "features.json", "variants.json", "flash-boards.json", "releases.json", "site.json"].map(get));
	// repository texts in the page's language where the catalog overrides them (feature.<SWITCH>.*, variant.<id>.*)
	const feats = features.features.map((f) => ({ ...f, title: tOr(`feature.${f.name}.title`, f.title), help: tOr(`feature.${f.name}.help`, f.help) }));
	const vars = variants.variants.map((v) => ({ ...v, title: tOr(`variant.${v.id}.title`, v.title), summary: tOr(`variant.${v.id}.summary`, v.summary) }));
	return { radios: radios.radios, features: feats, groups: features.groups, reported: features.reported || [],
		variants: vars, fb, releases: releases.releases, site };
}

const fb = () => (S.sim ? S.sim.fb : S.data.fb);
// Every image comes from the build service, so a radio needs only a backend the page has for it (backends.js)
// In the practice mode only the simulated radio: S.sim (its key, stock file, fake radio) is that radio's, and another
// one picked on the radio step met a missing stock file at the codec step (OPENDIGITALRADIO-22)
const available = (r, task) => (!S.sim?.radio || r.id === S.sim.radio) && backendOf(r).available(r, fb(), task);

// The STM32 radios: stock firmware is reached through the AnyRoad bootloader (dfu.js), which takes
// the key from the stock file; a radio running RadioFoundry with stub entry also updates and backs up through the STM32F4
// loader (f4stub.js), and backs up over the debug link without it (backup.js). Stock firmware isn't backed up here.
register({
	id: "anyroad-dfu",
	loaderInstall: true,	// installs through a Cortex-M loader left running (stubPanel)
	available: (r, fbd, task) => (task === "backup" ? r.backup.rfoundry === "full" : !!fbd.boards[r.flash.board]?.key_sha256),
	// an update writes over the cable when it can, through the bootloader otherwise (its codec decided from the radio)
	steps: (task, { recovering }) => (task === "update" ? STEPS.update : task !== "install" ? null : recovering ? RECOVER_INSTALL
		: stubRoute() ? STUB_INSTALL : null),
	views: { now: nowView, codec: codecView, write: writeView, done: doneView, backup: backupView, restore: restoreView },
	recovery: { first: "updatemode", stock: "file", reach: null, stockText: "flash.help.fix.stock_text" },
});

// The STM32F4 loader route (f4stub.js): the radio runs RadioFoundry with stub entry and its codec, the image leaves the codec
// alone, and nobody asked for a bootloader mode. Everything else, a stock radio first of all, uses the bootloader.
const f4Board = () => fb().f4stub?.boards[S.board?.id];
// The loader's SPI NAND read, bytes a second, for the backup's time estimate (backupNow): 4 MB in 37 s, single SPI, GD32 stub
const NAND_RATE = 113e3;
// A chip whose flash size register reads less than the firmware's flash: the loader would refuse the top sectors
const shortRegister = () => !!(f4Board() && S.now?.kind === "rfoundry" && registerShort(S.now.flashKb, f4Board().owned));
// The radio reports a codec where an earlier release kept it (board.codec.former): partly in flash this release's
// application uses, so the install moves it, from the copy read back from the radio before anything is erased
const codecMoves = (probe = S.now?.probe) => !!probe?.codec && (S.board?.codec.former || []).includes(probe.codec);
// The copy read back from the radio is kept in this browser (IndexedDB), not only in this page: a codec move takes it
// only then (decide.js savedKept). The simulator keeps nothing and stands in for a browser that does
const savedKept = () => !!S.savedCodec && (!!S.sim || !!S.savedCodec.stored);
// The picked stock file gives this radio's codec
const stockGivesCodec = () => !!S.stock && stockfw.profileFor(fb().profiles, S.stock.info?.sha, S.board.id)?.board === S.board.id;
// A codec that moves takes the loader route whenever the radio offers it: from the copy kept in this browser, else from
// the stock file the loader step asks for (stubSegments). A move that stops halfway is finished from either through the
// bootloader route; a copy only in this page is never used for a move
const stubRoute = () => !!((S.task === "install" || S.task === "update") && f4Board() && S.now?.kind === "rfoundry" && S.now.stubOffer && !S.requested
	&& (codecPresent(S.board, S.now.probe?.codec) || codecMoves())
	&& !S.firmware?.manifest.codec?.included && !shortRegister());
// The loader hand-over RadioFoundry offers now: the one probed before the install, or after a first install (doneView)
// the one the build just written offers, while S.now still says what ran before it. A loader left running (S.now.left)
// is no hand-over RadioFoundry offers
const loaderOffer = () => (!f4Board() ? null : S.now?.kind === "rfoundry" && !S.now.left ? S.now.stubOffer : S.now?.afterOffer || null);
let f4Json = null;
const f4StubJson = async () => (f4Json ||= await (await fetch(`${ROOT}data/f4-stub.json`)).json());

// Build options (radios.json flash.build_options, such as the MD-380's band): all chosen, and the value a radio
// running RadioFoundry reports by its debug link name
const buildOptions = () => S.radio?.flash.build_options || [];
const optionsChosen = () => buildOptions().every((o) => S.buildOptions?.[o.name]);
function optionsFromProbe(p) {
	for (const o of buildOptions()) {
		const v = o.values.find((x) => x.board_name === p.board);
		if (v) S.buildOptions = { ...S.buildOptions, [o.name]: v.id };
	}
}
// the option a radio's debug link name says, if it contradicts the one chosen: [option, value] or null
function optionMismatch(p) {
	for (const o of buildOptions()) {
		const v = o.values.find((x) => x.board_name === p.board);
		if (v && S.buildOptions?.[o.name] && S.buildOptions[o.name] !== v.id) return [o, v];
	}
	return null;
}

// the option the original firmware version the user picked settles, if it contradicts the one chosen (stockline.js)
const stockOptionMismatch = (version) => stockline.stockOptionMismatch(buildOptions(), S.buildOptions, version);

// ---------------------------------------------------------------------------------------------------------------
// connections (real or simulated)

// What runs on the radio, once it answered as RadioFoundry: on the STM32 radios also whether it offers the loader hand-over
// flashKb: the chip's flash size register (INFO_CHIP) on a loader board, null when the radio didn't say: the loader is
// bounded by it, and some chips read less than the board's flash (f4stub.js registerShort). storage: its settings
// region (link.js storageInfo), "none" on a memory chip too small to store anything. uid: the chip UID (INFO_CHIP), which
// names the radio's codec copy in this browser (codecsave.js), null when the radio didn't say
async function rfoundryNow(link, p) {
	const storage = await link.storageInfo().catch(() => null);
	if (storage?.region === "nomap") diag.note("no storage region", { flash: await link.flashSize() });
	const chip = await Promise.resolve().then(() => link.chip()).catch(() => null);
	const uid = chip?.uid || null;
	if (!f4Board()) return { kind: "rfoundry", probe: p, stubOffer: null, storage, uid };
	return { kind: "rfoundry", probe: p, stubOffer: await Stub.rfoundryOffer(link), flashKb: chip?.flashKb ?? null, storage, uid };
}

// The STM32F4 loader an earlier visit left running on the open port (an install that stopped part way, a closed tab or a
// reload): RadioFoundry is silent then, and the loader answers instead. Taken over only when it serves this radio
// (F4Stub.leftRunning: a refusal goes up). board: the radio's f4stub entry; null on the update task, whose radio is not
// known yet: a loader serving any radio is taken, and its record names the radio (leftRadio)
const leftLoader = (link, board = f4Board()) => F4Stub.leftRunning(link.s, { log: (m) => diag.note(m), reopen: reopenRFoundryPort, board });

// The radio a loader left running serves, from the board id in its record (HELLO), or null: no record (an unconfigured or
// older loader), or a board this page doesn't list
const leftRadio = (stub) => {
	const boards = fb().f4stub?.boards || {};
	if (!stub.info.boardId) return null;
	for (const card of S.data.radios) {
		if (!available(card, "install")) continue;
		for (const board of [card.flash.board, ...(card.variant_boards || []).map((v) => v.id)])
			if (boards[board]?.stub_id === stub.info.boardId) return { card, board };
	}
	return null;
};

// The radio a loader left running serves, found when RadioFoundry is silent (Detect Radio, the update's connect step). On a
// radio this page installs only through its update mode, the loader is left: back into the firmware when the commit word
// is in, else the update mode's keys
async function leftCard(left) {
	const found = leftRadio(left);
	if (!found) throw new Error(t("flash.f4.left_unknown"));
	if (!backendOf(found.card).loaderInstall) {
		if (!(await left.committed(found.card.flash.bl2))) throw new Error(t("flash.f4.left_update_mode", { radio: found.card.name, keys: keyList(holdKeys(found.card)) }));
		await left.restartFirmware();
		throw new Error(t("flash.f4.left_restarted"));
	}
	return found;
}

// What the radio holds, read through a loader left running, as rfoundryNow reads it over the debug link: the codec from
// its descriptor (else the windows checked against the stock profiles), so the install keeps it or moves it as on a
// radio that answered, and the codec guard and the copy of the codec still apply. left.committed: the application's
// commit word is in, so the radio can leave the loader into its firmware
async function leftLoaderNow(stub) {
	const codec = (await describedCodec(stub, S.board, fb())) ?? ((await readCodec(stub, S.board, fb())) ? S.board.codec.id : null);
	const probe = { board: S.board.debuglink_names[0], codec };
	diag.note("loader left running", { codec, version: stub.info.version });
	return { kind: "rfoundry", probe, stubOffer: { left: true }, left: { committed: await stub.committed(S.radio?.flash.bl2) }, flashKb: stub.info.flashKb, storage: null, uid: null };
}

// A loader left running by an earlier visit, as c7000ui.js connectPanel's "attach": the user may only want the radio
// back, so nothing goes on by itself. The step's Continue installs through the loader; Restart Radio only on a radio
// whose commit word is in (restartFirmware reads it again first). The install's current firmware step and the update's
// connect step show the same notice. onRestarted: the step draws again, the radio back on its firmware
function leftNotice(status, onRestarted) {
	const L = S.now.left;
	const restart = !L.committed ? null : button(t("flash.c7.connect.restart"), async () => {
		restart.disabled = true;
		try {
			if (L.restart) await L.restart();	// on a programming cable
			else {
				const stub = await leftLoader(await connectSerial());
				if (!stub) throw new Error(t("flash.c7.write.lost"));
				await stub.restartFirmware();
				await dropSerial();
			}
			onRestarted();
			status.replaceChildren(notice(t("flash.f4.guard_restarted"), "ok"));
		} catch (e) {
			restart.disabled = false;
			status.replaceChildren(errorNotice(errorText(e)));
		}
	}, { quiet: true });
	return h("div", {}, h("div", { class: `notice ${L.committed ? "info" : "action"}` }, h("p", {}, h("b", {}, t("flash.f4.left_title"))),
		h("p", {}, t(L.committed ? "flash.f4.left_text" : L.unknown ? "flash.second.unknown" : "flash.f4.left_incomplete")),
		L.restart || stubRoute() ? null : h("p", {}, t("flash.f4.left_no_codec"))), restart ? h("p", {}, restart) : null);
}

const grantedRFoundryPorts = async () => (await serialApi().getPorts()).filter((p) => {
	const i = p.getInfo();
	return i.usbVendorId === RFOUNDRY_USB.usbVendorId && i.usbProductId === RFOUNDRY_USB.usbProductId;
});

// Practice mode never reaches a real radio: a step its simulated radio doesn't cover connects nothing, rather than
// open a port the browser granted to the site before (the radio there may be any radio, its channels anyone's)
function practiceStop() {
	if (S.sim) throw new Error(t("flash.sim.no_radio"));
}

async function connectSerial() {
	// a radio switched off, restarted or put in update mode since: its old port is gone, the browser lists it afresh
	if (S.link?.s.lost) await dropSerial();
	if (S.link) return S.link;
	let stream;
	if (S.fakeRadio) stream = S.fakeRadio.serialStream();
	else {
		practiceStop();
		if (!serialSupported()) throw keyedError("flash.err.no_serial");
		if (await networkModeSeen() && !(await leaveNetworkMode())) throw new NetworkModeError();
		const granted = await grantedRFoundryPorts();
		stream = granted.length ? await SerialStream.open(granted[0]) : await SerialStream.request();
		useAdapter(adapter.fromSerialInfo(stream.port?.getInfo?.()));
	}
	S.link = new Link(stream);
	return S.link;
}

// The loader's port after it enumerated again: the same USB IDs and serial number, so the browser lists it as granted
// (no prompt). With several granted, try n takes the next one, the newest first. Throws until it is back.
async function reopenRFoundryPort(n = 0) {
	if (S.fakeRadio) return S.fakeRadio.serialStream();
	practiceStop();
	const ports = await grantedRFoundryPorts();
	if (!ports.length) throw new Error("not back yet");
	return SerialStream.open(ports[ports.length - 1 - n % ports.length]);
}

// After the loader's restart: RadioFoundry answering on its port again (S.link set), within ms. false: it hasn't come back
async function waitForRFoundry(ms = 20000) {
	const end = Date.now() + ms;
	while (Date.now() < end) {
		await sleep(S.fakeRadio ? 10 : 1000);
		let stream = null;
		try {
			stream = await reopenRFoundryPort();
			const link = new Link(stream);
			if (await probe(link)) {
				S.link = link;
				return true;
			}
		} catch (e) { /* not back yet */ }
		try { await stream?.close?.(); } catch (e) { /* gone */ }
	}
	return false;
}

// A radio in network mode, asked for its serial port over WebUSB alone (netmode.js: no click needed, and no tab).
// true: it took the request, so the connect goes on. false: this browser can't reach it that way, the help offers the
// radio's own page. The wait is short: the connect that follows may open a chooser, in the same click
async function leaveNetworkMode() {
	const r = await toSerial({ http: false, ms: CLICK_WAIT_MS });
	if (r.how) switchedToSerial();
	return r.how !== null;
}

// The radio was taken out of network mode for this page: say so. No way back is offered: a restart (the end of an
// update, or the user's) puts it back by itself when USB network at start is on
let netBar = null;
function switchedToSerial() {
	if (netBar) return;
	netBar = h("div", { class: "notice info" }, h("p", {}, t("flash.net.switched_note")));
	app.before(netBar);
}

// A radio in USB network mode that this page was allowed to see before (no prompt)
async function networkModeSeen() {
	if (!usbSupported()) return false;
	try {
		return (await navigator.usb.getDevices()).some((d) => d.vendorId === RFOUNDRY_NET.vendorId && d.productId === RFOUNDRY_NET.productId);
	} catch (e) {
		return false;
	}
}

// Under a failed connect: the cable and driver tips, except where the radio answered with the open-firmware CPS
// (noAnswer kinds "openfw", "rfoundry-nodebug"): the connection worked, so the next step instead. openfw: that line
const ANSWERED = new Set(["openfw", "rfoundry-nodebug"]);
function connectHelp(e, openfw) {
	const kind = e?.params?.kind;
	if (!ANSWERED.has(kind)) return serialHelp();
	return h("p", {}, t(kind === "rfoundry-nodebug" ? "flash.err.rfoundry_nodebug_next" : openfw));
}

// Under every "connect the radio" button: when the serial chooser lists nothing, look for the radio as a network
// adapter and say how to switch it back
function serialHelp() {
	const out = h("div");
	const check = h("a", { href: "#", class: "small", onclick: async (e) => {
		e.preventDefault();
		if (S.sim) return;
		if (!usbSupported()) return out.replaceChildren(notice(t("flash.err.no_usb"), "bad"));
		try {
			await navigator.usb.requestDevice({ filters: [RFOUNDRY_NET] });
			out.replaceChildren(networkModeHelp());
		} catch (err) {
			out.replaceChildren(notice(err?.name === "NotFoundError" ? t("flash.net.none") : errorText(err)));
		}
	} }, t("flash.net.check"));
	// the switch itself needs no USB chooser: the radio's own page does it (netmode.js), so it is offered at once
	const offer = h("a", { href: "#", class: "small", onclick: (e) => {
		e.preventDefault();
		if (S.sim) return;
		const help = networkModeHelp({ found: false });
		out.replaceChildren(help);
		help.querySelector("button")?.click();	// this click is the one the tab opens from
	} }, t("flash.net.offer"));
	return h("div", {}, h("p", { class: "small" }, check, " · ", offer), out);
}

// The radio is in network mode: a button that asks it for its serial port (netmode.js), and the steps on the radio
// for when that doesn't reach it
function networkModeHelp({ found = true } = {}) {
	const result = h("div");
	const go = button(t("flash.net.switch"), async () => {
		go.disabled = true;
		result.replaceChildren(h("p", { class: "muted" }, t("flash.net.switching")));
		const r = await toSerial();
		go.disabled = false;
		if (r.back) switchedToSerial();
		result.replaceChildren(notice(t(r.back ? "flash.net.switched" : "flash.net.switch_unseen"), r.back ? "ok" : ""));
	}, { primary: true });
	return h("div", { class: "notice info" },
		found ? h("p", {}, h("b", {}, t("flash.net.found"))) : null,
		h("p", {}, go), h("p", { class: "small" }, t("flash.net.not_secure")), result,
		h("p", { class: "small" }, t("flash.net.manual")),
		h("ol", { class: "steps" }, h("li", {}, t("flash.net.step1")), h("li", {}, t("flash.net.step2")), h("li", {}, t("flash.net.step3"))));
}

function connectError(e) {
	return e instanceof NetworkModeError ? networkModeHelp() : errorNotice(errorText(e));
}

async function dropSerial() {
	try { await S.link?.s.close(); } catch (e) { /* gone */ }
	S.link = null;
}

async function connectBootloader() {
	if (S.dfuReady) {	// found by the help task's update mode check a moment ago
		const tr = S.dfuReady;
		S.dfuReady = null;
		return tr;
	}
	if (S.fakeRadio) {
		if (S.fakeRadio.mode !== "bootloader") throw keyedError("flash.err.not_in_bootloader");
		return S.fakeRadio.dfuTransport();
	}
	practiceStop();
	if (!usbSupported()) throw keyedError("flash.err.no_usb");
	let tr;
	try {
		tr = await WebUsbTransport.request(S.board);
	} catch (e) {
		if (e instanceof NormalModeError) throw keyedError("flash.err.normal_mode");
		throw e;
	}
	useAdapter(adapter.fromUsbDevice(tr.device));
	return tr;
}

const KEY_STORE = (id) => `rfoundry-key-${id}`;

// Windows needs a driver for the bootloader; nobody else should read about it
const onWindows = () => /win/i.test(navigator.userAgentData?.platform || navigator.platform || "");
const WINUSB_STORE = "rfoundry-winusb-ok";

// Zadig steps (docs/user/02-installing.md). Open until this computer has reached a bootloader once, and always after a
// failed connect: without the driver Chrome either doesn't list the bootloader or can't open it.
function windowsDriverHelp({ failed = false } = {}) {
	let seen = false;
	try { seen = !!localStorage.getItem(WINUSB_STORE); } catch (e) { /* not remembered */ }
	const hex = (n) => n.toString(16).toUpperCase().padStart(4, "0");
	const usbId = S.board.dfu_ids ? S.board.dfu_ids.map(hex).join(" ") : "";
	return h("details", { class: `notice${failed ? " action" : ""}`, open: failed || !seen },
		h("summary", {}, t("flash.win.title")),
		failed ? h("p", {}, t("flash.win.failed")) : null,
		h("ol", { class: "steps" },
			h("li", {}, t("flash.win.step1"), " ", h("a", { href: "https://zadig.akeo.ie", target: "_blank", rel: "noopener" }, "zadig.akeo.ie")),
			h("li", {}, t("flash.win.step2")),
			h("li", {}, t("flash.win.step3", { product: S.board.dfu_product || "?", usb_id: usbId })),
			h("li", {}, t("flash.win.step4")),
			h("li", {}, t("flash.win.step5"))),
		h("p", { class: "small muted" }, t("flash.win.note")));
}

function savedKey(board) {
	try {
		const k = localStorage.getItem(KEY_STORE(board.id));
		return k ? fromHex(k) : null;
	} catch (e) {
		return null;
	}
}

// A radio that runs RadioFoundry hands over its bootloader key (bootkey.js), so updating it needs no stock file. Quiet when it
// can't: the stock file still works.
async function keyFromRadio(link) {
	if (S.key || !S.board?.key_sha256) return;
	const key = await readBootKey(link, S.board, fb().key_len);
	if (!key) return;
	S.key = key;
	S.keyFromRadio = true;
	S.keySource = "radio";
	diag.note(...crumbs.key("radio (debug link)"));
	if (!S.sim) try { localStorage.setItem(KEY_STORE(S.board.id), toHex(key)); } catch (e) { /* not remembered */ }
}

// A radio running RadioFoundry with its codec hands it over (codecsave.js), and this browser keeps a copy, one per radio
// (its chip UID): where an update erases the codec (keep_codec_supported false) or moves it (a codec where an earlier
// release kept it, codecMoves()), read again before anything is erased; elsewhere once, for an install that can't keep
// it (a radio back on stock firmware, an interrupted install, a radio in its bootloader). A move the radio can't be
// read for takes only the copy saved from this radio earlier. Quiet when there is none: the stock file still works.
// The copy is never deleted: an install that stops halfway is finished from it
async function codecFromRadio(link, probe, status) {
	const moves = codecMoves(probe);
	if ((!codecPresent(S.board, probe?.codec) && !moves) || S.savedCodec?.from === "radio") return;
	const uid = S.now?.uid || null;
	if (S.board.keep_codec_supported && !S.sim && !moves && (await loadCodec(S.board, fb(), { uid }))) return;
	status?.replaceChildren(h("p", { class: "muted" }, t("flash.now.reading_codec")));
	const got = await readCodec(link, S.board, fb());
	if (got) S.savedCodec = { ...got, uid, from: "radio", stored: S.sim ? false : await saveCodec(S.board, got.segments, uid) };
	else if (moves && !S.sim) {
		const saved = await loadCodec(S.board, fb(), { uid, strict: true });
		if (saved) S.savedCodec = { ...saved, from: "browser", stored: true };
	}
}

// A stock file the user picked (a .bin, a readout, or the vendor's zip with updaters and several builds inside),
// opened by vendorfile.js: the best file for this radio, identified, one line per file for the page (report), and
// what is wrong with it when nothing in it serves (explain.js): problem for the codec, keyProblem for a restore of the
// original firmware, which takes any build of this radio. What was picked also goes into error reports (S.vendorPick)
async function pickedStock(f) {
	const picked = { name: f.name, size: f.data.length, sha256: await sha256(f.data) };
	const none = { sha: null, known: null, profile: null };
	try {
		const opened = await openVendorFile(f.name, f.data, fb(), S.board.id);
		const report = describeVendorFile(opened, fb(), S.board.id);
		const b = opened.best;
		const common = { picked, opened, report, analysis: analysisCandidate(opened, fb(), S.board.id),
			problem: pickProblem(opened, S.board.id), keyProblem: pickProblem(opened, S.board.id, { need: "key" }) };
		S.vendorPick = { picked, opened, problem: common.problem };
		const info = b ? await stockfw.identify(b.data, fb(), S.board?.id) : none;
		const got = b ? { name: b.path.split("/").pop(), data: b.data, ...common, match: b.match, info } : { ...f, ...common, info };
		diag.note(...crumbs.filePicked(picked, got));
		S.picked = { name: f.name, data: f.data };
		return got;
	} catch (e) {
		// the opener reports what it can't read as a file problem, so this is the page's own fault
		diag.error("flash/open file", e);
		const problem = { problem: "internal", file: f.name, raw: e.message };
		S.vendorPick = { picked, opened: null, problem };
		return { ...f, picked, report: [e.message], problem, keyProblem: problem, info: none };
	}
}

// A stock file for this radio, whichever build: what a restore of the original firmware needs (the key and the
// application), not a codec profile. A flash readout is neither
// A file for another radio that only gives this one's codec (file_radio) is never this radio's firmware
// (nor kept in a backup as its stock firmware, which would offer it for a restore to stock)
const codecOnlyFile = (st) => !!(st?.match?.profile || st?.info?.profile)?.file_radio;
const stockForRadio = (st) => !!st && !codecOnlyFile(st)
	&& (st.match ? st.match.board === S.board.id && st.match.kind !== "readout"
		: !!st.info?.profile && st.info.profile.board === S.board.id);

// S.keySource says where the key came from, for error reports: "radio" (keyFromRadio), "saved", "file" or "sim"
async function getKey(board) {
	if (S.key) return S.key;
	if (S.sim) {
		S.keySource = "sim";
		return (S.key = S.sim.key);
	}
	const saved = savedKey(board);
	if (saved) {
		try {
			S.key = await checkKey(saved, board);
			S.keySource = "saved";
			diag.note(...crumbs.key("saved in this browser"));
			return S.key;
		} catch (e) { /* stale: derive again */ }
	}
	if (!S.stock) throw new Error(t("flash.err.need_stock_for_key"));
	// a file for another radio that gives this one's codec (an MD-9600 file for the DM-1701) never gives the key
	const only = S.stock.match?.profile || S.stock.info?.profile;
	if (only?.file_radio) throw new Error(t("flash.err.codec_only_key", { file: only.name, radio: only.file_radio, board: board.name }));
	// the opener already derived it from a build it had no profile for
	const found = S.stock.match?.board === board.id ? S.stock.match.key : null;
	S.key = await checkKey(found || await stockfw.deriveKey(S.stock.data, board.key_sha256, fb()), board);
	S.keySource = "file";
	diag.note(...crumbs.key(found ? "file (opener)" : "file (derived)"));
	try { localStorage.setItem(KEY_STORE(board.id), toHex(S.key)); } catch (e) { /* not remembered */ }
	return S.key;
}

// ---------------------------------------------------------------------------------------------------------------
// layout

// The steps that never talk to the radio: everything else may have a transfer running
const NO_TRANSFER = new Set(["radio", "build", "bundle", "symptom", "recover"]);
const transferStep = () => !!S.task && !NO_TRANSFER.has(stepsFor()[S.step]);
const transferring = () => !!S.writing || (barsRunning() && transferStep());
// Runs a write to the radio: Start Over then asks first, and both Back buttons wait, also while no bar moves (an erase, a
// check at the end)
async function whileWriting(run) {
	const before = !!S.writing, back = S.navBack, held = !!back?.disabled;
	S.writing = true;
	if (back) back.disabled = true;
	try {
		return await run();
	} finally {
		S.writing = before;
		if (back) back.disabled = held;
	}
}
// a step the backend can't leave half way (a second chip's install after the first's)
const noBack = () => !!S.radio && !!backend().noBack?.(stepsFor()[S.step]);
// one chip of two installed, the other one not yet
const halfInstalled = () => !!S.radio && stepsFor()[S.step] === "write" && !!backend().halfInstalled?.();
const working = () => transferring() || halfInstalled();
// also: what else a yes does, once nothing runs any more
const startOver = async (also = () => {}) => {
	if (working() && !(await confirmStartOver())) return;
	dropChannelLink();
	if (!working()) {	// or ended behind the question
		also();
		return reset();
	}
	// The stopped work still runs its own error handling: a new load of the page, so none of it meets the next session.
	// A link's #radio or #update would open a step instead of the start
	await letGo().catch(() => {});
	also();
	if (!S.sim) history.replaceState(null, "", location.pathname + location.search);
	location.reload();
};
const trail = stepHistory(window, {
	busy: () => transferring() || noBack(),	// refused where the page shows no Back either
	show: (place) => {
		if (!place) return reset();
		const [task, step] = place.split("/");
		S.task = task;
		S.step = Number(step);
		render();
	},
});

function render() {
	if (S.task && S.pick) S.pick.task ||= S.task;	// a link's pick
	S.openfwAbort?.abort();	// a backup of another open firmware stops when its step is left (openfwBackupNow)
	trail.sync(S.task ? `${S.task}/${S.step}` : "");
	app.replaceChildren();
	document.querySelector(".page-head")?.classList.toggle("compact", !!S.task);
	if (!S.task) return app.append(...[versionBanner(), startView()].filter(Boolean));
	const steps = stepsFor();
	const label = (s) => (S.radio && backend().stepLabel?.(s, S.task)) || s;
	const stepper = () => h("ol", { class: "stepper" }, stepsFor().map((s, i) =>
		h("li", { class: i < S.step ? "done" : "", "aria-current": i === S.step ? "step" : false }, t(`flash.step.${label(s)}`))));
	let shown = stepper();
	app.append(shown);
	render.stepper = () => { const n = stepper(); shown.replaceWith(n); shown = n; };
	if (S.sim) app.append(h("p", { class: "small muted sim-line" }, t("flash.sim.banner")), ...[simRadioPanel()].filter(Boolean));
	// an update's once the radio is connected: its build says the channel
	const choice = (S.step === 0 || S.step === S.openedAt) && (S.task === "install" || (S.task === "update" && S.now?.probe)) ? channelChoice() : null;
	app.append(...[choice || (S.task === "install" ? versionBanner() : null)].filter(Boolean));
	if (S.radio && S.radio.status !== "supported" && S.step > 0) app.append(prereleaseNotice());
	// a choice the radio can't check itself (board.toml [flash] notice), whatever the radio's status
	if (S.radio?.flash?.notice && S.step > 0) app.append(h("div", { class: "notice board-notice", role: "note" }, h("p", {}, h("strong", {}, S.radio.flash.notice))));
	// a hardware variant in development, once the page read it or the user picked it (board.toml [hardware] variants)
	if (S.radio && S.variant && S.step > 0) app.append(...[variantWarning(variantVerdict(S, S.radio.flash.board), S.radio.name)].filter(Boolean));
	// One bar of buttons under every step: back, start over, and the step's own next action, which the view sets (and
	// changes when it redraws) through S.forward. The main action is always there, at the right; a step never puts a
	// second one in its panel. S.forward also takes [alternative, ..., main].
	const info = h("div", { class: "nav-info" }), fwd = h("div", { class: "nav-forward" });
	S.forward = (btn, text = null) => {
		fwd.replaceChildren(...[btn].flat().filter(Boolean));
		info.replaceChildren(...[text].filter(Boolean));
	};
	// the shared steps, then the ones the radio's backend draws; a bundle's own backend restores it
	const step = steps[S.step];
	diag.note(`step ${S.task || "start"}/${step}`);
	// what a step found ("problem" from a verify) speaks for that step only: Back from it, then a report, isn't about it
	const here = `${S.task}/${S.step}`;
	if (S.reportStep !== here) S.reportResult = null;
	S.reportStep = here;
	// a step this browser can't run (no WebUSB or Web Serial): the manual install kit in its place
	const missing = S.radio && !S.sim && missingApi(S.radio, S.task, step, { usb: usbSupported(), serial: serialSupported(), stub: stubRoute() });
	const view = (missing && (() => kitView(missing))) || (step === "restore" && bundleBackend(S.bundle)?.views.restore) || (S.radio && backend().views[step])
		|| { update: updateView, radio: radioView, build: buildView, bundle: bundleView, symptom: symptomView, recover: recoverView, restart: restartView }[step];
	// no page-wide "stay on this page": each progress bar shows it while its transfer runs (dom.js progressBar), so it
	// appears once, and only when a transfer is under way
	app.append(view());
	S.navBack = S.step > 0 && !noBack() ? button("← " + t("flash.back"), () => { S.step--; render(); }) : null;
	app.append(h("div", { class: "nav-bar" },
		h("div", { class: "nav-back" },
			// not out of a step the backend can't leave half way (a second chip's install after the first's)
			S.navBack,
			h("button", { class: "btn btn-quiet", type: "button", onclick: () => startOver() }, t("flash.start_over")),
			// on every step: a page stuck waiting on the radio shows no error, so no error's report button either
			// (#446). The done step has its own; the stylesheet hides this one while the step shows another
			step === "done" ? null : h("span", { class: "nav-report" }, reportButton())),
		info, fwd));
}

// The channels on the first step of an install or an update, when there is more than one: the one in use marked, with
// what it means, the others as links. Not over a developer's version link, whose banner says what gets built
function channelChoice() {
	const list = channelChoices(S.data.site, boardReleases()), now = channelNow(), note = h("p", { class: "small", role: "status" });
	if ((list.length < 2 && !now.ask) || now.channel === "link") return null;
	const on = now.ask ? null : list.find((c) => c.channel === now.channel);
	const items = list.flatMap((c, i) => [i ? " · " : " ", c === on ? h("strong", { "aria-current": "true" }, channelLabel(c))
		: h("a", { href: channelLink(location.href, c.version), onclick: (e) => { e.preventDefault(); useVersion(c.version, note); } }, channelLabel(c))]);
	return h("div", { class: `notice ${on ? "info" : "action"} version-banner`, role: "group", "aria-label": t("flash.channel.title") },
		h("p", {}, t("flash.channel.title"), ...items), h("p", { class: "small" }, t(`flash.channel.${on ? `${on.channel}_text` : `ask_${now.ask}`}`)), note);
}

// A radio still in development (board.toml [status] below supported): on every step after it is picked, the same text
// for every radio under the name of the radio picked
function prereleaseNotice() {
	const repo = S.data.site.repo;
	return h("div", { class: "notice prerelease", role: "note" },
		h("p", {}, h("strong", {}, t("flash.prerelease.title")), " ", t("flash.prerelease.text", { radio: S.radio.name })),
		repo ? h("p", {}, h("a", { href: `${repo}/issues/new/choose`, target: "_blank", rel: "noopener" }, t("flash.prerelease.link"))) : null);
}

function next() {
	S.step++;
	render();
	app.scrollIntoView({ behavior: "smooth", block: "start" });
}

async function letGo() {
	await dropSerial();
	for (const b of allBackends()) await b.release?.();
}

async function reset() {
	await letGo();
	const keep = { data: S.data, sim: S.sim, fakeRadio: S.fakeRadio, fakeC7: S.fakeC7, fakeVersion: S.fakeVersion };
	// exactly a fresh load: fields set along the way (buildOptions, keyFromRadio, ...) go, the rest start over
	for (const k of Object.keys(S)) delete S[k];
	Object.assign(S, initialState(), keep);
	setAdapter(null);	// the next connect names its own
	render();
}

// ---------------------------------------------------------------------------------------------------------------
// start

function startView() {
	// what the browser lacks (both APIs in Safari, WebUSB in Firefox), and the kit that stands in for it
	const usb = S.sim || usbSupported(), serial = S.sim || serialSupported();
	const support = supportNotices({ usb, serial }).map(([key, level]) => notice(t(key), level));
	const choice = (task, icon) => h("button", { class: "choice", type: "button", onclick: () => { S.task = task; S.step = 0; render(); } },
		h("strong", {}, `${icon} ${t(`flash.task.${task}`)}`), h("span", { class: "small muted" }, t(`flash.task.${task}.text`)));
	return h("div", { class: "flasher" },
		...support,
		panel(t("flash.start.title"),
			h("div", { class: "choice-grid" }, choice("update", "⟳"), choice("install", "⤓"), choice("backup", "⎘"), choice("restore", "↺"), choice("restart", "⏻"),
				choice("help", "?"))),
		h("details", { class: "small" }, h("summary", {}, t("flash.start.privacy_title")), h("p", {}, t("flash.start.privacy"))),
		h("p", { class: "small muted" }, S.sim ? h("a", { href: "#", onclick: (e) => { e.preventDefault(); location.hash = ""; location.reload(); } }, t("flash.sim.leave"))
			: simLinks()));
}

// The practice links: the first radio, and the first one flashed through the C7 stub on stock firmware and on RadioFoundry
function simLinks() {
	const link = (hash, text) => h("a", { href: hash, onclick: () => setTimeout(() => location.reload(), 0) }, text);
	const c7 = S.data.radios.find((r) => r.flash.backend === "c7000-stub");
	// a radio the page can take over from another open firmware (openfw.js)
	const open = S.data.radios.find((r) => openfw.supported(S.data.fb.boards[r.flash.board]));
	return [link("#sim", t("flash.sim.try")), ...(open ? [" · ", link(`#sim=${open.id}-openfw`, t("flash.sim.try_openfw"))] : []),
		...(c7 ? [" · ", link(`#sim=${c7.id}-stock`, t("flash.sim.try_c7000", { name: c7.model })),
			" · ", link(`#sim=${c7.id}`, t("flash.sim.try_c7000_rfoundry"))] : [])];
}

// ---------------------------------------------------------------------------------------------------------------
// update: a radio that runs RadioFoundry, reached once, its build kept

// What the update installs
const updateVersion = () => channelLabel(channelNow());

// The update through a loader left running, which can't say the build on the radio: the build step, from the closest
// variant (as an old firmware's)
function leftBuild(r) {
	S.current = { probe: S.now.probe, kind: "unknown", guess: "full", old: [], left: true };
	S.decided = {};
	S.editBuild = true;
	S.planned = null;
	S.unknownKey = selectionKey(S.selection);
	diag.note("update: loader left running", { board: r.id, committed: S.now.left.committed, codec: S.now.probe.codec });
}

// RadioFoundry's USB port or a programming cable, for a step that doesn't know the radio yet (Detect Radio, Update)
async function openAnyRadioPort() {
	await c7ui.dropC7();	// Back from a connect step: the cable it had open
	practiceStop();
	if (!serialSupported()) throw keyedError("flash.err.no_serial");
	if (await networkModeSeen() && !(await leaveNetworkMode())) throw new NetworkModeError();
	// a port granted before where RadioFoundry answers needs no chooser
	const known = await knownRadioPort([RFOUNDRY_USB, ...CABLES]);
	return known?.stream || SerialStream.open(await choosePort({ filters: [RFOUNDRY_USB, ...CABLES] }));
}

// One port chooser for every radio: RadioFoundry's USB port or a programming cable. Whatever answers names the radio, and
// the radio's backend takes the connection from there (c7000ui.js adoptCable: no second chooser)
async function connectForUpdate(status) {
	let stream = null, link;
	if (S.fakeRadio) link = await connectSerial();
	else if (S.fakeC7) link = new Link(stream = S.fakeC7.stream, { timeout: 1200 });
	else if (S.fakeVersion) link = new Link(stream = S.fakeVersion.stream(), { timeout: 1200 });
	else link = new Link(stream = await openAnyRadioPort(), { timeout: 1200 });
	status.replaceChildren(h("p", { class: "muted" }, t("flash.now.connecting")));
	let p, found, left = null, cableLeft = null;
	try {
		p = await probe(link);
		// RadioFoundry silent: a loader an earlier visit left running answers instead (after a reload or in a new tab), and
		// its record names the radio
		if (!p && !S.fakeC7) left = await leftLoader(link, null);
		if (!p && !left && stream && !S.fakeVersion) cableLeft = await c7ui.leftRunning(stream, S.data.radios, fb().c7000.boards);
		if (!p && !left && !cableLeft) throw await noAnswer(link);
		if (cableLeft && !cableLeft.card) throw new Error(t("flash.c7.left_unknown"));
		found = cableLeft || (left ? await leftCard(left) : null) || cardForName(S.data.radios, S.data.fb, p.board);
		if (!found) throw new Error(t("flash.err.unknown_board", { board: p.board }));
	} catch (e) {
		// the port isn't S.link's or the cable session's yet, so dropSerial and dropC7 can't close it: the next Connect
		// would find it open
		if (stream && !S.fakeC7) try { await stream.close(); } catch { /* gone */ }
		throw e;
	}
	// from here on the record of the board the radio runs: a variant's (its id for the releases and the build record)
	const r = selectReported(found);
	if (cableLeft) {
		S.now = { kind: "rfoundry", probe: { board: S.board.debuglink_names[0], codec: null }, stubOffer: null,
			left: { ...(await c7ui.adoptLeft(stream, stream.port?.getInfo?.() || {})), restart: c7ui.restartLeft } };
		return leftBuild(r);
	}
	if (left) {
		if (stream) {
			S.link = new Link(stream);
			useAdapter(adapter.fromSerialInfo(stream.port?.getInfo?.()));
		}
		S.now = await leftLoaderNow(left);
		await codecFromRadio(left, S.now.probe, status);
		return leftBuild(r);
	}
	optionsFromProbe(p);
	if (c7ui.isC7000(r, fb())) {
		c7ui.adoptCable(stream, stream?.port?.getInfo?.() || {}, p);
		S.now = { kind: "rfoundry", probe: p, stubOffer: null };
	} else {
		if (stream) {
			S.link = new Link(stream);
			useAdapter(adapter.fromSerialInfo(stream.port?.getInfo?.()));
		}
		S.now = await rfoundryNow(S.link, p);
		await keyFromRadio(S.link);
		await codecFromRadio(S.link, p, status);
	}
	const record = await buildRecord(p, r);
	S.current = currentBuild(p, r, S.data.releases.filter((x) => x.board === r.id), S.data.reported, record, S.data.features);
	S.decided = {};
	S.allNames = false;
	const plan = planUpdate(S.current, S.selection, S.decided);
	// a build the radio doesn't say: the build step, starting from the closest variant
	S.editBuild = S.current.kind === "unknown";
	S.planned = null;
	S.unknownKey = S.editBuild ? selectionKey(S.selection) : null;
	S.editFrom = null;
	S.showFeatures = true;
	diag.note("update: radio", { board: p.board, git: p.git, git_time: p.version?.git_time ?? null, said: p.version?.preset ?? null,
		start: p.version?.start ?? null, record: record ? (record.from_update ? "update" : "yes") : "no", build: S.current.kind,
		preset: S.current.preset || S.current.guess || null,
		// what the update changes, most of it not said on the page
		added: plan.added.join(","), needed: plan.needed.join(","), dropped: plan.dropped.map((d) => d.name).join(","),
		unsure: plan.unsure.join(","),
		optional: plan.optional.flatMap((o) => [o.name, ...o.parts]).join(",") });
}

// A feature's name inside a sentence: its own string (flash.feature_name.<SWITCH>), a language pack's language, else
// its title without the detail in parentheses
const featureName = (n) => tOr(`flash.feature_name.${n}`, packCode(n) ? languageName(packCode(n))
	: String(S.selection.byName[n]?.title || n).replace(/\s*\([^()]*\)/g, ""));
const NAMES_MAX = 3;
// Features listed in a sentence, as nodes: all of them, or the first few and a "{n} more" link that shows the rest
function nameList(names, redraw) {
	const all = names.map(featureName);
	const cut = !S.allNames && all.length > NAMES_MAX + 1;
	const list = cut ? [...all.slice(0, NAMES_MAX), "\0"] : all;
	return new Intl.ListFormat(LANG, { type: "conjunction" }).format(list).split("\0").flatMap((text, i) => (i
		? [textLink(t("flash.update.more", { n: all.length - NAMES_MAX }), () => { S.allNames = true; redraw(); }), text] : [text]));
}
const textLink = (text, onclick) => h("a", { href: "#", role: "button", onclick: (e) => { e.preventDefault(); onclick(); } }, text);

// The build service's record of the build on the radio (GET builds/match: its exact switches, and whether an Update
// asked for it), a preset's too: off= can't tell a switch the build has from one newer than it. null without one,
// or when the service doesn't answer in time: the update then goes by off= alone
async function buildRecord(p, r) {
	const v = p.version || {};
	if (S.sim || !v.preset || v.off === undefined || !p.git) return null;
	const q = new URLSearchParams({ board: r.id, git: p.git, off: v.off,
		options: Object.entries(S.buildOptions || {}).map(([k, x]) => `${k}=${x}`).sort().join(",") });
	try {
		const res = await fetch(new URL(`builds/match?${q}`, API), { signal: AbortSignal.timeout(5000) });
		if (!res.ok) return null;
		const j = await res.json();
		return Array.isArray(j.features) ? j : null;
	} catch {
		return null;
	}
}

// The update goes back to the radio's own build: what Edit Build changed is forgotten, with a build made of it (the
// languages that one left out are not left out of the radio's own)
function dropEdits() {
	if (S.build?.selection !== S.planned.key) S.build = null;
	if (S.firmware?.selection && S.firmware.selection !== S.planned.key) S.firmware = null;
	Object.assign(S, { editBuild: false, editSeen: false, editFrom: null, startLang: null, langAdded: null, customPicked: false,
		buildOptions: S.planned.options });
}

function updateView() {
	// back from Edit Build without a change: the radio's own build, as before. Edit Build turned on the features the
	// preset no longer includes (S.editFrom), so that selection is no change either
	if (S.editBuild && S.editSeen && [S.planned?.key, S.editFrom?.key].includes(selectionKey(S.selection))) {
		dropEdits();
		render.stepper();
	}
	const out = h("div", { class: "flasher" });
	const status = h("div");
	const draw = () => {
		if (!S.now?.probe) {
			S.forward(button(t("flash.update.connect"), async () => {
				try {
					await connectForUpdate(status);
					status.replaceChildren();
					render();
				} catch (e) {
					await dropSerial();
					await c7ui.dropC7();
					// the chooser closed without a pick: no error, only the way on for a radio it couldn't list
					if (e?.name === "NotFoundError") return status.replaceChildren(serialHelp());
					status.replaceChildren(connectError(e), connectHelp(e, "flash.update.not_rfoundry"));
				}
			}, { primary: true }));
			out.replaceChildren(panel(t("flash.update.title"), h("p", {}, t("flash.update.lead")),
				h("ol", { class: "steps" }, h("li", {}, t("flash.update.step_on")), h("li", {}, t("flash.update.step_cable")),
					h("li", {}, t("flash.update.step_choose"))),
				h("p", { class: "small muted" }, t("flash.update.first_install"), " ",
					h("a", { href: "#", onclick: (e) => { e.preventDefault(); S.task = "install"; S.step = 0; render(); } }, t("flash.update.to_install"))),
				status));
			return;
		}
		const p = S.now.probe, cur = S.current;
		// the radio's own build, unless the build step has the selection (edits kept when the user comes back)
		const plan = S.editBuild ? { preset: S.selection.matches(startCode), optional: [], dropped: [], unsure: [], startAsk: [], ready: true }
			: planUpdate(cur, S.selection, S.decided);
		// planUpdate sets the selection from the radio's build: what a too-big build left out stays out
		if (!S.editBuild) for (const n of S.firmware?.dropped || S.build?.dropped || []) S.selection.set(n, false);
		// an image built for another selection no longer applies
		if (S.firmware?.selection && S.firmware.selection !== selectionKey(S.selection)) S.firmware = null;
		const vtitle = (id) => (t(`variant.${id}.title`) !== `variant.${id}.title` ? t(`variant.${id}.title`) : S.data.variants.find((v) => v.id === id)?.title || id);
		// a preset in another language, or with one added: "Full (Italian)"
		const presetText = (id) => {
			const start = startLanguage(S.data.features, S.selection);
			const codes = [...new Set([...(start === "en" ? [] : [start]), ...addedPacks(S.selection, id).map(packCode)])];
			return !codes.length ? vtitle(id) : t("flash.update.with_lang", { build: vtitle(id),
				language: new Intl.ListFormat(LANG, { type: "conjunction" }).format(codes.map(languageName)) });
		};
		const buildText = cur.kind === "unknown" && S.unknownKey === selectionKey(S.selection) ? t("flash.update.build_unknown") : plan.preset ? presetText(plan.preset) : t("flash.build.custom");
		// to the build step, starting from what the radio has: its own build, with the features its variant no longer
		// includes. A backup asked for first and not made yet stays on this page: Next waits for it as usual
		// over: the build that turned out too big, for the build step to say so. The user chooses what to turn off there
		const toEdit = (over = null) => {
			if (channelNow().ask) return;	// the version first
			if (S.editBuild) return S.updateBackup && backupPanel ? render() : next();	// the changes so far stay
			S.planned = { key: selectionKey(S.selection), options: { ...S.buildOptions } };
			S.editBuild = true;
			S.editSeen = false;
			const back = over ? [] : plan.optional.flatMap((o) => [o.name, ...o.parts]);
			for (const n of back) S.selection.set(n, true);
			S.customPicked = false;
			S.editFrom = { key: selectionKey(S.selection), names: over ? [] : plan.optional.map((o) => o.name) };
			S.showFeatures = !back.length;
			if (over) S.build = { ...over, selection: selectionKey(S.selection) };
			if (S.updateBackup && backupPanel) render();
			else next();
		};
		const undo = !S.editBuild || !S.planned || S.planned.key === selectionKey(S.selection) ? null : button(t("flash.update.undo_changes"), () => {
			dropEdits();
			render();	// the radio's own build again (planUpdate in the redraw)
		}, { quiet: true });
		const edit = plan.optional.length || plan.unsure.length ? null : button(t("flash.update.edit_build"), () => toEdit(), { quiet: true, disabled: !!channelNow().ask });
		// features the variant no longer includes: one line, with Edit Build in it in place of the button
		const line = (key, names, fmt = {}, nodes = {}) => {
			const list = nameList(names, draw);
			if (names.length === 1 && key !== "flash.update.unsure") list[0] = list[0].charAt(0).toLocaleUpperCase(LANG) + list[0].slice(1);
			return h("p", { class: "small muted update-line" }, tNodes(key, { names: list, ...nodes }, { ...fmt, n: names.length }));
		};
		const optional = !plan.optional.length ? null : line("flash.update.optional", plan.optional.map((o) => o.name),
			{ variant: vtitle(plan.preset) }, { edit: textLink(t("flash.update.edit_build"), () => toEdit()) });
		// features the radio's build had on that this release can't build on it: nothing to choose, so only said
		const dropped = !plan.dropped.length ? null : line("flash.update.dropped", plan.dropped.map((d) => d.name), { radio: S.radio.name });
		// features the radio's build may have had, which nothing the page can read says
		const unsure = !plan.unsure.length ? null : line("flash.update.unsure", plan.unsure, {}, { edit: textLink(t("flash.update.edit_build"), () => toEdit()) });
		// a start language an earlier update may have set by mistake: the user keeps it or goes back to English
		const askLang = plan.startAsk.map((n) => languageName(startCode(n))).join(", ");
		const startAsk = !plan.startAsk.length ? null : h("div", { class: `notice ${START_KEEP in S.decided ? "info" : "action"} update-note` },
			h("p", {}, h("b", {}, t("flash.update.start_title")), " ", t("flash.update.start_text", { language: askLang })),
			h("div", { class: "update-new" }, h("span", { class: "update-pick" }, ...[false, true].map((keep) => h("label", {},
				h("input", { type: "radio", name: "start-lang", checked: S.decided[START_KEEP] === keep,
					onchange: () => { S.decided[START_KEEP] = keep; draw(); } }),
				" ", keep ? t("flash.update.start_keep", { language: askLang }) : t("flash.update.start_english"))))));
		const building = S.build && S.build.selection === selectionKey(S.selection);
		// the languages a preset left out to fit: read before the write
		const gone = S.editBuild || !plan.preset || !S.firmware?.dropped?.length ? null : h("div", { class: "notice info", role: "status" },
			h("p", {}, tNodes("flash.update.room", { names: nameList(S.firmware.dropped, draw),
				edit: textLink(t("flash.update.edit_build"), () => toEdit()) }, { build: presetText(plan.preset) })));
		const image = gone || (S.firmware ? imageReady()
			: building && S.build.error ? buildErrorNotice(S.build.error)
			: building ? h("p", { class: "muted", role: "status" }, spinner(), S.build.text) : null);
		const backup = h("label", { class: "toggle" },
			h("input", { type: "checkbox", checked: !!S.updateBackup, onchange: (e) => { S.updateBackup = e.target.checked; S.c7want = null; draw(); } }),
			h("span", {}, h("b", {}, t("flash.update.backup")), h("span", { class: "why" }, t("flash.update.backup_text"))), h("span"));
		// the STM32 radios' backup is the one before an install; the HR_C7000 radios' comes in their check step
		// a loader left running: RadioFoundry isn't there to back up
		const backupPanel = S.updateBackup && !S.now.left && !c7ui.isC7000(S.radio, fb()) && !S.backupDone ? backupNow({ when: "before", onDone: draw }) : null;
		out.replaceChildren(panel(t("flash.update.title"),
			h("dl", { class: "kv-list" },
				h("dt", {}, t("flash.update.radio")), h("dd", {}, S.radio.name),
				h("dt", {}, t("flash.update.version")), h("dd", {}, channelNow().ask ? (S.now.left ? "?" : firmwareName(p.version)) : S.now.left ? updateVersion() : t("flash.update.from_to", { from: firmwareName(p.version), to: updateVersion() })),
				h("dt", {}, t("flash.update.build")), h("dd", {}, buildText, " ", cur.kind === "unknown" ? null : [edit, undo && " ", undo], optional, unsure, dropped)),
			S.now.left ? leftNotice(status, () => {	// connected again it says its build: the question goes
				Object.assign(S, { now: null, current: null, pick: null });
				document.querySelector(".version-banner")?.remove();
				draw();
			})
				: cur.kind === "unknown" ? notice(t(p.version?.preset === "custom" ? "flash.update.unknown_custom" : "flash.update.unknown_text", { variant: vtitle(cur.guess) }), "info") : null,
			S.editBuild ? null : startAsk, S.now.left ? null : backup, backupPanel, image, status));
		const busy = building && !S.build.error;
		const go = async () => {
			if (S.editBuild) return next();
			if (!S.firmware && S.sim) await ensureFirmware();
			if (!S.firmware && !S.sim) {
				const result = await requestBuild(draw, S.build?.error ? S.build.dropped : []);
				if (result === "too_big") return toEdit(S.build);
				// stays on the step until its notice was read (leftOutNotice, droppedNotice)
				if (result !== "built" || mustRead(S.firmware)) return;
			}
			if (S.firmware) next();
		};
		const ask = !!channelNow().ask;
		S.forward(button(busy ? [spinner(), t("flash.nav.building")] : t(ask ? "flash.channel.pick_first" : S.now.left ? "flash.c7.connect.continue" : S.editBuild ? "flash.update.to_build" : "flash.update.go"), go,
			{ primary: true, disabled: busy || ask || (!S.editBuild && !plan.ready) || (S.updateBackup && !!backupPanel) }),
			S.editBuild || plan.ready ? null : t("flash.update.start_first"));
	};
	draw();
	return out;
}

// ---------------------------------------------------------------------------------------------------------------
// install and backup: the radio

function radioView() {
	// the task a radio's backend answers for here: backup, or the install every other task's radio step stands for
	const cardTask = S.task === "backup" ? "backup" : "install";
	// a card for the radio, then one for each other body it ships in (its looks), as on the home page: the card picked
	// is the model the install stamps (stampedImage)
	const card = (r, look) => {
		const ok = available(r, cardTask);
		const moved = new Set((r.looks || []).flatMap((lk) => [lk.name, ...(lk.also || [])]));
		const also = look ? (look.also || []) : r.also.filter((n) => !moved.has(n));
		return h("button", { class: "choice", type: "button", "aria-pressed": String((S.card || S.radio)?.id === r.id && S.look === (look?.id ?? null)), disabled: !ok,
			onclick: () => { selectRadio(r, look?.id ?? null); next(); } },
		h("img", { src: ROOT + (look ? look.image : r.image), alt: "" }), h("strong", {}, look ? look.name : r.name),
		h("span", { class: "small muted" }, also.join(", ")),
		h("span", { class: "small" }, ok ? t(`status.${r.status}`) : t("flash.radio.not_yet")),
		...variantLines(r));
	};
	const list = h("div", { class: "choice-grid" }, S.data.radios.flatMap((r) => [card(r, null), ...(r.looks || []).map((lk) => card(r, lk))]));
	const detect = button(t("flash.radio.detect"), async () => {
		status.replaceChildren(h("p", { class: "muted" }, t("flash.now.connecting")));
		try {
			if (S.link?.s.lost) await dropSerial();
			if (!S.link && !S.fakeRadio) {
				S.link = new Link(await openAnyRadioPort());
				useAdapter(adapter.fromSerialInfo(S.link.s.port?.getInfo?.()));
			}
			const link = await connectSerial(), usb = link.s.port?.getInfo?.() || {};
			const p = await probe(link);
			// RadioFoundry silent: a loader a stopped install left running answers instead, as on the update's connect step.
			// Only the install goes on through it; the other tasks need RadioFoundry's debug link
			const left = p || S.task !== "install" ? null : await leftLoader(link, null);
			if (left) {
				selectReported(await leftCard(left));
				S.now = await leftLoaderNow(left);
				await codecFromRadio(left, S.now.probe, status);
				return next();
			}
			// the same on a programming cable. Every task's connect step goes on from there, on the cable already open
			const cableLeft = p || S.fakeRadio ? null : await c7ui.leftRunning(link.s, S.data.radios, fb().c7000.boards);
			if (cableLeft) {
				if (!cableLeft.card) throw new Error(t("flash.c7.left_unknown"));
				if (!available(cableLeft.card, cardTask)) throw new Error(t("flash.err.unsupported_radio", { radio: cableLeft.card.name }));
				selectReported(cableLeft);
				c7ui.adoptCable(link.s, usb, null);
				S.link = null;
				return next();
			}
			if (!p) throw await noAnswer(link);
			const found = cardForName(S.data.radios, S.data.fb, p.board);
			if (!found) throw new Error(t("flash.err.unknown_board", { board: p.board }));
			// a radio the page has no route for (its card isn't offered either): said here, not met as a step without a view
			if (!available(found.card, cardTask)) throw new Error(t("flash.err.unsupported_radio", { radio: found.card.name }));
			selectReported(found);
			optionsFromProbe(p);
			S.now = await rfoundryNow(link, p);
			await keyFromRadio(link);
			await codecFromRadio(link, p, status);
			if (c7ui.isC7000(S.radio, fb()) && !S.fakeRadio) {	// the connect step goes on with the cable this one opened
				c7ui.adoptCable(link.s, usb, p);
				S.link = null;
			}
			next();
		} catch (e) {
			await dropSerial();
			status.replaceChildren(connectError(e), connectHelp(e, "flash.radio.openfw_next"));
		}
	}, { quiet: true });
	const status = h("div");
	S.forward(null);	// picking a radio is the step's action
	return panel(t("flash.radio.title"), list,
		S.task === "help" ? null : h("p", { class: "small muted detect" }, t("flash.radio.detect_hint"), " ", detect), status);
}

// A radio's second chip (radios.json flash.second, a board that is part_of this one): its own image, board and flash
// entry, reached through RadioFoundry on the first chip (c7000ui.js), so it is installed as a radio of its own with the first
// one's other data
function secondRadio(r) {
	const s = r?.flash.second;
	return s ? { ...r, id: s.board, name: t("flash.second.name", { name: r.name }), second_of: r.id,
		flash: { ...s, via: r.flash.board } } : null;
}

// The radio's second chip takes the radio's place on the page for its part of the install (c7000ui.js: the same step,
// right after the first chip's part): its board and its image, with the radio's cable, task and step. The image came
// with the radio's (S.firmware.second). false: there is none to install
function toSecond() {
	const r = secondRadio(S.radio);
	const fw = S.firmware?.second;
	if (!r || !fw) return false;
	S.first = { radio: S.radio, firmware: S.firmware };
	S.radio = r;
	S.board = fb().boards[r.flash.board];
	S.firmware = fw;
	S.variant = null;	// the main chip's hardware variant says nothing about this one
	S.stockRead = null;
	return true;
}

// A radio card's hardware variants (board.toml [hardware] variants): which codes are supported, which in development,
// which not yet; nothing for a radio that lists none
function variantLines(r) {
	const g = variantGroups(r);
	const line = (key, vs) => (vs.length ? h("span", { class: "small muted" }, t(key, { codes: vs.map((v) => v.code).join(", ") })) : null);
	return [line("flash.radio.variants_supported", g.supported), line("flash.radio.variants_dev", g.dev), line("flash.radio.variants_none", g.none)].filter(Boolean);
}

function selectRadio(r, look = null) {
	S.look = look;
	// an earlier installation of two chips (left through Troubleshooting) ends here; its session is the second chip's
	const second = !!S.first;
	S.chain = S.first = null;
	// S.radio is a variant board's record once its variant is known: the card says whether this is another radio
	if (S.radio && (second || (S.card || S.radio).id !== r.id)) {
		backend().release?.();	// takes the session with it: a new one can start before the old cable is closed
		S.c7 = S.c7want = null;
		S.secondOurs = false;
		// another radio's backup is not this one's: its install backs up again and brings back no channels of the other
		S.backupDone = false;
		S.backupParts = [];
	}
	S.card = r;
	S.radio = asPicked(r);
	S.board = fb().boards[r.flash.board];
	S.selection = new Selection(r, S.data.features, S.data.variants);
	S.selection.useVariant("full");
	S.langAdded = null;
	S.firmware = null;
	S.buildOptions = {};
	S.variant = null;	// the hardware variant is read from the radio again
	S.stockRead = null;
	// a variant picked for this card stays picked, and the page works with its board again (Back to the radio list and
	// the same card); one picked for another card goes
	if (r.variants?.some((v) => v.code === S.atChosen)) useVariantBoard(S.atChosen);
	else S.atChosen = null;
}

// The radio's record under the name of the card picked: a look card (another maker's name for the same radio) gives its
// name to every text that names the radio, S.card keeps the radio's own
function asPicked(rec) {
	const look = S.look && (S.card || rec).looks?.find((lk) => lk.id === S.look);
	return look ? { ...rec, name: look.name } : rec;
}

// The card a running radio reported (variant.js cardForName: {card, board}), selected, and the page on the board it
// runs: the variant that runs that board becomes the pick (S.atChosen), and a variant's board (no card of its own) is
// the record from here on (useVariantBoard). Returns S.radio
function selectReported({ card, board }) {
	const code = variantForBoard(card, board, S.atChosen);
	if (code) S.atChosen = code;
	selectRadio(card);	// which applies the pick
	return S.radio;
}

// One radio's card can cover boards that are the images of its other hardware variants (board.toml variant_of). Once the variant is known the page works with that board: the card's record with what
// differs per board (its id, flash entry, switches) from the board's, the build and the selection made again for it.
// Pick or detect the card's own variant and it is the card again
// Returns whether the board changed: the step is then drawn again whole (its selection and gate were made for the old one)
function useVariantBoard(code) {
	const rec = recordFor(S.card || S.radio, code);
	if (!rec || rec.flash.board === S.radio.flash.board) return false;
	S.radio = asPicked(rec);
	S.board = fb().boards[rec.flash.board];
	S.selection = new Selection(rec, S.data.features, S.data.variants);
	S.selection.useVariant("full");
	S.langAdded = null;
	S.firmware = null;
	S.buildOptions = {};
	return true;
}

// ---------------------------------------------------------------------------------------------------------------
// install: the build (variant, a la carte)

function buildView() {
	const sel = S.selection;
	const wrap = h("div", { class: "flasher" });
	const vtitle = (v) => (t(`variant.${v.id}.title`) !== `variant.${v.id}.title` ? t(`variant.${v.id}.title`) : v.title);
	const gtitle = (g) => (t(`group.${slug(g)}`) !== `group.${slug(g)}` ? t(`group.${slug(g)}`) : g);
	const supportedCount = S.data.features.filter((f) => sel.supported(f.name) && !startCode(f.name)).length;
	// The build type follows the checkboxes: a selection equal to a prebuilt variant is that variant, anything else is
	// custom. The Custom card can also be picked by hand before any change (it opens the groups).
	// Edit Build of an update: the presets, and the features once Custom is picked
	const edit = S.task === "update";
	if (edit) S.editSeen = true;
	const change = (name, value) => {
		sel.set(name, value);
		if (!value && name === S.langAdded) S.langAdded = null;
		if (!value && packCode(name) && packCode(name) === S.startLang) S.startLang = "en";	// its language left out by hand
		S.customPicked = false;
		draw();
	};
	const gate = backend().buildGate?.(() => draw()) || null;
	// Continue gets the image first: built on request, then on to the next step
	const go = async () => {
		if (gate?.refused() || gate?.need()) return;
		if (!S.firmware && versionLink() && validRef(VERSION_REF)) {
			const yes = await confirmVersion();
			if (!yes) return;
			if (yes === "release") dropVersion(false);	// and go on with the release
		}
		if (!S.firmware && S.sim) await ensureFirmware();
		if (!S.firmware && !S.sim) {
			if (await requestBuild(draw) !== "built" || mustRead(S.firmware)) return;	// stays on the step until its notice was read (leftOutNotice, droppedNotice)
		}
		if (S.firmware || S.sim) next();
	};
	const forward = S.forward;
	// the browser asks for a language the radio has a pack for and the build leaves it out: offer it (langsuggest.js), but not
	// for a build already too big
	const packNotice = () => {
		const pack = !S.build?.error?.fit && suggestPack(S.data.features, globalThis.navigator?.languages, sel, S.packsDismissed);
		if (!pack) return null;
		const title = sel.byName[pack.name]?.title || pack.name;
		return h("div", { class: "notice pack-suggest", role: "status" },
			h("p", {}, t("flash.build.pack_text", { language: languageName(pack.code), feature: title })),
			h("div", { class: "actions" },
				button(t("flash.build.pack_on", { language: languageName(pack.code) }), () => change(pack.name, true), { primary: true }),
				button(t("flash.build.pack_no"), () => { S.packsDismissed.add(pack.code); draw(); }, { quiet: true })));
	};
	// the language the radio starts in (LANG_DEFAULT_<CODE>): a choice of its own, not a feature in the groups. Picked,
	// or on an installation the page's language when its pack is on; an update keeps the radio's
	const startChoice = () => {
		const langs = startLanguages(S.data.features, sel);
		if (langs.length < 2) return null;
		const cur = startLanguage(S.data.features, sel);
		return h("div", { class: "start-lang" },
			h("label", {}, h("b", {}, t("flash.build.start_lang")), " ",
				h("select", { onchange: (e) => pickStart(e.target.value) },
					langs.map((l) => h("option", { value: l.code, selected: l.code === cur },
						l.included ? languageName(l.code) : t("flash.build.start_lang_adds", { language: languageName(l.code) }))))),
			h("p", { class: "small muted" }, t("flash.build.start_lang_help")));
	};
	// a Radio language picked by hand is built in: its pack goes in with it, and out again when the pick changes
	const pickStart = (code) => {
		if (S.langAdded && S.langAdded !== `LANG_${code.toUpperCase()}`) sel.set(S.langAdded, false);
		S.langAdded = null;
		S.startLang = code;
		S.customPicked = false;
		draw();
	};
	const draw = () => {
		const want = S.startLang ?? (S.task === "install" ? LANG : null);
		if (want) {
			const before = new Set(sel.on);
			setStartLanguage(S.data.features, sel, want, { include: S.startLang != null });
			S.langAdded = [...sel.on].find((n) => packCode(n) && !before.has(n)) || S.langAdded;
		}
		// the variant cards and the summary don't count the start language: Full in Spanish is still Full
		const match = S.customPicked ? null : sel.matches(startCode);
		// an image built for another selection no longer applies
		if (S.firmware?.selection && S.firmware.selection !== selectionKey(sel)) S.firmware = null;
		const card = (checked, onclick, ...body) => h("button", { class: "choice", type: "button", role: "radio",
			"aria-checked": String(checked), onclick }, ...body);
		const options = buildOptions().map((o) => h("div", {},
			h("h3", {}, o.title), o.help ? h("p", { class: "small muted" }, o.help) : null,
			h("div", { class: "choice-grid", role: "radiogroup" }, o.values.map((v) =>
				card(S.buildOptions?.[o.name] === v.id, () => { S.buildOptions = { ...S.buildOptions, [o.name]: v.id }; draw(); },
					h("strong", {}, v.title), v.text ? h("span", { class: "small muted" }, v.text) : null)))));
		const cards = S.data.variants.map((v) => card(match === v.id, () => { sel.useVariant(v.id); S.langAdded = null; S.customPicked = false; draw(); },
			h("strong", {}, vtitle(v)),
			h("span", { class: "small" }, v.summary),
			edit ? null : h("span", { class: "small muted" }, t("flash.build.count", { n: S.radio.config[v.id].length, total: supportedCount }))));
		// the update's own build, before any change: Custom says what it is
		const own = edit && !match && S.editFrom?.key === selectionKey(sel) ? S.editFrom.names : null;
		cards.push(card(!match, () => {
			S.customPicked = true;
			S.showFeatures = true;
			if (!edit) for (const g of S.data.groups) S.openGroups.add(g);
			draw();
		},
		h("strong", {}, t("flash.build.custom")),
		h("span", { class: "small" }, !own ? t("flash.build.custom_card_text") : own.length && own.length <= NAMES_MAX
			? t("flash.build.custom_own_with", { names: new Intl.ListFormat(LANG, { type: "conjunction" }).format(own.map(featureName)) })
			: t("flash.build.custom_own")),
		edit ? null : h("span", { class: "small muted" }, t("flash.build.count", { n: [...sel.on].filter((n) => !startCode(n)).length, total: supportedCount }))));
		// every feature this radio supports, one collapsible group per feature-matrix group, each with its count
		const groups = S.data.groups.map((g) => {
			// what this radio can't run is listed too, grayed out, so nobody wonders where it went
			const all = S.data.features.filter((f) => f.group === g && f.name !== "BENCH_DIAG" && !startCode(f.name));
			const items = all.filter((f) => sel.supported(f.name));
			if (!all.length) return null;
			const on = items.filter((f) => sel.on.has(f.name)).length;
			const base = S.radio.config[sel.base];
			const changed = items.filter((f) => base.includes(f.name) !== sel.on.has(f.name)).length;
			const details = h("details", { class: "feature-group", open: S.openGroups.has(g),
				ontoggle: (e) => { if (e.target.open) S.openGroups.add(g); else S.openGroups.delete(g); } },
			h("summary", {}, h("span", { class: "group-name" }, gtitle(g)),
				h("span", { class: "group-count" }, t("flash.build.group_count", { on, total: items.length }),
					changed ? h("span", { class: "muted" }, " · ", t("flash.build.group_changed", { n: changed })) : null)),
			nest(all).map(({ f, depth }) => {
				const na = !sel.supported(f.name);
				const isOn = sel.on.has(f.name);
				const off = S.data.variants.find((v) => v.id === sel.base)?.off.find((o) => o.name === f.name);
				// a needed feature outside this group that is off: turning this on turns it on too
				const away = (f.needs?.all || []).filter((n) => !items.some((i) => i.name === n) && sel.supported(n) && !sel.on.has(n));
				// one line per feature; the help (written for developers) is the tooltip, the board's or the build's reason
				// for leaving a feature out and a needed feature that's off show inline
				const note = na ? [naNote(f.name)] : [sel.defaultOffWhy(f.name), off && !isOn ? off.why : null,
					away.length ? t("flash.build.needs", { names: away.map((n) => sel.byName[n]?.title || n).join(", ") }) : null].filter(Boolean);
				const tipId = `tip-${f.name}`;
				const tipOpen = S.openTip === f.name;
				return h("div", { class: `toggle${na ? " unsupported" : base.includes(f.name) !== isOn ? " changed" : ""}`, style: `--depth: ${depth}` },
					h("input", { type: "checkbox", id: `f-${f.name}`, checked: isOn && !na, disabled: na || sel.required(f.name),
						onchange: (e) => change(f.name, e.target.checked) }),
					h("div", { class: "feature" },
						h("label", { for: `f-${f.name}` }, f.title),
						h("button", { class: "info", type: "button", "aria-expanded": String(tipOpen), "aria-controls": tipId,
							"aria-label": t("flash.build.info", { name: f.title }),
							onclick: (e) => { e.stopPropagation(); S.openTip = tipOpen ? null : f.name; draw(); focusInfo(f.name); } }, "i"),
						note.length ? h("span", { class: "why" }, note.join(" ")) : null,
						tipOpen ? featureTip(f, tipId) : null),
					h("code", { class: "small" }, f.name));
			}));
			return details;
		});
		const building = S.build && S.build.selection === selectionKey(sel);
		const d = sel.diff(match || sel.base);
		d.added = d.added.filter((n) => !startCode(n));
		const baseTitle = vtitle(S.data.variants.find((v) => v.id === sel.base));
		const summary = h("div", {}, match ? h("b", {}, t("flash.build.prebuilt", { variant: vtitle(S.data.variants.find((v) => v.id === match)) }))
			: h("span", {}, h("b", {}, t("flash.build.custom")), " ",
				d.added.length || d.removed.length
					? t("flash.build.custom_diff", { added: d.added.length, removed: d.removed.length, variant: baseTitle })
					: t("flash.build.custom_start")));
		const busy = building && !S.build.error;
		const missing = buildOptions().find((o) => !S.buildOptions?.[o.name]) || (gate?.need() ? { title: gate.need() } : null);
		forward(button(busy ? [spinner(), t("flash.nav.building")] : t(missing ? "flash.nav.choose" : S.firmware || S.sim ? `flash.nav.to_${stepsFor()[S.step + 1]}`
			: versionLink() ? "flash.nav.build_version" : "flash.nav.build", { what: missing?.title.toLowerCase(), ref: VERSION_REF && versionShort() }), go, { primary: true, disabled: busy || !!missing || !!gate?.refused() }), summary);
		// every image, prebuilt choice or not, comes from the build service (or is the user's own)
		// the image's state, then building it yourself: one line and a fold under the features, not a card of its own
		// Edit Build says first how much is over: the feature list below is long
		const over = edit && building && S.build.error?.fit ? notice(t("flash.update.over", { kb: S.build.error.fit.kb }), "bad") : null;
		const overLangs = over && droppedNotice(S.build);
		const image = h("div", { class: "build-image" },
			S.firmware ? imageReady()
				: over ? null : building && S.build.error ? buildErrorNotice(S.build.error)
				: building ? h("p", { class: "muted", role: "status" }, spinner(), S.build.text)
				: h("p", { class: "small muted" }, t(S.sim ? "flash.sim.image" : versionLink() ? "flash.build.version_on_request" : "flash.build.on_request", { ref: versionShort() })),
			h("details", { class: "small" }, h("summary", {}, t("flash.build.self_title")),
				h("p", {}, t("flash.build.self_text")), h("pre", {}, h("code", {}, sel.makeCommand(S.buildOptions))),
				filePicker(t("flash.build.own_image"), ".bin", (f) => loadOwnImage(f, draw)),
				S.radio.flash.second ? filePicker(t("flash.build.own_second"), ".bin", (f) => loadOwnSecond(f, draw)) : null,
				filePicker(t("flash.build.own_manifest"), ".json", async (f) => { S.ownManifest = JSON.parse(new TextDecoder().decode(f.data)); })));
		wrap.replaceChildren(
			panel(t(edit ? "flash.update.edit_build" : "flash.build.title"),
				// "back up first" only where the original firmware can be backed up before the installation
				S.radio.status !== "supported" ? notice(t(S.radio.backup?.stock === "none" ? "flash.build.untested_keep_file" : "flash.build.untested", { name: S.radio.name }), "bad") : null,
				over, overLangs,
				gate?.view(),
				...options,
				edit ? null : h("p", {}, t("flash.build.lead")),
				h("div", { class: "choice-grid", role: "radiogroup" }, cards),
				packNotice(),
				startChoice(),
				!edit ? [h("h3", {}, t("flash.build.features_title")), h("div", { class: "feature-groups" }, groups)]
					: match ? null : h("details", { open: S.showFeatures, ontoggle: (e) => { S.showFeatures = e.target.open; } },
						h("summary", {}, t("flash.build.features_all")), h("div", { class: "feature-groups" }, groups)),
				image));
	};
	draw();
	// a redraw replaces the buttons: put the focus back on the one that was used
	const focusInfo = (name) => wrap.querySelector(`[aria-controls="tip-${name}"]`)?.focus();
	wrap.addEventListener("click", () => { if (S.openTip) { S.openTip = null; draw(); } });
	tipEscape = () => {
		if (!S.openTip || !wrap.isConnected) return;
		const name = S.openTip;
		S.openTip = null;
		draw();
		focusInfo(name);
	};
	return wrap;
}

// Escape closes the open ⓘ bubble (on the document: a redraw can leave the focus on the body)
let tipEscape = () => {};
document.addEventListener("keydown", (e) => { if (e.key === "Escape") tipEscape(); });

// Why a feature can't be chosen: the radio's code isn't written for it yet (or no source says the radio has its part:
// the same note), or its hardware can't
// a switch the radio could have but for a need it can't: that need, the same reason the update gives
const naNote = (name) => {
	const sel = S.selection;
	if (sel.allowed(name)) {
		const by = sel.blockers(name);
		if (by.length) return t("flash.build.unsupported_needs", { names: by.map((n) => sel.byName[n]?.title || n).join(", "), radio: S.radio.name });
	}
	return t(sel.notWritten(name) || sel.unconfirmed(name) ? "flash.build.not_written" : "flash.build.unsupported", { radio: S.radio.name });
};

// The ⓘ bubble: what a feature does, what it needs, its flash cost on this radio
function featureTip(f, id) {
	const titles = (names) => names.map((n) => S.selection.byName[n]?.title || n).join(", ");
	const { all = [], any = [] } = f.needs || {};
	const needs = [all.length ? titles(all) : null, any.length ? t("flash.build.tip_any", { names: titles(any) }) : null].filter(Boolean);
	const bytes = f.bytes?.[S.radio.model];
	return h("div", { class: "tip", id, role: "note", onclick: (e) => e.stopPropagation() },
		S.selection.supported(f.name) ? null : h("p", { class: "tip-na" }, naNote(f.name)),
		h("p", {}, plainHelp(f.help)),
		f.notes ? h("p", { class: "muted" }, f.notes) : null,
		h("dl", { class: "kv-list small" },
			needs.length ? [h("dt", {}, t("flash.build.tip_needs")), h("dd", {}, needs.join("; "))] : null,
			bytes ? [h("dt", {}, t("flash.build.tip_size")), h("dd", {}, t("flash.build.tip_bytes", { n: bytes }))] : null,
			h("dt", {}, t("flash.build.tip_switch")), h("dd", {}, h("code", {}, `CONFIG_${f.name}`))));
}

// features.mk help without its source and spec references ("(needs DMR; core/net/http.c)")
function plainHelp(text) {
	const t = text.replace(/\s*\([^()]*(?:\/|\.md|needs )[^()]*\)/g, "").trim();
	return t.charAt(0).toUpperCase() + t.slice(1);
}

// A group's features as a tree: each sits under the feature it needs in the same group (the deepest one, when it
// needs several), in feature-matrix order. [{f, depth}]
function nest(items) {
	const byName = Object.fromEntries(items.map((f) => [f.name, f]));
	const depthMemo = {};
	const depth = (name, seen = new Set()) => {
		if (name in depthMemo) return depthMemo[name];
		if (seen.has(name) || !byName[name]) return 0;
		seen.add(name);
		const d = Math.max(-1, ...(byName[name].needs?.all || []).filter((n) => byName[n]).map((n) => depth(n, seen))) + 1;
		return (depthMemo[name] = d);
	};
	const parent = {};
	for (const f of items) {
		let best = null;
		for (const n of f.needs?.all || []) if (byName[n] && (best === null || depth(n) > depth(best))) best = n;
		parent[f.name] = best;
	}
	const out = [];
	const walk = (p, d) => {
		for (const f of items) if (parent[f.name] === p) { out.push({ f, depth: d }); walk(f.name, d + 1); }
	};
	walk(null, 0);
	// never hide a feature: one left out of the tree (a needs cycle) is listed flat at the end
	const placed = new Set(out.map((o) => o.f.name));
	for (const f of items) if (!placed.has(f.name)) out.push({ f, depth: 0 });
	return out;
}

const selectionKey = (sel) => `${channelNow().ref}:${sel.radio.id}:${JSON.stringify(S.buildOptions || {})}:${[...sel.on].sort().join(",")}`;

// One image from the build API: asked for, waited for (said(status) while it is queued or built; false ends the wait)
// and checked against its manifest. {manifest, image, build}, or null when the wait ended
async function buildImage({ board, flashBoard, ref, features, options, id }, said) {
	let b = await api("POST", "builds", { board, ref, features, options, tool: "web", tool_version: S.data.site.version || "", task: "install", id,
		...(id ? { languages: browserLanguages() } : {}) });
	while (b.status === "queued" || b.status === "running") {
		if (!said(b)) return null;
		await new Promise((ok) => setTimeout(ok, 3000));
		b = await api("GET", `builds/${b.id}`);
	}
	if (b.status !== "done") {
		const why = b.error || b.status;
		const fit = tooBig(why);
		if (fit) throw new FitError(fit);
		// a feature or option the built version doesn't have: explained by errorText, not as a failed compile
		throw /^unknown (feature|option)/i.test(why) ? new ApiError(why) : new Error(t("flash.build.failed", { error: why }));
	}
	const [m, img] = await Promise.all([fetch(new URL(b.manifest, API)).then((r) => r.json()),
		fetch(new URL(b.image, API)).then((r) => r.arrayBuffer()).then((x) => new Uint8Array(x))]);
	await verify(m, img, fb(), flashBoard);
	for (const [name, value] of Object.entries(options))
		if (m.build_options?.[name] !== value) throw new Error(t("flash.build.wrong_options", { name, value }));
	return { manifest: m, image: img, build: b.id };
}

// Ask the build API for the current selection, wait for it, and take the image like a release's. A radio with a second
// chip (flash.second) gets both images from the one request: the second chip's is its own board's build of the same
// version (select.js secondSelection), kept with the radio's as S.firmware.second. A build too big for the radio is
// asked for again without the language packs the radio doesn't start in; dropped: what was left out, told with the image
// What became of this request: "built", "too_big" (S.build says by how much), "failed", or "replaced" by another version,
// build or task, which then owns S.build and S.firmware. No request while a version has to be picked first
async function requestBuild(redraw, dropped = []) {
	if (channelNow().ask) return "failed";
	const sel = S.selection, key = selectionKey(sel);
	const mine = S.build = { selection: key, text: t("flash.build.sending"), dropped };
	const current = () => S.build === mine && selectionKey(S.selection) === key;
	const replaced = () => {
		if (S.build === mine) S.build = null;
		return "replaced";
	};
	redraw();
	try {
		if (versionLink() && !validRef(VERSION_REF)) throw new Error(t("flash.version.bad", { ref: VERSION_REF }));
		const ref = channelNow().ref;
		const second = S.radio.flash.second;
		// the build furthest from done speaks for both
		const states = {};
		const said = (who) => (b) => {
			if (!current()) return false;
			states[who] = b;
			const all = Object.values(states), waiting = all.filter((x) => x.status === "queued" && x.position);
			S.build.text = waiting.length === all.length ? t("flash.build.queued", { n: Math.max(...waiting.map((x) => x.position)) })
				: t(second ? "flash.build.building_both" : "flash.build.building");
			redraw();
			return true;
		};
		// the flash log's row for this use is the radio's own build: the second chip's request names no use
		const [first, other] = await Promise.all([
			buildImage({ board: S.radio.id, flashBoard: S.board.id, ref, features: [...sel.on].sort(), options: S.buildOptions || {}, id: useId() }, said("first")),
			second ? buildImage({ board: second.board, flashBoard: second.board, ref, features: [...secondSelection(sel, second).on].sort(), options: {} }, said("second")) : null]);
		if (!first || (second && !other) || !current()) return replaced();
		// two images of one radio run together: both from the same commit (a branch that moved between the two requests)
		if (other && other.manifest.git !== first.manifest.git) throw new Error(t("flash.build.second_differs"));
		// variant: the prebuilt choice this is, for the flash log (the service names every image it builds "custom")
		// A build that left features out is not the variant the selection matches
		const variant = leftOut({ ...first, second: other }).length ? "custom" : sel.matches(startCode) || "custom";
		S.firmware = { ...first, source: t("flash.build.built", { version: first.manifest.version }), origin: "custom", variant, selection: key,
			second: other ? { ...other, source: t("flash.build.built", { version: other.manifest.version }), origin: "custom", variant } : null,
			dropped };
		S.build = null;
	} catch (e) {
		if (e instanceof FitError && current()) {
			// an update keeps the languages the user added: only the ones the presets came with go
			const off = S.task === "update" ? dropPresetPacks(sel, "full") : dropOtherPacks(S.data.features, sel);
			if (off.length) return requestBuild(redraw, [...dropped, ...off]);
		}
		if (!current()) return replaced();
		mine.error = e instanceof FitError ? { text: fitText(e.fit), fit: e.fit }
			: { text: t("flash.build.unavailable", { error: errorText(e) }), rec: diag.currentError() };
	}
	redraw();
	return S.build !== mine ? "built" : mine.error.fit ? "too_big" : "failed";
}

// The image is here: a radio with a second chip says whether that chip's image came with it (an own image without
// one installs the radio's chip only)
function imageReady() {
	const fw = S.firmware;
	const ready = !S.radio.flash.second ? notice(t("flash.build.image_ready", { what: fw.source }), "ok")
		: fw.second ? notice(t("flash.build.image_ready_both", { what: fw.source, second: fw.second.source }), "ok")
		: notice(t("flash.build.image_ready_first_only", { what: fw.source }), "info");
	return [ready, leftOutNotice(fw), droppedNotice(fw)];
}

// Language packs a too-big build left out (requestBuild): the radio still starts in its own language
function droppedNotice(fw) {
	if (!fw?.dropped?.length) return null;
	return notice(t("flash.build.langs_dropped", { languages: fw.dropped.map((n) => languageName(packCode(n))).join(", ") }), "info");
}
// The step waits for a click after a build with a notice to read
const mustRead = (fw) => leftOut(fw).length > 0 || fw?.dropped?.length > 0;

// Features the version being built doesn't have yet (the latest release, or a version link to an older one): the build
// service leaves them out and lists them in the manifest
const leftOut = (fw) => [...new Set([...(fw?.manifest?.left_out || []), ...(fw?.second?.manifest?.left_out || [])])];
function leftOutNotice(fw) {
	const names = leftOut(fw);
	if (!names.length) return null;
	return h("div", { class: "notice info", role: "status" },
		h("p", {}, t("flash.build.left_out", { version: versionLink() ? versionShort() : String(fw.manifest.version).replace(/-custom-[^-]+$/, "") })),
		h("ul", {}, names.map((n) => h("li", {}, S.selection?.byName[n]?.title || n))));
}

// What to do about a build too big for the radio: turn things off, and a Radio language picked into the build is one
function fitText(fit) {
	const text = t(fit.memory === "flash" ? "flash.build.too_big" : "flash.build.too_big_ram", { kb: fit.kb });
	return S.langAdded ? `${text} ${t("flash.build.too_big_lang", { language: languageName(packCode(S.langAdded)) })}` : text;
}

// The build step's notice for a failed build: one too big is a plain notice, any other an error with its report
const buildErrorNotice = (err) => (err.el ||= err.fit ? notice(err.text, "bad") : errorNotice(err.text, { rec: err.rec }));

async function loadOwnImage(f, redraw) {
	// The radio's original firmware file, picked where the RadioFoundry image goes (OPENDIGITALRADIO-15: a backup's
	// stock-firmware.bin): not an error but the codec step's file. One for this radio is kept for that step; either way
	// the user is told to choose a build here
	if (startsWith(f.data, fb().magic)) {
		const st = await pickedStock(f);
		const kept = stockForRadio(st) && !st.problem;
		if (kept) S.stock = st;
		alert(t(kept ? "flash.build.stock_kept" : "flash.err.stock_as_image", { radio: S.radio.name }));
		return redraw();
	}
	try {
		// an image merged with its codec (tools/hrc7000_codec.py): the backend keeps the codec, the rest is the image
		if (backend().ownImage) f = { ...f, data: await backend().ownImage(fb(), S.radio.flash.board, f.data) };
		const m = S.ownManifest || await forDevBuild(S.board, f.data);
		const board = await verify(m, f.data, fb(), S.board.id);
		S.firmware = { manifest: m, image: f.data, source: f.name, origin: "own", board };
	} catch (e) {
		const text = errorText(e);
		alert(reportingActive() && diag.currentError()?.eventId ? `${text}\n\n${t("report.reported_short")}` : text);
	}
	redraw();
}

// The user's own image for the radio's second chip (flash.second), beside their own image for the radio
async function loadOwnSecond(f, redraw) {
	const board = fb().boards[S.radio.flash.second.board];
	try {
		const m = await forDevBuild(board, f.data);
		await verify(m, f.data, fb(), board.id);
		if (S.firmware?.origin !== "own") throw new Error(t("flash.build.own_second_first"));
		S.firmware = { ...S.firmware, second: { manifest: m, image: f.data, source: f.name, origin: "own" } };
	} catch (e) {
		alert(errorText(e));
	}
	redraw();
}

async function ensureFirmware() {
	if (S.firmware) return S.firmware;
	if (S.sim) {
		const img = randomBytes(rng(99), 200 * 1024);
		img.set(new TextEncoder().encode("RadioFoundry"), 0x1000);	// what a C7000 read recognizes RadioFoundry by
		img.set([0xFC, 0xFF, 0x01, 0x20], 0);	// a RAM stack pointer, as the STM32 loader checks
		const fs = S.radio?.flash.bl2;
		if (fs) {	// an install image with a BL2: its signature, then RadioFoundry's reset handler after it
			img.set(fromHex(fs.head), 0);
			img.set(APP_ENTRY, fs.size);
			img.set(new TextEncoder().encode("RadioFoundry"), fs.size + 0x100);
		}
		S.firmware = { manifest: await forDevBuild(S.board, img), image: img, source: t("flash.sim.image_name"), second: null };
		// a second chip (flash.second): its own made-up image, installed after the radio's
		const second = S.radio?.flash.second && fb().boards[S.radio.flash.second.board];
		if (second) {
			const other = randomBytes(rng(97), 120 * 1024);
			other.set(new TextEncoder().encode("RadioFoundry"), 0x1000);
			const fs2 = S.radio.flash.second.bl2;
			if (fs2) {
				other.set(fromHex(fs2.head), 0);
				other.set(APP_ENTRY, fs2.size);
			}
			S.firmware.second = { manifest: await forDevBuild(second, other), image: other, source: t("flash.sim.image_name") };
		}
		return S.firmware;
	}
	throw new Error(t("flash.build.no_image"));
}

// Practice mode, a simulated radio with the serial IAP update mode (fakec7000.js): its screen, and the hands of the user
// who switches it on and off, holds its keys and pulls the cable, at any step
function simRadioPanel() {
	const f = S.fakeC7;
	if (!f?.iap) return null;
	const screen = h("b", {});
	const plugBtn = button("", () => (f.unplugged ? f.plug() : f.unplug()), { quiet: true });
	const shown = () => {
		const sc = f.screen();
		screen.textContent = sc.startsWith("IAP_") ? sc : t(`flash.sim.screen_${sc === "original firmware" ? "normal" : sc === "RadioFoundry" ? "rfoundry" : sc === "blank" ? "blank" : "off"}`);
		plugBtn.textContent = t(f.unplugged ? "flash.sim.plug" : "flash.sim.unplug");
	};
	const el = h("div", { class: "sim-radio" }, h("span", { class: "small" }, t("flash.sim.screen"), " ", screen),
		button(t("flash.sim.off"), () => f.powerOff(), { quiet: true }),
		button(t("flash.sim.on"), () => f.powerOn(), { quiet: true }),
		button(t("flash.sim.on_sk1"), () => f.powerOn({ keys: true }), { quiet: true }),
		f.rx2 ? button(t("flash.sim.hold_sk1"), () => f.holdSk1(), { quiet: true }) : null,
		plugBtn);
	shown();
	// until the page draws another step (render() replaces it): not yet in the page on the first tick
	let drawn = false;
	const tick = setInterval(() => {
		if (el.isConnected) {
			drawn = true;
			shown();
		} else if (drawn) clearInterval(tick);
	}, 300);
	return el;
}

function slug(text) {
	return text.toLowerCase().replace(/[^\w\- ]/g, "").replace(/ /g, "-");
}

// ---------------------------------------------------------------------------------------------------------------
// install: what runs on the radio now

function nowView() {
	const out = h("div", { class: "flasher" });
	const forward = S.forward;
	let runBackup = null;
	const draw = () => {
		runBackup = null;
		// "openfw" and "unknown" are both kind "unknown" to the install (explain.js nowFor); the pressed one is told apart
		const choice = (id, onclick) => h("button", { class: "choice", type: "button", "aria-pressed": String(nowChoice(S.now) === id), onclick },
			h("strong", {}, t(`flash.now.${id}`)), h("span", { class: "small muted" }, t(`flash.now.${id}_text`)));
		const pick = (id) => () => { S.now = nowFor(id); draw(); };
		const opts = h("div", { class: "choice-grid" }, choice("rfoundry", checkRFoundry), choice("stock", pick("stock")),
			choice("openfw", pick("openfw")), choice("unknown", pick("unknown")));
		const detail = h("div");
		if (S.now?.kind === "rfoundry" && S.now.left) {
			detail.append(leftNotice(status, () => { S.now = null; draw(); }));
		} else if (S.now?.kind === "rfoundry" && S.now.probe) {
			const p = S.now.probe;
			detail.append(h("dl", { class: "kv-list" },
				h("dt", {}, t("flash.now.board")), h("dd", {}, p.board),
				h("dt", {}, t("flash.now.firmware")), h("dd", {}, firmwareName(p)),
				h("dt", {}, t("flash.now.codec")), h("dd", {}, codecText(p.codec))),
			S.now.storage?.region === "nomap" ? notice(t("flash.now.no_storage"), "info") : "",
			S.backupDone ? notice(t("flash.backup.done_before"), "ok") : backupNow({ when: "before", onDone: draw, actions: (b) => { runBackup = b; } }));
		} else if (S.now?.kind === "stock") {
			const versions = S.radio.flash.stock_versions;
			detail.append(h("label", {}, t("flash.now.which_version"), " ",
				h("select", { onchange: (e) => { S.now.version = e.target.value || null; S.now.optionConfirmed = false; draw(); } },
					h("option", { value: "" }, t("flash.now.version_unknown")),
					versions.map((v) => h("option", { value: v, selected: S.now.version === v }, v)))),
			notice(t(S.radio.backup.stock === "none" ? "flash.now.stock_backup_later" : "flash.now.stock_backup_planned"), "info"));
			const odd = stockOptionMismatch(S.now.version);
			// the label outranks the version: a radio may run original firmware of the other power (any file updates any
			// radio), so the user can confirm the chosen image
			if (odd) detail.append(notice([t("flash.now.stock_option", { version: S.now.version, value: odd[1].title }), h("br"),
				h("label", {}, h("input", { type: "checkbox", checked: !!S.now.optionConfirmed,
					onchange: (e) => { S.now.optionConfirmed = e.target.checked; draw(); } }), " ",
				t("flash.now.stock_option_confirm", { value: odd[0].values.find((v) => v.id === S.buildOptions[odd[0].name])?.title || "" }))], "bad"));
		} else if (openfwShown()) {
			detail.append(openfwDetail({ draw, check: checkRFoundry, setRun: (b) => { runBackup = b; } }));
		}
		if (S.board.original_version && openfwShown()) {
			// another open firmware: no original version to read, so the revision may be a question after the install
			detail.append(notice(t("flash.hwopt.ahead", { option: S.board.original_version.hwopt }), "warn"));
		}
		if (S.board.original_version && (S.now?.kind === "stock" || (S.now?.kind === "unknown" && !openfwShown()))) {
			if (S.board.original_backup) detail.append(originalBackupPanel());
			detail.append(originalVersionPanel());
		}
		out.replaceChildren(panel(t("flash.now.title"), opts, detail, status));
		// on RadioFoundry the backup comes first: saving it is the main action, skipping it the quiet one beside it
		const skip = (S.now?.kind === "rfoundry" || openfwRecognizedNow()) && !S.backupDone && runBackup;
		if (S.now) render.stepper?.();	// the steps change when the radio turns out to update over the cable
		forward(skip ? [button(t("flash.nav.skip_backup"), next, { quiet: true }), runBackup]
			: button(t(S.now?.left ? "flash.c7.connect.continue" : "flash.nav.to_codec"), next, { primary: true, disabled: !S.now || (S.now.kind === "rfoundry" && !S.now.probe)
				|| (S.now.kind === "stock" && !S.now.optionConfirmed && !!stockOptionMismatch(S.now.version)) }));
	};
	const status = h("div");
	async function checkRFoundry() {
		status.replaceChildren(h("p", { class: "muted" }, t("flash.now.connecting")));
		try {
			const link = await connectSerial();
			const p = await probe(link);
			// RadioFoundry silent: a loader an earlier visit left running answers instead (after a reload or in a new tab)
			const left = p || !f4Board() ? null : await leftLoader(link);
			if (!p && !left) throw await noAnswer(link);
			if (left) {
				status.replaceChildren(h("p", { class: "muted" }, t("flash.now.reading_codec")));
				S.now = await leftLoaderNow(left);
				await codecFromRadio(left, S.now.probe, status);
				status.replaceChildren();
				return draw();
			}
			if (!S.board.debuglink_names.includes(p.board)) throw new Error(t("flash.err.wrong_board", { board: p.board, name: S.radio.name }));
			const odd = optionMismatch(p);
			if (odd) throw new Error(t("flash.err.wrong_option", { board: p.board, option: odd[0].title.toLowerCase(), value: odd[1].title }));
			S.now = await rfoundryNow(link, p);
			await keyFromRadio(link);
			await codecFromRadio(link, p, status);
			status.replaceChildren();
		} catch (e) {
			await dropSerial();
			if (openfwRecognized(e, status, draw)) return;
			// another open firmware (or RadioFoundry without the debug link): the "Another open firmware" choice is what
			// this radio needs, one click away
			const other = ANSWERED.has(e.params?.kind) ? h("p", {}, t("flash.now.openfw_switch"), " ",
				button(t("flash.now.openfw_use"), () => { S.now = nowFor("openfw"); status.replaceChildren(); draw(); })) : null;
			status.replaceChildren(connectError(e), other || serialHelp());
			return;
		}
		draw();
	}
	draw();
	return out;
}

// A board whose hardware revision follows its original firmware (board.toml [flash.original_version], origversion.js):
// read that firmware's version while it runs, so the install stores the revision and nobody has to pick it. Optional:
// without it, or with a version the board doesn't list, the radio tells what it can by itself, and what it can't the
// page asks for after the install (hwoptPrompt)
function originalVersionPanel() {
	const spec = S.board.original_version;
	const box = h("div", { class: "notice info" });
	const status = h("div");
	const args = (L) => ({ version: L.version, option: spec.hwopt, choice: L.choice || "" });
	const draw = () => {
		const L = S.learned;
		if (L?.version) return box.replaceChildren(h("p", {}, t(L.choice ? "flash.orig.found" : "flash.orig.unlisted", args(L))));
		// no version (update mode already, no answer): said, and the read stays on offer
		read.disabled = false;
		if (L) return box.replaceChildren(h("p", {}, t(L.bootloader ? "flash.orig.in_bootloader" : "flash.orig.none")), h("p", {}, read), status);
		box.replaceChildren(h("p", {}, h("b", {}, t("flash.orig.title"))), h("p", {}, t("flash.orig.lead")),
			h("p", {}, read), status);
	};
	const read = button(t("flash.orig.read"), async () => {
		read.disabled = true;
		status.replaceChildren(h("p", { class: "muted" }, t("flash.orig.reading")));
		let tr = null;
		try {
			if (S.fakeRadio) tr = S.fakeRadio.dfuTransport();
			else {
				if (!usbSupported()) throw keyedError("flash.err.no_usb");
				tr = await WebUsbTransport.request(S.board);
				useAdapter(adapter.fromUsbDevice(tr.device));
			}
			// the interface strings tell the original firmware from the bootloader: nothing is sent to the bootloader
			const fp = await tr.fingerprint?.();
			const r = runsOriginal(spec, fp?.interfaces) ? await readDfuInfo(new Guard(tr, { original: true }), { log: (m) => diag.note("original version", { m }) })
				: { kind: fp?.interfaces?.length ? BOOTLOADER : null, version: null };	// no strings: unknown, nothing sent
			diag.note("original version", r);
			S.learned = { version: r.version, choice: choiceFor(spec, r.version), bootloader: r.kind === BOOTLOADER,
				device: r.version ? tr.device || null : null, stored: false };
			status.replaceChildren();
			draw();
		} catch (e) {
			// the chooser closed without a pick: nothing to say
			status.replaceChildren(e?.name === "NotFoundError" ? h("div") : errorNotice(errorText(e)));
			read.disabled = false;
		} finally {
			if (!S.fakeRadio) await tr?.close?.();
		}
	});
	draw();
	return box;
}

// The bootloader session a backup put in program mode (origbackup.js): its USB device (the fake radio in a simulation).
// The bootloader takes 91 01 once, so the write in that session starts at 91 31; a radio switched off and on is a new
// device and gets the whole sequence
let loaderProgramMode = null;

// A board with [flash.original_backup] (origbackup.js): back up what the original firmware (or, in update mode, the
// bootloader) lets a host read, before anything is written. Recommended, never required. The bundle is saved on this
// computer only: it holds the radio's calibration and the start of its program memory (its bootloader), so it is kept
// out of S.lastBackup and every report
function originalBackupPanel() {
	const spec = S.board.original_backup;
	const box = h("div", { class: "notice info" });
	const status = h("div");
	const prog = progressBar();
	let choice = "full", abort = null;
	const mins = (n) => Math.max(1, Math.round(spiSeconds(n) / 60));
	const radio = (value, text) => h("label", { class: "small" }, h("input", { type: "radio", name: "orig-backup", value, checked: choice === value,
		onchange: () => { choice = value; } }), " ", text);
	const stop = button(t("flash.origbackup.stop"), () => abort?.abort(), { quiet: true });
	const run = button(t("flash.origbackup.run"), async () => {
		run.disabled = true;
		status.replaceChildren(h("p", { class: "muted" }, t("flash.now.connecting")));
		let tr = null;
		abort = new AbortController();
		try {
			if (S.fakeRadio) tr = S.fakeRadio.dfuTransport();
			else {
				if (!usbSupported()) throw keyedError("flash.err.no_usb");
				tr = await WebUsbTransport.request(S.board);
				useAdapter(adapter.fromUsbDevice(tr.device));
			}
			const kind = deviceKind(S.board, await tr.fingerprint?.());
			if (!kind) throw keyedError("flash.origbackup.unknown_device");
			status.replaceChildren(prog.el, h("p", {}, stop),
				kind === "bootloader" ? notice(t("flash.origbackup.loader_note", { mb: spec.loader_spi / 0x100000 })) : "");
			const res = await readOriginal(tr, S.board, kind, { spi: choice, signal: abort.signal,
				log: (m) => diag.note("original backup", { m }),
				progress: (what, d, n) => prog.set(d, n, t(`flash.origbackup.reading_${what}`)) });
			if (res.programMode) loaderProgramMode = S.fakeRadio || tr.device;
			if (res.version && !S.learned?.version) {
				const L = { version: res.version, choice: choiceFor(S.board.original_version, res.version), bootloader: false, device: null, stored: false };
				S.learned = L;
			}
			const before = res.version ? { kind: "stock", version: res.version } : null;
			const meta = { radio: { board: S.board.id, name: S.board.name, model: S.radio.model, uid: res.uid },
				firmware_now: before || { kind: kind === "bootloader" ? "bootloader" : "unknown" }, firmware_before: before,
				original_backup: { device: kind, version: res.version, loader_version: res.loaderVersion, spi: choice,
					restarted: res.restarted, browser: navigator.userAgent } };
			const bytes = await makeBundle(meta, res.parts, { git: S.data.site.git, url: location.origin });
			const name = bundleName(meta);
			download(name, bytes, "application/zip");
			diag.note("original backup", { kind, parts: res.parts.length, size: bytes.length });
			S.originalBackup = { name, size: bytes.length, kind };
			const spi = res.parts.find((x) => x.what === "spi-flash");
			status.replaceChildren(notice(t("flash.origbackup.saved", { name, size: num(Math.round(bytes.length / 1024)) }), "ok"),
				spi && !spi.complete && choice === "full" ? notice(t(kind === "bootloader" ? "flash.origbackup.loader_partial" : "flash.origbackup.stopped")) : "",
				notice(t(kind === "bootloader" ? "flash.origbackup.loader_after" : res.restarted ? "flash.origbackup.restarting" : "flash.origbackup.done_normal"), "info"));
		} catch (e) {
			status.replaceChildren(e?.name === "NotFoundError" ? h("div") : errorNotice(errorText(e)));
		} finally {
			run.disabled = false;
			abort = null;
			if (!S.fakeRadio) await tr?.close?.();
		}
	}, { primary: true });
	box.append(h("p", {}, h("b", {}, t("flash.origbackup.title"))), h("p", {}, t("flash.origbackup.lead")),
		h("p", {}, radio("full", t("flash.origbackup.full", { min: mins(spec.spi) }))),
		h("p", {}, radio("quick", t("flash.origbackup.quick", { s: spiSeconds(spec.quick) }))),
		h("p", { class: "small muted" }, t("flash.origbackup.private")),
		S.originalBackup ? notice(t("flash.origbackup.have", { name: S.originalBackup.name }), "ok") : "",
		h("p", {}, run), status);
	return box;
}

// The device that answered the version read is the original firmware, not the bootloader: the browser keeps its object
// until it goes away, and the radio comes back from update mode as a new one
const stillOriginal = (tr) => !!(S.learned?.device && tr?.device === S.learned.device);

// After the first start: store the choice the original firmware's version settled, unless the radio already holds
// one. A different stored choice is shown, never overwritten: a person set it. Returns the notice, or null
async function storeLearned(link) {
	const L = S.learned, spec = S.board.original_version;
	if (!L?.choice || !spec || L.stored) return null;
	const args = { option: spec.hwopt, choice: L.choice, version: L.version };
	try {
		const opts = await link.hwopts();
		const a = hwoptAction(opts, spec.hwopt, L.choice);
		diag.note("hwopt", { action: a.action, choice: L.choice });
		if (a.action === "store") {
			await link.hwoptSet(a.option, a.choice);
			L.stored = true;
			// the radio says whether a restart is still due (none when it already runs that choice)
			const now = (await link.hwopts())[a.option];
			return notice(t(now?.state === "restart" ? "flash.orig.stored_restart" : "flash.orig.stored", args), "ok");
		}
		if (a.action === "same") {
			L.stored = true;
			return notice(t("flash.orig.same", args), "ok");
		}
		if (a.action === "mismatch") return notice(t("flash.orig.mismatch", { ...args, held: a.held }));
		return null;
	} catch (e) {
		return notice(t("flash.orig.store_failed", { ...args, error: errorText(e) }));
	}
}

// A hardware option the radio still needs from a person after the install (HWOPT state ask: the board can't tell it
// and the install didn't learn it) or that waits for a restart: said plainly, first, with a button per choice and the
// original firmware versions that mean each. The radio won't transmit until it is set, and its home screen says so
async function hwoptPrompt(link) {
	let opts;
	try {
		opts = await link.hwopts();
	} catch (e) {
		return null;	// a firmware without HWOPT
	}
	const p = pendingHwopt(opts);
	if (!p) return null;
	diag.note("hwopt", { action: "ask", state: p.state, option: p.name });
	const spec = S.board.original_version;
	const box = h("div", { class: "notice warn" });
	const status = h("div");
	const restart = (o) => box.replaceChildren(h("p", {}, h("b", {}, t("flash.hwopt.restart_title"))),
		h("p", {}, t("flash.hwopt.restart", { option: o.name })));
	const pick = async (i) => {
		status.replaceChildren(h("p", { class: "muted" }, t("flash.hwopt.storing")));
		const args = { option: p.name, choice: p.choices[i] };
		try {
			await link.hwoptSet(p.option, i);
			diag.note("hwopt", { action: "picked", choice: p.choices[i] });
			const o = (await link.hwopts())[p.option];
			if (o?.state === "restart") return restart(o);
			box.className = "notice ok";
			box.replaceChildren(h("p", {}, t("flash.hwopt.stored", args)));
		} catch (e) {
			status.replaceChildren(errorNotice(t("flash.hwopt.refused", { ...args, error: errorText(e) })));
		}
	};
	if (p.state === "restart") {
		restart(p);
		return box;
	}
	const versions = spec?.hwopt === p.name ? p.choices.map((c) => [c, majorsFor(spec, c)]).filter(([, m]) => m.length)
		.map(([c, m]) => `${m.map((x) => x + ".xx").join(", ")}: ${c}`).join("; ") : "";
	box.append(h("p", {}, h("b", {}, t("flash.hwopt.title", { option: p.name }))),
		h("p", {}, t("flash.hwopt.lead", { option: p.name })),
		versions ? h("p", {}, t("flash.hwopt.by_version", { list: versions })) : "",
		h("p", {}, t("flash.hwopt.unsure")),
		h("p", {}, ...p.choices.flatMap((c, i) => [button(c, () => pick(i), { primary: i === 0 }), " "])), status);
	return box;
}

// What the radio's codec report means to a user
const codecText = (c) => (codecPresent(S.board, c) ? t("flash.now.codec_ok") : !c || c === "absent" ? t("flash.now.codec_none") : c);

// The backup panel used on a RadioFoundry radio (before an update, the backup task, after a first install)
// actions(run): where the "save a backup" button goes (the nav bar); without it, in the panel
function backupNow({ when = "task", onDone = null, actions = null } = {}) {
	const box = h("div", { class: "panel" });
	const prog = progressBar();
	const status = h("div");	// what the last run said: a new run replaces it
	const internalSize = S.board.flash_end - S.board.app_base;
	// a radio whose data memory is an SPI NAND the loader reads (data/f4-stub.json spi_nand): the whole NAND or the
	// firmware, both through the loader. Its codeplug and calibration are not where the other choices read them
	const nandBytes = (f4Board()?.spi_nand?.mb || 0) * 0x100000;
	// what each choice reads, in bytes, and what readRadio is told
	const choices = nandBytes ? {
		all: { bytes: internalSize + nandBytes, what: { internal: true, spi: "none", security: false, nand: true } },
		firmware: { bytes: internalSize, what: { internal: true, spi: "none", security: false } },
	} : {
		all: { bytes: internalSize + S.radio.backup.spi_size, what: { internal: true, spi: "full" } },
		firmware: { bytes: internalSize, what: { internal: true, spi: "none" } },
		codeplug: { bytes: CODEPLUG_SPAN, what: { internal: false, spi: "codeplug" } },
		// the factory calibration is the SPI flash's security registers (readRadio: 3 x 256 bytes, over the debug link or the loader)
		calibration: { bytes: 768, what: { internal: false, spi: "none" } },
	};
	let pick = "all";
	const times = {};
	// the loader reads the internal flash at about 500 KB/s and the SPI flash at about 280 KB/s (stub-stm32f4.md 11),
	// plus the hand-over and the restart; the codeplug alone is no faster that way, so the debug link reads it. The
	// calibration alone takes the loader only where the build doesn't serve the security registers (readRadio)
	// The NAND reads at NAND_RATE through the GD32F30x and AT32F43x loaders, a blank 4 KB block in one round trip
	const viaLoader = () => !!(loaderOffer() && pick !== "codeplug");
	const seconds = (id) => (id !== "codeplug" && id !== "calibration" && loaderOffer()
		? 12 + internalSize / 500e3 + (choices[id].what.spi === "full" ? S.radio.backup.spi_size / 280e3 : 0)
			+ (choices[id].what.nand ? nandBytes / NAND_RATE : 0)
		: S.readRate ? choices[id].bytes / S.readRate : null);
	const run = async () => {
		box.querySelectorAll("button, input").forEach((b) => { b.disabled = true; });
		runBtn.disabled = true;
		status.replaceChildren();
		box.append(prog.el, status);
		let started = null, bulk = null;
		try {
			const link = await connectSerial();
			const p = S.now?.probe || await probe(link);
			// the backup task is a use of its own; the backups around an install belong to the install
			if (S.task === "backup") started = flashStarted({ task: "backup", source: pick, radio: S.board.id, firmware: p.git || "", features: p.features || "" });
			const t0 = performance.now();
			bulk = viaLoader() ? f4LoaderReader(link, { stubJson: f4StubJson, reopen: reopenRFoundryPort, board: f4Board(), nandParts: fb().nand_parts, onHandOver: () => { S.link = null; } }) : null;
			S.backupParts = await readRadio(link, S.board, S.radio, {
				what: choices[pick].what, readers: bulk ? [bulk] : [], progress: (part, d, total) => prog.set(d, total, t(`flash.backup.part.${part}`)) });
			// only a read long enough to time says how fast the memory reads: the calibration is mostly round trips. The
			// bytes the parts hold, not the choice's: a memory chip smaller than the board's reads less
			const got = S.backupParts.reduce((n, x) => n + x.data.length, 0);
			if (!bulk?.used && got >= 0x10000) S.readRate = got / Math.max(0.5, (performance.now() - t0) / 1000);
			if (S.stock && !codecOnlyFile(S.stock)) S.backupParts.push({ file: "stock-firmware.bin", what: "stock-firmware", addr: 0, data: S.stock.data, complete: true });
			const after = when === "after";
			const meta = {
				radio: { board: S.radio.id, name: S.radio.name, model: S.radio.model, chip: p.chip, version: p.version },
				firmware_now: { kind: "rfoundry", git: p.git, codec: p.codec, features: p.features },
				firmware_before: after && S.now?.kind === "stock" ? { kind: "stock", version: S.now.version, stock_file_sha256: S.stock?.info.sha || null }
					: after && openfwRecognizedNow() ? { kind: "openfw", git: S.now.git, radio_type: S.now.radioType } : undefined,
				contents: pick,
				notes: after && S.now?.kind !== "rfoundry" ? [t("flash.backup.note_after")] : [],
			};
			const bytes = await makeBundle(meta, S.backupParts, { git: S.data.site.git, url: location.origin });
			const name = bundleName(meta);
			download(name, bytes, "application/zip");
			S.lastBackup = { name, data: bytes };
			diag.note("backup saved", { contents: pick, size: bytes.length, parts: S.backupParts.map((x) => `${x.what}${x.complete ? "" : " (incomplete)"}`) });
			S.backupDone = true;
			flashFinished(started);
			// the codeplug protocol's copy of the security registers kept beside the loader's is not a failed read
			const incomplete = S.backupParts.filter((x) => !x.complete && !["spi-flash", "security-registers-unchecked"].includes(x.what)).map((x) => x.file);
			// a NAND radio keeps its calibration in the NAND: no security registers to miss
			const noCal = !nandBytes && !S.backupParts.some((x) => x.what === "security-registers");
			status.append(notice(t("flash.backup.saved", { name, size: Math.round(bytes.length / 1024) }), "ok"));
			if (incomplete.length) status.append(notice(t("flash.backup.incomplete", { files: incomplete.join(", ") })));
			if (noCal) status.append(notice(t("flash.backup.no_security"), pick === "calibration" ? "bad" : ""));
			if (bulk?.used) {
				// the next step talks to RadioFoundry again: it has to be back first
				prog.set(0, 1, t("flash.backup.restarting"));
				if (!await waitForRFoundry()) {
					stopBars();	// nothing runs any more
					status.append(notice([t(noScreen() ? "flash.backup.not_back_noscreen" : "flash.backup.not_back"), t(offKey(S.radio))].join(" "), "action"));
					return;
				}
				prog.el.remove();
			}
			// the backup holds the whole memory chip now, so the original firmware's data in RadioFoundry's settings area can go
			if (pick === "all") await prepareStorage(status);
			onDone?.();
		} catch (e) {
			flashFinished(started, e);
			if (bulk?.used) await waitForRFoundry();	// readRadio restarted the radio
			await dropSerial();	// the next try opens the port afresh
			status.replaceChildren(errorNotice(t("flash.backup.failed", { error: errorText(e) }),
				{ next: t(`flash.backup.${pick === "calibration" ? "retry_how_small" : "retry_how"}${noScreen() ? "_noscreen" : ""}`), retry: run }));
			box.querySelectorAll("button, input").forEach((b) => { b.disabled = false; });
			runBtn.disabled = false;
		}
	};
	const option = (id) => h("label", { class: "toggle" },
		h("input", { type: "radio", name: "backup-what", checked: id === pick, onchange: () => { pick = id; } }),
		h("span", {}, h("b", {}, t(`flash.backup.opt.${id}${nandBytes && id === "firmware" ? "_nand" : ""}`)),
			h("span", { class: "why" }, t(`flash.backup.opt.${id}${nandBytes ? "_nand" : ""}_text`), " ", times[id] = h("span", {}, estimate(choices[id].bytes, seconds(id))))),
		h("span"));
	box.append(h("h3", {}, t(`flash.backup.title_${when}`)),
		h("p", {}, t(when === "after" && S.now?.kind !== "rfoundry" ? "flash.backup.after_lead" : "flash.backup.lead")),
		// what comes after it: the channel step (doneView bringChannels), on the radios migrate.js channelsWanted reads
		when === "after" && !["rfoundry", "openfw"].includes(nowChoice(S.now)) && S.radio?.backup?.spi_size
			? h("p", {}, t("flash.backup.after_channels")) : "",
		...Object.keys(choices).map(option));
	const runBtn = button(t("flash.backup.run"), run, { primary: true });
	if (actions) actions(runBtn);
	else box.append(h("div", { class: "actions" }, runBtn));
	// the estimates come from this radio: a short timed read, unless a backup already measured it
	if (!S.readRate) {
		measureRate().then(() => { for (const id of Object.keys(choices)) times[id]?.replaceChildren(estimate(choices[id].bytes, seconds(id))); });
	}
	return box;
}

// ---- another open firmware (openfw.js), on the current-firmware step. Kept together here: nowView only calls in

// The step's detail for it: before connecting, the offer to check the radio; once recognized, the backup
// The "Another open firmware" choice (explain.js nowFor) on a board this page backs up from; "Other / Not sure" doesn't
// offer it: its route is the stock file, and a probe from the RadioFoundry choice still recognizes the radio
const openfwShown = () => nowChoice(S.now) === "openfw" && openfw.supported(S.board);

// That choice once a probe recognized the radio: its radio type and revision are kept on it
const openfwRecognizedNow = () => !!(nowChoice(S.now) === "openfw" && S.now.radioType != null);

function openfwDetail({ draw, check, setRun }) {
	if (!openfwRecognizedNow()) {
		// another open firmware is found by connecting: its backup gives the key and the codec, no stock file needed
		return h("p", { class: "small" }, t("flash.now.openfw_check_text"), " ", button(t("flash.now.openfw_check"), check, { quiet: true }));
	}
	return h("div", {}, h("p", {}, t("flash.now.openfw_found", { git: S.now.git || "?", type: S.now.radioType })),
		S.backupDone ? h("div", {}, notice(S.openfwSaved ? t("flash.backup.saved", S.openfwSaved) : t("flash.backup.done_before"), "ok"), ...openfwFound())
			: openfwBackupNow({ onDone: draw, actions: setRun }));
}

// A probe that found another open firmware (link.js whyNoAnswer, kind "openfw"): on a board this page backs up from
// it, the radio's own state with the backup; a radio type of another radio is a wrong pick, said as such, with the
// stock-file route one click away. false: not handled here (the caller says what it found)
function openfwRecognized(e, status, draw) {
	const route = openfw.recognized(S.board, e.params);
	if (route !== "backup" && route !== "wrong-type") return false;
	if (route === "wrong-type") {
		status.replaceChildren(errorNotice(t("flash.openfw.wrong_type", { type: e.params.radioType, name: S.radio.name })),
			h("p", {}, t("flash.openfw.wrong_type_go_on"), " ",
				button(t("flash.openfw.wrong_type_use"), () => { S.now = nowFor("unknown"); status.replaceChildren(); draw(); })));
		return true;
	}
	S.now = { ...nowFor("openfw"), radioType: e.params.radioType, git: e.params.git };
	status.replaceChildren();
	draw();
	return true;
}

// On the codec step, when the stock file is needed after all: why the radio's backup didn't give the codec or key
function openfwCodecNote(needs) {
	if (nowChoice(S.now) !== "openfw" || !openfw.supported(S.board) || !needs.length) return null;
	const why = !S.openfwFound ? "flash.openfw.step_skipped" : !S.openfwFound.codec ? "flash.openfw.step_no_codec" : "flash.openfw.step_no_key";
	return notice(t(why), "info");
}

// What the backup of a radio on another open firmware found: the key, the codec (each one line)
const openfwFound = () => (!S.openfwFound ? [] : [
	notice(t(S.openfwFound.key ? "flash.openfw.key_found" : "flash.openfw.key_missing"), S.openfwFound.key ? "ok" : "warn"),
	notice(t(S.openfwFound.codec ? "flash.openfw.codec_found" : "flash.openfw.codec_missing"), S.openfwFound.codec ? "ok" : "warn")]);

// The backup of a radio on another open firmware, before the install (openfw.js): everything, over that firmware's
// CPS, read only. From it the bootloader key and the codec, kept as if read from a RadioFoundry radio, so the codec step
// merges the saved copy and needs no stock file. A radio that stops answering keeps what was read: after a power cycle
// the same button continues; what was read can be saved meanwhile
function openfwBackupNow({ onDone = null, actions = null } = {}) {
	const box = h("div", { class: "panel" });
	const prog = progressBar();
	const status = h("div");
	const bytes = openfw.backupBytes(S.board, S.radio);
	const saveBundle = async (st) => {
		const meta = {
			radio: { board: S.radio.id, name: S.radio.name, model: S.radio.model, chip: null, version: null },
			firmware_now: openfw.firmware(st.info),
			contents: "all",
			notes: openfw.complete(st) ? [] : [t("flash.openfw.note_incomplete")],
		};
		const parts = openfw.bundleParts(st, S.board);
		if (S.stock && !codecOnlyFile(S.stock)) parts.push({ file: "stock-firmware.bin", what: "stock-firmware", addr: 0, data: S.stock.data, complete: true });
		const zipped = await makeBundle(meta, parts, { git: S.data.site.git, url: location.origin });
		const name = bundleName(meta);
		download(name, zipped, "application/zip");
		S.lastBackup = { name, data: zipped };
		return { name, size: Math.round(zipped.length / 1024) };
	};
	// the key and the codec, from as much of the MCU flash as was read
	const take = async (st) => {
		const { key, codec } = await openfw.analyze(st, S.board, fb(), (line) => diag.note(line));
		if (key) {
			S.key = key;
			S.keyFromRadio = true;
			S.keySource = "radio";
			if (!S.sim) try { localStorage.setItem(KEY_STORE(S.board.id), toHex(key)); } catch (e) { /* not remembered */ }
		}
		if (codec) S.savedCodec = { profile: codec.profile, segments: codec.save, from: "radio", stored: S.sim ? false : await saveCodec(S.board, codec.save) };
		diag.note("open firmware backup", { key: !!key, codec: codec ? `${codec.profile.name} ${codec.where}` : null, requests: st.requests, stopped: st.stopped });
		S.openfwFound = { key: !!key, codec: !!codec };
		return openfwFound();
	};
	const savePartial = async () => {
		try {
			const s = await saveBundle(S.openfwRead);
			status.append(notice(t("flash.backup.saved", { name: s.name, size: s.size }), "ok"));
		} catch (e) {
			diag.error("flash/openfw save partial", e);
			status.append(errorNotice(errorText(e), { retry: savePartial }));
		}
	};
	const partial = button(t("flash.openfw.save_partial"), savePartial, { quiet: true });
	const run = async () => {
		runBtn.disabled = true;
		// leaving the step (Back, Skip, Start Over: render()) stops the read too, keeping what was read
		const stop = S.openfwAbort = new AbortController();
		status.replaceChildren(h("div", { class: "actions" }, button(t("flash.openfw.stop"), () => stop.abort(), { quiet: true })));
		box.append(prog.el);
		const started = flashStarted({ task: "backup", source: "openfw", radio: S.board.id, firmware: S.now?.git || "", features: "" });
		try {
			const link = await connectSerial();
			S.openfwRead = await openfw.readBackup(link, S.board, S.radio, { state: S.openfwRead, signal: stop.signal,
				progress: (part, d, total) => prog.set(d, total, t(`flash.backup.part.${part}`)) });
			const st = S.openfwRead;
			const found = await take(st);
			if (st.stopped) {
				flashFinished(started, new Error(`stopped at ${hex(st.stopped.addr)}: ${st.stopped.why}`));
				await dropSerial();
				const why = { "no answer": "flash.openfw.stopped", refused: "flash.openfw.refused", canceled: "flash.openfw.canceled" }[st.stopped.why];
				status.replaceChildren(notice(t(why, { addr: hex(st.stopped.addr), part: t(`flash.backup.part.${st.stopped.part}`) }), "action"),
					...found, h("div", { class: "actions" }, partial));
				runBtn.textContent = t("flash.openfw.again");
				runBtn.disabled = false;
				return;
			}
			const s = await saveBundle(st);
			S.openfwSaved = s;
			S.backupDone = true;
			flashFinished(started);
			prog.el.remove();
			status.replaceChildren(notice(t("flash.backup.saved", { name: s.name, size: s.size }), "ok"), ...found);
			onDone?.();
		} catch (e) {
			flashFinished(started, e);
			await dropSerial();
			const key = e instanceof openfw.OpenFwError ? (e.code === "type" ? "flash.openfw.wrong_type" : "flash.openfw.no_info") : null;
			// the way on without this backup: skip it, and the codec step asks for the stock file
			status.replaceChildren(errorNotice(key ? t(key, { type: e.params?.radioType, name: S.radio.name }) : errorText(e), { retry: run }),
				h("p", { class: "small" }, t("flash.openfw.skip_hint")));
			runBtn.disabled = false;
		}
	};
	const runBtn = button(t(S.openfwRead?.stopped ? "flash.openfw.again" : "flash.openfw.run"), run, { primary: true });
	box.append(h("h3", {}, t("flash.openfw.title")),
		h("p", {}, t("flash.openfw.lead"), " ", estimate(bytes, bytes / openfw.RATE)), status);
	if (actions) actions(runBtn);
	else box.append(h("div", { class: "actions" }, runBtn));
	return box;
}

// A radio fresh from its original firmware still holds that firmware's data where RadioFoundry keeps its settings and journal:
// until that area is claimed the radio keeps no settings and refuses every codeplug write (settings-store.md 5). Then
// an ID database range holding foreign data is claimed the same way, without a message: until then the radio only
// offers the database less room
async function prepareStorage(box) {
	try {
		const link = await connectSerial();
		let st = await link.storageInfo();
		diag.note("storage region", st);
		if (st?.region === "foreign") {
			const line = notice(t("flash.storage.preparing"));
			box.append(line);
			const ok = await whileWriting(() => link.storageClaim());
			line.replaceWith(notice(t(ok ? "flash.storage.done" : "flash.storage.failed"), ok ? "ok" : "bad"));
			if (!ok) return;
			st = await link.storageInfo();
		}
		await claimRange(link, st);
	} catch (e) {
		diag.error("flash/prepare storage", e);
		box.append(notice(t("flash.storage.failed"), "bad"), reportLine());
	}
}

// The ID database's range (settings-store.md 5), when the settings area is ours and the range holds foreign data: an
// update onto a radio whose memory held something else there. st: storageInfo, read again when not given
async function claimRange(link, st) {
	try {
		st = st === undefined ? await link.storageInfo() : st;
		if (st?.region !== "ours" || !st.rangeForeign) return;
		diag.note("storage range claim", { done: await whileWriting(() => link.storageClaim()) });
	} catch (e) {
		diag.error("flash/claim range", e);
	}
}

// How fast this radio's memory reads over its serial port: 64 KB from the memory chip, timed
async function measureRate() {
	try {
		const link = await connectSerial();
		const t0 = performance.now();
		const r = await link.cpsDump(1, 0, 0x10000);
		if (r.complete) S.readRate = 0x10000 / Math.max(0.01, (performance.now() - t0) / 1000);
	} catch (e) { /* no estimate */ }
}

function estimate(bytes, s) {
	const mb = bytes / 1048576;
	const size = mb >= 1 ? `${num(mb, { maximumFractionDigits: mb >= 10 ? 0 : 1, minimumFractionDigits: mb >= 10 ? 0 : 1 })} MB` : `${num(Math.round(bytes / 1024))} KB`;
	if (s == null) return t("flash.backup.time_unknown", { size });
	return s < 60 ? t("flash.backup.time_lt1", { size }) : t("flash.backup.time_min", { size, n: Math.round(s / 60) });
}

// ---------------------------------------------------------------------------------------------------------------
// install: codec and key

function codecView() {
	const out = h("div", { class: "flasher" });
	const forward = S.forward;
	const draw = async () => {
		let fw;
		try {
			fw = await ensureFirmware();
		} catch (e) {
			out.replaceChildren(panel(t("flash.codec.title"), errorNotice(errorText(e), { retry: draw })));
			forward(null);
			return;
		}
		const stockProf = S.stock ? stockfw.profileFor(fb().profiles, S.stock.info.sha, S.board.id) : null;
		const haveStock = stockProf?.board === S.board.id;
		// a picked build of this radio without a codec profile still gives the key (the opener derived it)
		const keyStored = S.sim || !!S.key || !!savedKey(S.board);
		const keyKnown = keyStored || (S.stock?.match?.board === S.board.id && !!S.stock.match.key);
		// the copy an earlier visit read from this radio: an update that stopped halfway leaves none in the radio, and a
		// radio back on stock firmware or in its bootloader can't say what it holds
		if (!S.savedCodec && !S.sim) {
			const uid = S.now?.kind === "rfoundry" ? S.now.uid : null;
			const got = await loadCodec(S.board, fb(), { uid, strict: !!uid && codecMoves() });
			if (got) S.savedCodec = { ...got, from: "browser", stored: true };
		}
		let err = null;
		try {
			S.decision = decideCodec(S.board, fw.manifest, {
				haveStock, haveSaved: !!S.savedCodec, savedKept: savedKept(), requested: S.requested || null,
				probe: S.now?.kind === "rfoundry" ? S.now.probe : null,
				stockInstalled: S.now?.kind === "stock" ? S.now.version : null,
				runsStock: S.now?.kind === "stock",
			});
		} catch (e) {
			S.decision = null;
			err = e.key ? said(e.key, e.args) : e.reason || e.message;
		}
		noteDecision(err);
		// The stock file is needed when the codec has to come from it, or the bootloader key can't come from anywhere
		// else. Whatever the case, the page says what happens and what the user has to do.
		const needs = [];
		if (!S.decision && !haveStock) needs.push(`${err} ${t("flash.codec.need_codec")}`);
		// a file for another radio that gives this one's codec (file_radio) never gives the key: getKey refuses it
		const codecOnly = haveStock ? stockProf.file_radio : null;
		const stockKey = haveStock && !codecOnly;
		if (S.decision && !keyKnown && codecOnly) {
			const prof = stockProf;
			needs.push(t("flash.err.codec_only_key", { file: prof.name, radio: codecOnly, board: S.radio.name }));
		} else if (S.decision && !keyKnown && !stockKey) needs.push(t("flash.codec.need_key"));
		const ready = S.decision && (keyKnown || stockKey);
		// a merge from the copy saved from the radio isn't one from the stock file: its own label
		const modeKey = S.decision?.mode === MERGE && S.decision.source === "saved" ? "merge_saved" : S.decision?.mode;
		const plan = S.decision ? `${t(`flash.codec.mode.${modeKey}`)}: ${S.decision.whyKey ? said(S.decision.whyKey, S.decision.args) : S.decision.why}.` : null;
		const keyLine = S.keyFromRadio ? t("flash.codec.key_from_radio") : keyStored && !S.sim ? t("flash.codec.key_saved") : null;
		const fromSaved = S.decision?.source === "saved";
		const codecLine = !fromSaved ? null : S.savedCodec.from === "browser" ? t("flash.codec.codec_saved")
			: t(S.savedCodec.stored ? "flash.codec.codec_from_radio" : "flash.codec.codec_from_radio_unsaved");
		const picker = S.sim ? button(t("flash.sim.use_stock"), async () => { await useStock({ name: "simulated-stock.bin", data: S.sim.stock }); })
			: filePicker(t("flash.codec.stock_pick"), ".bin,.zip", useStock);
		// shown only for a file that serves (a problem has its own notice)
		const loadedText = S.stock && t("flash.codec.stock_loaded", { name: S.stock.name, what: S.stock.info.known || t("flash.codec.stock_build", { radio: S.radio.name }) });
		// anything that gives no codec: why, and what to select instead (explain.js); what each file in the pick is. A
		// build of this radio without a codec map (it may still give the bootloader key) is "unmapped": the notice names
		// the version, offers to send the file and lists every supported file
		const problem = S.stock?.problem || null;
		const report = S.stock?.report?.length && (S.stock.report.length > 1 || !haveStock)
			? h("details", { class: "small" }, h("summary", {}, t("flash.codec.stock_report")), h("ul", {}, S.stock.report.map((l) => h("li", {}, l)))) : null;
		const loaded = !S.stock ? null : [problem ? problemNotice(problem, { offer: S.stock.analysis }) : h("p", {}, "✓ ", loadedText), report];
		// a download link only where there is a known one; no vague pointers. The unmapped notice lists the files itself
		const download = S.radio.flash.stock_download ? h("a", { href: S.radio.flash.stock_download, target: "_blank", rel: "noopener" }, t("flash.codec.stock_download")) : null;
		const where = problem?.problem === "unmapped" ? (download ? [h("p", {}, download)] : [])
			: [h("p", {}, t("flash.codec.stock_files", { files: stockFiles() }), download ? [" ", download] : null),
				S.board.codec.sources.length > STOCK_NAMES_MAX ? h("details", { class: "small" }, h("summary", {}, t("flash.codec.stock_all")),
					h("ul", {}, S.board.codec.sources.map((n) => h("li", {}, n)))) : null];
		// the install goes on without the codec from the picked file: say what DMR voice then depends on, before writing
		const keeping = keepNote(problem, S.decision);
		const parts = [h("p", {}, t("flash.codec.lead")), openfwCodecNote(needs)].filter(Boolean);
		const viaStub = stubRoute();
		if (viaStub) {
			parts.push(h("div", { class: "notice ok" }, h("strong", {}, t("flash.f4.codec_title")),
				h("p", {}, t("flash.f4.codec_text"))));
		} else if (needs.length) {
			parts.push(h("div", { class: "notice action" }, h("strong", {}, t("flash.codec.action_title")),
				needs.length > 1 ? h("ul", {}, needs.map((n) => h("li", {}, n))) : h("p", {}, needs[0]), where, picker, loaded));
			if (!S.decision && S.now?.kind !== "rfoundry" && !openfwRecognizedNow()) parts.push(h("p", { class: "small muted" }, t("flash.codec.or_connect")));
		} else if (!S.decision) {
			parts.push(notice(err, "bad"));
		} else {
			parts.push(h("div", { class: "notice ok" }, h("strong", {}, t(haveStock && S.stock ? "flash.codec.ready_title" : "flash.codec.none_title")),
				h("p", {}, plan), codecLine ? h("p", {}, codecLine) : null, keyLine ? h("p", {}, keyLine) : null, problem ? null : loaded));
			// a file that gives no codec has its own notice, outside the "ready" one, and then what the install does instead
			if (problem) parts.push(...loaded.filter(Boolean));
			if (keeping) parts.push(h("div", { class: `notice ${keeping === "ok" ? "info" : keeping === "none" ? "bad" : "warn"}` },
				h("strong", {}, t(`flash.codec.keep_${keeping}.title`)), h("p", {}, t(`flash.codec.keep_${keeping}.text`))));
			if (S.decision.risk) parts.push(h("p", { class: "small muted" }, S.decision.riskKey ? t(S.decision.riskKey)
				: S.decision.risk[0].toUpperCase() + S.decision.risk.slice(1) + "."));
		}
		// writing the codec from the stock file anyway, or forcing a mode: always there, never in the way
		parts.push(h("details", { class: "small" }, h("summary", {}, t("flash.codec.advanced")),
			needs.length ? null : h("div", {}, h("p", {}, t("flash.codec.anyway_text")), where, picker),
			h("label", {}, t("flash.codec.force"), " ", h("select", { onchange: (e) => { S.requested = e.target.value || null; draw(); } },
				h("option", { value: "" }, t("flash.codec.force_auto")),
				h("option", { value: KEEP, selected: S.requested === KEEP }, t("flash.codec.mode.keep")),
				h("option", { value: MERGE, selected: S.requested === MERGE }, t("flash.codec.mode.merge"))))));
		parts.push(h("p", { class: "small muted" }, t("flash.codec.image", { what: fw.source, size: fw.image.length })));
		out.replaceChildren(panel(t("flash.codec.title"), ...parts));
		forward(button(t("flash.nav.to_write"), next, { primary: true, disabled: !(ready || viaStub) }));
	};
	async function useStock(f) {
		S.stock = await pickedStock(f);
		if (!S.keyFromRadio) S.key = S.keySource = null;
		draw();
	}
	out.append(h("p", { class: "muted" }, t("flash.loading")));
	draw();
	return out;
}

// ---------------------------------------------------------------------------------------------------------------
// writing through the bootloader (install and restore)

function planTable(plan) {
	return h("div", { class: "table-wrap" }, h("table", { class: "plan" },
		h("thead", {}, h("tr", {}, h("th", {}, t("flash.plan.sector")), h("th", {}, t("flash.plan.address")), h("th", {}, t("flash.plan.size")), h("th", {}, t("flash.plan.action")))),
		h("tbody", {}, plan.steps.map((st) => h("tr", {},
			h("td", {}, st.sector.index), h("td", {}, `${hex(st.sector.addr)}`), h("td", {}, `${st.sector.size / 1024} KB`),
			h("td", { class: st.action === "write" || st.action === "erase" ? "write" : st.action === "keep" ? "keep" : "" },
				st.action === "write" ? t("flash.plan.write", { content: st.content, n: st.blocks.length })
					: st.action === "erase" ? t("flash.plan.erase") : st.action === "keep" ? t("flash.plan.keep") : t("flash.plan.skip")))))));
}

// Update mode steps beside the radio's own picture (radiotop.js), with the keys to hold marked on it and named under
// it (board.toml [flash.bootloader] hold). The picture makes no claim about the LED or the screen: what a radio shows in
// its bootloader is in its steps' words, not in the data
function withPicture(steps) {
	const pic = radioPicture(S.radio, { keys: holdKeys(S.radio) });
	return pic ? h("div", { class: "radio-grid" }, steps, pic) : steps;
}

// The bootloader panel: instructions, then one button that connects and, once the radio is found, installs.
// makePlanFn returns the plan once the key is known. what: the flash log's description of this write (task, source,
// radio, firmware, variant, features, build). inline: the button sits in the panel (it is the folded alternative
// under another route), not in the nav bar.
function bootloaderPanel(title, makePlanFn, onDone, what, { inline = false } = {}) {
	const box = h("section", { class: "panel" });
	const log = logBox();
	const prog = progressBar();
	const status = h("div");
	// planKey: the key the plan was made with. A stock file picked again after this (useStock) clears S.key, and a
	// write with no key would erase the sectors and then stop at the first block, leaving no application
	let plan = null, planKey = null, transport = null, noCodecOk = false;
	const place = (btn) => (inline ? slot.replaceChildren(btn) : S.forward(btn));
	const slot = h("div", { class: "actions" });
	const draw = async () => {
		try {
			planKey = await getKey(S.board);
			plan = await makePlanFn(planKey);
		} catch (e) {
			// the stock file is what the key and the codec come from: a problem with it is explained, not just quoted
			box.replaceChildren(h("h2", {}, title), failureNotice(e, S.stock));
			return;
		}
		const fp = h("div");
		const connect = button(t("flash.write.connect"), async () => {
			try {
				transport = await connectBootloader();
				const f = await transport.fingerprint?.();
				// the original firmware has the bootloader's USB IDs: its interface strings (or the very device that
				// answered the version read) stop the write before any request
				if (stillOriginal(transport) || runsOriginal(S.board.original_version, f?.interfaces)) {
					await transport.close?.();
					transport = null;
					throw new Error(t("flash.orig.still_running"));
				}
				if (f) {
					log.add(`bootloader: ${f.string1 || "?"} / ${f.product || "?"} / serial ${f.serial || "?"} / ${f.interfaces?.[0] || ""}`);
					if (S.board.dfu_string1 && f.string1 && f.string1 !== S.board.dfu_string1) fp.append(notice(t("flash.write.unexpected", { what: f.string1 })));
				}
				status.replaceChildren(notice(t("flash.write.found"), "ok"));
				if (onWindows() && !S.fakeRadio) try { localStorage.setItem(WINUSB_STORE, "1"); } catch (e) { /* not remembered */ }
				winHelp?.replaceChildren();
				place(write);
			} catch (e) {
				status.replaceChildren(...h("div", {}, errorNotice(errorText(e)),
					onWindows() && usbSupported() ? windowsDriverHelp({ failed: true }) : null,
					e?.name === "NotFoundError" ? null : manualKitLine()).childNodes);
				winHelp?.replaceChildren();
			}
		}, { primary: true });
		const winHelp = onWindows() ? h("div", {}, windowsDriverHelp()) : null;
		const write = button(t("flash.write.go"), async () => {
			// an install that keeps a codec known to be missing: asked once more (not again on a retry), with the way back
			// to the codec step. Only a forced Keep gets here, so going back drops it: a stock file picked there is used
			if (what?.task === "install" && S.decision?.expectCodec === false && !noCodecOk) {
				const back = stepsFor()[S.step - 1] === "codec" ? () => { S.requested = null; S.step--; render(); } : null;
				if (!(await confirmNoCodec(back))) return;
				noCodecOk = true;
			}
			if (what?.task === "install" && !(await acceptVariant(variantVerdict(S, S.radio.flash.board)))) return;
			write.disabled = true;
			box.append(prog.el, log.el);
			let started = null;
			try {
				await dropSerial();
				started = flashStarted(what);
				const programMode = !!loaderProgramMode && loaderProgramMode === (S.fakeRadio || transport.device);
				await whileWriting(() => new Dfu(transport, { log: log.add }).run(plan, planKey, (d, total) => {
					if (d > 0) flashMark(started, "first_byte");
					prog.set(d, total, t("flash.write.writing"));
				}, { programMode }));
				loaderProgramMode = null;
				flashMark(started, "last_byte");
				flashFinished(started);
				log.add(t("flash.write.finished"));
				await transport.close?.();
				onDone();
			} catch (e) {
				flashFinished(started, e);
				status.replaceChildren(...h("div", {}, errorNotice(t("flash.write.failed", { error: errorText(e) })), helpLink(), manualKitLine()).childNodes);
				write.disabled = false;
				place(connect);
				connect.disabled = false;
			}
		}, { primary: true });
		place(connect);
		// through h(): the DOM's own replaceChildren writes a null as the text "null"
		box.replaceChildren(...h("div", {}, inline ? null : h("h2", {}, title),
			h("h3", {}, t("flash.write.bootloader_title")),
			withPicture(h("ol", { class: "steps" }, S.radio.flash.bootloader.map((s) => h("li", {}, tOr("flash.bootloader." + s, s))),
				h("li", {}, t("flash.write.then_connect")))),
			S.fakeRadio ? h("p", {}, button(t("flash.sim.enter_bootloader"), () => { S.fakeRadio.enterBootloader(); log.add("(simulated) radio in update mode"); }, { quiet: true })) : null,
			winHelp, inline ? slot : null, fp, status,
			h("details", { class: "small" }, h("summary", {}, t("flash.write.plan", { erase: plan.erase.length, blocks: plan.totalBlocks })), planTable(plan),
				h("pre", { class: "log" }, plan.describe().join("\n")))).childNodes);
	};
	box.append(h("p", { class: "muted" }, t("flash.loading")));
	draw();
	return box;
}

// The image a write takes: the build, verified against its manifest, with the radio's model in its image stamp
// (stamp.js, docs/spec/image-stamp.md): the model the RadioFoundry on the radio reports (an update keeps it), else
// what the update mode's identity settles, else the look card picked. A board with no look models: as it is.
function stampedImage(fw) {
	const r = stampState(S, fw);
	if (r.model) diag.note("image stamp", { model: r.model, why: r.why });
	return r.image;
}

function writeView() {
	if (!S.firmware) {	// the cable route skips the codec step, which otherwise loads it
		ensureFirmware().then(render, (e) => out.replaceChildren(errorNotice(errorText(e), { retry: render })));
		const out = h("p", { class: "muted" }, t("flash.loading"));
		return out;
	}
	const fw = S.firmware;
	const what = { task: "install", source: fw.origin || "", radio: S.board.id, firmware: String(fw.manifest.version || ""),
		variant: fw.variant || fw.manifest.variant || (fw.manifest.dev_build ? "dev" : ""), features: fw.manifest.features || "", build: fw.build || null };
	const dfu = (opts) => bootloaderPanel(t("flash.write.title"), async () => {
		// from the cable route the codec step was skipped: decide now, from what the radio reported. A decision made here
		// is made again after another stock file is picked; one from the codec step is the user's and stays
		if (!S.decision || (S.decision.inline && S.decision.stock !== S.stock))
			S.decision = { ...decideCodec(S.board, fw.manifest, { haveStock: stockGivesCodec(), haveSaved: !!S.savedCodec, savedKept: savedKept(), probe: S.now?.probe || null }), inline: true, stock: S.stock };
		let codec = [], prof = null;
		if (S.decision.mode === MERGE && S.decision.source === "saved") {
			prof = S.savedCodec.profile;
			codec = await codecSegments(prof, S.savedCodec.segments, fb());
		} else if (S.decision.mode === MERGE) ({ profile: prof, segments: codec } = await stockfw.extract(S.stock.data, S.key, fb(), fb().profiles, S.board.id));
		const plan = makePlan(S.board, segments(fw.manifest, stampedImage(fw)), S.decision.mode, codec,
			prof ? stockfw.layoutWindows(prof, fb()) : S.board.codec.windows, { vectorLast: !!S.decision.moves });
		notePlan(plan, prof);
		return plan;
	}, next, what, opts);
	if (!stubRoute()) {
		if (!shortRegister()) return dfu();
		diag.note("flash size register reads short: update mode", { flashKb: S.now.flashKb });
		return h("div", { class: "flasher" }, notice(t("flash.f4.register_short", { kb: S.now.flashKb }), "action"), dfu());
	}
	// the bootloader route stays one click away: it finishes an install the loader couldn't
	const fallback = h("details", { class: "panel" }, h("summary", {}, t("flash.f4.bootloader")));
	const fillFallback = () => fallback.replaceChildren(fallback.firstChild, ...(fallback.open ? [dfu({ inline: true })] : []));
	fallback.addEventListener("toggle", () => { if (fallback.open && fallback.children.length < 2) fillFallback(); });
	// a stock file picked in the cable route's panel: the bootloader route's plan was made from the earlier one (or none)
	const stockPicked = () => { if (fallback.children.length > 1) fillFallback(); };
	return h("div", { class: "flasher" }, stubPanel(fallback, next, what, stockPicked), fallback);
}

// The segments the loader writes: the build, and where the radio's codec moves (codecMoves) the codec too, from the copy
// read back from the radio and kept in this browser, else from the stock file (as rfoundry's stub_codec_move), placed
// where this build keeps it: the loader writes the codec's sectors whole from it (f4stub.js withCodec). Made before
// the radio is handed to the loader, so a move with no source is refused with the radio as it was. The loader erases
// sector 3 first, so a radio that stops halfway starts in its bootloader, and the bootloader route finishes the move
// from the same copy or file
async function stubSegments(fw, log) {
	const segs = segments(fw.manifest, stampedImage(fw));
	if (!codecMoves()) return segs;
	S.decision = decideCodec(S.board, fw.manifest, { haveSaved: !!S.savedCodec, savedKept: savedKept(), haveStock: stockGivesCodec(), probe: S.now.probe });
	noteDecision();
	log.add(said(S.decision.whyKey, S.decision.args));
	if (S.decision.mode !== MERGE) return segs;	// the loader refuses a plain image over the codec (f4stub.js guardCodec)
	if (S.decision.source === "saved") return withCodec(segs, await codecSegments(S.savedCodec.profile, S.savedCodec.segments, fb()), f4Board().codec);
	const { segments: codec } = await stockfw.extract(S.stock.data, await getKey(S.board), fb(), fb().profiles, S.board.id);
	return withCodec(segs, codec, f4Board().codec);
}

// Install through the STM32F4 loader on a radio running RadioFoundry (f4stub.js). fallback: the bootloader route's details,
// opened when the loader can't finish
function stubPanel(fallback, onDone, what, stockPicked = () => {}) {
	const box = h("section", { class: "panel" });
	const log = logBox();
	const prog = progressBar();
	const status = h("div");
	let stub = null;
	let segs = null;	// what the loader writes (stubSegments), made before the hand-over
	const keptFrom = new Map();	// sector index => its copy, picked after an install stopped part way (writeImage keptFrom)
	const openFallback = () => { fallback.open = true; };
	const install = async () => {
		const fw = S.firmware;
		let started = null;
		if (!(await acceptVariant(variantVerdict(S, S.radio.flash.board)))) return;
		try {
			started = flashStarted(what);
			await stub.configure();	// the radio's board record, its echo checked before any write
			prog.set(0, 1, t("flash.f4.reading"));
			// the link check before the first erase, then the one write path; a stop past the first erase carries on
			// through the same loader (keepWriting), writing only what still differs, the commit word last
			const r = await whileWriting(() => keepWriting(stub, () => stub.writeImage(f4Board().owned, segs, { keptFrom, bl2: S.radio.flash.bl2,
				// bytes in a rewritten sector that aren't the firmware's (no radio has them since the codec moved): a copy first
				onKept: async (sec) => {
					const file = `${S.board.id}_sector${sec.index}_${hex(sec.addr)}.bin`;
					if (!S.sim) download(file, sec.kept);
					log.add(t("flash.f4.kept", { sector: sec.index, file }));
				},
				progress: (done, total) => {	// bytes programmed
					if (done > 0) flashMark(started, "first_byte");
					prog.set(done, total, t("flash.write.writing"));
				} }), { log: log.add }));
			flashMark(started, "last_byte");
			prog.set(1, 1, t("flash.c7.write.verified"));
			S.stubResult = t(r.written ? "flash.f4.ok" : "flash.f4.same", r);
			log.add(S.stubResult);
			flashFinished(started);
		} catch (e) {
			flashFinished(started, e);
			// the one fact (mayBeIncomplete): the commit word as read at the start of this run, or an erase sent
			// since. Never a fresh read here, which may fail on the link that just stopped the install
			const noFirmware = stub.mayBeIncomplete();
			if (e.keptNeeded) {
				// the stopped install may have erased bytes that are not the firmware's: their saved copy, picked here,
				// puts them back; nothing is written over them without it
				const { index, addr } = e.keptNeeded;
				const file = `${S.board.id}_sector${index}_${hex(addr)}.bin`;
				status.replaceChildren(...h("div", {}, errorNotice(t("flash.f4.failed", { error: errorText(e) })),
					h("div", { class: "notice action" }, h("p", {}, t("flash.f4.kept_pick", { file })),
						filePicker(t("flash.f4.kept_pick_button"), ".bin", async (f) => {
							keptFrom.set(index, f.data);
							status.replaceChildren();
							await install();
						}))).childNodes);
				S.forward(null);
				return;
			}
			if (e.codecGuard && !noFirmware) {
				// refused before any erase: the radio leaves the loader and runs its firmware as before
				let restarted = true;
				try { await stub.restartFirmware(); } catch (err) { restarted = false; }
				try { await stub.s.close?.(); } catch (err) { /* gone */ }
				status.replaceChildren(...h("div", {}, errorNotice(t("flash.f4.failed", { error: errorText(e) })),
					h("p", {}, t(restarted ? "flash.f4.guard_restarted" : "flash.f4.guard_leave")), helpLink()).childNodes);
				S.forward(null);
				openFallback();
				return;
			}
			// The radio may have no complete firmware: the loader still runs and holds its power, so it is not
			// restarted. The radio stays on, and Try Again carries on through the same loader; the bootloader route
			// stays below for a radio that was switched off anyway
			const keepOn = () => {
				const again = button(t("flash.f4.again"), async () => {
					again.disabled = true;
					try {
						// the loader's port answers again, or comes back after a fresh enumeration (afterJump)
						await stub.reconnect();
					} catch (err) {
						// a port this page can't open without asking: one click picks it
						if (!S.fakeRadio) return repick();
						again.disabled = false;
						status.replaceChildren(notice(t("flash.f4.failed", { error: t("flash.c7.write.lost") }), "bad"),
							h("div", { class: "notice action" }, h("p", {}, h("b", {}, t("flash.stub.no_firmware_title"))), h("p", {}, t("flash.stub.no_firmware"))),
							h("p", {}, t("flash.f4.after_fail")), reportLine());
						return;
					}
					status.replaceChildren();
					return install();
				}, { primary: true });
				status.replaceChildren(...h("div", {}, errorNotice(t("flash.f4.failed", { error: errorText(e) })),
					h("div", { class: "notice action" }, h("p", {}, h("b", {}, t("flash.stub.no_firmware_title"))), h("p", {}, t("flash.stub.no_firmware"))),
					h("p", {}, t("flash.f4.after_fail")), helpLink()).childNodes);
				S.forward(again);
				openFallback();
			};
			if (noFirmware) return keepOn();
			// nothing was erased: the radio restarts from the loader and runs its firmware as before. Only a loader that
			// doesn't answer is tried again
			let restarted = false;
			try {
				await stub.restartFirmware();
				restarted = true;
			} catch (err) { /* gone: try again below */ }
			// refused: the commit word reads erased, which no step before had read
			if (!restarted && stub.mayBeIncomplete()) return keepOn();
			if (restarted) {
				try { await stub.s.close?.(); } catch (err) { /* gone */ }
				status.replaceChildren(...h("div", {}, errorNotice(t("flash.f4.failed", { error: errorText(e) })),
					h("p", {}, t("flash.f4.guard_restarted")), helpLink()).childNodes);
				S.forward(null);
				openFallback();
				return;
			}
			const again = button(t("flash.f4.again"), async () => {
				again.disabled = true;
				if (await stub.attach({ retries: 3 })) {
					status.replaceChildren();
					return install();
				}
				status.replaceChildren(notice(t("flash.f4.failed", { error: t("flash.c7.write.lost") }), "bad"), h("p", {}, t("flash.f4.guard_leave")), reportLine());
				S.forward(null);
			}, { primary: true });
			status.replaceChildren(...h("div", {}, errorNotice(t("flash.f4.failed", { error: errorText(e) })),
				h("p", {}, t("flash.f4.guard_leave")), helpLink()).childNodes);
			S.forward(again);
			openFallback();
			return;
		}
		// The install is verified: a restart whose read fails here is no failed install. Read from the radio first:
		// never a restart without firmware
		try {
			await stub.restartFirmware();
		} catch (e) {
			if (!stub.resetSent) {
				log.add(`the radio was not restarted: ${errorText(e)}`);
				S.stubResult = t("flash.stub.verified_no_restart");
			}
		}
		try { await stub.s.close?.(); } catch (e) { /* gone */ }
		onDone();
	};
	// the loader came up on a port this page can't open without asking: one click picks it
	const repick = () => {
		const pick = button(t("flash.f4.repick_button"), async () => {
			try {
				practiceStop();
				stub.s = await SerialStream.request();
				await stub.helloWithin(2000, t("flash.c7.write.lost"));
				stub.checkServes();
				stub.attached();
				status.replaceChildren();
				await install();
			} catch (err) {
				status.replaceChildren(errorNotice(t("flash.f4.enter_failed", { error: errorText(err) })));
				openFallback();
			}
		}, { primary: true });
		status.replaceChildren(notice(t("flash.f4.repick"), "action"));
		S.forward(pick);
	};
	const go = button(t("flash.f4.go"), async () => {
		go.disabled = true;
		box.append(prog.el, log.el);
		status.replaceChildren();
		try {
			segs = await stubSegments(S.firmware, log);
		} catch (e) {
			// nothing to write the codec from, or the stock file doesn't open: the radio was not touched
			status.replaceChildren(errorNotice(errorText(e)));
			go.disabled = false;
			S.forward(go);
			openFallback();
			return;
		}
		try {
			const link = await connectSerial();
			const json = await f4StubJson();
			stub = new F4Stub(link.s, { log: log.add, reopen: reopenRFoundryPort, board: f4Board() });
			S.link = null;		// the port belongs to the loader from here
			try {
				// a loader left running, found on the step before (leftLoader): taken over again, nothing handed over
				if (S.now.left) {
					await stub.takeLeftRunning();
					// as the step before read it, until writeImage reads it again: a failure in between must not send the
					// user to the power switch of a radio with no firmware
					stub.touched = !S.now.left.committed;
				} else await stub.enterFromRFoundry(f4Image(json, stub.t.key), (d, n) => prog.set(d, n, t("flash.f4.sending")), { entry: f4StubEntry(json, stub.t.key).run });
			} catch (e) {
				// RadioFoundry silent: a loader an earlier visit left running (an install that stopped part way) carries on
				if (stub.jumped || S.now.left) throw e;
				const left = await stub.takeLeftRunning().then(() => true, (err) => (err.refusal ? Promise.reject(err) : false));
				if (!left) throw e;
			}
		} catch (e) {
			if (stub?.jumped && !S.fakeRadio) return repick();
			// the port went to the loader (S.link cleared): closed here, so the next Install can open it again
			if (stub) try { await stub.s.close?.(); } catch (err) { /* gone */ }
			await dropSerial();
			status.replaceChildren(errorNotice(t("flash.f4.enter_failed", { error: errorText(e) })));
			go.disabled = false;
			S.forward(go);
			openFallback();
			return;
		}
		await install();
	}, { primary: true });
	// a move without a copy kept in this browser takes its codec from the stock file: Install waits for one that gives it
	const needStock = () => codecMoves() && !savedKept() && !stockGivesCodec();
	const stockBox = h("div");
	const useStock = async (f) => {
		S.stock = await pickedStock(f);
		if (!S.keyFromRadio) S.key = S.keySource = null;
		drawStock();
		stockPicked();
	};
	const drawStock = () => {
		go.disabled = needStock();
		if (!codecMoves() || savedKept()) return stockBox.replaceChildren();
		const picked = !S.stock ? null : S.stock.problem ? problemNotice(S.stock.problem)
			: h("p", {}, "✓ ", t("flash.codec.stock_loaded", { name: S.stock.name, what: S.stock.info.known || t("flash.codec.stock_build", { radio: S.radio.name }) }));
		stockBox.replaceChildren(h("div", { class: `notice ${needStock() ? "action" : "ok"}` }, h("strong", {}, t("flash.f4.move_stock_title")),
			h("p", {}, t(S.savedCodec ? "flash.f4.move_stock" : "flash.f4.move_stock_unread", { files: stockFiles() })),
			S.sim ? button(t("flash.sim.use_stock"), () => useStock({ name: "simulated-stock.bin", data: S.sim.stock }))
				: filePicker(t("flash.codec.stock_pick"), ".bin,.zip", useStock), picked));
	};
	drawStock();
	box.append(h("h2", {}, t("flash.f4.title")), h("p", {}, t(codecMoves() ? "flash.f4.move_text" : "flash.f4.codec_text")), stockBox,
		h("p", {}, h("b", {}, t("flash.f4.lead"))), h("p", { class: "small muted" }, t("flash.f4.safety")), status);
	S.forward(go);
	return box;
}

// ---------------------------------------------------------------------------------------------------------------
// install or update: after the write

function doneView() {
	const box = h("div", { class: "flasher" });
	const status = h("div");
	const finish = () => button(t("flash.nav.finish"), () => reset(), { primary: true });
	const check = button(t("flash.done.check"), async () => {
		check.disabled = true;
		status.replaceChildren(h("p", { class: "muted" }, t("flash.now.connecting")));
		await dropSerial();
		try {
			const link = await connectSerial();
			const p = await probe(link);
			if (!p) throw await noAnswer(link, { written: S.firmware?.manifest });
			// the loader route never touches the codec, so it is there afterwards as it was before
			const good = !(S.decision ? S.decision.expectCodec : true) || codecPresent(S.board, p.codec);
			diag.note(...crumbs.verify(p, good));
			flashMark(S.lastStarted, "verify", { ok: good, reason: good ? "" : `codec ${p.codec || "none"}` });
			S.reportResult = good ? "problem" : "failed";
			intro.replaceChildren();	// "the radio is restarting" is over: what it says now replaces it
			status.replaceChildren(h("dl", { class: "kv-list" },
				h("dt", {}, t("flash.now.firmware")), h("dd", {}, firmwareName(p)),
				h("dt", {}, t("flash.now.codec")), h("dd", {}, codecText(p.codec))),
			notice(good ? t("flash.done.ready") : t("flash.done.no_codec"), good ? "ok" : "bad"), ...(good ? [] : [helpLink(), reportLine()]));	// the DOM writes a null as "null"
			if ((S.task === "install" || S.task === "update") && !S.sim) {
				const features = new Set([...String(p.features || "").split(","), ...String(S.firmware?.manifest?.features || "").split(",")]);
				if (features.has("SATELLITE_TLE"))
					status.append(h("div", { class: "notice info" }, h("p", {}, t("flash.done.satellite_tle_offer")),
						h("div", { class: "actions" }, button(t("flash.done.satellite_tle_load"), async () => {
							await dropSerial();
							location.assign(`${HOME}tools/satellite/index.html`);
						}, { primary: true }))));
			}
			const learnedNote = await storeLearned(link);
			if (learnedNote) status.append(learnedNote);
			if (S.task === "install" || S.task === "update") await claimRange(link);
			// what the radio still needs from a person goes first, where the eye lands
			const ask = await hwoptPrompt(link);
			if (ask) status.prepend(ask);
			const channels = () => bringChannels(status, { finish });
			if (!S.backupDone) {
				S.now = { ...S.now, probe: S.now?.kind === "rfoundry" ? p : S.now?.probe, after: p,
					afterOffer: f4Board() ? await Stub.rfoundryOffer(link) : null };
				status.append(backupNow({ when: "after", onDone: channels,
					actions: (b) => S.forward([button(t("flash.nav.finish_no_backup"), channels, { quiet: true }), b]) }));
			} else {
				// the other open firmware's backup holds the whole memory chip: its data in RadioFoundry's settings area can go
				if (openfwRecognizedNow() && openfw.complete(S.openfwRead)) await prepareStorage(status);
				await channels();
			}
		} catch (e) {
			await dropSerial();
			check.disabled = false;
			// the chooser closed with no port: nothing was checked, so nothing is recorded (the next try still is). After a
			// bootloader write the radio is a device this browser hasn't been granted, so it asks once, and many close it
			if (noDeviceChosen(e)) {
				diag.note("verify: no port chosen");
				status.replaceChildren(notice(t("flash.done.pick_port", { radio: S.board.name }), "info"), serialHelp());
				return;
			}
			flashMark(S.lastStarted, "verify", { ok: false, reason: String(e?.message || e) });
			diag.note("verify failed", { kind: e?.params?.kind || null, message: String(e?.message || e).slice(0, 120) });
			S.reportResult = "failed";
			status.replaceChildren(connectError(e), connectHelp(e, "flash.done.openfw_next"), helpLink());
		}
	}, { primary: true });
	S.forward(check);
	const intro = h("div", {}, S.stubResult ? notice(S.stubResult, "ok") : null, h("p", {}, t(noScreen() ? "flash.done.lead_noscreen" : "flash.done.lead")));
	// whatever the check says: the user may know better (a radio that verifies but misbehaves)
	const quiet = h("p", { class: "small muted" }, t("report.something_wrong"), " ", reportButton());
	box.append(panel(t("flash.done.title"), intro, status, quiet));
	return box;
}

// After an install through another backend's update mode (anytoneui.js doneView): the radio, restarted into
// RadioFoundry, is backed up while its memory still holds the original firmware's data, before anything claims it
// (prepareStorage, the channels). A radio whose memory holds none goes straight on. onDone: the next step
async function backupAfterInstall(status, { onDone }) {
	try {
		const link = await connectSerial();
		const p = await probe(link);
		if (!p) throw await noAnswer(link);
		if (!S.board.debuglink_names.includes(p.board)) throw new Error(t("flash.err.wrong_board", { board: p.board, name: S.radio.name }));
		flashMark(S.lastStarted, "verify", { ok: true });
		// only a radio that answers with nothing foreign skips the backup; an unanswered query still offers one
		const st = await link.storageInfo().catch(() => null);
		if (st && st.region !== "foreign" && !st.rangeForeign) {
			await onDone();
			return;
		}
		S.now = { ...S.now, after: p, afterOffer: f4Board() ? await Stub.rfoundryOffer(link) : null };
		status.replaceChildren(backupNow({ when: "after", onDone,
			actions: (b) => S.forward([button(t("flash.nav.finish_no_backup"), onDone, { quiet: true }), b]) }));
	} catch (e) {
		await dropSerial();
		// a radio that doesn't come back after the write: only the flash log hears of it (report.js ordinary)
		if (!noDeviceChosen(e)) flashMark(S.lastStarted, "verify", { ok: false, reason: String(e?.message || e) });
		status.replaceChildren(connectError(e), helpLink());
		throw e;
	}
}

// The original firmware's channels, after an install (migrate.js): read the memory chip; if it (or this visit's
// backup, read before the settings area was claimed) holds a stock codeplug this page converts, convert it, prepare the
// settings area, write the sectors that change and read them back. With a backup from this visit that holds the
// original codeplug it runs at once; without one it waits for the user, since on some radios the write replaces the
// original bytes. Any failure stops the step and leaves the radio as RadioFoundry, without channels. An update, a move
// from another open firmware and a radio whose backup shows no stock codeplug skip it (channelsWanted). converted: a
// codeplug a backend already read and converted before the install ({image, counts, notes}, as convertStock gives it;
// anytoneui.js reads it from the original firmware's PC mode), written at once: the radio still holds its original
async function bringChannels(status, { finish, converted = null }) {
	const saved = S.backupDone ? S.backupParts?.find((x) => x.what === "spi-flash")?.data : null;
	let m;
	try {
		m = await import("./migrate.js");
	} catch (e) {
		diag.error("flash/channels load", e);
	}
	if (!m || (!converted && !m.channelsWanted({ before: nowChoice(S.now), spiSize: S.radio?.backup?.spi_size, saved }))) {
		S.forward(finish());
		return;
	}
	const box = h("div");
	const prog = progressBar();
	status.append(box);
	const say = (...x) => box.append(...x);
	// what a failure says depends on whether this visit's backup holds the original codeplug
	const failed = (key, copy, x = {}) => t(copy ? key : `${key}_no_backup`, x);
	let link, read, src = { layout: null };
	try {
		link = await connectSerial();
		// a memory chip too small for the board's flash map: RadioFoundry stores nothing there, so no channels to bring
		if ((await link.storageInfo().catch(() => null))?.region === "nomap") {
			say(notice(t("flash.channels.no_storage"), "info"));
			S.forward(finish());
			return;
		}
		box.append(prog.el);
		const reading = (d, n) => prog.set(d, n, t("flash.channels.reading"));
		// the radio's codeplug span as it is now (no further than its memory chip reaches), for the sectors that change;
		// the stock codeplug from the backup if this visit took one (migrate.js stockSource)
		read = await link.cpsDump(1, 0, Math.min(m.readSpan(null), await link.flashSize() || Infinity), { progress: reading });
		if (!read.complete) throw new Error(`memory chip read stopped at ${read.data.length}`);
		src = converted ? { layout: "converted", from: "backup" } : m.stockSource(read.data, saved);
		// the stock tables reach past RadioFoundry's codeplug span on some families
		if (src.from === "radio" && src.layout && m.readSpan(src.layout) > read.data.length) {
			const more = await link.cpsDump(1, read.data.length, m.readSpan(src.layout) - read.data.length, { progress: reading });
			if (!more.complete) throw new Error("memory chip read stopped past the codeplug span");
			const all = new Uint8Array(read.data.length + more.data.length);
			all.set(read.data);
			all.set(more.data, read.data.length);
			src = m.stockSource(all, null);
		}
	} catch (e) {
		diag.error("flash/channels read", e);
		prog.el.remove();
		say(notice(failed("flash.channels.read_failed", !!converted || !!m.savedStock(saved)), "bad"), reportLine());
		S.forward(finish());
		return;
	}
	prog.el.remove();
	const { layout } = src;
	const copy = src.from === "backup";
	diag.note("channels", { layout, from: src.from, read: read.data.length });
	if (!layout) {
		S.forward(finish());
		return;
	}
	let conv = converted;
	try {
		conv ||= m.convertStock(src.bytes, layout);
	} catch (e) {
		diag.error("flash/channels convert", e);
		say(notice(failed("flash.channels.convert_failed", copy), "bad"), reportLine());
		S.forward(finish());
		return;
	}
	const counts = (c) => t("flash.channels.counts", c);
	const notes = conv.notes.length ? h("ul", { class: "small" }, conv.notes.map((x) => h("li", {}, t(`editor.qdmr.note.${x.code}`, { n: x.n })))) : "";
	diag.note("channels converted", { layout, ...conv.counts, notes: conv.notes.map((x) => `${x.code}:${x.n}`).join(" ") });
	if (!conv.counts.channels) {
		say(notice(t("flash.channels.none"), "info"));
		S.forward(finish());
		return;
	}
	const run = async () => {
		S.forward(null);
		box.replaceChildren(prog.el);
		try {
			const radio = read.data.subarray(0, m.readSpan(null));
			const sectors = m.migrationSectors(conv.image, radio, S.board?.protect);
			const { refused, back } = await whileWriting(async () => {
				await prepareStorage(box);	// the radio refuses every codeplug write until its settings area is RadioFoundry's
				const refused = await writeCodeplug(link, sectors, (d, n) => prog.set(d, n, t("flash.channels.writing")));
				// the span the first read took: a memory chip smaller than the codeplug span ends the read early
				const back = await link.cpsDump(1, 0, radio.length, { progress: (d, n) => prog.set(d, n, t("flash.channels.checking")) });
				return { refused, back };
			});
			const check = m.checkMigration(sectors, back.data, conv.counts);
			prog.el.remove();
			diag.note("channels written", { sectors: sectors.length, refused: refused.length, differ: check.differ.length, have: check.have });
			if (refused.length || !back.complete || !check.ok) {
				S.reportResult = "problem";
				say(notice(failed("flash.channels.check_failed", copy, { want: counts(conv.counts), have: check.have ? counts(check.have) : "?" }), "bad"),
					reportLine());
			} else say(notice(t("flash.channels.done", { counts: counts(conv.counts) }), "ok"), notes);
		} catch (e) {
			diag.error("flash/channels write", e);
			prog.el.remove();
			S.reportResult = "problem";
			say(notice(failed("flash.channels.write_failed", copy), "bad"), connectError(e), reportLine());
		}
		S.forward(finish());
	};
	if (copy) return run();
	// no backup: the user decides, knowing the original codeplug is not saved anywhere
	say(h("p", {}, t("flash.channels.found", { counts: counts(conv.counts) })), notes, notice(t("flash.channels.no_backup"), "warn"));
	S.forward([button(t("flash.nav.finish_no_channels"), () => reset(), { quiet: true }),
		button(t("flash.channels.go"), run, { primary: true })]);
}

// ---------------------------------------------------------------------------------------------------------------
// backup task

function backupView() {
	const box = h("div", { class: "flasher" });
	const status = h("div");
	// the step asks what the radio runs, as the install does; each choice is a different way to read the radio
	const choices = ["rfoundry", ...(openfw.supported(S.board) ? ["openfw"] : []), "stock", "unknown"];
	const choose = (id) => () => {
		S.backupPick = id;
		S.now = id === "openfw" ? nowFor("openfw") : null;
		status.replaceChildren();
		draw();
	};
	const connect = button(t("flash.backup.connect"), async () => {
		try {
			const link = await connectSerial();
			const p = await probe(link);
			if (!p) throw await noAnswer(link);
			if (!S.board.debuglink_names.includes(p.board)) throw new Error(t("flash.err.wrong_board", { board: p.board, name: S.radio.name }));
			S.now = await rfoundryNow(link, p);
			status.replaceChildren(h("dl", { class: "kv-list" }, h("dt", {}, t("flash.now.firmware")), h("dd", {}, firmwareName(p)),
				h("dt", {}, t("flash.now.codec")), h("dd", {}, p.codec || "?")),
			h("details", { class: "small" }, h("summary", {}, t("flash.backup.add_stock")),
				filePicker(t("flash.codec.stock_pick"), ".bin,.zip", async (f) => { S.stock = await pickedStock(f); })),
			backupNow({ when: "task", actions: (b) => S.forward(b),
				onDone: () => S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true })) }));
		} catch (e) {
			await dropSerial();
			if (openfwRecognized(e, status, () => { S.backupPick = "openfw"; draw(); })) return;
			status.replaceChildren(connectError(e), connectHelp(e, "flash.backup.openfw_next"));
		}
	}, { primary: true });
	const finish = () => S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true }));
	const draw = () => {
		const pick = S.backupPick || null;
		const opts = h("div", { class: "choice-grid" }, choices.map((id) =>
			h("button", { class: "choice", type: "button", "aria-pressed": String(pick === id), onclick: choose(id) },
				h("strong", {}, t(`flash.now.${id}`)), h("span", { class: "small muted" }, t(`flash.backup.from.${id}_text`)))));
		let detail = null;
		if (pick === "rfoundry") {
			detail = h("div", {}, h("p", {}, t("flash.backup.task_lead")), status);
			// Connect is the step's action until the radio answers; then the backup's own run button takes its place
			if (S.now?.kind !== "rfoundry") S.forward(connect);
		} else if (pick === "openfw") {
			// the install's own backup of another open firmware (openfwBackupNow); done, only Finish is left
			detail = h("div", {}, openfwDetail({ draw, check: connectOpenfw, setRun: (b) => S.forward(b) }), status);
			if (!openfwRecognizedNow()) S.forward(null);
			else if (S.backupDone) finish();
		} else {
			detail = pick ? notice(t("flash.backup.stock_none"), "info") : null;
			S.forward(null);
		}
		box.replaceChildren(panel(t("flash.backup.task_title", { name: S.radio.name }), opts, detail));
	};
	// "Check the Radio" on another open firmware: a probe that answers with its CPS is what openfwRecognized takes
	async function connectOpenfw() {
		status.replaceChildren(h("p", { class: "muted" }, t("flash.now.connecting")));
		try {
			const link = await connectSerial();
			const p = await probe(link);
			if (!p) throw await noAnswer(link);
			// the debug link answered: this is RadioFoundry, not another open firmware
			await dropSerial();
			status.replaceChildren(notice(t("flash.backup.is_rfoundry"), "info"));
		} catch (e) {
			await dropSerial();
			if (openfwRecognized(e, status, draw)) return;
			status.replaceChildren(connectError(e), serialHelp());
		}
	}
	draw();
	return box;
}

// ---------------------------------------------------------------------------------------------------------------
// restart task: a radio left in an update mode. A radio whose backend has a loader to leave draws its own step
// (c7000ui.js restartView); for the others the page has no loader to talk to, so it says how to power-cycle

function restartView() {
	S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true }));
	return panel(t("flash.restart.title", { name: S.radio.name }), h("p", {}, t(noScreen() ? "flash.restart.manual_noscreen" : "flash.restart.manual")), notice(t(offKey(S.radio)), "info"));
}

// ---------------------------------------------------------------------------------------------------------------
// restore task

// A radio whose backend restores from the original firmware file (vendorRestore) takes that file here too: a .bin,
// or a zip without the backup's backup.json (bundleFolder)
function bundleView() {
	const status = h("div");
	const vendor = S.radio && backend().vendorRestore;
	return panel(t("flash.restore.title"), h("p", {}, t(vendor ? "flash.restore.lead_or_file" : "flash.restore.lead", { radio: S.radio?.name })),
		filePicker(t(vendor ? "flash.restore.pick_or_file" : "flash.restore.pick"), vendor ? ".zip,.bin" : ".zip", async (f) => {
			try {
				const files = await unzip(f.data).catch(() => null);
				if (!files || bundleFolder(files) === null) {
					if (vendor) return await vendorRestoreFile(f, status);
					return await notABackup(f, files, status);
				}
				S.bundle = await openBundle(f.data);
				const r = S.data.radios.find((x) => x.id === S.bundle.meta.radio.board);
				if (!r) throw new Error(t("flash.err.unknown_board", { board: S.bundle.meta.radio.board }));
				selectRadio(r);
				const st = S.bundle.parts.get("stock-firmware");
				// the stock file the install used, identified as a picked file is (any build of this radio restores)
				if (st) S.stock = await pickedStock({ name: "stock-firmware.bin", data: st.data });
				next();
			} catch (e) {
				status.replaceChildren(failureNotice(e, vendor ? f : null));
			}
		}), status);
}

// A file that isn't a backup, picked before any radio was chosen (OPENDIGITALRADIO-12, -1S: a backup's unpacked files,
// a codeplug, the manufacturer's firmware zip). An original firmware file of one radio whose backend restores from it
// goes on as if that radio had been chosen; anything else is named, with what to select instead. What was picked goes
// into the trail, which before said only that it wasn't a backup
async function notABackup(f, files, status) {
	const what = notBundle(f.name, f.data, files);
	let radios = [];
	if (what.kind === "other" || /^stock-firmware/.test(what.file || "")) {
		const opened = await openVendorFile(f.name, f.data, fb(), null);
		const boards = new Set(opened.files.map((x) => x.match.board).filter(Boolean));
		radios = S.data.radios.filter((r) => boards.has(r.flash.board));
	}
	diag.note("restore file", { name: f.name, size: f.data.length, zip: files ? files.size : null, kind: what.kind, radios: radios.map((r) => r.id).join(",") || null });
	if (radios.length === 1 && backendOf(radios[0]).vendorRestore) {
		selectRadio(radios[0]);
		return vendorRestoreFile(f, status);
	}
	const key = radios.length ? "flash.restore.err.firmware" : `flash.restore.err.${what.kind}`;
	const e = new Error(t(key, { file: f.name, radio: radios.map((r) => r.name).join(", ") }));
	e.key = key;
	status.replaceChildren(errorNotice(errorText(e)));
}

// The original firmware file for the restore: any build for this radio does (no codec is taken from it). Anything
// else is explained as on the install's codec step, with the same offer to send the file
async function vendorRestoreFile(f, status) {
	const boardId = S.radio.flash.board;
	const opened = await openVendorFile(f.name, f.data, fb(), boardId);
	S.vendorPick = { picked: { name: f.name, size: f.data.length, sha256: await sha256(f.data) }, opened, decision: "restore" };
	const problem = pickProblem(opened, boardId, { need: "key" });
	// the restore's file is a pick like the codec's: logged with what the page made of it, or why it was refused
	diag.note(...crumbs.filePicked(S.vendorPick.picked, opened.best || { problem, why: whyNot(opened) }));
	if (problem) return status.replaceChildren(problemNotice(problem, { offer: analysisCandidate(opened, fb(), boardId), boardId }));
	S.bundle = backend().vendorRestore(S.radio, opened.best, fb());
	next();
}

function restoreView() {
	const b = S.bundle, meta = b.meta;
	const box = h("div", { class: "flasher" });
	const avail = targets(b);
	if (!S.restoreTarget) S.restoreTarget = avail.includes(S.restoreHint) ? S.restoreHint : avail[0] || null;
	const summary = h("dl", { class: "kv-list" },
		h("dt", {}, t("flash.now.board")), h("dd", {}, meta.radio.name),
		h("dt", {}, t("flash.restore.taken")), h("dd", {}, localTime(meta.created)),
		meta.radio.chip ? [h("dt", {}, t("flash.now.uid")), h("dd", {}, meta.radio.chip.uid)] : null,
		h("dt", {}, t("flash.restore.fw_now")), h("dd", {}, describeFirmware(meta.firmware_now)),
		meta.firmware_before ? [h("dt", {}, t("flash.restore.fw_before")), h("dd", {}, describeFirmware(meta.firmware_before))] : null,
		h("dt", {}, t("flash.restore.parts")), h("dd", {}, partNames(b.parts)));
	// a backup taken on another open firmware can put that firmware back; no other bundle offers it
	const choices = h("div", { class: "choice-grid" }, ["rfoundry", "codeplug", "stock", ...(avail.includes("openfw") ? ["openfw"] : [])].map((tg) =>
		h("button", { class: "choice", type: "button", disabled: !avail.includes(tg), "aria-pressed": String(S.restoreTarget === tg),
			onclick: () => { S.restoreTarget = tg; render(); } },
		h("strong", {}, t(`flash.restore.to_${tg}`)), h("span", { class: "small muted" }, t(`flash.restore.to_${tg}_text`)))));
	const parts = [panel(t("flash.restore.what"), summary, choices)];
	// the stock file: the application to write back, or (any target) where the bootloader key comes from
	if (S.restoreTarget === "codeplug") parts.push(afterRestore());
	else if (S.restoreTarget && !stockForRadio(S.stock) && (S.restoreTarget === "stock" || (!S.sim && !S.key && !savedKey(S.board))))
		parts.push(panel(t("flash.codec.stock_title"), h("p", {}, t("flash.restore.stock_needed")), stockPickProblem(),
			filePicker(t("flash.codec.stock_pick"), ".bin,.zip", async (f) => { S.stock = await pickedStock(f); render(); })));
	else if (S.restoreTarget) {
		parts.push(bootloaderPanel(t("flash.restore.write_title"), async (key) =>
			(S.restoreTarget === "rfoundry" || S.restoreTarget === "openfw" ? planInternal(b, S.board) : planStock(S.stock.data, key, S.board, fb())), () => {
			if (S.fakeRadio && S.restoreTarget === "stock") S.fakeRadio.running = "stock";
			if (S.fakeRadio && S.restoreTarget === "openfw") S.fakeRadio.running = "openfw";
			box.append(afterRestore());
		}, { task: "restore", source: S.restoreTarget, radio: S.board.id,
			firmware: S.restoreTarget === "stock" ? "stock" : describeFirmware(meta.firmware_now) }));
	}
	box.append(...parts);
	return box;
}

function afterRestore() {
	// the other open firmware is back; the memory chip was not written (restore.js): its own programming software can
	// write its channels back
	if (S.restoreTarget === "openfw") {
		S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true }));
		return panel(t("flash.restore.done_openfw_title"), h("p", {}, t("flash.restore.done_openfw")));
	}
	if (S.restoreTarget === "stock") {
		S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true }));
		return panel(t("flash.restore.done_stock_title"), h("p", {}, t("flash.restore.done_stock")),
			notice(t("flash.restore.spi_note"), "info"));
	}
	// a backup without the memory chip has no channels to put back: the firmware was the whole restore
	if (!S.bundle.parts.get("spi-flash")) {
		S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true }));
		return panel(t("flash.restore.done_fw_title"), h("p", {}, t("flash.restore.done_fw")));
	}
	if (codeplugLayout(S.bundle) !== "openfw") {
		S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true }));
		return panel(t("flash.restore.done_fw_title"), h("p", {}, t("flash.restore.done_fw_only")),
			notice(t("flash.restore.codeplug_not_rfoundry"), "info"));
	}
	const status = h("div");
	const prog = progressBar();
	const go = button(t("flash.restore.codeplug_go"), async () => {
		go.disabled = true;
		status.replaceChildren(prog.el);
		try {
			await dropSerial();
			const link = await connectSerial();
			const spi = S.bundle.parts.get("spi-flash");
			const now = await link.cpsDump(1, 0, Math.min(spi.data.length, 0x120000), { progress: (d, n) => prog.set(d, n, t("flash.restore.comparing")) });
			const sectors = codeplugSectors(spi.data, now.data, S.board?.protect);
			const refused = await whileWriting(async () => {
				await prepareStorage(status);	// the radio refuses every codeplug write until its settings area is RadioFoundry's
				return writeCodeplug(link, sectors, (d, n) => prog.set(d, n, t("flash.restore.writing_codeplug")));
			});
			status.append(notice(refused.length ? t("flash.restore.codeplug_refused", { n: refused.length, total: sectors.length })
				: t("flash.restore.codeplug_done", { n: sectors.length }), refused.length ? "" : "ok"));
			S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true }));
		} catch (e) {
			status.append(connectError(e), serialHelp());
			go.disabled = false;
		}
	}, { primary: true });
	S.forward(go);
	return panel(t("flash.restore.codeplug_title"), h("p", {}, t("flash.restore.codeplug_lead")), status);
}

// ---------------------------------------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------------------------------------
// help: a radio that isn't right after an install. One question at a time, every answer a click, ending in a way
// back: install again, the user's backup, or the original firmware. The page never writes the part of the radio that
// starts update mode (the STM32 radios' bootloader sectors, the HR_C7000's boot ROM and bootloader), so a radio can
// always be put back, and every step says so: someone whose radio just went dark is scared it's ruined.

const symptomKey = (id) => (id === "dark" && noScreen() ? "dark_noscreen" : id);
const SYMPTOMS = ["dark", "stuck", "stopped", "novoice", "channels", "revert"];
// "iap": a white, backlit screen and a solid red LED at every power-on. Only for a radio whose backend has a way back
// through an update mode the radio stays in when its application is incomplete (recovery.extra, stuck); it is listed
// after the dark screen it is mistaken for
const symptoms = () => (backend().recovery.extra?.(S.radio, fb()).some((x) => x.stuck) ? ["dark", "iap", ...SYMPTOMS.slice(1)] : SYMPTOMS);

// From a failure: the radio is known, so the page asks what's wrong right away
function startHelp() {
	dropSerial();
	S.task = "help";
	S.step = S.radio ? 1 : 0;
	S.help = null;
	S.recovering = false;
	render();
	app.scrollIntoView({ behavior: "smooth", block: "start" });
}

// Under every failure: troubleshooting, and the bug report
function helpLink() {
	return h("div", {}, h("p", { class: "help-link" }, t("flash.help.link_lead"), " ",
		h("a", { href: "#", onclick: (e) => { e.preventDefault(); startHelp(); } }, t("flash.help.link"))), reportLine());
}

// What a bug report says about the flasher: no names, callsigns or IDs (automatic error reports carry it too)
// The USB device in use (adapter.js): on the trail, as a tag on error reports, in the flash log and problem reports
function useAdapter(a) {
	if (!a) {
		// a port without USB ids (the "all ports" choice) after a cable: no stale chip, no stale CH340 banner
		if (S.adapter) {
			S.adapter = null;
			setAdapter(null);
			diag.note("adapter none (no USB ids)");
		}
		return;
	}
	if (S.adapter && adapter.describe(S.adapter) === adapter.describe(a)) return;
	S.adapter = a;
	setAdapter(a);
	diag.note(`adapter ${adapter.describe(a)}`);
}

// The codec decision and why, on the trail (decide.js); err: why there is none
function noteDecision(err = null) {
	diag.note(...crumbs.decision(S.decision, { err, stock: !!S.stock?.data, saved: S.savedCodec?.from || null }));
}

// What the write erases and writes, for the trail and the problem report
function notePlan(p, prof = null) {
	const [line] = crumbs.plan(p, prof);
	S.planText = line.replace(/^write plan /, "");
	diag.note(line);
}

// For a problem report (report.js, problemreport.js): what the page decided and the files involved, by hash only
function reportMeta() {
	const file = (role, name, data, sha, id) => (data ? { role, name: String(name || "").slice(0, 200), len: data.length, sha256: sha || undefined, id: id || undefined } : null);
	const files = [
		file("stock", S.stock?.name, S.stock?.data, S.stock?.info?.sha, S.stock ? logId(S.stock) : null),
		file("readout", "internal-flash.bin", S.readoutBytes, S.readout?.sha256, S.readout?.id),
		file("backup", S.lastBackup?.name, S.lastBackup?.data, null, null),
	].filter(Boolean);
	const last = diag.lastError();
	return {
		tool: "web", tool_version: S.data?.site?.version || S.data?.site?.git || "", board: S.board?.id || S.radio?.id || "", task: S.task || "",
		step: String(stepsFor()?.[S.step] ?? S.step ?? ""), flash_id: S.lastFlashId || undefined, adapter: S.adapter || undefined,
		// no step's verdict and no error: the user reports on their own, e.g. a page that stopped answering
		result: S.reportResult || (last ? "failed" : "problem"), error: last ? `${last.stage}: ${last.message}` : undefined,
		decisions: { codec_mode: S.decision?.mode || "", codec_source: S.decision ? S.decision.source || "stock" : "", key_source: S.keySource || "",
			plan: (S.planText || "").slice(0, 300), files },
	};
}

// The files the user can attach to a problem report, all checked: the vendor file picked, the internal flash read, the
// backup the page made
function reportAttachments() {
	const out = [];
	if (S.picked?.data) out.push({ name: S.picked.name, kind: "stock", size: S.picked.data.length, checked: true,
		label: t("report.attach_stock", { name: S.picked.name }), data: () => S.picked.data });
	if (S.readoutBytes) out.push({ name: "internal-flash.bin", kind: "readout", size: S.readoutBytes.length, checked: true,
		label: t("report.attach_readout"), data: () => S.readoutBytes });
	// the program memory read through a stock build the page had not loaded its stub through before (c7000ui.js)
	if (S.stockRead?.data) out.push({ name: S.stockRead.name, kind: "stock", size: S.stockRead.data.length, checked: true,
		label: t("report.attach_stock_read", { name: S.stockRead.name }), data: () => S.stockRead.data });
	if (S.lastBackup?.data) out.push({ name: S.lastBackup.name, kind: "backup", size: S.lastBackup.data.length, checked: true,
		label: t("report.attach_backup", { name: S.lastBackup.name }), data: () => S.lastBackup.data });
	return out;
}

function reportContext() {
	const p = S.now?.probe;
	return {
		adapter: S.adapter ? adapter.describe(S.adapter) : null,
		task: S.task, step: stepsFor()?.[S.step] ?? S.step, radio: S.radio?.id || null, board: S.board?.id || null, sim: !!S.sim,
		version: versionNow() || null, build: S.data ? channelNow() : null,
		firmware: S.firmware ? { source: S.firmware.source, version: S.firmware.manifest?.version, git: S.firmware.manifest?.git } : null,
		now: S.now ? { kind: S.now.kind, openfw: !!S.now.openfw, version: S.now.version || null, board: p?.board, git: p?.git, features: p?.features, codec: p?.codec } : null,
		// the vendor file picked and what was found in it (names, sizes, hashes; never its bytes): enough to tell a wrong
		// radio's file, a build without a codec map or a fault in the page apart from the report alone
		vendor_file: vendorContext({ boardId: S.board?.id || null, ...(S.vendorPick || {}), keySource: S.keySource,
			decision: S.decision ? { mode: S.decision.mode, source: S.decision.source || null } : S.vendorPick?.decision || null }),
	};
}

function reassure() {
	return h("div", { class: "notice ok calm" }, h("p", {}, h("b", {}, t("flash.help.calm_title"))), h("p", {}, t("flash.help.calm_text")));
}

// One card per answer; picking one moves on
function answers(items, pick, chosen = null) {
	return h("div", { class: `choice-grid${items.length % 3 === 0 ? " three" : ""}` }, items.map(([id, title, text]) =>
		h("button", { class: "choice", type: "button", "aria-pressed": String(chosen === id), onclick: () => pick(id) },
			h("strong", {}, title), text ? h("span", { class: "small muted" }, text) : null)));
}

// A symptom's title and text; the update-mode one describes the screen, in the radio's own form (recovery.iapSuffix)
function symptomText(id) {
	const k = id === "iap" ? `${id}${backend().recovery.iapSuffix?.(S.radio) || ""}` : symptomKey(id);
	return [t(`flash.help.s.${k}`), t(`flash.help.s.${k}_text`)];
}

function symptomView() {
	S.forward(null);
	return h("div", { class: "flasher" }, reassure(),
		panel(t("flash.help.symptom_title"), answers(symptoms().map((id) => [id, ...symptomText(id)]),
			(id) => { S.help = { symptom: id, stage: id === "dark" ? "battery" : id === "iap" ? "fix" : ["stuck", "stopped"].includes(id) ? backend().recovery.first : "fix" }; next(); })));
}

function recoverView() {
	const st = S.help;
	const go = (stage, more = {}) => { S.help = { ...st, ...more, stage }; render(); };
	S.forward(null);
	let body;
	if (st.stage === "battery") {
		body = panel(t("flash.help.battery_title"), h("p", {}, t("flash.help.battery_text")),
			answers([["ok", t("flash.help.works_now")], ["no", t(noScreen() ? "flash.help.still_dark_noscreen" : "flash.help.still_dark")]], (a) => go(a === "ok" ? "fixed" : backend().recovery.first)));
	} else if (st.stage === "updatemode") body = updateModeCheck(go);
	else if (st.stage === "nohope") body = noResponse(go);
	else if (st.stage === "fix") body = fixChooser(st, go);
	else if (st.stage === "stock") body = stockRecovery(go);
	else if (st.stage === "fixed") {
		S.forward(button(t("flash.nav.finish"), () => reset(), { primary: true }));
		return h("div", { class: "flasher" }, panel(t(st.how === "stock" ? "flash.help.stock_done_title" : "flash.help.fixed_title"),
			h("p", {}, t(st.how === "stock" ? "flash.help.stock_done_text" : "flash.help.fixed_text"))));
	}
	// Once the radio answered, the fix chooser says so itself
	return h("div", { class: "flasher" }, st.fine && st.stage !== "stock" ? null : reassure(), body);
}

// STM32 radios: put it in update mode and let the page find it there. A radio that answers is fine.
function updateModeCheck(go) {
	const status = h("div");
	const giveUp = button(t("flash.help.no_response"), () => go("nohope"), { quiet: true });
	const check = button(t("flash.help.um_check"), async () => {
		status.replaceChildren(h("p", { class: "muted" }, t("flash.now.connecting")));
		try {
			S.dfuReady = await connectBootloader();
			go("fix", { fine: true });
		} catch (e) {
			status.replaceChildren(notice(t("flash.help.um_not_found"), "bad"),
				h("ul", {}, h("li", {}, t("flash.help.hint_battery")), h("li", {}, t("flash.help.hint_cable")), h("li", {}, t("flash.help.hint_keys"))),
				onWindows() && usbSupported() ? windowsDriverHelp({ failed: true }) : "");
		}
	}, { primary: true });
	S.forward([giveUp, check]);
	return panel(t("flash.help.um_title"), h("p", {}, t("flash.help.um_lead")),
		withPicture(h("ol", { class: "steps" }, S.radio.flash.bootloader.map((x) => h("li", {}, tOr("flash.bootloader." + x, x))), h("li", {}, t("flash.help.um_then")))),
		S.fakeRadio ? h("p", {}, button(t("flash.sim.enter_bootloader"), () => S.fakeRadio.enterBootloader(), { quiet: true })) : null, status);
}

function noResponse(go) {
	const repo = S.data.site.repo;
	S.forward(button(t("flash.help.try_again"), () => go(backend().recovery.first), { primary: true }));
	return panel(t("flash.help.nohope_title"), h("p", {}, t("flash.help.nohope_lead")),
		h("ol", { class: "steps" }, h("li", {}, t("flash.help.nohope_battery")), h("li", {}, t("flash.help.hint_cable")),
			h("li", {}, t("flash.help.nohope_port")), h("li", {}, t("flash.help.nohope_again"))),
		repo ? h("p", {}, t("flash.help.ask"), " ", h("a", { href: `${repo}/issues`, target: "_blank", rel: "noopener" }, t("flash.help.ask_link"))) : null);
}

// The ways back, each saying what it needs. Picking one and pressing Continue starts it.
function fixChooser(st, go) {
	const rec = backend().recovery;
	const files = S.board?.codec?.sources?.join(", ") || "";
	const opts = {
		again: [t("flash.help.fix.again"), t("flash.help.fix.again_text")],
		codec: [t("flash.help.fix.codec"), t("flash.help.fix.codec_text", { files })],
		backup: [t("flash.help.fix.backup"), t(st.symptom === "channels" ? "flash.help.fix.backup_channels" : "flash.help.fix.backup_text")],
		stock: [t("flash.help.fix.stock"), t(rec.stockText, { files })],
	};
	// a backend's own ways back (the DB25-D's update mode) come after the reinstall
	const extra = rec.extra?.(S.radio, fb()) || [];
	for (const x of extra) opts[x.id] = [t(x.title), t(x.text)];
	let order = { novoice: ["codec", "backup", "stock"], channels: ["backup"], revert: ["backup", "stock"],
		iap: ["updatemode", "backup"] }[st.symptom]
		|| ["again", ...extra.map((x) => x.id), "backup", "stock"];
	// a radio the page can't back up has no backup to go back to (board.toml [flash] backup, both "none")
	const noBackups = S.radio?.backup?.stock === "none" && S.radio?.backup?.rfoundry === "none";
	if (noBackups && order.some((id) => id !== "backup")) order = order.filter((id) => id !== "backup");
	const start = () => {
		const pick = st.pick;
		const own = extra.find((x) => x.id === pick);
		if (pick === "stock" && rec.stock === "file") return go("stock");
		if (pick === "again" || pick === "codec" || own) {
			S.task = "install";
			S.recovering = true;
			S.step = 0;
			S.now = { kind: "unknown" };
			S.requested = pick === "codec" ? MERGE : S.board.keep_codec_supported ? KEEP : null;
			own?.prepare();
		} else {
			S.task = "restore";
			S.step = 0;
			S.restoreHint = pick === "backup" ? (st.symptom === "channels" ? "codeplug" : "rfoundry") : "stock";
		}
		render();
	};
	S.forward(button(t("flash.help.continue"), start, { primary: true, disabled: !st.pick }));
	return panel(t(st.fine ? "flash.help.fine_title" : "flash.help.fix_title"),
		st.symptom === "iap" ? stuckInUpdateMode() : st.fine ? h("p", {}, t("flash.help.fine_text")) : rec.reach ? h("p", {}, t(noScreen() && rec.reach === "flash.help.c7_reach" ? "flash.help.c7_reach_noscreen" : rec.reach)) : null,
		answers(order.map((id) => [id, ...opts[id]]), (id) => go("fix", { pick: id }), st.pick));
}

// A radio that shows a white screen and a red LED at every power-on is in the vendor update mode because its application
// is missing or incomplete: say so, and how to get into update mode if the radio is not showing it
function stuckInUpdateMode() {
	return h("div", {}, h("p", {}, t("flash.help.iap_cause")), h("p", {}, t("flash.help.iap_nokeys")),
		h("p", { class: "small" }, t("flash.help.iap_enter")),
		withPicture(h("ol", { class: "steps small" }, S.radio.flash.bootloader.map((x) => h("li", {}, tOr("flash.bootloader." + x, x))))),
		h("p", { class: "small muted" }, t("flash.help.iap_original")));
}

// The board's supported stock files as a short text: their names when there are a few, else how many there are and
// their versions (the codec page lists every name under it)
const STOCK_NAMES_MAX = 6;
function stockFiles() {
	const names = S.board.codec.sources;
	if (names.length <= STOCK_NAMES_MAX) return names.join(", ");
	const versions = [...new Set(Object.values(fb().profiles).filter((p) => p.board === S.board.id)
		.map((p) => p.version.match(/\d+\.\d+/)?.[0]).filter(Boolean))].sort((a, b) => parseFloat(a) - parseFloat(b));
	return t("flash.codec.stock_versions", { n: names.length, versions: versions.join(", ") });
}

// A picked stock file that can't restore the original firmware (not this radio's, not a vendor file, damaged): why,
// and what each file in the pick is
function stockPickProblem() {
	if (!S.stock || stockForRadio(S.stock)) return null;
	const p = S.stock.keyProblem || { problem: "not-vendor", file: S.stock.name };
	return h("div", {}, problemNotice(p, { offer: S.stock.analysis }), S.stock.report?.length
		? h("details", { class: "small" }, h("summary", {}, t("flash.codec.stock_report")), h("ul", {}, S.stock.report.map((l) => h("li", {}, l)))) : null);
}

// STM32 radios back on their original firmware, from the owner's stock file, through update mode (no backup needed).
// Any build of this radio does, mapped or not: the bootloader key and the application come from it, not the codec
function stockRecovery(go) {
	if (!stockForRadio(S.stock)) {
		const picker = S.sim ? button(t("flash.sim.use_stock"), async () => { S.stock = { name: "simulated-stock.bin", data: S.sim.stock, info: await stockfw.identify(S.sim.stock, fb()) }; render(); })
			: filePicker(t("flash.codec.stock_pick"), ".bin,.zip", async (f) => { S.stock = await pickedStock(f); render(); });
		const where = S.radio.flash.stock_download ? h("a", { href: S.radio.flash.stock_download, target: "_blank", rel: "noopener" }, t("flash.codec.stock_download")) : null;
		return panel(t("flash.help.stock_title"), h("p", {}, t("flash.help.stock_need", { radio: S.radio.name, files: stockFiles() }), " ", where),
			stockPickProblem(), picker);
	}
	return bootloaderPanel(t("flash.help.stock_title"), async (key) => planStock(S.stock.data, key, S.board, fb()), () => {
		if (S.fakeRadio) S.fakeRadio.running = "stock";
		go("fixed", { how: "stock" });
	}, { task: "restore", source: "stock", radio: S.board.id, firmware: "stock" });
}

// practice mode (#sim...): a problem report is answered in the page, nothing sent, also before the simulation is up
const SIM_HASH = /(?:^#|&)sim(?:=|&|$)/;

// ---------------------------------------------------------------------------------------------------------------
// the manual install kit (manual.js): in place of a step this browser can't run, and under a failed install

// The stock file the kit carries: the one picked for the codec (the inner vendor file of a zip), or the file the C7000
// codec step took; none when it gave no codec
function kitStock() {
	if (S.stock?.data && !S.stock.problem) return { name: S.stock.name, data: S.stock.data };
	const best = S.vendorPick?.opened?.best;
	return best?.match?.kind === "codec" && !S.vendorPick.problem ? { name: best.path.split("/").pop(), data: best.data } : null;
}

const kitArgs = () => ({ radio: S.radio, board: S.board, firmware: S.firmware, stock: kitStock(), site: S.data.site, root: ROOT,
	url: new URL(ROOT || "./", location.href).href });

// Under a failed install (also c7000ui.js): the kit, for a radio rfoundry installs. Never in practice mode, whose image
// is random bytes
function manualKitLine() {
	return S.sim || !S.radio ? null : kitLine(kitArgs);
}

function kitView(api) {
	const out = h("div", { class: "flasher" });
	const draw = () => {
		const { el, action } = kitPanel(kitArgs, api, { pickStock: async (f) => { S.stock = await pickedStock(f); draw(); } });
		out.replaceChildren(el);
		S.forward(action);
	};
	draw();
	return out;
}

// ---------------------------------------------------------------------------------------------------------------

async function main() {
	showBetaNotice();	// before the data loads: the first thing a visitor reads, once per session
	initReporting({ tool: "flasher", context: reportContext, attachments: reportAttachments, backend: { api: API, meta: reportMeta, practice: () => !!S.sim || SIM_HASH.test(location.hash) } });
	if (!FLASH_LOG) document.getElementById("flash-log-off")?.replaceWith(t("flash.log.is_off"));
	// the privacy contact is put together here, so address scrapers don't find it in the page or the repository
	const mail = ["tseuqer-ycavirp-rdo", "moc.relwofrecneps"].map((x) => [...x].reverse().join("")).join("@");
	const a = document.getElementById("privacy-mail");
	if (a) { a.href = `mailto:${mail}`; a.textContent = mail; }
	try {
		S.data = await loadData();
	} catch (e) {
		diag.error("load data", e);
		app.replaceChildren(notice(t("flash.err.load"), "bad"), reportLine());
		return;
	}
	pickFromLink();
	const backendCtx = { S, next, render, reset, helpLink, useVariantBoard, bringChannels, backupAfterInstall, backupView, dropSerial, stepsFor, manualKitLine, fb, flashStarted, flashFinished, flashMark, noteReadout, errorText,
		analysisOffer, problemNotice, failureNotice, useAdapter,
		toSecond, stepName: () => stepsFor()[S.step], whileWriting, stubJson: () => fetch(`${ROOT}data/c7000-stub.json`).then((r) => r.json()) };
	c7ui.init(backendCtx);
	atui.init(backendCtx);
	// #sim=<board>[-stock|-romfail|-slowcable|-deafcable|-openfw|-openfw-nocodec|-left][-bstock]: that board, running RadioFoundry, its stock firmware or another
	// open firmware (a board the page backs up from one: openfw.js; -nocodec: one without the codec, for the stock-file
	// fallback); -romfail: an HR_C7000 radio on stock firmware whose boot ROM refuses the load, for the factory update
	// mode; -slowcable: one on a cable too slow for the boot ROM's answer window, which the answer sent ahead gets through;
	// -deafcable: one on a cable that carries the radio's data but none of the page's; -left: an STM32 radio whose install
	// stopped part way with the loader still running, as a reload or a new tab meets it; #sim: the first
	// radio on stock firmware. -bstock: a second receiver behind it (flash.second) still on its original firmware
	const simAsk = location.hash.match(/(?:^#|&)sim(?:=(\w+?)(-stock|-romfail|-slowcable|-deafcable|-openfw(?:-nocodec)?|-left)?(-bstock)?)?(?:&|$)/);
	// a board that is an image of another radio's hardware variant has no card: its radio's, simulating that variant
	const simVariant = simAsk?.[1] && !S.data.radios.some((r) => r.id === simAsk[1]) ? S.data.radios.find((r) => r.variant_boards?.some((x) => x.id === simAsk[1])) : null;
	const simRadio = simAsk && (simAsk[1] ? S.data.radios.find((r) => r.id === simAsk[1]) || simVariant : S.data.radios[0]);
	const simOpen = !!simAsk?.[2]?.startsWith("-openfw") && openfw.supported(S.data.fb.boards[simRadio?.flash.board]);
	const simLeft = simAsk?.[2] === "-left";
	const simStock = !!simAsk && (!simAsk[1] || (!!simAsk[2] && !simOpen && !simLeft));
	if (simRadio && c7ui.isC7000(simRadio, S.data.fb)) {
		// on its cable: stock firmware (a stock console answers if the board has one), or RadioFoundry with the stub hand-over
		const board = simRadio.id;
		const sim = await c7000Simulation(S.data.fb.c7000, board, 7000, simRadio);
		// a second receiver behind RadioFoundry on it (flash.second): its own flash, with its own codec build
		const second = simRadio.flash.second;
		const simB = second ? await c7000Simulation(sim.c, second.board, 7001) : null;
		S.sim = { fb: { ...S.data.fb, c7000: (simB || sim).c }, radio: simRadio.id };
		// -slowcable: the radio's own 48 ms window, and a cable that takes 80 ms
		const slow = simAsk[2] === "-slowcable";
		S.fakeC7 = new FakeC7000({ progmem: sim.progmem, speed: 8, stubEntry: true, romWindow: slow ? 48 : 600,
			faults: { silentAfterReset: true, romNak: simAsk[2] === "-romfail", slowCable: slow ? 80 : 0, deafCable: simAsk[2] === "-deafcable" },
			...fakeC7000Options(simRadio, S.data.fb), ...(simB ? { rx2: { progmem: simB.progmem, stock: !!simAsk[3] || simStock } } : {}) });
		if (!simStock) {
			const img = randomBytes(rng(98), 180 * 1024);
			img.set(new TextEncoder().encode("RadioFoundry"), 0x1000);
			S.fakeC7.progmem.set(img, sim.c.app_start);
			S.fakeC7.progmem.set(slotBytes(sim.c, board, await locateCodec(lowPart(sim.c, sim.progmem), sim.c, board)), sim.c.boards[board].slot[0]);
		}
		S.fakeC7.powerOn();
	} else if (simRadio?.flash.backend === "anytone-update") {
		// the update mode backend has no profile for simulation() to read: it makes its own simulated radio
		// (fakeanytone.js, in anytoneui.js) on the first connect. RadioFoundry running on it answers the Update's
		// connect with the board's name (the variant's, #sim=<board>) and nothing more: the update goes through the update mode
		S.sim = { fb: S.data.fb, radio: simRadio.id, board: simVariant ? simAsk[1] : null };
		S.fakeVersion = new FakeVersionRadio(S.data.fb.boards[simVariant ? simAsk[1] : simRadio.flash.board].debuglink_names[0]);
	} else if (simRadio) {
		S.sim = { ...(await simulation(S.data.fb, simRadio.id)), radio: simRadio.id };
		S.fakeRadio = new FakeRadio(S.sim, { state: simOpen ? "openfw" : simStock ? "stock" : "rfoundry", spiSize: 0x400000,
			openfw: { codec: simAsk[2] !== "-openfw-nocodec" } });
		await S.fakeRadio.ready;
		if (simLeft) S.fakeRadio.leaveLoaderRunning();
		// a smaller SPI flash keeps the simulated backup quick
		simRadio.backup = { ...simRadio.backup, spi_size: 0x400000 };
	}
	S.backupParts = [];
	// #radio=<id>, or <id>-<look id> for one of its looks
	const m = location.hash.match(/radio=(\w+)(?:-(\w+))?/);
	const r = m && S.data.radios.find((x) => x.id === m[1]);
	const look = r && m[2] && r.looks?.some((lk) => lk.id === m[2]) ? m[2] : null;
	// #update: the Update task (the Codeplug Editor's Update Firmware button)
	if (/(?:^#|&)update(?:&|$)/.test(location.hash)) {
		S.task = "update";
		S.step = 0;
	} else if (r && available(r, "install")) {
		S.task = "install";
		selectRadio(r, look);
		S.step = S.openedAt = 1;
	}
	render();
}

main();

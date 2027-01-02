// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Update task's build decision (flasher/update.js): which build a radio runs, from the VERSION keys of current
// firmware or the features= list of older firmware, and the build its update installs. Run with site/tests/run.sh, or:
// node --test site/tests/

import { test } from "node:test";
import assert from "node:assert/strict";

import { PRESET_SINCE, START_KEEP, addedPacks, currentBuild, dropPresetPacks, planUpdate, releaseOf, sameVariant } from "../static/js/flasher/update.js";
import { Selection } from "../static/js/flasher/select.js";
import { START_SINCE, startKnownAt } from "../static/js/flasher/langsuggest.js";
import { hasTime, knownAt, variantThen } from "../static/js/flasher/switchsince.js";
import { readFileSync } from "node:fs";
import { openPage } from "./flasherpage.mjs";

const FIXTURES = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
// The radios and their hardware variants' boards, as the page reads them
const BOARDS = JSON.parse(readFileSync(`${FIXTURES}/radios.json`, "utf8")).radios.flatMap((r) => [r, ...(r.variant_boards || [])]);

// A radio with five switches: B needs A; NEW came in the second release
const FEATURES = ["A", "B", "C", "D", "NEW"].map((name) => ({ name, needs: name === "B" ? { all: ["A"], any: [] } : { all: [], any: [] } }));
const RADIO = { id: "r1", unsupported: [], not_written: [], required: [],
	config: { full: ["A", "B", "C", "NEW"], amateur: ["A", "C"] } };
const REPORTED = ["A", "B", "C", "NEW"];	// D is never named in features=
const rel = (version, git, git_time, variant, features) => ({ board: "r1", version, git, git_time, variant, features: features.join(",") });
const RELEASES = [
	rel("v26.9", "aaaa111", 1000, "full", ["A", "B", "C"]), rel("v26.9", "aaaa111", 1000, "amateur", ["A", "C"]),
	rel("v26.10", "bbbb222", 2000, "full", ["A", "B", "C", "NEW"]), rel("v26.10", "bbbb222", 2000, "amateur", ["A", "C"]),
];
const sel = () => new Selection(RADIO, FEATURES, [{ id: "full" }, { id: "amateur" }]);
const probe = (version, features = "") => ({ git: version.git, features, version });

test("the release a build came from: its commit's, else the newest one before it", () => {
	assert.deepEqual(releaseOf(probe({ git: "aaaa111" }), RELEASES).map((e) => e.variant), ["full", "amateur"]);
	assert.equal(releaseOf(probe({ git: "aaaa111-dirty" }), RELEASES)[0].version, "v26.9");
	assert.equal(releaseOf(probe({ git: "cccc333", git_time: "1500" }), RELEASES)[0].version, "v26.9");
	assert.deepEqual(releaseOf(probe({ git: "cccc333", git_time: "500" }), RELEASES), []);
});

test("a preset build updates to the same preset; its new features come with it", () => {
	const cur = currentBuild(probe({ git: "aaaa111", preset: "full", off: "D" }), RADIO, RELEASES, REPORTED);
	assert.equal(cur.kind, "preset");
	const s = sel();
	const plan = planUpdate(cur, s);
	assert.deepEqual(plan, { preset: "full", added: ["NEW"], needed: [], dropped: [], ready: true, startAsk: [], optional: [], unsure: [] });
	assert.deepEqual([...s.on].sort(), ["A", "B", "C", "NEW"]);
	// the amateur preset gained nothing
	const am = planUpdate(currentBuild(probe({ git: "aaaa111", preset: "amateur", off: "B,D,NEW" }), RADIO, RELEASES, REPORTED), s);
	assert.deepEqual(am.added, []);
	assert.equal(s.matches(), "amateur");
});

// releases whose manifests list what they have off (tools/release.py): every switch they knew
const WITH_OFF = RELEASES.map((e) => ({ ...e, off: ["A", "B", "C", "D", ...(e.version === "v26.10" ? ["NEW"] : [])]
	.filter((n) => !e.features.split(",").includes(n)).join(",") }));

test("a custom build keeps its switches; the features added since follow Full, with nothing to decide", () => {
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "C" }), RADIO, WITH_OFF, REPORTED);
	assert.equal(cur.kind, "custom");
	const s = sel(), plan = planUpdate(cur, s);
	assert.deepEqual([plan.preset, plan.added, plan.ready], [null, ["NEW"], true]);
	assert.deepEqual([...s.on].sort(), ["A", "B", "D", "NEW"]);	// D was on: it isn't in off
	// NEW left out of Full: off in the custom build too
	const radio = { ...RADIO, config: { full: ["A", "B", "C"], amateur: ["A", "C"] } };
	const s2 = new Selection(radio, FEATURES, [{ id: "full" }, { id: "amateur" }]);
	assert.deepEqual(planUpdate(currentBuild(probe({ git: "aaaa111", preset: "custom", off: "C" }), radio, WITH_OFF, REPORTED), s2).added, []);
	assert.deepEqual([...s2.on].sort(), ["A", "B", "D"]);
});

test("a new feature never turns on one a custom build has off", () => {
	// M needs N, both new; P, new too, needs Y, which the build has off
	const F = (name, all = []) => ({ name, needs: { all, any: [] } });
	const radio = { ...RADIO, config: { full: ["M", "N", "P", "Y", "Z"] } };
	const rels = [{ board: "r1", version: "v1", git: "aaaa111", git_time: 1, variant: "full", features: "Y,Z", off: "" }];
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "Y" }), radio, rels, ["Y", "Z"]);
	assert.equal(cur.kind, "custom");
	for (const feats of [[F("M", ["N"]), F("N"), F("P", ["Y"]), F("Y"), F("Z")], [F("N"), F("M", ["N"]), F("Y"), F("P", ["Y"]), F("Z")]]) {
		const s = new Selection(radio, feats, [{ id: "full" }]), plan = planUpdate(cur, s);
		assert.deepEqual([...s.on].sort(), ["M", "N", "Z"]);
		assert.deepEqual([[...plan.added].sort(), plan.needed], [["M", "N"], []]);
	}
});

test("a start-language switch added since is off: the radio keeps its language", () => {
	const feats = [...FEATURES, { name: "LANG_DEFAULT_ES", needs: { all: [], any: [] } }];
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "C" }), RADIO, WITH_OFF, REPORTED);
	const s = new Selection(RADIO, feats, [{ id: "full" }, { id: "amateur" }]);
	planUpdate(cur, s);
	assert.ok(!s.on.has("LANG_DEFAULT_ES"));
});

// Without releases (none made yet) nothing counts as new: a start switch the radio's off= doesn't name is on only when
// its build could have had it (langsuggest.js START_SINCE), else every radio came up in the newest language
test("without releases, a start switch newer than the radio's build stays off; one it could have had is kept", () => {
	const starts = ["ES", "IT", "ZH", "FR"].flatMap((c) => [`LANG_${c}`, `LANG_DEFAULT_${c}`]);
	const feats = [...FEATURES, ...starts.map((name) => ({ name, needs: { all: name.startsWith("LANG_DEFAULT_") ? [`LANG_${name.slice(13)}`] : [], any: [] } }))];
	const s = () => new Selection(RADIO, feats, [{ id: "full" }, { id: "amateur" }]);
	// built between Chinese (#365) and French (#346), English: off= names the switches it knew, not French's
	const english = currentBuild(probe({ git: "dddd444", git_time: "1794500000", preset: "custom",
		off: "D,LANG_IT,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_IT,LANG_DEFAULT_ZH" }), RADIO, [], REPORTED);
	let sel = s();
	planUpdate(english, sel);
	assert.ok(!sel.on.has("LANG_DEFAULT_FR") && !sel.on.has("LANG_DEFAULT_ZH") && !sel.on.has("LANG_DEFAULT_ES"));
	// built before Chinese, starting in Spanish: Spanish kept, Chinese and French off
	const spanish = currentBuild(probe({ git: "cccc333", git_time: "1794000000", preset: "custom",
		off: "D,LANG_IT,LANG_DEFAULT_IT" }), RADIO, [], REPORTED);
	sel = s();
	planUpdate(spanish, sel);
	assert.ok(sel.on.has("LANG_DEFAULT_ES") && !sel.on.has("LANG_DEFAULT_ZH") && !sel.on.has("LANG_DEFAULT_FR"));
	// built after French, starting in French: kept
	const french = currentBuild(probe({ git: "eeee555", git_time: "1794900000", preset: "custom",
		off: "D,LANG_IT,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_IT,LANG_DEFAULT_ZH" }), RADIO, [], REPORTED);
	sel = s();
	planUpdate(french, sel);
	assert.ok(sel.on.has("LANG_DEFAULT_FR") && sel.on.has("LANG_FR"));
	// no git_time: no start switch the off= list leaves out is taken as on
	const unknown = currentBuild(probe({ git: "ffff666", preset: "custom", off: "D" }), RADIO, [], REPORTED);
	sel = s();
	planUpdate(unknown, sel);
	assert.ok(starts.filter((n) => n.startsWith("LANG_DEFAULT_")).every((n) => !sel.on.has(n)));
});

// A build made after a language's merge but before the next release: the release doesn't know its start switch, the
// build did (git_time), and off= leaving it out means it was on
test("with releases, a start switch newer than the release but not the build is kept", () => {
	const starts = ["ES", "IT", "ZH", "FR"].flatMap((c) => [`LANG_${c}`, `LANG_DEFAULT_${c}`]);
	const feats = [...FEATURES, ...starts.map((name) => ({ name, needs: { all: name.startsWith("LANG_DEFAULT_") ? [`LANG_${name.slice(13)}`] : [], any: [] } }))];
	const s = () => new Selection(RADIO, feats, [{ id: "full" }, { id: "amateur" }]);
	const knew = "LANG_ES,LANG_IT,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_IT,LANG_DEFAULT_ZH";
	// custom, starting in French
	const custom = currentBuild(probe({ git: "eeee555", git_time: "1794900000", preset: "custom", off: `C,${knew}` }), RADIO, WITH_OFF, REPORTED);
	assert.equal(custom.kind, "custom");
	let sel = s();
	planUpdate(custom, sel);
	assert.ok(sel.on.has("LANG_DEFAULT_FR") && sel.on.has("LANG_FR"));
	// equal to Full, starting in French
	const full = currentBuild(probe({ git: "eeee555", git_time: "1794900000", preset: "custom", off: `D,${knew}` }), RADIO, WITH_OFF, REPORTED);
	assert.equal(full.preset, "full");
	sel = s();
	planUpdate(full, sel);
	assert.ok(sel.on.has("LANG_DEFAULT_FR") && sel.on.has("LANG_FR"));
	// the same off= from before French: English stays
	const older = currentBuild(probe({ git: "dddd444", git_time: "1794500000", preset: "custom", off: `C,${knew}` }), RADIO, WITH_OFF, REPORTED);
	sel = s();
	planUpdate(older, sel);
	assert.ok(!sel.on.has("LANG_DEFAULT_FR"));
});

// A start switch without its merge time would never be kept: radios built to start in it would switch to English
test("every start-language switch in config/features.mk has its START_SINCE", () => {
	const mk = readFileSync(new URL("../../config/features.mk", import.meta.url), "utf8");
	const names = [...new Set([...mk.matchAll(/^CONFIG_(LANG_DEFAULT_[A-Z]{2,3})\b/gm)].map((m) => m[1]))];
	assert.ok(names.length > 0);
	assert.deepEqual(names.filter((n) => START_SINCE[n] === undefined), []);
});

// A switch's time is never later than its merge: a build made between the two would read as older than the switch. The
// merge isn't known before it happens, but it is never before this check runs, so a time in the future is always wrong
test("no switch's time in switchsince.js or START_SINCE lies in the future", () => {
	const mk = readFileSync(new URL("../../config/features.mk", import.meta.url), "utf8");
	const names = [...new Set([...mk.matchAll(/^CONFIG_([A-Z0-9_]+)\s*[?:]?=/gm)].map((m) => m[1]))].filter(hasTime);
	assert.ok(names.length > 100);
	const now = knownAt(names, Math.floor(Date.now() / 1000));
	assert.deepEqual(names.filter((n) => !now.has(n)), []);
	// a board's own times (board.toml [switches])
	const ids = JSON.parse(readFileSync(`${FIXTURES}/variants.json`, "utf8")).variants.map((v) => v.id);
	for (const { id, unsupported, not_written, switches: { since = {}, variants = [] } } of BOARDS) {
		for (const [n, times] of Object.entries(since)) {
			assert.ok(hasTime(n) && times.length && times.at(-1) <= Date.now() / 1000, `${id} ${n}`);
			assert.ok(times.every((t, i) => !i || t > times[i - 1]), `${id} ${n}: oldest first`);
			// ending with a loss, but the board has it: an update would drop it without a word
			assert.ok(times.length % 2 || unsupported.includes(n) || not_written.includes(n), `${id} ${n}: no time for when it came back`);
		}
		for (const c of variants) {
			const list = [...(c.joined || []), ...(c.left || [])];
			assert.ok(c.at <= Date.now() / 1000 && list.length && list.every(hasTime) && c.ids.every((v) => ids.includes(v)), `${id} ${list}`);
		}
		assert.deepEqual(variants.map((c) => c.at), variants.map((c) => c.at).sort((x, y) => y - x), `${id}: newest first`);
	}
});

// A switch without its time reads as newer than every build, so an update could turn it on, or leave it out, against the user
test("every feature switch in config/features.mk has its time in switchsince.js", () => {
	const mk = readFileSync(new URL("../../config/features.mk", import.meta.url), "utf8");
	const names = [...new Set([...mk.matchAll(/^CONFIG_([A-Z0-9_]+)\s*[?:]?=/gm)].map((m) => m[1]))];
	// the ones make derives from others aren't features, so off= never names them
	const matrix = JSON.parse(readFileSync(`${FIXTURES}/features.json`, "utf8")).features.map((f) => f.name);
	const asked = names.filter((n) => matrix.includes(n));
	assert.ok(asked.length > 100);
	assert.deepEqual(asked.filter((n) => !hasTime(n)), []);
});

test("from a release without off lists, a switch on in no variant reads as new, unless features= names it", () => {
	const on = (features) => {
		const s = sel();
		planUpdate(currentBuild(probe({ git: "aaaa111", preset: "custom", off: "C" }, features), RADIO, RELEASES, REPORTED), s);
		return [...s.on].sort();
	};
	assert.deepEqual(on("A,B"), ["A", "B", "NEW"]);
	assert.deepEqual(on("A,B,D"), ["A", "B", "D", "NEW"]);
});

test("an off= name that is no longer a switch (folded in, always on now) is passed over, not built", () => {
	for (const preset of ["full", "custom"]) {
		const cur = currentBuild(probe({ git: "aaaa111", preset, off: preset === "full" ? "D,GONE" : "C,GONE" }), RADIO, WITH_OFF, REPORTED);
		const s = sel();
		const plan = planUpdate(cur, s);
		assert.equal(plan.ready, true);
		assert.ok(![...plan.added, ...plan.needed, ...plan.dropped].includes("GONE"));
		assert.ok(!s.on.has("GONE"));
	}
});

test("a build the service called custom that equals a variant is that variant", () => {
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "B,D" }), RADIO, RELEASES, REPORTED);
	assert.deepEqual([cur.kind, cur.preset], ["preset", "amateur"]);
});

test("a custom build from before every release adds nothing (nothing is known to be new)", () => {
	const cur = currentBuild(probe({ git: "dead000", git_time: "10", preset: "custom", off: "C" }), RADIO, RELEASES, REPORTED);
	const plan = planUpdate(cur, sel());
	assert.deepEqual([plan.added, plan.ready], [[], true]);
});

test("older firmware: a features= list that fits one variant is that preset, else unknown with the closest", () => {
	const old = (features) => currentBuild(probe({ git: "aaaa111" }, features), RADIO, RELEASES, REPORTED);
	assert.deepEqual([old("A,B,C").kind, old("A,B,C").preset], ["preset", "full"]);
	assert.deepEqual([old("A,C").kind, old("A,C").preset], ["preset", "amateur"]);
	const odd = old("A,B");
	assert.deepEqual([odd.kind, odd.guess], ["unknown", "full"]);
	const s = sel();
	assert.deepEqual(planUpdate(odd, s), { preset: null, added: [], needed: [], dropped: [], ready: true, startAsk: [], optional: [], unsure: [] });
	assert.equal(s.matches(), "full");
	// a derived name features= carries (DMR_DATA_CORE) is no switch: it doesn't count against a variant
	assert.deepEqual([old("A,B,C,DMR_DATA_CORE").kind, old("A,B,C,DMR_DATA_CORE").preset], ["preset", "full"]);
});

test("a custom build equal to a variant, from releases with off lists", () => {
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "D" }), RADIO, WITH_OFF, REPORTED);
	assert.deepEqual([cur.kind, cur.preset], ["preset", "full"]);
});

test("a variant built to start in another language is still that variant, and its update keeps the language", () => {
	const feats = [...FEATURES, { name: "LANG_DEFAULT_ES", needs: { all: [], any: [] } }];
	const off = (variant, list) => ({ ...rel("v26.9", "aaaa111", 1000, variant, list[0]), off: list[1].join(",") });
	const releases = [off("full", [["A", "B", "C"], ["D", "LANG_DEFAULT_ES"]]), off("amateur", [["A", "C"], ["B", "D", "LANG_DEFAULT_ES"]])];
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "D" }), RADIO, releases, REPORTED);
	assert.deepEqual([cur.kind, cur.preset, cur.start], ["preset", "full", ["LANG_DEFAULT_ES"]]);
	const s = new Selection(RADIO, feats, [{ id: "full" }, { id: "amateur" }]);
	assert.equal(planUpdate(cur, s).preset, "full");
	assert.ok(s.on.has("LANG_DEFAULT_ES"));
});

test("a custom build's update leaves off a switch whose needs the radio can't have", () => {
	// REQ came after the radio's build and needs NET, which the radio can't have: on, the build would fail
	const feats = [...FEATURES, { name: "NET", needs: { all: [], any: [] } }, { name: "REQ", needs: { all: ["NET"], any: [] } }];
	const radio = { ...RADIO, unsupported: ["NET"] };
	const s = new Selection(radio, feats, [{ id: "full" }, { id: "amateur" }]);
	assert.equal(s.supported("REQ"), false);
	const cur = currentBuild(probe({ git: "bbbb222", preset: "custom", off: "B,D" }), radio, RELEASES, REPORTED);
	planUpdate(cur, s);
	assert.equal(s.on.has("REQ"), false);
	s.set("REQ", true);
	assert.equal(s.on.has("REQ"), false);
});

test("a switch that needs any of several is offered while one of them is", () => {
	const feats = [{ name: "X", needs: { all: [], any: [] } }, { name: "Y", needs: { all: [], any: [] } },
		{ name: "Z", needs: { all: [], any: ["X", "Y"] } }];
	const s = (unsupported) => new Selection({ ...RADIO, unsupported, config: { full: [] } }, feats, [{ id: "full" }]);
	assert.equal(s(["X"]).supported("Z"), true);
	assert.equal(s(["X", "Y"]).supported("Z"), false);
});

test("a custom build's update turns on a new switch that a feature it keeps now needs", () => {
	// since the radio's build, X needs the new switch Y: Y comes on with X, in Full or not
	const F = (name, all = []) => ({ name, needs: { all, any: [] } });
	const radio = { ...RADIO, config: { full: ["X", "Y", "Z"] } };
	const rels = [{ board: "r1", version: "v1", git: "aaaa111", git_time: 1, variant: "full", features: "X,Z" }];
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "Z" }), radio, rels, ["X", "Y", "Z"]);
	assert.equal(cur.kind, "custom");
	for (const full of [["X", "Y", "Z"], ["X", "Z"]]) {
		const s = new Selection({ ...radio, config: { full } }, [F("X", ["Y"]), F("Y"), F("Z")], [{ id: "full" }]);
		assert.deepEqual(planUpdate(cur, s), { preset: null, added: ["Y"], needed: [], dropped: [], ready: true, startAsk: [], optional: [], unsure: [] });
		assert.deepEqual([...s.on].sort(), ["X", "Y"]);
	}
});

test("a custom build's update turns on a switch the build had off when a feature it keeps now needs it", () => {
	const F = (name, all = []) => ({ name, needs: { all, any: [] } });
	const radio = { ...RADIO, config: { full: ["W", "X", "Z"] } };
	const rels = [{ board: "r1", version: "v1", git: "aaaa111", git_time: 1, variant: "full", features: "W,X,Z" }];
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "W,Z" }), radio, rels, ["W", "X", "Z"]);
	const s = new Selection(radio, [F("W"), F("X", ["W"]), F("Z")], [{ id: "full" }]);
	assert.deepEqual(planUpdate(cur, s), { preset: null, added: [], needed: ["W"], dropped: [], ready: true, startAsk: [], optional: [], unsure: [] });
	assert.deepEqual([...s.on].sort(), ["W", "X"]);
});

test("a custom build's feature this release can't build on the radio is dropped and said", () => {
	// since the radio's build, X needs U, which the radio can't have: X goes, with what blocks it
	const F = (name, all = []) => ({ name, needs: { all, any: [] } });
	const radio = { ...RADIO, unsupported: ["U"], config: { full: ["X", "Z"] } };
	const rels = [{ board: "r1", version: "v1", git: "aaaa111", git_time: 1, variant: "full", features: "X,Z", off: "" }];
	const cur = currentBuild(probe({ git: "aaaa111", preset: "custom", off: "Z" }), radio, rels, ["X", "Z"]);
	const s = new Selection(radio, [F("U"), F("X", ["U"]), F("Z")], [{ id: "full" }]);
	const plan = planUpdate(cur, s);
	assert.deepEqual(plan.dropped, [{ name: "X", blockers: ["U"] }]);
	assert.equal(plan.ready, true);
	assert.deepEqual([...s.on], []);
	// a switch the radio never could have (off= leaves it out) isn't one the build had on
	assert.ok(!plan.dropped.some((d) => d.name === "U"));
});

test("what blocks a switch is named down to what the radio can't have", () => {
	const F = (name, all = []) => ({ name, needs: { all, any: [] } });
	const s = new Selection({ ...RADIO, unsupported: ["U"], config: { full: [] } }, [F("U"), F("M", ["U"]), F("X", ["M"]), F("Z")], [{ id: "full" }]);
	assert.deepEqual(s.blockers("X"), ["U"]);
	assert.deepEqual(s.blockers("U"), ["U"]);
	assert.deepEqual(s.blockers("Z"), []);
});

test("a need already found unbuildable stays unbuildable on another path", () => {
	// B needs D or E; E needs D; D needs U, which the radio can't have: neither path works
	const F = (name, all = [], any = []) => ({ name, needs: { all, any } });
	const s = new Selection({ ...RADIO, unsupported: ["U"], config: { full: [] } },
		[F("U"), F("D", ["U"]), F("E", ["D"]), F("B", [], ["D", "E"])], [{ id: "full" }]);
	assert.equal(s.supported("B"), false);
	s.set("B", true);
	assert.deepEqual([...s.on], []);
});

// The build service's record of a radio's build (GET /v1/builds/match) and VERSION start=: a variant stays that
// variant, and the start language stays as the radio has it
const LANGS = ["ES", "FR"].flatMap((c) => [{ name: `LANG_${c}`, needs: { all: [], any: [] } },
	{ name: `LANG_DEFAULT_${c}`, needs: { all: [`LANG_${c}`], any: [] } }]);
const LFEATS = [...FEATURES, ...LANGS];
const LRADIO = { ...RADIO, config: { full: ["A", "B", "C", "NEW", "LANG_ES"], amateur: ["A", "C", "LANG_ES"] } };
const lsel = () => new Selection(LRADIO, LFEATS, [{ id: "full" }, { id: "amateur" }]);
const svc = (off, version = {}) => probe({ git: "dddd444", git_time: "1794900000", preset: "custom", off, ...version });

test("a variant is a variant whatever its languages", () => {
	const full = ["A", "B", "C", "LANG_ES"];
	assert.ok(sameVariant(full, full));
	assert.ok(sameVariant([...full, "LANG_DEFAULT_ES"], full));
	assert.ok(sameVariant([...full, "LANG_FR", "LANG_DEFAULT_FR"], full));
	assert.ok(sameVariant([...full, "LANG_FR"], full));
	assert.ok(sameVariant(["A", "B", "C"], full));
	assert.ok(!sameVariant(["A", "B", "LANG_ES"], full));
});

test("a Full build from the service updates as Full with its new features, nothing outside Full turned on", () => {
	// built before NEW and the French pack existed: neither in off=, neither in the record
	const cur = currentBuild(svc("D,LANG_DEFAULT_ES"), LRADIO, [], REPORTED, { features: ["A", "B", "C", "LANG_ES"], from_update: false });
	assert.deepEqual([cur.kind, cur.preset], ["preset", "full"]);
	const s = lsel();
	const plan = planUpdate(cur, s);
	assert.deepEqual([plan.preset, plan.added, plan.ready], ["full", ["NEW"], true]);
	assert.deepEqual([...s.on].sort(), ["A", "B", "C", "LANG_ES", "NEW"]);
});

test("a Full build in Spanish stays Full in Spanish", () => {
	const cur = currentBuild(svc("D"), LRADIO, [], REPORTED, { features: ["A", "B", "C", "LANG_ES", "LANG_DEFAULT_ES"], from_update: false });
	assert.deepEqual([cur.kind, cur.preset, cur.start], ["preset", "full", ["LANG_DEFAULT_ES"]]);
	const s = lsel();
	assert.ok(planUpdate(cur, s).ready);
	assert.ok(s.on.has("LANG_DEFAULT_ES") && !s.on.has("LANG_DEFAULT_FR"));
});

test("firmware that says its variant and start language keeps both", () => {
	const cur = currentBuild(probe({ git: "eeee555", preset: "amateur", off: "B,D", start: "fr" }), LRADIO, [], REPORTED);
	assert.deepEqual([cur.kind, cur.preset, cur.start], ["preset", "amateur", ["LANG_DEFAULT_FR"]]);
	const s = lsel();
	planUpdate(cur, s);
	assert.deepEqual([...s.on].sort(), ["A", "C", "LANG_DEFAULT_FR", "LANG_ES", "LANG_FR"]);
	const en = currentBuild(probe({ git: "eeee555", preset: "full", off: "D", start: "en" }), LRADIO, [], REPORTED);
	const s2 = lsel();
	planUpdate(en, s2);
	assert.ok(![...s2.on].some((n) => n.startsWith("LANG_DEFAULT_")));
});

test("a Full build an Update turned French by mistake: Full again, the user picks the language", () => {
	const cur = currentBuild(svc("D,LANG_DEFAULT_ES"), LRADIO, [], REPORTED,
		{ features: ["A", "B", "C", "NEW", "LANG_ES", "LANG_FR", "LANG_DEFAULT_FR"], from_update: true });
	assert.deepEqual([cur.kind, cur.preset, cur.startAsk], ["preset", "full", ["LANG_DEFAULT_FR"]]);
	let s = lsel();
	let plan = planUpdate(cur, s);
	assert.deepEqual([plan.startAsk, plan.ready], [["LANG_DEFAULT_FR"], false]);
	s = lsel();
	plan = planUpdate(cur, s, { [START_KEEP]: false });
	assert.ok(plan.ready);
	assert.deepEqual([...s.on].sort(), ["A", "B", "C", "LANG_ES", "NEW"]);
	s = lsel();
	planUpdate(cur, s, { [START_KEEP]: true });
	assert.ok(s.on.has("LANG_DEFAULT_FR") && s.on.has("LANG_FR"));
	// firmware that says start= is never asked
	const told = currentBuild(svc("D,LANG_DEFAULT_ES", { start: "fr" }), LRADIO, [], REPORTED,
		{ features: ["A", "B", "C", "NEW", "LANG_ES", "LANG_FR", "LANG_DEFAULT_FR"], from_update: true });
	assert.equal(told.startAsk, undefined);
});

test("a custom service build keeps its switches and takes the new ones Full includes", () => {
	// Full without C, built before NEW and the French pack, which Full leaves out
	const cur = currentBuild(svc("C,D,LANG_DEFAULT_ES"), LRADIO, [], REPORTED, { features: ["A", "B", "LANG_ES"], from_update: false });
	assert.equal(cur.kind, "custom");
	const s = lsel(), plan = planUpdate(cur, s);
	assert.deepEqual([plan.added, plan.ready], [["NEW"], true]);
	assert.deepEqual([...s.on].sort(), ["A", "B", "LANG_ES", "NEW"]);
});

// A feature that leaves a variant's defaults: the update of a radio that has it says so, whatever the radio reports
const OPT = ["A", "B", "C", "SPLIT", "PART", "EXTRA"].map((name) => ({ name,
	needs: { all: name === "PART" ? ["SPLIT"] : name === "SPLIT" ? ["A"] : [], any: [] } }));
const NOW = { ...RADIO, config: { full: ["A", "B", "C"], amateur: ["A", "C"] } };	// Full had SPLIT and PART
const osel = (radio = NOW) => new Selection(radio, OPT, [{ id: "full" }, { id: "amateur" }]);
const rec = (...features) => ({ features, from_update: false });
const before = String(PRESET_SINCE - 1), since = String(PRESET_SINCE);

test("a preset's feature that left the variant is optional: off, its parts with it", () => {
	const cur = currentBuild(probe({ git: "x", preset: "full", off: "EXTRA", start: "en" }), NOW, [], [], rec("A", "B", "C", "SPLIT", "PART"));
	const s = osel(), plan = planUpdate(cur, s);
	assert.deepEqual([plan.preset, plan.ready, plan.optional], ["full", true, [{ name: "SPLIT", parts: ["PART"] }]]);
	assert.deepEqual([...s.on].sort(), ["A", "B", "C"]);
});

test("without the service's record, features= or the release says what a preset has", () => {
	const v = { git: "aaaa111", preset: "full", off: "EXTRA" };
	const names = (cur) => planUpdate(cur, osel()).optional.map((o) => o.name);
	assert.deepEqual(names(currentBuild(probe(v, "A,B,C,SPLIT"), NOW, [], [])), ["SPLIT"]);
	assert.deepEqual(names(currentBuild(probe(v), NOW, [rel("v1", "aaaa111", 1, "full", ["A", "B", "C", "SPLIT"])], [])), ["SPLIT"]);
	// neither: a switch off= doesn't name may be newer than the build, so nothing is claimed
	assert.deepEqual(names(currentBuild(probe(v), NOW, [], [])), []);
	// a record of another build at that commit is not this radio's
	assert.deepEqual(names(currentBuild(probe(v, "A,B,C,SPLIT"), NOW, [], [], rec("A", "C"))), ["SPLIT"]);
});

test("a feature the radio can no longer have isn't offered", () => {
	const radio = { ...NOW, unsupported: ["SPLIT"] };
	const cur = currentBuild(probe({ git: "x", preset: "full", off: "" }, "A,B,C,SPLIT"), radio, [], []);
	assert.deepEqual(planUpdate(cur, osel(radio)).optional, []);
});

test("Full from before the service named it, less a feature that left Full since, is still Full", () => {
	const old = (git_time, ...on) => currentBuild(probe({ git: "x", git_time, preset: "custom", start: "en",
		off: OPT.map((f) => f.name).filter((n) => !on.includes(n)).join(",") }), NOW, [], [], rec(...on));
	const cur = old(before, "A", "B", "C", "SPLIT", "PART");
	assert.deepEqual([cur.kind, cur.preset], ["preset", "full"]);
	assert.deepEqual(planUpdate(cur, osel()).optional.map((o) => o.name), ["SPLIT"]);
	assert.equal(old(before, "A", "C", "SPLIT").preset, "amateur");
	assert.equal(old(before, "B", "C", "SPLIT").kind, "custom");	// lacks A: the user's own
	assert.equal(old(since, "A", "B", "C", "SPLIT").kind, "custom");	// the service would have said full
});

test("a custom build keeps a feature that left Full, with nothing to decide", () => {
	const cur = currentBuild(probe({ git: "x", git_time: since, preset: "custom", off: "B,EXTRA", start: "en" }), NOW, [], [], rec("A", "C", "SPLIT", "PART"));
	const s = osel(), plan = planUpdate(cur, s);
	assert.deepEqual([plan.preset, plan.ready, plan.optional], [null, true, []]);
	assert.deepEqual([...s.on].sort(), ["A", "C", "PART", "SPLIT"]);
});

// Real switch names, so switchsince.js knows when each came: RADIO's Full has lost SPLIT-like ones (SNMP, NET_RIGCTL)
// since, a test switch is on by default nowhere, and VOLUME_BAR is a switch no more
const RFEATS = ["FM", "DMR", "SNMP", "NET_RIGCTL", "VIBRATE", "YSF", "LANG_ES", "LANG_ZH", "LANG_DEFAULT_ES", "LANG_DEFAULT_ZH"]
	.map((name) => ({ name, group: "Radio", needs: { all: name.startsWith("LANG_DEFAULT_") ? [`LANG_${name.slice(13)}`] : [], any: [] } }))
	.concat({ name: "VOICE_CAPTURE", group: "Bench", needs: { all: [], any: [] } });
const RRADIO = { ...RADIO, config: { full: ["FM", "DMR", "YSF", "LANG_ES"], amateur: ["FM", "YSF", "LANG_ES"] } };
const rsel = () => new Selection(RRADIO, RFEATS, [{ id: "full" }, { id: "amateur" }]);
const running = (version, match = null) => currentBuild(probe({ git: "abc", ...version }), RRADIO, [], [], match, RFEATS);
const BEFORE = String(PRESET_SINCE - 1), AFTER = "1796162982";	// VOICE_CAPTURE is in both, YSF in neither
const record = (...features) => ({ features, from_update: false });

test("a reply without off= (too long for it) still names the preset and the start language", () => {
	const cur = running({ git_time: AFTER, preset: "amateur", start: "es" });
	assert.deepEqual([cur.kind, cur.preset, cur.start], ["preset", "amateur", ["LANG_DEFAULT_ES"]]);
	const s = rsel(), plan = planUpdate(cur, s);
	assert.deepEqual([plan.preset, plan.added, plan.ready], ["amateur", ["YSF"], true]);
	assert.deepEqual([...s.on].sort(), ["FM", "LANG_DEFAULT_ES", "LANG_ES", "YSF"]);
	// a custom one can't be told from features= alone, but its start language stays
	const custom = running({ git_time: AFTER, preset: "custom", start: "es" });
	assert.deepEqual([custom.kind, custom.start], ["unknown", ["LANG_DEFAULT_ES"]]);
	planUpdate(custom, s);
	assert.ok(s.on.has("LANG_DEFAULT_ES"));
});

test("a custom build whose off= didn't fit is never taken for a preset, however well features= fits one", () => {
	const version = { git: "aaaa111", git_time: "1000", preset: "custom" };
	for (const rels of [RELEASES, []]) {
		const cur = currentBuild(probe(version, "A,C"), RADIO, rels, REPORTED);
		assert.deepEqual([cur.kind, cur.guess, cur.preset], ["unknown", "amateur", undefined]);
	}
	// firmware from before preset= says nothing of the kind
	assert.equal(currentBuild(probe({ git: "aaaa111" }, "A,C"), RADIO, RELEASES, REPORTED).preset, "amateur");
});

test("a custom build without off= starts from the closest variant with what features= says it has and lacks", () => {
	const feats = ["FM", "P25", "P25_PHASE2", "SNMP", "NET_WEBCTL", "FONT_AA", "BENCH_DIAG"].map((name) => ({ name, group: name === "BENCH_DIAG" ? "Bench" : "Radio",
		needs: { all: name === "P25_PHASE2" ? ["P25"] : [], any: [] } }));
	const radio = { ...RRADIO, unsupported: [], config: { full: ["FM", "P25", "P25_PHASE2", "NET_WEBCTL", "FONT_AA"] } };
	const run = (git_time, features, preset = "custom") => {
		const cur = currentBuild(probe({ git: "abc", git_time, ...(preset ? { preset } : {}) }, features), radio, [],
			["FM", "P25", "SNMP", "NET_WEBCTL", "BENCH_DIAG"], null, feats);
		const s = new Selection(radio, feats, [{ id: "full" }]);
		planUpdate(cur, s);
		return [cur.kind, [...s.on].sort().join()];
	};
	assert.deepEqual(run("1797206400", "FM,NET_WEBCTL"), ["unknown", "FM,FONT_AA,NET_WEBCTL"], "P25 stays off, and what needs it");
	assert.deepEqual(run("1797206400", "FM,P25,SNMP,BENCH_DIAG"), ["unknown", "FM,FONT_AA,P25,P25_PHASE2,SNMP"], "an extra feature stays on, a test switch doesn't");
	assert.deepEqual(run("1796000000", "FM,P25"), ["unknown", "FM,FONT_AA,NET_WEBCTL,P25,P25_PHASE2"], "a build that couldn't name it yet");
	assert.deepEqual(run("1794890000", "FM"), ["unknown", "FM,FONT_AA,NET_WEBCTL,P25,P25_PHASE2"], "a feature newer than the build");
	assert.deepEqual(run("1797206400", ""), ["unknown", "FM,FONT_AA,NET_WEBCTL,P25,P25_PHASE2"], "no features= at all");
	assert.deepEqual(run("1797206400", "FM,NET_WEBCTL", null), ["unknown", "FM,FONT_AA,NET_WEBCTL,P25,P25_PHASE2"], "only a build that says custom");
});

test("a feature the board couldn't have when a custom build was made follows Full, not the build", () => {
	// NET_USRP, NET_PPP: neither in off= (the board couldn't have them then) nor in features=, which names them
	const feats = ["FM", "SNMP", "NET_USRP", "NET_PPP", "FONT_AA"].map((name) => ({ name, group: "Radio", needs: { all: [], any: [] } }));
	const radio = { ...RRADIO, unsupported: [], config: { full: ["FM", "SNMP", "NET_PPP", "FONT_AA"] } };
	const run = (features) => {
		const cur = currentBuild(probe({ git: "abc", git_time: "1795831962", preset: "custom", off: "SNMP", start: "en" }, features), radio, [],
			["FM", "SNMP", "NET_USRP", "NET_PPP"], null, feats);
		const s = new Selection(radio, feats, [{ id: "full" }]), plan = planUpdate(cur, s);
		return [cur.kind, [...s.on].sort().join(), plan.added.join()];
	};
	assert.deepEqual(run("FM"), ["custom", "FM,FONT_AA,NET_PPP", "NET_PPP"]);
	assert.deepEqual(run("FM,NET_USRP"), ["custom", "FM,FONT_AA,NET_PPP,NET_USRP", "NET_PPP"], "the radio has it: it stays");
	assert.deepEqual(run(""), ["custom", "FM,FONT_AA,NET_PPP,NET_USRP", ""], "a reply without features= says nothing");
});

test("a switch the table doesn't have yet: what the radio or its release says decides, else the page says it can't tell", () => {
	const feats = [...RFEATS, ...["LATER", "LATER_FULL"].map((name) => ({ name, group: "Radio", needs: { all: [], any: [] } }))];
	const radio = { ...RRADIO, config: { full: [...RRADIO.config.full, "LATER_FULL"] } };
	const off = "DMR,SNMP,NET_RIGCTL,VIBRATE,VOICE_CAPTURE,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_ZH";
	const run = (more, features = "", rels = []) => {
		const cur = currentBuild(probe({ git: "abc", git_time: AFTER, preset: "custom", off: off + more, start: "en" }, features), radio, rels, [], null, feats);
		const s = new Selection(radio, feats, [{ id: "full" }]), plan = planUpdate(cur, s);
		return [["LATER", "LATER_FULL"].filter((n) => s.on.has(n)), plan.unsure];
	};
	assert.deepEqual(run(",LATER,LATER_FULL"), [[], []], "off stays off");
	assert.deepEqual(run(",LATER_FULL", "LATER"), [["LATER"], []], "on stays on");
	assert.deepEqual(run(""), [["LATER_FULL"], ["LATER"]]);
	const same = { board: "r1", version: "v1", git: "abc", git_time: Number(AFTER), variant: "full", features: "FM,DMR,LATER_FULL" };
	assert.deepEqual(run("", "", [{ ...same, off: "LATER" }]), [["LATER", "LATER_FULL"], []], "its release knew both, off= names neither");
	assert.deepEqual(run("", "", [{ ...same, off: "" }]), [["LATER_FULL"], []], "newer than its release");
});

test("a preset from before the service named it, with switches since retired or dropped from it, is that preset", () => {
	const on = ["FM", "DMR", "SNMP", "NET_RIGCTL", "VOLUME_BAR", "LANG_ES"], off = "VIBRATE,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_ZH";
	for (const match of [record(...on), null]) {
		const cur = running({ git_time: BEFORE, preset: "custom", off: `${off},VOICE_CAPTURE` }, match);
		assert.deepEqual([cur.kind, cur.preset], ["preset", "full"]);
		const s = rsel();
		assert.ok(planUpdate(cur, s).ready);
		assert.equal(s.matches(), "full");
	}
	// amateur leaves DMR out
	assert.equal(running({ git_time: BEFORE, preset: "custom", off: `${off},DMR,VOICE_CAPTURE` }).preset, "amateur");
	// lacks FM: the user's own. So is one with more, made since the service names the presets
	assert.equal(running({ git_time: BEFORE, preset: "custom", off: `${off},FM` }, record(...on.slice(1))).kind, "custom");
	assert.equal(running({ git_time: AFTER, preset: "custom", off, start: "en" }, record(...on)).kind, "custom");
});

test("test switches don't make a build custom, and an update turns on no new one", () => {
	const off = "SNMP,NET_RIGCTL,VIBRATE,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_ZH";
	const cur = running({ git_time: AFTER, preset: "custom", off, start: "en" }, record("FM", "DMR", "VOICE_CAPTURE", "LANG_ES"));
	assert.deepEqual([cur.kind, cur.preset], ["preset", "full"]);
	const s = rsel();
	planUpdate(cur, s);
	assert.equal(s.matches(), "full");
	// a custom build from before VOICE_CAPTURE: not turned on, with a build time or without one
	for (const git_time of ["1794400000", undefined]) {
		const own = running({ git_time, preset: "custom", off: "DMR,FM,SNMP,NET_RIGCTL,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_ZH" });
		assert.equal(own.kind, "custom");
		planUpdate(own, s);
		assert.ok(!s.on.has("VOICE_CAPTURE"));
	}
});

test("a feature the radio can't have now doesn't make a build custom", () => {
	const off = "SNMP,NET_RIGCTL,VOICE_CAPTURE,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_ZH";
	const build = (radio) => currentBuild(probe({ git: "abc", git_time: AFTER, preset: "custom", off, start: "en" }), radio, [], [],
		record("FM", "DMR", "VIBRATE", "LANG_ES"), RFEATS);
	assert.equal(build(RRADIO).kind, "custom");
	for (const key of ["unsupported", "not_written", "unconfirmed"])
		assert.equal(build({ ...RRADIO, [key]: ["VIBRATE"] }).preset, "full");
});

test("a preset with other languages is that preset, and its update keeps them", () => {
	const off = "SNMP,NET_RIGCTL,VIBRATE,VOICE_CAPTURE,LANG_ES,LANG_DEFAULT_ES,LANG_DEFAULT_ZH";
	const cur = running({ git_time: AFTER, preset: "custom", off, start: "en" }, record("FM", "DMR", "LANG_ZH"));
	assert.deepEqual([cur.kind, cur.preset, cur.packs], ["preset", "full", { LANG_ES: false, LANG_ZH: true }]);
	const s = rsel();
	assert.equal(planUpdate(cur, s).preset, "full");
	assert.deepEqual([...s.on].sort(), ["DMR", "FM", "LANG_ZH", "YSF"]);
});

test("without the service's record, the build's time says which switches are new to it", () => {
	const cur = running({ git_time: AFTER, preset: "custom", off: "DMR,SNMP,NET_RIGCTL,VOICE_CAPTURE,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_ZH", start: "en" });
	assert.equal(cur.kind, "custom");
	const s = rsel(), plan = planUpdate(cur, s);
	assert.deepEqual([plan.added, plan.ready], [["YSF"], true]);
	assert.deepEqual([...s.on].sort(), ["FM", "LANG_ES", "VIBRATE", "YSF"]);
});

test("without a record or start=, a start language is asked about, never taken as the radio's", () => {
	// off= doesn't name Chinese: on, or the radio couldn't have it then
	const cur = running({ git_time: BEFORE, preset: "custom", off: "VIBRATE,VOICE_CAPTURE,LANG_DEFAULT_ES" });
	assert.deepEqual([cur.preset, cur.startAsk], ["full", ["LANG_DEFAULT_ZH"]]);
	const s = rsel();
	assert.equal(planUpdate(cur, s).ready, false);
	planUpdate(cur, s, { [START_KEEP]: false });
	assert.equal(s.matches(), "full");
});

test("what a build knew by its time: every switch in the tree then, the start languages too", () => {
	const names = ["FM", "YSF", "P25", "LANG_DEFAULT_ZH", "LATER"];
	assert.deepEqual([...knownAt(names, AFTER)], ["FM", "P25", "LANG_DEFAULT_ZH"]);
	assert.ok(startKnownAt("LANG_DEFAULT_ZH", AFTER));
	assert.equal(knownAt(names, undefined), null);
});

// Real switches of a board that could have Chinese only since LATE, and whose Full gained the signaling tones and lost two
// network services
const { since: { LANG_ZH: [LATE] }, variants: CHANGES } = BOARDS.find((r) => r.switches.since?.LANG_ZH && r.switches.variants?.some((c) => c.joined?.includes("SIG_TONES"))).switches;
const TONES = CHANGES.find((c) => c.joined?.includes("SIG_TONES")).at, LEFT = CHANGES.find((c) => c.left).at;
const MFEATS = ["FM", "APRS", "NET_KISS", "NET_APRSIS", "SIG_TONES", "LANG_ES", "LANG_IT", "LANG_ZH", "LANG_DEFAULT_ES", "LANG_DEFAULT_IT", "LANG_DEFAULT_ZH"]
	.map((name) => ({ name, group: "Radio", needs: { any: [], all: name.startsWith("LANG_DEFAULT_") ? [`LANG_${name.slice(13)}`] : [] } }));
const MRADIO = { ...RADIO, id: "late", switches: { since: { LANG_ZH: [LATE], LANG_DEFAULT_ZH: [LATE] }, variants: CHANGES }, config: { full: ["FM", "APRS", "SIG_TONES", "LANG_ES"], amateur: ["FM", "SIG_TONES", "LANG_ES"] } };
const MSTARTS = "LANG_DEFAULT_ES,LANG_DEFAULT_IT";
const mupdate = (version, match = null, rels = []) => {
	const cur = currentBuild(probe({ git: "abc", preset: "custom", ...version }), MRADIO, rels, [], match, MFEATS);
	const s = new Selection(MRADIO, MFEATS, [{ id: "full" }, { id: "amateur" }]), plan = planUpdate(cur, s);
	return { kind: cur.kind, preset: plan.preset, ready: plan.ready, startAsk: plan.startAsk, unsure: plan.unsure, on: [...s.on].sort().join() };
};

test("a switch the board couldn't have when the build was made is off, not on, for want of an off= entry", () => {
	// the last build before, without APRS: off= can't name Chinese
	const off = `APRS,NET_KISS,NET_APRSIS,SIG_TONES,LANG_IT,${MSTARTS}`;
	for (const start of [{ start: "en" }, {}])
		assert.deepEqual(mupdate({ git_time: LATE - 1, off, ...start }),
			{ kind: "preset", preset: "amateur", ready: true, startAsk: [], unsure: [], on: "FM,LANG_ES,SIG_TONES" });
	const own = mupdate({ git_time: LATE - 1, off: `FM,${off}`, start: "en" });
	assert.deepEqual([own.kind, own.on], ["custom", "LANG_ES"]);
	// a build since then can have it, and off= leaving it out means it does
	const since = mupdate({ git_time: LATE, off: `FM,APRS,NET_KISS,NET_APRSIS,SIG_TONES,LANG_IT,${MSTARTS}` });
	assert.deepEqual([since.kind, since.startAsk], ["custom", ["LANG_DEFAULT_ZH"]]);
	assert.ok(since.on.includes("LANG_ZH"));
});

test("every board with a switch it couldn't always have: a build knew it only at the times the board could have it", () => {
	const late = BOARDS.filter((r) => Object.keys(r.switches.since || {}).length);
	assert.ok(late.length > 1);
	const all = JSON.parse(readFileSync(`${FIXTURES}/features.json`, "utf8")).features;
	for (const radio of late) for (const [name, times] of Object.entries(radio.switches.since)) {
		const run = (git_time) => {
			const off = all.map((f) => f.name).filter((n) => n !== "FM" && !(n in radio.switches.since)).join();
			return currentBuild(probe({ git: "abc", git_time, preset: "custom", off }), radio, [], [], null, all).known.has(name);
		};
		// a leading 0, from the start: no build is older
		times.forEach((at, i) => at && assert.deepEqual([run(at - 1), run(at)], i % 2 ? [true, false] : [false, true], `${radio.id} ${name} ${at}`));
	}
});

test("a switch a board lost and got back: on only in the builds that could have it", () => {
	// off= names SNMP in none of them: on, or the board couldn't have it then
	const lost = Number(AFTER), back = lost + 1000, radio = { ...RRADIO, switches: { since: { SNMP: [0, lost, back] } } };
	const off = "DMR,NET_RIGCTL,VIBRATE,VOICE_CAPTURE,LANG_ZH,LANG_DEFAULT_ES,LANG_DEFAULT_ZH";
	const has = (git_time, more = "") => {
		const s = new Selection(radio, RFEATS, [{ id: "full" }, { id: "amateur" }]);
		planUpdate(currentBuild(probe({ git: "abc", git_time, preset: "custom", off: off + more, start: "en" }), radio, [], [], null, RFEATS), s);
		return s.on.has("SNMP");
	};
	assert.deepEqual([lost - 1, lost, back - 1, back].map((t) => has(t)), [true, false, false, true]);
	assert.deepEqual([has(lost - 1, ",SNMP"), has(back, ",SNMP")], [false, false], "the user's off stays off");
	// the release before names it, on or off: that says nothing about a build from when the board couldn't have it
	const at = (git_time, preset, rel) => {
		const e = { board: radio.id, variant: "full", version: "v1", git: "def", git_time: lost - 100, features: "FM", off: "", ...rel };
		const s = new Selection(radio, RFEATS, [{ id: "full" }, { id: "amateur" }]);
		const cur = currentBuild(probe({ git: "abc", git_time, preset, off, start: "en" }), radio, [e], [], null, RFEATS);
		assert.equal(cur.old.length, 1);
		return [cur.known.has("SNMP"), cur.on.has("SNMP"), planUpdate(cur, s).optional.includes("SNMP") || s.on.has("SNMP")];
	};
	assert.deepEqual(at(lost, "custom", { off: "SNMP" }), [false, false, false]);
	assert.deepEqual(at(lost, "full", { features: "FM,SNMP" }).slice(0, 2), [false, false]);
	assert.deepEqual(at(lost - 1, "full", { features: "FM,SNMP" }).slice(0, 2), [true, true]);
	// nor does the release's start language, for a build that is its variant
	const zh = { ...RRADIO, switches: { since: { LANG_DEFAULT_ZH: [0, lost] } } }, less = "DMR,YSF,SNMP";
	const rel = { board: radio.id, variant: "full", version: "v1", git: "def", git_time: lost - 100, features: "FM,LANG_ZH,LANG_DEFAULT_ZH", off: less };
	const start = (git_time) => currentBuild(probe({ git: "abc", git_time, preset: "custom", off: less }), zh, [rel], [], null, RFEATS);
	assert.deepEqual([start(lost - 1), start(lost)].map((c) => [c.preset, c.start.includes("LANG_DEFAULT_ZH")]), [["full", true], ["full", false]]);
});

test("a start language the board couldn't have isn't asked about", () => {
	// after LANG_DEFAULT_ZH came into the tree, before firmware said start=
	const git_time = String(START_SINCE.LANG_DEFAULT_ZH + 1), off = `NET_KISS,NET_APRSIS,LANG_IT,${MSTARTS}`;
	const full = { version: "v1", git: "abc", git_time: Number(git_time), variant: "full", features: "FM,APRS,LANG_ES", off };
	for (const preset of ["custom", "full"]) for (const rels of [[], [full]]) {
		const r = mupdate({ git_time, preset, off }, null, rels);
		assert.deepEqual([r.preset, r.ready, r.startAsk, r.on], ["full", true, [], "APRS,FM,LANG_ES,SIG_TONES"], `${preset}, ${rels.length} releases`);
	}
	// older than the signaling tones, which come on as for any new switch
	const own = mupdate({ git_time, off: `APRS,FM,${off}` }, null, [full]);
	assert.deepEqual([own.kind, own.ready, own.on], ["custom", true, "LANG_ES,SIG_TONES"]);
});

test("a preset with a language added is compared with that preset as it was when the build was made", () => {
	const off = `NET_KISS,NET_APRSIS,SIG_TONES,${MSTARTS}`, old = { git_time: LATE - 1, start: "en" };
	const on = ["FM", "APRS", "LANG_ES", "LANG_IT"];
	for (const match of [record(...on), null]) {
		const full = mupdate({ ...old, off }, match);
		assert.deepEqual([full.preset, full.on], ["full", "APRS,FM,LANG_ES,LANG_IT,SIG_TONES"]);
		const amateur = mupdate({ ...old, off: `APRS,${off}` }, match && record(...on.filter((n) => n !== "APRS")));
		assert.deepEqual([amateur.preset, amateur.on], ["amateur", "FM,LANG_ES,LANG_IT,SIG_TONES"]);
		// turned on by the user back then: Full has them now
		assert.equal(mupdate({ ...old, off: off.replace("SIG_TONES,", "") }, match && record(...on, "SIG_TONES")).preset, "full");
		// from before NET_KISS and NET_APRSIS left Full
		const older = (git_time) => mupdate({ ...old, git_time, off: off.replace("NET_KISS,NET_APRSIS,", "") }, match && record(...on, "NET_KISS", "NET_APRSIS"));
		assert.deepEqual([older(LEFT - 1).preset, older(LEFT - 1).on], ["full", "APRS,FM,LANG_ES,LANG_IT,SIG_TONES"]);
		assert.equal(older(LEFT).kind, "custom", "the user's own since");
		// off since Full has them: the user's choice
		const since = mupdate({ git_time: TONES, off: `${off},LANG_ZH,LANG_DEFAULT_ZH`, start: "en" }, match);
		assert.deepEqual([since.kind, since.on], ["custom", "APRS,FM,LANG_ES,LANG_IT"]);
	}
});

test("a board's variant as it was at a time", () => {
	const at = (id, time) => variantThen(id, ["FM", "SIG_TONES"], CHANGES, time).join();
	assert.deepEqual([at("full", TONES), at("full", TONES - 1), at("full", LEFT - 1), at("commercial", LEFT - 1), at("full", undefined)],
		["FM,SIG_TONES", "FM", "FM,NET_KISS,NET_APRSIS", "FM", "FM,SIG_TONES"]);
	assert.deepEqual(variantThen("full", ["A"], undefined, 1), ["A"]);
});

// Too big for the radio
const BFEATS = ["FM", "LANG_ES", "LANG_IT", "LANG_DEFAULT_ES"]
	.map((name) => ({ name, group: "Radio", needs: { all: name.startsWith("LANG_DEFAULT_") ? [`LANG_${name.slice(13)}`] : [], any: [] } }));
const BRADIO = { ...RADIO, config: { full: ["FM", "LANG_ES"] } };
const bsel = (...on) => {
	const s = new Selection(BRADIO, BFEATS, [{ id: "full" }]);
	s.useVariant("full");
	for (const n of on) s.set(n, true);
	return s;
};

test("a preset too big for the radio gives up its own languages before the ones the user added or starts in", () => {
	assert.deepEqual(dropPresetPacks(bsel("LANG_IT"), "full"), ["LANG_ES"]);
	assert.deepEqual(dropPresetPacks(bsel("LANG_DEFAULT_ES", "LANG_IT"), "full"), []);
	assert.deepEqual(addedPacks(bsel("LANG_IT"), "full"), ["LANG_IT"]);
});

test("the Update page: no port picked offers every serial port, for a cable the chooser didn't list", async () => {
	const page = await openPage("#update");
	const asked = [];
	Object.assign(navigator.serial, { getPorts: async () => [], requestPort: async (options) => {
		asked.push(options);
		throw Object.assign(new Error("No port selected by the user."), { name: "NotFoundError" });
	} });
	await page.press("Connect");
	assert.equal(asked.length, 1);
	assert.ok(asked[0].filters.length > 1);
	await page.press("Show All Serial Ports");
	assert.deepEqual(asked[1], {});
	assert.equal(page.find("Show All Serial Ports").length, 0, "every port was listed already");
});

test("the Update page: a double click on Show All Serial Ports opens one chooser, with no port check before it", async () => {
	const page = await openPage("#update");
	let checks = 0, choosers = 0, close = null;
	const none = () => Object.assign(new Error("No port selected by the user."), { name: "NotFoundError" });
	Object.assign(navigator.serial, { getPorts: async () => (checks++, []), requestPort: () => {
		choosers++;
		return choosers === 1 ? Promise.reject(none()) : new Promise((_, no) => { close = () => no(none()); });
	} });
	await page.press("Connect");
	const before = checks, [link] = page.find("Show All Serial Ports");
	const ev = { preventDefault() {} };
	link.onclick ? (link.onclick(ev), link.onclick(ev)) : (link.click(), link.click());
	for (let i = 0; i < 50 && !close; i++) await new Promise((ok) => setTimeout(ok, 5));
	assert.equal(choosers, 2);
	assert.equal(checks, before);
	close();
});

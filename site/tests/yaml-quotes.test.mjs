// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Quotes, brackets and # inside text in a qdmr YAML file: they are plain characters there, and only open a quoted
// scalar, a collection or a comment where YAML says so. A value left open is an error, never a shorter codeplug.

import { test } from "node:test";
import assert from "node:assert/strict";
import { writeFileSync, readFileSync, mkdtempSync, rmSync } from "node:fs";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { execFileSync, spawnSync } from "node:child_process";

import { empty, newChannel, newContact } from "../static/js/codeplug/model.js";
import { parse, stringify, Tag, YamlError } from "../static/js/codeplug/yaml.js";
import { importQdmr, exportQdmr, QdmrError } from "../static/js/codeplug/qdmr.js";
import { newSystem } from "../static/js/codeplug/channelmodes.js";

const NAMES = ["Rock 'n Roll", "Rock \"n Roll", "Joe's", "'quoted'", "\"quoted\"", "'n Roll", "\"", "'", "a, 'b", "a - 'b",
	"a: 'b", "a:'b", "DB0 [old", "DB0 [old]", "[x]", "]x", "a {b", "{x}", "a}", "a,b", "a: b", "a:", ":a", "a#b", "a #b",
	"#x", "- a", "-a", "?x", "!x", "&a", "*a", "|", ">", "\\", "\\'", "~", "北 '中", "a 'b #c"];

// A codeplug with the text s in the table or field at, and three plain neighbors in every table
const PLACES = ["channels", "zones", "contacts", "dtmfContacts", "rxLists", "aprs", "message", "systems", "radio", "boot"];
function model(at, s) {
	const m = empty();
	const name = (t, i) => (t === at && i === 1 ? s : `${t[0]}${i}`);
	const four = (t, f) => { m[t] = [0, 1, 2, 3].map((i) => f(name(t, i), i)); };
	four("channels", (n, i) => newChannel({ name: n, number: i + 1, rxHz: 441300000, txHz: 441300000 }));
	four("contacts", (n, i) => newContact({ name: n, id: i + 1, number: i + 1 }));
	four("zones", (n) => ({ name: n, channels: m.channels.slice(), slot: null }));
	four("rxLists", (n, i) => ({ number: i + 1, name: n, contacts: m.contacts.slice() }));
	four("dtmfContacts", (n, i) => ({ number: i + 1, name: n, code: `${i}23` }));
	four("aprs", (n, i) => ({ number: i + 1, name: n, ssid: 7, lat: 0, lon: 0, path1: "WIDE1-1", path2: "", symTable: "/", symCode: ">",
		comment: at === "message" && i === 1 ? s : "", txHz: 441300000, baud300: false, useFixed: false, qsy: false, silent: false, ambiguity: 0 }));
	four("systems", (n, i) => Object.assign(newSystem(m, 1, n), { number: i + 1 }));
	Object.assign(m.general, { dmrId: 9990567, radioName: at === "radio" ? s : "Q0TST", bootLine1: at === "boot" ? s : "Hi", bootLine2: "There" });
	return m;
}
const seen = (m) => ({
	...Object.fromEntries(["channels", "zones", "contacts", "dtmfContacts", "rxLists", "aprs", "systems"].map((t) => [t, m[t].map((x) => x.name)])),
	members: [m.zones.map((z) => z.channels.length), m.rxLists.map((l) => l.contacts.length)],
	codes: m.dtmfContacts.map((d) => d.code), messages: m.aprs.map((a) => a.comment),
	general: [m.general.dmrId, m.general.radioName, m.general.bootLine1, m.general.bootLine2],
});
const short = { radio: 8, aprs: 8 };

test("round trip: the editor's own file, each text in each field, every row and reference kept", () => {
	for (const at of PLACES) {
		for (const s of NAMES.map((n) => n.slice(0, short[at] ?? 16).trim())) {
			const m = model(at, s);
			const out = exportQdmr(m).text;
			const m2 = empty();
			let r;
			assert.doesNotThrow(() => (r = importQdmr(m2, out)), `${at} ${s}`);
			assert.deepEqual(r.notes, [], `${at} ${s}`);
			assert.deepEqual(seen(m2), seen(m), `${at} ${s}`);
		}
	}
});

test("plain text in a block value: quotes and brackets inside it are characters", () => {
	const plain = ["Rock 'n Roll", "Rock \"n Roll", "Joe's", "a, 'b", "a - 'b", "a:'b", "DB0 [old", "DB0 [old]", "a {b", "a}", "]x", "}x", "a,b", ":a", "a#b", "\\'"];
	for (const s of plain) {
		assert.deepEqual(parse(`a: ${s}\nb: x\n`), { a: s, b: "x" }, s);
		assert.deepEqual(parse(`a: ${s} # it's a [comment\nb: x\n`), { a: s, b: "x" }, `${s} with a comment`);
		assert.deepEqual(parse(`- ${s}\n- - ${s}\n  - x\n- k: ${s}\n  l: x\n`), [s, [s, "x"], { k: s, l: "x" }], `${s} in lists`);
	}
});

test("plain text in a flow value: a quote inside it is a character", () => {
	for (const s of ["Rock 'n Roll", "Rock \"n Roll", "Joe's", "a - 'b", "a:'b", "a#b", "\\'"]) {
		assert.deepEqual(parse(`- {n: ${s}, m: 1}\n- [${s}, ${s}]\n- x\n`), [{ n: s, m: 1 }, [s, s], "x"], s);
		assert.deepEqual(parse(`- {n: ${s}, # it's a [comment\n   m: 1}\n- x\n`), [{ n: s, m: 1 }, "x"], `${s} with a comment`);
	}
});

test("comments: at a line's end, on their own line, after a key, a dash, a tag and a block scalar's mark", () => {
	const d = parse("--- # it's\n# don't [\na: # it's\n  b: 'x # y' # {\n  c: \"p # q\"\n" +
		"l: # l'\n  - # it's\n    k: 1\n  - x # 'y\nt: !default # it's\nbs: | # it's\n  one # two\n  'three\nf: [a, # it's ]\n  'x # y', # \"\n  # [ alone\n  b]\n");
	assert.deepEqual({ ...d, t: d.t.tag }, { a: { b: "x # y", c: "p # q" }, l: [{ k: 1 }, "x"], t: "!default", bs: "one # two\n'three\n", f: ["a", "x # y", "b"] });
});

test("values over several lines: quoted text with a #, flow collections closed at the key's indent", () => {
	assert.deepEqual(parse("a: \"one\n  # two\n  three\"\nb: 'it''s\n  # x'\nc: x\n"), { a: "one # two three", b: "it's # x", c: "x" });
	assert.deepEqual(parse("a: \"one\\\n  \\ two\"\nb: x\n"), { a: "one two", b: "x" });
	assert.deepEqual(parse("a: 'one\n two'\nb: x\n"), { a: "one two", b: "x" }, "one more space is enough");
	assert.deepEqual(parse("a: [b\n  c, d]\nm: {'k'\n  : v,\n  # it's\n  n: !t\n  'w'}\n"), { a: ["b c", "d"], m: { k: "v", n: new Tag("!t", "w") } });
	assert.deepEqual(parse("a: !t # it's\n  k: 1\nb: x\n"), { a: new Tag("!t", { k: 1 }), b: "x" });
	assert.throws(() => parse('a: "one\\\ntwo"\n'), /unclosed quote/);
	// a value on its own line continues on lines deeper than its key, not than itself
	assert.deepEqual(parse("a:\n    !!str \"one\n  two\"\nb:\n    [\"one\n  two\"]\n"), { a: new Tag("!!str", "one two"), b: ["one two"] });
	assert.throws(() => parse("a:\n  [\"one\ntwo\"]\n"), YamlError);
	assert.deepEqual(parse("a: [\n  x,\n  {k: v,\n   l: \"w\"}\n]\nb: {\n  c: 1\n}\nd: x\n"), { a: ["x", { k: "v", l: "w" }], b: { c: 1 }, d: "x" });
});

test("a value left open is an error, never a codeplug without what follows it", () => {
	const good = exportQdmr(model("none", "")).text;
	const cut = (re, to) => {
		const s = good.replace(re, to);
		assert.notEqual(s, good);
		return s;
	};
	const bad = {
		"a quote at a name's start": cut("name: c1\n", "name: 'n Roll\n"),
		"the same, with a line ending in a quote later": cut("name: c1\n", "name: 'n Roll\n").replace("name: c3\n", "name: Boys'\n"),
		"double, the same": cut("name: c1\n", 'name: "n Roll\n').replace("name: c3\n", 'name: 12"\n'),
		"a quote at a name's start in flow": cut("name: c1, ring", "name: 'c1, ring"),
		"a bracket at a name's start": cut("name: c1\n", "name: [c1\n"),
		"a brace at a name's start": cut("name: c1\n", "name: {c1\n"),
		"a bracket inside a flow name": cut("name: c1, ring", "name: c [1, ring"),
		"a brace inside a flow name": cut("name: c1, ring", "name: c {1, ring"),
		"a list without its end": cut(/A: \[ch1, ch2, ch3, ch4\]/, "A: [ch1, ch2"),
		"a map without its end": cut(/(name: c1, ring.*)\}/, "$1"),
		"text after a quoted name": cut("name: c1\n", "name: 'c'1\n"),
		"a list in a list's reference": cut(/A: \[ch1, ch2, ch3, ch4\]/, "A: [ch1, ch2 [ch3, ch4]"),
	};
	for (const [what, y] of Object.entries(bad)) {
		const m = empty();
		assert.throws(() => importQdmr(m, y), (e) => e instanceof QdmrError && e.code === "bad_yaml" && /line \d+/.test(e.params.error), what);
		assert.equal(m.channels.length, 0, `${what}: nothing imported`);
	}
	assert.throws(() => parse("a: 'x\nb: y'\n"), YamlError);
	assert.throws(() => parse("a: 1\nb: \"x"), YamlError);
	assert.throws(() => parse("a: [1, # ]\nb: 2\n"), YamlError);
});

test("yaml: stringify and parse agree on these texts as values, list items and keys", () => {
	for (const s of NAMES) {
		const v = { a: s, l: [s, { [s]: s, z: "x" }], [s]: "k", end: "x" };
		assert.deepEqual(parse(stringify(v)), v, s);
	}
});

const DMRCONF = spawnSync("dmrconf", ["--version"], { encoding: "utf8" }).status === 0;

test("dmrconf: reads the editor's file, and the editor reads the file qdmr writes", { skip: !DMRCONF && "dmrconf is not installed" }, () => {
	const names = NAMES.filter((s) => /^[\x20-\x7e]+$/.test(s));
	const m = empty();
	m.channels = names.map((n, i) => newChannel({ name: n, number: i + 1, rxHz: 441300000, txHz: 441300000 }));
	m.contacts = names.map((n, i) => newContact({ name: n, id: i + 1, number: i + 1 }));
	m.zones = names.map((n) => ({ name: n, channels: m.channels.slice(), slot: null }));
	m.rxLists = names.map((n, i) => ({ number: i + 1, name: n, contacts: m.contacts.slice(0, 32) }));
	m.dtmfContacts = names.map((n, i) => ({ number: i + 1, name: n, code: "123" }));
	Object.assign(m.general, { dmrId: 9990567, radioName: "R 'n [R", bootLine1: "Rock 'n Roll", bootLine2: "DB0 [old" });
	const dir = mkdtempSync(join(tmpdir(), "rfoundry-yaml-"));
	try {
		const at = (f) => join(dir, f);
		writeFileSync(at("a.yaml"), exportQdmr(m).text);
		execFileSync("dmrconf", ["encode", "-y", "-R", "openuv380", at("a.yaml"), at("a.dfu")], { stdio: "pipe" });
		execFileSync("dmrconf", ["decode", "-y", "-R", "openuv380", at("a.dfu"), at("b.yaml")], { stdio: "pipe" });
		const theirs = readFileSync(at("b.yaml"), "utf8");
		assert.match(theirs, /name: DB0 \[old$/m, "qdmr writes it without quotes");
		const q = empty();
		importQdmr(q, theirs);
		for (const t of ["channels", "contacts", "zones", "rxLists", "dtmfContacts"]) assert.deepEqual(q[t].map((x) => x.name), names, t);
		assert.ok(q.zones.every((z) => z.channels.length === names.length), "every zone keeps its channels");
		assert.deepEqual([q.general.radioName, q.general.bootLine1, q.general.bootLine2], ["R 'n [R", "Rock 'n Roll", "DB0 [old"]);
	} finally {
		rmSync(dir, { recursive: true, force: true });
	}
});

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The codeplug editor's CSV tables (static/js/codeplug/csv.js): parsing, export and import round trips on cpsSim's
// populated codeplug, matching rows to existing records, references by name, partial files and problems.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

import { CodeplugImage, CODEPLUG_SPAN } from "../static/js/codeplug/image.js";
import { decode, encode, empty, newChannel, newContact } from "../static/js/codeplug/model.js";
import { channelAddr } from "../static/js/codeplug/records.js";
import { parse, stringify, decodeText, detect, exportTable, importTable, exportAll, importAll, ORDER } from "../static/js/codeplug/csv.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const sim = () => decode(CodeplugImage.from(new Uint8Array(readFileSync(join(DIR, "codeplug_sim.bin"))).slice(0, CODEPLUG_SPAN)));

test("parse: quotes, doubled quotes, newlines in a field, CRLF, BOM, blank lines", () => {
	const rows = parse('﻿a,"b,c","say ""hi"""\r\n\r\n1,"two\nlines",\n');
	assert.deepEqual(rows, [["a", "b,c", 'say "hi"'], ["1", "two\nlines", ""]]);
});

test("parse: semicolon and tab files", () => {
	assert.deepEqual(parse("Name;RX\nA;438,25\n"), [["Name", "RX"], ["A", "438,25"]]);
	assert.deepEqual(parse("Name\tRX\nA\t438.25"), [["Name", "RX"], ["A", "438.25"]]);
});

test("decodeText: UTF-8, and a spreadsheet's GBK or Windows-1252", () => {
	const ascii = (s) => [...s].map((c) => c.charCodeAt(0));
	const read = (...parts) => decodeText(Uint8Array.from(parts.flat()));
	const zhongji = [0xD6, 0xD0, 0xBC, 0xCC];	// 中继 in GBK
	assert.equal(decodeText(new TextEncoder().encode("\uFEFFName\n中继 Café")), "Name\n中继 Café");
	assert.equal(read(ascii("Name\n"), zhongji, ascii(",438.25\n")), "Name\n中继,438.25\n");
	assert.equal(read(zhongji), "中继", "at the very end of the file");
	assert.equal(read(ascii("Caf"), 0xE9, ascii("\nZ"), 0xFC, ascii("rich,Ni"), 0xF1, ascii("o")), "Café\nZürich,Niño");
	assert.equal(read(ascii("Ren"), 0xE9), "René");
});

test("decodeText: one odd name doesn't change how the rest of the file reads", () => {
	const ascii = (s) => [...s].map((c) => c.charCodeAt(0));
	const read = (...parts) => decodeText(Uint8Array.from(parts.flat()));
	const utf8 = (s) => [...new TextEncoder().encode(s)];
	const zhongji = [0xD6, 0xD0, 0xBC, 0xCC];	// 中继 in GBK
	// UTF-8 with a name another program cut in the middle of a character
	assert.equal(read(utf8("中继台\nCaf\u00e9\n"), utf8("北京").slice(0, 4), utf8("\nZ\u00fcrich\n")), "中继台\nCafé\n北\uFFFD\nZürich\n");
	// the same in a short file, with one other accented name
	assert.equal(read(utf8("Jos\u00e9\nMar"), 0xC3, ascii(",1\n")), "José\nMar\uFFFD,1\n");
	assert.equal(read(utf8("\u00c1rea\nZ\u00fcrich\nCaf"), 0xC3, ascii("\n")), "Área\nZürich\nCaf\uFFFD\n");
	// a GBK character outside GB2312, whose second byte is an ASCII letter's
	assert.equal(read(ascii("Name\n"), zhongji, ascii("\n"), [0xE9, 0x46], ascii(",1\n")), "Name\n中继\n镕,1\n");
	// Western names whose accented letters all come in pairs
	assert.equal(read(ascii("Esta"), 0xE7, 0xE3, ascii("o\nRepeti"), 0xE7, 0xE3, ascii("o")), "Estação\nRepetição");
	assert.equal(read(ascii("S"), 0xE4, 0xE4, ascii("\nP"), 0xE4, 0xE4, ascii("kaupunki")), "Sää\nPääkaupunki");
	// in capitals too, next to names with one accented letter, and a pair that ends in ß
	assert.equal(read(ascii("ESTA"), 0xC7, 0xC3, ascii("O\nS"), 0xC3, ascii("O PAULO")), "ESTAÇÃO\nSÃO PAULO");
	assert.equal(read(ascii("GR"), 0xD6, 0xDF, ascii("E\nM"), 0xDC, ascii("NCHEN")), "GRÖßE\nMÜNCHEN");
	// a Chinese name after a plain letter stays Chinese
	assert.equal(read(ascii("A"), zhongji, ascii("\nB"), [0xC7, 0xF8]), "A中继\nB区");
});

test("decodeText: a UTF-8 file stays UTF-8 with a replacement character or a byte order mark", () => {
	const read = (...parts) => decodeText(Uint8Array.from(parts.flat()));
	const utf8 = (s) => [...new TextEncoder().encode(s)];
	// valid UTF-8 that holds U+FFFD, written by a program that met a bad byte earlier
	assert.equal(read(utf8("Name\nCaf\uFFFD\nR\uFFFD\uFFFD\n")), "Name\nCaf\uFFFD\nR\uFFFD\uFFFD\n");
	// a byte order mark says UTF-8, even with more damaged names than whole ones
	assert.equal(read([0xEF, 0xBB, 0xBF], utf8("Name\nZ\u00fcrich\nCaf"), 0xC3, utf8("\nMar"), 0xC3, utf8("\n")),
		"Name\nZürich\nCaf\uFFFD\nMar\uFFFD\n");
});

test("stringify quotes what needs it and parses back", () => {
	const rows = [["a", "b,c", 'q"', " lead", "x\ny", ""]];
	assert.equal(stringify(rows), 'a,"b,c","q""",\" lead\","x\ny",\r\n');
	assert.deepEqual(parse(stringify(rows)), rows);
});

test("every table: export, import into the same codeplug, nothing changes", () => {
	const m = sim();
	const before = encode(m).bytes;
	for (const table of ORDER) {
		const text = exportTable(m, table);
		assert.equal(detect(text), table, table);
		const r = importTable(m, text);
		assert.deepEqual(r.problems, [], table);
		assert.equal(r.removed, 0, table);
		assert.equal(r.added, 0, table);
	}
	assert.deepEqual(encode(m).bytes, before);
});

test("all tables into a blank codeplug give the same records", () => {
	const m = sim();
	const files = exportAll(m).map((f) => ({ name: f.name, text: f.data }));
	const n = empty();
	const { results, skipped } = importAll(n, files);
	assert.deepEqual(skipped, []);
	for (const r of results) assert.deepEqual(r.problems, [], r.name);
	const strip = (x) => JSON.parse(JSON.stringify(x, (k, v) => (k === "base" || k === "slot" || k === "iddb" || k === "rec" || k === "recAt" ? undefined : v)));
	// references compare by what they point at
	const view = (mm) => ({
		channels: mm.channels.map((c) => ({ ...c, contact: c.contact?.name ?? null, rxList: c.rxList?.name ?? null, aprs: c.aprs?.name ?? null })),
		zones: mm.zones.map((z) => ({ name: z.name, channels: z.channels.map((c) => c.number) })),
		contacts: mm.contacts, rxLists: mm.rxLists.map((l) => ({ ...l, contacts: l.contacts.map((c) => c.number) })),
		dtmfContacts: mm.dtmfContacts, aprs: mm.aprs,
	});
	assert.deepEqual(strip(view(n)), strip(view(m)));
	// and the blank codeplug's image decodes to the same again
	assert.deepEqual(strip(view(decode(encode(n)))), strip(view(m)));
});

test("rows match records by number, then name; a renamed contact keeps its channels", () => {
	const m = empty();
	const tg = newContact({ number: 1, name: "TG 91", id: 91 });
	const local = newContact({ number: 2, name: "Local", id: 9 });
	m.contacts.push(tg, local);
	const ch = newChannel({ number: 1, name: "Hotspot", mode: "dmr", contact: tg });
	m.channels.push(ch);
	const r = importTable(m, "Number,Name,ID,Call Type\n1,Worldwide,91,Group\n,Local,9,Group\n,Parrot,9990,Private\n");
	assert.deepEqual([r.added, r.updated, r.removed], [1, 2, 0]);
	assert.equal(m.contacts[0], tg);
	assert.equal(tg.name, "Worldwide");
	assert.equal(ch.contact, tg);
	assert.equal(m.contacts[1], local);
	assert.equal(m.contacts[2].number, 3);
	assert.equal(m.contacts[2].type, "private");
});

test("records missing from the file are removed and their references cleared", () => {
	const m = empty();
	const a = newContact({ number: 1, name: "A", id: 1 }), b = newContact({ number: 2, name: "B", id: 2 });
	m.contacts.push(a, b);
	m.rxLists.push({ number: 1, name: "L", contacts: [a, b] });
	const ch = newChannel({ number: 1, name: "C", mode: "dmr", contact: b });
	m.channels.push(ch);
	const r = importTable(m, "Name,ID\nA,1\n");
	assert.equal(r.removed, 1);
	assert.equal(ch.contact, null);
	assert.deepEqual(m.rxLists[0].contacts, [a]);
});

test("a bad value in an existing record keeps the old one", () => {
	const m = empty();
	const ch = newChannel({ number: 1, name: "Rpt", rxHz: 444000000 });
	m.channels.push(ch);
	const r = importTable(m, "Number,Name,RX Frequency\n1,Rpt,abc\n");
	assert.equal(m.channels[0], ch);
	assert.equal(ch.rxHz, 444000000);
	assert.deepEqual(r.problems.map((p) => [p.code, !!p.skipped]), [["bad_freq", false]]);
});

test("a partial file changes only its columns", () => {
	const m = empty();
	const ch = newChannel({ number: 1, name: "Rpt", rxHz: 444000000, txHz: 449000000, rxTone: "100.0", power: 9 });
	m.channels.push(ch);
	importTable(m, "Name,RX Frequency\nRpt,444.1\n", "channels");
	assert.equal(ch.rxHz, 444100000);
	assert.equal(ch.txHz, 449000000);
	assert.equal(ch.rxTone, "100.0");
	assert.equal(ch.power, 9);
});

test("a new channel without a TX frequency in the file transmits where it listens, or not at all", () => {
	// no TX column: simplex on the row's frequency, never the blank channel's default
	let m = empty();
	let r = importTable(m, "Name,RX Frequency\nCalling,145.500\n");
	assert.equal(r.added, 1);
	assert.equal(m.channels[0].rxHz, 145500000);
	assert.equal(m.channels[0].txHz, 145500000);
	assert.equal(m.channels[0].rxOnly, false);
	// a TX cell that is empty or can't be read: listed, and the channel is receive only
	for (const cell of ["", "abc"]) {
		m = empty();
		r = importTable(m, `Name,RX Frequency,TX Frequency,RX Only\nCalling,145.500,${cell},No\n`);
		assert.deepEqual(r.problems.map((p) => [p.code, !!p.skipped]), [["bad_freq", false]]);
		assert.equal(m.channels[0].txHz, 145500000);
		assert.equal(m.channels[0].rxOnly, true);
	}
	// an existing channel keeps its TX frequency either way
	m = empty();
	const ch = newChannel({ number: 1, name: "Rpt", rxHz: 444000000, txHz: 449000000 });
	m.channels.push(ch);
	importTable(m, "Name,RX Frequency,TX Frequency\nRpt,444.1,\n");
	assert.equal(ch.txHz, 449000000);
	assert.equal(ch.rxOnly, false);
});

test("a new channel whose Mode can't be read is skipped, never added in another mode (#1416)", () => {
	// a file with no Mode column, or an empty cell, gives an FM channel that transmits
	for (const text of ["Name,RX Frequency,TX Frequency\nCalling,446.3,446.3\n", "Name,RX Frequency,TX Frequency,Mode\nCalling,446.3,446.3,\n"]) {
		const m = empty();
		assert.deepEqual(importTable(m, text).problems, []);
		assert.deepEqual(m.channels.map((c) => [c.mode, c.rxOnly]), [["fm", false]]);
	}
	const text = "Name,RX Frequency,TX Frequency,Mode\nCalling,446.3,446.3,NXDN\n";
	// an existing channel keeps its mode
	let m = empty();
	m.channels.push(newChannel({ number: 1, name: "Calling", mode: "dmr" }));
	let r = importTable(m, text);
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code, p.skipped]), [[2, "Mode", "bad_value", false]]);
	assert.deepEqual(m.channels.map((c) => [c.mode, c.rxOnly]), [["dmr", false]]);
	// a new one is listed and skipped, and the rows after it are still added
	m = empty();
	r = importTable(m, text + "Local,145.5,145.5,FM\n");
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code, p.skipped]), [[2, "Mode", "bad_value", true]]);
	assert.equal(r.added, 1);
	assert.deepEqual(m.channels.map((c) => [c.name, c.mode]), [["Local", "fm"]]);
});

test("an APRS symbol is one printable character", () => {
	const m = empty();
	// an earlier editor exported the symbol numbers of a CPS's record as they were
	const r = importTable(m, "Number,Name,Path 1,Symbol Table,Symbol\n1,Car,WIDE1-1,\x01,\x1D\n2,Home,WIDE1-1,\\,!\n3,None,WIDE1-1, ,\n");
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code]), [[2, "Symbol Table", "bad_value"], [2, "Symbol", "bad_value"]]);
	assert.deepEqual(m.aprs.map((a) => a.symTable + a.symCode), ["/>", "\\!", "/>"]);
});

test("Analog and Digital under Channel Type are read as FM and DMR (#2093)", () => {
	const m = empty();
	const r = importTable(m, "Name,RX Frequency,TX Frequency,Channel Type\nA,446.1,446.1,Analog\nB,446.2,446.2,Digital\nC,446.3,446.3, ANALOG \nD,446.4,446.4,digital\n");
	assert.deepEqual(r.problems, []);
	assert.deepEqual(m.channels.map((c) => [c.name, c.mode]), [["A", "fm"], ["B", "dmr"], ["C", "fm"], ["D", "dmr"]]);
	// the export keeps the editor's own words
	assert.deepEqual(parse(exportTable(m, "channels")).slice(1).map((row) => row[2]), ["FM", "DMR", "FM", "DMR"]);
});

test("Analog and Digital switch an existing channel's mode, as FM and DMR do (#2093)", () => {
	for (const [word, from, to] of [["Analog", "dmr", "fm"], ["Digital", "fm", "dmr"]]) {
		const m = empty();
		m.channels.push(newChannel({ number: 1, name: "Calling", mode: from }));
		assert.deepEqual(importTable(m, `Name,RX Frequency,Channel Type\nCalling,446.3,${word}\n`).problems, [], word);
		assert.deepEqual(m.channels.map((c) => c.mode), [to], word);
	}
});

test("Channel Type takes FM and DMR, and refuses words that name no mode the editor has (#2093)", () => {
	const head = "Name,RX Frequency,TX Frequency,Channel Type\n";
	for (const [word, mode] of [["FM", "fm"], ["dmr", "dmr"]]) {
		const m = empty();
		assert.deepEqual(importTable(m, `${head}Calling,446.3,446.3,${word}\n`).problems, [], word);
		assert.deepEqual(m.channels.map((c) => c.mode), [mode], word);
	}
	// "constructor" is a key every plain object has
	for (const word of ["NXDN", "D-Digital", "constructor"]) {
		const m = empty();
		const r = importTable(m, `${head}Calling,446.3,446.3,${word}\n`);
		assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code, p.params.allowed, p.skipped]), [[2, "Mode", "bad_value", "FM, DMR", true]], word);
		assert.deepEqual(m.channels, [], word);
	}
});

test("references by name, '#n' for duplicate names, and problems for unknown ones", () => {
	const m = empty();
	const c1 = newChannel({ number: 1, name: "Same" }), c2 = newChannel({ number: 2, name: "Same" }), c3 = newChannel({ number: 3, name: "Other" });
	m.channels.push(c1, c2, c3);
	m.zones.push({ name: "Z", channels: [c2, c3], slot: 0 });
	const text = exportTable(m, "zones");
	assert.match(text, /"?#2\|Other"?/);
	const r = importTable(m, 'Name,Channels\nZ,#2|other|Nope|Same\n');
	assert.deepEqual(m.zones[0].channels, [c2, c3]);
	assert.deepEqual(r.problems.map((p) => p.code), ["unknown_ref", "ambiguous_ref"]);
});

test("a name with the list separator is written as its number", () => {
	const m = empty();
	const a = newChannel({ number: 7, name: "A|B" });
	m.channels.push(a);
	m.zones.push({ name: "Z", channels: [a], slot: 0 });
	assert.match(exportTable(m, "zones"), /^Z,#7\r$/m);
	assert.deepEqual(importTable(m, exportTable(m, "zones")).problems, []);
	assert.deepEqual(m.zones[0].channels, [a]);
});

test("values: aliases, Yes/No, power names, tones, bad values reported with row and column", () => {
	const m = empty();
	const text = [
		"Channel Name;RX Freq;TX Freq;Mode;TX Power;Decode;Encode;CC;TS;RX Only;Bandwidth",
		"Simplex;446,00625;446,00625;fm;high;88,5;d23;;;yes;25",
		"Bad;abc;438.25;FM;Huge;12;D023N;;;maybe;20",
		";438.25;438.25;FM;;;;;;;",
	].join("\n");
	assert.equal(detect(text), "channels");
	const r = importTable(m, text);
	const [a] = m.channels;
	assert.equal(m.channels.length, 1);
	assert.deepEqual([a.rxHz, a.mode, a.power, a.rxTone, a.txTone, a.rxOnly, a.bw], [446006250, "fm", 9, "88.5", "D023N", true, 25]);
	// row 3 is new and its RX frequency is bad: reported and skipped; row 4 has no name
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code, !!p.skipped]), [
		[3, "RX Frequency (MHz)", "bad_freq", true], [3, "Power", "bad_value", false], [3, "RX Tone", "bad_tone", false],
		[3, "RX Only", "bad_bool", false], [3, "Bandwidth (kHz)", "bad_value", false], [4, "Name", "no_name", true],
	]);
	assert.deepEqual(r.unknown, []);
});

test("unknown headers are listed, and a file of no table is refused", () => {
	const m = empty();
	const r = importTable(m, "Name,ID,Favorite Color\nA,1,blue\n");
	assert.equal(r.table, "contacts");
	assert.deepEqual(r.unknown, ["Favorite Color"]);
	assert.equal(detect("Foo,Bar\n1,2\n"), null);
	assert.throws(() => importTable(m, "Foo,Bar\n1,2\n"), { code: "not_a_table" });
});

test("a CSV TX timeout rounds up to the 15 s steps the record stores (#924)", () => {
	const m = empty();
	const r = importTable(m, "Name,RX Frequency (MHz),TX Frequency (MHz),Timeout (s)\nA,446.0,446.0,100\nB,446.0,446.0,3825\nC,446.0,446.0,1\nD,446.0,446.0,\n", "channels");
	assert.deepEqual(r.problems, []);
	assert.deepEqual(m.channels.map((c) => c.tot), [105, 3825, 15, 0]);
	// 100 s is written as 7 units of 15 s, and reads back as the 105 s the editor shows
	const img = encode(m);
	assert.equal(img.bytes[channelAddr(1) + 0x1B], 7);
	assert.deepEqual(decode(img).channels.map((c) => c.tot), [105, 3825, 15, 0]);
});

test("a name too long in bytes is refused, as one too long in letters", () => {
	const m = empty();
	const r = importTable(m, `Number,Name,RX Frequency\n1,${"中".repeat(5)},444\n2,${"中".repeat(6)},444\n`);
	assert.deepEqual(m.channels.map((c) => c.name)[0], "中".repeat(5));
	assert.deepEqual(r.problems.map((p) => p.code), ["too_long"]);
});

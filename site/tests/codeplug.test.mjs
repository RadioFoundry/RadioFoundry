// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The codeplug editor's decoder and encoder (static/js/codeplug/), checked against the radio's own codeplug code on
// the host: tests/host/cpsSim stores a codeplug and lists what the radio reads (--detail), both ways. Fixtures from
// site/tests/fixtures.py; run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, writeFileSync, mkdtempSync, rmSync } from "node:fs";
import { spawnSync, spawn } from "node:child_process";
import { join } from "node:path";
import { tmpdir } from "node:os";

import { CodeplugImage, CODEPLUG_SPAN } from "../static/js/codeplug/image.js";
import { decode, encode, empty, moveTo, movePlan, written, remove, validate, newChannel, newContact, refNumber, listenBand } from "../static/js/codeplug/model.js";
import { getTone, putTone, parseTone, parseFreq, mhz, getCoord, coordBytes, putName, getName, nameBytes } from "../static/js/codeplug/fields.js";
import * as iddb from "../static/js/codeplug/iddb.js";
import { APRS_BASE, APRS_SIZE, blankChannel, channelAddr, decodeChannel, encodeChannel } from "../static/js/codeplug/records.js";
import { targets } from "../static/js/flasher/restore.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const fx = JSON.parse(readFileSync(join(DIR, "codeplug.json"), "utf8"));
const simImage = () => CodeplugImage.from(new Uint8Array(readFileSync(join(DIR, "codeplug_sim.bin"))).slice(0, CODEPLUG_SPAN));

// What cpsSim --detail prints for a model, as the radio would read it (core/codeplug/codeplug.c)
const POWER_LEVELS = 9;	// cpsSim's board
function detail(m, ids = [], db = []) {
	const out = [];
	const g = m.general;
	out.push(`general name "${g.radioName}" id ${g.dmrId} boot "${g.bootLine1}" "${g.bootLine2}"`);
	const tone = (t) => (t ? (t.startsWith("D") ? t : t) : "-");
	const used = new Set(m.channels.map((c) => c.number));
	for (const c of [...m.channels].sort((a, b) => a.number - b.number)) {
		const power = c.power === 0 ? 255 : Math.min(c.power - 1, POWER_LEVELS - 1);
		const alias = (c.aliasTs1 & 2 ? 1 : 0) | (c.aliasTs2 & 2 ? 2 : 0) | (c.aliasTs1 & 1 ? 4 : 0) | (c.aliasTs2 & 1 ? 8 : 0);
		const b = (x) => (x ? 1 : 0);
		out.push(`channel ${c.number} "${c.name}" rx ${c.rxHz} tx ${c.txHz} mode ${b(c.mode === "dmr")} bw ${b(c.bw === 25)}` +
			` power ${power} tot ${c.tot} rxtone ${tone(c.rxTone)} txtone ${tone(c.txTone)} cc ${c.colorCode} ts ${c.timeslot}` +
			` contact ${refNumber(c.contact)} list ${refNumber(c.rxList)} id ${c.dmrId} dmo ${b(c.dmo)} rxonly ${b(c.rxOnly)}` +
			` skip ${b(c.zoneSkip)} vox ${b(c.vox)} nobeep ${b(c.noBeep)} noeco ${b(c.noEco)} roam ${b(c.roam)}` +
			` burst ${b(c.toneBurst)} alias ${alias}`);
	}
	m.zones.forEach((z, i) => {
		const chs = z.channels.map(refNumber).filter((n) => used.has(n));
		out.push(`zone ${i} "${z.name}":` + chs.map((n) => " " + n).join(""));
	});
	const types = { group: 0, private: 1, all: 2 };
	for (const c of [...m.contacts].sort((a, b) => a.number - b.number)) {
		out.push(`contact ${c.number} "${c.name}" id ${c.type === "all" ? 0xFFFFFF : c.id} type ${types[c.type]} ts ${c.timeslot}`);
	}
	for (const l of [...m.rxLists].sort((a, b) => a.number - b.number)) {
		out.push(`list ${l.number} "${l.name}":` + l.contacts.map((c) => " " + refNumber(c)).join(""));
	}
	out.push(`iddb count ${db.length}`);
	const byId = new Map(db.map((r) => [r.id, r.text]));
	for (const id of ids) out.push(byId.has(id) ? `iddb ${id} "${byId.get(id)}"` : `iddb ${id} -`);
	return out.join("\n") + "\n";
}

// cpsSim on a flash image a simulated radio left (simRadio's close)
function simDetailFlash(flash, ids = []) {
	return simDetail({ bytes: flash }, ids);
}

function simRadioFrom(flash) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-img-"));
	const f = join(d, "flash.bin");
	writeFileSync(f, flash);
	const s = simRadio(["--image", f]);
	const close = s.close;
	s.close = async () => {
		const out = await close();
		rmSync(d, { recursive: true, force: true });
		return out;
	};
	return s;
}

function simDetail(image, ids = []) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-cp-"));
	try {
		const f = join(d, "image.bin");
		writeFileSync(f, image.bytes);
		const args = ["--image", f, "--detail", ...ids.flatMap((id) => ["--iddb", String(id)])];
		const r = spawnSync(fx.cpssim, args, { encoding: "utf8" });
		assert.equal(r.status, 0, r.stderr);
		return r.stdout;
	} finally {
		rmSync(d, { recursive: true, force: true });
	}
}

test("tone, frequency and coordinate fields", () => {
	const b = new Uint8Array(2);
	for (const t of ["", "67.0", "88.5", "254.1", "D023N", "D023I", "D754N"]) {
		putTone(b, 0, t);
		assert.equal(getTone(b, 0), t);
	}
	putTone(b, 0, "88.5");
	assert.deepEqual([...b], [0x85, 0x08]);	// BCD tenths, LE (open-firmware-cps.md 7.3.3)
	putTone(b, 0, "D023I");
	assert.deepEqual([...b], [0x23, 0xC0]);
	assert.equal(parseTone("d23"), "D023N");
	assert.equal(parseTone("100"), "100.0");
	assert.equal(parseTone("D089N"), null);
	assert.equal(parseTone("20"), null);
	assert.equal(parseFreq("446.00625"), 446006250);
	assert.equal(parseFreq("438500000"), 438500000);
	assert.equal(parseFreq("x"), null);
	assert.equal(mhz(446006250), "446.00625");
	assert.equal(mhz(438500000), "438.500");
	for (const x of [0, 33.7489, -84.3880, -0.0001]) {
		const [h, mi, l] = coordBytes(x);
		assert.ok(Math.abs(getCoord(h, mi, l) - x) < 0.00005);
	}
});

test("the radio's stored codeplug decodes as the radio reads it", () => {
	const m = decode(simImage());
	assert.equal(m.channels.length, 40);
	assert.equal(detail(m), fx.detail);
});

test("an unedited codeplug encodes to the same bytes", () => {
	const img = simImage();
	const out = encode(decode(img));
	assert.deepEqual(out.bytes, img.bytes);
	const blank = CodeplugImage.blank();
	assert.deepEqual(encode(decode(blank)).bytes, blank.bytes);
});

// A codeplug using every field the radio reads, built in the editor's model
function rich() {
	const m = empty();
	m.general = { ...m.general, radioName: "Q0RFDY", dmrId: 9991234, bootLine1: "Radio", bootLine2: "Foundry" };
	const tg91 = newContact({ name: "Worldwide", id: 91, type: "group" });
	const tg3100 = newContact({ name: "USA", id: 3100, type: "group", timeslot: 1 });
	const priv = newContact({ name: "Q0TST", id: 9991234, type: "private", timeslot: 2 });
	const all = newContact({ name: "All Call", type: "all" });
	m.contacts.push(tg91, tg3100, priv, all);
	const list = { number: null, name: "Local", contacts: [tg91, tg3100] };
	m.rxLists.push(list);
	const chs = [
		newChannel({ name: "Simplex", rxHz: 146520000, txHz: 146520000, bw: 25, rxTone: "100.0", txTone: "D023I", power: 9 }),
		newChannel({ name: "Repeater", rxHz: 442100000, txHz: 447100000, txTone: "88.5", tot: 180, vox: true, zoneSkip: true,
			toneBurst: true }),
		newChannel({ name: "DMR TG91", rxHz: 438500000, txHz: 438500000, mode: "dmr", colorCode: 7, timeslot: 2,
			contact: tg91, rxList: list, dmrId: 9991277, dmo: true, noBeep: true, noEco: true, aliasTs1: 2, aliasTs2: 3 }),
		newChannel({ name: "RX only", rxHz: 162550000, txHz: 162550000, rxOnly: true, power: 1 }),
	];
	m.channels.push(...chs);
	const far = newChannel({ name: "Bank 3", rxHz: 430000000, txHz: 430000000, number: 300 });
	m.channels.push(far);
	m.zones.push({ name: "Home", channels: [chs[0], chs[2], far] }, { name: "Weather", channels: [chs[3]] });
	return m;
}

test("an edited codeplug is read by the radio as written", () => {
	const m = rich();
	const img = encode(m);
	assert.equal(simDetail(img), detail(m));
	// and decodes back to the same model
	assert.equal(detail(decode(img)), detail(m));
	assert.equal(m.channels[4].number, 300);
	assert.equal(m.contacts.map((c) => c.number).join(), "1,2,3,4");
});

test("a channel's tone burst byte filled with 0xFF is not set, and is never written as 0xFF", () => {
	// open-firmware-cps.md 7.3.3: byte 0x2A bit 6, the firmware's guard for a writer that fills bytes it doesn't know
	const m = empty();
	m.channels.push(newChannel({ name: "Filled", rxHz: 145500000, txHz: 145500000 }));
	const r = encodeChannel(m.channels[0], blankChannel());
	r[0x2A] = 0xFF;
	const c = decodeChannel(r);
	assert.equal(c.toneBurst, false);
	assert.equal(encodeChannel(c, r.slice())[0x2A], 0x8F);
	c.toneBurst = true;
	const on = encodeChannel(c, r.slice());
	assert.equal(on[0x2A], 0xCF);
	assert.equal(decodeChannel(on).toneBurst, true);
	// a byte with other bits clear is as before
	r[0x2A] = 0x40;
	assert.equal(decodeChannel(r).toneBurst, true);
});

test("a channel's Accept invalid CRC is bits 5-4 of byte 0x2A = 2; 0xFF and 0xBF read as off", () => {
	// open-firmware-cps.md 7.3.3: 0xBF is what earlier writers left with the tone burst off
	const m = empty();
	m.channels.push(newChannel({ name: "Site", rxHz: 461462500, txHz: 461462500, mode: "dmr" }));
	const r = encodeChannel(m.channels[0], blankChannel());
	for (const b of [0xFF, 0xBF, 0x30, 0x10, 0x00]) {
		r[0x2A] = b;
		assert.equal(decodeChannel(r).acceptBadCrc, false, b.toString(16));
	}
	r[0x2A] = 0xBF;
	const c = decodeChannel(r);
	c.acceptBadCrc = true;
	const on = encodeChannel(c, r.slice());
	assert.equal(on[0x2A], 0xAF);
	assert.equal(decodeChannel(on).acceptBadCrc, true);
	assert.equal(decodeChannel(on).toneBurst, false);
	c.acceptBadCrc = false;
	assert.equal(encodeChannel(c, on.slice())[0x2A], 0x8F);
});

// APRS records (open-firmware-cps.md 7.3.8) as bytes: a CPS's form (symbol 29 of the alternate table, the position low
// byte first, 144.390 MHz in binary, callsigns 0x00 padded) and an earlier one of ours (characters, high byte first,
// BCD, space padded), the same settings
const aprsBytes = ({ pos, sym, freq, pad = 0 }) => Uint8Array.from([
	...Buffer.from("Car\xFF\xFF\xFF\xFF\xFF", "latin1"), 9, ...pos,
	...Buffer.from("WIDE1"), pad, 1, ...Buffer.from("WIDE2"), pad, 2, ...sym,
	...Buffer.from("Mobile".padEnd(24, "\xFF"), "latin1"), ...freq, 0x11, 0x22, 0x62, 0x53, 0x41,
]);
const CPS_APRS = { pos: [0xD3, 0x82, 0x19, 0xB9, 0x08, 0xCD], sym: [1, 29], freq: [0x58, 0x52, 0xDC, 0x00] };
const OLD_APRS = { pos: [0x19, 0x82, 0xD3, 0xCD, 0x08, 0xB9], sym: [0x5C, 0x3E], freq: [0x00, 0x90, 0x43, 0x14], pad: 0x20 };
const aprsImage = (bytes) => {
	const img = encode(empty());
	img.bytes.set(bytes, APRS_BASE);
	return img;
};
const aprsOut = (m) => encode(m).bytes.slice(APRS_BASE, APRS_BASE + APRS_SIZE);

test("an APRS record reads the same in the CPS's form and in our earlier one, and unchanged keeps its bytes", () => {
	for (const form of [CPS_APRS, OLD_APRS]) {
		const m = decode(aprsImage(aprsBytes(form)));
		const { name, ssid, lat, lon, symTable, symCode, comment, txHz, useFixed, ambiguity } = m.aprs[0];
		assert.deepEqual({ name, ssid, lat, lon, symTable, symCode, comment, txHz, useFixed, ambiguity }, { name: "Car", ssid: 9,
			lat: 51.0723, lon: -154.2233, symTable: "\\", symCode: ">", comment: "Mobile", txHz: 144390000, useFixed: true, ambiguity: 3 });
		assert.deepEqual(aprsOut(m), aprsBytes(form));
	}
	const read = (o) => decode(aprsImage(aprsBytes({ ...CPS_APRS, ...o }))).aprs[0];
	assert.deepEqual([read({ sym: [0, 58] }).symTable, read({ sym: [0, 58] }).symCode], ["/", "["]);
	// binary to 999.99999 MHz, above it BCD an earlier version of ours put there; the second is valid BCD too
	for (const [freq, hz] of [[[0, 0, 0, 0], 0], [[0x31, 0x23, 0x90, 0x02], 430006250], [[0xFF, 0xE0, 0xF5, 0x05], 999999990],
		[[0x00, 0xE1, 0xF5, 0x05], 0], [[0x00, 0x00, 0x00, 0x06], 60000000], [[0xFF, 0xFF, 0xFF, 0xFF], 0]]) assert.equal(read({ freq }).txHz, hz);
	// in our earlier form always BCD: 29.600 MHz, which as binary would be 433.84832 MHz, stays until an edit converts it
	const low = decode(aprsImage(aprsBytes({ ...OLD_APRS, freq: [0x00, 0x00, 0x96, 0x02] })));
	assert.equal(low.aprs[0].txHz, 29600000);
	assert.deepEqual(aprsOut(low), aprsBytes({ ...OLD_APRS, freq: [0x00, 0x00, 0x96, 0x02] }));
	low.aprs[0].ssid = 5;
	const converted = aprsBytes({ ...CPS_APRS, freq: [0x80, 0x2A, 0x2D, 0x00] });
	converted[0x08] = 5;
	assert.deepEqual(aprsOut(low), converted);
	assert.equal(decode(aprsImage(converted)).aprs[0].txHz, 29600000);
});

test("an edited APRS record is written in the CPS's form, an earlier one of ours upgraded", () => {
	for (const form of [CPS_APRS, OLD_APRS]) {
		const edit = (f) => {
			const m = decode(aprsImage(aprsBytes(form)));
			f(m.aprs[0]);
			return aprsOut(m);
		};
		const want = aprsBytes(CPS_APRS);
		want[0x08] = 5;
		assert.deepEqual(edit((a) => { a.ssid = 5; }), want);
		assert.deepEqual(edit((a) => { a.txHz = 432500000; }), aprsBytes({ ...CPS_APRS, freq: [0x50, 0xF1, 0x93, 0x02] }));
		assert.deepEqual(edit((a) => { a.txHz = 0; }), aprsBytes({ ...CPS_APRS, freq: [0, 0, 0, 0] }));
		assert.deepEqual(edit((a) => { a.lat = -1.5; a.lon = 2.0001; }), aprsBytes({ ...CPS_APRS, pos: [0x88, 0x93, 0x80, 0x01, 0x00, 0x01] }));
		assert.deepEqual(edit((a) => { a.symTable = "/"; a.symCode = "["; }), aprsBytes({ ...CPS_APRS, sym: [0, 58] }));
	}
	// a position no decimal value gives back (a fraction above 9999) keeps its bits, in the other order
	const m = decode(aprsImage(aprsBytes({ ...OLD_APRS, pos: [0x19, 0xFF, 0xFE, 0x80, 0x00, 0x00] })));
	m.aprs[0].comment = "Mobil";
	assert.deepEqual([...aprsOut(m).slice(0x09, 0x0F)], [0xFE, 0xFF, 0x19, 0x00, 0x00, 0x80]);
	// a path taken out, and one an earlier version left as spaces: 0x00 in both
	const p = decode(aprsImage(aprsBytes(OLD_APRS)));
	p.aprs[0].path2 = "";
	const one = aprsBytes(CPS_APRS);
	one.fill(0, 0x16, 0x1D);
	assert.deepEqual(aprsOut(p), one);
	const blank = aprsBytes(OLD_APRS);
	blank.set([0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0], 0x16);
	const q = decode(aprsImage(blank));
	assert.deepEqual(aprsOut(q), blank);
	q.aprs[0].ssid = 5;
	one[0x08] = 5;
	assert.deepEqual(aprsOut(q), one);
	// a new record
	const n = empty();
	n.aprs.push({ ...decode(aprsImage(aprsBytes(OLD_APRS))).aprs[0], number: null });
	const made = aprsBytes(CPS_APRS);
	made.fill(0, 0x3B, 0x3D);
	assert.deepEqual(aprsOut(n), made);
});

test("an APRS record with an overlay symbol stays in our earlier form", () => {
	const overlay = { ...OLD_APRS, sym: [0x33, 0x23] };	// '3' on '#'
	const m = decode(aprsImage(aprsBytes(overlay)));
	assert.deepEqual([m.aprs[0].symTable, m.aprs[0].symCode, m.aprs[0].lat], ["3", "#", 51.0723]);
	assert.deepEqual(aprsOut(m), aprsBytes(overlay));
	m.aprs[0].txHz = 432500000;
	const edited = aprsBytes({ ...overlay, freq: [0x00, 0x00, 0x25, 0x43], pad: 0 });
	assert.deepEqual(aprsOut(m), edited);
	assert.deepEqual([decode(aprsImage(edited)).aprs[0].lon, decode(aprsImage(edited)).aprs[0].txHz], [-154.2233, 432500000]);
	// an overlay put on a CPS's record, and taken off again
	const c = decode(aprsImage(aprsBytes(CPS_APRS)));
	Object.assign(c.aprs[0], { symTable: "3", symCode: "#" });
	assert.deepEqual(aprsOut(c), aprsBytes({ ...overlay, pad: 0 }));
	// so does any other table byte that isn't the CPS's 0 or 1
	for (const table of [0x02, 0x20, 0xFF]) {
		const other = { ...OLD_APRS, sym: [table, 0x3E], freq: [0x00, 0x00, 0x96, 0x02] };
		const o = decode(aprsImage(aprsBytes(other)));
		assert.deepEqual([o.aprs[0].lat, o.aprs[0].txHz], [51.0723, 29600000]);
		o.aprs[0].txHz = 432500000;
		assert.deepEqual(aprsOut(o), aprsBytes({ ...other, freq: [0x00, 0x00, 0x25, 0x43], pad: 0 }));
	}
	m.aprs[0].symTable = "\\";
	m.aprs[0].symCode = ">";
	assert.deepEqual(aprsOut(m), aprsBytes({ ...CPS_APRS, freq: [0x50, 0xF1, 0x93, 0x02] }));
});

test("an edit rewrites only what changed", () => {
	const img = encode(rich());
	const m = decode(img);
	m.channels.find((c) => c.name === "Repeater").txTone = "123.0";
	const out = encode(m).bytes;
	const diff = [];
	for (let i = 0; i < out.length; i++) if (out[i] !== img.bytes[i]) diff.push(i);
	assert.ok(diff.length > 0 && diff.length <= 2, `changed bytes: ${diff.length}`);
});

test("deleting records clears every reference to them", () => {
	const m = decode(encode(rich()));
	const tg91 = m.contacts.find((c) => c.id === 91);
	remove(m, "contacts", [tg91]);
	const dmr = m.channels.find((c) => c.mode === "dmr");
	assert.equal(dmr.contact, null);
	assert.equal(m.rxLists[0].contacts.length, 1);
	remove(m, "channels", [dmr]);
	assert.deepEqual(m.zones[0].channels.map(refNumber), [1, 300]);
	const img = encode(m);
	assert.equal(simDetail(img), detail(m));
});

test("validation finds the problems the radio would refuse", () => {
	const m = rich();
	assert.equal(validate(m).filter((p) => p.level === "error").length, 0);
	m.channels[0].rxHz = 0;
	m.channels[1].txTone = "12";
	m.contacts[0].id = 0;
	m.zones[0].channels = Array(81).fill(m.channels[0]);
	const codes = validate(m).filter((p) => p.level === "error").map((p) => p.code).sort();
	assert.deepEqual(codes, ["bad_freq", "bad_tone", "id_range", "too_many"]);
});

test("a DMR channel without a TX contact is warned only when its RX group list gives PTT no target (#1934)", () => {
	const m = empty();
	const [group, priv, all] = [["group", 91], ["private", 1234567], ["all", 0xFFFFFF]].map(([type, id]) => newContact({ name: type, type, id }));
	const ch = (name, fields) => newChannel({ name, mode: "dmr", ...fields });
	const list = (...contacts) => ({ number: null, name: "L", contacts });
	m.channels.push(ch("contact", { contact: group }), ch("group", { rxList: list(group) }), ch("private first", { rxList: list(priv, group) }),
		ch("all call", { rxList: list(all) }), ch("missing first", { rxList: list(7, group) }), ch("rx only", { rxOnly: true }), newChannel({ name: "fm" }),
		ch("no list"), ch("empty list", { rxList: list() }), ch("private", { rxList: list(priv) }), ch("missing", { rxList: list(7) }), ch("missing list", { rxList: 7 }));
	assert.deepEqual(validate(m).filter((p) => p.code === "no_contact").map((p) => p.item.name), ["no list", "empty list", "private", "missing", "missing list"]);
	// a TX contact that isn't stored has its own warning
	m.channels = [ch("missing contact", { contact: 7 })];
	assert.deepEqual(validate(m).filter((p) => p.table === "channels").map((p) => p.code), ["dangling"]);
});

test("the air band and broadcast FM are receive only: a DMR channel there is warned", () => {
	assert.deepEqual([64990000, 65000000, 107990000, 108000000, 136990000, 137000000].map(listenBand), [null, "bcast", "bcast", "air", "air", null]);
	const m = empty();
	const ch = (name, rxHz, mode, rxOnly) => newChannel({ name, rxHz, txHz: rxHz, mode, rxOnly });
	m.channels.push(ch("c0", 118100000, "fm", true), ch("c1", 98500000, "fm", false), ch("c2", 121500000, "dmr", true), ch("c3", 146520000, "fm", false));
	const warned = validate(m).filter((p) => p.code.startsWith("listen_")).map((p) => [p.item.name, p.code]);
	assert.deepEqual(warned, [["c2", "listen_dmr_air"]]);
});

test("a channel read with RX in a listen band and another TX frequency gets RX Only and TX on RX (#924)", () => {
	const m = empty();
	// as a radio or an older editor stored it: RX in the air band, TX left on 446.00625, not RX only
	m.channels.push(newChannel({ name: "Air", rxHz: 122950000, txHz: 446006250, rxOnly: false }),
		newChannel({ name: "Split", rxHz: 146520000, txHz: 446006250, rxOnly: false }),
		newChannel({ name: "TxAir", rxHz: 146520000, txHz: 121500000, rxOnly: false }));
	const back = decode(encode(m));
	assert.deepEqual(back.channels.map((c) => [c.name, c.txHz, c.rxOnly]),
		[["Air", 122950000, true], ["Split", 446006250, false], ["TxAir", 121500000, true]]);
	// and the image saved or written from it says the same
	assert.deepEqual(decode(encode(back)).channels.map((c) => c.txHz), [122950000, 446006250, 121500000]);
});

test("the DMR ID database is found by the radio across both areas", () => {
	const img = CodeplugImage.blank();
	const records = [];
	for (let i = 0; i < 17500; i++) records.push({ id: 9870000 + 7 * i, text: `K${String(i).padStart(5, "0")} Op${i % 10}` });
	records.push({ id: 9991234, text: "Q0TST Charlie Lawson Atlanta GA" }, { id: 9991234, text: "duplicate" });
	records.push({ id: 2, text: "Ünïcode/Ä-test" });
	const r = iddb.write(img, records, { textLen: 16 });
	assert.equal(r.count, 17502);
	assert.equal(r.rec, 15);
	assert.ok(img.size > CODEPLUG_SPAN || r.top <= CODEPLUG_SPAN);
	const ids = [2, 9870000, 9870000 + 7 * 17474, 9870000 + 7 * 17475, 9870000 + 7 * 17499, 9991234, 9870001];
	const got = simDetail(img, ids).split("\n").filter((l) => l.startsWith("iddb"));
	assert.deepEqual(got, [
		"iddb count 17502",
		'iddb 2 "Unicode A test"',
		'iddb 9870000 "K00000 Op0"',
		`iddb ${9870000 + 7 * 17474} "K17474 Op4"`,
		`iddb ${9870000 + 7 * 17475} "K17475 Op5"`,
		`iddb ${9870000 + 7 * 17499} "K17499 Op9"`,
		'iddb 9991234 "Q0TST Charlie La"',
		"iddb 9870001 -",
	]);
	const back = iddb.read(img.bytes);
	assert.equal(back.length, 17502);
	assert.deepEqual(back[0], { id: 2, text: "Unicode A test" });
	assert.deepEqual(iddb.readHeader(img.bytes), { format: "N", rec: 15, count: 17502, textLen: 16 });

	// A record size no editor text length gives (qdmr takes any): 41 bytes = 50 whole characters and 4 spare bits.
	// The radio rounds down, and a read must not run into the next record
	const odd = CodeplugImage.from(new Uint8Array(0));
	iddb.write(odd, [{ id: 1, text: "A".repeat(48) }, { id: 2, text: "B".repeat(48) }], { textLen: 48 });
	const oh = odd.bytes.subarray(iddb.AREA1, iddb.AREA1 + iddb.HEADER);
	const rec39 = odd.bytes.slice(iddb.AREA1 + iddb.HEADER, iddb.AREA1 + iddb.HEADER + 2 * 39);
	oh[3] = 41 + 0x4A;
	odd.bytes.fill(0, iddb.AREA1 + iddb.HEADER, iddb.AREA1 + iddb.HEADER + 2 * 41);
	odd.bytes.set(rec39.subarray(0, 39), iddb.AREA1 + iddb.HEADER);
	odd.bytes.set(rec39.subarray(39), iddb.AREA1 + iddb.HEADER + 41);
	assert.equal(iddb.readHeader(odd.bytes).textLen, 50);
	assert.deepEqual(iddb.read(odd.bytes), [{ id: 1, text: "A".repeat(48) }, { id: 2, text: "B".repeat(48) }]);
	// the room a radio has bounds it
	const small = CodeplugImage.blank();
	const cut = iddb.write(small, records, { textLen: 48, end: iddb.AREA2 + 39 * 10 });
	assert.equal(cut.count, iddb.capacity(39, iddb.AREA2 + 39 * 10));
	assert.ok(cut.dropped > 0);
});

test("longer database text is kept up to 48 characters", () => {
	const img = CodeplugImage.blank();
	iddb.write(img, [{ id: 9991234, text: "Q0TST Charlie Lawson Atlanta Georgia United States" }], { textLen: 48 });
	const got = simDetail(img, [9991234]).split("\n").filter((l) => l.startsWith("iddb 9"));
	assert.deepEqual(got, ['iddb 9991234 "Q0TST Charlie Lawson Atlanta Georgia United Stat"']);
});

test("a name keeps Latin-1 middot and degree bytes, not the font glyph bytes", () => {
	// "·" (U+00B7) and "°" (U+00B0) are Latin-1 bytes B7 and B0; putName must keep them as such (TEXT_TO_BYTE no longer
	// maps them), and getName must read them back as the characters
	const n = new Uint8Array(16).fill(0xFF);
	putName(n, 0, n.length, "A·B°C");
	assert.equal(n[1], 0xB7);
	assert.equal(n[3], 0xB0);
	assert.equal(getName(n, 0, n.length), "A·B°C");
});

test("a Chinese name round-trips as UTF-8 and nameBytes counts it in bytes", () => {
	// 中 = E4 B8 AD, 道 = E9 81 93
	assert.equal(nameBytes("中道"), 6);
	assert.equal(nameBytes("A·B"), 3);	// the middot kept as one Latin-1 byte
	const n = new Uint8Array(16).fill(0xFF);
	putName(n, 0, n.length, "中道");
	assert.deepEqual([...n.slice(0, 6)], [0xE4, 0xB8, 0xAD, 0xE9, 0x81, 0x93]);
	assert.equal(getName(n, 0, n.length), "中道");
	// a mixed Latin-1 and UTF-8 name round-trips too
	const m = new Uint8Array(16).fill(0xFF);
	putName(m, 0, m.length, "A中");
	assert.deepEqual([...m.slice(0, 4)], [0x41, 0xE4, 0xB8, 0xAD]);
	assert.equal(getName(m, 0, m.length), "A中");
});

test("font glyph bytes 0x80-0x85 round-trip, a name's 0xFF terminator stops reading", () => {
	// 0x80-0x85 are the font's extra glyphs with no Latin-1 byte (…, middle dot, →, degree, ⤒, ⤓). A codeplug that
	// already holds them must decode and save back to the same bytes, not turn them into '?'
	for (const b of [0x80, 0x81, 0x82, 0x83, 0x84, 0x85]) {
		const field = new Uint8Array(16).fill(0xFF);
		field[0] = b;
		const text = getName(field, 0, field.length);
		const saved = new Uint8Array(16).fill(0xFF);
		putName(saved, 0, saved.length, text);
		assert.equal(saved[0], b, `glyph byte 0x${b.toString(16)} round-trips`);
	}
	// ÿ (U+00FF) is the name terminator, not a Latin-1 letter the field can hold: putName writes '?' for it
	const y = new Uint8Array(16).fill(0xFF);
	putName(y, 0, y.length, "ÿ");
	assert.equal(y[0], 0x3F);
	assert.equal(getName(y, 0, y.length), "?");
	assert.equal(nameBytes("ÿ"), 1);
});

// --- Reaching the radio (transport.js) against a simulated radio ---

import { CpsSerial, changes, writeRanges, TransportError, keepIdentity, keepFor, identityDiffers, identityBytes, withIdentity } from "../static/js/codeplug/transport.js";
import { decodeArea, putArea } from "../static/js/codeplug/kv.js";
import { concat } from "../static/js/flasher/bytes.js";
import { FakeCpsRadio } from "../static/js/codeplug/fakecps.js";
import { makeBundle } from "../static/js/flasher/backup.js";
import { CONVERTERS } from "../static/js/flasher/codeplug.js";
import { FastLink, FastError, FAST_CMD, FAST_OP } from "../static/js/codeplug/fastlink.js";
import { encodeBlock, decodeBlock } from "../static/js/flasher/lz4.js";
import { Link, browserErrorKey, parseFrames } from "../static/js/flasher/link.js";
import { updateFor } from "../static/js/flasher/version.js";

const RADIOS = [
	{ id: "dm1701", codeplug: { base: 0, end: 0xE00000, names: ["DM-1701", "dm1701"] } },
	{ id: "dm32", codeplug: { base: 0x700000, end: 0xF00000, names: ["DM-32UV", "dm32"] } },
	{ id: "sim", codeplug: { base: 0, end: 0xE00000, names: ["sim"] } },
];

// cpsSim as a radio on a serial port: its stdin and stdout as a stream (buf, clear, take, write, close). The flash is
// dumped to a file when the stream closes. drop(frame bytes) -> true loses that write on the way, as an overrun would
// drop: a request that never reaches the radio; mute: a request the radio takes whose answer is lost
function simRadio(args = [], { drop = null, mute = null } = {}) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-fast-"));
	const dump = join(d, "flash.bin");
	const p = spawn(fx.cpssim, [...args, "--dump", dump], { stdio: ["pipe", "pipe", "inherit"] });
	const s = {
		buf: new Uint8Array(0),
		clear() { s.buf = new Uint8Array(0); },
		take(n) {
			const o = s.buf.slice(0, n);
			s.buf = s.buf.slice(n);
			return o;
		},
		muted: false,
		async write(data) {
			if (drop?.(data)) return;
			s.muted = !!mute?.(data);
			p.stdin.write(data);
		},
		// the flash as the radio left it
		async close() {
			const done = new Promise((r) => p.on("close", r));
			p.stdin.end();
			await done;
			const flash = new Uint8Array(readFileSync(dump));
			rmSync(d, { recursive: true, force: true });
			return flash;
		},
	};
	p.stdout.on("data", (b) => { if (!s.muted) s.buf = concat(s.buf, new Uint8Array(b)); });
	return s;
}

const flashImage = (flash) => CodeplugImage.from(flash.slice(0, CODEPLUG_SPAN));

test("a radio with its codeplug at a base reads and writes at that base", async () => {
	const start = encode(rich());
	const radio = new FakeCpsRadio({ board: "DM-32UV", base: 0x700000, end: 0xF00000, image: start.bytes, cable: true });
	radio.spi.fill(0x5A, 0x700000 + 0x604B, 0x700000 + 0x6100);	// the radio's own settings block
	const tr = new CpsSerial(radio.stream(), { cable: true });
	const { radio: r } = await tr.identify(RADIOS);
	assert.equal(r.id, "dm32");
	const read = await tr.read();
	const m = decode(read);
	assert.equal(detail(m), detail(decode(start)));

	m.channels.find((c) => c.name === "Repeater").name = "Repeater 2";
	m.contacts.push(newContact({ name: "Local 9", id: 9 }));
	const want = encode(m);
	want.bytes.fill(0x00, 0x604B, 0x6060);	// a file's stale settings bytes must never reach the radio
	const res = await tr.write(want, read);
	assert.ok(res.bytes < 64, `bytes sent: ${res.bytes}`);
	assert.ok(radio.writes.every(([a]) => a >= 0x700000), "every write at the base");
	await tr.verify(want, res.plan);
	await tr.finish();
	assert.equal(radio.reloads, 1);
	assert.ok(radio.spi.subarray(0x700000 + 0x604B, 0x700000 + 0x6100).every((x) => x === 0x5A), "settings block kept");
	assert.equal(detail(decode(await tr.read())), detail(m));
});

test("the radio's release reaches the editor, which offers a newer one (editor update notice)", async () => {
	const tr = new CpsSerial(new FakeCpsRadio({ board: "DM-1701", release: "v26.8" }).stream());
	await tr.identify(RADIOS);
	assert.equal(tr.probe.version.release, "v26.8");
	const releases = [{ board: tr.radio.id, version: "v26.10", variant: "full" }, { board: tr.radio.id, version: "v26.11", variant: "fm" }];
	assert.equal(updateFor(releases, tr.radio.id, tr.probe.version.release)?.version, "v26.10");
	const dev = new CpsSerial(new FakeCpsRadio({ board: "DM-1701" }).stream());
	await dev.identify(RADIOS);
	assert.equal(dev.probe.version.release, undefined, "a developer's build names no release");
	const built = new CpsSerial(new FakeCpsRadio({ board: "DM-1701", gitTime: 1000 }).stream());
	await built.identify(RADIOS);
	assert.equal(built.probe.version.git_time, "1000");
	assert.equal(updateFor([{ board: built.radio.id, version: "v26.10", git_time: 2000 }], built.radio.id, built.probe.version.release,
		Number(built.probe.version.git_time))?.version, "v26.10");
});

test("an ID database goes to the radio and nothing past its room", async () => {
	const radio = new FakeCpsRadio({ board: "dm1701" });
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	const img = encode(rich());
	const recs = Array.from({ length: 20000 }, (_, i) => ({ id: 9900000 + i, text: `W${i} Name` }));
	iddb.write(img, recs, { textLen: 32 });
	await tr.write(img, null, { iddb: true });
	// its header erased before anything else of it and its sector written last (iddb-compact.md 4.3): a write cut
	// short leaves no database, never a new header over old records
	const db = radio.writes.filter(([a]) => a >= iddb.AREA1);
	assert.deepEqual(db[0], [iddb.AREA1, 32], "the header erased first");
	assert.ok(db[db.length - 1][0] < iddb.AREA1 + 4096, "the header's sector last");
	const steps = [];
	const back = await tr.read({ progress: (n, total) => steps.push([n, total]) });
	assert.ok(steps.every(([n, t], i) => t === steps[0][1] && (!i || n >= steps[i - 1][0])), "CPS read progress");
	assert.equal(steps.at(-1)[0], steps[0][1]);
	assert.equal(iddb.read(back.bytes).length, 20000);
	assert.deepEqual(iddb.read(back.bytes)[19999], { id: 9919999, text: "W19999 Name" });
	// the codeplug first, the database after it (a read that offers the database): the same bytes
	const part = await tr.read({ iddb: false });
	assert.ok(tr.iddbBytes(part) > 20000 * 24, `database bytes ${tr.iddbBytes(part)}`);
	await tr.readIddb(part);
	assert.deepEqual(part.bytes, back.bytes);
	const tiny = new CpsSerial(new FakeCpsRadio({ board: "dm1701" }).stream());
	await tiny.identify([{ id: "x", codeplug: { base: 0, end: 0xD9000, names: ["dm1701"] } }]);
	await assert.rejects(tiny.write(img, null, { iddb: true }), (e) => e instanceof TransportError && e.code === "iddb_too_big");
});

test("a radio swapped on the cable is told apart by its chip UID", async () => {
	// one cable, two radios: the stream answers for whichever is plugged in
	const a = new FakeCpsRadio({ board: "DM-1701", image: encode(rich()).bytes, uid: 0x11 });
	const other = rich();
	other.channels[0].name = "Other radio";
	const b = new FakeCpsRadio({ board: "DM-1701", image: encode(other).bytes, uid: 0x22 });
	let on = a;
	const sa = a.stream(), sb = b.stream();
	const cable = {
		get buf() { return (on === a ? sa : sb).buf; },
		clear() { (on === a ? sa : sb).clear(); },
		take(n) { return (on === a ? sa : sb).take(n); },
		write(d) { return (on === a ? sa : sb).write(d); },
		async close() {},
	};
	const tr = new CpsSerial(cable);
	const uidA = await tr.who(RADIOS);
	const seen = await tr.read({ iddb: false });
	on = b;
	const uidB = await tr.who(RADIOS);
	assert.ok(uidA && uidB && uidA !== uidB);
	// what a write against the first radio's bytes would leave on the second: the channel it never sent
	const want = encode(rich());
	const stale = await tr.plan(want, seen);
	assert.equal(stale.bytes, 0, "nothing differs from the first radio's bytes");
	const res = await tr.write(want, await tr.read({ iddb: false }));
	assert.ok(res.bytes > 0);
	assert.equal(detail(decode(await tr.read({ iddb: false }))), detail(decode(want)));
});

// The dialog's check before a move: where the block lands, whether anything changes (a move that changes nothing keeps
// the undo history) and, when the block can't start at the number entered, the nearest one below it that it can
test("Move To plan: where the block lands, with nothing moved", () => {
	const m = empty();
	for (let i = 1; i <= 4; i++) m.channels.push(newChannel({ name: `ch${i}`, number: i }));
	const [a, b] = m.channels;
	assert.deepEqual(movePlan(m, "channels", [a, b], 4), { lands: 3, moves: true, last: 3 });
	assert.deepEqual(movePlan(m, "channels", [a, b], 2), { lands: 2, moves: true });
	assert.deepEqual(movePlan(m, "channels", [a, b], 1), { lands: 1, moves: false });
	assert.deepEqual(m.channels.map((c) => c.number), [1, 2, 3, 4], "nothing moved");
	m.zones.push(...["Z1", "Z2", "Z3"].map((name) => ({ name, channels: [] })));
	assert.deepEqual(movePlan(m, "zones", [m.zones[0], m.zones[1]], 3), { lands: 2, moves: true, last: 2 });
	assert.deepEqual(movePlan(m, "zones", [m.zones[2]], 3), { lands: 3, moves: false });
	assert.deepEqual(m.zones.map((z) => z.name), ["Z1", "Z2", "Z3"]);
});

test("Move To: a block goes to a number in one step, and what refers to the moved records keeps them", () => {
	const table = (n) => {
		const m = empty();
		for (let i = 1; i <= n; i++) m.channels.push(newChannel({ name: `ch${i}`, number: i }));
		return m;
	};
	const names = (m) => m.channels.map((c) => `${c.number}:${c.name}`).join(" ");
	const pick = (m, ...ns) => ns.map((n) => m.channels.find((c) => c.name === `ch${n}`));
	let m = table(6);
	moveTo(m, "channels", pick(m, 5, 3), 2);	// up, apart: a block, in the order given (the order shown)
	assert.equal(names(m), "1:ch1 2:ch5 3:ch3 4:ch2 5:ch4 6:ch6");
	m = table(6);
	moveTo(m, "channels", pick(m, 1, 2), 4);	// down: the first of them gets the number asked for
	assert.equal(names(m), "1:ch3 2:ch4 3:ch5 4:ch1 5:ch2 6:ch6");
	m = table(4);
	moveTo(m, "channels", pick(m, 1, 2), 4);	// no room for the block after it: the end
	assert.equal(names(m), "1:ch3 2:ch4 3:ch1 4:ch2");
	moveTo(m, "channels", pick(m, 2), 1);
	assert.equal(names(m), "1:ch2 2:ch3 3:ch4 4:ch1");
	m = table(3);
	moveTo(m, "channels", m.channels, 2);		// every row: nowhere to go
	assert.equal(names(m), "1:ch1 2:ch2 3:ch3");
	// gaps in the numbers stay where they are; a number nobody holds is taken as entered, with the free ones after it,
	// and nothing else moves
	m = table(4);
	[1, 2, 10, 20].forEach((n, i) => (m.channels[i].number = n));
	moveTo(m, "channels", pick(m, 1), 15);
	assert.equal(names(m), "2:ch2 10:ch3 15:ch1 20:ch4");
	m = table(9);
	[1, 2, 3, 4, 5, 6, 101, 102, 103].forEach((n, i) => (m.channels[i].number = n));
	moveTo(m, "channels", pick(m, 5), 50);
	assert.equal(names(m), "1:ch1 2:ch2 3:ch3 4:ch4 6:ch6 50:ch5 101:ch7 102:ch8 103:ch9");
	moveTo(m, "channels", pick(m, 1, 2, 3), 100);	// 101 and 102 are held: the next free ones
	assert.equal(names(m), "4:ch4 6:ch6 50:ch5 100:ch1 101:ch7 102:ch8 103:ch9 104:ch2 105:ch3");
	// a table sorted by name moves its rows in that order
	m = table(3);
	m.channels.forEach((c, i) => (c.name = ["C", "B", "A"][i]));
	moveTo(m, "channels", [...m.channels].sort((a, b) => a.name.localeCompare(b.name)), 1);
	assert.deepEqual(m.channels.map((c) => `${c.number}:${c.name}`), ["1:A", "2:B", "3:C"]);
	// records without a number (an import past the table's end) stay last: no numbered record loses its number
	m = table(1026);
	m.channels.at(-2).number = m.channels.at(-1).number = null;
	moveTo(m, "channels", [m.channels.at(-2)], 900);
	assert.equal(m.channels.find((c) => c.name === "ch1").number, 1);
	assert.equal(m.channels.find((c) => c.name === "ch1025").number, 900);
	assert.equal(m.channels.filter((c) => c.number === null).length, 2, "the table is full: the last numbered record has no number left");
	// a zone, a contact and a list of the codeplug still name the same records once it is written and read
	m = rich();
	const refs = (x) => JSON.stringify([x.zones.map((z) => [z.name, z.channels.map((c) => c.name)]), x.rxLists.map((l) => l.contacts.map((c) => c.name)),
		x.channels.map((c) => [c.name, c.contact?.name, c.rxList?.name]).sort()]);
	const before = refs(m);
	moveTo(m, "channels", [m.channels.at(-1)], 1);
	moveTo(m, "contacts", [m.contacts[0]], m.contacts.length);
	assert.equal(refs(decode(encode(m))), before);
	const zones = m.zones.map((z) => z.name);
	m.zones.push({ name: "Last", channels: [] });
	moveTo(m, "zones", [m.zones.at(-1)], 1);
	assert.deepEqual(m.zones.map((z) => z.name), ["Last", ...zones]);
});

test("one codeplug into several radios keeps each radio's name, DMR ID and boot text", async () => {
	const own = rich();
	Object.assign(own.general, { radioName: "Q1AAA", dmrId: 9991234, bootLine1: "Unit 7", bootLine2: "Fleet" });
	const radio = new FakeCpsRadio({ board: "DM-1701", image: encode(own).bytes });
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	const have = await tr.read({ iddb: false });
	const fleet = rich();
	Object.assign(fleet.general, { radioName: "BASE", dmrId: 9990001, bootLine1: "Base", bootLine2: "" });
	fleet.channels[0].name = "Fleet ch 1";
	const file = encode(fleet), want = keepIdentity(file, have);
	assert.ok((await tr.plan(want, have)).bytes < (await tr.plan(file, have)).bytes);
	const res = await tr.write(want, have);
	await tr.verify(want, res.plan);
	const back = decode(await tr.read({ iddb: false }));
	assert.deepEqual([back.general.radioName, back.general.dmrId, back.general.bootLine1, back.general.bootLine2],
		["Q1AAA", 9991234, "Unit 7", "Fleet"]);
	assert.equal(back.channels[0].name, "Fleet ch 1");
	assert.equal(back.general.groupHang, fleet.general.groupHang);
});

test("keeping a radio's identity keeps its P25 and NXDN unit IDs, and the file's other settings", () => {
	const image = (p25, nxdn, change = () => {}) => {
		const m = rich();
		m.modeSettings[2].unitId = p25;
		m.modeSettings[4].unitId = nxdn;
		change(m);
		return encode(m);
	};
	const units = (img) => [decode(img).modeSettings[2].unitId, decode(img).modeSettings[4].unitId];
	const file = image(1111, 2222, (m) => (m.general.arsServer = 200));
	const radio = image(3333, 4444);
	let kept = keepIdentity(file, radio);
	assert.deepEqual(units(kept), [3333, 4444]);
	assert.equal(decode(kept).general.arsServer, 200);
	assert.deepEqual(units(file), [1111, 2222], "the file itself isn't changed");
	assert.ok(identityDiffers(file, kept), "only the unit IDs differ: still offered");
	// a radio without one doesn't get the file's: it would transmit the other radio's ID
	assert.deepEqual(units(keepIdentity(file, image(3333, 0))), [3333, 0]);
	assert.deepEqual(units(keepIdentity(file, CodeplugImage.blank())), [0, 0]);
	// a file without one gets the radio's
	assert.deepEqual(units(keepIdentity(image(0, 0, (m) => (m.general.arsServer = 200)), radio)), [3333, 4444]);
	kept = keepIdentity(radio, radio);
	assert.ok(!identityDiffers(radio, kept));
});

// What the user edited since the codeplug was opened is written as edited, kept or not: a radio read, its own P25 ID and
// name changed, then written back with the keep choice remembered (the write found nothing to send)
test("keeping a radio's identity keeps what the user didn't edit", () => {
	const image = (p25, change = () => {}) => {
		const m = rich();
		m.modeSettings[2].unitId = p25;
		Object.assign(m.general, { radioName: "Q1AAA", dmrId: 9991234 });
		change(m);
		return encode(m);
	};
	const radio = image(3333);
	const edited = image(1234, (m) => (m.general.radioName = "Q1BBB"));
	const kept = keepIdentity(edited, radio, { base: radio });
	assert.equal(decode(kept).modeSettings[2].unitId, 1234);
	assert.deepEqual([decode(kept).general.radioName, decode(kept).general.dmrId], ["Q1BBB", 9991234], "the DMR ID wasn't edited");
	// a file opened for a fleet, unedited: each radio keeps its own
	const fleet = image(1111, (m) => Object.assign(m.general, { radioName: "BASE", dmrId: 9990001 }));
	const own = keepIdentity(fleet, radio, { base: fleet });
	assert.deepEqual([decode(own).modeSettings[2].unitId, decode(own).general.radioName, decode(own).general.dmrId], [3333, "Q1AAA", 9991234]);
});

// A write moves the baseline: a name or ID edited for one radio is written to that radio, and the next radio written
// with Keep keeps its own until the user edits again
test("after a write, the next radio that keeps its identity keeps its own", () => {
	const image = (name, dmrId, p25) => {
		const m = rich();
		m.modeSettings[2].unitId = p25;
		Object.assign(m.general, { radioName: name, dmrId });
		return encode(m);
	};
	const who = (img) => [decode(img).general.radioName, decode(img).general.dmrId, decode(img).modeSettings[2].unitId];
	const a = image("Q1AAA", 9991234, 3333), b = image("Q1CCC", 9995555, 5555);
	const m = decode(a);
	m.general.radioName = "Q1BBB";
	m.general.dmrId = 9991235;
	m.modeSettings[2].unitId = 1234;
	const toA = keepFor(encode(m), a, m.opened).kept;
	assert.deepEqual(who(toA), ["Q1BBB", 9991235, 1234], "edited for this radio");
	written(m, toA);
	assert.deepEqual(who(keepFor(encode(m), b, m.opened).kept), ["Q1CCC", 9995555, 5555], "the next radio keeps its own");
	m.general.radioName = "Q1DDD";
	assert.deepEqual(who(keepFor(encode(m), b, m.opened).kept), ["Q1DDD", 9995555, 5555], "an edit after the write is the user's");
});

// An edit undone after a write is no edit: the next radio written with Keep keeps its own name
test("an edit undone after a write leaves the next radio its own name", async () => {
	const { History } = await import("../static/js/editor/undo.js");
	const image = (name, dmrId) => {
		const m = rich();
		Object.assign(m.general, { radioName: name, dmrId });
		return encode(m);
	};
	const a = image("Q1AAA", 9991234), b = image("Q1CCC", 9995555);
	const m = decode(image("FILE", 9990001)), h = new History();
	h.record(m);
	m.general.radioName = "Q1BBB";
	written(m, keepFor(encode(m), a, m.opened).kept);
	h.undo(m);
	assert.equal(m.general.radioName, "FILE");
	assert.equal(decode(keepFor(encode(m), b, m.opened).kept).general.radioName, "Q1CCC");
	h.redo(m);
	assert.equal(decode(keepFor(encode(m), b, m.opened).kept).general.radioName, "Q1CCC", "redone: as after the write");
});

// A restored draft is a new decode: the base saved with it still says which name and ID the user edited
test("a restored draft still writes the name the user edited", () => {
	const a = (() => {
		const m = rich();
		Object.assign(m.general, { radioName: "Q1AAA", dmrId: 9991234 });
		return encode(m);
	})();
	const m = decode(a);
	m.general.radioName = "Q1BBB";
	const saved = identityBytes(m.opened), back = decode(encode(m));
	assert.equal(decode(keepFor(encode(back), a, back.opened).kept).general.radioName, "Q1AAA", "without the saved base");
	back.opened = withIdentity(back.opened, saved);
	assert.deepEqual([decode(keepFor(encode(back), a, back.opened).kept).general.radioName, decode(back.opened).general.radioName], ["Q1BBB", "Q1AAA"]);
	// a draft from before, or one damaged: the decode's own base
	for (const bad of [undefined, [], saved.slice(1), saved.map((x) => x.slice(1))]) assert.equal(withIdentity(back.base, bad), back.base);
});

// The bytes of a channel record the editor doesn't show travel with the channel, also across a write and a move back
test("a channel's own record bytes follow it through a write and a move back", () => {
	const SPARE = 52;	// a byte of the record no field reads
	const m0 = empty();
	m0.channels.push(newChannel({ name: "A", number: 1 }), newChannel({ name: "B", number: 2 }));
	const img = encode(m0);
	img.bytes[channelAddr(1) + SPARE] = 0xA1;
	img.bytes[channelAddr(2) + SPARE] = 0xB2;
	const m = decode(img);
	const spare = (out, name) => out.bytes[channelAddr(m.channels.find((c) => c.name === name).number) + SPARE];
	const [a, b] = m.channels;
	moveTo(m, "channels", [a], 2);
	let out = encode(m);
	assert.deepEqual([spare(out, "A"), spare(out, "B")], [0xA1, 0xB2], "moved");
	written(m, out);
	moveTo(m, "channels", [b], 2);
	out = encode(m);
	assert.deepEqual([a.number, b.number], [1, 2]);
	assert.deepEqual([spare(out, "A"), spare(out, "B")], [0xA1, 0xB2], "moved back after the write");
});

// What the keep dialog says a radio transmits: its own unit ID, else the DMR ID, else the NXDN default every such radio shares
test("the unit IDs a radio transmits: its own, the DMR ID, or a shared default", async () => {
	const { unitIdsSent } = await import("../static/js/codeplug/channelmodes.js");
	const bytes = (p25, nxdn) => {
		const m = rich();
		Object.assign(m.modeSettings[2], { unitId: p25 });
		Object.assign(m.modeSettings[4], { unitId: nxdn });
		return encode(m).bytes;
	};
	assert.deepEqual(unitIdsSent(bytes(3333, 44), 9991234), { P25: { id: 3333, from: "own" }, NXDN: { id: 44, from: "own" } });
	assert.deepEqual(unitIdsSent(bytes(0, 0), 9991234), { P25: { id: 9991234, from: "dmr" }, NXDN: { id: 1, from: "default" } });
	assert.deepEqual(unitIdsSent(bytes(0, 0), 4321).NXDN, { id: 4321, from: "dmr" });
});

// No room in the file's settings area for the radio's unit IDs: name and DMR ID are still kept, and the write goes on
test("a file with no room for the radio's unit IDs still keeps its name and DMR ID", () => {
	const radio = (() => {
		const m = rich();
		m.modeSettings[2].unitId = 3333;
		Object.assign(m.general, { radioName: "Q1AAA", dmrId: 9991234 });
		return encode(m);
	})();
	const m = rich();
	Object.assign(m.general, { radioName: "BASE", dmrId: 9990001 });
	const file = encode(m), entries = decodeArea(file.bytes).entries;
	// the largest filler the area takes: no room left for a unit ID
	let n = 0;
	for (let k = 4096; k; k >>= 1) {
		const t = file.clone();
		try {
			putArea(t.bytes, [...entries, { key: 0x7003, value: new Uint8Array(n + k) }]);
			n += k;
		} catch { /* too big */ }
	}
	putArea(file.bytes, [...entries, { key: 0x7003, value: new Uint8Array(n) }]);
	assert.throws(() => keepIdentity(file, radio), RangeError);
	const { kept, unitsFull } = keepFor(file, radio);
	assert.equal(unitsFull, true);
	assert.deepEqual([decode(kept).general.radioName, decode(kept).general.dmrId], ["Q1AAA", 9991234]);
	assert.ok(identityDiffers(file, kept), "the keep choice is still offered");
	assert.equal(keepFor(radio, radio).unitsFull, false);
});

test("the fast protocol reads what the CPS reads, and writes only the blocks that changed", async () => {
	const s = simRadio(["--populate"]);
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	assert.ok(tr.fast && tr.fast.stageMax > 0, "INFO");
	assert.ok(tr.compact, "IDDB_COMPACT listed");
	const fast = await tr.read({ iddb: false });
	tr.fast = null;
	const cps = await tr.read({ iddb: false });
	await tr.identify(RADIOS);
	assert.equal(detail(decode(fast)), detail(decode(cps)));
	const before = tr.fl.wire;
	const again = await tr.read({ iddb: false, cache: fast });		// nothing changed: SUMS only
	assert.ok(tr.fl.wire - before < 1000, `cached read moved ${tr.fl.wire - before} bytes`);
	assert.deepEqual(again.bytes, fast.bytes);

	const m = decode(fast);
	m.channels[0].name = "Fast 1";
	const want = encode(m);
	const plan = await tr.plan(want, fast);
	assert.equal(plan.blocks, 1, "one channel: one block");
	const res = await tr.write(want, fast);
	await tr.verify(want, res.plan);
	await tr.finish();
	assert.equal(simDetailFlash(await s.close()), detail(m));
});

test("a forced write rewrites an unchanged codeplug over the CPS (an inhibited radio clears on a rewrite)", async () => {
	const s = simRadio(["--populate"]);
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	const have = await tr.read({ iddb: false });
	const want = encode(decode(have));
	assert.equal((await tr.plan(want, have)).plan.length, 0, "unchanged: nothing to send");
	const forced = await tr.plan(want, have, { force: true });
	assert.ok(forced.plan.length > 0 && !forced.plan.fast, "forced: every sector over the CPS");
	const res = await tr.write(want, have, { force: true });
	assert.equal(res.sectors, forced.plan.length);
	await tr.verify(want, res.plan);
	await tr.finish();
	await s.close();
});

test("a fast request to a radio that went away is a lost connection, not a radio that won't answer", async () => {
	// a stream nobody answers on; lost as SerialStream's pump sets it when the USB device disappears
	const s = { buf: new Uint8Array(0), lost: false, clear() {}, take() {}, async write() {} };
	const fl = new FastLink(new Link(s, { timeout: 20 }));
	fl.limits = { sums: 16 };
	await assert.rejects(fl.sums(0, 1), (e) => e instanceof FastError && e.status === "no answer");
	s.lost = true;
	await assert.rejects(fl.sums(0, 1), (e) => e.name === "NetworkError" && browserErrorKey(e) === "flash.err.connection_lost");
});

// A fast READ request lost on the way, as a reply cut short would be (a port that keeps 1024 bytes of input)
const fastRead = (f) => parseFrames(f).some((x) => x.cmd === FAST_CMD && x.payload[0] === FAST_OP.READ);

test("a fast read whose answer is lost once asks again; one never answered goes on through the CPS", async () => {
	const ref = simRadio(["--populate"]), rt = new CpsSerial(ref);
	await rt.identify(RADIOS);
	const want = await rt.read({ iddb: false });
	await ref.close();
	let reads = 0;
	const once = simRadio(["--populate"], { drop: (f) => fastRead(f) && reads++ === 0 });
	const t1 = new CpsSerial(once);
	await t1.identify(RADIOS);
	assert.deepEqual((await t1.read({ iddb: false })).bytes, want.bytes);
	assert.equal(t1.fastLost, false, "still the fast protocol");
	await once.close();
	const never = simRadio(["--populate"], { drop: fastRead });
	const t2 = new CpsSerial(never);
	await t2.identify(RADIOS);
	assert.ok(t2.fast, "the radio speaks the fast protocol");
	assert.deepEqual((await t2.read({ iddb: false })).bytes, want.bytes);
	assert.equal(t2.fastLost, true);
	await never.close();
});

test("a DATA frame lost in a window sends the block again", async () => {
	let lost = 0;
	const s = simRadio(["--populate"], { drop: (f) => f.length > 64 * 3 && lost++ === 0 });	// a window of DATA frames
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	const have = await tr.read({ iddb: false });
	const m = decode(have);
	for (const c of m.channels) c.name = `Again ${c.number}`;
	const want = encode(m);
	const res = await tr.write(want, have);
	await tr.verify(want, res.plan);
	await tr.finish();
	assert.equal(lost, 1);
	assert.equal(simDetailFlash(await s.close()), detail(m));
});

// One fast request lost once (its frame, or its answer): the write still ends with the new codeplug (cps-fast.md 3.4)
const fastOp = (op) => (f) => parseFrames(f).some((x) => x.cmd === FAST_CMD && x.payload[0] === op);
async function writeLosingOnce(args, op, how) {
	let lost = 0;
	const once = (f) => fastOp(op)(f) && lost++ === 0;
	const s = simRadio(args, how === "answer" ? { mute: once } : { drop: once });
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	const have = await tr.read({ iddb: false });
	const m = decode(have);
	for (const c of m.channels) c.name = `Lost ${c.number}`;
	const want = encode(m);
	const res = await tr.write(want, have);
	await tr.verify(want, res.plan);
	await tr.finish();
	assert.equal(lost > 0, true);
	assert.equal(simDetailFlash(await s.close()), detail(m));
}

for (const [op, how] of [["BLOCK", "frame"], ["BLOCK", "answer"], ["END", "frame"], ["END", "answer"]]) {
	test(`a direct fast write whose ${op} ${how} is lost sends the block again`, async () => {
		await writeLosingOnce(["--populate", "--no-staging"], FAST_OP[op], how);
	});
}

for (const [args, mode] of [[["--populate", "--no-staging"], "direct"], [["--populate"], "staged"]]) {
	test(`a ${mode} fast write whose COMMIT answer is lost asks STATUS and ends well`, async () => {
		await writeLosingOnce(args, FAST_OP.COMMIT, "answer");
	});
	test(`a ${mode} fast write whose COMMIT frame is lost sends COMMIT again`, async () => {
		await writeLosingOnce(args, FAST_OP.COMMIT, "frame");
	});
	test(`a ${mode} fast write whose BEGIN answer is lost opens the session again`, async () => {
		await writeLosingOnce(args, FAST_OP.BEGIN, "answer");
	});
}

test("a format C database written fast is read by the radio; an older radio gets the CPS", async () => {
	const recs = Array.from({ length: 30000 }, (_, i) => ({ id: 9900000 + 3 * i, text: `K${i} ${["Bob", "Ann", "Joe"][i % 3]} Atlanta GA` }));
	const s = simRadio(["--populate"]);
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	const have = await tr.read({ iddb: false });
	const want = have.clone();
	iddb.write(want, recs, { format: "C" });
	const res = await tr.write(want, have, { iddb: true });
	await tr.verify(want, res.plan);
	await tr.finish();
	const flash = await s.close();
	const ids = [9900000, 9900000 + 3 * 29999, 9900001];
	const got = simDetailFlash(flash, ids).split("\n").filter((l) => l.startsWith("iddb"));
	assert.deepEqual(got, ["iddb count 30000", 'iddb 9900000 "K0 Bob Atlanta GA"', `iddb ${9900000 + 3 * 29999} "K29999 Joe Atlanta GA"`, "iddb 9900001 -"]);

	// the codeplug first, the database after it, fast: the same bytes as one read
	const s4 = simRadioFrom(flash);
	const tr4 = new CpsSerial(s4);
	await tr4.identify(RADIOS);
	// one pass: the total known from the start, never going back
	const steps = [];
	const whole = await tr4.read({ progress: (n, total) => steps.push([n, total]) });
	assert.ok(steps.length > 10 && steps.every(([n, t], i) => t === steps[0][1] && n <= t && (!i || n >= steps[i - 1][0])), "fast read progress");
	assert.equal(steps.at(-1)[0], steps[0][1]);
	const part = await tr4.read({ iddb: false });
	assert.ok(tr4.iddbBytes(part) > 0);
	await tr4.readIddb(part);
	assert.deepEqual(part.bytes, whole.bytes);
	await s4.close();

	// refreshed: one record more near the start changes few pages
	const again = flashImage(flash);
	const more = again.clone();
	iddb.write(more, [...recs, { id: 9900001, text: "Q5NEW New" }], { format: "C" });
	const s3 = simRadioFrom(flash);
	const tr3 = new CpsSerial(s3);
	await tr3.identify(RADIOS);
	const p = await tr3.plan(more, again, { iddb: true });
	assert.ok(p.blocks <= 4, `blocks for one new record: ${p.blocks}`);
	// written as patches of the pages the radio holds (cps-fast.md 3.7): a few dozen bytes each. The header block's
	// two writes go plain, as their plain streams (a mostly erased block) are shorter
	const plain = p.plan.reduce((n, [, b]) => n + (b.every((x) => x === 0xFF) ? 0 : encodeBlock(b).length), 0);
	assert.ok(p.bytes * 10 < plain, `planned ${p.bytes} stream bytes as patches, ${plain} whole`);
	const r3 = await tr3.write(more, again, { iddb: true });
	await tr3.verify(more, r3.plan);
	assert.ok(tr3.fl.patched >= 1 && r3.bytes < 300, `${tr3.fl.patched} patches, ${r3.bytes} stream bytes`);
	await tr3.finish();
	const got3 = simDetailFlash(await s3.close(), [9900001]).split("\n").filter((l) => l.startsWith("iddb"));
	assert.deepEqual(got3, ["iddb count 30001", 'iddb 9900001 "Q5NEW New"']);

	const old = simRadio(["--populate", "--features", "FM,DMR"]);
	const tr2 = new CpsSerial(old);
	await tr2.identify(RADIOS);
	assert.equal(tr2.fast, null);
	assert.equal(tr2.compact, false);
	const h2 = await tr2.read({ iddb: false });
	const m2 = decode(h2);
	m2.channels[0].name = "Old radio";
	const w2 = encode(m2);
	const r2 = await tr2.write(w2, h2);
	await tr2.verify(w2, r2.plan);
	await tr2.finish();
	assert.equal(simDetailFlash(await old.close()), detail(m2));
});

test("a refused write and an unknown radio are reported", async () => {
	const radio = new FakeCpsRadio({ board: "DM-1701", end: 0x30000 });	// no room for the flash codeplug
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	await assert.rejects(tr.write(encode(rich()), null), (e) => e.code === "write_refused");
	const other = new CpsSerial(new FakeCpsRadio({ board: "GD-77" }).stream());
	await assert.rejects(other.identify(RADIOS), (e) => e.code === "unknown_radio" && e.params.board === "GD-77");
});

test("a radio still holding another firmware's settings data is prepared, then written", async () => {
	const radio = new FakeCpsRadio({ board: "DM-1701", foreign: true });
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	assert.equal((await tr.storage()).region, "foreign");
	await assert.rejects(tr.write(encode(rich()), null), (e) => e.code === "storage_foreign");
	assert.equal(await tr.claimStorage(), true);
	assert.equal(radio.claims, 1);
	assert.equal((await tr.storage()).region, "ours");
	const want = encode(rich());
	const res = await tr.write(want, null);
	await tr.verify(want, res.plan);
});

test("an ID database range holding foreign data is claimed through the same op; an older build reports none", async () => {
	const radio = new FakeCpsRadio({ board: "DM-1701", rangeForeign: true });
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	const st = await tr.storage();
	assert.equal(st.region, "ours");
	assert.equal(st.rangeForeign, true);
	assert.equal(await tr.claimStorage(), true);
	assert.equal(radio.claims, 1);
	assert.equal((await tr.storage()).rangeForeign, false);
	// a build that ends INFO before the flags byte: no range to claim, the region read as before
	const old = new CpsSerial(new FakeCpsRadio({ board: "DM-1701" }).stream());
	await old.identify(RADIOS);
	assert.deepEqual([(await old.storage()).region, (await old.storage()).rangeForeign], ["ours", false]);
});

test("with both the settings region and the range foreign, the region is claimed first, then the range", async () => {
	const radio = new FakeCpsRadio({ board: "DM-1701", foreign: true, rangeForeign: true });
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	assert.deepEqual([(await tr.storage()).region, (await tr.storage()).rangeForeign], ["foreign", false]);
	assert.equal(await tr.claimStorage(), true);
	assert.deepEqual([(await tr.storage()).region, (await tr.storage()).rangeForeign], ["ours", true]);
	assert.equal(await tr.claimStorage(), true);
	assert.equal(radio.claims, 2);
	assert.equal((await tr.storage()).rangeForeign, false);
});

test("a sector left pending by an interrupted write is retried; verify skips the live VFOs", async () => {
	const radio = new FakeCpsRadio({ board: "DM-1701" });
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	radio.sector = new Uint8Array(4096);	// a session that stopped between X 1 and X 3
	radio.pending = 0x5000;
	const want = encode(rich());
	const res = await tr.write(want, null);
	radio.spi[0x7590] ^= 0xFF;		// the radio shows its live VFO A there, not the bytes written
	radio.spi[0x75FF] ^= 0xFF;
	await tr.verify(want, res.plan);
	radio.spi[0x7600] ^= 0xFF;
	await assert.rejects(tr.verify(want, res.plan), (e) => e.code === "verify_failed" && e.params.addr === 0x7600);
});

test("a read-back the radio refuses part way is reported as such, not as a mismatch", async () => {
	const radio = new FakeCpsRadio({ board: "DM-1701" });
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	const want = encode(rich());
	const res = await tr.write(want, null);
	const answer = radio.answer.bind(radio);
	radio.answer = (req) => (req[0] === 0x52 ? new Uint8Array([0x2D]) : answer(req));
	await assert.rejects(tr.verify(want, res.plan), (e) => e.code === "verify_incomplete" && e.params.addr === res.plan[0][1][0][0]);
});

test("a backup's codeplug is offered for restore only in RadioFoundry's layout", () => {
	const bundle = (data) => ({ meta: { firmware_now: { kind: "rfoundry" } }, parts: new Map([["spi-flash", { data }]]) });
	assert.deepEqual(targets(bundle(encode(rich()).bytes)), ["codeplug"]);
	const noise = new Uint8Array(CODEPLUG_SPAN);
	for (let i = 0; i < noise.length; i++) noise[i] = (i * 7919 + (i >> 5)) & 0xFF;
	assert.deepEqual(targets(bundle(noise)), []);
});

test("a backup of a smaller memory chip is offered for restore when it covers the codeplug's regions", () => {
	const bundle = (data) => ({ meta: { firmware_now: { kind: "rfoundry" } }, parts: new Map([["spi-flash", { data }]]) });
	const img = encode(rich()).bytes;
	assert.deepEqual(targets(bundle(img.slice(0, 0x100000))), ["codeplug"], "a 1 MB chip");
	assert.deepEqual(targets(bundle(img.slice(0, TFTP_SIZE - 1))), [], "short of the codeplug's end");
});

test("the codeplug editor turns a radio without a settings region away before reading, and sizes the room by its chip", async () => {
	const none = new FakeCpsRadio({ board: "DM-1701", size: 0x100000, noMap: true, radioInfo: true });
	await assert.rejects(new CpsSerial(none.stream()).identify(RADIOS), (e) => e.code === "no_storage" && e.params.flash === 0x100000);
	assert.equal(none.readBytes, 0, "nothing read");
	// a map whose flash didn't start answers INFO with region 0: not a small chip
	const dead = new CpsSerial(new FakeCpsRadio({ board: "DM-1701", region: 0 }).stream());
	await dead.identify(RADIOS);
	assert.equal((await dead.storage()).region, "none");
	// a chip with a map, smaller than the board's usual one: the room ends with the chip
	const small = new FakeCpsRadio({ board: "DM-1701", size: 0x100000, end: 0x100000, radioInfo: true });
	const tr = new CpsSerial(small.stream());
	await tr.identify(RADIOS);
	assert.equal(tr.end, 0x100000);
	const img = await tr.read();
	assert.equal(decode(img).channels.length, 0);
	// without radio info: the board's room, as before
	const plain = new CpsSerial(new FakeCpsRadio({ board: "DM-1701" }).stream());
	await plain.identify(RADIOS);
	assert.equal(plain.end, 0xE00000);
});

test("a backup of a 1 MB memory chip converts to a codeplug image", async () => {
	const img = encode(rich()).bytes;
	const parts = [{ file: "spi-flash.bin", what: "spi-flash", addr: 0, data: img.slice(0, 0x100000), complete: true }];
	const zip = await makeBundle({ radio: { board: "md380", name: "MD-380" }, firmware_now: { kind: "rfoundry" } }, parts);
	const out = await CONVERTERS.find((c) => c.id === "backup-to-image").convert(zip);
	assert.equal(out.data.length, CODEPLUG_SPAN);
	assert.equal(decode(CodeplugImage.from(out.data)).channels.length, decode(CodeplugImage.from(img)).channels.length);
});

test("changed runs stay inside their ranges and sectors", () => {
	const a = new Uint8Array(0x3000), b = a.slice();
	b[0x0FFE] = 1;
	b[0x1001] = 2;
	b[0x1010] = 3;
	b[0x2500] = 4;
	const plan = changes(b, a, [[0, 0x2000]]);
	assert.deepEqual(plan.map(([s, runs]) => [s, runs.map(([x, d]) => [x, d.length])]), [[0, [[0x0FFE, 1]]], [0x1000, [[0x1001, 16]]]]);
	assert.ok(writeRanges().every(([x, y]) => y <= 0x604B || x >= 0x6060));
});

import { tftpBytes, datedName } from "../static/js/editor/files.js";
import { TFTP_SIZE } from "../static/js/codeplug/image.js";

test("saved files are named after the codeplug with the local date and time, replacing a date already there", () => {
	const when = new Date(2026, 10, 10, 22, 15);	// local time, month from 0
	assert.equal(datedName("dm32-codeplug", when), "dm32-codeplug-2026-11-10-2215");
	assert.equal(datedName("dm32-codeplug-2026-11-09-0805", when), "dm32-codeplug-2026-11-10-2215");
	assert.equal(datedName("", when), "codeplug-2026-11-10-2215");
	assert.equal(datedName(undefined, when), "codeplug-2026-11-10-2215");
	assert.equal(datedName("2026-11-09-0805", when), "2026-11-09-0805-2026-11-10-2215");	// only a suffix is a date
	assert.equal(datedName("trip 2026", new Date(2027, 0, 2, 3, 4)), "trip 2026-2027-01-02-0304");
});

test("codeplug.bin for USB network mode carries the ID database when there is one", () => {
	const plain = CodeplugImage.from(new Uint8Array(0));
	assert.equal(tftpBytes(plain).length, TFTP_SIZE);
	const withDb = CodeplugImage.from(new Uint8Array(0));
	const recs = Array.from({ length: 40000 }, (_, i) => ({ id: 9900000 + i, text: `W${i} Name` }));
	const r = iddb.write(withDb, recs, { textLen: 16 });
	assert.ok(r.top > CODEPLUG_SPAN);	// area 2 in use: past the cps_client image size
	const out = tftpBytes(withDb);
	assert.equal(out.length, r.top);
	assert.deepEqual(iddb.readHeader(out), { format: "N", rec: 15, count: 40000, textLen: 16 });
	assert.deepEqual(iddb.read(out)[39999], { id: 9939999, text: "W39999 Name" });
	assert.deepEqual(out.subarray(0, TFTP_SIZE), withDb.bytes.subarray(0, TFTP_SIZE));
	// a small database (area 1 only, inside the plain size) keeps the plain size
	const small = CodeplugImage.from(new Uint8Array(0));
	iddb.write(small, recs.slice(0, 10), { textLen: 16 });
	assert.equal(tftpBytes(small).length, TFTP_SIZE);
});

test("a format C database is read by the radio's lookup: codes, literals, empty tokens, both areas", () => {
	const first = ["Bob", "Ann", "Joe", "Sue"], cities = Array.from({ length: 300 }, (_, k) => `City${k} GA`);
	const recs = [];
	for (let i = 0; i < 90000; i++) recs.push({ id: 9800000 + 2 * i, text: `K${i} ${first[i % 4]} ${cities[i % 300]}` });
	recs.push({ id: 7, text: "W1AW" }, { id: 8, text: "Q0TST  Spaced" }, { id: 9, text: "X".repeat(60) }, { id: 10, text: "" });
	const img = CodeplugImage.blank();
	const r = iddb.write(img, recs, { format: "C" });
	assert.equal(r.format, "C");
	assert.equal(r.count, 90004);
	assert.ok(iddb.extent(img.bytes) > iddb.AREA2, "area 2 in use");
	const h = iddb.readHeader(img.bytes);
	assert.equal(h.format, "C");
	assert.ok(h.dict > 128, "2-byte codes in use");
	const last = 9800000 + 2 * 89999;
	const ids = [7, 8, 9, 10, 9800000, 9800000 + 2 * 45000, last, 9800001, last + 1];
	const got = simDetail(img, ids).split("\n").filter((l) => l.startsWith("iddb"));
	assert.deepEqual(got, [
		"iddb count 90004", 'iddb 7 "W1AW"', 'iddb 8 "Q0TST Spaced"', `iddb 9 "${"X".repeat(48)}"`, 'iddb 10 ""',
		'iddb 9800000 "K0 Bob City0 GA"', `iddb ${9800000 + 2 * 45000} "K45000 Bob City0 GA"`,
		`iddb ${last} "K89999 Sue City299 GA"`, "iddb 9800001 -", `iddb ${last + 1} -`,
	]);
	const back = iddb.read(img.bytes);
	assert.equal(back.length, 90004);
	assert.deepEqual(back.find((x) => x.id === 8), { id: 8, text: "Q0TST Spaced" });

	// written again against itself with one record more: the dictionary and most pages stay as they were
	const again = img.clone();
	iddb.write(again, [...recs, { id: 9800001, text: "Q5NEW Bob City5 GA" }], { format: "C" });
	let pages = 0;
	for (let a = iddb.AREA1; a < iddb.extent(again.bytes); a += 4096) {
		if (a >= iddb.AREA1 + iddb.AREA1_SIZE && a < iddb.AREA2) continue;
		if (!again.bytes.subarray(a, a + 4096).every((x, k) => x === img.bytes[a + k])) pages++;
	}
	assert.ok(pages <= 4, `pages changed by one record: ${pages}`);
	assert.deepEqual(simDetail(again, [9800001]).split("\n").filter((l) => l.startsWith("iddb 9")), ['iddb 9800001 "Q5NEW Bob City5 GA"']);

	// the size estimate is close to the size written
	const est = iddb.estimateCompact(recs);
	const size = iddb.extent(img.bytes) - iddb.AREA1 - (iddb.AREA2 - iddb.AREA1 - iddb.AREA1_SIZE);
	assert.ok(Math.abs(est.bytes - size) / size < 0.1, `estimate ${est.bytes}, written ${size}`);
});

test("a format C database goes to an older radio as format N, and to TFTP as format N", () => {
	const recs = Array.from({ length: 300000 }, (_, i) => ({ id: 9600000 + i, text: `K${i} Name ${i % 7 ? "Short" : "A much longer city name here"}` }));
	const img = CodeplugImage.blank();
	iddb.write(img, recs, { format: "C" });
	const end = 0xE00000;	// a radio's room
	const n = img.clone();
	const r = iddb.convert(n, "N", { end });
	assert.equal(iddb.readHeader(n.bytes).format, "N");
	assert.equal(iddb.readHeader(n.bytes).textLen, 48);
	assert.equal(r.count + r.dropped, 300000);
	// a tighter room: records left out, counted
	const tight = img.clone();
	const t2 = iddb.convert(tight, "N", { end: iddb.AREA2 + 0x100000 });
	assert.ok(t2.dropped > 0 && t2.count + t2.dropped === 300000);
	const out = tftpBytes(img);
	assert.equal(iddb.readHeader(out).format, "N");
	assert.equal(iddb.readHeader(img.bytes).format, "C", "the editor's image is left as it was");
	assert.equal(iddb.convert(n, "N"), null, "already format N");
	// a format the editor can't read back (n: area 2 in the voice prompts) is left alone, never rewritten empty
	const vp = CodeplugImage.blank();
	iddb.write(vp, recs.slice(0, 10), { textLen: 16 });
	vp.bytes[iddb.AREA1 + 2] = 0x6E;
	const before = vp.bytes.slice();
	assert.equal(iddb.convert(vp, "C"), null);
	assert.equal(iddb.convert(vp, "N"), null);
	assert.deepEqual(tftpBytes(vp).subarray(iddb.AREA1, iddb.AREA1 + 64), before.subarray(iddb.AREA1, iddb.AREA1 + 64));
	// TFTP: cut to the radio's room like a write
	const capped = tftpBytes(img, iddb.AREA2 + 0x100000);
	assert.ok(capped.length <= iddb.AREA2 + 0x100000 && iddb.readHeader(capped).count === t2.count);
});

test("LZ4 with a dictionary: a patch decodes against the old block, and a plain stream is as before", () => {
	const old = new Uint8Array(4096).fill(0xFF);
	let x = 1;
	for (let i = 0; i < 3600; i++) old[i] = 0x41 + ((x = (x * 1103515245 + 12345) >>> 0) >>> 24) % 26;
	const b = new Uint8Array(4096);
	b.set(old.subarray(0, 1000));
	b.set(new TextEncoder().encode("Q5NEW New Record"), 1000);
	b.set(old.subarray(1000, 4096 - 16), 1016);
	const patch = encodeBlock(b, old), plain = encodeBlock(b);
	assert.ok(patch.length < 64 && patch.length * 10 < plain.length, `patch ${patch.length}, plain ${plain.length}`);
	assert.deepEqual(decodeBlock(patch, 4096, old), b);
	assert.deepEqual(decodeBlock(plain, 4096), b);
	assert.throws(() => decodeBlock(patch, 4096), /corrupt/);		// it needs the dictionary
});

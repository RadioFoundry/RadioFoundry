// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The stock DM-32UV codeplug (docs/spec/dm32-stock-codeplug.md): the page map, the records, detection, the conversion
// into the editing model, and the editor's and the Tools page's handling of such files. Every fixture is built here
// from the spec; no radio's data.

import { test } from "node:test";
import assert from "node:assert/strict";
import { classify } from "../static/js/codeplug/detect.js";
import { DM32_STOCK, pageMap, detectStock, readStock, importStock, dm32Tone } from "../static/js/codeplug/stock_baofeng.js";
import { empty, decode, encode, newChannel } from "../static/js/codeplug/model.js";
import { CodeplugImage } from "../static/js/codeplug/image.js";
import { putFreq } from "../static/js/codeplug/fields.js";
import { openFile } from "../static/js/editor/files.js";
import { makeBundle } from "../static/js/flasher/backup.js";
import { detect, convertersFor } from "../static/js/flasher/codeplug.js";
import { convertPagedStock, writeConverted } from "../static/js/flasher/migrate.js";
import { FakeCpsRadio } from "../static/js/codeplug/fakecps.js";
import { CpsSerial } from "../static/js/codeplug/transport.js";

const AREA = 0xC9000;
const put16 = (b, o, v) => {
	b[o] = v & 0xFF;
	b[o + 1] = v >> 8;
};
const put24 = (b, o, v) => {
	b[o] = v & 0xFF;
	b[o + 1] = (v >> 8) & 0xFF;
	b[o + 2] = v >> 16;
};
const ascii = (b, o, n, text) => {
	b.fill(0, o, o + n);
	for (let i = 0; i < text.length; i++) b[o + i] = text.charCodeAt(i);
};

// A data flash read: logical blocks placed on pages in a shuffled order, with a given-up page and the calibration
class Dm32 {
	constructor() {
		this.blocks = new Map();
		for (const id of [0x02, 0x04, 0x0F, 0x12, 0x42, 0x44, 0x5C, 0x67]) this.blocks.set(id, new Uint8Array(0x1000).fill(id === 0x02 ? 0x5A : 0));
		this.blocks.get(0x67).fill(0xFF, 1, 0x10);
	}
	blk(id) {
		if (!this.blocks.has(id)) this.blocks.set(id, new Uint8Array(0x1000));
		return this.blocks.get(id);
	}
	// Where record n (1-based) of a table is (spec 2.1): [block bytes, offset]. The first block's records follow its
	// header of `head` bytes, a later block's start at +0x00, as many whole records a block as fit in 0xFFF bytes
	at(first, head, size, n) {
		const n0 = Math.floor((0xFFF - head) / size), per = Math.floor(0xFFF / size), k = n - 1 - n0;
		return k < 0 ? [this.blk(first), head + size * (n - 1)] : [this.blk(first + 1 + Math.floor(k / per)), size * (k % per)];
	}
	channel(n, { name, rx, tx = rx, dmr = false, power = 2, wide = false, scan = 0, ts = 1, cc = 1, list = 0, contact = 0, rxTone = 0xFFFF, txTone = 0xFFFF }) {
		const [b, r] = this.at(0x12, 0x10, 0x30, n), h = this.blk(0x12);
		put16(h, 0, Math.max(h[0] | (h[1] << 8), n));
		ascii(b, r, 16, name);
		putFreq(b, r + 0x10, rx);
		putFreq(b, r + 0x14, tx);
		b[r + 0x18] = (dmr ? 0x10 : 0) | (power << 1);
		b[r + 0x19] = (wide ? 0x80 : 0) | (scan << 2);
		b[r + 0x1D] = (ts === 2 ? 0x10 : 0) | cc;
		b[r + 0x1F] = list;
		put16(b, r + 0x21, rxTone);
		put16(b, r + 0x23, txTone);
		const [t, e] = this.at(0x42, 0, 2, n);
		t[e] = (dmr ? 1 : 0) | ((contact >> 8) << 4);
		t[e + 1] = contact & 0xFF;
	}
	contact(n, { name, id, group = true }) {
		const [b, r] = this.at(0x44, 0, 0x18, n);
		ascii(b, r + 2, 16, name);
		put24(b, r + 0x13, id);
		b[r + 0x16] = group ? 4 : 3;
	}
	list(n, name, ids) {
		const b = this.blk(0x0F), r = 0x10 + 0x6D * (n - 1);
		b[0] |= 1 << (n - 1);
		ascii(b, r + 1, 11, name);
		ids.forEach((id, k) => put24(b, r + 0x0C + 3 * k, id));
	}
	zone(n, name, chans) {
		const [b, r] = this.at(0x5C, 0x10, 0x91, n), h = this.blk(0x5C);
		h[0] = Math.max(h[0], n);
		ascii(b, r, 16, name);
		b[r + 0x10] = chans.length;
		chans.forEach((c, k) => put16(b, r + 0x11 + 2 * k, c));
	}
	radioId(n, id, name) {
		const b = this.blk(0x67), r = 0x10 + 0x10 * (n - 1);
		b[0] = Math.max(b[0] === 0xFF ? 0 : b[0], n);
		put24(b, r, id);
		ascii(b, r + 3, 13, name);
	}
	boot(l1, l2) {
		ascii(this.blk(0x04), 1, 14, l1);
		ascii(this.blk(0x04), 0x0F, 14, l2);
	}
	// the read: pages from 0x1000, blocks in reverse order, a given-up copy of channels with stale bytes first
	read(size = AREA) {
		const out = new Uint8Array(size).fill(0xFF);
		const stale = new Uint8Array(0x1000);
		ascii(stale, 0x10, 16, "Old");
		stale[0xFFF] = 0x00;
		out.set(stale, 0x1000);
		let a = 0x2000;
		for (const [id, data] of [...this.blocks].reverse()) {
			out.set(data, a);
			out[a + 0xFFF] = id;
			a += 0x1000;
		}
		return out;
	}
}

function sample() {
	const s = new Dm32();
	s.boot("CALL", "Name");
	s.radioId(1, 3100123, "N0CALL-7");
	s.radioId(2, 3100124, "N0CALL-9");
	s.contact(1, { name: "Local", id: 2 });
	s.contact(2, { name: "TAC 311", id: 311 });
	// contact 3 unused: numbers past it still count
	s.contact(4, { name: "Friend", id: 3100999, group: false });
	s.list(1, "FAV", [2, 311, 4000]);
	s.list(2, "Empty", []);
	s.channel(1, { name: "Repeater", rx: 146940000, tx: 146340000, wide: true, rxTone: 0x1035, txTone: 0x1035, scan: 1 });
	s.channel(2, { name: "DMR TS2", rx: 444937500, tx: 449937500, dmr: true, ts: 2, cc: 3, list: 1, contact: 2, power: 1 });
	s.channel(3, { name: "DMR TS1", rx: 446075000, dmr: true, ts: 1, cc: 1, contact: 4, power: 0 });
	s.channel(4, { name: "GMRS", rx: 462675000, tx: 467675000, rxTone: 0x8114, txTone: 0x8058 });
	s.zone(1, "Main", [1, 2, 3]);
	s.zone(2, "Analog", [4, 1]);
	return s;
}

// --- Pages ---

test("pageMap: one page per block number; a page given up or erased holds none; a block on two pages is not this layout", () => {
	const b = sample().read();
	const m = pageMap(b);
	assert.deepEqual([...m.keys()].sort((x, y) => x - y), [0x02, 0x04, 0x0F, 0x12, 0x42, 0x44, 0x5C, 0x67]);
	assert.equal(m.get(0x12)[0x10], "R".charCodeAt(0));
	const dup = b.slice();
	dup[0x1FFF] = 0x12;
	assert.equal(pageMap(dup), null);
	assert.equal(pageMap(new Uint8Array(AREA).fill(0xFF)), null);
});

test("dm32Tone: none, CTCSS, DCS; a DCS digit above 7 is not a tone", () => {
	const t = (v) => dm32Tone(new Uint8Array([v & 0xFF, v >> 8]), 0);
	assert.deepEqual([t(0xFFFF), t(0), t(0x1035), t(0x0670), t(0x8114), t(0x8023), t(0x8054), t(0x9999), t(0x8058)],
		["", "", "103.5", "67.0", "D114N", "D023N", "D054N", null, null]);
});

// The DCS word holds the code's three digits as BCD, checked on a stock radio's own settings: a channel set to D073
// reads 0x8073, one set to D265 reads 0x8265. Read as a decimal number they came out D115 and D613 (not a code)
test("dm32Tone: DCS words read from a stock radio (D073, D265)", () => {
	const t = (v) => dm32Tone(new Uint8Array([v & 0xFF, v >> 8]), 0);
	assert.deepEqual([t(0x8073), t(0x8265)], ["D073N", "D265N"]);
});

// --- Records ---

test("readStock: channels, TX contacts, contacts, lists, zones, radio ID and boot text as the spec lays them out", () => {
	const s = readStock(sample().read());
	assert.deepEqual(s.general, { dmrId: 3100123, radioName: "N0CALL-7", bootLine1: "CALL", bootLine2: "Name" });
	assert.deepEqual(s.channels.map((c) => [c.name, c.mode, c.rxHz, c.txHz, c.power, c.bw, c.timeslot, c.colorCode, c.rxList, c.contact, c.rxTone, c.txTone, c.scanList]), [
		["Repeater", "fm", 146940000, 146340000, 9, 25, 1, 1, 0, 0, "103.5", "103.5", 1],
		["DMR TS2", "dmr", 444937500, 449937500, 6, 12.5, 2, 3, 1, 2, "", "", 0],
		["DMR TS1", "dmr", 446075000, 446075000, 3, 12.5, 1, 1, 0, 4, "", "", 0],
		["GMRS", "fm", 462675000, 467675000, 9, 12.5, 1, 1, 0, 0, "D114N", null, 0],
	]);
	assert.deepEqual(s.contacts.map((c) => [c.index, c.name, c.type, c.id]), [[1, "Local", "group", 2], [2, "TAC 311", "group", 311], [4, "Friend", "private", 3100999]]);
	assert.deepEqual(s.rxLists.map((l) => [l.index, l.name, l.ids]), [[1, "FAV", [2, 311, 4000]], [2, "Empty", []]]);
	assert.deepEqual(s.zones.map((z) => [z.name, z.a]), [["Main", [1, 2, 3]], ["Analog", [4, 1]]]);
});

test("readStock: text after a name's end is ignored, an unprintable name drops the record", () => {
	const f = sample();
	const b = f.blk(0x44);
	b.set([0x00, 0x73, 0x20, 0x31], 2 + "Local".length);	// old text after the end
	f.blk(0x12)[0x10 + 0x30 * 3] = 0x07;
	const s = readStock(f.read());
	assert.equal(s.contacts[0].name, "Local");
	assert.deepEqual(s.channels.map((c) => c.name), ["Repeater", "DMR TS2", "DMR TS1"]);
});

// --- Detection ---

test("detectStock and classify: a stock read, a whole data flash, blank, a RadioFoundry image", () => {
	const b = sample().read();
	assert.equal(detectStock(b), DM32_STOCK);
	assert.equal(classify(b).layout, DM32_STOCK);
	const full = new Uint8Array(0x1000000).fill(0xFF);
	full.set(b);
	assert.equal(classify(full).layout, DM32_STOCK);
	assert.equal(detectStock(new Uint8Array(AREA).fill(0xFF)), null);
	const f = new Dm32();	// no channels
	assert.equal(detectStock(f.read()), null);
	// mostly broken channels: not a codeplug
	const bad = sample();
	for (let n = 1; n <= 4; n++) bad.blk(0x12).fill(0, 0x10 + 0x30 * (n - 1) + 0x10, 0x10 + 0x30 * (n - 1) + 0x18);
	assert.equal(detectStock(bad.read()), null);
});

test("detectStock and classify: records not in use are neither good nor bad, so a channel table with gaps is a codeplug", () => {
	const f = sample();
	f.channel(60, { name: "Sixty", rx: 145000000 });	// 55 records with no name below it
	const b = f.read();
	assert.equal(detectStock(b), DM32_STOCK);
	assert.equal(classify(b).layout, DM32_STOCK);
	assert.deepEqual(convertPagedStock(b).counts, { channels: 5, contacts: 4, rxLists: 1, zones: 2 });
});

test("a channel whose name starts outside ASCII comes over under its number, and counts against detection", () => {
	const f = sample();
	f.channel(5, { name: "\xB1\xB1\xBE\xA9", rx: 145100000 });
	assert.equal(detectStock(f.read()), DM32_STOCK);
	assert.equal(readStock(f.read()).channels.find((c) => c.index === 5).name, "Channel 5");
	for (let n = 6; n < 20; n++) f.channel(n, { name: "\xB1\xB1", rx: 145100000 });
	assert.equal(detectStock(f.read()), null);
});

// --- Conversion ---

test("importStock: the editing model with references kept; list members by ID; DCS out of range and polarity noted", () => {
	const m = empty();
	const { counts, notes } = importStock(m, sample().read());
	// lists: FAV has members, Empty has none and no channel uses it. TG 4000 has no contact: one is made
	assert.deepEqual(counts, { channels: 4, contacts: 4, rxLists: 1, zones: 2 });
	assert.deepEqual(notes, [{ code: "scan_lists", n: 1 }, { code: "dcs_polarity", n: 1 }, { code: "bad_tone", n: 1 }]);
	assert.deepEqual(m.contacts.map((c) => [c.name, c.id, c.type]), [["Local", 2, "group"], ["TAC 311", 311, "group"], ["Friend", 3100999, "private"], ["4000", 4000, "group"]]);
	assert.deepEqual(m.rxLists[0].contacts.map((c) => c.name), ["Local", "TAC 311", "4000"]);
	const [rep, ts2, ts1, gmrs] = m.channels;
	assert.deepEqual([rep.rxTone, rep.bw, rep.contact, rep.power], ["103.5", 25, null, 9]);
	assert.deepEqual([ts2.timeslot, ts2.colorCode, ts2.contact.name, ts2.rxList.name, ts2.power], [2, 3, "TAC 311", "FAV", 6]);
	assert.deepEqual([ts1.contact.name, ts1.rxList, ts1.power], ["Friend", null, 3]);
	assert.deepEqual([gmrs.rxTone, gmrs.txTone], ["D114N", ""]);
	assert.deepEqual(m.zones.map((z) => [z.name, z.channels.map((c) => c.name)]), [["Main", ["Repeater", "DMR TS2", "DMR TS1"]], ["Analog", ["GMRS", "Repeater"]]]);
	assert.deepEqual([m.general.dmrId, m.general.radioName, m.general.bootLine1, m.general.bootLine2], [3100123, "N0CALL-7", "CALL", "Name"]);
});

test("importStock: a channel naming a contact not in use gets none, not the contact made for a list member", () => {
	const f = sample();
	// the contacts end at 4, and list FAV's member 4000 has none: the contact made for it must not become number 5
	f.channel(5, { name: "Stale", rx: 446100000, dmr: true, contact: 5 });
	const m = empty();
	importStock(m, f.read());
	assert.equal(m.channels.find((c) => c.name === "Stale").contact, null);
	assert.deepEqual(m.rxLists[0].contacts.map((c) => c.name), ["Local", "TAC 311", "4000"]);
});

// 200 channels, odd FM on 2 m and even DMR on 70 cm, the DMR ones with contact 2; zone 3 holds channels past 84
function big() {
	const f = sample();
	for (let n = 5; n <= 200; n++) {
		if (n % 2) f.channel(n, { name: `FM ${n}`, rx: 144000000 + n * 12500 });
		else f.channel(n, { name: `DMR ${n}`, rx: 430000000 + n * 12500, dmr: true, contact: 2 });
	}
	f.zone(3, "High", [85, 150, 169, 170, 200]);
	return f;
}

test("readStock: channels past 84 in blocks 0x13 and up, 85 a block with no header", () => {
	const f = big();
	// channel 85 is the first record of block 0x13, channel 170 the first of block 0x14
	assert.equal(String.fromCharCode(...f.blk(0x13).subarray(0, 5)), "FM 85");
	assert.equal(String.fromCharCode(...f.blk(0x13).subarray(84 * 0x30, 84 * 0x30 + 6)), "FM 169");
	assert.equal(String.fromCharCode(...f.blk(0x14).subarray(0, 7)), "DMR 170");
	const s = readStock(f.read());
	assert.equal(s.channelCount, 200);
	assert.equal(s.channels.length, 200);
	assert.deepEqual(s.channels.slice(83, 86).map((c) => [c.index, c.name, c.rxHz]), [[84, "DMR 84", 431050000], [85, "FM 85", 145062500], [86, "DMR 86", 431075000]]);
	assert.deepEqual([s.channels[199].name, s.channels[199].mode, s.channels[199].contact], ["DMR 200", "dmr", 2]);
});

test("importStock: 200 channels import, zones past 84 resolve", () => {
	const m = empty();
	const { counts, notes } = importStock(m, big().read());
	assert.equal(counts.channels, 200);
	assert.equal(notes.find((x) => x.code === "too_many_channels"), undefined);
	const high = m.zones.find((z) => z.name === "High");
	assert.deepEqual(high.channels.map((c) => c.name), ["FM 85", "DMR 150", "FM 169", "DMR 170", "DMR 200"]);
	assert.equal(m.channels.find((c) => c.name === "DMR 200").contact.name, "TAC 311");
});

test("readStock: empty records past 84 are skipped, the channels after them kept", () => {
	const f = sample();
	f.channel(90, { name: "Ninety", rx: 145000000 });
	f.channel(180, { name: "Last", rx: 446000000 });
	const s = readStock(f.read());
	assert.equal(s.channelCount, 180);
	assert.deepEqual(s.channels.slice(-2).map((c) => [c.index, c.name]), [[90, "Ninety"], [180, "Last"]]);
});

test("readStock: a block with no page holds no channel, and the read goes on past it", () => {
	const f = sample();
	f.channel(200, { name: "Two hundred", rx: 446000000 });	// block 0x14; block 0x13 is never written
	assert.equal(f.blocks.has(0x13), false);
	const s = readStock(f.read());
	assert.deepEqual(s.channels.slice(-1).map((c) => [c.index, c.name]), [[200, "Two hundred"]]);
	const m = empty();
	const { counts } = importStock(m, f.read());
	assert.equal(counts.channels, s.channels.length);
	assert.ok(m.channels.some((c) => c.name === "Two hundred"));
});

test("readStock: contacts past 170, zones past 28 and TX contacts past channel 2047 continue in the next blocks", () => {
	const f = sample();
	f.contact(170, { name: "Last of first", id: 1170 });
	f.contact(171, { name: "First of next", id: 1171 });
	f.contact(300, { name: "Three hundred", id: 1300, group: false });
	f.zone(28, "Z28", [1]);
	f.zone(29, "Z29", [2048, 2]);
	f.zone(60, "Z60", [3]);
	// a contact number above 255 has its high bits in byte 0; channel 2048's entry is the first of block 0x43
	f.channel(5, { name: "Wide ref", rx: 446100000, dmr: true, contact: 300 });
	f.channel(2047, { name: "End of block", rx: 446200000, dmr: true, contact: 171 });
	f.channel(2048, { name: "Next block", rx: 446300000, dmr: true, contact: 300 });
	assert.deepEqual([...f.blk(0x42).subarray(8, 10)], [0x11, 300 & 0xFF]);
	assert.deepEqual([...f.blk(0x43).subarray(0, 2)], [0x11, 300 & 0xFF]);
	assert.equal(String.fromCharCode(...f.blk(0x45).subarray(2, 15)), "First of next");
	assert.equal(String.fromCharCode(...f.blk(0x5D).subarray(0, 3)), "Z29");
	const s = readStock(f.read());
	assert.deepEqual(s.contacts.slice(-3).map((c) => [c.index, c.name, c.id, c.type]), [[170, "Last of first", 1170, "group"], [171, "First of next", 1171, "group"], [300, "Three hundred", 1300, "private"]]);
	assert.deepEqual(s.zones.slice(-3).map((z) => [z.index, z.name, z.a]), [[28, "Z28", [1]], [29, "Z29", [2048, 2]], [60, "Z60", [3]]]);
	assert.deepEqual(s.channels.slice(-3).map((c) => [c.index, c.contact]), [[5, 300], [2047, 171], [2048, 300]]);
	const m = empty();
	importStock(m, f.read());
	assert.deepEqual(["Wide ref", "End of block", "Next block"].map((n) => m.channels.find((c) => c.name === n).contact.name), ["Three hundred", "First of next", "Three hundred"]);
	assert.deepEqual(m.zones.find((z) => z.name === "Z29").channels.map((c) => c.name), ["Next block", "DMR TS2"]);
});

test("readStock: a channel count past the table's room reads the table and stops", () => {
	const f = sample();
	put16(f.blk(0x12), 0, 0xFFFF);
	// the block after the table's last starts with what would read as a channel
	const past = f.blk(0x42);
	ascii(past, 0, 16, "Past");
	putFreq(past, 0x10, 446000000);
	putFreq(past, 0x14, 446000000);
	const s = readStock(f.read());
	assert.equal(s.channelCount, 0xFFFF);
	assert.deepEqual(s.channels.map((c) => c.name), ["Repeater", "DMR TS2", "DMR TS1", "GMRS"]);
});

// --- Editor and Tools page ---

test("openFile: a data flash read and a stock backup convert; a backup taken on RadioFoundry doesn't", async () => {
	const b = sample().read();
	const f = await openFile("data-memory.bin", b);
	assert.deepEqual([f.kind, f.from], ["converted", DM32_STOCK]);
	assert.deepEqual(decode(f.image).channels.map((c) => c.name), ["Repeater", "DMR TS2", "DMR TS1", "GMRS"]);

	const meta = (kind) => ({ radio: { board: "dm32", name: "Baofeng DM-32UV" }, firmware_now: { kind } });
	for (const [file, what] of [["data-memory.bin", "c7000-data"], ["original-channels.bin", "c7000-data-start"]]) {
		const zipped = await makeBundle(meta("stock"), [{ file, what, addr: 0, data: b, complete: true }]);
		const z = await openFile("backup.zip", zipped);
		assert.deepEqual([z.kind, z.from, z.board], ["converted", DM32_STOCK, "dm32"]);
	}
	const rf = await makeBundle(meta("rfoundry"), [{ file: "data-memory.bin", what: "c7000-data", addr: 0, data: b, complete: true }]);
	await assert.rejects(openFile("backup.zip", rf), (e) => e.code === "backup_no_codeplug");
});

test("a dump with RadioFoundry's codeplug beside the stock one gives RadioFoundry's, with Chinese names too", async () => {
	const radios = [{ id: "made-up", codeplug: { base: 0x700000, end: 0x1000000 } }];
	for (const name of ["Made Up", "\u9891\u9053", "A\u2192B"]) {
		const m = empty();
		for (let n = 1; n <= 8; n++) m.channels.push({ ...newChannel(m), number: n, name: `${name} ${n}` });
		const d = new Uint8Array(0x1000000).fill(0xFF);
		d.set(sample().read());
		d.set(encode(m).bytes, 0x700000);
		const f = await openFile("data-memory.bin", d, { radios });
		assert.deepEqual([f.kind, decode(f.image).channels.map((c) => c.name)], ["image", m.channels.map((c) => c.name)]);
		assert.equal(detect(d, "data-memory.bin", radios).id, "openfw-image");
	}
});

test("Tools page: a data flash read converts to a RadioFoundry codeplug image and to qdmr YAML; so does a stock backup", async () => {
	const b = sample().read();
	assert.equal(detect(b, "data-memory.bin").id, "dm32-stock");
	const full = new Uint8Array(0x1000000).fill(0xFF);
	full.set(b);
	const radios = [{ id: "made-up", codeplug: { base: 0x700000, end: 0x1000000 } }];
	assert.equal(detect(full, "data-memory.bin", radios).id, "dm32-stock");
	const [toImg, toYaml] = convertersFor("dm32-stock");
	const img = await toImg.convert(b, "data-memory.bin");
	assert.equal(img.name, "data-memory-rfoundry.bin");
	assert.equal(classify(img.data).layout, "openfw");
	assert.equal(decode(CodeplugImage.from(img.data)).channels[1].contact.name, "TAC 311");
	assert.match(new TextDecoder().decode((await toYaml.convert(b, "x.bin")).data), /name: DMR TS2/);
	await assert.rejects(toImg.convert(new Uint8Array(AREA).fill(0xFF), "x.bin"), /no stock codeplug/);

	const zipped = await makeBundle({ radio: { board: "dm32", name: "Baofeng DM-32UV" }, firmware_now: { kind: "stock" } },
		[{ file: "original-channels.bin", what: "c7000-data-start", addr: 0, data: b, complete: true }]);
	const fromBackup = await convertersFor("rfoundry-backup")[0].convert(zipped);
	assert.equal(fromBackup.name, "codeplug-dm32.bin");
	assert.deepEqual(fromBackup.notes, []);
	assert.deepEqual((await convertersFor("rfoundry-backup").find((c) => c.id === "backup-to-image-keys").convert(zipped)).notes, ["factory_no_keys"]);
	assert.equal(classify(fromBackup.data).layout, "openfw");
});

// --- After an install (migrate.js) ---

const RADIOS = [{ id: "dm32", codeplug: { base: 0x700000, end: 0xF00000, names: ["DM-32UV", "dm32"] } }];

test("convertPagedStock: the converted codeplug and its counts; null for a read without one", () => {
	const conv = convertPagedStock(sample().read());
	assert.deepEqual(conv.counts, { channels: 4, contacts: 4, rxLists: 1, zones: 2 });
	assert.equal(classify(conv.image.bytes).layout, "openfw");
	assert.equal(convertPagedStock(new Uint8Array(AREA).fill(0xFF)), null);
	assert.equal(convertPagedStock(null), null);
});

test("writeConverted: a blank radio gets the channels at its base; the stock area stays as it was", async () => {
	const stock = sample().read();
	const radio = new FakeCpsRadio({ board: "DM-32UV", base: 0x700000, end: 0xF00000, cable: true });
	radio.spi.set(stock, 0);
	const conv = convertPagedStock(stock);
	const steps = new Set();
	let asked = 0;
	const r = await writeConverted(new CpsSerial(radio.stream(), { cable: true }), RADIOS, conv,
		{ ask: async () => (asked++, true), progress: (what) => steps.add(what) });
	assert.deepEqual([r.written, r.ok, asked], [true, true, 0]);
	assert.deepEqual(r.have, conv.counts);
	assert.deepEqual([...steps].sort(), ["checking", "reading", "writing"]);
	assert.ok(radio.writes.every(([a]) => a >= 0x700000), "every write at the base");
	assert.deepEqual(radio.spi.subarray(0, AREA), stock, "stock area untouched");
	assert.equal(radio.reloads, 1);
});

test("writeConverted: a codeplug with channels on the radio is replaced only when the user says so; a foreign settings area is claimed", async () => {
	const m = empty();
	m.channels.push(newChannel({ number: 1, name: "Mine" }));
	const mine = encode(m);
	const conv = convertPagedStock(sample().read());
	const radio = new FakeCpsRadio({ board: "DM-32UV", base: 0x700000, end: 0xF00000, image: mine.bytes, cable: true });
	let seen = null;
	const no = await writeConverted(new CpsSerial(radio.stream(), { cable: true }), RADIOS, conv, { ask: async (now) => ((seen = now), false) });
	assert.equal(no.written, false);
	assert.equal(seen.channels, 1);
	assert.equal(radio.writes.length, 0, "nothing written");

	const foreign = new FakeCpsRadio({ board: "DM-32UV", base: 0x700000, end: 0xF00000, image: mine.bytes, cable: true, foreign: true });
	const yes = await writeConverted(new CpsSerial(foreign.stream(), { cable: true }), RADIOS, conv, { ask: async () => true });
	assert.deepEqual([yes.written, yes.ok], [true, true]);
	assert.equal(foreign.foreign, false, "the settings area was claimed");
	assert.deepEqual(decode(CodeplugImage.from(foreign.spi.slice(0x700000, 0x700000 + 0x120000))).channels.map((c) => c.name),
		["Repeater", "DMR TS2", "DMR TS1", "GMRS"]);
});

test("classify: a codeplug with every channel of its first block in use", () => {
	const b = new Uint8Array(AREA).fill(0xFF);
	const page = (at, id) => {
		const p = b.subarray(at, at + 0x1000);
		p.fill(0);
		p[0xFFF] = id;
		return p;
	};
	const ch = page(0x2000, 0x12);
	page(0x3000, 0x42);
	ch[0] = 84;
	for (let i = 0; i < 84; i++) {
		const r = 0x10 + 0x30 * i;
		ascii(ch, r, 16, `Ch ${i + 1}`);
		putFreq(ch, r + 0x10, 446000000 + 12500 * i);
		putFreq(ch, r + 0x14, 446000000 + 12500 * i);
	}
	assert.equal(classify(b).layout, DM32_STOCK);
});

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Stock AnyTone codeplugs (codeplug/stock_anytone.js, docs/spec/codeplug-stock-anytone.md): the pair's current block,
// tones, a channel record, the read of what the zones reach through the PC mode against the simulated radio
// (fakeanytone.js), and the conversion into a RadioFoundry codeplug image. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";

import * as sa from "../static/js/codeplug/stock_anytone.js";
import { getTone, putTone } from "../static/js/codeplug/fields.js";
import { importAnytone } from "../static/js/codeplug/stock_anytone.js";
import { decode, empty } from "../static/js/codeplug/model.js";
import { CodeplugImage } from "../static/js/codeplug/image.js";
import { AnytoneProgram } from "../static/js/flasher/anytone.js";
import { FakeAnytone, stockAnytone, SAMPLE_ANYTONE } from "../static/js/flasher/fakeanytone.js";
import { convertAnytone, imageCounts } from "../static/js/flasher/migrate.js";

const tail = (valid, obsolete) => {
	const t = new Uint8Array(16).fill(0xFF);
	if (obsolete) t.set([0xAA, 0xAA, 0x55, 0x55], 8);
	if (valid) t.set([0x55, 0x55, 0xAA, 0xAA], 12);
	return t;
};

test("stock anytone: the first block is current only with the valid marker and without the obsolete one", () => {
	const X = 0x02540000;
	assert.equal(sa.currentBlock(X, tail(true, false)), X);
	assert.equal(sa.currentBlock(X, tail(true, true)), X + sa.BLOCK);
	assert.equal(sa.currentBlock(X, tail(false, false)), X + sa.BLOCK);
});

test("stock anytone: tones by index, the custom tone and DCS codes", () => {
	assert.equal(sa.tone(0, 0, 0, 0), "");
	assert.equal(sa.tone(1, 0, 0, 0), "62.5");
	assert.equal(sa.tone(1, 50, 0, 0), "254.1");
	assert.equal(sa.tone(1, 0x33, 0, 1318), "131.8");
	assert.equal(sa.tone(2, 0, 0x013, 0), "D023N");
	assert.equal(sa.tone(2, 0, 0x1FF, 0), "D777N");
	assert.equal(sa.tone(2, 0, 0x200 | 0x013, 0), "D023I");
	assert.equal(sa.tone(1, 60, 0, 0), null);
	assert.equal(sa.tone(1, 25, 0, 0), "151.4");
	// the radio's index order, written out: the converter takes its table from the editor's list
	assert.deepEqual(sa.CTCSS, [
		625, 670, 693, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000, 1035, 1072, 1109, 1148, 1188, 1230,
		1273, 1318, 1365, 1413, 1462, 1514, 1567, 1598, 1622, 1655, 1679, 1713, 1738, 1773, 1799, 1835, 1862, 1899,
		1928, 1966, 1995, 2035, 2065, 2107, 2181, 2257, 2291, 2336, 2418, 2503, 2541
	]);
	// every tone and every DCS code, normal and inverted, is read as itself and stored as itself
	const stored = (t) => {
		const b = new Uint8Array(2);
		putTone(b, 0, t);
		return getTone(b, 0);
	};
	sa.CTCSS.forEach((f, i) => assert.equal(stored(sa.tone(1, i, 0, 0)), (f / 10).toFixed(1)));
	for (let v = 0; v < 512; v++) {
		const code = `D${v.toString(8).padStart(3, "0")}`;
		assert.equal(stored(sa.tone(2, 0, v, 0)), `${code}N`);
		assert.equal(stored(sa.tone(2, 0, 0x200 | v, 0)), `${code}I`);
	}
});

const read = async (opts = {}) => {
	const fake = new FakeAnytone({ memory: stockAnytone({ ...SAMPLE_ANYTONE, ...opts }), pairs: true });
	const p = new AnytoneProgram(fake.stream, { timeout: 50 });
	await p.hello();
	const steps = [];
	const tables = await sa.readAnytone((a, n) => p.read(a, n), (d, n) => steps.push([d, n]));
	return { fake, tables, steps };
};

test("stock anytone: what the zones reach is read, from whichever block of each pair is current", async () => {
	for (const first of [false, true]) {
		const { tables, steps, fake } = await read({ first });
		assert.deepEqual(tables.zones.map((z) => [z.name, z.channels]), [["Local", [0, 1, 2]], ["DMR", [2, 130]]]);
		const ch = Object.fromEntries(tables.channels.map((c) => [c.index, c]));
		assert.deepEqual(Object.keys(ch).map(Number), [0, 1, 2, 130]);
		assert.deepEqual([ch[1].rxHz, ch[1].txHz, ch[1].txTone, ch[1].rxTone, ch[1].wide], [147000000, 147600000, "100.0", "", true]);
		assert.deepEqual([ch[2].txHz, ch[2].type, ch[2].timeslot, ch[2].contact, ch[2].rxList], [430900000, 1, 2, 1001, 0]);
		assert.deepEqual(tables.lists.map((l) => [l.name, l.contacts]), [["Local", [3, 1001]]]);
		assert.deepEqual(tables.contacts.map((c) => [c.index, c.name, c.id, c.type]), [[3, "Local 9", 9, "group"], [1001, "World", 91, "group"]]);
		assert.deepEqual(tables.radio, { dmrId: 1234567, name: "N0CALL" });
		// progress only grows, and ends complete; about 13 KB read, nowhere near the whole NAND
		const [d, n] = steps[steps.length - 1];
		assert.equal(d, n);
		assert.ok(n < 16000, n);
		assert.ok(fake.reads * 16 >= n);
	}
});

test("stock anytone: what the bitmaps say is gone isn't read: a zone's deleted channel, a free contact, a dropped list", async () => {
	const memory = stockAnytone(SAMPLE_ANYTONE);
	const clear = (addr, i, on) => {
		const e = memory.find(([a, b]) => a <= addr + sa.BLOCK && addr + sa.BLOCK < a + b.length);
		const b = e[1], o = addr + sa.BLOCK - e[0];
		if (on) b[o + (i >> 3)] |= 1 << (i & 7); else b[o + (i >> 3)] &= ~(1 << (i & 7));
	};
	clear(sa.MAP.channels, 130, false);
	clear(sa.MAP.contacts, 3, true);
	const fake = new FakeAnytone({ memory, pairs: true });
	const p = new AnytoneProgram(fake.stream, { timeout: 50 });
	await p.hello();
	let tables = await sa.readAnytone((a, n) => p.read(a, n));
	assert.deepEqual(tables.zones.map((z) => z.channels), [[0, 1, 2], [2]]);
	assert.deepEqual(tables.contacts.map((c) => c.index), [1001]);
	clear(sa.MAP.lists, 0, false);
	tables = await sa.readAnytone((a, n) => p.read(a, n));
	assert.deepEqual(tables.lists, []);
});

test("stock anytone: the conversion fills a RadioFoundry codeplug, mixed channels in their transmit mode", async () => {
	const { tables } = await read({ channels: { ...SAMPLE_ANYTONE.channels, 0: { name: "Mixed", rx: 446000000, type: 2 } } });
	const conv = convertAnytone(tables);
	assert.deepEqual(conv.counts, { channels: 4, contacts: 2, rxLists: 1, zones: 2 });
	assert.deepEqual(conv.notes.map((x) => x.code).sort(), ["mixed_mode"]);
	assert.deepEqual(imageCounts(conv.image), conv.counts);
	const m = decode(CodeplugImage.from(conv.image));
	assert.deepEqual(m.channels.map((c) => [c.name, c.mode, c.rxHz, c.txHz]),
		[["Mixed", "fm", 446000000, 446000000], ["Repeater", "fm", 147000000, 147600000], ["DMR Local", "dmr", 438500000, 430900000],
			["DMR TG9", "dmr", 439500000, 439500000]]);
	assert.equal(m.channels[1].txTone, "100.0");
	assert.equal(m.channels[1].bw, 25);
	assert.equal(m.channels[2].timeslot, 2);
	assert.equal(m.channels[2].contact?.name, "World");
	assert.equal(m.channels[3].rxList?.name, "Local");
	assert.deepEqual(m.zones.map((z) => [z.name, z.channels.map((c) => c.name)]), [["Local", ["Mixed", "Repeater", "DMR Local"]], ["DMR", ["DMR Local", "DMR TG9"]]]);
	assert.equal(m.general.dmrId, 1234567);
});

test("anytone conversion: talkaround sends the receive frequency and tone, reverse swaps the sides of an analog channel", async () => {
	const base = { rx: 438750000, offset: 500000, dir: 2, rxTone: 88.5, txTone: 151.4 };
	const cases = [
		[{}, 438750000, 438250000, "88.5", "151.4"],
		[{ talkaround: true }, 438750000, 438750000, "88.5", "88.5"],
		[{ talkaround: true, rxOnly: true }, 438750000, 438750000, "88.5", "88.5"],
		[{ talkaround: true, rxTone: null }, 438750000, 438750000, "", ""],
		[{ reverse: true }, 438250000, 438750000, "151.4", "88.5"],
		[{ reverse: true, rxTone: null }, 438250000, 438750000, "151.4", ""],
		[{ reverse: true, type: 2 }, 438250000, 438750000, "151.4", "88.5"],
		[{ reverse: true, rxOnly: true }, 438250000, 438750000, "151.4", "88.5"],
		[{ reverse: true, talkaround: true }, 438750000, 438750000, "88.5", "88.5"],
		// a channel that transmits digital: talkaround only, and it has no tones
		[{ type: 1, reverse: true }, 438750000, 438250000, "", ""],
		[{ type: 3, reverse: true }, 438750000, 438250000, "", ""],
		[{ type: 1, talkaround: true }, 438750000, 438750000, "", ""],
	];
	const channels = Object.fromEntries(cases.map(([c], i) => [i, { ...base, name: `C${i}`, ...c }]));
	const { tables } = await read({ zones: [{ name: "Z", channels: cases.map((_, i) => i) }], channels });
	const conv = convertAnytone(tables);
	const m = decode(CodeplugImage.from(conv.image));
	assert.deepEqual(m.channels.map((c) => [c.rxHz, c.txHz, c.rxTone, c.txTone, c.rxOnly]),
		cases.map(([c, ...want]) => [...want, !!c.rxOnly]));
	// noted: each channel talkaround or reverse changed, not a simplex one with one tone
	const count = (c, code) => c.notes.find((x) => x.code === code)?.n ?? 0;
	assert.deepEqual([count(conv, "talkaround"), count(conv, "reverse")], [5, 4]);
	const simplex = { name: "S", rx: 438500000, rxTone: 88.5, txTone: 88.5 };
	const same = convertAnytone((await read({ zones: [{ name: "Z", channels: [0, 1, 2] }],
		channels: { 0: { ...simplex, talkaround: true }, 1: { ...simplex, reverse: true }, 2: { ...simplex, type: 1, rxTone: null, talkaround: true } } })).tables);
	assert.deepEqual([count(same, "talkaround"), count(same, "reverse")], [0, 0]);
	// a corrupt offset drops the channel, whichever side it lands on
	const corrupt = [{ dir: 2, offset: 500000000 }, { dir: 1, offset: 600000000 }].flatMap((c) => [c, { ...c, reverse: true }]);
	const dropped = convertAnytone((await read({ zones: [{ name: "Z", channels: [0, 1, 2, 3] }],
		channels: Object.fromEntries(corrupt.map((c, i) => [i, { ...simplex, ...c }])) })).tables);
	assert.deepEqual([dropped.counts.channels, count(dropped, "bad_frequency"), count(dropped, "reverse")], [0, 4, 0]);
});

test("stock anytone: an empty radio reads only the zone names and converts to nothing", async () => {
	const fake = new FakeAnytone({ memory: [], pairs: true });
	const p = new AnytoneProgram(fake.stream, { timeout: 50 });
	await p.hello();
	const tables = await sa.readAnytone((a, n) => p.read(a, n));
	assert.deepEqual([tables.zones, tables.channels], [[], []]);
	assert.equal(convertAnytone(tables).counts.channels, 0);
	assert.ok(empty());
});

// What a bigger radio holds: channels in no zone, talk groups no channel uses, a list no channel uses, scan lists and
// a second radio ID
const BIG = {
	zones: [{ name: "Local", channels: [0, 1] }],
	channels: {
		0: { name: "Simplex", rx: 146520000 },
		1: { name: "Repeater", rx: 147000000, offset: 600000, dir: 1 },
		5: { name: "Loose FM", rx: 145500000, scanList: 0 },
		9: { name: "DMR A", rx: 438500000, type: 1, contact: 7, rxList: 1, radioId: 2, scanList: 1 },
		10: { name: "DMR B", rx: 438600000, type: 1, contact: 8, rxList: 0, radioId: 0 },
	},
	lists: [{ index: 0, name: "Main", contacts: [7] }, { index: 1, name: "Spare", contacts: [8, 20] }, { index: 4, name: "Unused", contacts: [30] }],
	contacts: [7, 8, 20, 30, 31, 32].map((i) => ({ index: i, name: `TG ${i}`, type: "group", id: 3100 + i })),
	scanLists: [{ index: 0, name: "Scan A", channels: [0, 1, 5] }, { index: 1, name: "Scan B", channels: [9, 10] }],
	radioId: { id: 1234567, name: "N0CALL" },
	ids: [{ index: 2, id: 7654321, name: "Second" }],
};

test("stock anytone: every channel, list, and talk group the radio holds is read, not only what the zones reach", async () => {
	const { tables, steps } = await read(BIG);
	assert.deepEqual(tables.channels.map((c) => c.index), [0, 1, 5, 9, 10]);
	assert.deepEqual(tables.lists.map((l) => l.index), [0, 1, 4]);
	assert.deepEqual(tables.contacts.map((c) => c.index), [7, 8, 20, 30, 31, 32]);
	assert.deepEqual(tables.found, { channels: 5, contacts: 6, lists: 3 });
	assert.deepEqual(tables.scanLists.map((l) => [l.name, l.channels]), [["Scan A", [0, 1, 5]], ["Scan B", [9, 10]]]);
	assert.deepEqual([...tables.ids], [[0, { dmrId: 1234567, name: "N0CALL" }], [2, { dmrId: 7654321, name: "Second" }]]);
	const [d, n] = steps[steps.length - 1];
	assert.equal(d, n);
});

test("stock anytone: the conversion keeps all of it: unzoned channels in a zone of their own, scan lists as zones, a channel's own radio ID", async () => {
	const { tables } = await read(BIG);
	const conv = convertAnytone(tables);
	assert.deepEqual(conv.counts, { channels: 5, contacts: 6, rxLists: 3, zones: 4 });
	assert.deepEqual(conv.notes.map((x) => x.code).sort(), ["scan_zones", "unzoned"]);
	const m = decode(CodeplugImage.from(conv.image));
	assert.deepEqual(m.zones.map((z) => [z.name, z.channels.map((c) => c.name)]),
		[["Local", ["Simplex", "Repeater"]], ["Other", ["Loose FM", "DMR A", "DMR B"]], ["Scan A", ["Simplex", "Repeater", "Loose FM"]], ["Scan B", ["DMR A", "DMR B"]]]);
	assert.deepEqual(m.channels.map((c) => [c.name, c.dmrId]), [["Simplex", 0], ["Repeater", 0], ["Loose FM", 0], ["DMR A", 7654321], ["DMR B", 0]]);
	assert.equal(m.general.dmrId, 1234567);
	assert.deepEqual(m.rxLists.map((l) => [l.name, l.contacts.map((c) => c.name)]),
		[["Main", ["TG 7"]], ["Spare", ["TG 8", "TG 20"]], ["Unused", ["TG 30"]]]);
	assert.equal(m.contacts.length, 6);
});

// the tables a read gives, by hand
const ch = (index, name) => ({ index, name, rxHz: 146000000 + index * 12500, txHz: 146000000 + index * 12500, type: 0, power: 2, wide: false,
	rxTone: "", txTone: "", rxOnly: false, contact: 0, radioId: 0, rxList: 0xFF, scanList: 0xFF, colorCode: 1, timeslot: 1 });
const tablesOf = (n, over = {}) => ({ zones: [], channels: Array.from({ length: n }, (_, i) => ch(i, `C${i}`)), lists: [], contacts: [], scanLists: [],
	ids: new Map(), radio: { dmrId: 0, name: "" }, ...over });

test("stock anytone: a zone of more than 80 channels is split, and no zone name is used twice", () => {
	const t = tablesOf(170, { zones: [{ index: 0, name: "Big", channels: Array.from({ length: 170 }, (_, i) => i) }, { index: 1, name: "Big", channels: [0] }] });
	const m = empty();
	const r = importAnytone(m, t);
	assert.deepEqual(m.zones.map((z) => [z.name, z.channels.length]), [["Big", 80], ["Big 2", 80], ["Big 3", 10], ["Big 4", 1]]);
	assert.deepEqual(r.notes, [{ code: "zone_split", n: 1 }]);
});

test("stock anytone: channels in no zone go into Other, numbered when a zone already has that name", () => {
	const m = empty();
	importAnytone(m, tablesOf(3, { zones: [{ index: 0, name: "Other", channels: [0] }] }));
	assert.deepEqual(m.zones.map((z) => [z.name, z.channels.map((c) => c.name)]), [["Other", ["C0"]], ["Other 2", ["C1", "C2"]]]);
	const n = empty();
	importAnytone(n, tablesOf(100));
	assert.deepEqual(n.zones.map((z) => [z.name, z.channels.length]), [["Other", 80], ["Other 2", 20]]);
});

test("stock anytone: past 68 zones the rest are left out and said", () => {
	const zones = Array.from({ length: 70 }, (_, i) => ({ index: i, name: `Z${i}`, channels: [i] }));
	const m = empty();
	const r = importAnytone(m, tablesOf(70, { zones }));
	assert.equal(m.zones.length, 68);
	assert.deepEqual(r.notes, [{ code: "too_many_zones", n: 2 }]);
});

test("stock anytone: more channels, talk groups, and lists than the codeplug holds are counted from what the radio has", () => {
	const m = empty();
	const t = tablesOf(1024, { found: { channels: 1500, contacts: 2000, lists: 100 } });
	const r = importAnytone(m, t);
	assert.deepEqual(r.notes.map((x) => [x.code, x.n]).sort(), [["too_many_channels", 476], ["too_many_contacts", 976], ["too_many_rxLists", 24], ["unzoned", 1024]]);
});

test("stock anytone: names are GBK: Chinese comes through, cut by the bytes the field holds", () => {
	const zh = Uint8Array.of(0xD6, 0xD0, 0xCE, 0xC4, 0xD6, 0xD0, 0xCE, 0xC4, 0xD6, 0xD0, 0xCE, 0xC4, 0, 0, 0, 0, 0);
	assert.equal(sa.text(zh, 0, 17), "中文中文中文");
	assert.equal(sa.text(Uint8Array.of(0x41, 0x42, 0, 0x43), 0, 17), "AB");
	assert.equal(sa.text(Uint8Array.of(0x41, 0x01, 0), 0, 17), "");
	assert.equal(sa.text(Uint8Array.of(0xFF, 0xFF, 0xFF), 0, 17), "");
	// Greek and Cyrillic are in GBK, but not in a RadioFoundry name: a name of nothing else has none, another keeps the rest
	assert.equal(sa.text(Uint8Array.of(0xA7, 0xAE, 0xA7, 0xE0, 0), 0, 17), "");
	assert.equal(sa.text(Uint8Array.of(0xA7, 0xAE, 0x20, 0x2D, 0), 0, 17), "");
	assert.equal(sa.text(Uint8Array.of(0x37, 0x30, 0x63, 0x6D, 0x20, 0xA6, 0xCC, 0), 0, 17), "70cm ?");
	assert.equal(sa.text(Uint8Array.of(0x54, 0xA8, 0xAD, 0x6B, 0x79, 0xA8, 0xAD, 0), 0, 17), "T?ky?");
	assert.equal(sa.text(Uint8Array.of(0xD6, 0xD0, 0xA6, 0xB8, 0), 0, 17), "中?");
	const m = empty();
	const t = tablesOf(1);
	t.channels[0].name = "中文中文中文";
	const r = importAnytone(m, t);
	// 16 bytes hold five characters of three bytes
	assert.equal(m.channels[0].name, "中文中文中");
	assert.deepEqual(r.notes.map((x) => x.code).sort(), ["shortened", "unzoned"]);
});

test("stock anytone: a table with every bit set is read when the radio isn't erased, and one never written is not", async () => {
	const lists = Array.from({ length: sa.AT.nLists }, (_, i) => ({ index: i, name: `L${i}`, contacts: [7] }));
	const { tables } = await read({ ...BIG, lists });
	assert.equal(tables.lists.length, 76);
	assert.equal(tables.found.lists, 250);
	// the lists' block never written: every bit set, nothing behind it
	const memory = stockAnytone(BIG).map(([a, b]) => [a, a === sa.MAP.lists + sa.BLOCK ? new Uint8Array(b.length).fill(0xFF) : b])
		.filter(([a]) => a < sa.AT.lists || a >= sa.AT.lists + 2 * sa.BLOCK);
	const p = new AnytoneProgram(new FakeAnytone({ memory, pairs: true }).stream, { timeout: 50 });
	await p.hello();
	const t = await sa.readAnytone((a, n) => p.read(a, n));
	assert.deepEqual([t.lists, t.found.lists, t.channels.length], [[], 0, 5]);
});

test("stock anytone: a zone whose name can't be read keeps its channels, under a default name", async () => {
	const { tables } = await read({ ...BIG, zones: [{ name: "Local", channels: [0] }, { name: "\x01bad", channels: [1, 5] }] });
	assert.deepEqual(tables.zones.map((z) => [z.name, z.channels]), [["Local", [0]], ["Zone 2", [1, 5]]]);
});

test("stock anytone: the radio's ID is the one its digital channels use, whatever the analog ones say", async () => {
	const { tables } = await read({ ...BIG, channels: { ...BIG.channels, 10: { ...BIG.channels[10], radioId: 2 } } });
	assert.equal(tables.radio.dmrId, 7654321);
});

test("stock anytone: the radio's own zones keep their place and their names when split zones and scan lists need more", () => {
	const all = Array.from({ length: 100 }, (_, i) => i);
	// 67 zones, the first of 100 channels: 68 pieces, so nothing is left for Other or the scan list
	const zones = [{ index: 0, name: "Big", channels: all }, ...Array.from({ length: 66 }, (_, i) => ({ index: i + 1, name: `Z${i}`, channels: [i] }))];
	const scanLists = [{ index: 0, name: "Scan", channels: [0, 1] }];
	let m = empty();
	let r = importAnytone(m, tablesOf(101, { zones, scanLists }));
	assert.deepEqual(m.zones.map((z) => z.name).slice(0, 3), ["Big", "Big 2", "Z0"]);
	assert.equal(m.zones[67].name, "Z65");
	assert.deepEqual(r.notes, [{ code: "too_many_zones", n: 2 }, { code: "zone_split", n: 1 }]);
	// one zone more: the split zone's second piece goes before a zone of the radio's does
	m = empty();
	r = importAnytone(m, tablesOf(100, { zones: [...zones, { index: 67, name: "Last", channels: [5] }] }));
	assert.deepEqual([m.zones[0].name, m.zones[1].name, m.zones[67].name], ["Big", "Z0", "Last"]);
	assert.deepEqual(r.notes, [{ code: "too_many_zones", n: 1 }]);
	// a number never takes a name one of the radio's own zones has
	m = empty();
	importAnytone(m, tablesOf(100, { zones: [{ index: 0, name: "Big", channels: all }, { index: 1, name: "Big 2", channels: [0] }] }));
	assert.deepEqual(m.zones.map((z) => [z.name, z.channels.length]), [["Big", 80], ["Big 3", 20], ["Big 2", 1]]);
});

test("stock anytone: a scan list with exactly a zone's channels is left out and said", () => {
	const scanLists = [{ index: 0, name: "Same", channels: [2, 0, 1] }, { index: 1, name: "Fewer", channels: [0, 1] },
		{ index: 2, name: "More", channels: [0, 1, 2, 3] }];
	let m = empty();
	let r = importAnytone(m, tablesOf(4, { zones: [{ index: 0, name: "Local", channels: [0, 1, 2] }, { index: 1, name: "Last", channels: [3] }], scanLists }));
	assert.deepEqual(m.zones.map((z) => z.name), ["Local", "Last", "Fewer", "More"]);
	assert.deepEqual(r.notes, [{ code: "scan_repeats", n: 1 }, { code: "scan_zones", n: 2 }]);
	// a zone there is no room for has no channels to repeat: the list is one of the zones left out
	const zones = Array.from({ length: 69 }, (_, i) => ({ index: i, name: `Z${i}`, channels: i < 68 ? [0] : [1, 2] }));
	m = empty();
	r = importAnytone(m, tablesOf(4, { zones, scanLists: [{ index: 0, name: "Scan", channels: [1, 2] }] }));
	assert.equal(m.zones.length, 68);
	assert.deepEqual(r.notes.filter((x) => x.code !== "unzoned"), [{ code: "too_many_zones", n: 3 }]);
});

test("stock anytone: hidden zones come across as ordinary ones and are counted", async () => {
	const zones = [{ name: "Shown", channels: [0] }, { name: "Away", channels: [1, 2], hidden: true }];
	const { tables } = await read({ zones });
	assert.deepEqual(tables.zones.map((z) => z.hidden), [false, true]);
	const conv = convertAnytone(tables);
	assert.deepEqual(decode(CodeplugImage.from(conv.image)).zones.map((z) => z.name).slice(0, 2), ["Shown", "Away"]);
	assert.deepEqual(conv.notes.filter((x) => x.code === "zone_hidden"), [{ code: "zone_hidden", n: 1 }]);
	// none hidden: nothing is said
	const plain = convertAnytone((await read()).tables);
	assert.ok(!plain.notes.some((x) => x.code === "zone_hidden"));
});

test("stock anytone: a name cut in the middle of a Chinese character keeps the characters before it", () => {
	assert.equal(sa.text(Uint8Array.of(0x41, 0xD6, 0xD0, 0xCE, 0), 0, 5), "A中");
	assert.equal(sa.text(Uint8Array.of(0xCE, 0), 0, 2), "");
});

test("stock anytone: zones whose names differ only in letters the radio can't show are numbered", async () => {
	const { tables } = await read();
	tables.zones = [[0xA6, 0xB8], [0xA6, 0xC4]].map((greek, i) => ({ index: i, name: sa.text(Uint8Array.of(0x5A, ...greek, 0), 0, 17), channels: [i] }));
	const conv = convertAnytone(tables);
	assert.deepEqual(decode(CodeplugImage.from(conv.image)).zones.map((z) => z.name).slice(0, 2), ["Z?", "Z? 2"]);
});

test("stock anytone: a contact with no DMR ID is left out and said, so the radio holds what the page counted", () => {
	const contacts = [[1, "group"], [0, "group"], [99999999, "private"], [0, "all"]].map(([id, type], index) => ({ index, name: `T${index}`, type, id }));
	const conv = convertAnytone(tablesOf(1, { contacts }));
	assert.equal(conv.counts.contacts, 2);
	assert.deepEqual(imageCounts(conv.image), conv.counts);
	assert.deepEqual(conv.notes.filter((x) => x.code === "contact_id"), [{ code: "contact_id", n: 2 }]);
});

test("stock anytone: past 1024 channels a scan list's come before the loose ones, and a list cut short repeats no zone", async () => {
	const channels = Object.fromEntries(Array.from({ length: 1030 }, (_, i) => [i, { name: `C${i}`, rx: 146000000 + i * 12500 }]));
	const { tables } = await read({ zones: [{ name: "Local", channels: [0, 1] }], channels, lists: [], contacts: [],
		scanLists: [{ index: 0, name: "Scan", channels: [0, 1, 1029] }] });
	assert.equal(tables.channels.length, 1024);
	assert.equal(tables.channels.at(-1).index, 1029);
	const m = empty();
	const r = importAnytone(m, tablesOf(2, { zones: [{ index: 0, name: "Local", channels: [0, 1] }], scanLists: [{ index: 0, name: "Scan", channels: [0, 1, 1029] }] }));
	assert.deepEqual(m.zones.map((z) => z.name), ["Local", "Scan"]);
	assert.deepEqual(r.notes, [{ code: "scan_zones", n: 1 }]);
});

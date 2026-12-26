// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Undo and redo after a write to the radio: the next write sends them. The page's own load, change, undo and write
// (cut out of editor/app.js) against the simulated radio, checked by the bytes the radio then holds.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createContext, runInContext } from "node:vm";
import { CodeplugImage, IDDB_HEADER } from "../static/js/codeplug/image.js";
import { FakeCpsRadio } from "../static/js/codeplug/fakecps.js";
import { History } from "../static/js/editor/undo.js";
import { equal } from "../static/js/flasher/bytes.js";
import * as iddb from "../static/js/codeplug/iddb.js";
import * as kv from "../static/js/codeplug/kv.js";
import * as model from "../static/js/codeplug/model.js";
import * as modes from "../static/js/codeplug/channelmodes.js";
import * as records from "../static/js/codeplug/records.js";
import * as transport from "../static/js/codeplug/transport.js";

const { decode, encode, empty, newChannel } = model;
const app = readFileSync(new URL("../static/js/editor/app.js", import.meta.url), "utf8");
function part(from, to) {
	const a = app.indexOf(from), b = app.indexOf(to, a);
	assert.ok(a >= 0 && b > a, `app.js has ${from}`);
	return app.slice(a, b);
}
const PAGE = [
	part("function load(", "// report: a failure worth"),
	part("function sizedRadio(", "function radioError("),
	part("async function onLine(", "// The radio's bytes as now known"),
	part("function readSkippedIddb(", "async function readRadio("),
	part("// Whether two images hold the same ID database", "// The ID database rewritten in format C"),
	part("function iddbEdited(", "// The ID database cut to"),
	part("function keepPref(", "async function dropConnection("),
	`const pageApi = { ${part("markIddb() {", "// the radio's ID database when a read skipped it")} };`,
	part("function undo(", "document.addEventListener(\"keydown\""),
].join("\n");
const RADIOS = [{ id: "test", name: "Test", codeplug: { names: ["Test"], base: 0, end: 0xE00000 } }];

const P25 = 2, FOREIGN = 0x7001;	// a key the editor doesn't know
const bytes = (img) => img.bytes ?? img;

class Radio {
	constructor(img, uid = 0x11) {
		this.fake = new FakeCpsRadio({ board: "Test", image: bytes(img), uid });
	}
	get image() { return CodeplugImage.from(this.fake.spi.slice(0, 0x120000)); }
	get model() { return decode(this.image); }
	get entries() { return kv.decodeArea(this.fake.spi).entries; }
	key(k) { const v = kv.getValue(this.entries, k); return v && [...v]; }
}

// The page with a radio on its cable. swap(): another radio on the same cable
async function openPage(radio) {
	const store = {}, line = { radio };
	const stream = radio.fake.stream();
	stream.write = async (d) => {
		const old = stream.buf, add = line.radio.fake.answer(d);
		stream.buf = new Uint8Array(old.length + add.length);
		stream.buf.set(old);
		stream.buf.set(add, old.length);
	};
	const S = { model: null, history: new History(), radios: RADIOS, conn: null, areaSource: null, iddbChanged: false, said: "", asked: null, nodes: [] };
	const ctx = createContext({ ...records, ...iddb, ...kv, ...transport, ...modes, ...model, S, CodeplugImage, equal,
		convertDb: iddb.convert, dbHeader: iddb.readHeader, h: () => { const n = {}; S.nodes.push(n); return n; }, t: (k) => k, fmtNum: String, localStorage: {
			getItem: (k) => store[k] ?? null, setItem: (k, v) => { store[k] = v; } },
		diag: { note() {} }, problems: () => [], refresh() {}, setTimeout() {}, clearTimeout() {}, saveDraft() {}, saveBytes: () => null, keepRadioImage() {}, offerFit() { throw new Error("offerFit"); },
		say: (text) => { S.said = text; }, show() {}, ensureStorage: async () => true, connect: async () => S.conn, writeRadio() {},
		withProgress: (_, fn) => fn({ set() {} }), exclusive: (fn) => fn(), fail: (stage, e) => { throw new Error(stage, { cause: e }); },
		dialog: (title, body, label, ok) => { S.asked = { body, ok }; } });
	runInContext(PAGE, ctx);
	ctx.IDDB_HEADER = IDDB_HEADER;
	const tr = new transport.CpsSerial(stream);
	const { radio: r, probe } = await tr.identify(RADIOS);
	S.conn = { transport: tr, radio: r, probe, image: null, uid: null, dbKnown: false };
	const page = {
		S,
		get model() { return S.model; },
		swap(next) { line.radio = next; },
		open(img) { ctx.load(decode(CodeplugImage.from(bytes(img))), "file"); },
		// skip: the radio's ID database left out, as when the user chooses Skip
		async read({ skip = false } = {}) {
			await ctx.onLine(S.conn);
			const img = await tr.read({ iddb: !skip }), head = iddb.readHeader(img.bytes);
			S.conn.image = img.clone();
			S.conn.dbKnown = !head || !skip;
			if (head && skip) img.bytes.fill(0xFF, IDDB_HEADER[0], IDDB_HEADER[1]);
			ctx.load(decode(img), "radio", { fromRadio: true });
			S.iddbSkipped = head && skip ? { count: head.count } : null;
		},
		readDb: () => ctx.readSkippedIddb(),
		// what the page's database tab calls after a change
		markDb: () => runInContext("pageApi.markIddb()", ctx),
		edit(fn) { ctx.change("edit", () => { fn(S.model); }); },
		undo: () => ctx.undo(),
		redo: () => ctx.redo(),
		// Write to Radio, then Write in its dialog. keep: the box that keeps the radio's own name and IDs. False when the
		// page had nothing to send
		async write({ keep = false } = {}) {
			store["rfoundry-editor-keep-identity"] = keep ? "1" : "0";
			S.asked = null;
			S.nodes = [];
			S.said = "";
			await ctx.planWrite();
			if (!S.asked) {
				assert.equal(S.said, "editor.write_nothing");
				return false;
			}
			let done;
			ctx.exclusive = (fn) => (done = fn());
			S.asked.ok(() => {});
			ctx.exclusive = (fn) => fn();
			await done;
			assert.equal(S.said, "editor.write_done");
			return true;
		},
	};
	return page;
}

function codeplug(make = () => {}, names = ["One", "Two", "Three"]) {
	const m = empty();
	for (const name of names) m.channels.push(newChannel({ name, rxHz: 446000000, txHz: 446000000 }));
	make(m);
	return encode(m);
}
const plain = () => codeplug(() => {}, ["File 1", "File 2", "File 3"]);	// no settings area
const system = (m, name) => {
	const s = modes.newSystem(m, 3, name);
	s.tx = false;
	m.systems.push(s);
	return s;
};
const unitId = (m, id) => (m.modeSettings = { ...m.modeSettings, [P25]: { ...m.modeSettings[P25], unitId: id } });
const full = () => {
	const img = codeplug((m) => {
		const s = system(m, "County");
		modes.setKind(m, m.channels[0], 3);
		m.channels[0].system = s;
		modes.setKind(m, m.channels[1], P25);
		m.channels[1].params.rxNac = 0x293;
		unitId(m, 111);
		m.general.arsServer = 100;
	});
	kv.putArea(img.bytes, kv.setValue(kv.decodeArea(img.bytes).entries, FOREIGN, Uint8Array.of(1)));
	return img;
};

// what: [the edit, what the radio then says, before and after it]
const EDITS = {
	"the P25 unit ID": [(m) => unitId(m, 222), (m) => m.modeSettings[P25].unitId, 111, 222],
	"a general setting": [(m) => (m.general.arsServer = 200), (m) => m.general.arsServer, 100, 200],
	"a setting that had no value": [(m) => (m.general.ipGateway = 7), (m) => m.general.ipGateway, null, 7],
	"a setting taken away": [(m) => (m.general.arsServer = null), (m) => m.general.arsServer, 100, null],
	"a system's transmit permission": [(m) => (m.systems[0].tx = true), (m) => m.systems[0].tx, false, true],
	"a system added": [(m) => system(m, "Second"), (m) => m.systems.length, 1, 2],
	"a system deleted": [(m) => model.remove(m, "systems", [m.systems[0]]), (m) => m.systems.length, 1, 0],
	"a P25 channel's settings": [(m) => (m.channels[1].params = { ...m.channels[1].params, rxNac: 0x111 }), (m) => m.channels[1].params?.rxNac, 0x293, 0x111],
	"a P25 channel made DMR": [(m) => modes.setKind(m, m.channels[1], 0, "dmr"), (m) => m.channels[1].kind || 0, P25, 0],
	"a P25 channel deleted": [(m) => model.remove(m, "channels", [m.channels[1]]), (m) => m.channels.filter((c) => c.kind === P25).length, 1, 0],
	"a channel's name": [(m) => (m.channels[2].name = "Other"), (m) => m.channels.at(-1).name, "Three", "Other"],
};
for (const [what, [edit, get, was, now]] of Object.entries(EDITS)) {
	test(`undo and redo after a write are sent: ${what}`, async () => {
		const r = new Radio(full()), p = await openPage(r), before = r.image;
		await p.read();
		p.edit(edit);
		await p.write();
		assert.equal(get(r.model), now, "written");
		for (let round = 0; round < 2; round++) {
			p.undo();
			assert.equal(get(p.model), was);
			assert.ok(await p.write(), "an undone edit is something to write");
			assert.equal(get(r.model), was, `undone, round ${round}`);
			assert.ok(r.entries.every((e) => kv.getValue(kv.decodeArea(before.bytes).entries, e.key)?.join() === e.value.join()), "the settings as before the edit");
			assert.equal(r.entries.length, kv.decodeArea(before.bytes).entries.length);
			assert.ok(!await p.write(), "then nothing is left to write");
			p.redo();
			assert.ok(await p.write());
			assert.equal(get(r.model), now, `redone, round ${round}`);
		}
		assert.deepEqual(r.key(FOREIGN), [1]);
	});
}

test("several writes, then as many undos: each one is sent", async () => {
	const r = new Radio(full()), p = await openPage(r);
	await p.read();
	for (const v of [201, 202, 203]) {
		p.edit((m) => (m.general.arsServer = v));
		await p.write();
	}
	for (const v of [202, 201, 100]) {
		p.undo();
		await p.write();
		assert.equal(r.model.general.arsServer, v);
	}
	// three undos, one write
	for (let i = 0; i < 3; i++) p.redo();
	await p.write();
	assert.equal(r.model.general.arsServer, 203);
	// an undo, then another edit instead of the redo
	p.undo();
	p.edit((m) => (m.general.ipGateway = 9));
	await p.write();
	assert.deepEqual([r.model.general.arsServer, r.model.general.ipGateway], [202, 9]);
});

test("the first settings of a codeplug that had none, undone after a write, leave the radio", async () => {
	for (const way of ["read", "opened"]) {
		const r = new Radio(codeplug()), p = await openPage(r);
		if (way === "read") await p.read();
		else p.open(codeplug((m) => (m.channels[0].name = "File")));
		p.edit((m) => { unitId(m, 222); m.general.arsServer = 5; });
		await p.write();
		assert.equal(r.model.modeSettings[P25].unitId, 222);
		p.undo();
		assert.ok(await p.write(), way);
		assert.deepEqual([r.model.modeSettings[P25].unitId, r.model.general.arsServer], [0, null], way);
	}
});

test("settings only the radio has survive a second write and an undo of a codeplug without settings", async () => {
	const r = new Radio(full()), p = await openPage(r), was = JSON.stringify(r.entries);
	p.open(plain());
	p.edit((m) => (m.channels[0].name = "Mine"));
	await p.write();
	assert.equal(JSON.stringify(r.entries), was, "first write");
	assert.ok(!await p.write(), "nothing changed since");
	p.edit((m) => (m.channels[0].name = "Again"));
	await p.write();
	assert.equal(JSON.stringify(r.entries), was, "second write");
	p.undo();
	p.undo();
	p.edit((m) => (m.general.ipGateway = 7));
	await p.write();
	assert.equal(r.model.general.ipGateway, 7);
	assert.equal(JSON.stringify(r.entries.filter((e) => e.key !== kv.KEY.ipGateway)), was, "undone, then a setting added");
	p.undo();
	await p.write();
	assert.equal(JSON.stringify(r.entries), was, "and undone");
});

test("a second read starts a new comparison: a setting put back to what was last written is sent", async () => {
	const r = new Radio(full()), p = await openPage(r), set = (v) => (m) => (m.general.arsServer = v);
	await p.read();
	p.edit(set(200));
	await p.write();
	const m = r.model;
	m.general.arsServer = 300;	// changed on the radio
	r.fake.spi.set(encode(m).bytes);
	await p.read();
	assert.equal(p.model.general.arsServer, 300);
	p.edit(set(200));
	await p.write();
	assert.equal(r.model.general.arsServer, 200);
});

test("a write that kept the radio's own IDs leaves the codeplug's to be sent", async () => {
	const r = new Radio(full()), p = await openPage(r);
	p.open(codeplug((m) => unitId(m, 555)));
	await p.write({ keep: true });
	assert.equal(r.model.modeSettings[P25].unitId, 111, "kept");
	assert.equal(p.model.modeSettings[P25].unitId, 555);
	assert.ok(!await p.write({ keep: true }), "kept again");
	p.edit((m) => (m.channels[0].name = "Mine"));
	await p.write();
	assert.equal(r.model.modeSettings[P25].unitId, 555, "not kept");
	p.undo();
	await p.write({ keep: true });
	assert.deepEqual([r.model.modeSettings[P25].unitId, r.model.channels[0].name], [555, "One"]);
});

test("a system added to a codeplug without settings takes the radio's leftover tags off", async () => {
	const r = new Radio(full()), p = await openPage(r);
	p.open(plain());
	p.edit((m) => (m.channels[0].name = "File 0"));
	await p.write();
	assert.ok(r.key(0x0400) && r.key(0x0401));
	p.undo();
	p.edit((m) => system(m, "New"));
	await p.write();
	assert.deepEqual([r.key(0x0400), r.key(0x0401), r.model.systems.map((s) => s.name)], [null, null, ["New"]]);
	assert.deepEqual(r.key(FOREIGN), [1]);
	assert.ok(!await p.write());
});

test("an undo that brings back a channel leaves the system only the radio has", async () => {
	const r = new Radio(full()), p = await openPage(r), was = r.model.systems[0].name;
	p.open(plain());
	await p.write();
	p.edit((m) => model.remove(m, "channels", [m.channels[0]]));
	await p.write();
	p.undo();
	await p.write();
	assert.deepEqual([r.model.channels.length, r.model.systems.map((s) => s.name)], [3, [was]]);
	// nor does a P25 channel without a system
	p.edit((m) => modes.setKind(m, m.channels[2], P25));
	await p.write();
	assert.deepEqual([r.model.channels[2].kind, r.model.systems.map((s) => s.name)], [P25, [was]]);
});

test("a system added after such a write gets nothing of the radio's old one, and an undo takes it off again", async () => {
	const kinds = {
		"a Tier III secret": [1, (s) => { s.needsKey = true; s.secret = { key: "AB".repeat(16), psn: 0x123456 }; }, () => {}],
		"P25 control channels": [3, (s) => { for (let i = 0; i < 4; i++) s.entries.push(site(440000000 + i * 12500)); }, (s) => s.entries.push(site(450000000))],
		"AES keys": [5, (s) => (s.trafficKeys = [{ id: 1, key: "11".repeat(32) }, { id: 2, key: "22".repeat(32) }]), (s) => (s.trafficKeys = [{ id: 9, key: "99".repeat(32) }])],
	};
	for (const [what, [type, old, fresh]] of Object.entries(kinds)) {
		const put = (m, name, fill) => { const s = modes.newSystem(m, type, name); s.tx = false; m.systems.push(s); fill(s); };
		const r = new Radio(codeplug((m) => { put(m, "Old", old); m.general.arsServer = 100; })), p = await openPage(r);
		p.open(plain());
		await p.write();
		assert.equal(r.model.systems[0].name, "Old");
		p.edit((m) => put(m, "New", fresh));
		await p.write();
		const alone = decode(encode(p.model)).systems, there = r.model;
		assert.deepEqual(there.systems.map((s) => [s.name, s.secret, s.entries.length, s.trafficKeys?.map((k) => k.id)]),
			alone.map((s) => [s.name, s.secret, s.entries.length, s.trafficKeys?.map((k) => k.id)]), what);
		assert.equal(there.general.arsServer, 100, "a setting of another kind stays");
		p.undo();
		await p.write();
		assert.equal(r.model.systems.length, 0, what);
	}
});
const site = (rxHz) => ({ cls: 0, group: 0xFF, control: true, rxHz, txHz: 0, iden: 0, chanNo: 0, flags: 1 });

test("with the radio's own IDs kept, an edit of a name or ID and its undo are sent to that radio, not to the next", async () => {
	const named = (name, id, unit) => codeplug((m) => { Object.assign(m.general, { radioName: name, dmrId: id, bootLine1: name }); unitId(m, unit); });
	const own = (r) => [r.model.general.radioName, r.model.general.dmrId, r.model.general.bootLine1, r.model.modeSettings[P25].unitId];
	const one = new Radio(named("ONE", 9990001, 111)), two = new Radio(named("TWO", 9990002, 333), 0x22), p = await openPage(one);
	const keep = { keep: true }, first = own(one), others = own(two);
	await p.read();
	p.edit((m) => { Object.assign(m.general, { radioName: "NEW", dmrId: 9990009, bootLine1: "NEW" }); unitId(m, 222); });
	await p.write(keep);
	const edited = own(one);
	assert.deepEqual(edited, ["NEW", 9990009, "NEW", 222]);
	p.undo();
	assert.ok(await p.write(keep));
	assert.deepEqual(own(one), first);
	p.redo();
	assert.ok(await p.write(keep));
	assert.deepEqual(own(one), edited);
	p.undo();
	p.edit((m) => (m.channels[0].name = "Mine"));
	p.swap(two);
	await p.write(keep);
	assert.equal(two.model.channels[0].name, "Mine");
	assert.deepEqual(own(two), others);
	// what that radio kept stays its own at the next write too
	p.edit((m) => (m.channels[0].name = "More"));
	await p.write(keep);
	assert.deepEqual(own(two), others);
	// read: edits count from the read, also one to what the last write sent
	await p.read();
	p.edit((m) => (m.general.radioName = "ONE"));
	await p.write(keep);
	assert.equal(own(two)[0], "ONE");
});

test("with the radio's own IDs kept, an undo or redo never puts one radio's name or ID on another", async () => {
	const named = (name, id, unit) => codeplug((m) => { Object.assign(m.general, { radioName: name, dmrId: id, bootLine1: name }); unitId(m, unit); }, [name, "Two"]);
	const own = (r) => [r.model.general.radioName, r.model.general.dmrId, r.model.general.bootLine1, r.model.modeSettings[P25].unitId];
	const keep = { keep: true };
	for (const start of ["read", "open"]) {
		const a = new Radio(named("AAA", 9990001, 111)), b = new Radio(named("BBB", 9990002, 333), 0x22), p = await openPage(a), others = own(b);
		if (start === "read") await p.read();
		else p.open(named("FILE", 9990005, 555));
		p.edit((m) => { Object.assign(m.general, { radioName: "NEW", dmrId: 9990009, bootLine1: "NEW" }); unitId(m, 222); });
		await p.write(keep);
		assert.equal(own(a)[0], "NEW");
		p.swap(b);
		for (const step of [() => {}, p.undo, p.redo, p.undo]) {
			step();
			await p.write(keep);
			assert.deepEqual(own(b), others, start);
			assert.equal(b.model.channels[0].name, p.model.channels[0].name, "the codeplug went to the other radio");
		}
	}
	// a file that pads its name with NUL: the bytes the editor writes differ, the name doesn't
	const file = named("FILE", 9990005, 555), at = transport.IDENTITY.find(([x, y]) => bytes(file).subarray(x, y).includes(0x46))[0];
	for (let i = 4; i < 8; i++) bytes(file)[at + i] = 0;
	const r = new Radio(named("AAA", 9990001, 111)), p = await openPage(r), was = own(r);
	p.open(file);
	p.edit((m) => (m.channels[0].name = "Mine"));
	await p.write(keep);
	p.undo();
	await p.write(keep);
	assert.deepEqual(own(r), was);
});

test("a codeplug without settings, written and undone, doesn't clear the settings of the next radio or after a reconnect", async () => {
	for (const how of ["swap", "no chip UID", "reconnect", "saved file"]) {
		const r = new Radio(full()), next = how === "swap" ? new Radio(full(), 0x22) : r, was = JSON.stringify(next.entries), p = await openPage(r);
		p.open(plain());
		p.edit((m) => (m.channels[0].name = "Mine"));
		await p.write();
		p.undo();
		if (how === "swap") p.swap(next);
		if (how === "no chip UID") {
			r.fake.uid = null;
			assert.equal(await p.S.conn.transport.who(RADIOS), null);
		}
		if (how === "reconnect") Object.assign(p.S, { areaSource: null, conn: { ...p.S.conn, image: null, uid: null, dbKnown: false } });
		if (how === "saved file") p.open(encode(p.model));
		await p.write();
		assert.equal(next.model.channels[0].name, "File 1");
		assert.equal(JSON.stringify(next.entries), was, how);
	}
});

// a radio or codeplug with this name, DMR ID, boot line and P25 unit ID, and its own channel name
const identity = (id, first = "One") => codeplug((m) => {
	Object.assign(m.general, { radioName: id[0], dmrId: id[1], bootLine1: id[2] });
	unitId(m, id[3]);
}, [first, "Two"]);
const identityOf = (r) => [r.model.general.radioName, r.model.general.dmrId, r.model.general.bootLine1, r.model.modeSettings[P25].unitId];
const setIdentity = (p, id) => p.edit((m) => { Object.assign(m.general, { radioName: id[0], dmrId: id[1], bootLine1: id[2] }); unitId(m, id[3]); });
const BLANK = ["", 0, "", 0], keep = { keep: true };

test("with the radio's own IDs kept, a radio without a name or ID never gets one from an undo or redo", async () => {
	const own = ["AAA", 9990001, "Boot A", 11];
	for (const [first, then] of [[own, BLANK], [BLANK, own]]) {
		const a = new Radio(identity(first, "A one")), b = new Radio(identity(BLANK, "B one"), 0x22), p = await openPage(a);
		await p.read();
		setIdentity(p, then);
		await p.write(keep);
		assert.deepEqual(identityOf(a), then);
		p.undo();
		await p.write(keep);
		assert.deepEqual(identityOf(a), first);
		p.redo();
		p.swap(b);
		for (const step of [() => {}, p.undo, p.redo]) {
			step();
			await p.write(keep);
			assert.equal(b.model.channels[0].name, "A one");
			assert.deepEqual(identityOf(b), BLANK);
		}
	}
	// a file's own, cleared before the write
	const r = new Radio(identity(BLANK)), p = await openPage(r);
	p.open(identity(["FILE", 9990005, "Boot F", 55], "File one"));
	setIdentity(p, BLANK);
	await p.write(keep);
	p.undo();
	await p.write(keep);
	assert.deepEqual([r.model.channels[0].name, ...identityOf(r)], ["File one", ...BLANK]);
});

test("with the radio's own IDs kept, an edit of a file's name or ID undone gives the radio its own back", async () => {
	const own = ["AAA", 9990001, "Boot A", 11], file = ["FILE", 9990005, "Boot F", 55], one = ["NEW", 9990009, "Boot N", 22], two = ["TWO", 9990008, "Boot T", 33];
	const r = new Radio(identity(own)), p = await openPage(r);
	p.open(identity(file));
	for (const id of [one, two]) {
		setIdentity(p, id);
		await p.write(keep);
		assert.deepEqual(identityOf(r), id);
	}
	for (const [step, want] of [[p.undo, one], [p.undo, own], [p.redo, one], [p.redo, two]]) {
		step();
		assert.ok(await p.write(keep));
		assert.deepEqual(identityOf(r), want);
	}
	// written with the box off, the file's are the radio's from then on
	p.undo();
	p.undo();
	await p.write();
	assert.deepEqual(identityOf(r), file);
	p.edit((m) => (m.channels[0].name = "Mine"));
	await p.write(keep);
	assert.deepEqual(identityOf(r), file);
});

test("with the radio's own IDs kept, a name or ID the file stores another way is still the one this radio got", async () => {
	const own = ["AAA", 9990001, "Boot A", 11], file = ["FILE", 0, "Boot F", 11], img = identity(file);
	for (const [a, b] of transport.IDENTITY) for (let i = a; i < b; i++) if (bytes(img)[i] === 0xFF) bytes(img)[i] = 0;
	const r = new Radio(identity(own)), p = await openPage(r);
	p.open(img);
	p.edit((m) => (m.channels[0].name = "Mine"));
	await p.write(keep);
	assert.deepEqual(identityOf(r), own);
	await p.write();
	assert.deepEqual(identityOf(r), file);
	p.undo();
	await p.write(keep);
	assert.deepEqual([r.model.channels[0].name, ...identityOf(r)], ["One", ...file]);
});

test("with the radio's own IDs kept, a radio read after another one was written keeps its own", async () => {
	const file = ["FILE", 9990005, "Boot F", 55], other = ["BBB", 9990002, "Boot B", 33];
	const a = new Radio(identity(["AAA", 9990001, "Boot A", 11], "A one")), b = new Radio(identity(other, "B one"), 0x22), p = await openPage(a);
	p.open(identity(file));
	await p.write(keep);
	p.swap(b);
	await p.read();
	p.edit((m) => (m.general.bootLine1 = "Mine"));
	await p.write(keep);
	assert.deepEqual(identityOf(b), ["BBB", 9990002, "Mine", 33]);
	p.undo();
	await p.write(keep);
	assert.deepEqual(identityOf(b), other);
});

test("a tag the radio kept from an older codeplug doesn't come back with its channel's name", async () => {
	for (const how of ["renamed", "named so from the start", "undone"]) {
		const r = new Radio(full()), p = await openPage(r), start = how === "named so from the start" ? "One" : "File 1";
		p.open(codeplug(() => {}, [start, "File 2", "File 3"]));
		if (how === "undone") p.edit((m) => (m.channels[0].name = "File 0"));
		await p.write();
		if (how === "undone") p.undo();
		p.edit((m) => { m.channels[0].name = "One"; m.channels[2].name = "Mine"; });
		await p.write();
		assert.deepEqual(r.model.channels.map((c) => [c.name, c.kind || 0]), [["One", 0], ["File 2", 0], ["Mine", 0]], how);
		assert.equal(r.key(0x0400), null, how);
		assert.deepEqual(r.key(FOREIGN), [1], how);
	}
});

test("a compact database for a radio that reads only the older format: an undo that sends none leaves the codeplug's whole", async () => {
	const img = codeplug(), names = Array.from({ length: 40 }, (_, i) => ({ id: 9900000 + i, text: `Name ${i}` }));
	iddb.write(img, names, { format: "C" });
	const r = new Radio(codeplug()), p = await openPage(r), format = () => p.model.iddb?.format;
	const converted = () => p.S.nodes.some((n) => n.textContent?.includes("editor.write_iddb_older"));
	p.open(img);
	p.edit((m) => (m.channels[0].name = "Mine"));
	await p.write();
	const sent = db(r);
	assert.ok(converted(), "the dialog says it goes in the older format");
	assert.deepEqual([iddb.readHeader(r.image.bytes).format, sent.split(",").length, format()], ["N", 40, "N"]);
	for (const [step, name] of [[p.undo, "One"], [() => p.edit((m) => (m.channels[0].name = "More")), "More"]]) {
		step();
		assert.equal(format(), "C");
		r.fake.writes.length = 0;
		assert.ok(await p.write());
		assert.ok(r.fake.writes.every(([a]) => a < 0x50000 || a >= 0x9B000), "no database bytes");
		assert.ok(!converted(), "nor does the dialog name one");
		assert.deepEqual([r.model.channels[0].name, db(r), format()], [name, sent, "C"]);
	}
	assert.ok(!await p.write());
});

test("an undo back to a database the editor can't read sends none of it", async () => {
	const img = codeplug(), names = Array.from({ length: 30 }, (_, i) => ({ id: 9900000 + i, text: `Old name ${i}` }));
	iddb.write(img, names, { format: "C" });
	img.bytes[iddb.AREA1 + 4] = 2;	// a later version
	assert.ok(iddb.unreadable(img.bytes));
	const r = new Radio(img), p = await openPage(r);
	await p.read();
	p.edit(newDb(["New 1"]));
	p.markDb();
	await p.write();
	assert.equal(db(r), "New 1");
	p.undo();
	p.edit((m) => (m.channels[0].name = "Mine"));
	r.fake.writes.length = 0;
	assert.ok(await p.write());
	assert.ok(r.fake.writes.every(([a]) => a < 0x50000 || a >= 0x9B000), "no database bytes");
	assert.deepEqual([db(r), r.model.channels[0].name], ["New 1", "Mine"]);
	p.redo();
	assert.ok(!await p.write());
});

test("the database areas of an image as the radio has them: both, and nothing of the image's own", () => {
	const fill = (n, size) => { const img = CodeplugImage.blank(); img.ensure(size); img.bytes.fill(n); return img; };
	const areas = [[iddb.AREA1, iddb.AREA1 + iddb.AREA1_SIZE], [iddb.AREA2, Infinity]], inside = (a) => areas.some(([x, y]) => a >= x && a < y);
	for (const [mine, radio] of [[0x140000, 0x150000], [0x150000, 0x140000]]) {
		const out = transport.radioDb(fill(1, mine), fill(2, radio)).bytes;
		for (let a = 0; a < 0x150000; a += 0x800) assert.equal(out[a], !inside(a) ? 1 : a < radio ? 2 : 0xFF, a.toString(16));
	}
});

test("after a write that sent no database, the page's copy of the radio still has the radio's", async () => {
	const r = new Radio(withDb(["Old 1", "Old 2"])), p = await openPage(r);
	await p.read();
	p.open(plain());
	await p.write();
	assert.equal(db(r), "Old 1,Old 2");
	assert.deepEqual(iddb.read(p.S.conn.image.bytes).map((x) => x.text), ["Old 1", "Old 2"]);
	p.edit(newDb(["New 1"]));
	p.markDb();
	await p.write();
	assert.equal(db(r), "New 1");
});

test("a database gone from the radio before it was read late is not erased again", async () => {
	const r = new Radio(withDb(["Old 1", "Old 2"])), p = await openPage(r);
	await p.read({ skip: true });
	r.fake.spi.fill(0xFF, IDDB_HEADER[0], IDDB_HEADER[1]);
	await p.readDb();
	assert.ok(!await p.write());
});

test("a file with a nearly full settings area goes to a radio whose own is nearly full", async () => {
	const big = (make) => codeplug((m) => {
		for (let i = 0; i < 9; i++) {
			const s = modes.newSystem(m, 5, `Keys ${i}`);
			s.trafficKeys = Array.from({ length: 9 }, (_, k) => ({ id: k + 1, key: "11".repeat(32) }));
			m.systems.push(s);
		}
		make(m);
	});
	const radio = big(() => {}), sector = kv.decodeArea(bytes(radio)).entries;
	const rest = kv.KV_SIZE - kv.KV_HDR - sector.reduce((n, e) => n + 4 + e.value.length, 0) - 4;
	kv.putArea(bytes(radio), kv.setValue(sector, FOREIGN, new Uint8Array(rest)));
	const r = new Radio(radio), p = await openPage(r);
	p.open(big((m) => { m.general.arsServer = 5; unitId(m, 222); }));
	await p.write();
	assert.deepEqual([r.model.general.arsServer, r.model.modeSettings[P25].unitId, r.model.systems.length], [5, 222, 9]);
});

test("an undo in a nearly full settings area is sent when the result fits", async () => {
	const img = codeplug((m) => {
		for (const k of ["sigBegin", "sigEnd"]) m.general[k] = { dmr: 1, fm: 1, hz: Array(kv.SIG_STEPS).fill(1000), ms: Array(kv.SIG_STEPS).fill(100) };
	});
	const entries = kv.decodeArea(bytes(img)).entries, used = entries.reduce((n, e) => n + 4 + e.value.length, 0);
	kv.putArea(bytes(img), kv.setValue(entries, FOREIGN, new Uint8Array(kv.KV_SIZE - kv.KV_HDR - used - 4 - 10)));
	const r = new Radio(img), p = await openPage(r), was = r.entries.map((e) => e.key).sort();
	await p.read();
	p.edit((m) => { m.general.sigBegin = m.general.sigEnd = null; system(m, "County"); });
	await p.write();
	assert.deepEqual([r.model.general.sigEnd, r.model.systems.length], [null, 1]);
	p.undo();
	assert.ok(await p.write());
	assert.deepEqual([r.model.systems.length, r.entries.map((e) => e.key).sort()], [0, was]);
});

test("the codeplug saved after a write and an undo is the one from before", async () => {
	const r = new Radio(full()), p = await openPage(r);
	await p.read();
	const was = encode(p.model).bytes.join();
	p.edit((m) => { m.systems.length = 0; for (const c of m.channels) c.kind = 0; m.general.arsServer = 7; });
	p.edit((m) => system(m, "Other"));
	await p.write();
	p.undo();
	p.undo();
	assert.equal(encode(p.model).bytes.join(), was);
	await p.write();
	assert.equal(JSON.stringify(r.model.systems.map((s) => [s.name, s.entries])), JSON.stringify(p.model.systems.map((s) => [s.name, s.entries])));
	assert.deepEqual(r.key(FOREIGN), [1]);
});

test("the first settings of a radio that had none, undone, go again with its own IDs kept too", async () => {
	for (const keep of [false, true]) {
		const r = new Radio(plain()), p = await openPage(r);
		await p.read();
		p.edit((m) => { unitId(m, 222); m.general.arsServer = 5; });
		await p.write({ keep });
		assert.deepEqual([r.model.modeSettings[P25].unitId, r.model.general.arsServer], [222, 5]);
		p.undo();
		await p.write({ keep });
		assert.deepEqual([r.model.modeSettings[P25].unitId, r.model.general.arsServer], [0, null]);
	}
});

test("a file with a settings area of a newer version, undone after a write, leaves the radio's settings", async () => {
	const file = full(), r = new Radio(full()), p = await openPage(r), was = r.entries;
	bytes(file)[kv.KV_ADDR + 4] = kv.KV_VERSION + 1;
	p.open(file);
	p.edit((m) => (m.channels[2].name = "File"));
	await p.write();
	p.undo();
	await p.write();
	assert.equal(r.model.channels[2].name, "Three");
	assert.deepEqual(r.entries, was);
});

test("a radio's settings area of a newer version stays, and the page says so after a write and an undo", async () => {
	const img = full();
	img.bytes[kv.KV_ADDR + 4] = 9;
	const r = new Radio(img), p = await openPage(r), area = () => r.fake.spi.slice(kv.KV_ADDR, kv.KV_ADDR + kv.KV_SIZE).join();
	const was = area(), warned = () => model.validate(p.model, {}).some((x) => x.code === "settings_area_newer");
	p.open(full());
	p.edit((m) => (m.channels[2].name = "File"));
	await p.write();
	assert.ok(warned());
	p.undo();
	await p.write();
	assert.ok(warned());
	assert.equal(area(), was);
});

// The DMR ID database: what the radio holds, by its first name and count
const withDb = (names) => {
	const img = codeplug();
	if (names) iddb.write(img, names.map((text, i) => ({ id: 9900000 + i, text })), { format: "N", textLen: 16 });
	return img;
};
const db = (r) => { const b = r.image.bytes; return iddb.readHeader(b) ? iddb.read(b).map((x) => x.text).join() : null; };
const newDb = (names) => (m) => {
	m.base = m.base.clone();
	if (names) iddb.write(m.base, names.map((text, i) => ({ id: 9900000 + i, text })), { format: "N", textLen: 16 });
	else iddb.erase(m.base);
	m.iddb = iddb.readHeader(m.base.bytes);
};

test("an ID database changed, added or removed: undo and redo after a write are sent, a rename alone sends none", async () => {
	for (const [was, now] of [[["Old 1", "Old 2"], ["New 1"]], [null, ["New 1"]], [["Old 1", "Old 2"], null], [["Old 1", "Old 2"], ["Old 1", "New 2"]]]) {
		const r = new Radio(withDb(was)), p = await openPage(r), text = (x) => x?.join() ?? null;
		await p.read();
		p.edit(newDb(now));
		p.markDb();
		await p.write();
		assert.equal(db(r), text(now));
		for (let round = 0; round < 2; round++) {
			p.undo();
			assert.ok(await p.write());
			assert.equal(db(r), text(was), "undone");
			assert.ok(!await p.write());
			p.redo();
			await p.write();
			assert.equal(db(r), text(now), "redone");
		}
		p.edit((m) => (m.channels[0].name = "Mine"));
		r.fake.writes.length = 0;
		await p.write();
		p.undo();
		await p.write();
		assert.ok(r.fake.writes.every(([a]) => a < 0x50000 || a >= 0x9B000), "no database bytes");
	}
});

test("a database whose read was skipped is never erased by an undo, also when it is read later", async () => {
	const r = new Radio(withDb(["Old 1", "Old 2"])), p = await openPage(r), all = "Old 1,Old 2";
	await p.read({ skip: true });
	p.edit((m) => (m.channels[0].name = "Mine"));
	await p.write();
	p.undo();
	await p.write();
	assert.equal(db(r), all);
	p.redo();
	await p.write();
	await p.readDb();
	assert.equal(p.model.iddb.count, 2);
	p.undo();
	assert.equal(p.model.iddb.count, 2);
	await p.write();
	assert.equal(db(r), all);
	assert.equal(r.model.channels[0].name, "One");
});

test("a database edit undone before the write sends none, to this radio or the next", async () => {
	const none = new Radio(withDb(null)), one = new Radio(withDb(["Old 1", "Old 2"]), 0x22);
	for (const [first, next] of [[none, one], [one, none], [one, one]]) {
		const p = await openPage(first), held = db(next);
		await p.read();
		p.edit(newDb(["New 1"]));
		p.markDb();
		p.undo();
		p.edit((m) => (m.channels[0].name = "Mine"));
		p.swap(next);
		next.fake.writes.length = 0;
		await p.write();
		assert.equal(db(next), first === one ? "Old 1,Old 2" : held);
		if (first === next) assert.ok(next.fake.writes.every(([a]) => a < 0x50000 || a >= 0x9B000), "no database bytes");
	}
});

test("a skipped database the user removed stays removed when an earlier edit is undone", async () => {
	const r = new Radio(withDb(["Old 1", "Old 2"])), p = await openPage(r);
	await p.read({ skip: true });
	p.edit((m) => (m.channels[0].name = "Mine"));
	p.markDb();	// Remove has no undo step here: the model has none already
	p.undo();
	await p.write();
	assert.equal(db(r), null);
});

test("a database built over a skipped or unknown one, then undone, leaves the radio's", async () => {
	for (const start of [(p) => p.read({ skip: true }), (p) => p.open(codeplug())]) {
		// undone before the write: the radio's own stays
		let r = new Radio(withDb(["Old 1", "Old 2"])), p = await openPage(r);
		await start(p);
		p.edit(newDb(["New 1"]));
		p.markDb();
		p.undo();
		p.edit((m) => (m.channels[0].name = "Mine"));
		await p.write();
		assert.equal(r.model.channels[0].name, "Mine");
		assert.equal(db(r), "Old 1,Old 2");
		// undone after it: the one written stays, and a redo and an erase chosen by the user are sent
		r = new Radio(withDb(["Old 1", "Old 2"]));
		p = await openPage(r);
		await start(p);
		p.edit(newDb(["New 1"]));
		p.markDb();
		await p.write();
		p.undo();
		await p.write();
		assert.equal(db(r), "New 1");
		p.redo();
		await p.write();
		assert.equal(db(r), "New 1");
		p.edit(newDb(null));
		p.markDb();
		await p.write();
		assert.equal(db(r), null);
		// back at the start with another edit: the page's copy of the radio still has none
		for (let i = 0; i < 2; i++) p.undo();
		p.edit((m) => (m.channels[0].name = "Mine"));
		await p.write();
		assert.deepEqual([db(r), iddb.readHeader(p.S.conn.image.bytes)], [null, null]);
	}
});

test("after another radio was put on the cable, it gets the codeplug's settings as undone", async () => {
	const a = new Radio(full()), b = new Radio(codeplug((m) => (m.general.arsServer = 900)), 0x22), p = await openPage(a);
	await p.read();
	p.edit((m) => (m.general.arsServer = 200));
	await p.write();
	p.undo();
	p.swap(b);
	await p.write();
	assert.equal(b.model.general.arsServer, 100);
	assert.equal(b.model.systems.length, 1);
	assert.equal(a.model.general.arsServer, 200);
	p.redo();
	await p.write();
	assert.equal(b.model.general.arsServer, 200);
});

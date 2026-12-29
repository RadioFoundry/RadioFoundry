// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01 page's installer (static/js/bt01flash.js): the firmware set's checks (the mic's model, the application
// area from 0x08004000, never the startup program below it) and a whole install against the simulated update mode
// (fakeanytone.js), including a device that isn't the mic, which gets nothing written. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";

import { MIC, micSet, install, usbUpdate, micLog } from "../static/js/bt01flash.js";
import { frame, parseFrames } from "../static/js/flasher/link.js";
import { concat, crc32 } from "../static/js/flasher/bytes.js";
import { AnytoneError } from "../static/js/flasher/anytone.js";
import { FakeAnytone } from "../static/js/flasher/fakeanytone.js";

// A set as AnyTone's updater reads it: the .CDI's one entry (address, length, offset at 256), the .spi's two model
// fields (at 14 and 26), the image in the .CDD
function set({ model = MIC.model, addr = MIC.base, image = Uint8Array.from({ length: 100 }, (_, i) => i) } = {}) {
	const cdi = new Uint8Array(278);
	const dv = new DataView(cdi.buffer);
	dv.setUint32(256, addr, true);
	dv.setUint32(260, image.length, true);
	dv.setUint32(264, 0, true);
	const spi = new Uint8Array(51).fill(0x20);
	const name = new TextEncoder().encode(model);
	spi.set(name, 14);
	spi.set(name, 26);
	return { cdd: image, cdi, spi };
}

test("bt01: a set for the mic is taken; another model's, or one that would write the startup program, is refused", () => {
	const s = micSet(set());
	assert.equal(s.addr, MIC.base);
	assert.equal(s.image.length, 100);
	assert.throws(() => micSet(set({ model: "D578UV" })), AnytoneError);
	assert.throws(() => micSet(set({ addr: 0x08000000 })), AnytoneError);
	assert.throws(() => micSet(set({ image: new Uint8Array(MIC.end - MIC.base + 32) })), AnytoneError);
});

test("bt01: an install writes the image from 0x08004000 on a mic in update mode", async () => {
	const fake = new FakeAnytone({ model: MIC.model, nakEvery: 5 });
	const s = micSet(set());
	const steps = [];
	const id = await install(fake.stream, s, { onFrame: (i, n) => steps.push([i, n]) });
	assert.equal(id.model, MIC.model);
	assert.equal(id.frames, 4);
	assert.deepEqual(steps.at(-1), [4, 4]);
	assert.equal(Math.min(...fake.mem.keys()), MIC.base);
	assert.deepEqual([...fake.image().subarray(0, 100)], [...s.image]);
});

test("bt01: a device that isn't the mic gets nothing written", async () => {
	const fake = new FakeAnytone({ model: "D578UV" });
	await assert.rejects(install(fake.stream, micSet(set())), AnytoneError);
	assert.equal(fake.mem.size, 0);
});

// A running mic on its debug link (the mic firmware's dlink.c/selfupd.c): VERSION, INFO_CHIP and the update command
function runningMic({ board = "BT01", token = 0x12345678 } = {}) {
	const mic = { staged: new Uint8Array(0), size: 0, crc: 0, installed: false, steps: [] };
	const reply = (cmd, seq, body) => { s.buf = concat(s.buf, frame(cmd | 0x80, seq, Uint8Array.of(0, ...body))); };
	const s = {
		buf: new Uint8Array(0),
		clear() { this.buf = new Uint8Array(0); },
		take(n) { this.buf = this.buf.slice(n); },
		async write(b) {
			for (const f of parseFrames(b)) {
				const p = f.payload, dv = new DataView(p.buffer, p.byteOffset, p.byteLength);
				if (f.cmd === 0x02) reply(f.cmd, f.seq, new TextEncoder().encode(`board=${board}\nbuild=BT01 mic test firmware Alpha 63\n`));
				else if (f.cmd === 0x09) reply(f.cmd, f.seq, new TextEncoder().encode("state=run\nmic.audio=0\n"));
				else if (f.cmd === 0x08) {
					// LOG: from the oldest line with 01, then the next part; two parts, the first with a dropped line
					if (p[0] === 1) mic.logAt = 0;
					const parts = ["[   1.000] radio: speaker on (volume 5)\r\n", "[   9.000] link: lost the radio (speaker was on: cut off)\r\n"];
					const i = mic.logAt ?? 0;
					mic.logAt = i + 1;
					const text = new TextEncoder().encode(parts[i] || "");
					reply(f.cmd, f.seq, [i === 0 ? 1 : 0, 0, 0, 0, i + 1 < parts.length ? 1 : 0, ...text]);
				}
				else if (f.cmd === 0x0B) { const r = new Uint8Array(29); new DataView(r.buffer).setUint32(6, token, true); reply(f.cmd, f.seq, r); }
				else if (f.cmd === 0x42) {
					mic.steps.push(p[0]);
					let res = 0;
					if (p[0] === 0) { mic.size = dv.getUint32(1, true); mic.crc = dv.getUint32(5, true); mic.staged = new Uint8Array(0); }
					else if (p[0] === 1) { if (dv.getUint32(1, true) !== mic.staged.length) res = 3; else mic.staged = concat(mic.staged, p.slice(5)); }
					else if (p[0] === 2) res = mic.staged.length !== mic.size ? 3 : crc32(mic.staged) !== mic.crc ? 4 : 0;
					else if (p[0] === 3) { if (dv.getUint32(1, true) !== token) { s.buf = concat(s.buf, frame(0xC2, f.seq, Uint8Array.of(7))); continue; } mic.installed = true; }
					reply(f.cmd, f.seq, [res, 0, 0, 0, 0]);
				}
			}
		},
	};
	return { mic, stream: s };
}

test("bt01: a running mic takes the update over USB: staged, CRC-checked, installed with its chip token", async () => {
	const { mic, stream } = runningMic();
	const s = micSet(set({ image: Uint8Array.from({ length: 130 }, (_, i) => i * 7) }));
	const seen = [];
	const build = await usbUpdate(stream, s, { onBytes: (d, n) => seen.push([d, n]) });
	assert.match(build, /Alpha 63/);
	assert.ok(mic.installed);
	assert.deepEqual([...mic.staged.subarray(0, 130)], [...s.image]);
	assert.equal(mic.staged.length, 132);	// whole words, 0xFF after the image
	assert.deepEqual(seen.at(-1), [132, 132]);
	assert.deepEqual([mic.steps[0], mic.steps.at(-2), mic.steps.at(-1)], [0, 2, 3]);
});

test("bt01: a running device that isn't the mic gets nothing", async () => {
	const { mic, stream } = runningMic({ board: "D578UV" });
	await assert.rejects(usbUpdate(stream, micSet(set())), AnytoneError);
	assert.equal(mic.steps.length, 0);
});

test("bt01: the mic's log is read whole from its oldest line, with its state", async () => {
	const { mic, stream } = runningMic();
	const text = await micLog(stream);
	assert.match(text, /build: BT01 mic test firmware Alpha 63/);
	assert.match(text, /state=run/);
	assert.match(text, /older lines dropped/);
	assert.match(text, /speaker on \(volume 5\)\n.*lost the radio/s);
	assert.doesNotMatch(text, /\r/);
	assert.equal(mic.steps.length, 0);	// nothing written
	const again = await micLog(stream);	// read again: from the start again
	assert.match(again, /speaker on/);
});

test("bt01: a device that isn't the mic gives no log", async () => {
	const { stream } = runningMic({ board: "D578UV" });
	await assert.rejects(micLog(stream), AnytoneError);
});

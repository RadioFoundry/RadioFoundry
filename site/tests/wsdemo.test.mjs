// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The standalone /ws demo (tools/ws_rig_control.html) carries a copy of the radio page's screen and audio decoders
// (core/net/webctl_assets/index.html). The copy must match, and both must draw the same pixels and play the same
// samples; make ws-demo updates the copy. Also: the hello's keymap becomes the demo's key buttons. Run with
// site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import vm from "node:vm";

const root = fileURLToPath(new URL("../..", import.meta.url));
const radio = readFileSync(root + "core/net/webctl_assets/index.html", "utf8");
const demo = readFileSync(root + "tools/ws_rig_control.html", "utf8");

// A top-level definition's source: the line that starts with head, to the closing brace at the start of a line (a
// const: to the line ending in ;, as tools/sync_ws_demo.py copies it)
function def(src, head) {
	const i = src.indexOf("\n" + head);
	assert.ok(i >= 0, "no " + head);
	const end = head.startsWith("const ") ? src.indexOf(";\n", i + 1) + 1 : src.indexOf("\n}\n", i) + 2;
	return src.slice(i + 1, end + 1);
}

// The page state the decoders read: stubbed below, and each one the demo must declare itself (an undeclared scr would
// be the Screen toggle, by its element id)
const STATE = ["hi", "img", "raf", "cv", "scr", "au", "gn", "next"];

// The page's rgb, frame and play, run with the page state they read stubbed
function decoders(src) {
	return vm.runInNewContext(`
		let hi = null, img = null, raf = 0, cv = null, scr = null, au = null, gn = null, next = 0;
		const requestAnimationFrame = () => 1;
		${def(src, "const rgb =")}${def(src, "function frame(")}${def(src, "function play(")}
		({ rgb, frame, play, screen(h, i) { hi = h; img = i; }, audio(a) { au = a; gn = {}; next = 0; } })`);
}

// A frame: 'S', the palette, then each row as [y, bytes] (y with bit 15 set for a raw row)
function frameOf(pal, rows) {
	const b = [83, pal.length];
	for (const c of pal) b.push(c & 255, c >> 8);
	for (const [y, bytes] of rows) b.push(y & 255, y >> 8, ...bytes);
	return Uint8Array.from(b);
}

const RED = 0xf800, GREEN = 0x07e0, BLUE = 0x001f, WHITE = 0xffff;
const SAMPLES = [
	["1 bit raw", 8, 1, frameOf([0, WHITE], [[0x8000, [0b10110001]]])],
	["4 bit raw", 8, 4, frameOf([0, RED, GREEN, BLUE], [[0x8001, [0x01, 0x23, 0x32, 0x10]]])],
	["16 bit raw", 4, 16, frameOf([], [[0x8000, [0x00, 0xf8, 0xe0, 0x07, 0x1f, 0x00, 0xff, 0xff]]])],
	// 3 pixels, then 16 + 20 = 36, then 1: a row of 40
	["runs", 40, 4, frameOf([RED, GREEN, BLUE], [[2, [0x20, 0xf1, 20, 0x02]]])],
];

function draw(page, W, bpp, d) {
	const img = { data: new Uint8ClampedArray(W * 3 * 4) };
	page.screen({ screen: [W, 3, bpp, 0, 0] }, img);
	page.frame(d);
	return img.data;
}

test("the demo's decoders are the radio page's (make ws-demo updates them)", () => {
	execFileSync("python3", ["-I", root + "tools/sync_ws_demo.py", "--check"], { stdio: "inherit" });
});

test("the demo declares the page state its copy reads", () => {
	for (const n of STATE) assert.match(demo, new RegExp(`\\n(let|const) ${n}\\b`), n);
});

test("both pages draw the same pixels", () => {
	const a = decoders(radio), b = decoders(demo);
	for (const [name, W, bpp, d] of SAMPLES) assert.deepEqual(draw(b, W, bpp, d), draw(a, W, bpp, d), name);
});

test("the decoder draws what the frame says", () => {
	const page = decoders(radio), px = (data, W, x, y) => Array.from(data.slice((y * W + x) * 4, (y * W + x) * 4 + 4));
	let d = draw(page, 8, 1, SAMPLES[0][3]);
	assert.deepEqual([0, 1, 2, 7].map((x) => px(d, 8, x, 0)), [[255, 255, 255, 255], [0, 0, 0, 255], [255, 255, 255, 255], [255, 255, 255, 255]]);
	d = draw(page, 8, 4, SAMPLES[1][3]);
	assert.deepEqual([1, 2, 3].map((x) => px(d, 8, x, 1)), [[255, 0, 0, 255], [0, 255, 0, 255], [0, 0, 255, 255]]);
	d = draw(page, 40, 4, SAMPLES[3][3]);
	assert.deepEqual([0, 2, 3, 38, 39].map((x) => px(d, 40, x, 2)), [[255, 0, 0, 255], [255, 0, 0, 255], [0, 255, 0, 255], [0, 255, 0, 255], [0, 0, 255, 255]]);
});

test("both pages play the same samples at the same times", () => {
	const run = (page) => {
		const out = [];
		const au = {
			currentTime: 1,
			createBuffer: (ch, n, rate) => { const s = new Float32Array(n); return { duration: n / rate, getChannelData: () => s, s }; },
			createBufferSource: () => ({ connect() {}, start(t) { out.push([t, Array.from(this.buffer.s)]); } }),
		};
		page.audio(au);
		for (let f = 0; f < 3; f++) page.play(Int16Array.from({ length: 160 }, (_, i) => (i * 409 + f * 1000) % 65536 - 32768).buffer);
		return out;
	};
	const a = run(decoders(radio));
	assert.equal(a.length, 3);
	assert.deepEqual(run(decoders(demo)), a);
});

test("the demo's hello keymap becomes key buttons, PTT left out", () => {
	const made = [], sent = [];
	const captured = [];
	const el = () => ({ dataset: {}, children: [], append(c) { this.children.push(c); },
		replaceChildren() { this.children = []; }, setPointerCapture(id) { captured.push(id); } });
	const keys = el();
	const ctx = vm.createContext({
		$: (id) => (id === "keys" ? keys : null),
		send: (t) => sent.push(t),
		document: { createElement: () => { const e = el(); made.push(e); return e; } },
		hi: { keys: [0, 1, 5, 7], ptt: 5, control: 1 },
	});
	vm.runInContext(def(demo, "function keys(") + "keys();", ctx);
	assert.deepEqual(keys.children.map((b) => b.textContent), ["key 0", "key 1", "key 7"]);
	assert.ok(keys.children.every((b) => !b.disabled));
	keys.children[2].onpointerdown({ pointerId: 1 });
	keys.children[2].onpointerup({ pointerId: 1 });
	assert.deepEqual(sent, ["d7", "u7"]);
	// It captures the pointer that pressed it (a mouse is 1 in some browsers): any other id throws before the press goes
	assert.deepEqual(captured, [1]);
	// View only (the radio gives control to the computer it is plugged into): the buttons show but are off
	ctx.hi = { keys: [3], ptt: -1, control: 0 };
	vm.runInContext("keys();", ctx);
	assert.deepEqual(keys.children.map((b) => [b.textContent, b.disabled]), [["key 3", true]]);
});

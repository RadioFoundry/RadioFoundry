// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS records written to a radio (open-firmware-cps.md 7.3.8): the CPS's form, or our earlier one when the firmware
// reads only that. The whole page and the radio's own code (editorpage.mjs).

import assert from "node:assert/strict";
import { SimRadio, both, codeplug, openEditor } from "./editorpage.mjs";
import { CodeplugImage } from "../static/js/codeplug/image.js";
import { decode, encode } from "../static/js/codeplug/model.js";
import { APRS_BASE, APRS_SIZE } from "../static/js/codeplug/records.js";

// One configuration's bytes: 144.390 MHz, symbol > of the alternate table
const FORM = {
	cps: { pos: [0xD3, 0x82, 0x19, 0xB9, 0x08, 0xCD], sym: [1, 29], freq: [0x58, 0x52, 0xDC, 0x00] },
	earlier: { pos: [0x19, 0x82, 0xD3, 0xCD, 0x08, 0xB9], sym: [0x5C, 0x3E], freq: [0x00, 0x90, 0x43, 0x14] },
};
const rec = (form, { ssid = 9, freq = FORM[form].freq } = {}) => [
	...Buffer.from("Car\xFF\xFF\xFF\xFF\xFF", "latin1"), ssid, ...FORM[form].pos, ...Buffer.from("WIDE1\0\x01WIDE2\0\x02", "latin1"),
	...FORM[form].sym, ...Buffer.from("Mobile".padEnd(24, "\xFF"), "latin1"), ...freq, 0, 0, 0x62, 0x53, 0x41,
];
const image = (tag, ...records) => {
	const img = codeplug(tag);
	records.forEach((r, i) => img.bytes.set(r, APRS_BASE + i * APRS_SIZE));
	return img;
};
const at = (img, n) => [...img.bytes.subarray(APRS_BASE + (n - 1) * APRS_SIZE, APRS_BASE + n * APRS_SIZE)];
const HOLDS = /already holds this codeplug/;

// Nothing to send now, nor after a new read; and what a save holds
async function settledAt(p, radio, ...saved) {
	const n = radio.written.length;
	saved.forEach((r, i) => assert.deepEqual(at(encode(p.model), i + 1), r));
	assert.match(await p.write(), HOLDS);
	await p.read();
	assert.match(await p.write(), HOLDS);
	assert.equal(radio.written.length, n);
}

both("older firmware gets an edited APRS record in the earlier form, and keeps an unchanged one's bytes", async (fast) => {
	const radio = new SimRadio({ fast, aprsCps: false, image: image("Old", rec("cps"), rec("cps")) });
	const p = await openEditor(radio);
	await p.read();
	p.tab("APRS");
	p.set(p.model.aprs[1], "txHz", "432.5");
	await p.write();
	assert.deepEqual(at(await radio.image(), 1), rec("cps"));
	assert.deepEqual(at(await radio.image(), 2), rec("earlier", { freq: [0x00, 0x00, 0x25, 0x43] }));
	await settledAt(p, radio, rec("cps"), rec("cps", { freq: [0x50, 0xF1, 0x93, 0x02] }));
});

both("older firmware: an APRS record changed elsewhere keeps the CPS's form only with the frequency bytes it had there", async (fast) => {
	const BCD29 = [0x00, 0x00, 0x96, 0x02];
	const mobil = (r) => r.with(0x1F + 5, 0xFF);	// the comment "Mobile" cut to "Mobil"
	const gone = rec("cps").with(0, 0xFF);		// a deleted one's bytes
	// on the radio; written
	const cases = [
		[rec("cps"), mobil(rec("cps"))],
		[rec("cps", { freq: BCD29 }), mobil(rec("cps", { freq: BCD29 }))],		// put there by older firmware, which reads it
		[rec("cps", { freq: FORM.earlier.freq }), mobil(rec("earlier"))],		// the same: the editor writes it in binary
		[rec("earlier"), mobil(rec("earlier"))],
	];
	const radio = new SimRadio({ fast, aprsCps: false, image: image("Old", ...cases.map(([r]) => r), gone, rec("earlier", { freq: BCD29 })) });
	const p = await openEditor(radio);
	await p.read();
	p.tab("APRS");
	for (const a of p.model.aprs) p.set(a, "comment", "Mobil");
	await p.write();
	const img = await radio.image();
	cases.forEach(([, w], i) => assert.deepEqual(at(img, i + 1), w, `record ${i + 1}`));
	await settledAt(p, radio);
	// no record there before; one in the earlier form, where the same four bytes are 29.600 MHz and not 433.84832
	await p.open("file.bin", image("Old", ...cases.map(([, w]) => w), rec("cps"), rec("cps", { freq: BCD29 })));
	await p.write();
	assert.deepEqual(at(await radio.image(), 5), rec("earlier"));
	assert.deepEqual(at(await radio.image(), 6), rec("earlier", { freq: [0x32, 0x48, 0x38, 0x43] }));
});

both("older firmware gets an opened file's APRS record in the earlier form, the radio's own name kept or not", async (fast) => {
	for (const keep of [false, true]) {
		const radio = new SimRadio({ fast, aprsCps: false, image: codeplug("Old") });
		const p = await openEditor(radio);
		p.local.set("rfoundry-editor-keep-identity", keep ? "1" : "0");
		await p.open("file.bin", image("File", rec("cps")));
		await p.write();
		assert.deepEqual(at(await radio.image(), 1), rec("earlier"));
		assert.equal((await radio.model()).general.radioName, keep ? "OLD" : "FILE");
		await settledAt(p, radio, rec("cps"));
		radio.close();
	}
});

both("firmware that reads the CPS's form gets it", async (fast) => {
	const radio = new SimRadio({ fast, image: image("New", rec("earlier"), rec("earlier")) });
	const p = await openEditor(radio);
	await p.read();
	p.tab("APRS");
	p.set(p.model.aprs[1], "txHz", "432.5");
	await p.write();
	assert.deepEqual(at(await radio.image(), 1), rec("earlier"));
	assert.deepEqual(at(await radio.image(), 2), rec("cps", { freq: [0x50, 0xF1, 0x93, 0x02] }));
	await settledAt(p, radio, rec("earlier"));
	await p.open("file.bin", image("File", rec("cps")));
	await p.write();
	assert.deepEqual(at(await radio.image(), 1), rec("cps"));
});

both("the earlier form holds what the CPS's does: any symbol number, frequency, position and flag", async (fast) => {
	const odd = [];
	for (const [i, sym] of [[0, 0], [1, 93], [0, 94], [1, 0xFF]].entries()) {
		const r = rec("cps", { freq: [[0xFF, 0xE0, 0xF5, 0x05], [0, 0, 0, 0], [0x31, 0x23, 0x90, 0x02], [1, 0, 0, 0]][i] });
		r.splice(0x1D, 2, ...sym);
		r.splice(0x09, 6, 0xFF, 0xFF, 0x7F, 0x0F, 0x27, 0x80);
		r[0x3D] = 0x9F;
		odd.push(r);
	}
	const radio = new SimRadio({ fast, aprsCps: false, image: codeplug("Old") });
	const p = await openEditor(radio);
	const file = image("File", ...odd);
	await p.open("file.bin", file);
	await p.write();
	const img = await radio.image();
	assert.deepEqual(odd.map((r, i) => String.fromCharCode(at(img, i + 1)[0x1D])), ["/", "\\", "/", "\\"]);	// all in the earlier form
	assert.deepEqual(decode(img).aprs, decode(CodeplugImage.from(file.bytes)).aprs);
	await settledAt(p, radio, ...odd);
});

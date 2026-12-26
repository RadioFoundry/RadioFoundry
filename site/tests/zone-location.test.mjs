// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
import { test } from "node:test";
import assert from "node:assert/strict";
import { mkdtempSync, writeFileSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { spawnSync } from "node:child_process";
import { empty, encode, decode, newChannel } from "../static/js/codeplug/model.js";
import { CodeplugImage } from "../static/js/codeplug/image.js";
import { locationValue, ZONE_LOCATION_KEY } from "../static/js/codeplug/zone_location.js";
import { decodeArea, KV_ADDR, KV_SIZE, putArea, setValue } from "../static/js/codeplug/kv.js";
import { importQdmr, exportQdmr } from "../static/js/codeplug/qdmr.js";

const box = { south: 44, west: -90, north: 45, east: -89 };
function model() {
	const m = empty();
	const ch = newChannel({ name: "Test", rxHz: 146520000, txHz: 146520000, mode: "fm", rxOnly: true });
	m.channels.push(ch);
	m.zones.push({ name: "Central WI", channels: [ch], location: box },
		{ name: "Always", channels: [ch], location: { always: true } });
	return m;
}
test("zone areas round-trip and follow reordered zones without changing stock records", () => {
	const m = model(), image = encode(m), decoded = decode(image);
	assert.deepEqual(decoded.zones[0].location, box);
	assert.deepEqual(decoded.zones[1].location, { always: true });
	assert.deepEqual(encode(decoded).bytes, image.bytes);
	decoded.zones.reverse();
	const moved = decode(encode(decoded));
	assert.deepEqual(moved.zones[1].location, box);
	moved.zones[0].location = null;
	assert.equal(decode(encode(moved)).zones[0].location, undefined);
	const plain = model(); plain.zones.forEach((z) => delete z.location);
	const bytes = encode(plain).bytes;
	assert.deepEqual(bytes.slice(0, KV_ADDR), image.bytes.slice(0, KV_ADDR));
	assert.deepEqual(bytes.slice(KV_ADDR + KV_SIZE), image.bytes.slice(KV_ADDR + KV_SIZE));
});
test("invalid coordinates are refused; unknown record versions survive", () => {
	assert.throws(() => locationValue({ ...box, north: 91 }), RangeError);
	assert.throws(() => locationValue({ ...box, west: NaN }), RangeError);
	assert.throws(() => locationValue({ ...box, south: 46 }), RangeError);
	assert.equal(locationValue(box).length, 18);
	const image = encode(model()), raw = new Uint8Array([9, 4, 2]);
	putArea(image.bytes, setValue(decodeArea(image.bytes).entries, ZONE_LOCATION_KEY, raw));
	const m = decode(image);
	assert.equal(m.zones[0].location, undefined);
	assert.deepEqual(decode(encode(m)).zones[0].locationRaw, raw);
});
test("qdmr YAML carries the RadioFoundry zone extension", () => {
	const output = exportQdmr(model());
	const result = empty();
	importQdmr(result, output.text);
	assert.deepEqual(result.zones[0].location, box);
});
test("offline CPS command changes only the extension and rejects bad input without an output", () => {
	const dir = mkdtempSync(join(tmpdir(), "zone-location-"));
	try {
		const image = encode(model()), input = join(dir, "input.bin"), output = join(dir, "output.bin");
		writeFileSync(input, image.bytes);
		const command = ["tools/cps_client.py", "zone-location", input, output, "Central WI", "--box"];
		let result = spawnSync("python3", [...command, "44", "-94", "46", "-92"], { encoding: "utf8" });
		assert.equal(result.status, 0, result.stderr);
		const bytes = readFileSync(output);
		assert.deepEqual(decode(CodeplugImage.from(bytes)).zones[0].location, { south: 44, west: -94, north: 46, east: -92 });
		assert.deepEqual(bytes.subarray(0, KV_ADDR), Buffer.from(image.bytes.subarray(0, KV_ADDR)));
		assert.deepEqual(bytes.subarray(KV_ADDR + KV_SIZE), Buffer.from(image.bytes.subarray(KV_ADDR + KV_SIZE)));
		result = spawnSync("python3", [...command.slice(0, 4), "missing", "--always"], { encoding: "utf8" });
		assert.notEqual(result.status, 0);
		result = spawnSync("python3", [...command, "91", "0", "92", "1"], { encoding: "utf8" });
		assert.notEqual(result.status, 0);
	} finally { rmSync(dir, { recursive: true, force: true }); }
});

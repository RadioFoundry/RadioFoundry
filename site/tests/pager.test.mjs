// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { openPage, fixture } from "./flasherpage.mjs";
import { planUpdate } from "../static/js/flasher/update.js";
import { pagerProfile, pagerMatches, Selection } from "../static/js/flasher/select.js";

const radios = fixture("radios.json").radios;
const fb = fixture("flash-boards.json");
const find = (id) => radios.find((r) => r.id === id);
const box = (p) => p.root.all().find((e) => e.attrs.id === "f-POCSAG" || e.id === "f-POCSAG");
async function toggle(p, value) {
	const input = box(p);
	input.checked = value;
	await input.fire("change");
}
async function install(id, reply = {}) {
	let request;
	const service = (url, init) => {
		if (url.endsWith("/builds")) {
			request = JSON.parse(init.body);
			return { status: "done", id: "test", manifest: "/manifest.json", image: "/image.bin" };
		}
		if (url.endsWith("/image.bin")) return { size: 64 };
		if (!url.endsWith("/manifest.json")) return;
		const b = fb.boards[id];
		return { format: fb.manifest_format, board: id, git: "abc", version: "main-test",
			image: { file: "test.bin", size: 64, sha256: createHash("sha256").update(new Uint8Array(64)).digest("hex") },
			ranges: [{ addr: "0x" + b.app_base.toString(16), size: 64 }], codec: { included: false, profile: b.codec.id },
			features: request.features.join(","), build_options: request.options, ...reply };
	};
	const p = await openPage("", { service });
	await p.press("Install");
	await p.press(find(id).name);
	return { p, build: async () => { await p.press("Build Firmware", 180); return request; } };
}

test("standard is the default and clearing the pager restores it", async () => {
	const { p, build } = await install("dm32");
	assert.ok(box(p) && !box(p).checked);
	await toggle(p, true);
	await toggle(p, false);
	const req = await build();
	assert.deepEqual(req.features, [...find("dm32").config.full].sort());
	assert.notEqual(p.step(), "Build");
});

for (const power of ["5w", "10w"]) test("TYT pager " + power, async () => {
	const { p, build } = await install("mduv380");
	assert.equal(box(p), undefined);
	await p.press(power === "5w" ? "5 W" : "10 W");
	await toggle(p, true);
	const req = await build();
	assert.deepEqual(req.options, { POWER: power });
	assert.equal(req.board, "mduv380");
	assert.ok(req.features.includes("POCSAG") && !req.features.includes("P25_TRUNK") && !req.features.includes("P25_PHASE2"));
	assert.notEqual(p.step(), "Build");
});

test("an omitted pager never falls back to the standard image", async () => {
	const { p, build } = await install("dm32", { features: "FM,DMR", left_out: ["POCSAG"] });
	await toggle(p, true);
	assert.ok((await build()).features.includes("POCSAG"));
	assert.equal(p.step(), "Build");
	assert.match(p.text(), /No matching firmware/);
});

test("power and radio changes discard pager consent", async () => {
	const { p } = await install("mduv380");
	await p.press("5 W");
	await toggle(p, true);
	await p.press("10 W");
	assert.ok(!box(p).checked);
	await toggle(p, true);
	await p.press("← Back");
	await p.press(find("dm32").name);
	assert.ok(!box(p).checked);
});

test("reject stale or unsupported images", () => {
	assert.equal(pagerProfile(find("dm32"), {}, [{ board: "dm32", version: "old", features: "FM" }]), null);
	assert.equal(pagerProfile(find("md380"), {}, []), null);
	assert.equal(pagerMatches({ features: "POCSAG" }, false), false);
	assert.equal(pagerMatches({}, false, new TextEncoder().encode("POCSAG MON\0")), false);
	assert.equal(pagerMatches({ features: "POCSAG", off: "POCSAG" }, true), false);
});

test("release availability is specific to the hardware and version", () => {
	const r = find("mduv380"), options = { POWER: "5w" };
	const pager_profile = r.pager.find((p) => p.options.POWER === "5w");
	const releases = [{ board: r.id, version: "v1", pager_profile }];
	assert.deepEqual(pagerProfile(r, options, releases), pager_profile);
	assert.equal(pagerProfile(r, { POWER: "10w" }, releases), null);
	assert.equal(pagerProfile(r, options, releases, "v0"), null);
});

test("a 5 W build returned for a 10 W request is refused", async () => {
	const { p, build } = await install("mduv380", { build_options: { POWER: "5w" } });
	await p.press("10 W");
	await toggle(p, true);
	await build();
	assert.equal(p.step(), "Build");
	assert.match(p.text(), /without POWER=10w/);
});

test("an unchecked pager cannot be installed by the build service", async () => {
	const { p, build } = await install("dm32", { features: "FM,DMR,POCSAG" });
	await build();
	assert.equal(p.step(), "Build");
	assert.match(p.text(), /No matching firmware/);
});

test("a previous custom pager build does not opt the user into a new one", () => {
	const r = find("dm32"), features = fixture("features.json").features;
	const sel = new Selection(r, features, fixture("variants.json").variants);
	const known = new Set(features.map((f) => f.name));
	const off = [...known].filter((n) => n !== "POCSAG" && !r.config.full.includes(n));
	planUpdate({ kind: "custom", known, off, old: [], probe: {} }, sel);
	assert.ok(!sel.on.has("POCSAG"));
});

test("a board without a pager profile never displays the checkbox", async () => {
	const { p } = await install("dm1701");
	await p.press("Custom");
	assert.equal(box(p), undefined);
});

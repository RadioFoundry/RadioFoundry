// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the original firmware's name says about the radio (flasher/stockline.js): the build option a picked version
// settles, and the install page's question about it for every version it lists.

import { test } from "node:test";
import assert from "node:assert/strict";
import { openPage, fixture } from "./flasherpage.mjs";
import { stockOptionMismatch } from "../static/js/flasher/stockline.js";

const POWER = [{ name: "POWER", title: "Power", values: [
	{ id: "lo", title: "Low", stock_pattern: "(?!HI ).*" },
	{ id: "hi", title: "High", stock_pattern: "HI .*" }] }];

test("stock version: contradicts the chosen option only when a pattern settles the other value", () => {
	assert.equal(stockOptionMismatch(POWER, { POWER: "lo" }, "V1.0"), null);
	assert.equal(stockOptionMismatch(POWER, { POWER: "hi" }, "HI V1.0"), null);
	const [o, v] = stockOptionMismatch(POWER, { POWER: "lo" }, "HI V1.0");
	assert.equal(o.name, "POWER");
	assert.equal(v.id, "hi");
	assert.equal(stockOptionMismatch(POWER, { POWER: "hi" }, "V1.0")[1].id, "lo");
	// the whole name: "HI" inside a version is no match
	assert.equal(stockOptionMismatch(POWER, { POWER: "lo" }, "V1.0 HI X"), null);
	// unknown version, nothing chosen, an option without patterns: nothing to say
	assert.equal(stockOptionMismatch(POWER, { POWER: "lo" }, null), null);
	assert.equal(stockOptionMismatch(POWER, {}, "HI V1.0"), null);
	assert.equal(stockOptionMismatch([{ name: "BAND", values: [{ id: "u" }, { id: "v" }] }], { BAND: "u" }, "HI V1.0"), null);
});

// Every radio whose original version settles a build option, each value chosen in turn, against every version it lists
for (const r of fixture("radios.json").radios.filter((x) => x.flash.build_options?.some((o) => o.values.some((v) => v.stock_pattern)))) {
	const o = r.flash.build_options.find((x) => x.values.some((v) => v.stock_pattern));
	for (const chosen of o.values) {
		test(`${r.name}, ${chosen.title} image: each listed version goes on, or asks about the label and then goes on`, async () => {
			const p = await openPage(`#sim=${r.id}`);
			await p.press("Install");
			await p.press(r.name);
			await p.press(chosen.text);
			await p.press("Next", 300);
			await p.press("Original firmware");
			const next = () => p.find("Next").at(-1);
			const box = () => p.root.all().find((e) => e.tagName === "INPUT" && e.parent?.textContent.includes("The label on the radio says"));
			const pick = async (version) => {
				const s = p.root.all().find((e) => e.tagName === "SELECT" && e.textContent.includes(r.flash.stock_versions[0]));
				s.value = version;
				await s.fire("change");
			};
			// the version not known: no question
			assert.equal(next().disabled, false);
			assert.equal(box(), undefined);
			let asked = 0;
			for (const version of r.flash.stock_versions) {
				await pick(version);
				const own = o.values.find((v) => new RegExp(`^(?:${v.stock_pattern})$`).test(version));
				if (own.id === chosen.id) {
					assert.equal(next().disabled, false, `${version}: stopped`);
					assert.equal(box(), undefined, version);
					continue;
				}
				asked++;
				assert.equal(next().disabled, true, `${version}: not asked`);
				assert.ok(p.text().includes(`Original firmware ${version} is for the ${own.title} version`), version);
				const b = box();
				b.checked = true;
				await b.fire("change");
				assert.equal(next().disabled, false, `${version}: still stopped after the answer`);
			}
			assert.ok(asked > 0 && asked < r.flash.stock_versions.length);
			// an answer is for the version it was given for, and "unknown" always goes on
			await pick(r.flash.stock_versions.find((v) => !new RegExp(`^(?:${chosen.stock_pattern})$`).test(v)));
			assert.equal(next().disabled, true);
			await pick("");
			assert.equal(next().disabled, false);
			// on to the next step with a confirmed answer
			await pick(r.flash.stock_versions.find((v) => !new RegExp(`^(?:${chosen.stock_pattern})$`).test(v)));
			const b = box();
			b.checked = true;
			await b.fire("change");
			const at = p.step();
			await p.press(next().textContent, 300);
			assert.notEqual(p.step(), at);
		});
	}
}

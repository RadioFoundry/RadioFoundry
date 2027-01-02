// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the editor says about its connection to a radio: that it waits for an earlier write to end (docs/spec/cps-fast.md
// 3.8), and what to do about a programming cable that takes no data.

import assert from "node:assert/strict";
import { SimRadio, codeplug, openEditor, pageTest, sleep } from "./editorpage.mjs";
import { FAST_CMD, FAST_OP } from "../static/js/codeplug/fastlink.js";
import { CableError } from "../static/js/flasher/link.js";

pageTest("a write session left on the radio: the page says that it waits, then reads and the message is gone", async () => {
	const radio = new SimRadio({ image: codeplug("Old") }), page = await openEditor(radio);
	await radio.aside((l) => l.request(FAST_CMD, Uint8Array.of(FAST_OP.BEGIN, 1)));
	page.clear();
	page.press("Read from Radio");
	if (page.title()) page.answer("Read from Radio");
	for (let n = 0; n < 200 && !page.message(); n++) await sleep(10);
	assert.match(page.message(), /still busy with an earlier write/);
	for (let n = 0; n < 1500 && /still busy/.test(page.message()); n++) await sleep(10);
	await page.settled();
	assert.doesNotMatch(page.message(), /still busy/);
	assert.equal(page.model.channels[0].name, "Old 1");
});

pageTest("a cable that takes no data: the page says what to do, with the cause after it", async () => {
	const radio = new SimRadio({ image: codeplug("Old") }), page = await openEditor(radio);
	page.cable.before = (d) => {
		if (d[0] === 0xA5 && d[2] === FAST_CMD && d[6] === FAST_OP.SUMS) throw new CableError("stalled", "the cable took no data for 5 s");
	};
	const said = await page.read();
	assert.match(said, /^The cable stopped taking data from the computer\..*Unplug the cable.*\(the cable took no data for 5 s\)/);
});

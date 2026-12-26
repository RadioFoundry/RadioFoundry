// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The flasher page walked step by step in Node (flasherpage.mjs), in its practice mode: the simulated radio is the only
// one it reaches. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { openPage, fixture } from "./flasherpage.mjs";
import { sleep } from "../static/js/flasher/bytes.js";
import { FakeVersionRadio } from "../static/js/flasher/fake.js";
import { FakeC7000 } from "../static/js/flasher/fakec7000.js";
import { Stub, stubImages } from "../static/js/flasher/stub.js";
import * as diag from "../static/js/diag.js";

const NO_RADIO = /Practice mode has no simulated radio for this step, so nothing was connected/;
// the browser's serial and USB calls the page made (the page counts the USB network-mode check as none: it asks first)
const portCalls = (p) => p.calls.filter((c) => /^(serial|usb|port)\./.test(c));

// A card that covers another board (board.toml variant_of): each board it covers, by the name its build reports on the
// debug link, and the variant that runs it
const RADIOS = fixture("radios.json").radios, FB = fixture("flash-boards.json");
const CARD = RADIOS.find((r) => r.variant_boards?.length);
const COVERED = [CARD.flash.board, ...CARD.variant_boards.map((vb) => vb.id)].map((id) => ({ id, name: FB.boards[id].debuglink_names[0],
	code: CARD.variants.find((v) => v.runs?.board === id).code }));
const builtFor = (p) => p.calls.map((c) => c.match(/POST \S+\/builds (\{.*)/)?.[1]).filter(Boolean).map((b) => JSON.parse(b).board);

// the variant that runs the card's own board, and a radio flashed through the C7 stub (practice on its stock firmware)
const OWN = COVERED.find((b) => b.id === CARD.flash.board);
const C7 = RADIOS.find((r) => r.flash.backend === "c7000-stub");


test("practice mode: an install of the card with variants through Write Channels touches no port the browser granted", async () => {
	const p = await openPage(`#sim=${CARD.id}`);
	await p.press("Install");
	await p.press(CARD.name);
	await p.press(`${OWN.code}: `);
	await p.press("Next", 300);
	await p.press("Read Channels", 50);
	await p.until(/channels, \d+ zones/, 20000);
	await p.press("Continue");
	await p.press("Connect", 300);
	await p.until(/can run RadioFoundry/);
	await p.press("Continue");
	await p.press("Write", 50);
	await p.until(/Continue/, 30000);
	await p.press("Continue");
	await p.press("Write Channels", 300);
	// nothing written anywhere: the step says the radio could not be read
	await p.until(/channels could not be read from the radio/);
	assert.doesNotMatch(p.text(), /channels from the original firmware are on the radio/);
	assert.deepEqual(portCalls(p), []);
});

test("practice mode: Detect Radio connects nothing on a radio the practice run has no running simulation for", async () => {
	for (const hash of [`#sim=${CARD.id}`, `#sim=${C7.id}-stock`]) {
		const p = await openPage(hash);
		await p.press("Install");
		await p.press("Detect Radio", 200);
		await p.until(NO_RADIO);
		assert.deepEqual(portCalls(p), [], hash);
	}
});

test("a preset whose VERSION reply has no off= updates as that preset, without the build step", async () => {
	const p = await openPage("#update", { radio: new FakeVersionRadio(OWN.name, { preset: "amateur", off: null }) });
	await p.press("Connect", 300);
	await p.until(/Amateur/);
	assert.doesNotMatch(p.text(), /Not known|check the features/);
	await p.press("Update", 300);
	assert.deepEqual(builtFor(p), [OWN.id]);
});

test("a running radio of each board a card covers is recognized by Update > Connect and Detect Radio, and its board is built", async () => {
	for (const b of COVERED) {
		const radio = new FakeVersionRadio(b.name);
		let p = await openPage("#update", { radio });
		await p.press("Connect", 300);
		await p.until(new RegExp(CARD.name));
		assert.doesNotMatch(p.text(), /does not know/, b.name);
		await p.press("Update", 300);
		assert.deepEqual(builtFor(p), [b.id], b.name);

		p = await openPage("", { radio });
		await p.press("Install");
		await p.press("Detect Radio", 300);
		await p.until(/Which variant is your radio/);
		assert.deepEqual(p.find(`${b.code}: `).map((x) => x.attrs["aria-pressed"]), ["true"], `${b.name}: the variant is picked`);
		await p.press("Build Firmware", 300);
		assert.deepEqual(builtFor(p), [b.id], b.name);
	}
});

// The radio step checks a radio against the install for every task but the backup, as its cards do: the restart task
// takes a radio whose page route offers only the install
test("Detect Radio in the restart task: a radio its cards offer is taken, not called unsupported", async () => {
	const at = RADIOS.find((r) => r.flash.backend === "anytone-update");
	const p = await openPage("", { radio: new FakeVersionRadio(FB.boards[at.flash.board].debuglink_names?.[0] || at.name) });
	await p.press("Radio Stuck in Update Mode");
	await p.press("Detect Radio", 300);
	await p.until(/./);
	assert.doesNotMatch(p.text(), /doesn't support/);
});

test("a radio that answers something else: the trail a report sends has the first bytes", async () => {
	const p = await openPage("#update", { radio: { answer: () => new Uint8Array([0x15, 0x02, 0x31, 0x38]) } });
	diag.reset();
	await p.press("Connect", 300);
	await p.until(/Something answered on this port, but not RadioFoundry/, 25000);	// a loader left running is asked for first, about 7 s
	const lines = diag.trail(200).map((l) => diag.scrub(l)).filter((l) => / no answer \{/.test(l));
	assert.equal(lines.length, 1);
	const why = JSON.parse(lines[0].slice(lines[0].indexOf("{")));
	assert.equal(why.kind, "other");
	assert.match(why.first, /^0x15023138/);
	assert.ok(why.received >= 4 && why.cause);
});

test("Detect Radio on a running radio the page has no install route for: said so, and the steps don't start", async () => {
	const none = RADIOS.find((r) => r.flash.backend === "none" && FB.boards[r.flash.board]?.debuglink_names?.length);
	if (!none) return;	// every radio has a route
	const p = await openPage("", { radio: new FakeVersionRadio(FB.boards[none.flash.board].debuglink_names[0]) });
	await p.press("Install");
	await p.press("Detect Radio", 300);
	await p.until(new RegExp(`This page doesn't support the ${none.name} yet`));
	assert.match(p.text(), /Select Your Radio/, "still on the radio step");
});

test("practice Update of each board a card covers: the running radio names its variant, then the update mode takes the write", async () => {
	for (const b of COVERED) {
		const p = await openPage(`#sim=${b.id}&update`);
		const { keyLabel } = await import("../static/js/flasher/radiotop.js");
		await p.press("Connect", 300);
		await p.until(new RegExp(CARD.name));
		await p.press("Update", 300);
		await p.until(/Connect in Update Mode/);
		// the keys from the radio's data, and no variant to pick: the running radio named the board
		const keys = new Intl.ListFormat("en", { type: "conjunction" }).format(CARD.flash.bootloader_hold.map((k) => keyLabel(k)));
		assert.ok(keys && p.text().includes(`hold ${keys} as the steps below describe`), b.id);
		assert.deepEqual(p.find(`${b.code}: `), [], `${b.id}: no variant choice`);
		await p.press("Connect", 300);
		await p.until(/can run RadioFoundry/);
		assert.match(p.text(), new RegExp(`Variant${b.code} \\(`));
		await p.press("Continue");
		await p.press("Write", 100);
		// a variant that asks for a confirmation asks it before an update as before an install
		if (CARD.variants.find((v) => v.code === b.code).confirm) {
			await p.until(/I understand/);
			const box = p.body.all().find((e) => e.tagName === "INPUT" && e.attrs.type === "checkbox");
			box.checked = true;
			await box.fire("change");
			await p.press("Install");
		}
		await p.until(/Written\. The radio installs RadioFoundry/, 30000);
		await p.press("Continue");
		assert.equal(p.step(), "Done");
		assert.deepEqual(portCalls(p), [], b.id);
	}
});

// the variant that runs another board than the card's own
const OTHER = COVERED.find((b) => b.id !== CARD.flash.board);

test("a variant picked, then Back and the same card again: the pick and its board stay, and that board is built", async () => {
	const p = await openPage("");
	await p.press("Install");
	await p.press(CARD.name);
	await p.press(`${OTHER.code}: `);
	await p.press("← Back");
	await p.press(CARD.name);
	assert.deepEqual(p.find(`${OTHER.code}: `).map((x) => x.attrs["aria-pressed"]), ["true"]);
	assert.doesNotMatch(p.text(), /Start Over and select|Start over and select/);
	await p.press("Build Firmware", 300);
	assert.deepEqual(builtFor(p), [OTHER.id]);
	// another card's radio: the pick goes with it
	await p.press("← Back");
	await p.press(RADIOS.find((r) => r.id !== CARD.id && !r.variants?.length && r.flash.backend !== "none").name);
	await p.press("← Back");
	await p.press(CARD.name);
	assert.deepEqual(p.find(`${OTHER.code}: `).map((x) => x.attrs["aria-pressed"]), ["false"]);
});

test("the variant corrected at Connect: the page builds again for its board, then installs", async () => {
	const p = await openPage(`#sim=${OTHER.id}`);
	await p.press("Install");
	await p.press(CARD.name);
	await p.press(`${OWN.code}: `);
	await p.press("Next", 300);
	await p.press("Skip: Start Without Channels");
	await p.press("Connect", 300);
	await p.until(/The variant selected is not the radio's/);
	assert.doesNotMatch(p.text(), /I don't know/);
	// the radio's variant, as the message asks: back to the build step, the pick made
	await p.press(`${OTHER.code}: `, 200);
	assert.equal(p.step(), "Build");
	assert.deepEqual(p.find(`${OTHER.code}: `).map((x) => x.attrs["aria-pressed"]), ["true"]);
	assert.doesNotMatch(p.text(), /Start Over and select|Start over and select/);
	await p.press("Next", 300);
	await p.press("Skip: Start Without Channels");
	await p.press("Connect", 300);
	await p.until(/can run RadioFoundry/);
	assert.match(p.text(), new RegExp(`Variant${OTHER.code} \\(`));
	assert.deepEqual(portCalls(p), []);
});

test("a version link to an older version: the build leaves out the features that version lacks, and the page says which", async () => {
	const r = RADIOS.find((x) => !x.variants?.length && !x.flash.second && x.flash.backend !== "none");
	const board = FB.boards[r.flash.board], size = 64;
	const sha = createHash("sha256").update(new Uint8Array(size)).digest("hex");
	// the service as odr_build.py answers: built, the manifest naming what this version doesn't have
	const service = (url) => /\/builds$|\/builds\/b1$/.test(url) ? { id: "b1", status: "done", manifest: "/v1/builds/b1/manifest.json", image: "/v1/builds/b1/image.bin" }
		: url.endsWith("/manifest.json") ? { format: FB.manifest_format, board: board.id, version: "main-02733b34-custom-1", git: "02733b34",
			image: { file: "x.bin", size, sha256: sha }, ranges: [{ addr: "0x" + board.app_base.toString(16), size }],
			codec: { included: false, profile: board.codec.id }, features: "DMR", left_out: ["P25_PHASE2"] }
		: url.endsWith("/image.bin") ? { size } : undefined;
	const p = await openPage("", { service, search: "?version=02733b341" });
	await p.press("Install");
	await p.press(r.name);
	await p.press("Build Version", 100);
	await p.press("Build Version", 300);
	// the page stays on the step to say so, then goes on as after any build
	await p.until(/doesn't include/);
	assert.equal(p.step(), "Build");
	assert.match(p.text(), /Version 02733b3\S* doesn't include these features, so this build leaves them out:P25 Phase 2/);
	await p.press("Next", 100);
	assert.equal(p.step(), "Connect");
});

// The build service's answers for a build of radio r that worked: the request's, its manifest and its image
const built = (r) => {
	const board = FB.boards[r.flash.board], size = 64;
	const sha = createHash("sha256").update(new Uint8Array(size)).digest("hex");
	return (url) => (/\/builds$/.test(url) ? { id: "b1", status: "done", manifest: "/v1/builds/b1/manifest.json", image: "/v1/builds/b1/image.bin" }
		: url.endsWith("/manifest.json") ? { format: FB.manifest_format, board: board.id, version: "main-02733b34-custom-1", git: "02733b34",
			image: { file: "x.bin", size, sha256: sha }, ranges: [{ addr: "0x" + board.app_base.toString(16), size }],
			codec: { included: false, profile: board.codec.id }, features: "DMR" }
			: url.endsWith("/image.bin") ? { size } : undefined);
};

test("an update too big for the radio: asked again without the language packs the radio doesn't start in, and says so", async () => {
	const r = RADIOS.find((x) => !x.variants?.length && !x.flash.second && x.flash.backend !== "none" && x.config.full.includes("LANG_ES"));
	const board = FB.boards[r.flash.board];
	// the service: too big while a language pack is in, built without one
	const asked = [];
	const service = (url, init) => {
		if (/\/builds$/.test(url)) {
			const features = JSON.parse(init.body).features;
			asked.push(features);
			if (features.some((f) => /^LANG_[A-Z]+$/.test(f))) return { id: "big", status: "failed", error: "too big: FLASH overflowed by 8796 bytes" };
		}
		return built(r)(url);
	};
	// ?version= (empty) drops a version link an earlier page kept for the session
	const p = await openPage("#update", { radio: new FakeVersionRadio(board.debuglink_names[0]), service, search: "?version=" });
	await p.press("Connect", 300);
	await p.until(new RegExp(r.name));
	await p.press("Update", 300);
	await p.until(/exceeds this radio's memory/);
	// the radio starts in English: Spanish goes, the rest stays, and the update's plan (redrawn) keeps it out
	await new Promise((ok) => setTimeout(ok, 300));
	assert.equal(asked.length, 2);
	assert.ok(asked[0].includes("LANG_ES") && !asked[1].includes("LANG_ES"));
	assert.deepEqual(asked[0].filter((f) => f !== "LANG_ES"), asked[1]);
	assert.match(p.text(), /“Full” exceeds this radio's memory in the new version, so this update leaves out Spanish\./);
	assert.doesNotMatch(p.text(), /doesn't fit/);
	// the page stays to say so, then goes on with the image it has
	await p.press("Update", 300);
	assert.notEqual(p.step(), "Update");
	assert.equal(asked.length, 2);
});

// A radio sold under other names has a card for each (radios.json looks): the texts on the steps after it name the
// model the user picked, not the radio's own name, and a radio in development says so under that name
const reName = (n) => n.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
test("a look card picked: the notices and feature notes name that model", async () => {
	const looked = RADIOS.filter((r) => r.looks?.length && r.flash.backend !== "none");
	assert.ok(looked.length, "a radio with looks");
	for (const r of looked) for (const lk of [null, ...r.looks]) {
		const name = lk ? lk.name : r.name;
		const p = await openPage("");
		await p.press("Install");
		await p.press(name, 100);
		assert.equal(p.step(), "Build", name);
		assert.match(p.text(), new RegExp(`the ${reName(name)}\\b`), name);
		if (r.status !== "supported") {
			assert.match(p.text(), new RegExp(`RadioFoundry for the ${reName(name)} is in development`), name);
			assert.match(p.text(), new RegExp(`still in development on the ${reName(name)}\\.`), name);
		}
		if (lk) assert.doesNotMatch(p.text(), new RegExp(`the ${reName(r.name)}\\b`), name);
	}
});

// The in-development notices are one text each from the catalog, filled with the name of the radio picked. The name
// comes from the radio's record alone: here one renamed (a name no board has, as another name it is sold under would
// be), while the board's own entry keeps its name
const EN = JSON.parse(readFileSync(new URL("../i18n/en.json", import.meta.url), "utf8"));
const fill = (key, vars) => EN[key].replace(/\{(\w+)\}/g, (_, k) => vars[k]);
const OTHER_NAME = "Example XR-1";
const named = (id, name) => (d) => ({ ...d, radios: d.radios.map((r) => (r.id === id ? { ...r, name } : r)) });
const shown = (p, cls) => p.root.all().filter((e) => e.className.split(" ").includes(cls)).map((e) => e.textContent);

test("every radio in development: the pre-release notice is the catalog's text under the radio's name, nothing else", async () => {
	const dev = RADIOS.filter((r) => r.status !== "supported" && r.flash.backend !== "none");
	assert.ok(dev.length, "a radio in development");
	for (const r of dev) for (const name of [r.name, OTHER_NAME]) {
		const p = await openPage("", { radios: named(r.id, name) });
		await p.press("Install");
		await p.press(name, 100);
		assert.deepEqual(shown(p, "prerelease").slice(0, 1),
			[`${EN["flash.prerelease.title"]} ${fill("flash.prerelease.text", { radio: name })}`], `${r.id} as ${name}`);
		assert.match(p.text(), new RegExp(`still in development on the ${reName(name)}\\.`), `${r.id} as ${name}`);
		if (name !== r.name) assert.doesNotMatch(p.text(), new RegExp(`the ${reName(r.name)}\\b`), `${r.id} as ${name}`);
	}
});

test("a board's own notice shows on its own for every radio that has one, supported radios included", async () => {
	const withNotice = RADIOS.filter((r) => r.flash.notice && r.flash.backend !== "none");
	assert.ok(withNotice.some((r) => r.status === "supported"), "a supported radio with a notice");
	for (const r of withNotice) {
		const p = await openPage("");
		await p.press("Install");
		await p.press(r.name, 100);
		assert.deepEqual(shown(p, "board-notice"), [r.flash.notice], r.id);
		for (const pre of shown(p, "prerelease")) assert.ok(!pre.includes(r.flash.notice), `${r.id}: not inside the pre-release notice`);
	}
});

// A radio whose build is from before some features left its presets: the build service's record of it has them.
// off: six features nothing else in the build needs, taken out of the radio's presets
const LEFT = (() => {
	const radio = RADIOS.find((r) => r.flash.backend !== "anytone-update" && r.config.full.length && !r.variant_boards?.length && !r.variant_of);
	const feats = fixture("features.json").features, full = radio.config.full;
	const needed = new Set(feats.flatMap((f) => [...(f.needs?.all || []), ...(f.needs?.any || [])]));
	const off = feats.map((f) => f.name).filter((n) => full.includes(n) && !needed.has(n) && !radio.required.includes(n) && !["FM", "DMR"].includes(n) && !/^LANG_/.test(n)).slice(0, 6);
	assert.equal(off.length, 6);
	return { radio, off };
})();
// gone: the ones that left; the record: the presets' features now, with extra and without lacks.
// tooBig(features): bytes a build of them is over the radio's flash, or 0; builds: the service makes the others
const updatePage = async ({ gone, extra = [], lacks = [], preset = "full", tooBig = () => 0, builds = false }) => {
	const now = LEFT.radio.config.full.filter((n) => !gone.includes(n)).sort();
	const radio = new FakeVersionRadio(FB.boards[LEFT.radio.flash.board].debuglink_names[0], { preset });
	const features = [...now.filter((n) => !lacks.includes(n)), ...extra];
	const radios = (d) => ({ ...d, radios: d.radios.map((r) => (r.id !== LEFT.radio.id ? r
		: { ...r, config: Object.fromEntries(Object.entries(r.config).map(([id, on]) => [id, on.filter((n) => !gone.includes(n))])) })) });
	const p = await openPage("#update", { radio, radios, service: (url, init) => {
		if (url.includes("builds/match")) return { features, from_update: false };
		const over = init.method === "POST" && url.endsWith("/builds") ? tooBig(JSON.parse(init.body).features) : 0;
		return over ? { id: "b", status: "failed", error: `too big: FLASH overflowed by ${over} bytes` } : builds ? built(LEFT.radio)(url) : undefined;
	} });
	await p.press("Connect", 300);
	await p.until(new RegExp(LEFT.radio.name));
	return { p, now };
};
const allSent = (p) => p.calls.map((c) => c.match(/POST \S+\/builds (\{.*)/)?.[1]).filter(Boolean).map((x) => JSON.parse(x).features);
const sentFeatures = (p) => allSent(p)[0];

// features= as a radio running the build sent it: a custom build with P25 off (P25 trunking and Phase 2 go with it), from
// before YSF, its off= too long for the reply. The names features= can carry are the site build's own (repo.py)
const NO_P25 = { preset: "custom", off: null, time: 1797290309, features: "NXDN,NXDN_SCRAMBLER,FM,SUBTONE,DMR,DMR_PRIVACY,DMR_TALKER_ALIAS,"
	+ "DMR_GPS,GPS,SATELLITE_TLE,APRS,APRS_AFSK,APRS_DMR,APRS_RX,APRS_IGATE,DMR_DATA_CORE,DMR_SMS,DMR_ARS,DMR_LRRP,DMR_SIGNALING,"
	+ "DMR_ROAMING,DMR_AES,DMR_TRUNK,DMR_TRUNK_TX,SFR,HOTSPOT,HOTSPOT_SPLIT,USB_NETWORK,DMR_IP_GATEWAY,DMR_UDP_COMPRESS,NET_TCP,"
	+ "NET_KISS,NET_HTTP,NET_HTTP_GZIP,NET_WEBCTL,NET_RIGCTL,NET_APRSIS,NET_USRP,MDNS,TFTP,TFTP_IDDB,IDDB_COMPACT,SNMP,VFO,VFO_FM,"
	+ "VFO_DMR,DIAG,UI_SETTINGS,CHANNEL_LIST,KEY_ASSIGN,CRASH_LOG,SUPPORT_INFO,SCAN,BEEP,FM_TX_TONES,DTMF,VOX,BATTERY_SAVE,CPS_FAST,"
	+ "USB,DEBUGLINK,HOSTLINK" };

test("a custom build without off= is Not known, and Edit Build starts with the features the radio lacks off", async () => {
	// a radio whose Full names nothing else at that age: the reply is one it could send
	const says = [...NO_P25.features.split(","), "P25", "P25_TRUNK", "YSF"], rep = fixture("features.json").reported;
	const radio = RADIOS.find((r) => r.config?.full.includes("P25_PHASE2") && r.config.full.every((n) => says.includes(n) || !rep.includes(n)));
	const full = radio.config.full, name = FB.boards[radio.flash.board].debuglink_names[0];
	const build = async (features) => {
		const p = await openPage("#update", { radio: new FakeVersionRadio(name, { ...NO_P25, features }) });
		await p.press("Connect", 300);
		await p.until(/Not known/);
		assert.match(p.text(), /can read only part of your radio's custom build/);
		await p.press("Next", 300);
		await p.press("Build Firmware", 300);
		return p.calls.map((c) => c.match(/POST \S+\/builds (\{.*)/)?.[1]).filter(Boolean).map((b) => JSON.parse(b)).at(-1).features;
	};
	const off = (on) => full.filter((n) => !on.includes(n)).sort();
	assert.deepEqual(off(await build(NO_P25.features)), ["P25", "P25_PHASE2", "P25_TRUNK"], "what the radio lacks, and nothing newer");
	const noNxdn = NO_P25.features.replace("NXDN,NXDN_SCRAMBLER,", "P25,P25_TRUNK,");
	assert.deepEqual(off(await build(noNxdn)), ["NXDN", "NXDN_SCRAMBLER"]);
});

test("an update of a preset that lost a feature says so in one line, and Edit Build keeps the feature", async () => {
	const gone = [LEFT.off[0]];
	let { p, now } = await updatePage({ gone, extra: gone });
	assert.match(p.text(), /is now optional and is no longer included in your selected build preset, “Full”\. To keep this feature, select Edit Build\./);
	assert.equal(p.find("Edit Build").length, 1, "the link in the line, no button beside it");
	await p.press("Update", 300);
	assert.deepEqual(sentFeatures(p), now);

	({ p, now } = await updatePage({ gone, extra: gone }));
	await p.press("Edit Build", 300);
	assert.match(p.text(), /Your current features, including /);
	assert.deepEqual(p.find("Your current features").map((x) => x.attrs["aria-checked"]), ["true"]);
	await p.press("Build Firmware", 300);
	assert.deepEqual(sentFeatures(p), [...now, ...gone].sort());

	// opened and left without a change: the update is the one offered before, without the feature
	({ p, now } = await updatePage({ gone, extra: gone }));
	await p.press("Edit Build", 300);
	await p.press("Back", 300);
	assert.doesNotMatch(p.text(), /Custom/);
	assert.match(p.text(), /is now optional/);
	await p.press("Update", 300);
	assert.deepEqual(sentFeatures(p), now);
});

test("a long list of features a preset lost is cut to a few, the rest behind a link", async () => {
	const { p } = await updatePage({ gone: LEFT.off, extra: LEFT.off });
	assert.match(p.text(), /These features are now optional and are no longer included in your selected build preset, “Full”: .*3 more\. To keep any of them, select Edit Build\./);
	await p.press("3 more");
	assert.doesNotMatch(p.text(), /\d more/);
	await p.press("Edit Build", 300);
	assert.match(p.text(), /Your current features\./);
});

test("Edit Build keeps its label and the changes, and Undo Changes is there only after a change", async () => {
	const { p } = await updatePage({ gone: [] });
	const buttons = () => [p.find("Edit Build").length, p.find("Undo Changes").length];
	const back = () => p.press("Back", 300);
	assert.deepEqual(buttons(), [1, 0]);
	// opened and left without a change: the page is as it was
	await p.press("Edit Build", 300);
	await back();
	assert.deepEqual(buttons(), [1, 0]);
	assert.equal(p.find("Update").length, 1, "the update goes on without the build step");
	assert.doesNotMatch(p.text(), /Custom/);
	// a change stays, in the build line and when Edit Build is opened again
	await p.press("Edit Build", 300);
	await p.press("For amateur radio", 100);
	await back();
	assert.deepEqual(buttons(), [1, 1]);
	assert.match(p.text(), /BuildAmateur/);
	await p.press("Edit Build", 300);
	await back();
	assert.match(p.text(), /BuildAmateur/);
	await p.press("Undo Changes", 300);
	assert.deepEqual(buttons(), [1, 0]);
	assert.match(p.text(), /BuildFull/);
	assert.equal(p.find("Update").length, 1);
	// a language picked there is a change too, and doesn't come back after Undo Changes
	await p.press("Edit Build", 300);
	const lang = p.root.all().find((e) => e.tagName === "SELECT");
	lang.value = "es";
	await lang.fire("change");
	await back();
	assert.deepEqual(buttons(), [1, 1]);
	await p.press("Undo Changes", 300);
	await p.press("Edit Build", 300);
	await back();
	assert.deepEqual(buttons(), [1, 0]);
});

test("Undo Changes after an edited build that left a language out: the radio's own build keeps the language", async () => {
	const full = LEFT.radio.config.full, own = full.filter((n) => /^LANG_/.test(n));
	assert.ok(own.length && own.some((n) => LEFT.radio.config.amateur.includes(n)), "a language in both presets");
	// only the edited build is too big with its languages
	const { p } = await updatePage({ gone: [], builds: true, tooBig: (on) => (on.length < full.length && own.some((n) => on.includes(n)) ? 30000 : 0) });
	await p.press("Edit Build", 300);
	await p.press("For amateur radio", 100);
	await p.press("Build Firmware", 600);
	assert.equal(allSent(p).length, 2, "asked again without the language");
	await p.press("Back", 300);
	await p.press("Undo Changes", 300);
	await p.press("Update", 600);
	assert.deepEqual(allSent(p)[2], [...full].sort());
	assert.notEqual(p.step(), "Update", "built, and on to the next step");
});

test("Edit Build with a preset selected shows the presets alone, the features once Custom is picked", async () => {
	const { p } = await updatePage({ gone: [] });
	assert.doesNotMatch(p.text(), /now optional/);
	await p.press("Edit Build", 300);
	assert.doesNotMatch(p.text(), /All Features/);
	await p.press("Select each feature individually");
	assert.match(p.text(), /All Features/);
	await p.press("The standard set of features");
	assert.doesNotMatch(p.text(), /All Features/);
});

test("an update of a custom build asks nothing: its features stay, and the new ones Full includes come with them", async () => {
	const [kept, fresh] = LEFT.off;	// fresh: newer than the build, so in neither its record nor its off=
	const { p, now } = await updatePage({ gone: [kept], extra: [kept], lacks: [fresh], preset: "custom" });
	assert.doesNotMatch(p.text(), /now optional|New features/);
	await p.press("Update", 300);
	assert.deepEqual(sentFeatures(p), [...now, kept].sort());
});

// Still too big without the languages nobody uses: nothing is installed, and the user chooses what goes
const overEdit = (p, kb) => {
	assert.equal(p.step(), "Build");
	assert.match(p.text(), new RegExp(`Edit BuildThis build exceeds the radio's memory by ${kb} KB\\. Turn off some features or select a preset\\.`));
	assert.match(p.text(), /Your current features\./);
	assert.match(p.text(), /All Features/);
};

test("a custom build too big for the radio opens in Edit Build with its own features, and says how much is over", async () => {
	const kept = LEFT.off[0], tooBig = (on) => (on.includes(kept) ? 9000 : 0);
	const { p } = await updatePage({ gone: [kept], extra: [kept], lacks: [LEFT.off[1]], preset: "custom", tooBig });
	await p.press("Update", 600);
	overEdit(p, 9);
	const before = allSent(p).length, own = allSent(p)[before - 1];
	await p.press("Build Firmware", 300);
	assert.deepEqual(allSent(p)[before], own, "the user's own features, not Full's");
	overEdit(p, 9);
	// Full instead: built, nothing over
	await p.press("The standard set of features");
	assert.doesNotMatch(p.text(), /exceeds the radio's memory/);
});

test("a preset with a language too big for the radio: only the languages nobody uses go by themselves", async () => {
	const pack = "LANG_IT", own = LEFT.radio.config.full.filter((n) => /^LANG_/.test(n));
	assert.ok(own.length, "a radio with a language in Full");
	const first = [...LEFT.radio.config.full, pack].sort(), less = first.filter((n) => !own.includes(n));
	for (const fits of [true, false]) {
		const { p } = await updatePage({ gone: [], extra: [pack], preset: "custom", builds: true,
			tooBig: (on) => (own.some((n) => on.includes(n)) ? 30000 : fits ? 0 : 18132) });
		assert.match(p.text(), /Full \(Italian\)/);
		await p.press("Update", 600);
		assert.deepEqual(allSent(p), [first, less]);
		if (fits) {
			assert.match(p.text(), /“Full \(Italian\)” exceeds this radio's memory in the new version, so this update leaves out Spanish\./);
			await p.press("Update", 300);
			assert.notEqual(p.step(), "Update");
			assert.equal(allSent(p).length, 2, "read, then on with the image it has");
		} else {
			overEdit(p, 18);
			assert.match(p.text(), /this build leaves out these radio languages: Spanish\./);
			await p.press("Build Firmware", 300);
			assert.deepEqual(allSent(p)[2], less, "Italian stays until the user turns it off");
		}
	}
});

// A radio with a second chip, its page left while the second one was in its loader: the first chip's loader passes the
// cable, so what answers is the second chip's. state: "loader"; "unconfigured", left before the loader got its settings;
// "answered", its bootloader took the page's answer and the load broke off. complete: the second chip has firmware (else an install stopped part way)
const UPDATE_TILE = JSON.parse(readFileSync(new URL("../i18n/en.json", import.meta.url), "utf8"))["flash.task.update.text"];
const TWO = RADIOS.find((r) => r.flash.backend === "c7000-stub" && r.flash.second);
async function leftInSecond(t, hash, { complete = true, state = "loader" } = {}) {
	let r = null;
	const powerOn = FakeC7000.prototype.powerOn;
	FakeC7000.prototype.powerOn = function () { r = this; return powerOn.call(this); };
	const every = globalThis.setInterval;	// the practice radio's panel redraws for good: it must not keep the tests running
	globalThis.setInterval = (...a) => { const i = every(...a); i.unref?.(); return i; };
	t.after(() => { globalThis.setInterval = every; });
	const p = await openPage(hash);
	try { await p.until(/Install/); } finally { FakeC7000.prototype.powerOn = powerOn; }
	t.after(() => { r.powerOff(); r.stop(); });
	await sleep(800);
	const { ledFor, stubFor } = await import("../static/js/flasher/c7000ui.js");	// after the page: it reads the page's strings
	const C = FB.c7000, first = TWO.flash.board, second = TWO.flash.second.board, log = () => {};
	const { image, load } = stubImages(fixture("c7000-stub.json"));
	const main = new Stub(r.stream, { log });
	await main.enterFromRFoundry(stubFor(C, first, image));
	await main.configure(C.boards[first].stub_board, ledFor(C, first));
	await main.passTo(C.boards[second].stub_board.bridge);
	const s = new Stub(r.stream, { log });
	await s.waitForRom(3000);
	if (state === "answered") await r.stream.write(new Uint8Array([0x02, 0x14, 0x00, 0x03]));	// its load broke off right after
	else {
		await s.loadThroughRom(stubFor(C, second, image), load);
		if (state === "loader") await s.configure(C.boards[second].stub_board, ledFor(C, second));
	}
	if (complete) r.progmem.fill(0x5A, C.app_start, C.app_start + 0x1000);
	else r.progmem.fill(0xFF, C.app_start, C.app_start + 0x1000);
	r.events.length = 0;
	return { p, r, C, first };
}

test("Update after the page was left with the second chip in its loader: named, and restarted from there", async (t) => {
	const { p, r } = await leftInSecond(t, `#sim=${TWO.id}`);
	await p.press(UPDATE_TILE);
	await p.press("Connect", 1500);
	await p.until(/loader is still running/, 15000);
	assert.match(p.text(), new RegExp(TWO.name));
	assert.match(p.text(), /The radio's firmware is complete/);
	assert.deepEqual(r.events.filter((e) => /reset|pass/.test(e)), ["reset (second SoC)", "pass exit"], "the second chip restarted before the cable goes back");
	await p.press("Restart Radio", 1000);
	await p.until(/The radio was restarted/);
	assert.ok(r.events.includes("reset"), "then the first chip");
});

test("the same with the second chip's install stopped part way: no restart is offered, only Continue", async (t) => {
	const { p, r } = await leftInSecond(t, `#sim=${TWO.id}`, { complete: false });
	await p.press(UPDATE_TILE);
	await p.press("Connect", 1500);
	await p.until(/no complete firmware/, 15000);
	assert.equal(p.find("Restart Radio").length, 0);
	assert.ok(p.find("Continue").length);
	assert.ok(r.events.includes("pass exit") && !r.events.some((e) => /^reset/.test(e)), "nothing restarted");
});

test("Install after the page was left with the second chip in its loader: the first chip's loader is used, never the second's as the first", async (t) => {
	const { p, r, C, first } = await leftInSecond(t, `#sim=${TWO.id}`, { complete: false });
	await p.press("Install");
	await p.press(TWO.name);
	for (let i = 0; i < 4 && !p.find("Choose Cable").length; i++) await p.press("Next", 300);
	await p.press("Choose Cable", 1500);
	await p.until(/no complete firmware/, 15000);
	assert.ok(r.events.includes("pass exit") && !r.passUp);
	assert.equal(r.stubCfg.board, C.boards[first].stub_board.id);
	assert.equal(p.find("Restart Radio").length, 0);
	assert.ok(p.find("Continue").length);
});

test("Update with the second chip's loader left before it got its settings: still named, by the UART it listens on", async (t) => {
	const { p, r } = await leftInSecond(t, `#sim=${TWO.id}`, { state: "unconfigured" });
	await p.press(UPDATE_TILE);
	await p.press("Connect", 1500);
	await p.until(/loader is still running/, 15000);
	assert.match(p.text(), new RegExp(TWO.name));
	assert.ok(r.events.includes("pass exit"));
});

for (const other of [false, true]) test(`Detect Radio on a programming cable with the page's loader left running${other ? ", after another radio was picked" : ""}: the radio is named, and the connect step goes on`, async (t) => {
	const { r } = await leftInSecond(t, `#sim=${TWO.id}`, { complete: false });
	// the simulated radio on a real port of the page's: what it sends goes there, not to its own stream
	let to = null;
	const every = setInterval(() => { if (to && r.stream.buf.length) to(r.stream.take(r.stream.buf.length)); }, 2);
	t.after(() => clearInterval(every));
	const radio = { usb: { usbVendorId: 0x10C4, usbProductId: 0xEA60 }, listen(f) { to = f; },
		answer(b) { r.stream.write(b); return new Uint8Array(0); } };
	const p = await openPage("", { radio });
	await p.press("Back Up");	// the backup's steps go from the radio straight to the cable
	if (other) {
		await p.press(C7.name);
		await p.press("Back", 300);
	}
	await p.press("Detect Radio", 1500);
	await p.until(/no complete firmware/, 15000);
	assert.match(p.text(), new RegExp(TWO.name));
	assert.ok(r.events.includes("pass exit") && !r.passUp);
	assert.equal(p.calls.filter((c) => c === "serial.requestPort").length, 1, "one chooser: the connect step takes the open cable");
});

test("Detect Radio on a programming cable with RadioFoundry running: the connect step goes on with that cable", async () => {
	const radio = Object.assign(new FakeVersionRadio(FB.boards[C7.flash.board].debuglink_names[0]), { usb: { usbVendorId: 0x10C4, usbProductId: 0xEA60 } });
	const p = await openPage("", { radio });
	await p.press("Back Up");
	await p.press("Detect Radio", 1500);
	await p.until(new RegExp(`Connect Your ${C7.name}`), 5000);
	await sleep(3000);
	assert.equal(p.find("Choose Cable").length, 0);
	assert.ok(!p.calls.includes("serial.requestPort"));
	assert.equal(p.calls.filter((c) => c === "serial.getPorts").length, 1, "no port looked for again");
	// Back, then Detect Radio again: the cable the connect step had open is closed first
	await p.press("Back", 300);
	await p.press("Detect Radio", 1500);
	await p.until(new RegExp(`Connect Your ${C7.name}`), 5000);
	await p.press("Start Over", 300);	// ends the step's waits
});

test("Start Over while the radio is read: asked first, and the read goes on behind the question", async () => {
	const p = await openPage(`#sim=${TWO.id}`);
	await p.press("Back Up");
	await p.press(TWO.name);
	await p.press("Turn On", 1500);
	await p.press("Choose Cable");
	await p.until(/Factory calibration/, 15000);
	const title = /Stop and Start Over\?/, asked = () => title.test(p.body.textContent);
	const percent = () => Number(p.text().match(/(\d+)%/)?.[1] ?? -1);
	const read = p.button("Back Up Now").fire("click");
	await p.until(/[1-9]\d*%/, 15000);
	p.button("Start Over").fire("click");
	await p.until(title);
	const at = percent(), step = p.step();
	const end = Date.now() + 15000;
	while (percent() === at && Date.now() < end) await sleep(20);
	assert.notEqual(percent(), at, "the read goes on");
	await p.press("Continue", 50);
	assert.ok(!asked());
	assert.equal(p.step(), step, "nothing stopped");
	p.button("Start Over").fire("click");
	await p.until(title);
	const over = p.find("Start Over").at(-1);
	assert.match(over.attrs.class || over.className, /danger/);
	over.fire("click");
	const gone = Date.now() + 8000;
	while (!p.calls.includes("reload") && Date.now() < gone) await sleep(20);
	assert.ok(p.calls.includes("reload"), "the page is loaded again, so nothing of the stopped read is left");
	assert.ok(!asked());
	await read;	// no new load here: the stopped read ends before the next test's page
});

test("Start Over with nothing running: no question, and the page isn't loaded again", async () => {
	const p = await openPage(`#sim=${TWO.id}`);
	await p.press("Back Up");
	assert.ok(p.step());
	await p.press("Start Over");
	assert.doesNotMatch(p.body.textContent, /Stop and Start Over/);
	assert.equal(p.step(), null, "the start page");
	assert.ok(!p.calls.includes("reload"));
});

// The channels (channel.js): what the build service is asked for, from the page's own choice and the radio's build
const NIGHTLY_SHA = "0123456789abcdef0123456789abcdef01234567";
// before the translated builds an update asks the start language of (langsuggest.js)
const CUT = 1793000000;
const channelData = (b, release = true) => ({
	"site.json": { branch: "main", repo: "", release: release ? "v26.12" : "", beta: "v27.1b1", nightly: { sha: NIGHTLY_SHA, date: "2026-12-20T12:00:00Z" } },
	"releases.json": { releases: release ? [{ board: b.id, variant: "full", version: "v26.12", git_time: 1796083200, cut: CUT, features: "", off: "" }] : [] },
});
const refsFor = (p) => p.calls.map((c) => c.match(/POST \S+\/builds (\{.*)/)?.[1]).filter(Boolean).map((b) => JSON.parse(b).ref);

test("an update takes the channel of the radio's build, and another one picked on the page", async () => {
	const cases = [
		[{ release: "v26.11" }, "Stable v26.12", "v26.12"],
		[{ release: "v26.12b2" }, "Beta v27.1b1", "v27.1b1"],
		[{ time: CUT + 3600 }, "Nightly Dec 20, 2026", NIGHTLY_SHA],	// main after the cut, before the release's last fix
	];
	for (const [build, label, ref] of cases) {
		const p = await openPage("#update", { radio: new FakeVersionRadio(OWN.name, build), data: channelData(OWN) });
		assert.doesNotMatch(p.text(), /Version:/, "no choice before the radio is connected");
		await p.press("Connect", 300);
		await p.until(new RegExp(`→ ${label}`));
		await p.press("Update", 300);
		assert.deepEqual(refsFor(p), [ref], label);
	}
	const p = await openPage("#update", { radio: new FakeVersionRadio(OWN.name, { release: "v26.12b2" }), data: channelData(OWN) });
	await p.press("Connect", 300);
	await p.until(/→ Beta/);
	await p.press("Stable v26.12");
	await p.until(/→ Stable v26.12/);
	await p.press("Update", 300);
	assert.deepEqual(refsFor(p), ["v26.12"], "leaves Beta");
});

test("an install offers the channels on its first step and names the one picked on the next, without a warning", async () => {
	const p = await openPage("", { data: channelData(OWN) });
	await p.press("Install");
	assert.match(p.text(), /Version: Stable v26\.12 · Beta v27\.1b1 · Nightly Dec 20, 2026Stable is/);
	await p.press("Nightly");
	assert.match(p.text(), /Nightly has the newest features/);
	await p.press(CARD.name);
	await p.press(`${OWN.code}: `);
	await p.press("Build Firmware", 300);
	assert.deepEqual(refsFor(p), [NIGHTLY_SHA], "no question first");
});

test("before the first release the beta can be picked over the development build", async () => {
	const p = await openPage("", { data: channelData(OWN, false) });
	await p.press("Install");
	assert.match(p.text(), /Version: Development \(main\) · Beta v27\.1b1 · Nightly/);
	const none = await openPage("");
	await none.press("Install");
	assert.doesNotMatch(none.text(), /Version:/, "nothing to pick from");
});

test("a radio with no release is said to get the development build, after the radio step named the site's release", async () => {
	const data = channelData(OWN);
	data["releases.json"].releases[0].board = "another";
	const p = await openPage("", { data });
	await p.press("Install");
	assert.match(p.text(), /Version: Stable v26\.12/);
	await p.press(CARD.name);
	await p.press(`${OWN.code}: `);
	assert.match(p.text(), /Development \(main\)\./);
	await p.press("Build Firmware", 300);
	assert.deepEqual(refsFor(p), ["main"]);
});

test("an update from a developer's link that goes back to the release gets it, not the channel of the radio's build", async () => {
	const p = await openPage("#update", { search: "?version=main", radio: new FakeVersionRadio(OWN.name, { release: "v26.12b2" }), data: channelData(OWN) });
	await p.press("Connect", 300);
	await p.until(/→ main/);
	await p.press("Edit Build", 100);
	await p.press("Build Version main");
	await p.press("Install Latest Release Instead", 300);
	assert.deepEqual(refsFor(p), ["v26.12"]);
});

test("an update asks for a version when nothing on the radio says which, or all are older", async () => {
	const cases = [[{ time: CUT - 3600 }, /More than one version here is newer/], [{ release: "v27.2" }, /No version here is a direct update/]];
	for (const [build, text] of cases) {
		const p = await openPage("#update", { radio: new FakeVersionRadio(OWN.name, build), data: channelData(OWN) });
		await p.press("Connect", 300);
		await p.until(text);
		assert.equal(p.find("Select a Version First")[0].disabled, true);
		await p.press("Nightly");
		await p.press("Update", 300);
		assert.deepEqual(refsFor(p), [NIGHTLY_SHA]);
	}
});

test("a version picked holds for its task only, and a radio's own link opens on the choice", async () => {
	const p = await openPage(`#radio=${OWN.id}`, { data: channelData(OWN) });
	await p.press("Nightly");
	assert.match(p.text(), /Nightly has the newest features/);
	await p.press("Start Over");
	await p.press("Install");
	assert.match(p.text(), /Stable is the newest release/);
});

test("another version picked while an image is built: the first build's end doesn't move the page on", async () => {
	const waiting = [];
	const p = await openPage("#update", { radio: new FakeVersionRadio(OWN.name, { release: "v26.11" }), data: channelData(OWN) });
	const inner = globalThis.fetch;
	globalThis.fetch = (url, init = {}) => (init.method === "POST" && /\/builds$/.test(String(url)) ? new Promise((done) => waiting.push(() => done(inner(url, init)))) : inner(url, init));
	await p.press("Connect", 300);
	await p.until(/→ Stable/);
	await p.press("Update");
	await p.press("Nightly");
	await p.until(/→ Nightly/);
	await p.press("Update");
	assert.equal(waiting.length, 2);
	waiting[0]();
	await new Promise((r) => setTimeout(r, 200));
	assert.doesNotMatch(p.text(), /not in the tests/, "the first request's end says nothing");
	assert.match(p.text(), /Building/);
	waiting[1]();
	await p.until(/not in the tests/);
});

test("a version to pick first: Edit Build waits for it too", async () => {
	const p = await openPage("#update", { radio: new FakeVersionRadio(OWN.name, { release: "v27.2" }), data: channelData(OWN) });
	await p.press("Connect", 300);
	await p.until(/No version here is a direct update/);
	for (const b of p.find("Edit Build")) {
		assert.ok(b.disabled || b.tagName === "A");
		await b.fire("click", { preventDefault() {} });
	}
	assert.equal(p.step(), "Update");
	assert.deepEqual(refsFor(p), []);
});

// An update of a v26.11 radio, with the build service's answers given by ref; Stable is asked for first
async function buildingStable(service) {
	const p = await openPage("#update", { radio: new FakeVersionRadio(OWN.name, { release: "v26.11" }), data: channelData(OWN), service });
	await p.press("Connect", 300);
	await p.until(/→ Stable/);
	await p.press("Update");
	return p;
}

test("another version picked while an image is built, then the first again: Update is ready, not Building for good", async () => {
	const p = await buildingStable(() => ({ id: "b", status: "running" }));
	assert.match(p.text(), /Building/);
	await p.press("Nightly");
	await new Promise((r) => setTimeout(r, 3300));	// past the next poll
	await p.press("Stable");
	await p.press("Update");
	assert.deepEqual(refsFor(p), ["v26.12", "v26.12"]);
	assert.match(p.text(), /Building/);
});

test("a replaced build ends after the second turned out too big: the page is on Edit Build once", async () => {
	const p = await buildingStable((url, init) => (init.method !== "POST" ? { id: "s", status: "failed", error: "no" }
		: JSON.parse(init.body).ref === "v26.12" ? { id: "s", status: "running" }
		: { id: "n", status: "failed", error: "too big: FLASH overflowed by 8796 bytes" }));
	await p.press("Nightly");
	await p.press("Update", 300);
	assert.equal(p.step(), "Build");
	await new Promise((r) => setTimeout(r, 3300));
	assert.equal(p.step(), "Build");
});

test("another version after an image that left languages out: Update builds and installs it", async () => {
	const r = RADIOS.find((x) => !x.variants?.length && !x.flash.second && x.flash.backend !== "none" && x.config.full.includes("LANG_ES"));
	const board = FB.boards[r.flash.board];
	const service = (url, init) => (/\/builds$/.test(url) && JSON.parse(init.body).features.some((f) => /^LANG_[A-Z]+$/.test(f))
		? { id: "big", status: "failed", error: "too big: FLASH overflowed by 8796 bytes" } : built(r)(url));
	const p = await openPage("#update", { radio: new FakeVersionRadio(board.debuglink_names[0], { release: "v26.11" }), service, data: channelData(r) });
	await p.press("Connect", 300);
	await p.until(/→ Stable/);
	await p.press("Update", 300);
	await p.until(/exceeds this radio's memory/);
	await p.press("Nightly");
	assert.doesNotMatch(p.text(), /exceeds this radio's memory/);
	await p.press("Update", 300);
	await p.until(/exceeds this radio's memory/);
	assert.equal(refsFor(p).at(-1), NIGHTLY_SHA);
	await p.press("Update", 300);
	assert.notEqual(p.step(), "Update");
});

test("a channel in the address is the pick of the first task only", async () => {
	const p = await openPage("", { search: "?version=nightly", data: channelData(OWN) });
	await p.press("Install");
	assert.match(p.text(), /Nightly has the newest features/);
	await p.press("Start Over");
	await p.press("Install");
	assert.match(p.text(), /Stable is the newest release/);
	const u = await openPage("#update", { search: "?version=stable", radio: new FakeVersionRadio(OWN.name, { release: "v26.12b2" }), data: channelData(OWN) });
	await u.press("Connect", 300);
	await u.until(/→ Stable/);
});

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The firmware channels (flasher/channel.js): the build an install or an update gets, the choice the page lists, and what
// the Codeplug Editor offers. The page itself: flasherpage.test.mjs.

import { test } from "node:test";
import assert from "node:assert/strict";
import { resolveChannel, channelChoices, channelLink, channelOffer } from "../static/js/flasher/channel.js";

const SHA = "0123456789abcdef0123456789abcdef01234567";
const NIGHTLY = { sha: SHA, date: "2026-12-20T12:00:00Z" };
const NIGHT = Date.parse(NIGHTLY.date) / 1000, DAY = 86400;
// v26.12's branch left main 20 days before the nightly, and its last fix came 10 days later
const CUT = NIGHT - 20 * DAY, TAGGED = NIGHT - 10 * DAY;
const RELS = [{ board: "board-a", version: "v26.11", git_time: CUT - 30 * DAY }, { board: "board-a", version: "v26.12", git_time: TAGGED, cut: CUT }];
const ALL = { release: "v26.12", beta: "v27.1b1", nightly: NIGHTLY, branch: "main" };
const STABLE = { channel: "stable", ref: "v26.12", name: "v26.12" }, NIGHTLY_BUILD = { channel: "nightly", ref: SHA, name: "2026-12-20" };
const BETA = { channel: "beta", ref: "v27.1b1", name: "v27.1b1" };

test("the default is the radio's newest release, else main or a preview's own branch", () => {
	assert.deepEqual(resolveChannel({ site: ALL, boardReleases: RELS }), STABLE);
	assert.deepEqual(resolveChannel({ site: ALL }), STABLE, "before a radio is picked");
	assert.deepEqual(resolveChannel({ site: ALL, versionRef: "v26.12" }), STABLE);
	assert.deepEqual(resolveChannel({ site: ALL, boardReleases: [] }), { channel: "dev", ref: "main", name: "main" }, "a radio with no release of its own");
	assert.equal(resolveChannel({ site: { ...ALL, branch: "feature/x" }, boardReleases: [] }).ref, "feature/x");
	assert.equal(resolveChannel().ref, "main");
});

test("a version link: a channel by name, or a developer's link", () => {
	const at = (versionRef, site = ALL) => resolveChannel({ versionRef, site, boardReleases: RELS });
	assert.deepEqual(at("nightly"), NIGHTLY_BUILD);
	assert.deepEqual(at("nightly", { branch: "main" }), STABLE, "no nightly tag");
	assert.equal(at("nightly", { nightly: { sha: "short" } }).ref, "v26.12", "a malformed one");
	assert.deepEqual(at("v27.1b1"), BETA);
	assert.deepEqual(at("v26.12"), STABLE);
	for (const ref of ["v26.11", "main", "feature/x", SHA]) assert.deepEqual(at(ref), { channel: "link", ref, name: ref });
});

test("an update stays on the channel of the radio's build", () => {
	const at = (running, more = {}) => resolveChannel({ site: ALL, boardReleases: RELS, running, ...more });
	assert.deepEqual(at({ release: "v26.11" }), STABLE);
	assert.deepEqual(at({ release: "v26.12b2" }), BETA);
	assert.deepEqual(at({ release: "v27.1b1" }), BETA, "the newest beta itself");
	assert.deepEqual(at({ release: "v26.12b2" }, { site: { ...ALL, beta: "" } }), STABLE, "the final of its beta");
	assert.deepEqual(at({ release: "v27.1b1" }, { boardReleases: [] }), BETA, "before the first release");
	assert.deepEqual(at({ git_time: `${CUT}` }), { ...STABLE, ask: "either" }, "main before the release was cut, or an earlier nightly");
	assert.deepEqual(at({ git_time: `${CUT}` }, { site: { ...ALL, nightly: null } }), STABLE);
	assert.deepEqual(at({ git_time: `${CUT}` }, { boardReleases: [] }), { channel: "dev", ref: "main", name: "main", ask: "either" }, "a radio with no release");
	assert.deepEqual(at({ git: SHA.slice(0, 8), git_time: `${NIGHT}` }, { boardReleases: [] }), NIGHTLY_BUILD, "the nightly itself");
	// never an older build without asking
	assert.deepEqual(at({ git_time: `${NIGHT + DAY}` }), { ...STABLE, ask: "none" }, "main after the nightly");
	assert.deepEqual(at({ release: "v27.1b2" }), { ...STABLE, ask: "none" }, "a beta newer than the site's");
	assert.deepEqual(at({ release: "v27.1b1" }, { site: { ...ALL, beta: "" } }), { ...STABLE, ask: "none" }, "its beta withdrawn");
	assert.deepEqual(at({ release: "v27.1" }), { ...STABLE, ask: "none" });
	assert.deepEqual(at({ release: "v27.1b1", git_time: `${CUT}` }, { site: { ...ALL, beta: "" } }), { ...STABLE, ask: "none" }, "even with a newer nightly listed");
	for (const beta of ["", "v26.12b1"]) assert.deepEqual(at({ release: "v26.12b2" }, { site: { ...ALL, beta }, boardReleases: [] }), { channel: "dev", ref: "main", name: "main", ask: "none" }, "a beta radio with no release");
	// the loader of an interrupted install: the build is unknown
	assert.deepEqual(at({ left: true }), { ...STABLE, ask: "unknown" });
	assert.deepEqual(at({ left: true }, { site: { release: "v26.12" } }), STABLE, "nothing to pick from");
	assert.deepEqual(at({ release: "v27.1b1" }, { site: { ...ALL, nightly: null }, versionRef: "nightly" }), BETA, "a link to a nightly that is gone");
	assert.deepEqual(at({ git_time: `${CUT + DAY}` }), NIGHTLY_BUILD, "main after the cut, though older than the release's last fix");
	assert.deepEqual(at({ git_time: `${CUT + DAY}` }, { site: { release: "v26.12" } }), { ...STABLE, ask: "none" }, "no nightly");
	assert.deepEqual(at({}), STABLE, "a build that doesn't say");
	assert.deepEqual(at({ release: "v26.12b2" }, { versionRef: "stable" }), STABLE, "Stable picked by name");
	assert.equal(at({ git_time: `${CUT + DAY}` }, { versionRef: "main" }).ref, "main", "a link wins");
});

test("the choice lists the default first", () => {
	const names = (...a) => channelChoices(...a).map((c) => [c.channel, c.version]);
	assert.deepEqual(names(ALL, RELS), [["stable", "stable"], ["beta", "v27.1b1"], ["nightly", "nightly"]]);
	assert.deepEqual(names(ALL), names(ALL, RELS), "before a radio is picked");
	assert.deepEqual(names(ALL, []), [["dev", "stable"], ["beta", "v27.1b1"], ["nightly", "nightly"]]);
	assert.deepEqual(names({ beta: "v26.12b1" }), [["dev", "stable"], ["beta", "v26.12b1"]], "the first beta");
	assert.deepEqual(names({ release: "v26.12" }), [["stable", "stable"]]);
	assert.deepEqual(names({}), [["dev", "stable"]]);
	// each choice resolves to itself
	for (const rels of [RELS, []]) for (const c of channelChoices(ALL, rels))
		assert.equal(resolveChannel({ versionRef: c.version, site: ALL, boardReleases: rels }).channel, c.channel);
	assert.equal(channelLink("https://radiofoundry.org/flash/?reporting=0#radio=x", "nightly"), "/flash/?reporting=0&version=nightly#radio=x");
});

test("the editor offers what the installer's update would take, when that is newer", () => {
	const offer = (release, time, site = ALL) => { const o = channelOffer(site, RELS, "board-a", release, time); return o && [o.channel, o.version]; };
	assert.deepEqual(offer("v26.11"), ["stable", "v26.12"]);
	assert.equal(offer("v26.12"), null);
	assert.deepEqual(offer("v26.12b1"), ["beta", "v27.1b1"]);
	assert.equal(offer("v27.1b1"), null);
	assert.deepEqual(offer("", CUT - DAY), ["stable", "v26.12"]);
	assert.deepEqual(offer("", CUT + DAY), ["nightly", "nightly"]);
	assert.equal(offer("", NIGHT), null, "the nightly itself");
	assert.equal(offer("", CUT + DAY, {}), null, "no nightly");
	assert.equal(channelOffer(ALL, RELS, "board-b", "", CUT).channel, "nightly", "a radio with no release");
	assert.equal(channelOffer(ALL, RELS, "board-b", "", NIGHT), null);
	assert.equal(offer("v27.1b2"), null, "nothing older");
	assert.equal(offer("", 0), null, "a build that says nothing");
});

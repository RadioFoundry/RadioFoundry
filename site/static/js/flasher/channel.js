// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The firmware channels (docs/dev/web-flasher.md, Channels): which build an install or an update gets, and the choice
// the page shows. site.json names them (site/cloudflare-build.sh):
//   stable    the radio's newest release (releases.json): the default
//   beta      a pre-release newer than the release (site.beta): ?version=<its tag>
//   nightly   the commit of the git tag `nightly` (site.nightly): ?version=nightly
//   dev       main, or a preview's own branch: the default of a radio with no release
//   link      any other ?version= (main, a branch, a commit, an older tag): built as asked, never listed

import { defaultRef, newer, refShort, releaseKey, updateFor } from "./version.js";

export const NIGHTLY = "nightly";
// The default by name, so an update can leave the radio's own Beta or Nightly
export const STABLE = "stable";

const nightlyOf = (site) => (/^[0-9a-f]{40}$/.test(site?.nightly?.sha || "") ? site.nightly : null);
const seconds = (iso) => Math.floor((Date.parse(iso || "") || 0) / 1000);

// The commit time up to which a release has all of main: where its branch left main (cut), or its own commit's
export const releaseTime = (r) => Number(r?.cut || r?.git_time) || 0;

function newestRelease(boardReleases) {
	let best = null;
	for (const r of boardReleases || [])
		if (releaseKey(r.version) && (!best || newer(releaseKey(r.version), releaseKey(best.version)))) best = r;
	return best;
}

const stableOf = (site, boardReleases) => (boardReleases ? newestRelease(boardReleases)?.version : site.release) || null;

// What the site offers a radio, the default first: [{channel, ref, name, version, has}]. ref: what the build service is
// asked for; name: what the page calls it (the nightly's is its date); version: the ?version= that picks it.
// has(running): whether it has everything the radio's build (VERSION release, git_time) has, so that installing it takes
// nothing away: releases compare by name, any other build by commit time
function offers(site, boardReleases) {
	const nightly = nightlyOf(site), stable = stableOf(site, boardReleases), time = releaseTime(newestRelease(boardReleases));
	const notNewer = (running, name) => !newer(releaseKey(running.release), releaseKey(name));
	const by = (running, t) => !t || !(Number(running.git_time) > t);
	const out = [stable
		? { channel: "stable", ref: stable, name: stable, version: STABLE, has: (r) => (releaseKey(r.release) ? notNewer(r, stable) : by(r, time)) }
		: { channel: "dev", ref: defaultRef(site.branch), name: defaultRef(site.branch), version: STABLE, has: (r) => !releaseKey(r.release) }];
	if (releaseKey(site.beta)) out.push({ channel: "beta", ref: site.beta, name: site.beta, version: site.beta, has: (r) => notNewer(r, site.beta) });
	if (nightly) out.push({ channel: "nightly", ref: nightly.sha, name: (nightly.date || "").slice(0, 10) || refShort(nightly.sha), version: NIGHTLY,
		has: (r) => by(r, seconds(nightly.date)) });
	return out;
}

const sameCommit = (sha, git) => /^[0-9a-f]{7,40}$/.test(git || "") && sha.startsWith(git);

// The build to make: {channel, ref, name}, and ask when the page must have one picked first (ref is then the default's).
// versionRef: the version picked or linked to, or null; a nightly link counts as none when the site has no nightly.
// boardReleases: the radio's releases.json entries, null before one is picked (the site's release counts).
// running: VERSION {release, git, git_time} of the radio an update starts from, or {left: true} when only the loader of
// an interrupted install answers. The rule for an update: of the channels the build can be from, the one offered that
// takes nothing away from the radio. A final release is from Stable; a pre-release from Beta, which ends in Stable; any
// other build from Nightly or the default, and nothing on the radio says which. So the page asks when
//   either    both would do
//   none      none would: each is older than the radio's build, or lacks what a release on the radio has
//   unknown   the radio can't say its build, and there is a choice
export function resolveChannel({ versionRef = null, site = {}, boardReleases = null, running = null } = {}) {
	const all = offers(site, boardReleases), base = all[0];
	const beta = all.find((o) => o.channel === "beta"), nightly = all.find((o) => o.channel === "nightly");
	const build = ({ channel, ref, name }, ask) => ({ channel, ref, name, ...(ask ? { ask } : {}) });
	const wanted = versionRef === NIGHTLY && !nightly ? null : versionRef;
	if (wanted) {
		const o = all.find((x) => x.version === wanted || (x.channel !== "dev" && x.channel !== "nightly" && x.ref === wanted));
		return build(o || { channel: "link", ref: wanted, name: wanted });
	}
	if (!running) return build(base);
	if (running.left) return build(base, all.length > 1 && "unknown");
	const now = releaseKey(running.release);
	if (!now && nightly && sameCommit(nightly.ref, running.git)) return build(nightly);
	const from = now ? [now[3] === 0 && beta, base] : [base, Number(running.git_time) > 0 && nightly];
	const fit = from.filter((o) => o && o.has(running));
	if (!fit.length) return build(base, "none");
	return !now && fit.length > 1 ? build(base, "either") : build(fit[0]);
}

// The channels to pick from: [{channel, name, version}], the default first. boardReleases as in resolveChannel
export const channelChoices = (site = {}, boardReleases = null) =>
	offers(site, boardReleases).map(({ channel, name, version }) => ({ channel, name, version }));

// A choice's address: this page with its ?version= (null: without)
export function channelLink(href, version) {
	const u = new URL(href);
	if (version) u.searchParams.set("version", version);
	else u.searchParams.delete("version");
	return u.pathname + u.search + u.hash;
}

// What the Codeplug Editor offers a radio after a read, when it is newer than the radio's build, by the rule of the
// installer's update (resolveChannel): {channel, version, ...}, a releases.json entry for a release; else null. Where the
// installer asks between two, it names the release if that is newer
export function channelOffer(site, releases, board, running, gitTime = 0) {
	const c = resolveChannel({ site: site || {}, boardReleases: (releases || []).filter((r) => r.board === board), running: { release: running, git_time: gitTime } });
	if (c.ask === "none") return null;
	if (c.channel === "beta") return newer(releaseKey(c.ref), releaseKey(running)) ? { channel: "beta", version: c.ref } : null;
	const rel = c.channel === "nightly" ? null : updateFor(releases, board, running, gitTime);
	if (rel) return { ...rel, channel: "stable" };
	const t = c.channel === "nightly" || c.ask === "either" ? seconds(site.nightly.date) : 0;
	return t > gitTime ? { channel: "nightly", version: NIGHTLY, git_time: t } : null;
}

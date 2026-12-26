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

// Whether a build that isn't a release has commits the radio's newest release lacks
const pastRelease = (gitTime, release) => releaseTime(release) > 0 && Number(gitTime) > releaseTime(release);

// The build to make: {channel, ref, name}. ref: what the build service is asked for; name: what the page calls it (the
// nightly's is its date). versionRef: the page's ?version=, or null; a nightly link gives the default when the site has
// no nightly. boardReleases: the radio's releases.json entries, null before one is picked (the site's release counts).
// running: VERSION {release, git_time} of the radio an update starts from, which stays on its channel: a beta gets the
// beta, a build from main after the release was cut gets the nightly, which has what the radio has and the release lacks
export function resolveChannel({ versionRef = null, site = {}, boardReleases = null, running = null } = {}) {
	const nightly = nightlyOf(site), release = newestRelease(boardReleases), stable = stableOf(site, boardReleases);
	const asNightly = () => ({ channel: "nightly", ref: nightly.sha, name: (nightly.date || "").slice(0, 10) || refShort(nightly.sha) });
	const tag = (channel, name) => ({ channel, ref: name, name });
	if (versionRef === NIGHTLY && nightly) return asNightly();
	if (versionRef && versionRef !== STABLE && versionRef !== NIGHTLY) {
		if (versionRef === site.beta) return tag("beta", versionRef);
		return tag(versionRef === stable ? "stable" : "link", versionRef);
	}
	if (running && !versionRef) {
		const now = releaseKey(running.release), beta = releaseKey(site.beta);
		if (now?.[3] === 0 && beta && !newer(now, beta)) return tag("beta", site.beta);
		if (!now && nightly && pastRelease(running.git_time, release)) return asNightly();
	}
	return stable ? tag("stable", stable) : tag("dev", defaultRef(site.branch));
}

// The channels to pick from: [{channel, name, version}], version the ?version= that picks it. [] when there is only the
// default. boardReleases as in resolveChannel
export function channelChoices(site = {}, boardReleases = null) {
	const nightly = nightlyOf(site);
	const stable = stableOf(site, boardReleases);
	const out = [stable ? { channel: "stable", name: stable, version: STABLE } : { channel: "dev", name: defaultRef(site.branch), version: STABLE }];
	if (releaseKey(site.beta)) out.push({ channel: "beta", name: site.beta, version: site.beta });
	if (nightly) out.push({ channel: "nightly", name: (nightly.date || "").slice(0, 10) || refShort(nightly.sha), version: NIGHTLY });
	return out.length > 1 ? out : [];
}

// A choice's address: this page with its ?version= (null: without)
export function channelLink(href, version) {
	const u = new URL(href);
	if (version) u.searchParams.set("version", version);
	else u.searchParams.delete("version");
	return u.pathname + u.search + u.hash;
}

// What the Codeplug Editor offers a radio after a read, on the channel the installer's update then takes
// (resolveChannel): {channel, version, ...}, a releases.json entry for a release; null when nothing newer is out
export function channelOffer(site, releases, board, running, gitTime = 0) {
	const rel = updateFor(releases, board, running, gitTime);
	const now = releaseKey(running), beta = releaseKey(site?.beta);
	if (now?.[3] === 0 && beta && newer(beta, now)) return { channel: "beta", version: site.beta };
	if (rel) return { ...rel, channel: "stable" };
	const nightly = nightlyOf(site), t = seconds(nightly?.date);
	const release = newestRelease((releases || []).filter((r) => r.board === board));
	if (!now && nightly && t > gitTime && pastRelease(gitTime, release)) return { channel: "nightly", version: NIGHTLY, git_time: t };
	return null;
}

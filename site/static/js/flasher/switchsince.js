// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// When each feature switch came into the tree. A radio's off= names only the switches its build knew, so a switch that
// is neither on nor in off= is one newer than the build, not one the build has on. The build service's record of the
// build or the release it came from says which; for a build with neither, this table and the build's git_time do.
//
// Only builds from before the first release need it: a release lists every switch it knew. A switch missing here
// counts as newer than every build, unless the radio names it, so each new switch needs its entry (a host test checks
// it). No DOM here, so the host tests check it.

import { startKnownAt } from "./langsuggest.js";

// [merge on main (Unix seconds), switches]; 0: before the first firmware that said off= (#283). The start-language
// switches are in langsuggest.js START_SINCE
const SINCE = [
	[0, "FM,SUBTONE,DMR,DMR_PRIVACY,DMR_GPS,DMR_SMS,DMR_TMS,DMR_ARS,DMR_LRRP,DMR_EMERGENCY,DMR_ROAMING,DMR_IP_GATEWAY,"
		+ "ZONE_SHARE,DMR_UDP_COMPRESS,NET_TCP,NET_KISS,NET_HTTP,NET_WEBCTL,NET_RIGCTL,NET_APRSIS,NET_USRP,MDNS,TFTP,"
		+ "TFTP_IDDB,IDDB_COMPACT,DMR_CONTROL_STATION,SNMP,SFR,TASK_STACKS,USB,HOSTLINK,USB_NETWORK,NET_PPP,HOTSPOT,"
		+ "HOTSPOT_SPLIT,DEBUGLINK,CPS_OPENFW,CPS_FAST,VFO,DIAG,FONT_XL,FONT_AA,FONT_BIG,UI_COLOR,UI_SETTINGS,SCAN,"
		+ "DUAL_WATCH,BEEP,FM_TX_TONES,DTMF,VOX,REF_TRIM,VIBRATE,GPS,STUB_ENTRY,NAND_STORAGE,CRASH_LOG,CRASH_SCREEN,"
		+ "FAULT_TRACE,AM_RX,BCAST_FM,APRS,APRS_RX,APRS_IGATE,GPS_SKY,KEY_ASSIGN,CHANNEL_LIST,CHANNEL_EDIT,ZONE_EDIT,"
		+ "CONTACT_EDIT"],
	[1793469559, "LANG_ES,LANG_IT"],
	[1794367496, "RX_EXT"],
	[1794442869, "APRS_AFSK"],
	[1794446428, "LANG_ZH"],
	[1794540589, "USB_SERIAL_REQUEST"],
	[1794881988, "LANG_FR"],
	[1794887415, "DMR_TRUNK,DMR_TRUNK_TX,DMR_TRUNK_SUPL,DMR_TRUNK_GW,VOICE_CAPTURE"],
	[1794895231, "P25,P25_TRUNK,NXDN"],
	[1795039992, "SIG_TONES"],
	[1795182314, "NXDN_SCRAMBLER"],
	[1795226986, "SUPPORT_INFO"],
	[1795277708, "SATELLITE_TLE"],
	[1795323918, "CJK_GLYPHS"],
	[1795460811, "DMR_AES"],
	[1795642953, "DEBUGLINK_DMRIP"],
	[1796791384, "DEBUG_MEM"],
	[1796994518, "P25_PHASE2"],
	[1797093734, "SPEAKER_SELECT"],
	[1797296435, "BENCH_DIAG"],
	[1797341938, "AIR_RX_ADAPT"],
	[1797345979, "YSF"],
	[1797711094, "BT,BT_AUDIO,BT_HOSTLINK,BT01"],
	[1797818391, "FOTA,FOTA_UNSIGNED"],
	[1797986058, "LANG_PT"],
];

// A radio's variant (its id, and on: its switches today) as it was at gitTime. changes: what joined or left the board's
// variants, newest first (radios.json switches.variants, board.toml)
export function variantThen(id, on, changes, gitTime) {
	const then = new Set(on);
	for (const { at, ids, joined = [], left = [] } of changes || []) {
		if (!(Number(gitTime) < at) || !ids.includes(id)) continue;
		for (const n of joined) then.delete(n);
		for (const n of left) then.add(n);
	}
	return [...then];
}

// Whether the table (or START_SINCE) says when a switch came
export const hasTime = (name) => knownAt([name], Infinity).has(name);

// Whether a board could have a switch in a build made at gitTime. times: from when it could, until when, from when again,
// and so on (radios.json switches.since, board.toml); no times, or no time of the build: yes
export function couldHave(times, gitTime) {
	const at = Number(gitTime) || 0;
	return !at || !times || times.filter((t) => t <= at).length % 2 === 1;
}

// The switches of names a build made at gitTime (VERSION git_time) knew; null when the build doesn't say its time.
// since: the switches its board couldn't always have, with the times (couldHave): off= never names one the board can't
// have, so it would read as on
export function knownAt(names, gitTime, since = {}) {
	const at = Number(gitTime) || 0;
	if (!at) return null;
	const had = new Set(SINCE.filter(([came]) => came <= at).flatMap(([, list]) => list.split(",")));
	return new Set(names.filter((n) => (had.has(n) || startKnownAt(n, at)) && couldHave(since[n], at)));
}

// The switches features= named only later than they came into the tree, with the build time from which it does: missing
// from an older build's features=, one of these may still be on
const NAMED_SINCE = {
	CHANNEL_LIST: 1794113386, UI_SETTINGS: 1794113386, GPS: 1794442869, KEY_ASSIGN: 1796791384, NET_WEBCTL: 1796791384,
	BT_HOSTLINK: 1797911185,
};
export const namedAt = (name, gitTime) => !NAMED_SINCE[name] || Number(gitTime) >= NAMED_SINCE[name];

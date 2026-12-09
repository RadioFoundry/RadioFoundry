// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DMR encrypted-channel mode module of the Codeplug Editor (docs/spec/channel-modes.md): kind 5 and system type 5.
// The keys are the system's traffic keys, AES-256 (algorithm 0x25, 32 octets), AES-128 (0x24, 16 octets) or ARC4
// (0x21, 5 octets), on the shared
// traffic-key model in channelmodes.js. A channel names a key ID; its algorithm is that key's.
import { grow, hex, unhex } from "./modebytes.js";

export const AES_KIND = 5, AES_ALG = 0x25, AES_KEY_BYTES = 32;
export const AES128_ALG = 0x24, AES128_KEY_BYTES = 16, ARC4_ALG = 0x21, ARC4_KEY_BYTES = 5;
const KEY_BYTES = { [AES_ALG]: AES_KEY_BYTES, [AES128_ALG]: AES128_KEY_BYTES, [ARC4_ALG]: ARC4_KEY_BYTES };
const ALG_LABEL = { [AES128_ALG]: "AES-128", [ARC4_ALG]: "ARC4" };
const keyBytes = (alg) => KEY_BYTES[alg ?? AES_ALG];

// A fresh key from the browser's CSPRNG: typed keys tend to be weak
export function randomAesKey(rng = globalThis.crypto, bytes = AES_KEY_BYTES) {
	return hex(rng.getRandomValues(new Uint8Array(bytes)));
}

// The algorithm a channel's tag names: its key's, from the system's traffic keys (AES-256 when it has none)
const channelAlg = (c, p) => c?.system?.trafficKeys?.find((k) => k.id === p?.id)?.alg ?? p?.alg ?? AES_ALG;

export const aesKind = {
	id: AES_KIND, feature: "DMR_AES", systemType: AES_KIND, contacts: true, ownFreqs: true, defaultTx: true,
	recordFields: ["contact", "rxList", "dmrId", "colorCode", "timeslot", "dmo", "noBeep", "aliasTs1", "aliasTs2"],
	flags: {}, newParams: () => ({ id: null }),
	decode: (v) => (v?.length >= 2 && KEY_BYTES[v[0]] ? { id: v[1], alg: v[0] } : { id: null }),
	encode: (p, prev) => {
		const v = grow(prev, 2);
		v.set([p.id == null ? 0 : p.alg ?? AES_ALG, p.id ?? 0]);
		return v;
	},
	// what the tag is written from: the params with the algorithm of the key they name
	effectiveParams: (c) => (c.params?.id == null ? { id: null } : { id: c.params.id, alg: channelAlg(c, c.params) }),
	// the keys are the system's, picked in the same form: the list follows it (dynamic)
	fields: () => [{ key: "id", label: "editor.aes.id", type: "select", dynamic: true, options: (r) => {
		const keys = new Map((r?.system?.trafficKeys ?? []).map((k) => [k.id, k.alg ?? AES_ALG]));
		if (r?.params?.id != null && !keys.has(r.params.id)) keys.set(r.params.id, r.params.alg ?? AES_ALG);
		return [[null, "editor.none"], ...[...keys].sort((a, b) => a[0] - b[0])
			.map(([id, alg]) => [id, ALG_LABEL[alg] ? `${id} (${ALG_LABEL[alg]})` : String(id)])];
	} }],
	// a key picked: the channel transmits encrypted (None: no encryption at all)
	encryptsTx: (c, p) => p?.id != null,
	validate(c, p, problem) {
		if (!c.system?.trafficKeys?.some((k) => k.id === p.id)) problem.warn("system", "mode_no_secret");
	},
};

export const aesSystem = {
	id: AES_KIND, feature: "DMR_AES", idLen: 1, conventional: true, defaultTx: true,
	sharingHelp: "editor.aes.sharing_help",
	newFields: () => ({ network: 1 }), decode: (v) => ({ network: v?.[0] ?? 1 }),
	encode: (p, prev) => { const v = grow(prev, 1); v[0] = p.network; return v; },
	identity: (p) => String(p.network), classes: [], ownedKeys: () => [], validate() {},
	fields: () => [{ key: "network", label: "editor.aes.network", type: "int", min: 0, max: 255 }],
	// Record: system, algorithm, key ID (u16, the PI header's 8 bits), flags, the key bytes (32 AES-256, 16 AES-128,
	// 5 ARC4). Key
	// IDs are unique in a system whatever the algorithm: a channel names a key by its ID
	traffic: {
		max: 256,
		labels: { title: "editor.aes.keys", add: "editor.aes.add", show: "editor.aes.show_keys" },
		columns: [
			{ key: "id", label: "editor.aes.id", type: "int", min: 0, max: 255 },
			{ key: "alg", label: "editor.aes.alg", type: "select", options: () => [[AES_ALG, "AES-256"], [AES128_ALG, "AES-128"], [ARC4_ALG, "ARC4 (Enhanced Privacy)"]] },
			{ key: "key", label: "editor.aes.key", type: "hexbytes", bytes: (r) => keyBytes(r?.alg), secret: true,
				generate: (r) => randomAesKey(globalThis.crypto, keyBytes(r?.alg)) },
		],
		decode(v) {
			if (v[3] !== 0 || v.length !== 5 + (KEY_BYTES[v[1]] ?? -1)) return null;
			return { id: v[2], alg: v[1], key: hex(v.subarray(5)), flags: v[4] };
		},
		encode(system, { id, alg = AES_ALG, key, flags = 0 }) {
			const bytes = unhex(key);
			if (!KEY_BYTES[alg] || bytes?.length !== KEY_BYTES[alg] || !Number.isInteger(id) || id < 0 || id > 255)
				throw new Error("Invalid DMR traffic key");
			const v = new Uint8Array(5 + bytes.length);
			v.set([system, alg, id, 0, flags]);
			v.set(bytes, 5);
			return v;
		},
	},
};

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Zone areas in the existing settings extension (docs/spec/location-scan.md).
import { decodeArea, getValue, setValue, putArea } from "./kv.js";

export const ZONE_LOCATION_KEY = 0x1F00;
const COUNT = 68;
export function validLocation(location) {
	if (location?.always === true) return true;
	return location && ["south", "west", "north", "east"].every((k) => Number.isFinite(location[k])) &&
		location.south >= -90 && location.north <= 90 && location.south <= location.north &&
		location.west >= -180 && location.west <= 180 && location.east >= -180 && location.east <= 180;
}
export function locationValue(location) {
	if (!validLocation(location)) throw new RangeError("Invalid zone location");
	const b = new Uint8Array(18), v = new DataView(b.buffer);
	b[0] = 1; b[1] = location.always === true ? 1 : 2;
	if (b[1] === 2) ["south", "west", "north", "east"].forEach((k, i) => v.setInt32(2 + 4 * i, Math.round(location[k] * 1e7), true));
	return b;
}
export function readLocations(zones, bytes) {
	const { entries } = decodeArea(bytes);
	for (const z of zones) {
		const raw = getValue(entries, ZONE_LOCATION_KEY + z.slot);
		z.locationRaw = raw;
		if (!raw || raw.length !== 18 || raw[0] !== 1) continue;
		const v = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
		const location = raw[1] === 1 ? { always: true } : raw[1] === 2 ?
			Object.fromEntries(["south", "west", "north", "east"].map((k, i) => [k, v.getInt32(2 + i * 4, true) / 1e7])) : null;
		if (validLocation(location)) z.location = location;
	}
}
export function writeLocations(zones, bytes) {
	const area = decodeArea(bytes);
	let entries = area.entries;
	for (let slot = 0; slot < COUNT; slot++) {
		const z = zones[slot];
		const value = z?.location ? locationValue(z.location) : z?.location === null ? null : z?.locationRaw;
		entries = value ? setValue(entries, ZONE_LOCATION_KEY + slot, value) :
			entries.filter((e) => e.key !== ZONE_LOCATION_KEY + slot);
	}
	// An untouched file without extensions must round-trip byte for byte.
	if (!area.entries.some((e) => e.key >= ZONE_LOCATION_KEY && e.key < ZONE_LOCATION_KEY + COUNT) &&
	    !zones.some((z) => z.location || z.locationRaw)) return;
	if (area.state === "bad") throw new RangeError("Damaged codeplug settings area");
	if (!putArea(bytes, entries)) throw new RangeError("Newer codeplug settings area");
}

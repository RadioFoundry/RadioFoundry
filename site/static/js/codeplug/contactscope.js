// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A contact's scope (docs/spec/codeplug-native.md 2.1): the modes it is for, or one system, in two bytes of the record.
// In the editing model contact.scope is null (every mode), a set of modes (1-7, bits below) or the system object, so a
// system scope follows its system when it is renumbered or deleted. The stored bytes are core/codeplug/codeplug.c's.

import { crc32 } from "../flasher/bytes.js";

export const SCOPE = { dmr: 1, p25: 2, nxdn: 4, all: 7, system: 0x40, systems: 184 };
const SYSTEM_MODES = { 1: SCOPE.dmr, 3: SCOPE.p25, 4: SCOPE.nxdn, 5: SCOPE.dmr };

// The modes of a system type: all of them for a type not listed, whose mode isn't known
export const typeModes = (type) => SYSTEM_MODES[type] ?? SCOPE.all;

// The check byte of a record: over the ID, call type and scope as stored
export const scopeCheck = (r) => crc32(r.subarray(0x10, 0x16)) & 0xFF;

// The scope byte of a record whose check holds, 0 otherwise. Whether its system exists is modelScope()'s question
export function readScope(r) {
	const s = r[0x15];
	const known = (s >= 1 && s <= SCOPE.all) || (s >= SCOPE.system && s < SCOPE.system + SCOPE.systems);
	return known && r[0x16] === scopeCheck(r) ? s : 0;
}

// A scope byte as the model holds it; null when it names no system there
export function modelScope(value, systems) {
	if (value < SCOPE.system) return value || null;
	return systems.find((s) => s.number === value - SCOPE.system + 1) ?? null;
}

// A model scope as {value: the byte it stands for (0: none), modes: those it is for}. A system numbered too high to be
// a scope stands for its mode
export function scopeValue(scope, systems) {
	if (typeof scope === "number" && scope >= 1 && scope <= SCOPE.all) return { value: scope, modes: scope };
	if (!scope || !systems.includes(scope)) return { value: 0, modes: SCOPE.all };
	const modes = typeModes(scope.type);
	const n = scope.number - 1;
	return { value: n < SCOPE.systems ? SCOPE.system + n : modes, modes };
}

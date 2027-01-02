# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""USRP voice frame encoding used by the RadioFoundry USB network audio path."""

from __future__ import annotations

import struct


SAMPLES = 160
SAMPLE_RATE = 8000
FRAME_MS = 20
HEADER = struct.Struct(">4sIIIIIII")
PCM = struct.Struct("<160h")
FRAME_SIZE = HEADER.size + PCM.size
VOICE_TYPE = 0


def pack_frame(sequence: int, keyup: bool, samples: tuple[int, ...] | list[int] | None = None) -> bytes:
	if samples is None:
		samples = [0] * SAMPLES
	if len(samples) != SAMPLES:
		raise ValueError(f"USRP PCM frame must contain {SAMPLES} samples")
	return HEADER.pack(b"USRP", sequence & 0xFFFFFFFF, 0, int(keyup), 0, VOICE_TYPE, 0, 0) + PCM.pack(*samples)


def parse_frame(data: bytes) -> tuple[int, bool, tuple[int, ...]] | None:
	if len(data) != FRAME_SIZE or data[:4] != b"USRP":
		return None
	_, sequence, _, keyup, _, frame_type, _, _ = HEADER.unpack_from(data)
	if frame_type != VOICE_TYPE:
		return None
	return sequence, bool(keyup), PCM.unpack_from(data, HEADER.size)

# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""MMDVM frame start and command numbers, named as in core/hotspot/mmdvm.h without the MMDVM_ prefix. Every host tool
and test takes them from here; tools/check_protocol_ids.py checks them against the header."""

FRAME_START = 0xE0
GET_VERSION, GET_STATUS, SET_CONFIG, SET_MODE, SET_FREQ = 0x00, 0x01, 0x02, 0x03, 0x04
CAL_DATA, RSSI_DATA, SEND_CWID = 0x08, 0x09, 0x0A
DSTAR_HEADER, DSTAR_EOT = 0x10, 0x13
DMR_DATA1, DMR_LOST1, DMR_DATA2, DMR_LOST2 = 0x18, 0x19, 0x1A, 0x1B
DMR_SHORTLC, DMR_START, DMR_ABORT = 0x1C, 0x1D, 0x1E
YSF_DATA, P25_HDR, NXDN_DATA, POCSAG_DATA = 0x20, 0x30, 0x40, 0x50
FM_PARAMS1, FM_PARAMS2, FM_PARAMS3, FM_PARAMS4 = 0x60, 0x61, 0x62, 0x63
ACK, NAK = 0x70, 0x7F
SERIAL, TRANSPARENT, QSO_INFO = 0x80, 0x90, 0x91
DEBUG1 = 0xF1
RFOUNDRY_SFR_DEBUG = 0xD5          # ours: the SFR's on-air debug switches
RFOUNDRY_SPLIT = 0xD6              # ours: split duplex (docs/spec/split-duplex.md)

# A number no command has, for the tests of an unknown command (the check makes sure it stays unused)
UNUSED_COMMAND = 0xD7

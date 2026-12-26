<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Location-based zone scanning

## 1. Selection

`CONFIG_SCAN_LOCATION` requires `CONFIG_SCAN` and `CONFIG_GPS`. **Settings > Location > Scan by location**
selects the zones used by a channel scan. It is off by default and is stored in `settings_t.rs_flags` bit 6.
Changing this option stops the current zone scan and restores its starting channel. VFO scans and dual watch
keep their existing behavior.

The radio reads `position_gps()` at most once per second. Only a fresh, valid board GPS fix counts; host and
fixed positions do not. The position service rejects stale fixes after 60 seconds and clears invalid fixes.
With a fix, the selection is every zone whose box contains it, plus every zone marked always. Untagged zones
are excluded. Without a fix, the last selection stays, including an empty selection. Before the first fix,
the scan uses the user's starting zone. A restart or a replaced codeplug discards the remembered selection.

A box includes its edges. Entry uses the exact box; exit expands each edge by 0.02 degrees (about 2.2 km of
latitude). This angular hysteresis needs no trigonometry and prevents repeated zone changes from GPS jitter.
Longitude hysteresis covers a shorter ground distance toward the poles. A west edge greater than its east
edge crosses the date line. Bounds must be finite, south <= north, latitude within -90..90, and longitude
within -180..180.

The scan visits zones in codeplug order and channels in zone order, without flattening them into one zone.
The combined selection can therefore exceed 80 channels. Channel scan-skip and receiver band checks still apply.
A nuisance deletion excludes that channel number across the selection until the scan stops. The single-zone
priority revisit option does not change the location scan order. Cancel restores the starting zone and channel.
When no selected zone has a usable channel, scanning waits silently and resumes when one becomes available.
A zone removed by a new fix is left on the next scan service poll; a call does not pin an excluded zone.

## 2. Codeplug extension

Stock zone records and bitmaps do not change. Locations use the existing
[codeplug settings area](codeplug-settings.md), with key `0x1F00 + physical slot`, for slots 0..67.
Each record is 18 bytes:

| Offset | Bytes | Meaning |
|---|---|---|
| 0 | 1 | Version, 1 |
| 1 | 1 | 1: always; 2: bounding box |
| 2 | 4 | South latitude |
| 6 | 4 | West longitude |
| 10 | 4 | North latitude |
| 14 | 4 | East longitude |

Coordinates are signed little-endian integers in degrees times 10^7. Always records write zero coordinates.
Absent, malformed and unknown-version records do not select a zone. The sector's existing CRC protects the records.
Tools retain unrelated keys, refuse newer sectors and report insufficient space. A new zone clears any old location
at its reused slot. Renaming a zone keeps its area. The editor's model carries the area with the zone when reordered,
copied or exported; deleting a zone removes its entry on encode. Unknown location records round-trip unchanged.

The JavaScript model uses `zone.location = {south, west, north, east}` or `{always: true}`; `null` removes it.
qdmr YAML carries the same object in the zone's `radioFoundry.location` extension. qdmr itself does not program
this extension; use RadioFoundry's encoder and the CPS client's default `radio` region set, which includes it.
The stock-compatible layout is unchanged. Ordinary qdmr zone edits cannot move the extension with reordered
zones: retag the zones with RadioFoundry tooling after such edits.

## 3. Checks

The radio debug view exposes `scan.location_built`, `scan.location`, `scan.location_waiting` and
`scan.location_zones`. The opt-in HIL `test_location_scan_view` checks these fields without changing settings.

`radioFeaturesTest` checks geometry, date-line crossing, hysteresis, malformed records, GPS-driven zone changes,
no-fix fallback, empty-area waiting, always zones and cancel. `uiFlowTest` toggles the menu option.
`site/tests/zone-location.test.mjs` checks round-trip, reordering, YAML, invalid input and the offline CPS command,
including that bytes outside the extension do not change. Hardware acceptance requires a drive across an area
boundary and a GPS outage; host tests do not establish receiver performance on that drive.

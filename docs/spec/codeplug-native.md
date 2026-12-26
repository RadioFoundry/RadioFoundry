<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Native codeplug (draft)

Status: **draft**. Today the radio stores the open-firmware layout (`open-firmware-cps.md` 7), so qdmr and the open-firmware CPS
work unchanged. This page sets out the model the core already uses, which stays when the storage changes, and the
plan for a native format. Nothing in section 4 is built yet.

## 1. Goals

- One editing model for the radio's own menus, the open-firmware CPS shim and a future native CPS protocol.
- Edits on the radio are safe against power cuts (`settings-store.md` 4) and cost one sector rewrite each, not a
  whole-image rewrite.
- The open-firmware layout keeps working for as long as qdmr and the open-firmware CPS are the tools people have.
- The native format carries what the open-firmware one can't: per-channel privacy key slot, more zones, longer names, and
  per-channel features without overloading vendor flag bits.
- Radio-wide state and DMR Basic Privacy slots live in the settings store. Per-system traffic keys live in the
  codeplug settings area ([channel-modes.md](channel-modes.md) 5.4). The editor omits these secrets from exports by
  default, and the owner's last channel stays in the settings store.

## 2. The editing model (built)

`core/codeplug/codeplug.h` is the model. Callers see records and never touch addresses:

| Record | Read | Edit |
|---|---|---|
| channel 1..1024 (`channel_t`) | `codeplug_channel` | `codeplug_set_channel`, `codeplug_delete_channel`, `codeplug_free_channel` |
| zone 0..67 (`zone_t`, up to 80 channels) | `codeplug_zone`, `codeplug_zone_count`, `codeplug_zones_stored` | `codeplug_set_zone`, `codeplug_delete_zone` |
| contact 1..1024 (`contact_t`) | `codeplug_contact`, `codeplug_contact_find`, `codeplug_contact_find_name` (2.1) | `codeplug_set_contact`, `codeplug_delete_contact` |
| RX group list 1..76 (`listen_list_t`) | `codeplug_listen_list` | `codeplug_set_listen_list`, `codeplug_delete_listen_list` |
| radio name, own DMR ID, hang times | `codeplug_radio_name`, `codeplug_dmr_id`, `codeplug_dmr_settings` | `codeplug_set_radio_name`, `codeplug_set_dmr_id` |

Rules:

- **Every call takes `storage_lock`**, so any task may call. An edit costs one journaled sector rewrite (about
  100 ms on the W25Q128). A new record also rewrites its bitmap's sector: the record goes first, then its in-use bit.
- **Fields the model doesn't own are kept.** An edit reads the stored record, changes the bytes the model knows and
  writes it back. Vendor bytes and flags that no field covers survive a radio-side edit.
- **Names.** A name field is the text and then 0xFF padding, one byte a character: ASCII, Latin-1 0xA0-0xFE and the
  fonts' glyph bytes 0x80-0x85 as they are, Chinese as 3-byte UTF-8 ([codeplug-stock-tyt.md](codeplug-stock-tyt.md) 2).
  A name reads back byte for byte, so one a CPS wrote is not rewritten. U+00FF is the byte 0xFF, which ends the field: a
  save writes `?` for it, as the CPS does, and the rest of the name stays.
- **`codeplug_serial()`** goes up on every change. That covers edits and `codeplug_reload()` after the CPS shim
  wrote the image underneath. The radio core polls it and re-reads its zone and channel (`RREQ_RELOAD`). It falls
  back to the saved zone position when the saved channel number is gone. It also forgets the contact names it looked
  up for IDs (a "no name" answer is cached too), so a contact added after its ID was heard or called shows by name.
- **The built-in set.** With no codeplug stored (blank flash, `codeplug=builtin`), the radio has a small built-in
  list of channels, those inside its transmit bands (on a radio that only receives, inside any of its bands). A radio
  with none there has no channels. The first edit *materializes* it: the built-in channels are written as stored
  records, the bitmaps and list counts are cleared, and the edit applies on top. After that the source is
  `open-firmware`.
- **A failed read is not a free slot.** The index (start-up and `codeplug_reload()`) reads each bank's in-use bitmap,
  then every record it marks. A marked record whose frequencies aren't valid BCD is dropped (an erased bank marks
  every slot); the next save in its bank clears its bit in flash. A read that fails, of a bitmap or a record, hides
  what it covers and leaves the bank unknown until the next index. In an unknown bank `codeplug_free_channel` offers
  no slot, `codeplug_set_channel` rewrites only a channel shown, `codeplug_delete_channel` fails, and the built-in
  set isn't materialized. A zone save fails if it would store the virtual zone, or if the stored zone lists a channel
  of such a bank: both were read without the hidden channels. So no save writes a bitmap or a zone that drops
  channels it couldn't see. Start new (the answer to another firmware's codeplug, below) writes every bitmap anyway.
- **Another firmware's codeplug.** A radio that ran another firmware may hold that firmware's own codeplug where the
  open-firmware one goes. Its bytes can pass the per-record checks by chance (an in-use bit set, frequencies that are
  valid BCD), so the radio decides for the whole codeplug at every index (start-up and `codeplug_reload()` after a
  CPS write). It counts good and bad records by the web editor's open-firmware evidence rule
  ([codeplug-stock-tyt.md](codeplug-stock-tyt.md) 2, step 1; the same thresholds, and `site/static/js/codeplug/detect.js`
  is the reference implementation), on the channels, zones and RX group lists only. It leaves out the contacts and the
  general settings: another firmware's contacts left beside a codeplug edited on the radio must not hide it, and the
  checks cost flash. With bad records and fewer than four good ones for each bad one,
  `codeplug_foreign()` is true. The radio then shows no codeplug: the built-in set, `codeplug=builtin`, no zones,
  contacts, RX group lists, DMR ID, radio name or boot text. It never erases it on its own. A CPS write that leaves a
  valid codeplug flips it back on the reload. Editing refuses to write over it (`materialize()` fails); the UI asks
  first. A save on the radio (save to channel, channel or contact edit, zone edit, talk target, DMR ID, radio name,
  quick keys) opens the "Old codeplug" screen (`codeplug-foreign`) and holds the write until it is answered. A
  setting kept as a key of the settings area isn't such a save: it is saved as the radio's own
  ([codeplug-settings.md](codeplug-settings.md) 5.2):

  | Choice | What happens |
  |---|---|
  | Cancel (the default; also Back or leaving the screen) | Nothing is written. Toast "Not saved" |
  | Start new | `codeplug_start_new()`: clears the general settings up to the hang times (radio name, DMR ID and hang times, 0x00E0-0x00F9: 0xFF), the boot text (0xFF), the quick-key slots (0), the 1024 contact records (0xFF, seven sector rewrites) and the codeplug settings area (0xFF, [codeplug-settings.md](codeplug-settings.md) 5.2), then materializes as for a blank flash. The held write then goes on. The codeplug made is a clean one, which the next start-up finds ours |
  | Use anyway | `codeplug_accept(true)` and a reload: nothing is erased and the verdict is off, so the radio shows that codeplug's records. The held write is dropped (it was made against the built-in set); toast "Old codeplug kept: edit again" |

  The acceptance belongs to the codeplug stored when it was given. It is kept in the settings (`cp_flags` bit 0,
  [settings-store.md](settings-store.md)), loaded at start-up before the index. `codeplug_written()`, which the CPS
  shims and the TFTP server call when a write commits, drops it, and so does a commit finished at start-up and a
  factory reset. A zone import from a zone share isn't asked about: it fails without writing. Use anyway on a codeplug
  with no channel that passes the checks shows the built-in set, and the first edit then materializes it, clearing the
  bitmaps, zones and lists. Debug link (`storage` view): `codeplug.foreign`, `codeplug.accepted` and
  `codeplug.evidence=good,bad` (the counts of the last index, with bad set to 0 by Start new).
- **A free channel slot.** `codeplug_set_channel` on a channel number that isn't in use starts from a blank record,
  not from the bytes in the slot. Only an existing channel keeps the bytes the model doesn't own.
- **Zones.** With no zone stored there is one virtual zone, "All channels". The first `codeplug_set_zone(0, ...)`
  replaces it with a stored zone table, using the 80-channel zone layout.
- **Validation.** A channel number out of range or a malformed frequency (0, 1 GHz or more), a zone naming a
  channel that isn't stored, or a list naming a contact index out of range is refused. The caller gets `false` and
  nothing is written. Band limits are checked when the radio tunes, not at storage.

`codeplug_openfw_decode()` and `codeplug_openfw_encode()` expose the 56-byte channel record conversion for the CPS
shim's VFO handling (`cps-protocol.md` 2.3).

### 2.1 Contact scope

A contact can be for some modes or for one system, so the same number can have another name on each. The scope is two
bytes of the 24-byte open-firmware contact record ([open-firmware-cps.md](open-firmware-cps.md) 7.3.5).
`core/codeplug/contact_scope.h` is the interface; `core/codeplug/codeplug.c` alone reads and writes the bytes.

| Offset | Size | Field |
|---|---|---|
| 0x15 | 1 | Scope |
| 0x16 | 1 | Check |

The scope and its check apply to call types (0x14) 0 to 2 only: group, private and all call. A record of another call
type isn't a contact to this reader, and may use the two bytes for something else.

| Scope | Meaning |
|---|---|
| 0x00 | No scope |
| 0x01-0x07 | Modes: bit 0 DMR, bit 1 P25, bit 2 NXDN. 0x07 means the same as no scope, and a writer stores no scope for it |
| 0x08-0x3F | Reserved for more modes |
| 0x40-0xF7 | System n = value - 0x40, 0 to 183 ([channel-modes.md](channel-modes.md) 7) |
| 0xF8-0xFE | Reserved |
| 0xFF | No scope (an erased record) |

A system scope implies the system's own mode:

| System type ([channel-modes.md](channel-modes.md) 4) | Mode |
|---|---|
| 1, 5 | DMR |
| 3 | P25 |
| 4 | NXDN |
| Any other but 0 and 0xFF | Not known: treated as every mode |

A system with a number above 183 can't have contacts of its own.

**Check.** The low byte of `storage_crc32(0, ...)` (the CRC-32 of zlib) over 6 bytes as stored: the ID (0x10-0x13), the
call type (0x14) and the scope (0x15). It ties the scope to its contact: a tool that rebuilds the contact list can leave
the two bytes in the old slot, beside another contact. About 1 in 256 of those passes by chance.

**Reading.** A contact has no scope, so it is for every mode, when the scope byte is 0x00, 0xFF or reserved, the check
doesn't match, or the system doesn't exist: no record at its key, one shorter than a system's header, or one of type 0 or
0xFF. A reader never hides or refuses a contact because of these bytes. It reports a timeslot override whatever the scope.
What the systems are is read in one walk of the settings area, before the first contact read after a change, and kept in
92 bytes of RAM.

**Writing.** `codeplug_set_contact()` compares the contact with the record it replaces:

| Change | The two bytes |
|---|---|
| Name or timeslot only (the ID and call type as stored, the scope as read) | Kept as they are, a pair that doesn't count too: a system that comes back has its contacts again |
| Another ID, call type or scope, or a new contact | The scope and a new check; 0x00, 0x00 when it is none, 0x07, reserved or a system that doesn't exist |

A contact whose scope lacks DMR has no timeslot override, and the writer stores none. A contact added by a shared zone gets
the modes of the channels that use it ([zone-share.md](zone-share.md) 5). Moving a contact moves the whole record. The
radio has no menu that deletes or renumbers a system; whoever does rewrites the scope and check of its contacts, to the
system's mode when it is deleted. A system key removed without that leaves its contacts for every mode.

**The name shown for a call.** The first of these that has a name:

| | Source |
|---|---|
| 1 | The channel's own contact, then its RX group list, whatever their scope |
| 2 | A contact for the channel's system |
| 3 | A contact for the mode |
| 4 | A contact for every mode |
| 5 | A name sent over the air |
| 6 | The ID database, for DMR private calls |
| 7 | The number |

`codeplug_contact_find_name()` finds 2 to 4 in one pass over the table. Among equal ones the lowest slot wins. A contact
for another mode or system never matches. A cached answer is kept with the mode and system it was looked up for.

An emergency alert, a call alert, the result of something sent (a call alert, a radio check, a message) and the station
a banner opens are looked up as DMR, with the system of the channel the radio was on when they came. A stored text
message and a zone share have no system on record, so they are looked up as DMR with none.

A build without `CONFIG_CONTACT_SCOPE` takes the first contact with the number instead of 2 to 4; it reads, keeps and
writes the two bytes as above.

**The scope never changes a call.** It chooses names and filters lists. It has no effect on who a call goes to, its
timeslot, or the calls the radio opens for. Channels, RX group lists and pickers use the contact's index, and
`codeplug_contact()` returns the contact whatever its scope. The searches by number that lead to a call or a channel ignore
the scope:

| Place | Rule |
|---|---|
| Saving a P25 or NXDN channel from the VFO or a mode chosen for now (`codeplug_contact_find_index`) | Number and call type; the first |
| A typed or picked DMR target, and saving it to the channel (`codeplug_contact_find_target`) | Number and call type; of several, the first with a timeslot override, else the first |
| Importing a shared zone (`zone_import.c`) | Number and call type, then the shared contact's timeslot, or the first match's when no contact has that one. The scope only decides between contacts equal in all three |

The worst a wrong scope can do is show another contact's name for the same number, or the number alone, and leave a contact
out of a filtered list.

`tests/vectors/contact-scope.txt` holds test vectors for the firmware and the Codeplug Editor.

## 3. The native channel record (plan)

The fields `channel_t` holds today, plus what the open-firmware record can't hold:

| Field | Size | Notes |
|---|---|---|
| name | 16 | UTF-8, NUL padded (open-firmware: 16 ASCII, 0xFF padded) |
| rx_hz, tx_hz | 4 + 4 | Hz, binary (open-firmware: BCD of 10 Hz) |
| mode, bw, power, flags | 4 | flags: rx_only, dmo, ... |
| rx_tone, tx_tone | 2 + 2 | type in the top 2 bits, value |
| color_code, timeslot | 2 | |
| contact, listen_list | 2 + 2 | indices |
| dmr_id | 4 | 0 = the radio's |
| tot_s | 2 | 0 = the radio's |
| alias_tx | 1 | `CODEPLUG_ALIAS_*` bits |
| **privacy_slot** | 1 | 0 = the radio-wide choice (`settings.privacy_active`), 1..4 = that key slot of the settings store (`settings-store.md` 3.1), 0xFF = privacy off on this channel |
| reserved | to 64 bytes | 0, append only |

The DMR Basic Privacy key itself stays in the settings store. A channel names a slot. The open-firmware layout has no field for it, so
until the native format exists every channel uses the radio-wide slot.

## 4. Storage plan (not built)

- **Area.** `hal_flash_map_t.native_addr` / `native_size`, set by the board: 1 MB above anything an open-firmware tool
  writes (`openfw_end`). The CPS shim refuses writes there. Each radio's flash map is in its hardware spec.
- **Layout.** A header sector (magic, format version, table offsets, CRC) then fixed-size tables (channels, zones,
  contacts, lists) with a used bitmap each, sector-aligned so an edit rewrites one sector through the journal.
  The magic is the header's first word, `STORAGE_NATIVE_MAGIC` 0x4E52444F (bytes 4F 44 52 4E in memory order), already fixed
  because factory reset keys on it.
- **Factory reset (built).** `storage_native_erase()` erases the native area only when it starts with the magic
  (non-blank sectors from the end, the header sector last, so a power cut leaves the magic in place and the next
  reset finishes the job), reports it blank when it is all 0xFF, and otherwise leaves it alone as
  foreign (another firmware's data). It never touches the open-firmware image, the calibration or a foreign-guarded region.
- **Switching.** `codeplug_init()` prefers a valid native header and otherwise uses the open-firmware image. A one-way
  "convert" (UI or CPS) writes the native area from the open-firmware image. The open-firmware image is left as it was, so a
  firmware downgrade still finds it.
- **Open-firmware tools after conversion.** Two options, open: (a) the open-firmware CPS shim keeps reading and writing the open-firmware
  image and a commit triggers a re-import into the native area, or (b) the shim serves an open-firmware view generated from
  the native records. (a) is simpler; (b) never lets the two drift apart.
- **Settings without a record.** Radio-wide settings the open-firmware layout has no field for are keys in the
  codeplug settings area ([codeplug-settings.md](codeplug-settings.md)), built now in the open-firmware image. The
  native format carries the same key space: one record in the same entry format, the same key numbers and value
  encodings, so a conversion copies the entries as they are and no key is ever translated (codeplug-settings.md 8).
- **Native protocol.** `cps-protocol.md` 3 drafts the record-level protocol a native CPS (and qdmr, if it adds a
  driver) would use: read and write records by type and index, no addresses.

## 5. Open decisions

1. Where the native area goes on radios whose board has no flash map yet, and whether 1 MB is the right size.
2. Re-import (4a) or generated open-firmware view (4b).
3. Whether the radio-side editor should be allowed while a CPS session is open. Today edits fail cleanly while the
   CPS holds a pending sector, and otherwise interleave with CPS commits at sector granularity.
4. UTF-8 names: the font has to cover them first.

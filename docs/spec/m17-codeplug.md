<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# M17 in the codeplug

M17 conventional channels use the generic layer in [channel-modes.md](channel-modes.md). M17 addresses are stored
big endian, as on air. NXDN uses little-endian fields. The firmware's codec is `core/m17/m17_codeplug.c`
(`CONFIG_M17`). The radio runs kind 6 when the build has `CONFIG_M17` and the board's air interface can receive or
transmit with the M17 profile (`radio_m17_fits`, [m17.md](m17.md) 10). Elsewhere the channel is parked
([channel-modes.md](channel-modes.md) 6).

| Id | Kind | System type |
|---|---|---|
| 6 | M17 conventional | none |

## 1. Radio-wide record (kind 6)

Key 0x0A00 + 6 (0x0A06), grown by appending fields ([channel-modes.md](channel-modes.md) 5.5).

| Offset | Size | Field |
|---|---|---|
| 0 | 10 | Own callsign, text (1.1) |

An absent, empty or invalid record uses the fallback in 1.2. Readers ignore bytes beyond the first 10.

### 1.1 The callsign's characters

| Rule | Behavior |
|---|---|
| End of text | The first 0x00 or 0xFF ends the text. Trailing spaces (0x20) are discarded. |
| Length | 1 to 9 characters after trimming. Ten characters with no end are invalid. |
| Alphabet | `A`–`Z`, `0`–`9`, `-`, `/` and `.`. Readers fold `a`–`z` to upper case. A leading or internal space or any other character makes the record invalid. |
| Write | Upper case, padded with 0x00 to 10 bytes. |

On the radio, **Settings > My radio > M17 callsign** edits this field. The editor accepts the alphabet above, folds
lower case, and refuses any other character without writing. An empty field clears the record. The write is a
10-byte prefix (`CODEPLUG_KV_HEAD`): bytes after the first 10 stay. A callsign set through debug link operation 46
is left in RAM until restart. After a successful write the radio applies its settings again, so an empty session
callsign picks up the record or the fallback while the radio is idle. A failed write leaves the record as it was.

### 1.2 Without a valid callsign

Use the radio name from **Settings > My radio**, or the codeplug's radio name if that setting is absent. Skip
leading spaces, take the text up to the first space or `-`, and convert it to upper case. This is the same split
that APRS uses. Validate the result by 1.1 without applying APRS's callsign-shape check.

If the result is invalid, the radio has no callsign and refuses M17 voice and packet transmissions. BERT can still
transmit ([m17.md](m17.md) 8.1). A callsign set through debug link operation 46 takes precedence over the record
and the fallback until restart. That override is stored in RAM ([debuglink.md](debuglink.md#38-radio)).

## 2. Conventional channel (kind 6)

The tag has no system (0xFF). Flag bit 0 allows transmit. The kind has no flags in bits 4–7, which are set to 0.
See [channel-modes.md](channel-modes.md) 2 for the tag layout.

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | Bits 0–3 hold the CAN sent (0–15, [m17.md](m17.md) 8.3). Bit 4 set disables CAN squelch so every CAN is played. With bit 4 clear, only the channel's CAN is played. Bits 5–7 are 0 in a new block. Readers ignore them and editors preserve them. |
| 1 | 6 | Destination address, big endian (2.1). A value of 0 means all (broadcast). |

Readers use the destination only when all six bytes are present. They read 0xFFFFFFFFFFFF and the reserved range
0xEE6B28000000–0xFFFFFFFFFFFE as all. Writers store all as 0. A zeroed or absent block gives CAN 0, squelch on and
a broadcast destination. The channel is receive only when flag bit 0 is clear. The full block is 7 bytes. Editors
preserve extra bytes.

### 2.1 The destination in base 40

The address is the sum of `v(cᵢ) × 40ⁱ`, with `i = 0` for the first character. A destination has at most 9
characters, so the largest base-40 address is 0xEE6B27FFFFFF. See [m17.md](m17.md) 7 for the on-air format.

| Character | Value |
|---|---|
| Space | 0 |
| `A`–`Z` | 1–26 |
| `0`–`9` | 27–36 |
| `-`, `/`, `.` | 37, 38, 39 |

For `AB1CD`, the sum is 10,476,881 (0x9FDD51).

| Character | Contribution |
|---|---|
| `A` | 1 × 1 = 1 |
| `B` | 2 × 40 = 80 |
| `1` | 28 × 1,600 = 44,800 |
| `C` | 3 × 64,000 = 192,000 |
| `D` | 4 × 2,560,000 = 10,240,000 |

| Destination | Stored bytes |
|---|---|
| `AB1CD` | `00 00 00 9F DD 51` |
| `ECHO` | `00 00 00 0E D8 7D` |
| `INFO` | `00 00 00 0E CD B9` |
| `UNLINK` | `00 00 45 4F 77 45` |
| `M17-M17 A` | `06 16 FA CE CA ED` |

Typed destinations accept the callsign characters in 1.1 and internal spaces, as in the reflector module
`M17-M17 A`. The editor trims spaces at both ends, as it does for every text field, and reads lower case as upper
case.
Blank text, `ALL` and `@ALL` in any case all store 0. Gateways may send the base-40 text `ALL` (0x4CE1) on air.

### 2.2 The base record

| Record field | Use |
|---|---|
| Name, RX and TX frequency, power, TX time-out, scan skip | As any channel |
| Contact, RX group list, per-channel DMR ID | Preserved and ignored |
| Mode, receive only | DMR, receive only (the safe stand-in) |

The radio runs the channel at 12.5 kHz regardless of the base record's bandwidth.

### 2.3 Writing from the radio

The Codeplug Editor writes kind 6 channels. On the radio, the channel editor's CAN, CAN squelch and Talk to rows
write the same block for a channel whose mode is M17. CAN is 0–15. CAN squelch starts on. Talk to accepts the
destination alphabet, including a space inside, and a blank or `ALL` is broadcast. OK on an address the alphabet
rejects does not leave the editor. The save writes the safe base record (DMR, receive only, 12.5 kHz, no subtone)
and then the live kind-6 tag with system `0xFF`. A tag already live for that channel is rewritten in place, so
flag bits the editor does not use and any bytes after the 7-byte block stay. A rewrite that fails leaves the save
failed. Copying the channel takes the source tag along, then rewrites the block.

A channel or VFO in M17 for now, saved with Save to channel or New from current, becomes a kind-6 channel in the same
way. It takes the CAN, CAN squelch and destination in force, Talk to's choice included. CAN squelch is on for a
channel ([m17.md](m17.md) 10). Copy here refuses a plain channel in M17, because the zone write has no M17 block.

## 3. On the radio

| Channel | CAN, CAN squelch and destination | Own callsign |
|---|---|---|
| Stored kind 6 | The channel's parameter block (2) | The radio-wide callsign (1) |
| VFO in M17 | The M17 settings ([m17.md](m17.md) 10) | The radio-wide callsign (1) |

The engine sends the channel's CAN in the link setup frame and uses the CAN squelch setting for receive
delivery. See [M17 CAN behavior](m17.md#83-channel-access-number-can).

## 4. Sharing

Zone sharing carries the tag with its 7-byte parameter block intact, within the 64-byte block limit
([zone-share.md](zone-share.md) 4.2). The radio-wide record stays local.

## 5. Contacts

An M17 contact is a name and a callsign in the contact list (`CONFIG_M17_CONTACTS`, `core/m17/m17_contact.c`). It is a
record of the existing contact table, so it shares the 1,024 slots with DMR, P25 and NXDN contacts and shows in the
same Contacts list. No channel points at one: a channel keeps the callsign itself (2), so a codeplug tool that
renumbers the table can't break a channel.

### 5.1 The record

The record is the contact record of [open-firmware-cps.md](open-firmware-cps.md) 7.3.5, 24 bytes at flash image
`0x87620 + 24 x (n-1)`. The type byte marks it, and the six address octets sit in the six bytes the record has beside
the name and the type.

| Offset | Size | Field | M17 contact |
|---|---|---|---|
| 0x00 | 16 | Name | The display name, 0xFF padded. A first byte of 0xFF is an empty slot |
| 0x10 | 4 | (numeric contacts: the ID in BCD) | Address octets 0-3: the top four bytes of the 48-bit address, big endian as on air |
| 0x14 | 1 | Type | **0x86**: bit 7 is a mode's contact, bits 0-6 are the kind (6 is M17, [channel-modes.md](channel-modes.md) 4) |
| 0x15 | 2 | (numeric contacts: tone, ring) | Address octets 4-5: the low two bytes |
| 0x17 | 1 | (numeric contacts: timeslot override) | 0x01 in a new record (bit 0 set reads as "no override" in the plain layout); bits 1-7 are 0 and are kept as found |

- **Why 0x86.** The generic layer stores a contact of kind k with six address octets and never decodes them; the
  kind's module does (`contact_t.id` holds octets 0-3 and `id_lo` octets 4-5). Bit 7 keeps clear of the numeric types
  0-2 and of any small type code another reader may assign.
- **Numeric readers see an empty slot.** `codeplug_contact` answers false for a kind contact, so DMR, P25 and NXDN
  never take one for a talk group, and a find by ID never matches one. A scan (`codeplug_contacts_each`) passes it
  typed (`type & CONTACT_OF_KIND`), so a slot holding one is never offered as free, in any build.
- **A kind the firmware doesn't know** (any type with bit 7 and a name) is kept as found, and its slot is used.
- **Files that leave the browser** have every unused part erased. An M17 contact is kept there even when the page can't
  read its address. Another kind (1-0x7E) is kept when bits 1-7 of byte 0x17 are 0, as in every contact record; anything
  else in the slot is taken for another firmware's data.
- **Examples** (bytes 0x10-0x17):

  | Contact | Bytes |
  |---|---|
  | `Paddy`, callsign `MM9PDY` (`0x000099434315`) | `00 00 99 43` `86` `43 15` `01` |
  | `M17 reflector`, `M17-M17 A` (`0x0616FACECAED`) | `06 16 FA CE` `86` `CA ED` `01` |

### 5.2 The address

The address is base 40, the first character the least significant digit, exactly as a channel's destination (2.1).
Valid: 1 to `0xEE6B27FFFFFF`, which is 1 to 9 characters of `A-Z 0-9 - / .`, a space allowed inside and none first. Not
valid in a contact: 0, the broadcast address (`0xFFFFFFFFFFFF`, `ALL`: it is a fixed row of the Talk to picker, not a
contact) and the reserved range from `0xEE6B28000000`. A kind-6 record with such an address stays in the codeplug,
unlisted and never reused.

### 5.3 Who can read and write it

| Reader | Sees an M17 contact as |
|---|---|
| This firmware with `CONFIG_M17_CONTACTS` | A contact: listed, found, picked as Talk to |
| This firmware without it | Kept, never listed, never reused |
| RadioFoundry firmware with no kind contacts at all (its VERSION lists no `M17_CONTACTS`) | An empty slot: New contact may reuse it |
| The Codeplug Editor on the site | A contact of kind 6, in its table; a record of another kind with bit 7 is kept byte for byte |
| Other CPS tools | Not specified. A tool that writes the whole contact table replaces them, as it replaces a contact made on the radio ([ui.md](ui.md) 2.4) |

A tool writes M17 contact records only to a radio whose VERSION `features=` lists `M17_CONTACTS`
([debuglink.md](debuglink.md) 3.1).

## 6. Tests

The firmware tests `tests/host/m17CodeplugTest.c` and `tests/host/m17ContactTest.c` and the Codeplug Editor test `site/tests/modes.test.mjs` use
the shared vectors in [tests/vectors/channel-modes.txt](../../tests/vectors/channel-modes.txt).

| Vector | Covers |
|---|---|
| `m17conv` | Decode the channel's parameter block |
| `m17enc` | Encode the block from the CAN, squelch and destination text |
| `m17dstbad` | Reject invalid destination text |
| `m17rec` | Decode the radio-wide callsign record |
| `m17call` | Resolve the callsign from the record or radio name |
| `m17contact` | Decode a contact record's bytes to its address and back (5.1), and reject addresses (5.2) |

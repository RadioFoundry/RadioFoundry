<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# CPS codeplug files (.g77)

The OpenGD77 CPS saves a codeplug as a `.g77` file. The Codeplug Editor converts one to a RadioFoundry
codeplug and never writes one. This page has only the part of the layout that the reader uses.

Code: `site/static/js/codeplug/g77.js`. Tests: `site/tests/g77.test.mjs`.

## 1. Where this comes from

The layout was worked out from files that a script made with the CPS (version E2026.05.26.01), the CPS's own CSV
exports and windows, and its public guide to the CSV files. No OpenGD77 source code and no codeplug from a user was
used. This was done in a closed container without web access, and a script finds the layout again from the files.

- [The plan](https://github.com/Jamyn/RadioFoundry/blob/69b9aa56247f1c35de1ddc52c6779f9f5f6c812f/PLAN.md),
  fixed before the 4271 files were made, and
  [what was done differently](https://github.com/Jamyn/RadioFoundry/blob/179b3c78c18b0d64b9aade15e6af2b97e3b2e18f/DEVIATIONS.md)
- [The files' hashes](https://github.com/Jamyn/RadioFoundry/blob/179b3c78c18b0d64b9aade15e6af2b97e3b2e18f/RESULTS.md),
  signed by GitHub, and how to make the files again
- [The complete layout](https://github.com/Jamyn/RadioFoundry/blob/cb79ce8cb5477112f7f7e9d98cee79f6617c63f1/layout/layout.md),
  with the files that show each field
- [The check](https://github.com/Jamyn/RadioFoundry/blob/179b3c78c18b0d64b9aade15e6af2b97e3b2e18f/check/RESULT.md)
  on 46 files kept aside until the layout was finished
- [An audit](https://github.com/Jamyn/RadioFoundry/blob/179b3c78c18b0d64b9aade15e6af2b97e3b2e18f/AUDIT.md), and
  [a comparison](https://github.com/Jamyn/RadioFoundry/blob/179b3c78c18b0d64b9aade15e6af2b97e3b2e18f/comparison/COMPARISON.md)
  with an older reader and [open-firmware-cps.md](open-firmware-cps.md)

In the check, 349,322 of 349,771 CSV cells were equal. The CPS adds a tab to 448 of the others, and it exported one APRS
frequency differently from what was entered.

Not covered: files from other versions of the CPS, and what a radio may add to a codeplug read from it.

## 2. Layout

A file is 131072 bytes. Positions count from the start of the file, offsets from the start of a record, both in
decimal. Bit 0 is the lowest bit. Numbers of two bytes have the low byte first. Records count from 1, and a reference
is a record's number, with 0 for none.

| Records | Number | Bytes each | First at | In use when |
|---|---|---|---|---|
| Channels | 1024 | 56 | 14224, then below | Its bit is 1, lowest bit first, in the 16 bytes before each block of 128 |
| Contacts | 1024 | 24 | 95776 | Its first byte isn't 0xFF |
| TG lists | 76 | 80 | 120480 | Its byte from 120352 on isn't 0. The byte is the number of contacts plus 1 |
| Zones | 68 | 176 | 32816 | Its bit from byte 32784 on is 1, lowest bit first |
| DTMF contacts | 63 | 32 | 12168 | Its first byte isn't 0xFF |
| APRS configurations | 8 | 64 | 5512 | Its first byte isn't 0xFF |

Channels 129, 257, 385, 513, 641, 769 and 897 are at 45504, 52688, 59872, 67056, 74240, 81424 and 88608.

Every record starts with a name of 16 characters (an APRS configuration's has 8), padded with 0xFF. A TG list's name
can also end with 0x00, as the other texts of an APRS configuration do, and the reader takes that as the end of any
text. Bytes 0x20-0x7E are ASCII. The other characters tried:

| Entered | Names of channels, contacts, TG lists, zones and DTMF contacts | Texts of an APRS configuration |
|---|---|---|
| é, ü, ß | 0xE9, 0xFC, 0xDF | 0xA8 0xA6, 0xA8 0xB9, `?` |
| Ж, 中, € | 0x16, 0x2D (`-`), 0xAC | 0xA7 0xA8, 0xD6 0xD0, 0x80 |

The names keep only the low byte of a character's Unicode number. For é, ü and ß that is Latin-1, so the reader takes
every byte from 0xA0 on as Latin-1, and a € becomes ¬, as in the CPS's own CSV files. It takes only ASCII in the texts
of an APRS configuration, and in the callsign and the boot screen lines, where nothing else was tried.

### 2.1 Channel

| Offset | Field |
|---|---|
| 16, 20 | RX and TX frequency: 8 BCD digits of 10 Hz, low byte first |
| 24 | Bits 0-1: mode, 0 Analog, 1 Digital, 2 FM Broadcast, 3 AM |
| 25 | Bits 0-3: power, 0 Master, 1-9 P1 to P9, 10 -W+ |
| 27 | TOT in steps of 15 s, 0-33. 0 is no limit |
| 29, 28, 26 | Latitude, high to low byte: bit 23 is the sign (1 = south), bits 15-22 degrees, bits 0-14 1/10000 degree |
| 36, 31, 30 | Longitude, the same (1 = west) |
| 32, 34 | RX and TX tone, low byte first: 0xFFFF none; CTCSS as BCD of 0.1 Hz; DCS as its three digits with bit 15 set, and bit 14 too when inverted. Not in a Digital channel |
| 38 | Bit 2: Force DMO. Bit 3: Use Location. Bit 5: No Eco. Bit 6: No Beep. Bit 7, in a Digital channel: it has its own DMR ID |
| 39-41 | That DMR ID, high byte first |
| 43 | TG list, in a Digital channel |
| 44 | Color code, 0-15, in a Digital channel |
| 45 | APRS configuration |
| 46 | Contact, 2 bytes, in a Digital channel |
| 48 | Talker alias, in a Digital channel. Bits 0-1: timeslot 1, bits 2-3: timeslot 2; 0 Off, 1 APRS, 2 Text, 3 both |
| 49 | Bit 6: timeslot 2, in a Digital channel |
| 51 | Bit 1, not in a Digital channel: 25 kHz. Bit 2: Rx Only. Bit 4: All Skip. Bit 5: Zone Skip. Bit 6: VOX |
| 55 | Bits 0-4: squelch, 0 Disabled, 1 Open, 2-20 5% to 95%, 21 Closed. Not in a Digital channel |

### 2.2 APRS configuration

| Offset | Field |
|---|---|
| 8 | SSID, 0-15 |
| 11, 10, 9 | Latitude, high to low byte, as in a channel |
| 14, 13, 12 | Longitude, the same |
| 15, 22 | Via1 and Via2, 6 characters |
| 21, 28 | SSID of Via1 and Via2, 0-15 |
| 29 | Bit 0: icon table, 0 Primary (`/`), 1 Alternate (`\`) |
| 30 | Icon, 0-93: the characters `!` to `~` in ASCII order |
| 31 | Comment, 24 characters |
| 55 | TX frequency in units of 10 Hz, a binary number of 4 bytes, low byte first. 0 is none |
| 61 | Bit 0: 300 baud. Bit 1: Use position. Bit 2: Transmit QSY. Bit 3: Beaconing Silently. Bits 5-7: position masking, 0 None |

### 2.3 Other records

| Record | Offset | Field |
|---|---|---|
| Contact | 16 | ID: 8 BCD digits, high byte first |
| Contact | 20 | Bits 0-1: 0 Group, 1 Private, 2 AllCall |
| Contact | 23 | Bits 0-1: TS override, 0 timeslot 1, 1 Disabled, 2 timeslot 2 |
| TG list | 16 | 32 contacts, 2 bytes each |
| Zone | 16 | 80 channels, 2 bytes each |
| DTMF contact | 16 | Up to 16 digits, one in a byte, 0xFF after the last: 0-9, 10-13 A to D, 14 `*`, 15 `#` |

### 2.4 Settings

| Position | Field |
|---|---|
| 224 | Callsign, 8 characters |
| 232 | DMR ID: 8 BCD digits, high byte first |
| 30016, 30032 | Boot screen lines 1 and 2, 16 characters each |

## 3. Which files are opened

A file is recognized by its size and by the values in it, so a renamed file opens too. The reader refuses the whole file
when a value it would import is one that section 2 doesn't have: an RX frequency that isn't BCD, a power of 12, a record
without a name, a TG list whose number of contacts doesn't match. A file with no channel in use is refused too, but one
whose channels are all left out (section 4) opens. The error report names the record and the field, never the value.

A wrong TX frequency, tone or DMR ID of the radio doesn't refuse the file, as in the other imports (section 4).

Bytes that the reader doesn't use are not compared with anything. Many of them were the same in all the files made for
the layout, but no reason is known why they couldn't differ in a good codeplug.

A channel's location is not checked either: a new codeplug has a meaningless one in its first channel, and the CPS keeps
channel locations past 90 and 180 degrees. A fraction over 9999 reads as 9999 there. The CPS limits the position of an
APRS configuration, so the reader refuses one past those limits.

## 4. Conversion

| .g77 | RadioFoundry |
|---|---|
| Channels, contacts, TG lists, DTMF contacts | The same, with the same numbers. A TG list is an RX group list |
| Zones | Zones, in the same order |
| Analog, Digital | FM, DMR |
| FM Broadcast, AM | An FM channel when its RX frequency is in the band where RadioFoundry receives that mode ([airband-and-broadcast.md](airband-and-broadcast.md)). Otherwise the channel is left out (note `channel_type`) |
| RX frequency in one of those bands | RX only, as for every codeplug in the editor. The TX frequency isn't read |
| Another channel without a valid TX frequency | The channel is left out (note `bad_frequency`) |
| A tone of 0, or one that isn't valid | No tone (note `bad_tone`) |
| Power, squelch | The same number |
| TOT 0 | The radio's TX timeout (note `tot_off`) |
| AllCall | An all call with the ID 16777215, whatever its ID |
| A contact ID outside 1-16777215 | The contact is left out (note `contact_id`) |
| A DMR ID of the radio that isn't 1-16777215, or a channel's own of 0 | No DMR ID (note `radio_id_type`) |
| A character that isn't known | `?` (note `name_chars`) |
| A reference to a record that isn't in use or is left out | None. A channel that loses its contact is counted (note `channel_contact`), because it then calls the first talkgroup of its TG list ([dmr-voice.md](dmr-voice.md) 2) |
| A DTMF contact without digits | Left out |
| Callsign, DMR ID, boot screen lines | Radio name, DMR ID, boot text |
| APRS configurations | The same, with the same numbers. Icon table and icon are the symbol table and symbol |
| Via1, Via2 | Path entries, as `WIDE1-1`. Small letters become capitals, and an entry with a character other than A-Z and 0-9 is left out (note `path_chars` for both). Without a text there is no entry, whatever its SSID |
| The 24th character of an APRS comment | Left out (note `aprs_comment`) |
| Position masking | Left out (note `aprs_masking`). Its steps are not those of RadioFoundry's position ambiguity |
| VFOs, boot picture and password, band limits, DTMF timing | Left out |

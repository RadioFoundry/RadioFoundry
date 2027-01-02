<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# The callsign ID

DMR data and Tier III signaling carry a 24-bit radio ID and no callsign. The callsign ID sends the operator's callsign
in one CSBK after such a transmission. Voice doesn't need it, since talker alias carries the callsign
([dmr-voice.md](dmr-voice.md)). This page publishes the layout, so that any receiver or monitor can read it.

Code: `core/dmr/dmrCallsignId.h` (layout and schedule), `core/dmr/dmrDataService.c` (conventional channels),
`core/dmr/trunk/t3_ms.c` (Tier III). Switch: `CONFIG_DMR_CALLSIGN_ID` ([build-config.md](../build-config.md)).

## 1. The CSBK

One burst, 27.5 ms on the air, with the CRC and mask of every CSBK (TS 102 361-1 9.1.8, B.3.12).

| Octet | Value | Content |
|---|---|---|
| 0 | 0x8A | Last Block 1, Protect Flag 0, opcode 0x0A |
| 1 | 0xCA | Feature set ID (FID) |
| 2 | 0x01 | Content type: a callsign. A receiver ignores any other value |
| 3-9 | ASCII | The callsign, upper-case letters and digits, left aligned and filled with 0x00: 7 characters at most |
| 10-11 | | CRC |

W1AW is `8A CA 01 57 31 41 57 00 00 00` and the CRC.

**The FID is not allocated to RadioFoundry.** TS 102 361-1 9.3.5 gives 0x00 to the standard, reserves 0x01-0x03, gives
0x04-0x7F to manufacturers and reserves 0x80-0xFF for later manufacturers. An opcode means nothing outside its FID, so a
CSBK of another feature set can't be mistaken for this one, nor for a standard CSBK added later. A value from the
reserved half is one no manufacturer should have today, but ETSI may allocate 0xCA later. A FID of our own takes an
application to ETSI. Opcode 0x0A isn't among those this firmware knows from TS 102 361-2 and -4, which protects a receiver
that doesn't look at the FID.

A receiver that follows the standard drops a CSBK whose feature set it doesn't support. The CSBK holds no address, so
it calls nobody and asks for no answer, and it opens no call: a call starts with a voice LC header or a data header.

## 2. When it is sent

An ID is owed after a transmission of ours when none has gone out on that channel in the last 10 minutes. An idle radio
sends nothing. A radio that moves to another channel or another control channel owes one there after its first
transmission, because nobody there has heard it.

The callsign is the radio name's first word when it clearly is one ([sfr.md](sfr.md) 4: 4 to 7 letters and digits, with
at least one of each). Without one nothing is sent, whatever the settings say, and N0CALL and NOCALL count as none.

**On a conventional channel** the ID follows data: texts, positions, registrations, IP packets, call alerts, radio
checks and our answers to them. It is a transmission of its own with the data service's listen before talk. It waits
until 1 second after our last transmission and until nobody owes an answer: not while a message, a confirmed packet or a
signal waits for its acknowledgment, while a reply of ours is queued, or during an emergency alarm. One the stack drops
goes again after 10 seconds. Voice calls don't make it due.

**On a Tier III system** the ID follows any burst sent on the control channel or a payload channel: a registration, a
call request, an answer. The TSCC doesn't ask for it, so it takes an inbound slot by the rules of a random access
([dmr-trunking.md](dmr-trunking.md) 7.1):

- An Aloha has been heard since the radio came to the TSCC, and its Mask admits the radio.
- The AT bit for the slot is free. The TSCC sets AT busy for a slot in which it waits for an answer, so the ID never takes
  that slot. A barred slot is followed by another try 1 to Backoff frames later. On a modem that doesn't report AT every
  slot counts as free, as for a random access.
- No request of ours is under way or about to start. The ID never goes between a registration and its answer.
- It goes only on the control channel, never on a payload channel.

The Service Function doesn't bar it, since it asks for no service. When nobody answers a registration, the ID goes at the
end of the last answer window, before the radio hunts for another control channel, if that slot is free. Two radios can
still choose the same free slot, as with any random access. The ID isn't repeated then: nothing tells the radio.

## 3. Settings

| Setting | Where | Default |
|---|---|---|
| Conventional channels | Key 0x0012 of the settings area ([codeplug-settings.md](codeplug-settings.md) 3), below the radio name in the Codeplug Editor | Off |
| Tier III | Each system's options, 0x2000 on and 0x4000 off ([dmr-trunking-codeplug.md](dmr-trunking-codeplug.md) 1) | Automatic |

**Automatic** is a system record with neither option bit, or with both. The ID is on when the record matches the
recommended ham system ([ham-trunking.md](ham-trunking.md) 2) in all of these, and off otherwise:

- network model Huge, NET 1, category A and color code 1;
- transmit side on, no key needed, registers with its talkgroups, doesn't learn the system from the air;
- every control channel hunted first (up to 4) receives and transmits in 144-148, 222-225, 420-450 or 902-928 MHz.

The system's name and site list don't count, since users change them. The Codeplug Editor's recommended ham system
stores the choice as on. A stored choice always wins.

## 4. Receiving

The Tier III engine drops the ID: it isn't activity of a followed call and doesn't name another kind of trunking system
while hunting. The data service doesn't act on it. The radio doesn't show callsigns received this way.

## 5. Tests

| Test | What |
|---|---|
| `t3AccessTest` | The layout, the schedule, the ID after a registration and never inside its answer window, the choice of slot, a dropped one, a registration nobody answers, listen only, receiving |
| `radioCoreTest` | One ID on the air after a registration; none with the setting off, without a callsign or with N0CALL |
| `t3CodeplugTest` | The stored choice and every condition of the automatic match |
| `dmrDataServiceTest` | Off by default, once in 10 minutes after data, not while a confirmed packet waits, a busy channel, no callsign, a trunked channel |
| `site/tests/modes.test.mjs`, `kv.test.mjs` | The Codeplug Editor's side of both settings |

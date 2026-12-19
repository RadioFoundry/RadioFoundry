<!-- SPDX-License-Identifier: MIT -->
# AnyTone BT01 display hand mic

Status: on the boards with a Bluetooth module ([feature-matrix.md](../feature-matrix.md)) the BT01 syncs over Bluetooth and on
the microphone cable. It shows the radio's channel, zone, mode and power and follows changes live. PTT and the mic's
channel, zone and band keys work. Voice goes both ways on the cable. Over Bluetooth, received audio plays on the mic;
the mic's voice doesn't reach the transmitter yet (9). The code is `drivers/input/bt_at/bt01_link.h` (frames) and the board's Bluetooth file (the link).

Facts here come from the serial traffic between a radio and a BT01 (both directions, on the module's UART and on the
microphone cable), from bench tests on a mobile radio with a BT01 on its firmware 1.03, and from a study of
that firmware's image. "Unconfirmed" marks what was seen once.

## 1. Hardware and set-up

- The radio's Bluetooth sits on the Bluetooth + APRS add-on board ([hardware-anytone.md](hardware-anytone.md) 1). The
  radio reaches it on UART4 (PC10 TX, PC11 RX), 115200 8N1. Its supply is the shift register's bit `0x02`.
- The board says nothing until it gets its hello, the bytes `EE 01 06` (no line end). It then sends an ACK byte (`06`)
  and `+READY`. `AT+BTON` switches the module on behind it.
- `AT+SCAN=1` answers `OK`, lists what it hears and connects the BT01 in about 5-10 s. `AT+DISC=<12 hex address>`
  answers `OK` and `+DISC:<address>,AG`; the mic then stays off until the next search. `AT+DISC` alone does nothing and
  a slot number answers `+ERROR:3`. `AT+CONN?` lists the slots (`AG`, `PTTKEYDEVICE`, `HOSTDEVICE`), the empty ones as
  all zeros. `+CONN:<address>` and `+DISC:` come by themselves on a link and a loss.
- The mic asks `+BT MIC` in the tunnel (2) and takes `+RADIO OK` as a radio being there.

## 2. Framing

Every frame rides in the module's serial tunnel. From the mic the radio receives `+ADATA:<nn>,<len>` CR LF, then
`len` payload bytes, then CR LF. The radio sends `AT+ADATA=01,<len>` CR LF (`len` three digits), the payload, CR LF.

On the microphone cable (the BT01 plugged into the radio's mic jack) the same payloads travel on the mic's serial line,
the radio sending `+ADATA:00,<len>` CR LF, the payload, CR LF.

The radio's frames end in a sum byte: the low 8 bits of the sum of every byte before it. The mic's do not.

A frame is answered only at its exact length: the mic resends an unanswered one, and a garbled one is best left
unanswered.

## 3. Start-up check

The mic shows ALL DATA CHECKING and asks for the radio's set-up item by item.

| Mic sends | Radio answers |
|---|---|
| `01`, the radio's model name and " COM MODE" (16 bytes, the hello; `BT01_HELLO`) | `03 01 00 00 04` |
| `04 nn ii 00 00 00` (item `nn`; `ii` a part of item `26`, or flag `01` for a channel's long form, 4) | `04 nn [ii]` data, sum, at the item's length |
| `64` "COM CHECK END" (14 bytes) | `03 64 00 00 67`. PTT and keys follow |
| `61` (a keep-alive) | `03 61 00 00 64` |

### 3.1 Item lengths

The whole reply, sum included. An item not listed is 35 bytes.

| Item | Length | Item | Length | Item | Length | Item | Length |
|---|---|---|---|---|---|---|---|
| 02 | 33 | 0E | 145 | 1A | 103 | 2D | 73 |
| 05 | 99 | 10 | 64 | 1B | 68 | 30-35 | 35 |
| 06 | 99 | 11 | 67 | 1C | 119 | 37, 38 | 103 |
| 07 | 39 | 12 | 35 | 1D | 18 | 4A | 135 |
| 09 | 163 | 13 | 17 | 1E | 25 | 4D | 29 |
| 0A, 0B | 131 | 14, 15 | 35 | 1F | 109 | 4E | 7 |
| 0C | 36 | 16-19 | 103 | 22, 23 | 147 | 4F | 71 |
| 0D | 123 | 24, 28 | 35 | 26 | 172 | 50 | 5 |
| | | 29, 2A | 37 | 2C | 73 | 51 | 12 |
| | | | | | | 52 | 94 |
| | | | | | | 59 | 59 |
| | | | | | | 5A | 17 |
| | | | | | | 5B | 4 |

A blank item (all data zero) is accepted, except item `02`: with it blank the mic never finishes. Blanking items
`05`-`1F` leaves its screen blank.

### 3.2 Items with values

- `02`: the radio's version, ASCII (`V209`).
- `05`: radio settings (96 data bytes). Byte 13 and 14: band A's and B's VFO mode (non-zero shows "VFO A|B" in place of
  the channel). Bytes 23 and 24: each band's zone index, 0-based ("ZONE n+1" when the zone has no name). Byte 35: the
  main band (0 A, 1 B). `bt01_link.h` holds a whole default record.
- `06`: timers (96 data bytes). All zero keeps the mic's call screen and TX light up long after a call; the default in
  `bt01_link.h` doesn't.
- `09`: side keys and levels (163 bytes). Data bytes 63-65 the side keys' short press functions, 80-82 their long
  press, numbered as the radio's own side key list (17 Main Ch Switch, 44 Zone Up, 45 Zone Down, 16 Monitor; 0 off).
  Byte 69 the mic's speaker level (0-4), byte 70 its microphone level (0-16). See 3.3.
- `11`: the zones there are (67 bytes). Data bytes 0-31 a bit per zone (zone n: byte n / 8, bit n % 8), bytes 32-63
  the hidden ones. With none listed the mic refuses its zone keys (an error tone, nothing sent).
- `29`, `2A`: band A's and B's zone (37 bytes). Data bytes 0-31 its name, zero-padded (a zero first byte draws
  "ZONE n" from record 05); byte 32 the zone's index and byte 33 the channel's position in it, both 0-based.
- `2C`, `2D`: band A's and B's channel (4).
- `51`: the clock (12 bytes): hour, minute, second, `00`, the year little-endian, month, day, `00`, sum. The mic shows
  it as it comes, so the radio sends local time: the GPS time moved by the time zone setting (`position_tz_min`,
  [position.md](position.md) 5). It asks for it again after each call and every 18 s or so.
- `52`: the GPS page (94 bytes), zero-padded ASCII fields the mic shows as they are: the latitude at frame byte 2
  (`30.716093N`, 15 bytes), the longitude at 17 (`097.939455W`, 15), the speed at 32 (`V:0.0ft/S`, 25), the altitude
  at 57 (`H:970ft`, 10), the date at 67 (`yy-mm-dd`, 10) and the time at 77 (`hh:mm:ss`, 16), sum last. The mic asks
  for it (`04 52 FF 00 00 00`) when its GPS screen opens. Ours sends the speed in mph and the altitude in feet; all
  blank without a fix.

### 3.3 The mic's levels

At the end of the check the mic sends its module `AT+SPKGAIN` and `AT+MICGAIN` from item `09` bytes 69 and 70.
Microphone level 0 gives `MICGAIN=0`: a silent microphone. Level 16 matches the mic's own level before the check
(`MICGAIN=255`).

## 4. Channel record (items 2C, 2D)

Data bytes (after `04 nn`):

| Bytes | Meaning |
|---|---|
| 0-3 | receive frequency, BCD, 10 Hz steps (`44 60 00 00` = 446.00000 MHz) |
| 4-7 | zero for a simplex channel; format not known |
| 8 | bit 0 digital; bits 2-3 the power box (0 L, 2 H, 3 a red T for Turbo; 1 showed an empty box once, unconfirmed); bit 4 wide (25 kHz) |
| 35-50 | the channel's name, zero-ended. A zero byte 35 draws "Channel n" |
| 70 (long form) | the mic's own position of the channel in its zone; its up and down keys ask position ± 1 |
| 71-72 (long form) | the channel number, 0-based, high byte first; the mic shows it plus one |

The short form is 73 bytes. The long form (flag `01` in the request) is 120 bytes; the mic reads a `2C`/`2D` by the
flag of its own last request for it, and a short one read as long gives it junk channel numbers. The tones' place in
the record isn't known yet.

## 5. Status and transmission

- The mic's short status `5A a b c d` (5 bytes: screen, root, sub, depth of its menus) gets the plain ack
  `03 5A 00 00 5D`. A full status reply instead is resent by the mic every second.
- The radio's own status `5A`, 16 bytes, sum last. Idle with both bands quiet: `5A 00 00 18 40 00 FF 8B 00 ...`.
  A signal on A: `5A 04 00 1A 40 00 FF 8B ...`. Byte 3 bit 0 set: the radio is transmitting (the mic then switches its
  audio to transmit; on the cable it sends no voice without it). Byte 3 bit 3 (`08`): the radio's GPS is on; bit 4
  (`10`): it has a position. The mic's GPS Info goes by these two bits alone, not by its own GPS setting: without bit
  3 it shows "GPS not turned on", without bit 4 "No GPS Position", and with both it asks for the page (`04 52`). Only
  the radio's `5A` and its `04 5A` reply (byte 4, the status's byte 3) set them, each as a whole byte, so every
  status the radio sends carries them, the flip of 7 too. Ours: on while Settings > Location > GPS is or there is a
  position, a position as of the mic's last `04 51` or `04 52`. Byte 5: `FF` lights both RX badges on the mic. Byte
  12: see 7.
- PTT: `56 01 ...` down, `56 00 ...` up, 23 bytes each. The ack is `03 56 00 00 59` for both.
- Around a transmission the radio sends its call (`58`) and its state (`5E`):
  - `5E`, 18 bytes: transmitting `5E 02 60 01 02 01 00 0C 00 ...`, idle `5E 00 60 00 00 00 00 0C 00 ...`.
  - `58`, 112 bytes: `58 flags 01 80 00 00`, the caller's ID in 4 BCD bytes (bytes 6-9), the name from byte 10, `10 00`
    before the sum. Flags `81` on the call's first frame, `01` after.
  - On PTT down `58` then `5E`; about every 500 ms while it lasts `5E` and `58`; the mic acks each (`03 58 ...`,
    `03 5E ...`).
  - On PTT up a `58` with flags `00`, then the idle `5E`, then the idle `5A`. The mic leaves its call screen on an
    idle `5E` only after a `58` with flags `00`; a `58` with flags `01` opens the screen again. Flags `00` also put its
    TX light out. One of these can be lost: the radio sends the three again twice, 500 ms apart.
- The mic sends a hello (`01`) when it starts over: whatever PTT it held is gone. It asks for item `51` in the middle
  of a call, so a `04` is no sign of a restart.

## 6. Commands from the mic

The mic's commands are 23 bytes and each gets `03 op 00 00 sum`; an unanswered one is resent every second and freezes
the mic. Seen:

- `08 39 zone ...`: its zone keys, with the zone it went to.
- `08 19 band ...`: its main band switch.
- `08 xx vv ...`: other menu settings.
- `2F ...`: a VFO frequency typed in.

Its channel keys come as a request: `04 2C|2D 01 55 pos dir` (6 bytes), position and direction (non-zero up). The
radio answers with the channel it moved to.

`57 op ...` (5 bytes or more, `57 48` 145 bytes) are its scan commands: `57 48` stop, `57 49` direction. It sends them
only while the radio's status says scanning (7) and resends them every 3 s, frozen, until `03 57 ...` comes.

The mic changes nothing in the radio by itself: its keys act on its own screen and only the frames above reach the
radio. The radio does what the key asks and tells the mic (7).

## 7. Live update

The mic stores any item that comes, asked or not, but redraws only when the radio's status byte 12 changes to or from
zero (4 excepted). It then asks `04 2C|2D 01 00 00 00` for its main band's channel (the long form) and redraws, power
box included.

The radio refreshes the mic this way: the items that changed (`29`, `2A`, `05`, `2C`, `2D`), then a status with byte 12
set and at once one with it clear: one redraw, the status as before.

- While byte 12 is set the mic takes the radio for scanning, and a key then sends its stop scan command (`57 48`).
  After that it can hang (keys and screen dead, only its clock asks left) until switched off. So the set and the clear
  go back to back, the clear goes again twice 400 ms apart (the mic misses one that comes too soon after a change), and
  a `57` from the mic gets another clear at once.
- The mic takes any `04` frame as the answer to its last request, and a key press drops a pending redraw. An
  unsolicited `04` or a status change landing inside one of its request chains freezes it. The refresh waits until
  the mic has sent nothing but its clock ask for 1.5 s, and after one of its keys until the radio has moved (500 ms
  after the change, 1.5 s at the latest).
- No refresh while the mic transmits: the status would drop its transmitting bit.

## 8. Cable mode

Plugged into the radio's microphone jack the BT01 runs the same check and frames on the mic's serial line (2). PTT,
keys, the display and voice to the radio all work. The radio answers on whichever path a frame came by; both can be
live.

## 9. Audio over Bluetooth

The module carries the mic's audio over its own Bluetooth voice link to its codec, which the radio's audio path takes
in and gives out as analog. The radio opens and closes that link; the mic never does. What works (bench and
on air, 446.000 FM to a handheld):

- **Mic to radio.** At the mic's PTT press the radio sends `AT+AUDIO=1` (if the link isn't open) and `AT+MICEN=1`;
  at its release `AT+MICEN=0`, and `AT+AUDIO=0` 12 s after the last voice. On an FM channel the radio sends the mic
  only the 16-byte 5A status (byte 3 bit 0 set while transmitting), as a stock radio does: no 58 call frame and no
  5E state frame. With the 58 and 5E at the press the mic sends only hiss over the link, no voice (bench: 0 of 5
  presses with voice); without them its voice goes out (5 of 5, repeated). A press right after the mic restarts
  could carry voice either way, which hid the cause for a while. A DMR transmission still sends the 58 and 5E for
  the mic's call screen. Tested with the BT01's stock firmware 1.03, wired hand mic unplugged, 446.000 FM to a
  handheld and an SDR.
- **Radio to mic.** While a signal plays with a BT01 linked: chip 1's GPIO7 sends the received audio to the module,
  the shift register's receive audio gate (0x40) is off, and the radio's own speaker stays off. The mic gets
  `AT+AUDIO=1`, `AT+SPKEN=1` and the tunnel frame `5B 01`, which turns its speaker amplifier on; after the signal
  `AT+SPKEN=0` and `5B 00`. Without `5B 01` the mic's speaker stays silent; with it but without GPIO7 the speaker
  plays only the link's hiss. Whether the radio's volume knob sets the mic's level isn't checked yet.
- Clearing the shift register's bits 0x40 and 0x04 at a Bluetooth key-up as well left the transmitter keyed after the
  mic's release, twice: not done.

## 10. RadioFoundry's own frames (CONFIG_BT01_RF)

A BT01 running RadioFoundry's mic firmware (`mic/bt01`) asks for more than the stock link carries, in frames of
its own in the same framing (section 2). A stock mic never sends the hello, so a stock mic sees nothing new; a radio
without this answers the hello as an unknown command and the mic carries on as with stock. The layout is in
`drivers/input/bt_at/bt01_rf.h`; `tests/host/bt01RfTest.c` checks the state, zone name, message, setting and page
frames.

| Frame | From | What |
|---|---|---|
| `7F 'R' 'F' ver`, 23 bytes | mic | Hello, sent before the start-up check ends. Answer `03 7F 'R' ver`; from then on the radio sends state frames |
| `70 ver ...`, 64 bytes | radio | The radio's state: receiving / transmitting, the signal in dBm while receiving, the supply in mV, the channel's encryption (a short badge: `AES256` on an AES-256 channel, else `Priv` with a privacy key loaded), the caller's DMR ID and name (talker alias, else the contact), the band receiving in dual watch, the messages not read yet. Once a second, four times a second while receiving; not acknowledged |
| `71 fn gesture`, 23 bytes | mic | A radio key function (`core/input/keyassign.h` KEYFN_*), a press or a long press, run as that key would. Answer `03 71 busy`. A function the radio doesn't have is ignored |
| `72 kind value(4)`, 23 bytes | mic | Typed on the mic's keypad: kind 0 the zone's channel at that position (0-based, not in the VFO), kind 1 the VFO's frequency in Hz (in the VFO only). Answer `03 72 busy` |
| `73 first(2)`, 23 bytes | mic | Zone names, for the mic's Zone list: answer `03 73 busy`, then a `73 ver first(2) count names` frame, 64 bytes, with up to three 16-byte names from zone `first` (0-based); count 0 past the last zone. The mic asks while its Zone list is open and keeps the names until the link restarts |
| `74 ver text`, 64 bytes | radio | The radio's own one-line message (its toast: "Radio silence off", "Not used here"), sent once as it shows, in the state frame's place; the text is zero-padded, up to 61 bytes. Not acknowledged. The mic shows it small on its hint row, so the result of a key function reads on the mic with the radio out of sight |
| `77 op g i id value(4)`, 23 bytes | mic | The radio's settings, a copy kept on the mic. op 0 sync: every setting again (the mic sends it when the radio answers its hello, and again when none came); op 1 put: row i of Settings group g (id its setting, a check: a row that moved is refused) to value, for an on / off row; op 2 step: a list or a number one step up (value 1) or down (-1), as the radio's own OK and editor do. Answer `03 77 busy`; the mic sends a busy one again. A setting the radio can't change now isn't changed: the radio's message (`74`) says why |
| `78 ver gen g i id type flags count value(4) min(4) max(4) step(2) label(22) text(18)`, 64 bytes | radio | One setting, in the state frame's place, after a page's rows: after a sync every group's head (row `FF`: its name in label, its rows in count, the groups in value) and every row once, then a row again whenever it changes, on the radio, from the mic or otherwise (a few rows read at each UI tick); a row the mic changed goes back at once, as it now stands. type 0 on / off, 1 a list (value its index, max the last), 2 a number (min, max, step), 3 a row set on the radio only (it opens a screen). flags `01` can't be used now, `02` locked on the radio. text is the value as the radio shows it, alternates resolved. gen changes when rows came or went (a key slot, a GPS found): the mic drops its copy |
| `79 page op index(2)`, 23 bytes | mic | One of the radio's pages for the mic's own screens: page 1 Recent (the calls heard and made), 2 Messages (the inbox), 3 Net (a build with a net: what its Net screen says, a line a row; else none), 4 menu (below). op 0 list: the rows from index (8 at most); op 1 open: message index's text (it is marked read); op 2 talk: PTT talks to row index's station for now, as OK on the radio's Recent (a message: its sender), and the radio goes home. Answer `03 79 busy` |
| `7A ver page kind flags part count(2) index(2) label(26) value(27)`, 64 bytes | radio | What the mic asked for, one frame a row, in the state frame's place: kind 0 a row (Recent: the station and when; Messages: the sender and when; Net: a line in label), 1 part `part` of a message's text (label then value, 53 bytes a part, count the parts), 2 nothing there. count is the page's rows; flags `01` new (unread, or a call to this radio), `02` this radio's own (sent, or a call it made) |
| `79 04 op ...`, 23 bytes | mic | Page 4, the radio's own menus as its screen has them, so the mic's menu is the radio's: op 3 `scr arg(2)` opens a screen (`FF 00 00`: the main menu) from its first row; op 0 `index(2)` its rows from index; op 4 `index(2)` OK on that row, as on the radio. The radio's own screen stays as it was: the screen is put on its UI stack for a moment, read or picked, and taken off before anything is drawn. A screen that isn't a list (typing a text, the key PIN) stays open on the radio, where it is finished |
| `7A ... page 4 ...`, 64 bytes | radio | kind 3 a screen's head: index its number, count its arg, part the parts of the text above its rows (sent next as kind 1), label its title, flags `20` Settings (the mic shows its own copy of them, 77 / 78); the main menu's head has in value whose it is, `<the chip's ID, hashed, 8 hex> <the build>`, so the mic keeps each radio's menus apart and knows a new firmware. Kind 0 its rows (flags `04` not available now, `08` a line of text, `10` a warning). After op 4 first kind 4, part where it went: 0 stayed (its rows again), 1 a screen opened (index / count, its head and rows follow), 2 back, 3 home, 4 open on the radio (label its name) |

The state and the zone names are filled by the UI task (`core/ui/ui_bt01_rf.c`) and sent by the board's link at the next quiet moment.
A hello again (the mic restarted) or a lost link stops the state frames until the next hello.

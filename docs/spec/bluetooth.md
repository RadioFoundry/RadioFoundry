<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
# Bluetooth

One stack for every radio with a Bluetooth module: one device layer (`drivers/bluetooth`), a command set per module
type (the AT+ command set), a board port per radio, a core service (`core/bt`)
and one settings menu. Which radios have a module, and which parts each builds:
[feature-matrix.md](../feature-matrix.md). PTT, keys and the module's start-up session are in
[radio-features.md](radio-features.md) 3.8.

| Switch | What it adds |
|---|---|
| `CONFIG_BT` | The driver, the core service, pairing, the paired list, PTT and keys, the menu |
| `CONFIG_BT_AUDIO` | Hands-free audio (section 5) |
| `CONFIG_BT_HOSTLINK` | The host link over the module's serial link (section 6) and the raw AT bring-up tools ([debuglink.md](debuglink.md) 3.32). Off by default |
| `CONFIG_BT01` | The BT01 speaker microphone's protocol (section 8) |

## 1. Layers

```
core/bt, core/ui/ui_bt.c        paired list, settings, menu
        |  hal_bt_t (board.bt)
drivers/bluetooth/bt_dev.c      device layer: lock, session timing, requests, audio route,
        |                       PTT and keys, speaker mic, host stream, raw log
        |  bt_cmdset_t (bt_cmdset.h)            bt_port_t (bt_dev.h)
drivers/bluetooth/cmd_<name>/   command set:          boards/<radio>/bt_*.c   board port:
                                parser, session,                              UART, supply, detect,
                                requests, framing                             audio route, lock
```

| Layer | Where | Job |
|---|---|---|
| Shared state | `drivers/bluetooth/bt_state.h`, `bt_peer.h` | `bt_t`: links, scan list, PTT, keys, replies, the payload in progress; the device kinds. Pure, host-tested |
| Command set interface | `bt_cmdset.h` | `bt_cmdset_t`, the session's states and timing, the request queue helpers, the send parts |
| Device | `bt_dev.c`, `bt_dev.h` | Polled from the key scan; gives `board.bt` (`hal_bt_t`). The same for every module |
| Stream | `bt_stream.h` | The host link's bytes over the module's data link (section 6) |
| Speaker microphone | `bt_spkmic.h` | An accessory's binary protocol over the data link: one implementation per build, `bt_spkmic_bt01.c` for the BT01 (section 8) |
| AT+ command set | `cmd_at/`: `bt_at.h`, `bt_at_session.h`, `bt_at_ctl.h`, `bt_cmd_at.c` | Parser, session ([radio-features.md](radio-features.md) 3.8), requests and tunnels for an AT+ module |
| Board port | `boards/<radio>/bt_*.c` | The UART, the supply, the audio route: `bt_port_t` |
| Service | `core/bt` | The paired list, the user's settings, naming the module |
| Menu | `core/ui/ui_bt.c` | Settings > Connections > Bluetooth (section 7) |

A board lists its module's command set directory in `board.mk` (`BOARD_DIRS += drivers/bluetooth/cmd_at`) and defines
its port as `const bt_port_t bt_port`, which names the command set (`.cmdset = &bt_cmdset_at`). Only that command set
is built; nothing selects one with `#if`. The port is a constant the link resolves, so the calls through it and the
command set's table compile to direct calls.

### 1.1 The command set interface

`bt_cmdset_t` (`bt_cmdset.h`) is a const table of what the device layer can't know about a module:

| Member | Job |
|---|---|
| `lacks` | What the module can't do (`HAL_BT_CAP_*`): those `hal_bt_t` calls answer false and the menu dims their rows |
| `audio_by_module` | The module opens its audio link itself: the audio route follows the module's link, not the radio's audio |
| `name_default` | How the module's own name starts, so the core can name the module (section 3.1) |
| `line_end` | What ends a typed bring-up line (`hal_bt_t.at`) |
| `reply_end` | What follows a host stream chunk (NULL: nothing) |
| `init` | The state at start, from the board's detect line |
| `byte`, `error`, `stall` | The parser: each received byte, a UART error, a payload or line that stopped (`error` and `stall` may be NULL for the shared ones; one of its own calls `bt_error`, which lets go of a held PTT) |
| `ptt` | PTT from the parsed state (NULL: the shared rule) |
| `tick` | The session, when it may act: the next command and the supply (`bt_do_t`) |
| `request` | While on: the next request line, one at a time |
| `frame` | A command line as the module takes it, in parts (NULL: as it is) |
| `ask` | A request (`BT_ASK_*`): search, connect, disconnect, name, PIN, levels, audio, set-up |
| `data_ready` | Whether a payload can go to the peer now: now, later, or not on this link |
| `data_head` | A payload's header, for the speaker microphone or the host stream (NULL: payloads go raw) |
| `diag` | Extra diagnostics (module version, board version, APRS counts) |

The device layer holds the lock, the session's quiet rule (no command while an audio path is live, and for 3 s
after), the request pacing (one line per 250 ms or per answer), the audio route, PTT and keys, the speaker
microphone, the host stream and the raw log. A command set keeps its own state in its `.c` file.

### 1.2 Adding a module

1. Make `drivers/bluetooth/cmd_<name>/` with the parser as a pure header that fills `bt_t` (links, scan list, PTT,
   replies; a peer's payload through `bt_data_byte` and `bt_data_end`), the session and requests, and
   `bt_cmd_<name>.c` with `const bt_cmdset_t bt_cmdset_<name>`.
2. Set `lacks` for what the module can't do, so the menu and the core need no change.
3. Add the parser's host test (`tests/host`), and a `btDevTest` build over the new command set.
4. A board with the module adds the directory to `BOARD_DIRS` and names the command set in its `bt_port`.
5. Add a section here for the module's framing, events and session.

Everything that talks to the module runs in the key scan's task. Other tasks queue a request and read copies taken
under the port's lock. Commands go out only while no audio path is live, as for the session.

The service (`core/bt`) runs on the housekeeping task, beside the settings' saves: `bt_tick` once a second, and the
paired list's changes the UI asks for as a storage job (`storage_job_post`), so the UI task never waits for a flash
write. The UI reads the lists and the status from its own task.

## 2. Transports

A board port gives `bt_port` (a `bt_port_t`): the command set, a gather send (`send(parts, count)`, at most 255 bytes, no copy into a frame
buffer), the supply switch, the audio route and the session's step list. The module sits on a UART of its own, or
behind an option board that relays its text.

An option board takes the bytes A5 5A as a frame start wherever they are: a text frame to the module that holds the
pair is lost, with no OK or ERR from the module. A lone A5, a lone 5A, 5A A5 and A5 A5 pass. Such a port sets
`no_a55a`, and the stream ends a chunk right after an A5 that a 5A follows, so the 5A starts the next tunnel send
(section 6). Every host link protocol goes through the stream. The BT01 answers (section 8) never hold the pair.

A module that is only a Low Energy serial bridge (no commands: a peer links to it by itself and its bytes pass as
they are) skips the device layer. Its board gives `hal_bt_t` itself: the stream (section 6) over the module's UART, and
`serial_only` set, so the scan, pairing, name and PIN calls answer false and the menu dims their rows (section 7).

An AT+ module has two tunnels for a peer's bytes:

| Tunnel | In | Out |
|---|---|---|
| Classic serial link | `+ADATA:<ch>,<len>` CR LF, then len bytes | `AT+ADATA=<ch>,<len>` CR LF, then the bytes |
| Low Energy serial service | `+DATA:<ch>,<len>` CR LF, then len bytes | `AT+DATA=<ch>,<len>` CR LF, then the bytes |

Payloads are read by count, never by line ends: a payload may hold CR LF. A payload that stalls 100 ms is dropped (section 6). An answer goes out in the tunnel the last
payload came in, so the same code serves a peer on either. A Low Energy serial link reports `+CONN:<address>,SPP`
and `+DISC:<address>,SPP`: these mark the data link up and down and leave other links alone. A module may report an
address with its bytes in reverse order.

## 3. Devices and the paired list

A device's kind (`hal_bt_kind_t`) comes from the class it advertises when found, or the profile the module names
when it links, or its first payloads (a speaker microphone's hello, a phone app's query). The kind sets what the
device does and which settings apply. Kind names are a table in flash.

| Kind | Carries |
|---|---|
| PTT button | PTT (Low Energy) |
| Headset | Hands-free audio both ways; its button is PTT. The module's button line names no device, so it counts only while one device with hands-free audio is linked. With more than two such devices linked beyond the paired ones at once, it stays off until every hands-free link ends or Bluetooth restarts |
| Car kit | Hands-free audio both ways |
| Headphones | Received audio |
| Speaker mic | PTT and keys in the serial tunnel, audio hands-free |
| Phone or computer | An app's PTT, the host link |
| Device | Unknown class, or a data link whose payloads have not told the kind yet: never audio, and PTT and keys or the host link only when the user allows them. The module may link such a device by itself (a hands-free link it made on its own); it never takes the speaker or the microphone |

The paired list keeps 8 devices in the codeplug settings area (keys 0x1E00 + slot,
[codeplug-settings.md](codeplug-settings.md)), so it costs no RAM: kind, address, the device's choices (section 3.1),
name ([codeplug-settings.md](codeplug-settings.md) has the bytes). A device goes on the list when the user pairs it
(section 3.1); a full list drops the oldest. A scan keeps the 4 strongest devices found. A record from before the
choices takes its kind's defaults. A paired device's record takes a newer name and a known kind when the device
links; an unknown kind never replaces a known one, and a device paired while the kind was unknown adds the kind's
defaults to the device's choices once the kind is known. The record is written only when one of them changed.

The module keeps its own pairing keys and reconnects to the devices it paired with by itself. The paired list is
what the menu shows and what Connect and Forget act on.

### 3.1 What each device may do

Every linked device starts with nothing: no audio, no PTT, no host link. The core (`core/bt`) tells the driver what
each device may do (`hal_bt_t.allow`, `HAL_BT_USE_*`), and the driver ignores the rest.

What ends PTT is in [radio-features.md 3.8](radio-features.md).

| Choice | Lets the device |
|---|---|
| Audio | Take the radio's audio and microphone (hands-free) |
| PTT and keys | Key the radio: the PTT button, a headset's button, a speaker microphone's PTT and keys, an app's PTT |
| Computer link | Use the host link (section 6), while the menu's **Computer link** is also on |
| Auto connect | Be linked when the module comes on: one device at a time, 6 s apart; a PTT button only while no other PTT button is linked |

| Kind | Defaults | Auto connect |
|---|---|---|
| PTT button | PTT and keys | On |
| Headset, Speaker mic | Audio, PTT and keys | On |
| Car kit, Headphones | Audio | On |
| Phone or computer | PTT and keys | Off |
| Device (unknown) | None | Off |

A menu offers only what the kind can do; an unknown kind offers PTT and keys and Computer link, never Audio.

**Who pairs.** The module pairs a device by itself and reports the link after the fact. So the core decides:

| Linked device | Gets |
|---|---|
| On the paired list | Its choices |
| The device the user asked for, linked within 2 minutes: the one Connect named, a PTT button after a button search or Connect, else one of the search's results. One device per search or Connect | Its kind's defaults; it goes on the paired list |
| Refused by the user | Nothing until the next search or restart. The link ends once, unless that would end another device's link too (the module ends every classic link at once) |
| Data link with no address | Nothing |
| Any other | Nothing, and the question **Bluetooth Pairing** comes up (screen `bluetooth-ask`); one device at a time |

Pair puts the device on the list with its kind's defaults. Don't pair or Back refuses it. A device that leaves before
the answer ends the question. The core goes through the linked devices again only when the links change (a new
link, one that ends, a data link's kind learned from the payloads), after an answer, a search, a Connect or a
Forget: the paired list is read from the codeplug area then, not every second.

**Name.** A module that still has the name it came with is given the codeplug's radio name once it is set up, or
"RadioFoundry" without one. The user can change the name and the 4- or 6-digit pairing PIN in the menu; each is read
back from the module after it is set.

## 4. Pairing and requests

| Request | Command |
|---|---|
| Search (Pair a device) | Every classic link ends, then a classic scan; found devices come in until the scan ends |
| Pair a PTT button | A Low Energy scan: the module links the first PTT button it finds |
| Connect | Link the address |
| Disconnect, Disconnect all | End the link, or every classic link and the PTT button's. The module has no command that ends one classic link: a device's Disconnect is Disconnect all while another classic device is linked (`bt_ends_alone`) |
| Forget | Off the paired list and allowed nothing at once; the link ends only when no other device shares its side (classic or Low Energy). Like a refused device, it gets nothing while it stays linked, until the next search or restart |
| Forget all devices | Every paired list entry removed and every link ended, after a question (screen `bluetooth-forget-all`, defaults to No) |
| Name, PIN | Set on both the classic and the Low Energy side, then read back |
| Levels | The headset's microphone and speaker gain, 5 steps mapped to the module's range |

Each request sets a bit; a request asked again before its command goes out is sent once.

## 5. Audio (`CONFIG_BT_AUDIO`)

The audio path follows the radio: transmitting from a headset's microphone opens the link and its microphone path,
receiving to a headset or headphones opens the link and its speaker path. Between the two the link stays open 5 s,
so a reply right after an over doesn't wait for the link. The board routes the radio's audio to the module and
back (`bt_port_t` route). **Radio speaker too** keeps the radio's own speaker playing with a headset linked.

A speaker microphone hears of the path too (`bt_spkmic_audio`): the BT01 turns its speaker amplifier on with 5B 01
while received audio goes to it, 5B 00 after (section 8), as a stock radio does with `AT+SPKEN`.

## 6. Host link (`CONFIG_BT_HOSTLINK`)

A paired phone or computer allowed **Computer link** (section 3.1) gets the same host link as the USB cable (debug
link, CPS, KISS TNC, PPP) through the module's serial data link: an AT+ module's tunnel (section 2). Anyone paired gets every debug link command except STUB, BT's AT operation and DMRIP KEY, so the switch is off by default and
the menu's **Computer link** row starts off at every power-on.

The host link serves one port at a time. A request from the other port takes over only when no protocol holds the
current one (a hotspot, CPS, TNC or PPP session, or a frame under way); otherwise its bytes are dropped and counted.
Replies and output nobody asked for (the KISS TNC's received frames) go to the port of the last request. When the
Bluetooth link ends, the session on it ends too (PPP at once, with nothing sent) and the USB cable is the port again.

| Buffer | Size | Why |
|---|---|---|
| In ring | 256 B | What the peer sent until the host link task reads it |
| Out chunk | 224 B | One send. The writer fills it; the key scan sends the command set's header, the chunk and its trailer straight from it |

The writer waits while a chunk is out. An AT+ module answers each send OK or ERR within 300 ms; ERR drops the chunk
and the link. A module that doesn't answer a send frees the chunk once it is sent. A chunk the link can't carry
(`BT_DATA_NONE`) is dropped and counted refused, and the writer drops the rest of its write. A writer that waits 2 s
gives up on the rest. Over an AT+ module the reply goes in the tunnel the last payload came in (section 2). Over a Low Energy link at the default 20-byte payload per packet the link carries about 1.6 KB/s.

**Low Energy limits.** Measured on a module that bridges a Low Energy serial service:

| Limit | Effect | What the radio and the host do |
|---|---|---|
| A single write longer than 99 bytes | The module passes on only part of the write, so a `+DATA` length never completes | The parser drops a payload that gets no byte for 100 ms (`BT_STALL_MS`) and reads lines again. The host link's framing drops the cut request |
| Writes without response, 4 or more packets in a burst at the default 23-byte MTU | Data is lost | A host uses acknowledged writes of 96 bytes or less |
| Throughput at the default MTU | About 1.6 KB/s toward the host | A full debug link view takes about 15 s |
| Back-to-back acknowledged writes | The module acknowledges a write before it passes the write on, so the next write is lost | A host waits 40 ms after each write: about 0.76 KB/s toward the radio |

With these limits kept, debug link version replies, 512-byte memory reads, full views and pings all came back
complete.

**Serial bridge** (`serial_only`, section 2). The bridge sends what it holds once its UART goes quiet for about one
connection interval, and keeps only the last 120 or so bytes of a longer burst. The board writes one 20-byte packet,
then waits until 80 ms have passed (60 ms works at a 30 ms connection interval): about 250 B/s toward the host, a
full debug link view in about 50 s. Bytes that arrive while Computer link is off are read and dropped. The bridge
reports no links, so the page shows nothing connected.

## 7. Menu

Settings > Connections > Bluetooth:

| Row | Does |
|---|---|
| Bluetooth | On or Off. Off ignores the module; the module stays powered |
| Pair a device | Searches; the list shows each device found. OK connects |
| Pair a PTT button | Asks the user to press the PTT button |
| Paired devices | The paired list. A device opens Connect or Disconnect, Auto connect, its choices (Audio with `CONFIG_BT_AUDIO`, PTT and keys, Computer link with `CONFIG_BT_HOSTLINK`), and Forget |
| Disconnect all | Ends every link |
| Radio name | The name other devices see |
| Pairing PIN | 4 or 6 digits |
| PTT button press | Hold, or Toggles |
| Headset mic level, Headset volume | 5 steps (`CONFIG_BT_AUDIO`) |
| Radio speaker too | On or Off (`CONFIG_BT_AUDIO`) |
| Computer link | On or Off (`CONFIG_BT_HOSTLINK`) |

Screens: `bluetooth`, `bluetooth-found`, `bluetooth-paired`, `bluetooth-device`, `bluetooth-ask` (section 3.1). The rows that need a running module
are dimmed until one is on, with the reason in a toast. A row for something the module can't do (`hal_bt_t.lacks`,
`HAL_BT_CAP_*`: a Low Energy PTT button, the name, the PIN, the levels, a serial data link) is dimmed with "Not on
this radio", and so is a device's Computer link without a serial data link. With a serial bridge (`serial_only`) every row but
Bluetooth and Computer link is dimmed. Pair a device says "Connect from the phone or computer", since the other device
starts the link; the others say "Not on this radio". Settings are stored in `settings_t.bt_off` and `bt_flags`
([settings-store.md](settings-store.md)).

## 8. BT01 speaker microphone (`CONFIG_BT01`)

A speaker microphone's protocol plugs in behind `drivers/bluetooth/bt_spkmic.h`: binary payloads in, the next payload
due out, PTT and a key, and the screen view the core gives through `hal_bt_t.mic_view`, `mic_setting` and `mic_zone`,
and the position and time through `mic_fix`. `bt_dev.c` keeps the module, the lock and the raw log; the command set
gives the send header (`data_head`). A new protocol adds its switch to `BT_SPKMIC` and its own `bt_spkmic_<name>.c`; the
core, the command sets and the boards don't change. The BT01 is the one written so far, and works over either command
set.

`drivers/accessory/bt01.h`: one session for two transports, the microphone cable and a module's data link.
Frame: `+ADATA:00,NNN` CR LF, NNN payload bytes, CR LF, 115200 8N1 on the cable. Over an AT+ module the radio sends
`AT+ADATA=01,NNN` CR LF and the payload. The payload's first byte is its id. The radio's payloads end in an 8-bit sum
of the bytes before it, counted in NNN; the microphone's have none.

| Id | From | Payload | Radio answers |
|---|---|---|---|
| 0x01 | Microphone | `01` and 15 text bytes, a model name and " COM MODE": opens the link | `03 01 00 00` + sum |
| 0x56 | Microphone | `56 b1 b2 b3 b4` + 18 bytes. b1 PTT level (nonzero held), b2 key code in the radio's key numbering, b3 key state (1 pressed, 2 held, 0 released) | `03 56 <1 PTT taken, else 0> 00` + sum |
| 0x61 | Microphone | Keep-alive | `03 61 00 00` + sum |
| 0x03 | Either | Acknowledgment of the other side's payload | nothing |
| other | Microphone | Settings, actions, screen state | `03 <id> 00 00` + sum, no effect yet |
| 0x62 | Radio | `62` + sum: the link ended | |

Each frame restarts a 4.5 s timer. When it runs out, PTT and the key are let go, so a microphone that goes away
mid-transmission doesn't hold the transmitter on. The session stays, because the microphone is silent while idle: the
radio's pushes (a call, a channel change) still go to it. The session ends when the module goes off or no device is
linked any more. The microphone answers the radio's pushes whether or not its PTT is down, so a release lost on the way
could hold the transmitter for as long as it stays linked: a hold ends 60 s after PTT went down (`BT01_PTT_MAX`), and
the microphone's next press keys again. Only the first 6 payload bytes are read; longer frames
(up to 157 bytes) are counted past. RAM: 16 B for the session, 10 B more for a cable's frame assembler.

On FM the radio sends no call push (0x5E), only the status (0x5A), as a stock radio does: with a call push the
microphone sends hiss and no voice over Bluetooth (bench: 0 of 5 presses with voice with it, 5 of 5 without).

**Which firmware it runs.** Nothing to set: during its start-up RadioFoundry's mic firmware says hello (section 8.1), and
a stock BT01 ends the start-up without (`bt01_t.own`, `.stock`). A link that drops and comes back keeps the answer, since
the microphone doesn't start over; a new start-up decides again. A microphone that was linked before the radio started is
neither: it gets the status bits below, which RadioFoundry's firmware ignores, but no call messages. A stock one gets:

| Payload | For a stock microphone |
|---|---|
| `5A` status | Byte 4 bit 6: band B selected. Byte 5: `02` while received audio is open, never while transmitting (the microphone plays nothing without it, and blocks PTT with it). Bytes 6 and 7: `FF 8A`, `FF 86` while transmitting |
| `5E` call | Byte 1: 0 idle, 1 receiving, 2 transmitting. Byte 2: `60`. Byte 12: the slot, 0 or 1. A group call has its talkgroup in both ID fields |
| `58` talker, 112 bytes | At a digital call's start and each new ID: byte 1 `00` receiving, `81` transmitting; the other party's ID in BCD at 6-9 |
| `59` call log, 57 bytes | A received digital call: the destination in BCD at 2-5, the caller at 24-27, a count at 55 |
| `5C 03 01`, 12 bytes | A digital call's end |

A call goes in one order (`bt01_stock_push`): `5A` when it says something new, `5E`, `58`, `59`, `5A` again; at its end
`5A`, the `59` if it hasn't gone, `5C`, the idle `5E`, `5A` again. A change to an FM channel ends the call the same way,
before the new channel's records.

Names (`58` from byte 10, `59` from bytes 6 and 28) are left blank. A stock radio also sends a `5F` after a call; what it
means isn't known, so it isn't sent. The layouts come from captures between a stock radio and a stock BT01 and are
checked by a host test, not yet on a microphone.

**Clock and GPS.** The core gives the position and time once a second (`hal_bt_t.mic_fix`, `hal_bt_mic_fix_t`), with
Settings > Location > Time zone ([position.md](position.md) 5). The status's byte 3 carries the GPS state in bits 3
(GPS on: Settings > Location > GPS, or a position) and 4 (a position), in every 0x5A push and the 04 5A answer: it is
all the microphone's GPS Info goes by ("GPS not turned on" without bit 3, "No GPS Position" without bit 4). The clock
(04 51: hour, minute, second, 0, year little-endian, month, day, 0) is in local time, blank without the GPS time. The GPS
page (04 52) is zero-padded text: latitude ("30.716093N") at data byte 0, longitude ("097.939455W") at 15, speed
("V:12.4mph") at 30, altitude ("H:970ft") at 55, local date ("yy-mm-dd") at 65, time ("hh:mm:ss") at 75; blank without
a position.

Over Bluetooth the BT01 also sends text payloads, `+PTT=P`, `+PTT=R` and `+KEY=`, which the parser reads as for any
speaker microphone. The cable transport (`bt01_cable_byte`) is written and tested on the host but not yet connected
to a board's microphone UART.

### 8.1 RadioFoundry's own frames (`CONFIG_BT01_RF`)

A BT01 running RadioFoundry's mic firmware (`mic/bt01`) asks for more than the stock link carries, in frames of
its own in the same framing. A stock mic never sends the hello, so a stock mic sees nothing new; a radio
without this answers the hello as an unknown command and the mic carries on as with stock. The layout is in
`drivers/accessory/bt01_rf.h`; `tests/host/bt01RfTest.c` checks the state, zone name, message, setting and page
frames.

| Frame | From | What |
|---|---|---|
| `7F 'R' 'F' ver`, 23 bytes | mic | Hello, sent before the start-up check ends. Answer `03 7F 'R' ver`; from then on the radio sends state frames |
| `70 ver ...`, 64 bytes | radio | The radio's state: receiving / transmitting, the signal in dBm while receiving, the supply in mV, the channel's encryption (a short badge: `AES256` on an AES-256 channel, else `Priv` with a privacy key loaded), the caller's DMR ID and name (talker alias, else the contact), the band receiving in dual watch, the messages not read yet, and the channel's line for the mic's home screen (18 bytes: `TG 9 CC1 TS2` on DMR, the tone on FM, empty otherwise). Once a second, four times a second while receiving; not acknowledged |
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
| `7B level`, 23 bytes | mic | Its own volume, 0 off or 1-10, at the hello and on each change. Answer `03 7B`. While received audio goes to the mic alone (section 5) the radio's level follows it, where the board can (its level device: 1-10 onto its own steps); the knobs again once the path goes. A new link starts on the knobs until its mic says (an older mic never does) |

The radio's frames are filled by the UI task (`core/ui/ui_bt01_rf.c`) and handed to the module's driver
(`hal_bt_t.mic_rf_frame`, `bt_mic_rf_frame`): one slot, the latest wins, sent between the BT01's own payloads. The
mic's requests are answered by the driver (`bt01_rf_request`, `bt_spkmic_bt01.c`) and taken by the UI task one at a
time (`hal_bt_t.mic_rf_take`); one not taken yet makes the next answer busy. A new link (`01`), or the module off,
stops the frames until the next hello.

## 9. RAM

Fixed sizes, no per-feature rings:

| Item | Bytes | Why this size |
|---|---|---|
| Parser line | 64 | Every field parsed sits in the first 64 bytes of a line |
| Scan list | 4 × 29 | A screen's rows; a full list keeps the strongest |
| Linked list | 2 × 29 | A PTT button and one other device; a data link has no entry |
| Request line | 48 | The longest command, the name set |
| Host link | 256 + 224 | Section 6 (`CONFIG_BT_HOSTLINK` only) |
| Raw log | 8 × 48 | Bring-up only (`CONFIG_BT_HOSTLINK`) |
| BT01 session | 16 | Section 8 |
| Session | 20 | The state, step and timers every command set shares |
| AT+ command set | 20 + 12 | Its tunnel, APRS and module state; the request queue |

One command set is built per board, so only its row counts.

The paired list lives in the codeplug; the menu shares one 48-byte text buffer between its screens.

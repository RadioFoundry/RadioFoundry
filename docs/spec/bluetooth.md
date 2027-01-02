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
payload came in, so the same code serves a peer on either; once the host has written over Low Energy, its answers stay
in that tunnel whatever came in last. A Low Energy serial link reports `+CONN:<address>,SPP`
and `+DISC:<address>,SPP`: these mark the data link up and down and leave other links alone. A Low Energy payload
with no such line seen (it was lost) is an unknown device's: it gets nothing, and no answer goes back. A module may
report an address with its bytes in reverse order.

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

The rows are Pair and Don't pair. For a kind that can carry the Computer link (phone, computer, unknown), on a module
that carries data, they are Pair, Computer link and Don't pair: the cursor starts on Pair, so a habitual OK never gives
a device the host link. Computer link adds that choice to the kind's defaults and turns on the radio's Computer link
setting, which gives the link back to every paired device allowed it, as turning the row on does. A device already on
the list (paired from a search while the question showed) keeps its own choices, and the setting stays as it was. The rows are fixed
when the question opens: a module that gains or loses data while it shows moves no answer under the cursor. Pair puts the device on the list with its kind's defaults. The answer applies to the link the device has: it needs no reconnect. Don't pair or Back refuses it. A device that leaves before
the answer ends the question. The core goes through the linked devices again only when the links change (a new
link, one that ends, a data link's kind learned from the payloads), after an answer, a search, a Connect or a
Forget: the paired list is read from the codeplug area then, not every second. Each time, every linked device is told
what it may do, nothing included: the driver holds a new link's data back until it has been told.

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
| Forget all devices | Every paired list entry removed and every link ended, after a question (screen `bluetooth-forget-all`, defaults to No). Each linked device is refused until its link has ended, so none that links again is asked about |
| Name, PIN | Set on both the classic and the Low Energy side, then read back |
| Levels | The headset's microphone and speaker gain, 5 steps mapped to the module's range |

Each request sets a bit; a request asked again before its command goes out is sent once.

## 5. Audio (`CONFIG_BT_AUDIO`)

The audio path follows the radio: transmitting from a headset's microphone opens the link and its microphone path,
receiving to a headset or headphones opens the link and its speaker path. Between the two the link stays open 5 s,
so a reply right after an over doesn't wait for the link. The board routes the radio's audio to the module and
back (`bt_port_t` route). **Radio speaker too** keeps the radio's own speaker playing with a headset linked.

The path's switches (`AT+AUDIO`, `AT+SPKEN`, `AT+MICEN`) go while audio is live: they are the only commands that do
(the rest wait for quiet), since the radio's transmission or received audio is what opens the path.

Where the module hears only one of two receivers, the board runs dual watch on that one alone while a linked device
plays the received audio (`bt_dev_audio_out`), so it alternates onto the channel with activity. The radios with the
hands-free path are the `BT_AUDIO` row of [feature-matrix.md](../feature-matrix.md); how each switches it is in its
board's route (`bt_port_t` route).

## 6. Host link (`CONFIG_BT_HOSTLINK`)

A paired phone or computer allowed **Computer link** (section 3.1) gets the same host link as the USB cable (debug
link, CPS, KISS TNC, PPP) through the module's serial data link: an AT+ module's tunnel (section 2). A device with
the link gets every debug link command except STUB, BT's AT operation and DMRIP KEY, so the radio's **Computer link**
row is off until the user turns it on, and only a device the user allowed it to gets the link: a paired device's
Computer link choice is off unless the user picked it, in the pairing question or the device's menu. The row's setting
is stored ([settings-store.md](settings-store.md), `sound_flags` bit 2), so the link comes back after a restart for
those devices only. Forget or the device's menu takes it from one device, the row from all.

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
gives up on the rest. Over an AT+ module the reply goes in the tunnel the last payload came in, a Low Energy host's own once it has written there (section 2). Whether the host link is up and may write follows the host's own rights once it has written over Low Energy, so a speaker microphone's payload in the classic tunnel doesn't take it away. Over a Low Energy link at the default 20-byte payload per packet the link carries about 1.6 KB/s.

**Low Energy limits.** Measured on a module that bridges a Low Energy serial service:

| Limit | Effect | What the radio and the host do |
|---|---|---|
| A single write longer than 99 bytes | The module passes on only part of the write, so a `+DATA` length never completes | The parser drops every byte from a longer write's header until none came for 100 ms (`BT_STALL_MS`), then reads lines again. The host link's framing drops the cut request |
| Writes without response, 4 or more packets in a burst at the default 23-byte MTU | Data is lost | A host uses acknowledged writes of 96 bytes or less |
| Throughput at the default MTU | About 1.6 KB/s toward the host | A full debug link view takes about 15 s |
| Back-to-back acknowledged writes | The module acknowledges a write before it passes the write on, so the next write is lost | A host waits 40 ms after each write: about 0.76 KB/s toward the radio |

**What a device writes is never read as the module's lines.** The parser follows a payload by its count. When the count
can't be trusted (a write over 99 bytes, a receive error in a payload or a possible header), it drops bytes until the
line was quiet for 20 ms: the module passes each write on in one burst, and a host writes every 40 ms or more, so one
error costs one write, not the session. The quiet is timed from the last byte, and the first byte after it ends the
skip, so a late poll can't make it run into the next write. The bytes dropped may have held a link's start or end, so once the line is
quiet the radio asks the module which links are up (`AT+CONN?`), as it does after a line lost to a receive error. It
asks once for a burst of losses, 500 ms after the last (`BT_AT_LOST_MS`), so the answer isn't lost in the same burst,
and each question doubles the next wait, to 32 s: while bytes keep being lost, each answer may be lost too. A minute
with nothing lost starts the wait over. A
role with none up ends the links that came up in that role, whatever kind of device they are: a phone found by a search
and linked as a hands-free device isn't the host. The host may show in the answer's host line too, and gets no second
entry for it. Only an empty serial line (`SPP`) or the host's `+DISC` ends the host: whether the module lists a Low
Energy host in its host line isn't known, and an empty one would end a transfer. Either ends the host alone, never a
classic device linked in the host role. An entry a query gave the host (in the host role) before its own `+CONN` came ends at that line,
or at the host's end if the line was lost; the same device's hands-free link, a phone's with its serial app open, stays: its rights would otherwise join every classic link's. A role with nothing up, the answer's usual line, leaves a held speaker mic
PTT and Monitor alone; they end when a link that may have sent them ends. A lost end of one of two links in the same role stays until that role's next change. A payload that gets
no byte for 100 ms is dropped too. Dropped bytes may have held a
release, which a module sends once, so a held PTT is let go; a press that latches stays, as the press meant to end it
would key again.

An APRS add-on board passes each packet it hears on as `+APRS:`, the flag 0x7E, the AX.25 frame with its FCS, and the
flag, with no length and no byte stuffing. A `~` in the packet's text is the same byte as the flag, and the text before
it can carry a good FCS, so no flag proves the end. The board sends a frame in one burst, so the frame ends at 20 ms of
quiet (`BT_SKIP_QUIET_MS`), timed at the next byte or at the poll: a host writes every 40 ms or more, so its next write
or a microphone's press after the packet is read whole. What follows the last flag within the burst is read as the
module's lines if it ends in LF. No byte in the frame can end it sooner, as a packet's text could carry any of them.

**Whose payload it is.** A payload names no device. While a classic device that is allowed nothing is linked, listed or
not, the data link may do nothing: no PTT, keys, speaker microphone session or host link from it. The number in a
tunnel's header is not known to tell two peers apart, so an allowed microphone is blocked too until the other device
leaves. That holds for a device the user refused too, which stays linked when ending its link would end the
microphone's: letting the microphone's rights through would give them to whatever the refused device sends. A device
that just linked has no rights until the core judges it, at its next policy run: until then the data link may do
nothing new either, but a PTT the microphone already holds stays held until it is let go, so a headset coming back
into range doesn't cut a transmission. That holds for its PTT line (`+PTT=P`) and its binary key events alike, and for a microphone still of a headset's class
(found by a search, not yet known by its opening). A
refusal lets it go, and rights given later key nothing until the next press. A press made while the link waits, its
Monitor key too, is let go the same way. The PTT
button's own line still counts. A microphone that opened its link beside another device gets its kind once it is the
only one it can be and sends its own PTT or key: a device that stays when another left is never taken for it. Its opening and a `+PTT=`
or `+KEY=` line count for that only while no other device that writes in the classic tunnel (a phone, a host that
hasn't written over Low Energy) is linked, as the line may be that device's.

The classic tunnel doesn't name its sender, so a payload there gets one rule (`bt_classic_uses`): a right holds only
if every device that could have sent the payload has it. Each linked classic device counts for what its kind may send
(`bt_kinds[].sends`), and the host (`+CONN:<address>,SPP`, a Low Energy or a classic serial app: the module names both
the same way) counts until it writes in the Low Energy tunnel. A payload there is the host's, and from then on classic
payloads are never its own. Nothing at all while any classic link is unknown: one with no entry on the list, refused,
or not yet judged, whatever its kind, as a device reports its own class. One device may hold several links (the host
role, `HOST...`, and a classic one, `AG`): its one entry notes each and goes with the last, and each link's end lets go
of what came over it (`bt_role_end`). The host's serial link line (`SPP`) takes over the host role of an entry a query
gave it before that line came.

| Kind | Counts for |
|---|---|
| Speaker microphone, phone, a device of no known kind | every right |
| Headset | audio, PTT and keys: a microphone found by a search has a headset's class, but sends no host link bytes |
| Car kit, headphones, the PTT button (Low Energy) | nothing: they don't write in the classic tunnel (a refused car kit or headphones still stop it, as above) |

So a microphone allowed PTT beside a phone allowed only the Computer link gets neither, and beside a device of no known
kind it keys only once that device is allowed PTT too. A headset allowed audio only keeps PTT off but leaves the
Computer link to a host or phone app, which means a device that reports a headset's class can use that link through
the classic tunnel.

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
due out, PTT and a key, and the screen view the core gives through `hal_bt_t.mic_view`, `mic_setting` and `mic_zone`.
`bt_dev.c` keeps the module, the lock and the raw log; the command set gives the send header (`data_head`). A new
protocol adds its switch to `BT_SPKMIC` and its own `bt_spkmic_<name>.c`; the core, the command sets and the boards don't
change. The BT01 is the one written so far, and works over either command set.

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
mid-transmission doesn't hold the transmitter on. Lost bytes let them go too, as its release may have been among them. The session stays, because the microphone is silent while idle: the
radio's pushes (a call, a channel change) still go to it. The session ends when the module goes off or the microphone's
link ends. While the data link is not allowed **PTT and keys** (section 3.1), as while another device without rights is
linked (section 6), the session waits: PTT and the key are let go, payloads are dropped, so they can't change the zone,
channel or brightness, and nothing is sent. The opening is the exception: whether the
microphone repeats it isn't known, so one that comes before the right is kept and answered once the right is given,
unless a classic link ended since (the one left may not be the microphone). Only the first 6 payload bytes are read; longer frames
(up to 157 bytes) are counted past. RAM: 16 B for the session, 10 B more for a cable's frame assembler.

Over Bluetooth the BT01 also sends text payloads, `+PTT=P`, `+PTT=R` and `+KEY=`, which the parser reads as for any
speaker microphone. The cable transport (`bt01_cable_byte`) is written and tested on the host but not yet connected
to a board's microphone UART.

## 9. RAM

Fixed sizes, no per-feature rings:

| Item | Bytes | Why this size |
|---|---|---|
| Parser line | 64 | Every field parsed sits in the first 64 bytes of a line |
| Scan list | 4 × 31 | A screen's rows; a full list keeps the strongest |
| Linked list | 3 × 31 | One per module role: a PTT button, a hands-free device, a classic host; a data link has no entry. A classic device past it goes on the off list, and the classic tunnel may do nothing while it is linked |
| Request line | 48 | The longest command, the name set |
| Host link | 256 + 224 | Section 6 (`CONFIG_BT_HOSTLINK` only) |
| Raw log | 8 × 48 | Bring-up only (`CONFIG_BT_HOSTLINK`) |
| BT01 session | 16 | Section 8 |
| Session | 20 | The state, step and timers every command set shares |
| AT+ command set | 20 + 12 | Its tunnel, APRS and module state; the request queue |

One command set is built per board, so only its row counts.

The paired list lives in the codeplug; the menu shares one 48-byte text buffer between its screens.

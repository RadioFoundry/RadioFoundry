<!-- SPDX-License-Identifier: MIT -->

# USB debug link

A small framed protocol on the radio's host port (USB CDC-ACM on radios with USB, a UART otherwise) for bench
automation: read the
firmware version, the diagnostics counters and the radio's state, reset counters, take screenshots, press keys, key
PTT with a firmware time-out, send radio requests, read a log ring, read the chip's identity and option bytes, read
internal flash and the other read-only memories, and reboot. It lives beside the MMDVM hotspot and the
open-firmware CPS protocol on the same port (`core/hostlink`), and it never changes the host link's mode.

- Firmware: `core/debuglink/` (switch `CONFIG_DEBUGLINK`, default on with `CONFIG_HOSTLINK`), key injection in
  `core/input/input_task.c`, the hook in `core/hostlink/hostlink.c`.
- Chip commands: the portable checks in `core/debuglink/dl_chip.c` (host tested), the platform side in `hal/hal_system.h`
  (`board.system`) and the platform's implementation (`platform/stm32f4/sysboot.c`, `platform/hrc7000/system.c`).
- Host: `tools/rfoundry_debug.py` (command line and Python module), `tests/hil/` (pytest hardware-in-the-loop tests).
- Other transports: over the air (section 7) and a board's second port, a Bluetooth serial link (section 8).

## 1. Coexistence on the host port

The host link sends each request to one protocol by its first byte (`hostlink.h`):

| First byte | Protocol |
|---|---|
| `0xE0` | MMDVM: enters hotspot mode, on a plausible length and command |
| ASCII letters (`R`, `W`, `X`, `C`, `D`, ...) | open-firmware CPS (`open-firmware-cps.md` 2) |
| `0xA5` followed by `0x5A` | the debug link |
| `0x7E` | PPP (`CONFIG_NET_PPP`): the port goes to PPP, `ppp.md` 4; the debug link then answers over UDP |

`0xA5` is not printable ASCII and not `0xE0`, so it can't start a request of the other two. A debug frame is
recognized where a request may begin:

- **Idle** (no session): always.
- **CPS session**: when the CPS engine holds no part of a request, or after the 3 ms of quiet that starts a new CPS
  request (bytes inside a CPS write may be anything).
- **Hotspot mode**: only between MMDVM frames, when the MMDVM framer is waiting for `0xE0` and would discard the byte
  as junk anyway. MMDVM frames before and after a debug frame in the same USB packet are handled as usual. The debug
  link answers in hotspot mode; its replies go out between MMDVM replies (one task writes both, so they never
  interleave). Debug frames do not count as MMDVM traffic: they don't keep hotspot mode alive and don't enter it.
  In practice only a test tool that speaks both protocols on one open port sees this (the port has one owner).

Once `A5 5A` has been seen, the following bytes belong to the debug frame until it is complete or until
200 ms pass without a byte (the partial frame is then dropped and counted as a time-out). If the byte after `0xA5` is
not `0x5A`, only the `0xA5` is consumed and the next byte goes to the normal dispatch.

Commands run in the host link task. Each is short: no command waits for another task (radio requests are queued
to the radio core, key holds are timed by the input task), and a reply is at most 1032 bytes on the wire.

## 2. Framing

Both directions use the same frame:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `0xA5` |
| 1 | 1 | `0x5A` |
| 2 | 1 | command; replies: command \| `0x80` |
| 3 | 1 | sequence number, chosen by the host, echoed in the reply |
| 4 | 2 | payload length, little endian. Requests at most 64 (272 in `CONFIG_FOTA` builds, for one FOTA chunk), replies at most 1024 |
| 6 | n | payload |
| 6+n | 2 | CRC, little endian |

The CRC is CRC-16/CCITT-FALSE (polynomial `0x1021`, initial value `0xFFFF`, no reflection, no final XOR; the check
value of `123456789` is `0x29B1`) over the bytes from the command to the end of the payload.

Every reply payload starts with a status byte:

| Status | Meaning |
|---|---|
| 0 | OK |
| 1 | unknown command |
| 2 | bad argument (wrong length, value out of range) |
| 3 | busy: try again shortly (an injected key is still held, the 40 ms gap after it, or the radio request rate limit) |
| 4 | unavailable: not built in, or nothing to act on (no display, no key for that action) |
| 5 | bad CRC (error frames only) |
| 6 | request too long (error frames only) |
| 7 | refused: a safety check said no (READ_MEM outside the readable ranges, the REBOOT gate; 3.11) |

A request that can't be decoded gets an **error frame**: command `0xFF`, the request's sequence number as far as
it was received, payload = status (5 or 6) and the command byte received. A request longer than the limit is
answered as soon as its length field arrives; the parser then resynchronizes on the bytes that follow (they are not
skipped, since they may belong to another protocol).

All multi-byte numbers are little endian. Text is ASCII, lines end with `\n`.

## 3. Commands

| Cmd | Name | Request payload | Reply payload after the status |
|---|---|---|---|
| `0x01` | PING | anything, up to 64 bytes | the same bytes |
| `0x02` | VERSION | none, or part u8 (3.1) | key=value text (3.1) |
| `0x03` | GET_DIAG | [first line u8], default 0 | ms u32, next u8, text lines (3.2) |
| `0x04` | RESET_COUNTERS | none | ms u32: the firmware clock at the reset |
| `0x05` | SCREENSHOT | offset u32 + format u8 (packed); none, or offset u32 + length u16 (RGB565) | the frame buffer header and a chunk (3.3) |
| `0x06` | KEY | kind u8 + arguments (3.4) | none |
| `0x07` | PTT | down u8 [+ max ms u16] | the time-out applied, ms u16 (3.5) |
| `0x08` | GET_LOG | none | dropped u32, more u8, text lines (3.6) |
| `0x09` | GET_VIEW | section u8 [+ offset u16 + limit u16 + key prefix] | ms u32, next section u8, key=value text (3.7) |
| `0x0A` | RADIO | operation u8 + arguments (3.8) | none |
| `0x0B` | INFO_CHIP | none | chip ID, flash size, UID, option bytes decoded (3.9) |
| `0x0C` | READ_MEM | address u32 + length u16 | address u32, the bytes (3.10) |
| `0x0D` | REBOOT | mode u8 + token u32 | reason u8 (3.11) |
| `0x0E` | DMR_DATA | operation u8 + arguments (3.12) | none, or an inbox message (3.12) |
| `0x0F` | STORAGE | operation u8 + arguments (3.13) | region info, SPI flash bytes, or a reason (3.13) |
| `0x10` | AUDIO_PROBE | operation u8 + arguments (3.14); `CONFIG_BENCH_DIAG` builds with DMR only, else status 4 | levels, a register value, or a PCM block (3.14) |
| `0x11` | APRS | operation u8 + arguments (3.16) | none (3.16) |
| `0x15` | SPLIT | operation u8 + arguments (3.15); only in `CONFIG_HOTSPOT_SPLIT` builds, unknown otherwise | none, or the split view text (3.15) |
| `0x19` | SNMP | operation u8 + arguments (3.17) | none (3.17) |
| `0x1A` | STUB | operation u8 + arguments (3.18); `CONFIG_STUB_ENTRY` builds on a supported SoC, else status 4 | region info, progress, or a reason (3.18) |
| `0x1B` | CRASH | operation u8 + arguments (3.19); `CONFIG_CRASH_LOG` builds, else status 4 | none (3.19) |
| `0x1C` | CODEPLUG | operation u8 + arguments (3.20); `CONFIG_CPS_FAST` builds, else status 4 | layout, block sums, an LZ4 stream, or a reason (3.20) |
| `0x1D` | WATCHDOG | operation u8 + arguments (3.21); status 4 only from an older build without the watchdog | none (3.21) |
| `0x1E` | RX2 | operation u8 + arguments (3.22) | flags, or the second SoC's reply (3.22) |
| `0x1F` | IDDB | DMR ID u32 (3.23); `CONFIG_DMR` builds, else status 4 | format u8, records u32, found u8, text (3.23) |
| `0x20` | CHIP_REG | chip u8, page u8, register u8 [+ value u32 or length u8]; or chip `0xFF`, address u32 [+ value u32]; or chip `0xFE`, operation u8 + arguments (3.24) | the register's value u32, or its bytes; for chip `0xFE`, the value read back or a pin's state (3.24) |
| `0x21` | HWOPT | operation u8 + arguments (3.25) | the options as key=value text, or none (3.25) |
| `0x22` | T3 | operation u8 + arguments (3.26); `CONFIG_DMR_TRUNK` builds, else status 4 | none |
| `0x23` | CPKV | operation u8, key u16 + arguments (3.27); builds with the DMR data core or Tier III trunking, else status 4 | GET: the value (3.27) |
| `0x24` | AIR | operation u8 + arguments (3.28); `CONFIG_BENCH_DIAG` builds with P25, NXDN or YSF, else status 1 | samples, receive chunks, the session's fit, or none (3.28) |
| `0x25` | SUPPORT | operation u8 (3.29); `CONFIG_SUPPORT_INFO` builds, else status 4 | key=value text (3.29) |
| `0x26` | SATELLITE | operation u8 + arguments (3.30); `CONFIG_SATELLITE_TLE` builds only | capability, inventory, or transaction result (3.30) |
| `0x27` | DETOUR | operation u8 + arguments (7.4); `CONFIG_DEBUGLINK_DMRIP` builds, else unknown command | the deadline, the detour's state, or none (7.4) |
| `0x28` | DMRIP | operation u8 + arguments (7.5); `CONFIG_DEBUGLINK_DMRIP` builds, else unknown command | the transport's state, or none (7.5) |
| `0x29` | LINK_HOLD | on u8, optional watch seconds u16 (3.31) | none |
| `0x2A` | BT | operation u8 + arguments (3.32); `CONFIG_BT_HOSTLINK` builds, else unavailable | none, or the raw log as `key=value` text (3.32) |
| `0x2B` | FOTA | operation u8 + arguments (3.33); `CONFIG_FOTA` builds, else unknown command | the transfer engine's reply (3.33) |

### 3.1 VERSION

Example from an STM32F4 radio (`<profile>` stands for the codec profile id):

```
proto=1                 protocol version (this document)
view=7                  GET_VIEW record version (3.7)
git=5277f73a            firmware git hash
git_time=1761840000     the commit's time (a dirty build's: the build's), Unix seconds; absent without git
release=v26.11          release name; only in a build of a release tag
source=official         where the build came from ([support-info.md](support-info.md) 1)
repo=RadioFoundry/RadioFoundry  the repository it names; absent when unknown
board=XR-100UV
features=FM,SUBTONE,DMR,DMR_PRIVACY,...,USB,HOSTLINK,DEBUGLINK
codec=<profile>-s11  the codec profile found in flash (below)
display=160x120x16      panel width x height x bpp
inset=5,5,5,5           safe area insets: top, bottom, left, right
uptime_ms=123456
req_max=64
reply_max=1024
inject_max_ms=10000     longest hold of an injected key, PTT included
tone_burst_max_ms=10000 longest tone burst (RADIO op 23); only in builds with CONFIG_FM_TX_TONES
start=en                the language the radio starts in until the user picks one (ISO 639-1)
preset=amateur          the build's preset: full, a release variant, or custom
off=BENCH_DIAG,FONT_AA  the switches the radio could have that this build left off; may be empty
```

`release=` is the release name (`RFOUNDRY_RELEASE`, [release.md](../dev/release.md#release-names)), present only when
the image was built from a release tag; `git=` is always the commit. A host shows the release name when there is one.
`source=` is `official`, `service`, `pr`, `local`, `fork` or `unknown`, and `repo=` the repository the build names
([support-info.md](support-info.md) 1). Both are what the build says of itself: a host proves an image is ours by its
hash (3.29), not by these.
`git_time=` is the commit's committer time (`RFOUNDRY_GIT_TIME`), so a clean build stays reproducible; a build with
local changes (`-dirty`) carries its build time instead, since its code is newer than the commit. A host compares it with a release's `git_time` to tell whether a build that isn't a release is older than that release.

`features=` names only some of the build's switches. `P25` is in it only where the board runs P25 (a build with
`CONFIG_P25` on a board whose air interface receives it, [p25.md](p25.md) 7.1), so the Codeplug Editor offers P25
channels only for such a radio. `NXDN` likewise: a build with `CONFIG_NXDN` on a board whose air interface carries
it at either rate ([nxdn.md](nxdn.md) 6). `YSF` too: a build with `CONFIG_YSF` on a board whose air interface
carries it ([ysf.md](ysf.md) 5). `M17` likewise requires a build with `CONFIG_M17` on a board whose air
interface receives or transmits it ([m17.md](m17.md) 10). `M17_CONTACTS` follows it when the build has
`CONFIG_M17_CONTACTS`: a host writes M17 contact records ([m17-codeplug.md](m17-codeplug.md) 5) only to a radio that
lists it, since older firmware reads such a slot as empty and its New contact may overwrite it. `APRS_CPS` is no
switch: every build lists it, since firmware that reads APRS records now reads the CPS's form too
([open-firmware-cps.md](open-firmware-cps.md) 7.3.8). `BT_HOSTLINK` is in it when the debug link runs over Bluetooth
(`CONFIG_BT_HOSTLINK`), so `tools/fota/fota_push.py` can keep that way in ([fota.md](fota.md) 9). `off=` lists every
switch in `config/features.mk` `FEATURES`
that the build left off, except those the board can't have or hasn't written (`BOARD_UNSUPPORTED`,
`BOARD_NOT_WRITTEN`). With it a host knows the whole build: the web installer's update keeps a custom build's choices
by it. `preset=` is the release variant the image was built as (`VARIANT`, `full` without one), or `custom` when a
switch was set on the make command line. The build service sets every switch on the command line; when they equal
a variant's, the start language aside, it also sets `RFOUNDRY_PRESET` to that variant, so the build says it.
`start=` is the build's start language (`CONFIG_LANG_DEFAULT_<CODE>`, `en` without one): the language shown until
the user picks one in Settings. `off=` can't carry it, since a start-language switch added after the build is in
neither list, and an update keeps it; builds before it don't send it. `preset=` and `off=` come last, so a list
too long for the reply drops only itself. With the request byte `1` (`DL_VERSION_BUILD`) the reply is `start=`,
`preset=` and `off=` alone, which leaves nearly 1,000 bytes for the list. A host asks for it when `preset=` comes
without `off=`. Older firmware ignores the byte and sends the full reply again; so does a build for any other value. Older builds send neither. All three come from `core/hostlink/build_info.c`, as
does `features=`, and a build without the debug link sends them too, from the stub entry's listener
([stub-entry.md](stub-entry.md) 2).

When enabled, `SATELLITE_TLE` is included in `features=`. The web flasher also probes the satellite `INFO` operation
so it can recognize older builds that do not report this feature.

`codec=` is the board's own check of the codec in flash, the same one that decides whether DMR voice runs: a
profile id (`<profile>-s11` on an STM32F4 radio: the descriptor is valid and the signature word and the CRC-32 of
every codec window match the codec as the merge places it, code in sector 11, as
[codec-placement.md](codec-placement.md) "STM32 radios" describes;
`<board id>-<build>` on an HR_C7000 radio: the codec slot is valid, and the build is the version of the stock file it
was carved from), `absent` (the board has a
vocoder but the check failed: erased, another stock version, damaged; DMR voice then doesn't run and
`dmr.codec` is 0), `present` (a valid codec whose board names no profile) or `none` (built without DMR). On a board
whose modem plays the voice (`CAP_MODEM_VOICE`, no codec in flash, `dmr.codec` 1) it is the modem's own software
version as `<chip>-<version>` (`board_t.modem_codec`), or `<chip>-unknown` until the modem has answered: the board asks
once the DMR engine runs after a boot. It describes flash, not whether voice can run at that moment: after the
HR_C7000 stub entry has stopped the codec (its RAM is the stub's), the profile id is still reported. The first request after boot may take some 20 ms longer while the board
computes the CRCs. Apart from the modem's version it reads flash only. `tools/rfoundry` asks for it before flashing to decide whether the codec
sectors can be left alone ([docs/dev/release.md](../dev/release.md)). A build from before the STM32 codec moved
reports the stock id (the profile without `-s11`) for the codec at its stock addresses, so the flashing tools
know the new layout doesn't hold it.

Unknown keys must be ignored by hosts; keys may be added without a version change.

### 3.2 GET_DIAG

The diagnostics as text lines, numbered from 0, with the firmware's millisecond clock at the time of reading, so a
host can compute rates between two reads:

| Lines | Content |
|---|---|
| 0, 1 | the radio core's summary: `radio FM MEM ch 12 'Name' 462.56250 RX`, `radio rssi -95 nz 30 sq 3 pw 1W tx 0ms` |
| 2-5 (DMR builds) | the DMR voice path: `call rx= play= late= tx= deny=`, `call vb= lost= dup= enc= txu= evq=`, `voice in= play= conc= sil= und=`, `voice ovf= bad= lost= bits= q= calls=` (the same counters with full names are in the `dmr_stats` view section) |
| then | the board's diagnostics lines (`board.diag_line(0..)`, the radio's diagnostics page) |

The reply holds as many whole lines as fit from `first`; `next` is the line to ask for next, `0xFF` when the last
line was sent. The board lines are each board's own. On the HR_C6000 boards they start with the slot engine counters (`V<voice> H<headers>
T<terminators> I<idle>`, `C<csbk> D<data> crc<errors> rc<rc>`, ...) and end with the readings and the audio counters
(`aud blk ov dr`).

### 3.3 SCREENSHOT

Two forms. The packed form sends the frame buffer at the panel's own depth, LZ4 packed: a tenth to a thirtieth of
the RGB565 form's bytes on the UI's screens. A 160 x 128 16-color frame is about 2.3 KB instead of 40 KB, and one
read is enough: 0.2 s instead of 7 s at 115200 baud. The RGB565 form is the original one. Firmware before the packed
form answers a packed request with BAD_ARG, and the host falls back to the RGB565 form.

#### Packed form

Request: offset u32 into the stream, format u8 = 3. Reply after the status:

| Offset | Size | Field |
|---|---|---|
| 1 | 2 | width (the whole panel, insets included) |
| 3 | 2 | height |
| 5 | 1 | bpp: 1, 4 or 16, the frame buffer's own |
| 6 | 1 | format: 3 |
| 7 | 4 | insets: top, bottom, left, right |
| 11 | 4 | stream length |
| 15 | 4 | offset of this chunk in the stream |
| 19 | 4 | frame buffer bytes the stream decodes to |
| 23 | 4 | frame count: frames the UI has started drawing |
| 27 | 1 | flags: bit 0, a frame is being drawn; bit 1, the frame buffer holds the safe area only (below) |
| 28 | 32 | bpp 4 only: the palette, 16 RGB565 colors (0 for an entry not set) |
| 28 or 60 | n | the chunk, at most 1000 bytes |

The stream is one LZ4 block (the public LZ4 block format) of the whole frame buffer, encoded again for each request
by the encoder of the fast codeplug protocol ([cps-fast.md](cps-fast.md) 5). The frame buffer is rows of stride
bytes, top row first:

| bpp | Stride | Pixels |
|---|---|---|
| 1 | (width + 7) / 8 | MSB left, 1 = ink |
| 4 | (width + 1) / 2 | high nibble left, a palette index |
| 16 | width x 2 | RGB565 little endian |

With flag bit 1 (a board's `hal_display_t.fb_safe_area`, bpp 4 only) the frame buffer is the safe area alone: width −
left − right pixels a row, height − top − bottom rows, the stride from that width. The insets are not in it; the panel
shows them black, and the host puts them back in black around the frame buffer, so a capture is the whole panel either
way. Firmware before the bit sends the whole panel and never sets it.

The host asks for offset 0, then each next offset until it has the stream length. The chunks are one frame when the
frame count is the same in the first and the last reply and neither says a frame is being drawn. Otherwise the host
reads again (`rfoundry_debug.py screenshot`, `--tries`, default 4). It also starts over when the frame count or the
stream length changes between replies, or when an offset past the end of a new frame's stream answers BAD_ARG. A
frame buffer over 65535 bytes (no panel today) answers UNAVAILABLE, and the host uses the RGB565 form.

#### RGB565 form

Request: none (header only), or offset u32 and length u16 (at most 1000 bytes per reply). Reply after the status:

| Offset | Size | Field |
|---|---|---|
| 1 | 2 | width (the whole panel, insets included) |
| 3 | 2 | height |
| 5 | 1 | bpp (16 for a 16-color panel too: it is sent as RGB565) |
| 6 | 1 | format: 1 = RGB565 little endian, row-major; 2 = 1 bpp rows of (width + 7) / 8 bytes, MSB left |
| 7 | 4 | insets: top, bottom, left, right |
| 11 | 4 | total frame buffer bytes |
| 15 | 4 | offset of this chunk |
| 19 | n | the chunk |

A 16-color frame buffer (bpp 4) is converted through its palette as each chunk is read, so the host sees
an RGB565 frame of width x height x 2 bytes. The chunks carry no frame count, so a host reads the whole buffer twice
and repeats until two reads agree, which gives a consistent image unless the screen changes continuously (a running
timer).

#### Both forms

The chunks are read live from the UI's frame buffer, without a lock (the UI task owns it, and a 38 KB copy would not
fit in RAM). While a capture is read the UI does not redraw: every SCREENSHOT request holds redraws for 1 s, and the
request that returns the last chunk for 250 ms, long enough for a second read to start. A key or radio request in
that time changes the UI's state (`ui.screen` in GET_VIEW) at once, but its screen is drawn only when the hold lapses, so
a host that captures a new screen waits for the hold to end (`tests/hil/rfoundry_hil.py`: `Radio.screenshot` and
`shot_until`). Firmware before this rule held for 1 s after the last chunk too.

### 3.4 KEY

Injected keys go through the same path as the radio's own keys: their physical key bits are ORed into the input
task's scan, so debounce, the gesture engine (PRESS / LONG / REPEAT), the PTT and MONITOR edges to the radio core,
and the UI's idle and backlight time all behave as for a real key. `input_last_source()` tells the UI that the last
activity came from the host.

| Kind | Arguments | Effect |
|---|---|---|
| 0 | action u8, gesture u8, value i8 | a logical action (below) with a gesture: PRESS holds the key that gives it for 80 ms, LONG for 720 ms (released after the LONG event), REPEAT for 720 ms + value x 120 ms; DOWN / UP hold and release a raw-edge key (MONITOR; PTT goes to the PTT slot with the 10 s time-out); `enc` with DOWN adds value detents. An action no key gives (e.g. left / right on a radio without those keys) goes straight to the UI's event queue |
| 1 | mask u32, hold ms u16 | hold the board's physical key bits for hold ms |
| 2 | none | wake: counts as key activity without an event, so the backlight comes on (the UI drops the first key after the backlight went off) |
| 3 | action u8, hold ms u16 | hold the key that gives the action for hold ms, whatever gesture that makes |

Actions (`hal_input.h`): 1 up, 2 down, 3 left, 4 right, 5 select, 6 back, 7 quick, 8 context, 9-18 digits 0-9,
19 ptt, 20 monitor, 21 talk target, 22 emergency, 23 enc (encoder step), 24-27 user 1-4. Gestures: 0 PRESS, 1 LONG,
2 REPEAT, 3 DOWN, 4 UP.

Rate limit: one injected key at a time. While one is held, and for 40 ms after its release (two scans for the
debounce to see it released), KEY answers busy (3). Every hold is capped at 10 s. Both also count key scans: a hold
ends only after three scans have seen the key, and the next starts only after three scans have seen it released. A
scan can run late (a key matrix on the LCD data lines is busy for a whole redraw), and a hold measured in ms
alone ended before the debounce saw it: the press was lost.

### 3.5 PTT

`down` = 1 holds the PTT key, 0 releases it. The optional max ms (default and maximum 10000) is a time-out kept by
the input task: the PTT is released when it expires even if the host never sends `down` = 0 (the host crashed, the
cable was pulled). Sending `down` = 1 again while held re-arms the time-out. The reply carries the time-out applied.
PTT goes through the radio core like the real key, so every transmit check applies (band, RX-only channel, TX
time-out, hotspot mode). The PTT slot is separate from KEY's, so KEY presses work while PTT is held.

### 3.6 GET_LOG

Firmware code logs with `dlog(fmt, ...)` (`core/debuglink/dlog.h`: `%d %i %u %x %X %s %c`, width, `0` flag; no
floats). Lines go into a 2 KB RAM ring as `<ms> text`; when it is full the oldest lines are dropped and counted.
GET_LOG takes whole lines, oldest first (the read removes them), and reports the lines dropped since the last read
and whether more remain. Built without the debug link, `dlog()` compiles to nothing.

The DMR stack's lines (`core/dmr/call/dmr_call.c`): `crx @<slot> ...` the RX trace (on by default;
`dmr_call_set_rx_trace`), and for each burst list sent without PTT `ctx <tag> n<bursts>` when it starts and
`ctx <tag> end <err> <ms>` when it leaves the air (`tag`: `ars sms signal reply emergency ip udp other` from the data
service, `roam` a roaming probe; `err` a `dmr_tx_error_t`, 0 sent whole). The TX lines are logged with the RX trace
off too. On a busy channel the RX trace fills the ring in minutes: read it soon after the event. The view's
`last_tx_ms`, `tx_auto` and `data.tx_last_*` keep the last transmission when the lines are gone.

### 3.7 GET_VIEW

The radio's state as key=value lines, one section per request, so each fits a reply. `next` is the following
section, `0xFF` after the last. Every section starts with `section=<name>`; a section cut short ends with
`truncated=1`. A section's number is fixed: a new section takes the next number, a number never moves or gets
another section, and every section is in every build: one whose feature isn't built answers its `built=0` key (`p25.built=0`,
`p25t.built=0`, `dmrip.built=0`). One table in `core/debuglink/debuglink.h` (`DL_VIEW_TABLE`) gives each section
its number and name; `tests/hil/test_view_sections.py` pins the numbers and checks `tools/rfoundry_debug.py` against them. Hosts ignore keys they don't know; keys may be added at any time, and `view=` in the core section
(and in VERSION) is bumped only when a key changes meaning or goes away. View 3: `net.air_busy` counts the
host's packets dropped after waiting in the TX queue; in view 2 it counted packets refused because the service was busy. View 4: the `ppp.*` keys moved from `hotspot` to `net_link` (26), which also has the new MTU keys, as a `hotspot` section with them outgrew a reply on radios with PPP; the `mdns.*` and `tftp.*` keys moved from `net` to `net_svc`, which a full `net` section had cut
short. View 5: the `cps.*` and `cpsf.*` keys moved from `storage` to `cps` (27), as `storage` with
`codeplug.accepted` outgrew a reply. View 7: `bands` moved from `core` to `board` (28) as `board.bands`, as a radio
with many bands made `core` outgrow a reply. View 8: YSF's voice path and receive option keys moved
from `ysf` to `ysf_rx` (43) and its room keys to `ysf_rooms` (44), as `ysf` outgrew a reply. View 9: the APRS receiver's keys and the newest message moved
from `aprs` to `aprs_rx` (47), as `aprs` with a position outgrew a reply. View 10: the DMR modem's health and mic content keys moved from `dmr` to `dmr_modem` (48), the P25 Phase 2 counters from `p25_trunk` to `p25_p2` (49) and the radio settings from `features` to `radio_set` (50), the TCP and link counters from `net` to `net_tcp` (51) and a board's own keys past the first 24 from `board` to `board_more` (52), as each outgrew a reply. Each request takes a fresh snapshot
(`radio_get_view()`), so sections may be a few ms apart: compare `serial=` in the core section when that matters.

| # | Section | Keys |
|---|---|---|
| 0 | `core` | `view state tx_deny tx_check data_deny packet_deny can_tx txlim txlim.n txlim.refused txlim.last_hz mode am am_fault bcast bcast_fault bcast_khz vfo vfo_index` (`am` 1: received in AM, the air band; `am_fault` 1: in the air band, but the board refused AM (no AM receiver on this unit, or not calibrated), so received in FM; `bcast` 1: heard on the broadcast receiver, `bcast_fault` 1 when it didn't answer, `bcast_khz` the frequency the receiver reports; [airband-and-broadcast.md](airband-and-broadcast.md)) (which VFO: 0, or 1 the second; `radio-features.md` 2.1) `zone_index zone_pos zone_size zone_count zone_name channel_number channel_name rx_hz tx_hz power power_name power_count power_names temporary temp squelch monitor tone_ok rssi_dbm noise sql_close rx_unlocked tx_elapsed_ms tot_s last_rx_ms last_tx_ms tx_auto wakes vfo_step_hz vfo_drop codeplug hotspot hs_power`, `hs_power` (in hotspot mode only) the power level the hotspot keys: the host's RF level spread over the levels, or `power` while that level is FF ([mmdvm-protocol.md](mmdvm-protocol.md)), `vfo_drop` a saved VFO's mode (`radio_mode_t` + 1) that this build or board can't run, so the VFO came back at power-up in the default mode instead (0 none), `tx_check` the `tx_deny` name a PTT on the channel would get now, without keying (`none`: it would key; a host tool checks a frequency with it before planning a transmission there), `data_deny` / `packet_deny` why DMR signaling / packet data (text, positions) can't be sent now, in `tx_deny` names (`none`: nothing stops a send; `data_encrypted`: the channel's encryption holds packet data back, [dmr-data.md](dmr-data.md) 13.3), `last_tx_ms` when the last transmission began (0 none), `tx_auto` 1 when that transmission is the radio's own (a data list such as ARS, a roaming probe, an APRS beacon), `rx_unlocked` 1 while the receiver's synthesizer has no lock (builds with `CONFIG_SYNTH_LOCK` only, [radio-features.md](radio-features.md) 6.2.1), `sql_close` the polls over the close line the squelch's last close took (1 or 2 when a carrier goes, more after a voice peak hold, [radio-features.md](radio-features.md) 3.5; 0 none yet), `wakes` 1 while the radio state lights the screen (`radio_view_wakes`, [ui.md](ui.md)), `rx2.up rx2.tuned rx2.active rx2.heard rx2.dmr rx2.sense rx2.rssi_dbm` are the second receiver's last status (`hal_rx2.h`: answering, on its settings, a signal or a call for us, its audio on the speaker, a DMR call, only sensing its channel (a DMR channel with no decoder of its own), dBm; all 0 on a radio with one receiver). `rssi_dbm` is the raw reading in FM and idle, and the peak of the last `RADIO_RSSI_HOLD_MS` (120 ms, two TDMA frames) while the DMR stack runs; in dual watch on one receiver it follows the selected channel ([radio-features.md](radio-features.md) 2.1, Signal level); `call.rssi_dbm` is the modem's per-burst level, else the held one; `txlim` the test TX limit (op 35): `off`, `block` or `list`, with `txlim.n` frequencies; `txlim.refused` keyings it refused since the start, the last at `txlim.last_hz`; `power_names` every power level's name at the channel's transmit frequency, lowest first, `/` between (`board_power_name`: a radio whose top level differs by band names it per band); (`tx_drive` and `pa_keyup*` moved to section 39 in view version 6, `bands` to section 28 as `board.bands` in view version 7); `req_handled req_dropped` (radio requests taken by the radio task; lost to a full queue), `ch_read_errors` (reads of a used channel that failed: flash read or record decode), `serial` |
| 1 | `channel` | `ch.name ch.rx_hz ch.tx_hz rx_off_band ch.mode ch.kind ch.bw ch.rx_tone ch.tx_tone ch.power ch.rx_only ch.color_code ch.timeslot ch.contact ch.listen_list ch.dmr_id ch.dmo ch.tone_burst ch.no_beep ch.sfr rx2.active rx2.src` (`rx_off_band`: 1 when the receive frequency is outside the board's bands, [radio-features.md](radio-features.md) 6.2.2; `ch.no_beep`: 1 when the channel turns off the talk permit and call end tones; `ch.sfr`: the stored SFR bytes A,B, `0,0` = none; `ch.kind`: the channel's kind, [channel-modes.md](channel-modes.md) 4, 0 a plain channel); the last two are the second receiver's while it has dual watch's other channel (`dual.both` 1): a signal or a call for us there, and the DMR call's source ID; 0 otherwise |
| 2 | `dmr` | `dmr.built dmr.active dmr.codec dmr.killed dmr.modem_voice dmr.voice_copy dmr.tx_gps dmr.state dmr.phase dmr.tx_error dmr.tx_released dmr.own_id dmr.cc dmr.ts dmr.rx_cc dmr.rx_ts dmr.rmo dmr.repeater_up dmr.tscc dmr.short_lcs dmr.sfr_role dmr.sfr_rpt dmr.sfr_rx dmr.sfr_one_copy dmr.sfr_cwid dmr.sfr_cw dmr.sfr_cwid_sent dmr.sfr_cwid_cut` (`dmr.tscc` 1 while a trunked site's control channel is heard on the frequency, so conventional PTT and data are refused, [dmr-modem.md](dmr-modem.md) 1.7; `dmr.short_lcs` the CACH short LCs with a good CRC since boot, 0 on a modem that doesn't report them), where the board reports it (`hal_radio_t.dmr_keying`) `dmr.keyed_direct dmr.keyed_direct_n dmr.keyed_idle_n` (1: the last DMR burst was keyed straight from RX, an SFR's way; 0: through idle; then the bursts keyed each way since boot, which a test compares before and after a hotspot session, when the link can't be read during it), `dmr.target_id dmr.target_private dmr.target_name dmr.reply_active dmr.reply_s dmr.hear_all dmr.hear_all_latch dmr.focus_id dmr.focus_private dmr.one_shot dmr.underruns dmr.target_manual dmr.privacy dmr.alias_tx dmr.tx_alias` (`dmr.killed`: a Tier III kill is kept, no DMR until a factory reset; `dmr.modem_voice`: 1 on a board whose modem plays and records the voice itself (`CAP_MODEM_VOICE`), so the `voice.rx_*` counters stay 0 during a call unless setting 40 is on; `dmr.voice_copy`: 1 while it is, no key on a board without such a modem; `dmr.tx_gps`: 0 when the modem can't send GPS Info in a call (`hal_dmr_modem_t.tx_no_gps_lc`); `dmr.sfr_one_copy`: 1 when the modem decodes one copy of an SFR's call at a time (`hal_dmr_modem_t.rx_one_copy`); `dmr.tx_alias`: the alias text our calls send, empty when none) |
| 3 | `dmr_call` | `call.src call.dst call.group call.to_us call.encrypted call.emergency call.pi_header call.src_name call.dst_name call.late_entry call.alias_complete call.fid call.svc call.pi_alg call.pi_key call.alias call.rssi_dbm call.ms`, the same with `last.` (`src` to `dst_name`) and `last.ms`. Why received calls ended and what the filters dropped: `call.rx_end_term call.rx_end_sync call.rx_end_fade` (terminator, sync lost, faded), `call.rx_ts_dropped call.rx_cc_dropped` (wrong slot, wrong color code), `call.rx_lc_taken` (header, terminator and embedded voice LCs taken with a failed check: the channel's Accept invalid CRC, [dmr-voice.md](dmr-voice.md) 1). The reverse channel heard while sending ([dmr-modem.md](dmr-modem.md)): `call.rc_good call.rc_bad call.rc_ceased call.rc_last`, here because `dmr_stats` fills a reply. The caller's ETSI GPS Info ([dmr-voice.md](dmr-voice.md) GPS Info): `call.gps_valid` (and `last.`), when 1 `call.gps_lat call.gps_lon` (degrees, 7 decimals) `call.gps_err` (position error code 0-7), when our own position is known `call.gps_dist_m call.gps_bearing` (degrees from north) |
| 4 | `dmr_stats` | call stack (`call.rx_calls rx_calls_played rx_late_entries rx_calls_resumed rx_voice_bursts rx_lost_frames rx_dup_dropped rx_enc_dropped rx_term_dropped rx_sfr_dup rx_sfr_direct rx_sfr_held rx_sfr_fixed tx_calls tx_denied tx_underruns evq_overflows rx_private_calls rx_emergency_calls rx_encrypted_calls rx_pi_headers rx_alias_complete tx_alias_lcs rx_gps tx_gps_lcs`), AMBE voice (`voice.rx_in rx_frames rx_concealed rx_silence rx_calls rx_queue_max rx_bad rx_lost rx_underruns rx_underrun_at rx_overflows rx_bit_errors tx_frames tx_overflows rx_peak rx_repeats tx_repeats`; `rx_underrun_at`: frames the call had played at its latest underrun; `rx_peak`: the largest decoded sample of the latest call that played, near 0 when the decoder is fed the wrong bits; `rx_repeats`: good frames equal to the call's previous good frame, near `rx_in` when the modem hands over the same stale voice bytes every burst; `tx_repeats`: encoded frames equal to the transmission's previous one (a stuck encoder, or a silent mic: the vocoder's silence frame again and again)). The vocoder's TX state is in the `dmr` section (2), as these counters fill most of a reply: `voice.tx_mic_peak`, the largest mic sample the board delivered in the latest transmission, 0 when the mic path gives nothing; `voice.tx_test`, RADIO op 33's test signal on; `voice.mic_pcm_db`, the gain on the mic PCM before the DMR encoder now, dB (the board's `mic_pcm_db` plus the Mic gain step where the board doesn't take it); `voice.tx_mic_muted`, the blocks of the latest transmission sent as silence because a beep played (the mic gate, `radio-features.md` 4); `voice.tx_enc_peak`, the largest sample the encoder got after the mic gain (`radio-features.md` 3.6), never over 28000 with a gain on; `voice.tx_mic_low_db`, the gain limiter's lowest gain in that transmission (`-` before one); the encode options (`voice.enc_options` in force and `voice.enc_supported`, `VOCODER_OPT_*` bits in hex: 0x1 noise reduction, 0x2 tone frames, 0x4 AGC; `voice.enc_flags`, the flags word the codec was last given, only on boards that report it (the options reach the codec before the next frame it encodes, so after a change the word follows `voice.enc_options` from the next transmission), e.g. 0x1840 on the AMBE+2 hosts with both on; `dmr-voice.md` 6) |
| 5 | `hotspot` | `hostlink` (idle / hotspot / cps), `hostlink.left` (why hotspot mode was last left: none / user / closed = DTR dropped / gone / idle), `hostlink.noise` (0xE0 starts that never opened an MMDVM session: line noise, counted since boot), `hostlink.noise_bytes` (bytes an idle port dropped as line noise), `hs.running hs.transmitting hs.receiving hs.rx_hz hs.tx_hz hs.cc hs.src hs.dst hs.group hs.from_net` and the engine counters `hs.net_frames ... hs.enter_attempts hs.starts hs.stops` (counted since boot, across sessions); USB network builds `usb.network usb.net_up` and with the IP gateway `usb.boot_network` and `net.*` (`docs/spec/usb-network.md` 3, 5.4: `net.passthrough net.passthrough_active net.fixed_link net.link_ip net.link_in_force` among them, and `net.netif`, 1 when the board has a host netif) (the SFR keys moved to section 19 in view version 2, the PPP keys to section 26 in view version 4) |
| 6 | `link` | `uptime_ms ui.screen` (the screen's name, `docs/spec/ui.md` 2) `ui.depth ui.focus ui.count ui.locked` (`ui.unlock_key`: the key held to unlock, `quick`, `back` or `none`, a key map with neither, where auto lock never locks) (`ui.ab_key`: 1 when the key map in use, Settings > Keys applied, has an A/B action, so in dual watch Left / Right stay zone keys, `docs/spec/ui.md`) (`ui.gps`: the status strip's GPS icon, 0 none, 1 off, 2 searching, 3 a fix, `docs/spec/ui.md` 3) `ui.banner ui.toast ui.query ui.draws` (`ui.dual`: 1 while the UI runs dual watch; it takes over one the debug link started, but not within 0.5 s of its own last watch ending) `input.idle_ms ui.backlight` (on a board whose display reports its panel, `hal_display_t.panel`: `display.panel_raw`, the factory's panel byte in hex or `none`; `display.panel_type`, the controller type in use; where the board has them, `display.panel_controller`, the controller family it recognized or `unknown`, `display.panel_source`, what chose the type (`id`, `factory`, `default`, `build`), and `display.panel_id` / `display.panel_id_reg`, the controller's ID bytes in hex from MIPI DCS 0x04 and from 0xDA-0xDC) `input.long_ms input.source input.raw_keys input.injected input.encoder_total input.enc_detents input.enc_transitions input.enc_illegal input.enc_reversals input.enc_steps` (on a board whose platform watches the encoder interrupt for a lost one: `input.enc_irqs`, interrupts taken, and `input.enc_stalls`, interrupts found lost and served by the scan) `input.enc_deferred` (on a board with a serial hand mic, `hal_input_t.hand_mic_stats`: `input.hmic_present input.hmic_ptt input.hmic_key`, the key held in the mic's own codes, 0 for none, `input.hmic_frames input.hmic_errors`; on a board with a Bluetooth module, `board.bt` (`hal_bt_status_t`): `input.bt_present input.bt_ptt input.bt_key`, the last key event in the module's own codes, `input.bt_keys input.bt_lines input.bt_errors`, and `input.bt_links`, links up) `input.ptt_downs` (where the platform has the record, `hal_system_t.irq_unhandled`: `irq.unhandled`, interrupts the fallback handler took and masked for good, 0 when all is well, and once above 0 `irq.unhandled_src`, the last such source) `dl.frames dl.bad_crc dl.too_long dl.timeouts` (last, so a full reply drops only these: after the first encoder stall, its state: `input.enc_stall_ms`, the uptime then, `input.enc_stall_handler`, 1 if the source's vector still pointed at the board's handler, `input.enc_stall_pic`, the interrupt controller's two mask words and request record, and `input.enc_stall_gpio`, the GPIO bank's pending, enabled and masked bits, three hex words each) |
| 7 | `features` | `scan.built scan` (off, zone, vfo, dual) `scan_phase` (listen, probe, hold, resume, paused) `scan_skipped scan_probes scan_synced`, `dual.a dual.b` (the dual watch channels: `vfo` or `vfo2` for the second VFO, or zone index:position; `-` while it is off) `dual.built dual.sel` (`a`, `b`; `-` off) `dual.at` (the one the receiver is on now: `a`, `b`, or `-`) `dual.receivers` (1: one receiver alternates; 2: a second receiver, `hal_rx2.h`) `dual.both` (1: the second receiver has the channel not selected now, and `dual.at` stays on the selected one; `radio-features.md` 2.1) `dual.busy` (bit 0 A, bit 1 B: a look in the wait after a call on the other channel found a signal there) `dual.stops` (dual watch stops asked for with SCAN, op 20), `tot_warning tone_burst roger vox_keyed vox_on vox.mic` (1: the radio reads its mic level, so VOX can work) `vox.level` (the mic level now, 0-100 on the VOX scale, `radio-features.md` 3.4; read from the board's hook on FM channels outside hotspot mode, with VOX on or off, else 0; an HR_C7000 radio's meter starts on the first read, which gives 0) `rx_sleeping rx_save.hw` (1: the radio driver can switch the receiver off for battery save) `battery` (ok, low, critical; `none` on a board without a battery, with `battery_pct` and `battery_mv` 0) `battery_pct battery_mv power_off` (a board that measures its DC input, `hal_power_t.supply_mv`, has `supply_mv` in place of `battery_pct` and `battery_mv`), `charging` (1: a charger is charging the battery; present only on a board that reports charging, `hal_power_t.charging`), `volume.soft` (1: no volume knob, the stored step is in force) `volume.sent` (percent last given to the board, -1 = none yet) `volume.src` (`none`, `knob`, `soft`, `override`) `volume.max` (16) `volume.step` (the stored step) `volume.override` (the debug link's step over the knob, -1 = none) `volume.knob` (the knob's position 0..100, present only where `volume.src` is `none` and the radio reads its knob; `radio-features.md` 4.2), `speaker.have` (the speakers this radio has besides the one in its body, a bit set: 1 = the hand microphone's) `speaker.outputs` (which of them play now), both present only on a radio that has any (`radio-features.md` 4.2a), `beep.built beep.played beep.no_stream beep.blocks beep.stalls beep.busy`, `vibe.built vibe.motor` (1: the board has a vibration motor) `vibe.played vibe.busy` (`radio-features.md` 4.1) |
| 8 | `dmr_data` | `data.built data.busy data.sms_state data.signal_state data.signal_kind data.signal_dst data.ars_state data.ars_attempts data.ars_last_ms data.ars_next_ms data.tx_last_kind data.tx_last_ms data.inbox_count data.inbox_unread data.serial data.event data.event_serial data.event_id data.ars_server data.radio_check_reply data.call_alert_ack data.lrrp_reply data.has_gps data.lrrp_triggers data.privacy_rx data.privacy_rx_dropped data.privacy_tx data.privacy_blocked` (packet data privacy, [dmr-data.md](dmr-data.md) 13); the counters are in section 11 (meanings: `core/dmr/dmrDataService.h` dmrDataStats_t). States: `idle queued sending ok failed`; ARS `off registering registered refused no_answer`; `data.event` the last event's name (`sms_received`, `call_alert`, `radio_check_answered`, ...), `data.event_id` its radio ID. `data.ars_attempts` registrations sent since the last change of channel, ID or server, `data.ars_last_ms` the last one on air, `data.ars_next_ms` when the next is due (0 none); `data.tx_last_kind` what the last data list was for (`ars sms signal reply emergency ip udp other`, `none`) and `data.tx_last_ms` when it began; a counter reset (RESET_COUNTERS) keeps all five |
| 9 | `storage` | settings store (`settings.load` ram / defaults / loaded / upgraded, `settings.dirty seq saves erases failures sector slot skipped`), flash journal (`storage.sector_writes sector_skips replays errors`), `codeplug.source codeplug.serial`, `codeplug.foreign` (1: the open-firmware area holds another firmware's codeplug, shown as none) `codeplug.accepted` (1: the user chose Use anyway for the codeplug stored now, so `codeplug.foreign` is 0 though the evidence says foreign) `codeplug.evidence` (`good,bad`: the records that rule counted; [codeplug-native.md](codeplug-native.md) 2), the zone writes (`zone.edits`, the zone edits written since start-up; `zone.edit_last`, the last one's `zone_edit_result_t`, 0 = OK; [ui.md](ui.md) 2.2), the UI settings (`settings.auto_lock_s long_press_ms repeat_ms mic_gain theme ui_flags updown_home low_batt_pct auto_off_min audio_flags`, `settings.lang` (the UI language's code, `en` for English, the build's default when none was picked; [ui.md](ui.md) 2.5), `settings.privacy_type` of key slot 1 and `settings.privacy_active`; never the key), `settings.ref_trim` (the stored reference trim, ppb) and `ref_trim` (the trim in effect, set by the UI or the SETTING op; `-` on a radio without one; `radio-features.md` 6.1), `storage.job_busy` (a save to channel, permanent talk target, zone edit or factory reset pending on the housekeeping task), foreign region guard (`storage.region` none / ours / foreign, `storage.journal` none / ok / foreign, `storage.foreign_slots foreign_refusals claim_pending`, `storage.range_foreign` (1: the flash keeps its ID database range unmounted for foreign data, which a claim takes; [settings-store.md](settings-store.md) 5); `settings.load` also `foreign`) (the CPS keys moved to section 27 in view version 5) |
| 10 | `dmr_ext` | DMR extensions ([dmr-emergency.md](dmr-emergency.md), [dmr-data.md](dmr-data.md) 5.2): the ETSI forms `data.sms_format` (auto / etsi_ip / etsi / tms, the radio's setting) `data.radio_check_etsi` `data.tms_built` (`CONFIG_DMR_TMS`), ETSI IP text `data.ip_text_received data.ip_text_sent`, control station passthrough `data.pt_active data.pt_yielded` ([usb-network.md](usb-network.md) 5.2), counters `data.etsi_sms_received etsi_sms_sent etsi_responses emergency_alarms_heard emergency_alarms_received emergency_alarms_sent`; emergency `em.built em.state` (idle / alarm / hot_mic / active / failed) `em.serial em.mode` (alarm / alarm_call / call) `em.dst em.dst_private em.tries em.hot_mic_s em.etsi_fid em.rx_tone`, the newest alert `em.alert` (1 = not dismissed) `em.alert_kind` (none / alarm / call) `em.alert_src em.alert_dst em.alert_group em.alert_pending em.alert_serial`, counters `em.started failed alarms_started hot_mic_keyed alerts alerts_alarm alerts_call tones`; hotspot builds the CW ID `hs.cw_requests hs.cw_sent hs.cw_refused hs.cw_last_ms hs.cw_wpm hs.cw_active` |
| 11 | `dmr_data_stats` | the DMR data service counters, split from `dmr_data` because both together exceed one reply: `data.rx_bursts rx_csbk rx_headers rx_blocks rx_blocks_stale rx_crc_errors rx_crc_flag_mismatch rx_packets rx_for_us rx_confirmed sms_received sms_duplicates sms_sent sms_acked sms_failed tms_acks_sent responses_sent csbk_answers_sent call_alerts_received radio_checks_received call_alerts_sent call_alerts_acked radio_checks_sent radio_checks_answered ars_sent ars_acks lrrp_requests lrrp_answers lrrp_no_fix tx_lists tx_ok tx_failed tx_gave_up tx_last_error` |
| 12 | `roam` | DMR repeater roaming ([dmr-roaming.md](dmr-roaming.md) 6.3): `roam.built roam.zone_on roam.state` (off / watch / search / survey / locked) `roam.why roam.pending` (none / weak / tx_fail / manual / check / stale) `roam.blocked` (none / mode / hotspot / scan / tx / call / reply / quiet / override / emergency) `roam.sites roam.site roam.home roam.channel roam.rssi_dbm roam.weak`, counters `roam.searches roams stays aborts probes triggers`, `site.<i>=<channel>:<rssi>` per site (rssi 0 = not measured), the survey `roam.visit` (site being visited, -1 at home) `roam.win_conf` (0 no beacon schedule, 1..3) `roam.win_next_ms` (to the next beacon window, -1 unknown) `roam.confirm` (a confirm visit is pending), counters `roam.surveys visits cuts beacons confirms`, `surv.<i>=<dbm>:<age_s>:<phase_ms>:<fresh>` per site (dbm 0 = never surveyed, age and phase -1 = unknown), the settings `set.roam_rssi_dbm set.roam_hyst_db set.roam_probe` (passive / wake) `set.roam_check_s set.roam_beacon_s set.roam_beacon_len_s set.roam_survey` (off / sync / site) `set.rpt_beacon`. Built without roaming: `roam.built=0` |
| 13 | `aprs` | APRS ([aprs.md](aprs.md) 13): `aprs.built aprs.afsk_built aprs.dmr_built aprs.rx_built aprs.igate_built aprs.call` (with SSID, empty = none) `aprs.block` (ok / no_call / no_freq / not_amateur / no_position / no_afsk / busy: why RF can't send) `aprs.freq_hz aprs.pos_src` (none / gps / host / fixed) `aprs.pos_valid`, when valid `aprs.lat aprs.lon` (degrees, 7 decimals) `aprs.pos_age_s`, `aprs.next_s` (-1 = no time based beacon) `aprs.last_why` (none / interval / smart / turn / distance / ptt / manual / boot) `aprs.last_ms aprs.rf_active aprs.last_info`, counters `aprs.rf_sent rf_failed`, `aprs.rf_fail` (none / aborted / no_key / no_afsk / timeout: the last failure's step, [aprs.md](aprs.md) 6), counters `aprs.rf_busy dmr_sent dmr_failed rx_frames rx_bad host_in host_out host_dropped`, `aprs.txq_dropped` (frames the full RF transmit queue refused, from any source; [aprs.md](aprs.md) 6), counters `aprs.igated is_to_rf digi_sent`, `aprs.stations messages msg_pending msg_tries msg_acked`, `aprs.rx_listening` (the receive path runs: on the APRS frequency in FM with receive on, [aprs.md](aprs.md) 5.3), `aprs.tx_power` (the power level an APRS RF transmission keys at: the radio's current one, `power` in `core`). Built without APRS: `aprs.built=0`. Then, in every build with a position service, the `pos.*` keys ([position.md](position.md) 7); without one `pos.built=0` |
| 14 | `aprs_set` | the APRS settings, split from `aprs` for the reply size: `aprs.built`, `aprs.tocall` (the destination our frames carry, [aprs.md](aprs.md) 4.2), `set.aprs_tx aprs_region aprs_ssid aprs_symbol aprs_path aprs_interval_s aprs_smart aprs_distance_m aprs_after_ptt aprs_boot aprs_level aprs_txdelay aprs_via` (rf / dmr / both) `aprs_dmr_dst aprs_dmr_udt aprs_pos_src aprs_kiss aprs_rx aprs_igate aprs_igate_tx aprs_digi aprs_dmr_gps aprs_to_is aprs_mute aprs_power`, then the position settings and the board GPS receiver's `pos.gps_present pos.gps_on pos.gps_nmea pos.gps_baud` ([position.md](position.md) 7) |
| 15 | `dmr_ip` | IP packets over DMR ([dmr-data.md](dmr-data.md) 12.5): `ip.built ip.compress_built ip.confirmed_built`, the settings `ip.compress` (off / auto / all) `ip.confirmed` (off / rules / all) `ip.tries ip.rule0 ip.rule1` (none, `id:N` or `port:N`) `ip.gateway_id` (the off-net route's DMR ID, 0 none), the gateway packet in the service `ip.busy ip.result` (idle / ok / failed ...), compression `ip.sap3 ip.sap4 ip.octets_saved ip.blocks_saved`, the gateway's packets `ip.packets ip.sent ip.failed`, confirmed `ip.cnf ip.cnf_tx ip.cnf_retries ip.cnf_acks ip.cnf_sacks ip.cnf_nacks ip.cnf_resyncs ip.cnf_timeouts ip.cnf_failed ip.cnf_too_long ip.cnf_other ip.cnf_other_last` (responses to us that didn't answer ours, the last packed as in [dmr-data.md](dmr-data.md) 12.5), confirmed data to us `ip.rx_sacks_sent ip.rx_nacks_sent ip.rx_duplicates ip.rx_crc9_mismatch`. Built without the data features: `ip.built=0` |
| 16 | `net` | the radio's own services on the USB network link: `net.link_up` and, with TCP (`tcp-services.md`), the TCP services' keys; `net.built=0` without any of them (mDNS and TFTP moved to section 25 in view version 4, the TCP and link counters to section 51 in view version 10) |
| 17 | `snmp` | the SNMP agent ([snmp.md](snmp.md) 7): `snmp.built snmp.flags snmp.write_set snmp.trap_port`, counters `snmp.rf_requests rf_answers rf_dropped traps_usb traps_rf traps_dropped` (the protocol counters and the other settings: the MIB). Built without the agent: `snmp.built=0` |
| 18 | `usrp` | USRP voice over UDP ([usb-audio.md](usb-audio.md) 9.1): `usrp.peer` (the address that last sent a valid frame, 0.0.0.0 = none: the host's address is used) `usrp.keyed` (the peer's keyup) `usrp.tx` (we asked the radio to transmit) `usrp.cos` (the last frame sent had keyup 1) `usrp.rx_on` (the receive audio goes to the host: network mode is up), counters `usrp.frames voice lost out_of_order bad keys timeouts tx_limits sent send_busy refused tx_lost ptt_downs`, the shared stream `mux.blocks rx_samples rx_overflow tx_blocks fm_pulls starts start_fails tx_fill`, the jitter buffer `slip.pushed underruns drops repeats primes`. Built without it: `usrp.built=0` |
| 19 | `sfr` | The SFR runner (`docs/spec/sfr.md`): a channel's repeater role when it runs, else the MMDVM hotspot's SFR mode: `sfr.on sfr.mode sfr.keyed sfr.busy sfr.slots sfr.rx sfr.repeated sfr.ignored sfr.echo sfr.bad_crc sfr.tx_bursts sfr.tx_idle sfr.tx_starts sfr.up sfr.up_lost sfr.tx_beacons sfr.tx_gaps sfr.evq_drops` `sfr.split` (1: the repeat goes out on the radio's second transmitter, sfr.md 3 item 7) `sfr.split_ready sfr.split_remote sfr.split_events sfr.split_bursts sfr.split_ends_forced sfr.split_fallbacks` (the second transmitter: armed and in the role, the last transmission went there, its events heard, bursts sent, transmissions ended for its silence, splits given up; 0 with one transmitter) `sfr.ignored_slot sfr.ignored_cc sfr.last_ignored sfr.rx_fec` (frames/bits/lost: the repeated voice's AMBE FEC as heard) `sfr.rx_fec_pos` (its bits by the frame's place in the burst). Built without it: `sfr.built=0` |
| 20 | `tasks` | Every FreeRTOS task's least free stack since it started, in bytes (the kernel's high water mark, in creation order): `tasks.count tasks.untracked` (tasks created while the table of 16 was full) `tasks.min_free tasks.min_task` (the task with the least, the first of a tie), then `tasks.free.<name>` per task, then the RTOS heap, which holds only the buffers features take while they run (the stacks are statics, `core/app/rtos_static.h`): `tasks.heap_free tasks.heap_min_free` (free now and the least since start, in bytes; both 0 until the first allocation, except where the platform sets the heap up at start-up (heap_5, the STM32F4): there both start at the whole heap), then where the interrupt handlers have a stack of their own (`hal_system_t.irq_stack_free`) `tasks.irq_free`: its bytes never written since start, not counted in `tasks.min_free` (on a Cortex-M other than the STM32F4, the main stack from `_end` to `_estack`, above `.bss` or, on the STM32U5, at the bottom of SRAM; start-up runs on it too). A name's characters other than letters, digits and `_` become `_` (`tasks.free.Tmr_Svc`), an empty name is `_`. The kernel's task create and delete trace hooks keep the table (`core/app/task_stack.c`); each stack is walked with the scheduler suspended, one task at a time. Measured on the radio; `make stack-check` computes the worst case ([stack-check.md](../dev/stack-check.md)). Built without it (`CONFIG_TASK_STACKS=n`): `tasks.built=0` |
| 21 | `crash` | the crash log's record from before this start ([crash-log.md](crash-log.md) 3): `crash.built crash.guard` (1 where the stack guards are on, [stack-check.md](../dev/stack-check.md#stack-guard)) `crash.valid`; when valid `crash.arch` (1 CM4, 2 CK803) `crash.kind` (1 fault, 2 stack overflow, 3 out of heap, 4 assert, 5 hang, 6 stall) `crash.cause crash.flags crash.count crash.pc crash.lr crash.sp crash.psr crash.status` (four words) `crash.task crash.uptime_ms crash.build` (the commit's first 8 hex digits, 00000000 unknown) `crash.r0` .. `crash.r13`, `crash.stack` (the 16 words at `sp`, comma separated hex) when the flags have bit 2, then `crash.tasks crash.tasks_more` and `crash.t0` .. for each other task `<name>,<where>` (4-letter name, a comma in it shown as `_`; `where` 8 hex digits, [crash-log.md](crash-log.md) 1.2). Built without the crash log: `crash.built=0` |
| 22 | `watchdog` | the hardware watchdog ([watchdog.md](watchdog.md)): `watchdog.built watchdog.timeout_ms` (the nominal timeout; 0 stopped or re-armed by a bench LOAD) `watchdog.feeds` (by the idle task since start) `watchdog.starving` `watchdog.idle_age_ms` (since the idle task last ran) `watchdog.max_gap_ms` (the longest the idle task stayed out since start or CLEAR_GAP) `watchdog.regs` (the platform's raw registers, comma separated hex: HR_C7000 LOCK, OT_LOAD_H, OT_LOAD_L, RST_LOAD, EN, KNOCK; STM32 IWDG PR, RLR, SR), and while a test starves it `watchdog.starved_ms` (since the feeds stopped). Built without the watchdog: `watchdog.built=0` |
| 23 | `reset` | why this start happened ([crash-log.md](crash-log.md) 1.3), with or without a crash record: `reset.built reset.cause` (`power software watchdog brownout pin warm unknown`) `reset.flags` (the chip's reset flags register as read, hex; 0 without one) `reset.uptime_ms` (the last run's uptime) `reset.warm` (starts since a power loss) `reset.why` (who asked for a software restart: `none other debuglink keyrun cps settings_reset crash capture_fault power_key power_off`). Its own section because a full `crash` section comes close to a reply's size. Built without the crash log: `reset.built=0` |
| 24 | `air` | the air interface provider's receive side in an open P25, NXDN or YSF session, or while the board's baseband tap runs (`hal_air_t.rx_counts`): `airp.open` (0: neither, or the provider doesn't count) `airp.records` (receive records the chip gave) `airp.synced` (of those, with a sync detection) `airp.halves` (FM copy halves taken; from a board's own tap, [modem-hrc6000.md](modem-hrc6000.md) 10.7, the reads, of 32 samples at most) `airp.overruns` (dropped: the task was behind; from a board's own tap, the holes in its samples' times) `airp.chunks` (handed to the framer) `airp.copy_restarts` (the FM copy set up again after no half came for 200 ms: a lost copy request, [modem-hrc7000.md](modem-hrc7000.md) 3.3, or a copy that stopped, [modem-hrc6000.md](modem-hrc6000.md) 10.6), after the first since start-up or a stats reset `airp.copy_lost_ms airp.copy_lost_regs` (its uptime in ms and four words in hex the platform took around the poll that found the restart, laid out as the provider's spec lists them: [modem-hrc7000.md](modem-hrc7000.md) 3.3, [modem-hrc6000.md](modem-hrc6000.md) 10.6; the engine's `dmr.modem_stalls` don't count these); of its transmit side `airp.tx_slots` (slots or sample buffers sent) `airp.tx_underruns` (sent idle mid-transmission: nothing came in time) `airp.tx_stalls` (transmissions ended because the chip's clock stopped), 0 from a provider that doesn't count them; `airp.rx_work_us airp.rx_span_us` (what receive cost the MCU since the provider opened, and the time over which: work / span is its share of the CPU; with `hal_air_t.rx_load`); built with `CONFIG_AIR_RX_ADAPT`, the soft modem's adaptive options ([air-interface.md](air-interface.md) 6.3): `airx.opts` (the options running, those the mode asked for less those in `airx.off`: 1 equalizer, 2 CTCSS, 4 DCS; 0 without a session) `airx.off` (those turned off on the bench) `airx.eq_center` (the center tap, x 16384) `airx.eq_resets airx.tone_dhz` (the tone notched, in 0.1 Hz; 0 none or the option not running) `airx.tone_blocks airx.tone_picks airx.dcs` (the DCS code locked, octal; 000 none or the option not running) `airx.dcs_inverted airx.dcs_amp` (the word's strength, counts) `airx.dcs_locks`; built without `CONFIG_AIR`: none of these; the data TX queue ([dmr-data.md](dmr-data.md) 12): `airq.built airq.depth` (packets queued, the one being sent included) `airq.bytes` (their octets with record headers and padding) `airq.high airq.high_bytes` (the most of each since start) `airq.capacity` (`DMR_AIR_QUEUE_BYTES`) `airq.queued airq.full` (refused: no room) `airq.sent airq.failed airq.gave_up` (the service never took it) `airq.aged` (queued too long) `airq.other` (no DMR ID, too long for a list, canceled) `airq.waits` (ticks the oldest packet waited for the service); `airq.chained` (packets that went in the transmission of the one before them); `data.tx_guarded` (lists held back by the guard) `data.tx_guard_ms data.tx_chain` (the spacing in force, op 11 of 3.12) `data.ip_cnf_rate` (`3/4`, `1/2` or `1`: op 12) `ip.chains` (transmissions with more than one IP packet) `ip.chained` (the packets after the first in them); zone sharing ([zone-share.md](zone-share.md)): `zs.built zs.offers` (0 off, 1 ask) `zs.send_state` (0 idle, 1 sending, 2 sent, 3 failed) `zs.offer_pending zs.offer_src zs.rx_messages zs.rx_bad zs.rx_busy zs.rx_off zs.offered zs.rate_limited zs.expired zs.sends zs.sent zs.send_failed zs.requests zs.refusals zs.last_refusal`. Built without the queue: `airq.built=0`; without zone sharing: `zs.built=0` |
| 25 | `net_svc` | the radio's UDP services on the USB network link: with mDNS `mdns.state mdns.name mdns.queries mdns.answered mdns.sent mdns.busy mdns.conflicts mdns.bad` (`mdns.md` 5), with TFTP `tftp.state tftp.reads tftp.writes tftp.errors tftp.timeouts tftp.retransmits tftp.last_size tftp.blksize tftp.write_allowed` (`tftp.md` 6); `net_svc.built=0` without any. With the IP gateway also `net_svc.unreachable`: UDP from the host to the radio's address or 12.255.255.254 on a port no service has, and SCTP there, answered with an ICMP port or protocol unreachable, never sent over the air (`usb-network.md` 3); with USRP on a UART host port `net_svc.quiet_drops`: packets from the host dropped while a USRP session transmitted, when only its port is taken (`usrp-adpcm.md` 8) |
| 26 | `net_link` | the host link's MTUs ([usb-network.md](usb-network.md) 3.2), with the IP gateway: `net.mtu` (the link's, DHCP option 26) `net.air_mtu` (one transmission's) and the drops `net.air_too_big net.frag_needed net.up_too_big`; `CONFIG_NET_PPP` builds `ppp.running ppp.ip_up ppp.lcp ppp.ipcp` (RFC 1661 state numbers, 9 = opened) `ppp.rx_frames ppp.tx_frames ppp.rx_errors ppp.mru ppp.peer_mru` ([ppp.md](ppp.md)); `net_link.built=0` without either |
| 27 | `cps` | open-firmware CPS (`cps.built openfw_eeprom requests reads commits refused overflows last session pending junk reboots_ignored`; [settings-store.md](settings-store.md), [cps-protocol.md](cps-protocol.md)), with `CONFIG_CPS_FAST` the fast codeplug protocol (`cpsf.state read written commits refused`; [cps-fast.md](cps-fast.md)), with the DMR data core the codeplug settings area (`cpkv.state` valid / empty / bad / newer, `cpkv.length` its data bytes, `cpkv.keys` its entries; [codeplug-settings.md](codeplug-settings.md) 5) |
| 28 | `board` | `board.name`, `board.variant_mismatch` (1: a marker the board reads suggests another hardware version than the image's build option, `board_t.variant_mismatch`; a warning only, 0 on a board without the check), `board.bands` the board's bands in Hz (`lo-hi`, comma separated; in section 0 as `bands` until view version 7, where a radio with many bands made that section outgrow a reply), `board.bands_tx` those of them that transmit (`band_t.tx`; empty on a receive-only radio), a band that starts in the air band from 137 MHz on a radio that receives AM there ([airband-and-broadcast.md](airband-and-broadcast.md)), then the board's own keys, each as `board.<key>` (`board.view_line`): bring-up readings such as pin levels, raw ADC values, the clock that started and the flash ID. An STM32F4 board may use the platform's clock keys in an image built for a clock other than 72 MHz (`stm32_clock_view_line`, `platform/stm32f4/clock_view.c`), each read back from the RCC and flash registers: `clock` (the source: `crystal` or `bypass` for the PLL from the HSE, `hse`, `hsi_pll`, `hsi`), `clock.build_mhz` (the image's `STM32_SYSCLK_MHZ`), `sysclk_hz`, `hclk_hz`, `pclk1_hz`, `pclk2_hz`, `tim_apb1_hz`, `tim_apb2_hz` (the timer clocks), `pllq_hz` (the 48 MHz domain, 0 with the PLL off) and `flash_ws`. The die temperature is in the `sensors` view (41), not here. An STM32F4 board adds the sensor's calibration in a build with `CONFIG_THERMAL` or at 144 MHz (`stm32_ts_view_line`, `platform/stm32f4/temp_sensor.c`; `stm32_view_line` gives both sets): `mcu_temp_cal` (`factory`: linear between the two factory points in system memory; `one_point`: only TS_CAL1 plausible, the data sheet slope through it; `typical`: the data sheet slope alone, both words missing or implausible) and `mcu_temp_cal_raw` (the two words as read, `TS_CAL1,TS_CAL2`). All of it is under 600 bytes with the name. The keys are listed in the radio's hardware spec; a board without its own keys sends only `board.name`, `board.variant_mismatch`, `board.bands` and `board.bands_tx` |
| 29 | `audio` | the beeps' speaker route (`radio-features.md` 4): `beep.shared` (patterns mixed into the DMR voice stream) `beep.leads` (silent lead-in blocks played on a beep's own stream) `beep.tone` (1: the beeps are tones from the radio's own hook, `hal_radio_t.beep_tone`, with no stream) `beep.lead_ms` (with `beep.tone` 1: each tone's silent lead, `hal_radio_t.beep_lead_ms`; a pattern's shorter gap before a tone plays this long) `beep.hang_s` (the board's `speaker_hang_s`; 0: no amplifier hang), with a hang `beep.warm` (1: the amplifier is held powered) `beep.warms` (times it was powered up for that) `beep.last` (the last beep asked for, played or dropped: its op 22 number) `beep.tones_off` (the Settings > Sound tones that are off, bit n for row n of `radio_tone_rows` in `core/radio/radio_keys.h`: 0 call end, 1 time-out warning, 2 battery, 3 TX denied), these only with CONFIG_BEEP; and on a board that counts them (`hal_audio_t.stream_stats`), the PCM stream's timing since boot: `audio.blocks` (blocks filled) `audio.late` (a block's turn came before it was filled: the speaker played its old contents, the sound before it, again) `audio.dropped` (blocks skipped, a whole block late); on a board with a second path to the speaker (the prompt tone FIFO, [modem-hrc6000.md](modem-hrc6000.md) 8.1), once that path has been used: `audio.fifo_chunks` (32-sample chunks written) `audio.fifo_gaps` (chunks written as silence because the ring was empty) `audio.fifo_full` (blocks refused for want of room in the ring) `audio.fifo_fm` (1: in the mode the radio is in now, a beep goes through that path: FM receive on a chip whose line out plays no I2S PCM in FM); on a board with a second speaker output (`hal_audio_t.spk_aux`, `radio-features.md` 4.4): `audio.spk_aux` (1) `audio.spk_aux_on` (1: the output is powered, a sound queued, playing or in its tail) `audio.spk_aux_sounds` (sounds the output played since boot); and `set.brightness` (Settings > Display > Brightness as stored, 10-100 %: the backlight's level while lit, which a board may drive differently while transmitting or receiving a signal; `ui.backlight` in `link` is the level now) |
| 30 | `t3` | a Tier III trunked system: the engine's state, call, access and counters (3.26) |
| 31 | `t3_svc` | its services: a poll's answer, the radio's status, stun, power save, DGNA (3.26) |
| 32 | `t3_roam` | its roaming: the level, the adjacent sites, Vote Now and the weak control channel leave (3.26) |
| 33 | `voice_cap` | the voice frames captured (RADIO op 41): `vcap.built vcap.want vcap.count` and `vcap.frames`, comma separated in order, each 18 hex digits as on air (ETSI TS 102 361-1 bit order) or `L` for a lost frame. Built without `CONFIG_VOICE_CAPTURE`, or where the modem plays the voice itself (`BOARD_NO_PCM`): `vcap.built=0` |
| 34 | `t3_msg` | Tier III: the last status, short data, caller number and supplementary data heard (3.26) |
| 35 | `t3_ra` | Tier III: the last random access bursts and their answers, the TX to RX turnaround, why sends were refused (3.26) |
| 36 | `p25` | P25 conventional on the channel ([p25.md](p25.md) 7.4): `p25.built` (0 without `CONFIG_P25`, and nothing else) `p25.on` (the engine runs on this channel), `p25.pattern` (bench diagnostics only, 0 off or the highlighted test signal 1 to 7 in [p25.md](p25.md) 7.5), the call heard now or last `p25.rx played enc unit late nac src dst` (`src` 0: not known yet; `dst` a talk group, or a unit when `unit` is 1) `p25.tx` (`air_tx_state_t`: 0 idle, then priming, on, ending, done), `p25.rx_work_us rx_span_us` (while the engine runs, from a provider that counts its receive load, as `air.rx_work_us` in 3.28: work / span is the share of the CPU since P25 started), `p25.fit` (what the board's air interface gives P25, `AIR_FIT_*`: without `AIR_FIT_TX` 0x2 a P25 PTT is refused), the settings `p25.rx_nac tx_nac rx_tgid talkaround unit_call tx_dst unit_id` (as op 39), while the engine runs the parameters it runs on `p25.run.rx_nac tx_nac rx_tgid talkaround unit_call tx_dst unit_id` (a stored P25 channel's own, else the settings; talkaround 1 on, 2 off), counters `p25.begins begin_fails mem_lent rx_calls tx_calls tx_filler units voice voice_bad voice_bits lc_fail es_fail rx_chunks tx_underruns tx_syms tx_failed` (`tx_failed`: transmissions the provider's path ended early, `air-interface.md` 6.2); the voice path `p25v.built in frames bad concealed calls underruns underrun_at overflows bit_errors queue_max peak tx_frames tx_encoded tx_dropped tx_silent tx_mic_peak tx_mic_muted tx_mic_low_db` (`tx_mic_peak` after the mic gain and its limiter, `tx_mic_muted` blocks sent as silence while a beep played, `radio-features.md` 4, `tx_mic_low_db` the limiter's lowest gain in the latest transmission, as `voice.tx_mic_low_db` in the `dmr` section; `p25v.built=0` without). RESET_COUNTERS zeroes the counters |
| 37 | `p25_trunk` | the P25 trunking follower on a trunked channel ([p25-trunking.md](p25-trunking.md) 7): `p25t.built` (0 without `CONFIG_P25_TRUNK`, and nothing else) `p25t.on` (a trunked channel runs), the follower's view `p25t.state` (`P25_FOLLOW_*`: 0 off, 1 hunting, 2 on a control channel, 3 on a voice channel) `cc cc_list cc_hz voice_hz nac wacn sysid rfss site` (the control channel tried or held, `cc` in the list of 16 that begins with entry `cc_list`, and the system heard; `wacn` 4294967295, `sysid` 65535, `rfss`/`site` 255 until heard), the call followed now or last `tg src dst unit_call enc`, `idens learned refused refused_tg fallback` (`refused` `P25_REFUSE_*`: 0 none, 1 encrypted, 2 TDMA, 3 unknown identifier, 4 can't be tuned to; `cc` 255: the channel's own frequency, or none), counters `blocks crc_fail crc_taken mfr mbt mbt_op pdu_other grants follows enc_skip tdma no_iden wrong_sys hunts cc_lost voice_lost wrong_call` (from the channel's start; `crc_taken` the blocks taken with a failed CRC, the channel's Accept invalid CRC), `p25t.unverified` (1 while the last block taken failed it: the transmit side waits), and the radio core's `retunes untuned skips` (`untuned`: checks that found a frequency outside the bands. It also grows with each broadcast of such a neighbor site, so it is no count of missed calls; RESET_COUNTERS zeroes these three). The transmit side ([p25-trunking.md](p25-trunking.md) 5): `p25t.tx` (1: on), `reg` (`P25_REG_*`: 0 off, 1 idle, 2 waiting, 3 affiliating, 4 registered and affiliated, 5 denied, 6 retrying, 7 no inbound frequency), `req` (`P25_REQ_*`: 0 idle, 1 waiting, 2 queued, 3 talking on the grant, 4 denied, 5 no answer, 6 unusable channel), `aff_tg` (the group affiliated), `talk_hz` (where it last transmitted on a grant), `deny_svc deny_reason` (the last deny's request opcode and reason), counters `reg_tx reg_ok aff_tx aff_ok req_tx req_grant denials queued timeouts send_fail inb_busy` (8 bits, from the channel's start) and the radio core's `bursts burst_refused` (inbound bursts keyed, and refused by the transmit checks). Phase 2 ([p25-phase2.md](p25-phase2.md) 7.2): `p25t.tdma_rx` (1: two-slot grants are followed), `slot` (the slot followed, 255 none), `p2_why` (`RADIO_P25_P2_*`); the slot receiver's counters are in `p25_p2` (49) |
| 38 | `nxdn` | NXDN conventional on the channel ([nxdn.md](nxdn.md) 6): `nxdn.built` (0 without `CONFIG_NXDN`, and nothing else) `nxdn.on` (the engine runs on this channel), the call heard now or last `nxdn.rx played enc unit late ran src dst emergency` (`src` 0: not known yet; `dst` a group, or a unit when `unit` is 1), `nxdn.tx` (`air_tx_state_t`: 0 idle, then priming, on, ending, done), `nxdn.deny` (`tx_deny_t` of the last refusal), the provider's fit (`AIR_FIT_*`, 3.28) at the rate in use and at each rate `nxdn.fit fit4800 fit9600`, the settings `nxdn.rate rx_ran tx_ran rx_gid unit_id unit_call tx_dst tx_emergency` (as op 40), while the engine runs the parameters it runs on `nxdn.run.rate rx_ran tx_ran rx_gid unit_id unit_call tx_dst` (a stored NXDN channel's own, [nxdn-codeplug.md](nxdn-codeplug.md), else the settings), counters `nxdn.begins begin_fails rx_calls tx_calls tx_filler frames lich_fail sacch_fail facch_fail voice voice_held fec_bits ran_rejects rx_chunks tx_underruns tx_syms tx_failed modem_frames modem_refused modem_tx_frames` (`tx_failed` as `p25.tx_failed`). The voice path is the DMR side's (`ambe.*` in `dmr_stats`); on a radio whose modem plays the voice itself (`dmr.modem_voice` 1) the frames go to the modem instead, counted in `nxdn.modem_frames` (`modem_refused`: calls the modem wouldn't play or record), and on transmit the modem's encoder gives them, counted in `nxdn.modem_tx_frames`. RESET_COUNTERS zeroes the counters |
| 39 | `power` | the transmit power's keys, empty on a radio without them: `tx_drive` (radios with `hal_radio_t.tx_drive_level`) the PA drive of each power level at the channel's transmit frequency, lowest first, `/` between (0: the level doesn't transmit there); `pa_keyup` (radios with the DMR PA key-up, [pa-keyup.md](pa-keyup.md)) its constants (RADIO op 37), `pa_keyup.limits` the board's limits and `pa_keyup.last` the last key-up (op 37 below). In section 0 until view version 6, where they made it outgrow a reply |
| 40 | `dmrip` | the debug link over the air (7): `dmrip.built` (0 without `CONFIG_DEBUGLINK_DMRIP`, and nothing else) `dmrip.id` (the DMR ID the radio answers to) `dmrip.port dmrip.key` (`uid`, `set` or `none`) `dmrip.session dmrip.counter`, counters `dmrip.rx busy bad_auth not_ours old repeats gone refused answered chunks dropped hello`, and the detour runner `detour.phase` (0 idle, 1 arming, 2 clear, 3 running, 4 returning) `detour.left_ms detour.items detour.failed detour.result detour.runs` |
| 41 | `sensors` | the board's temperature sensors and its fan ([temperature.md](temperature.md) 3): `sensor.count`, per sensor `sensor.<i>.kind` (`pa board mcu battery`) `sensor.<i>.mv` `sensor.<i>.dc` (0.1 degree C), `-` where there is none; `fan.on` (`-` without a fan hook); a `CONFIG_THERMAL` build then the over-temperature monitor's `thermal` (`ok`, `warn`, `halt`), `thermal.c10`, `thermal.warnings`, `thermal.popups`, `thermal.halts`, `thermal.off` and `thermal.test` ([temperature.md](temperature.md) 4, [radio-features.md](radio-features.md) 5.8.2) |
| 42 | `ysf` | YSF DN on the channel ([ysf.md](ysf.md) 5): `ysf.built` (0 without `CONFIG_YSF`, and nothing else) `ysf.on` (the engine runs on this channel), the call heard now or last `ysf.rx played late not_dn src src_rid dgid` (`src` the caller's callsign and `src_rid` its radio ID, "" until heard), `ysf.tx` (`air_tx_state_t`), `ysf.deny` (`tx_deny_t` of the last refusal), who we are on air `ysf.rid rid_weak callsign` (the radio ID, [ysf.md](ysf.md) 6; `rid_weak` 1: no usable MCU unique ID, the fallback, which may repeat), the provider's fit `ysf.fit` (`AIR_FIT_*`, 3.28), the RAM DG-IDs `ysf.tx_dgid rx_dgid` (as op 45) and those in force `ysf.run.tx_dgid run.rx_dgid` (a stored YSF channel's own), sending VW (else DN) `ysf.tx_vw run.tx_vw` (RAM, in force) and `ysf.rx_vw` (the call heard is VW), positions `ysf.gps` (the caller's heard; then `ysf.gps_lat gps_lon`, and `ysf.gps_dist_m gps_bearing` when ours is known) `ysf.run.tx_gps` (ours in our next DN call), counters `ysf.begins begin_fails rx_calls tx_calls tx_filler frames fich_fail csd_fail dch_fail voice voice_held fec_bits vch_fixed rx_chunks tx_underruns tx_syms tx_failed` (`tx_failed` as `p25.tx_failed`); the voice paths and receive options are in `ysf_rx` (43), the rooms in `ysf_rooms` (44). DN's voice path is the DMR side's (`ambe.*` in `dmr_stats`). RESET_COUNTERS zeroes the counters |
| 43 | `ysf_rx` | YSF's voice paths and receive options, split from `ysf`: VW's counters `ysf.vw vw_bits` (voice frames, bits their codes corrected), `ysf.voice_switches voice_waits` (the PCM stream handed between the vocoders; voice frames that came before it was), V/D mode 1's `ysf.vd1 vd1_bits vd1_bad` (voice frames, bits their code corrected, frames whose first code word failed; [ysf.md](ysf.md) 3.6), the full-rate voice path's `ysf.vw_frames vw_bad vw_concealed vw_underruns vw_overflows vw_peak vw_tx_encoded vw_tx_dropped vw_mic_peak`, and with `CONFIG_AIR_RX_ADAPT` the soft modem's options ([air-interface.md](air-interface.md) 6.1) `ysf.rx_eq rx_tone_on` (running now), `ysf.rx_tone` (Hz notched, 0.0 none), `ysf.rx_eq_center` (x 16384) `rx_eq_resets rx_tone_blocks rx_tone_picks rx_bench_off`. DN's voice path is the DMR side's (`ambe.*` in `dmr_stats`). `ysf.built` 0 without `CONFIG_YSF`. RESET_COUNTERS zeroes the counters |
| 44 | `ysf_rooms` | YSF's rooms ([ysf.md](ysf.md) 9) `ysf.wx_asked wx_asked_cmd` (commands sent, the last one's `YSF_WX_*`), `ysf.wx_serial wx_kind wx_connected wx_node wx_node_call wx_room wx_rooms wx_rooms_total` (the node's last reply), `ysf.wx_raw_len wx_raw_end wx_raw` (the last data transmission heard: its bytes, the end marker + 1 or 0, and its first 80 bytes in hex, as received until the next transmission starts). `ysf.built` 0 without `CONFIG_YSF` |
| 45 | `bt` | the Bluetooth module ([bluetooth.md](bluetooth.md)): `bt.built` (0 without `CONFIG_BT`, and nothing else) `bt.present` (0 without a module, and nothing else after it) `bt.state` (`hal_bt_state_t`) `bt.scanning bt.audio bt.links bt.link_gen bt.name_default bt.module bt.name`, `bt.link.<n>=<address>,<kind>` per linked device (`hal_bt_kind_t`); in `CONFIG_BT_HOSTLINK` builds the raw log's last 8 lines as 3.31 LINES gives them (`bt.raw_seq`, `bt.raw.<n>`) |
| 46 | `fota` | FOTA updates ([fota.md](fota.md)): `fota.built` (0 without `CONFIG_FOTA`, and nothing else) `fota.area` (1: the board has a staging area) `fota.unsigned` (`CONFIG_FOTA_UNSIGNED`), the record's `fota.rec` (state, [fota.md](fota.md) 4) `fota.rec_value`, the transfer's `fota.xfer` (0 idle, 1 receiving, 2 verifying, 3 ready, 4 failed) `fota.kind` (0 full, 1 delta) `fota.len fota.have fota.chunks`, VERIFY's `fota.phase fota.done fota.total` and `fota.fail` (the status that stopped it) |
| 47 | `aprs_rx` | the APRS receiver and the newest message, split from `aprs` for the reply size: `aprs.built aprs.rx_built`; in RX builds `aprs.rx_peak` (largest sample since the path started: 0 = only silence) `rx_bits` (tone decisions) `rx_hdlc_frames rx_fcs_errors rx_aborts` (the HDLC decoder's) `rx_start_fails` (starts the board's receive path refused, or a receive rate over the build's `AFSK_RATE_MAX`; tried again 1 s later), `aprs.rx_src_blocks rx_src_lost` (the board's receive audio blocks taken and lost to a late read, `hal_afsk_t.rx_stats`; 0 where not counted), `aprs.msg_from msg_text` (the newest received message, when there is one). Built without APRS: `aprs.built=0` |
| 48 | `dmr_modem` | `dmr.built`, then where the modem driver keeps them (`hal_dmr_modem_t.health`) `dmr.modem_stalls dmr.modem_stuck`, after the first of either `dmr.modem_lost_ms dmr.modem_lost_regs` (`dmr.modem_*`: modem interrupts the driver found lost and recovered from: transmissions dropped with no slot interrupt, requests found pending with no handler run; the first one's uptime in ms and four words in hex, the interrupt controller's as the driver's source lists them; any count above 0 is a lost interrupt) `dmr.modem_fault dmr.modem_recovers` (1 while the modem chip doesn't answer and its driver restarts the chip: DMR PTT and data are refused with `dmr.tx_error=modem_fault`, `tx_deny=modem_fault`; the restarts after which the chip answered again, [modem-sct.md](modem-sct.md) 11), and `voice.tx_mic_level_db voice.tx_mic_spread_db voice.tx_mic_zc voice.tx_mic_blocks` (`voice.tx_mic_*`: the latest transmission's mic blocks (20 ms each, the board's samples before the gain scaling) as content, which a peak can't show: the 90th percentile block's level from the sample-to-sample differences (a high pass, so hum doesn't count; dB re 1 LSB rms in 3 dB steps), that minus the 10th percentile's (speech 20 dB and more, a floor or a hum a few), the median zero crossings a block (speech 5-40, white noise about 80) and the blocks counted; a cut mic reads as the ADC's floor: low level, no spread). In `dmr` until view version 9, where they made it outgrow a reply. Built without DMR: `dmr.built=0` |
| 49 | `p25_p2` | the P25 Phase 2 slot receiver's counters ([p25-phase2.md](p25-phase2.md) 7.2): `p25t.p2_built` (0 without `CONFIG_P25_PHASE2`, and nothing else), then `p2_bursts p2_isch p2_isch_bad p2_slips p2_duid_bad p2_pdus p2_rs_fail p2_crc_fail p2_voice p2_voice_bad p2_voice_bits p2_ess p2_ess_fail p2_seeds p2_lost p2_calls` (from power on, 16 bits). In `p25_trunk` until view version 9, where they made it outgrow a reply |
| 50 | `radio_set` | the radio settings `set.tot_s set.tot_warn_s set.bcl set.roger_beep set.tx_inhibit set.scan_resume set.scan_hold_s set.scan_delay_ms set.scan_dwell_ms set.scan_priority set.beep_level set.key_beep set.dual_delay_ms set.vox set.vox_level set.vox_tail_ms set.rx_save set.rx_save_idle_s set.battery_off_s set.reply_s` (a number, or `codeplug` for the hang times; `docs/spec/radio-features.md`), `set.mic_gain` (the Mic gain step in effect, 0-10) `set.mic_gain_board` (1: the board sets it in its audio path for FM and DMR, `radio-features.md` 3.6), with CONFIG_SIG_TONES `set.sig_fm_begin` (setting 41 of op 24). In `features` until view version 9, where they made it outgrow a reply |
| 51 | `net_tcp` | the network counters, split from `net` for the reply size: with TCP `tcp.open tcp.segs_in tcp.segs_out tcp.retransmits tcp.rst_out tcp.bad_checksum tcp.accepted tcp.refused tcp.no_slot tcp.timeouts` (`tcp-services.md`), then `netif.rx netif.rx_dropped netif.tx netif.tx_busy netif.reconnects netif.switch_fallbacks netif.tx_stalls`; `net_tcp.built=0` without the network services |
| 52 | `board_more` | the board's own keys (`board_t.view_line`) past the first 24, which are in `board`; empty on a board with fewer |
| 53 | `m17` | M17 conventional on the channel ([m17.md](m17.md) 8.1, 10): `m17.built` (0 without `CONFIG_M17`, and nothing else), `m17.on` (the engine runs on this channel), `m17.fit` (the provider's `AIR_FIT_*`), the call heard `m17.src` and `m17.dst` (callsign text, empty until the link setup frame's CRC is 0), `m17.can` (the channel's CAN), `m17.late`. While the engine runs, `m17.run.can` `m17.run.squelch` `m17.run.dst` show the stored M17 channel's parameters or the settings in force (squelch 1 selects only this CAN, destination `ALL` means broadcast). `m17.run.call` is the callsign in force, empty when none. `m17.bert.on` (a BERT count or transmission was asked for), `m17.bert.sync` (the receiver is synced on the sequence, M17 G.2), `m17.bert.bits` `m17.bert.errs` `m17.bert.frames`, `m17.begins` `m17.begin_fails`. With packets, `m17.packet.built=1`, counters `m17.packets` (CRC-good packets counted, including those rejected by CAN squelch), `m17.packet_crc_fail` (final packet frames with a bad CRC), `m17.fec_bits` (packet decoder trials, including over-limit frames), `m17.fec_reject`, `m17.can_reject`, `m17.packet.unsupported`, `m17.packet.bad_address`, `m17.packet.malformed`, `m17.packet.fec_peak`. The last admitted receive copies together as `m17.packet.rx_seq` (`received_seq` at insertion), `m17.packet.rx_src`, `m17.packet.rx_len` (wire content bytes, type and UTF-8 text, without the final NUL), `m17.packet.rx_cut`, `m17.packet.rx_hex` (the first 48 of those bytes in hex, no view key injection). The last armed send copies together as `m17.packet.tx_seq` (the request serial the radio handed back on admission; `tx_result` 0 until it completes), `m17.packet.tx_dst`, `m17.packet.tx_result` (`radio_m17_msg_tx_reason_t`, [m17.md](m17.md) 8.2). Without packets in an M17 build: `m17.packet.built=0`. With voice: `m17.voice_mem` (1 when the current session has codec workspace), `m17.engine_bytes` (the voice receive counters are in `m17_voice`). RESET_COUNTERS zeroes the packet counters only; the last event snapshots are unchanged |
| 54 | `m17_cal` | M17 codec bench measurements and live voice TX counters ([m17.md](m17.md#9-voice)). `c2.loop_cycles` times the integer loop, `c2.dec_nosched` times a decode with scheduling suspended, and `c2.dec_masked` times a decode under the FreeRTOS interrupt mask. `c2.enc_cycles` and `c2.enc_mean` are peak and mean cycles for 50 deterministic non-silent encodes, each timed with scheduling suspended; `c2.enc_frame` is the first packed frame as 16 hex digits. Encoder measurements are zero in a decoder-only build. Bench measurements are zero before the first run. The same view carries the bench result: `c2.dec_cycles` (maximum elapsed platform cycles over 50 plain decodes), `c2.dec_crc` (hex PCM CRC), `c2.audio_free` (audio task stack high-water mark in bytes free), `c2.scratch` and `c2.dec_bytes` (workspace and state sizes in bytes), `c2.enc` (1 with the encoder linked, 0 in a decoder-only build), `c2.dec_mean` (mean plain-decode cycle count), `c2.prof_total` (mean total cycles per profile decode), `c2.probe_cycles` (minimum empty `hal_cycles` pair cost), and per profile decode `c2.cos_cycles` `c2.cos_calls`, `c2.exp2_cycles` `c2.exp2_calls`, `c2.log2_cycles` `c2.log2_calls`, `c2.rfft_cycles` `c2.rfft_calls`, `c2.irfft_cycles` `c2.irfft_calls`. (They were in the `m17` view until the packet keys pushed them past a reply.) Live counters for the active M17 session are `m17v.tx_encoded` (20 ms blocks encoded), `m17v.tx_dropped` (encoded blocks dropped on a full queue), and `m17v.tx_underruns` (40 ms stream frames that needed fallback while capture was active, from the first pair on: the priming at key-up is not counted), and the latest transmission's mic: `m17v.tx_mic_peak` (largest raw sample, before the high-pass), `m17v.tx_enc_peak` (largest sample the encoder got after the gain, 0 at unity) and `m17v.tx_mic_low_db` (the limiter's lowest gain, `-` before one), with `m17v.mic_pcm_db` (the gain set now, dB, as `voice.mic_pcm_db`: a lowest gain under it comes with an encoder peak near 28000); `m17v.tx_mic_rms_db` (the live mic's speech level: RMS of the loudest 30 % of 100 ms windows, raw and AC only, dBFS, `-` before a window), `m17v.tx_mic_windows`, `m17v.tx_mic_dc` (the latest block's mean), `m17v.tx_mic_held` and `m17v.tx_mic_hold_peak` (the blocks held silent at key-up and their largest raw sample). TX counters are zero without an active voice workspace or in a decoder-only build. Without `CONFIG_M17_VOICE` or the debug link: `m17_cal.built=0`, and nothing else. |
| 55 | `tasks_cpu` | With `CONFIG_TASK_CPU=y`, `tcycles.<name>` is the low 32 bits of the task's accumulated run time and `tcpu.<name>` is its share in permille, rounded down. Names use the same key rules as `tasks`. `tasks_cpu.cycles` is the total number of platform cycles in the window, `tasks_cpu.idle` is the idle task's share, and `tasks_cpu.omitted` counts live tasks past the 16-row limit. Without the switch: `tasks_cpu.built=0`, and nothing else. |
| 56 | `m17_rx` | The receive FEC of M17 voice ([m17.md](m17.md#92-receive)), plain voice stream frames that passed CAN squelch. `m17v.fec_limit` is `M17_VOICE_ERR_MAX` (12): a frame with more Viterbi corrections is played as lost. The latest call's figures, zeroed when a call is heard from its link setup frame or its LICH (not by a BERT lock): `m17v.last_fec_frames` (frames decoded), `m17v.last_fec_sum` and `m17v.last_fec_peak` (their Viterbi corrections, summed and the most in one frame), `m17v.last_fec_hist` (frames by corrections, comma separated: 0, 1-2, 3-5, 6-11, 12 and over), `m17v.last_fec_over` (frames over the limit), `m17v.last_lich_bad` (frames whose LICH failed its Golay check and whose payload was decoded anyway), `m17v.last_lich_played` (of those, played), `m17v.last_lsf` `m17v.last_lsf_sum` `m17v.last_lsf_peak` (link setup frames whose CRC passed, and their corrections). The same keys without `last_` count since boot or RESET_COUNTERS. Without `CONFIG_M17_VOICE`: `m17_rx.built=0`, and nothing else. About 670 bytes at the widest values |
| 57 | `m17_voice` | The M17 voice receive counters, apart from `m17`, which with them and the packet keys outgrew a reply. `m17v.rx_frames` `m17v.rx_lost` `m17v.rx_underruns` `m17v.rx_dropped` `m17v.rx_discarded` (codec frames decoded, frames given to the decoder as lost, blocks with nothing queued during a call, codec frames not queued because the queue was full, and codec frames queued but never played: an old call's, or a call that ended before playback started; since boot, kept after the session's memory is released), `m17v.rx_own` (codec frames of our own over repeated back after unkey, not played, [m17.md](m17.md) 9.5; since boot), `m17v.spk_reprimes` (the board's speaker queue ran out mid-stream and was primed again, since boot, any stream; 0 on a board that doesn't count them), `m17v.rx_shed` (blocks not decoded because the idle task had been out for 1,000 ms or more, [m17.md](m17.md) 9.2; since boot), `m17v.last_frames` `m17v.last_lost` `m17v.last_underruns` `m17v.last_dropped` `m17v.last_discarded` `m17v.last_reprimes` (the latest received call's share of those, from its first block). RESET_COUNTERS leaves them. Without `CONFIG_M17_VOICE`: `m17_voice.built=0`, and nothing else |

Each `tasks_cpu` read advances a baseline shared by all readers, including HTTP and unfiltered view requests.
Read the section twice and use the second reply. `rfoundry_debug.py tasks cpu [--window S]` does this and sorts
the results by share. The default wait is two seconds. A zero-cycle window means the first read, no elapsed cycles,
or a window of at least 2³² cycles. Each case returns zero shares and starts a fresh window. Task deltas use unsigned
subtraction across counter wrap. A task created within a window contributes its time since creation. A task that
has already exited has no row, so short-lived tasks and rounding can leave the reported shares below 1,000.

FreeRTOS reads `hal_cycles()` through a clock extended to 64 bits at each scheduler switch and RTOS tick. The
STM32F4 uses DWT core cycles. The HR_C7000 uses its free-running APB timer 2 because that is the platform's
`hal_cycles()` source. FreeRTOS charges interrupts to the task active at the time. Measuring ISR time separately
would require timing interrupt entry and exit, including nested interrupts, on each platform.

With `CONFIG_KEY_ASSIGN` and at least one assignable key, `link` also reports `key.first.bit` (the first
`board.side_keys` entry, for KEY kind 1) and `key.first.press` (its saved `keyfn_t`, [ui.md](ui.md#31-key-assignment)).
The saved value changes after the Settings write completes; it lets a test restore the assignment through the UI.

A request longer than the section byte asks for a page: offset u16, limit u16 and a key prefix (any length, none for
every key). The reply keeps the `section=` line and the lines that start with the prefix, skips those before the
offset (counted in bytes of the matching lines), and stops at whole lines before limit bytes of text (0, or more than
a reply holds: a whole reply; less than 64: 64). A page's first line goes whole even when longer than the limit. When
lines are left, the last line is `more=<offset>`, the offset of the next page. The radio renders the section into one
reply each time, so a page costs the same on the radio and less on the link: over the air (7) a page of 200 bytes fits
one datagram. Pages cover only what fits one reply: when the section was cut short, the last page also carries
`truncated=1`, whatever the prefix. Only builds with `CONFIG_DEBUGLINK_DMRIP` page; the others answer every request
with the whole section, and the host applies the prefix itself.

Value forms: numbers in decimal (`temp`, `input.*keys` in hex with `0x`), states as lower-case words, tones as
`type:value` (`ctcss:1000` = 100.0 Hz, `dcs:19` = D023), strings as they are with control characters replaced by
`?`. Built without DMR the DMR sections hold `dmr.built=0`; built without the DMR data features `dmr_data` holds
`data.built=0`. The DMR sections are rendered in
`core/debuglink/debuglink_view_dmr.c`, apart from the rest, so DMR work can extend them.

### 3.8 RADIO

Radio requests, queued to the radio core exactly as the UI sends them (`core/radio/radio.h`); the radio core may
refuse them as it would refuse the UI (e.g. a bandwidth change on a DMR channel). Read GET_VIEW to see the effect.
At most one per 20 ms (busy otherwise; the radio core's queue holds 16).

| Op | Arguments | Request |
|---|---|---|
| 1 | dir i8 | `radio_req_channel_step`: next / previous channel in the zone |
| 2 | pos u16 | `radio_req_zone_pos`: position in the zone, 0-based |
| 3 | index u16 | `radio_req_zone` |
| 4 | on u8 | `radio_req_vfo` |
| 5 | hz u32, [tx_hz u32] | `radio_req_vfo_set_tx` (simplex without tx_hz, whatever split the VFO had; a tx_hz the radio can't transmit on refuses the request; in the DMR VFO it retunes the DMR VFO) |
| 6 | dir i8 | `radio_req_vfo_step` |
| 7 | dir i8 | `radio_req_power` (wraps; a temporary change on a channel, the VFO's own power in the VFO) |
| 8 | dir i8 | `radio_req_squelch` |
| 9 | bw u8 | `radio_req_bandwidth`: 0 12.5 kHz, 1 25 kHz |
| 10 | which u8, type u8, value u16 | `radio_req_tone`: which 1 TX, 2 RX, 3 both; type 0 none, 1 CTCSS (Hz x 10), 2 DCS, 3 DCS inverted |
| 11 | on u8 | `radio_req_monitor` |
| 12 | none | `radio_req_clear_temporary` |
| 13 | none | `radio_req_reply_cancel` (DMR builds) |
| 14 | none | `hostlink_hotspot_exit`: leave hotspot mode |
| 15 | target u32 | `radio_req_dmr_target`: ID or talkgroup in bits 23:0, bit 24 = private call (DMR builds). In the DMR VFO it is the VFO's own talk target, kept with its settings (`dmr-voice.md` 2.1) |
| 16 | index u16 | `radio_req_dmr_contact`: a codeplug contact as the talk target |
| 17 | none | `radio_req_dmr_call_back`: talk to the last call heard (its ID if private, its talkgroup if group) |
| 18 | none | `radio_req_dmr_target_clear`: back to the channel's talk target |
| 19 | type u8, key u16 | `radio_req_dmr_privacy`: basic privacy key in RAM, type 0 off, 1 Motorola BP (key 1-255), 2 Anytone BP (CONFIG_DMR_PRIVACY builds; never stored) |
| 20 | cmd u8 [, pos u16 \| pane u8] | `radio_req_scan`: 0 stop (stay where it is), 1 zone, 2 VFO (the band of the VFO frequency), 3 dual watch (pos = the second channel, required), 4 cancel (back to where it started), 5 nuisance delete (skip the current channel until the scan ends), 6 toggle (CONFIG_SCAN builds). Dual watch: stop, cancel and toggle end it on the selected channel and count in `dual_stops`, so the UI keeps it off as if the user stopped it. 7 select (pane 0 A, 1 B; `radio_req_dual` with the same pair): the UI follows, and the channel, zone and VFO requests (ops 2-6) then change that channel. UNAVAILABLE when the watch is off or not built (`CONFIG_DUAL_WATCH`). `rfoundry_debug.py radio scan select a\|b`. 8 dual watch of VFO A and VFO B, A selected (UNAVAILABLE without `CONFIG_DUAL_WATCH`) |
| 21 | lo u32, hi u32 | `radio_req_scan_vfo`: VFO scan from lo to hi Hz in the VFO step |
| 22 | beep u8 [, delay u8] | `radio_req_beep`: 1 key (only with `set.key_beep`), 2 error, 3 TX permit, 4 TX deny, 5 call end, 6 time-out warning, 7 battery low, 8 battery critical, 9 scan hold, 10 emergency, 11 message, 12 TX permit before keying, 13 the speaker test's sweep, 14 system back, 15 call alert (`radio-features.md` 4; CONFIG_BEEP builds). A delay of 1-255 s plays it that much later (`radio_req_beep_after`), so a radio that mutes its speaker with the cable in can be unplugged first; a later request replaces one still waiting |
| 23 | on u8, max_ms u16 (optional) | `radio_req_tone_burst`: the 1750 Hz burst, keys up while on (FM channels, CONFIG_FM_TX_TONES builds). It ends by itself `max_ms` after it started (0 or missing: `inject_max_ms`, also the cap), as PTT does, so a host that goes away, or a link the radio's own transmission jams, can't leave the radio keyed; `tone_burst_max_ms` in the version reply is the cap, and its presence says the burst has the limit |
| 24 | id u8, value u16 | one radio setting (`radio_set_settings`: in effect at once and saved by the settings store, as from the settings screen; the ids marked "not stored" below are RAM only): 1 tot_s, 2 tot_warn_s, 3 bcl (0 off, 1 carrier, 2 wrong tone), 4 roger_beep, 5 tx_inhibit, 6 scan_resume (0 time, 1 carrier, 2 stop), 7 scan_hold_s, 8 scan_delay_ms, 9 scan_dwell_ms (stored only: the scan uses the board's dwell, `radio-features.md` 2), 10 scan_priority, 11 beep_level (0-100), 12 key_beep, 13 vox (0 off, 1 channel, 2 all), 14 vox_level (0-10), 15 vox_tail_ms, 16 rx_save (0-3), 17 rx_save_idle_s, 18 battery_off_s, 19 scan_beep, 20 reply_s (0-30, 255 = the codeplug's hang times), 21 roam_rssi_dbm (-125..-60, two's complement), 22 roam_hyst_db (1-30), 23 roam_probe (0 passive, 1 wake), 24 roam_check_s (0 or 30-3600), 25 roam_beacon_s (0 or 10-600), 26 roam_beacon_len_s (1-10), 27 roam_survey (0 off, 1 synced, 2 per site), 28 rpt_beacon (0/1), 29 mic_gain (0-10, `radio_set_mic_gain`: the UI's stored setting is not changed, so a restart brings it back; unavailable when the setting does nothing in this build), 30 dual_delay_ms (0-10000), 31 enc_options (0-7, the vocoder's encode options `VOCODER_OPT_*` for the next frames, `ambeVoiceSetEncodeOptions`: not stored, so a restart or a change of Mic noise reduction or Mic AGC brings the settings' back; 0 gives the AMBE+2 hosts' plain 0x800 word; unavailable when the vocoder has no options, a bad argument in builds without DMR; `dmr-voice.md` 6), 32 zs_offers (0 off, 1 ask; `zone_share_set_offers`, not stored: a restart brings back the stored setting; unavailable without `CONFIG_ZONE_SHARE`; `zone-share.md` 5.1), 33 sfr_cwid (the SFR repeater's CW ID interval, `sfr.md` 4: 0 off, 1 5 min, 2 10 min, 3 15 min, 4 30 min; refused without `CONFIG_SFR`), 34 sfr_rx (an SFR user's receive mode, `sfr.md` 4: 0 repeater only, 1 first copy, 2 dual-path RX; refused without `CONFIG_SFR`), 35 ref_trim (the reference trim, ppb -10000..+10000 as two's complement, rounded to 100 ppb (0.1 ppm); `radio_set_ref_trim`: not stored, so a restart brings back the stored setting; unavailable on a radio without `hal_radio_t.ref_trim`; `radio-features.md` 6.1), 36 tones_off (the Settings > Sound tones that are off, bits as `beep.tones_off`; stored as the menu stores them, `codeplug_keys_store`: each tone's key is written to the codeplug's settings area when it can be, `codeplug-settings.md` 5.2; busy when the codeplug holds a key that couldn't be updated; a bit past the tones is a bad argument), 37 gps (Settings > Location > GPS, 0 off, 1 on; stored and applied as the menu does: `board_t.gps` switches the module's power once it has been heard, [position.md](position.md) 2; unavailable without `CONFIG_GPS` or on a radio without a module), 38 brightness (the backlight brightness over the stored setting, 10-100 %, 0 ends the override; `ui_brightness_override`: not stored, so a restart brings back the stored setting; the dim and off times still apply; `ui.backlight` in `link` shows the level set), 39 handset_spk (the hand microphone's speaker on beside the radio's own, 0 off, 1 on; `radio_set_speaker_out`: not stored, so a restart brings back the stored setting; unavailable on a radio with no speaker besides its own; `radio-features.md` 4.2a), 40 voice_copy (0 off, 1 on; a modem that plays the DMR voice itself also gives the MCU the frames it demodulated, `HAL_VF_RELAY`, counted in `voice.rx_in rx_bad rx_bit_errors rx_repeats`, so a test tells a call that plays from one only shown: a modem that decodes none of a call can hand over the same frame again and again, so only `rx_in` less `rx_repeats` and `rx_bad` counts as voice, and a burst the modem gave no frames for counts as repeats of the silence frame; for receive only, a call sent with it on carries no speech; the call received still plays from the modem and `voice.rx_frames` and `rx_peak` stay 0; not stored; unavailable on a radio whose voice the MCU decodes; [modem-sct.md](modem-sct.md) 7.5), 41 sig_fm_begin (Settings > Signaling tones, an FM transmission's start: 0 the radio's own, 1 off, 2 the speaker, 3 on air, 4 both, as `sig_out_t` in `core/radio/sigtone.h`; saved by the settings store, not as the codeplug's record of the tone, so a codeplug that holds one brings it back at a restart; unavailable without `CONFIG_SIG_TONES`; shown as `set.sig_fm_begin`). Out of range: bad argument |
| 25 | on u8: 1 network, 0 serial | switch the USB personality once the reply has gone out (`CONFIG_USB_NETWORK`; status 4 without it). The radio re-enumerates; in network mode this link answers over UDP to the radio's address, port 3334 (`docs/spec/usb-network.md`) |
| 26 | cmd u8 | `radio_req_roam` (CONFIG_DMR_ROAMING builds; status 4 without): 0 zone off, 1 zone on, 2 zone toggle (the current zone's roaming flag, stored), 3 roam now, 4 lock to this site, 5 unlock, 6 lock toggle ([dmr-roaming.md](dmr-roaming.md) 6.1) |
| 27 | flags u8, link IP u32 | the USB network settings, stored and applied at once (`docs/spec/usb-network.md` 5.4): bit 0 the network personality at power-on, bit 1 control station passthrough, bit 2 the fixed link pair; the radio's link address (0 = 192.168.10.1). Bits 1 and 2 need `CONFIG_DMR_CONTROL_STATION` (ignored without); UNAVAILABLE without `CONFIG_USB_NETWORK`. `rfoundry_debug.py radio usb-settings [boot] [passthrough] [fixed[=IP]]` |
| 28 | on u8: 1 start, 0 end | PPP on the serial host port once the reply has gone out (`CONFIG_NET_PPP` builds; status 2 without): 1 starts it actively (our LCP Configure-Request goes out at once; ignored while the USB network adapter is in use), 0 ends it with LCP Terminate (send it over UDP while PPP runs). pppd starts PPP by itself, so 1 is only for peers that wait. While PPP runs this link answers over UDP to the radio's address, port 3334, as in USB network mode (`ppp.md` 4). `rfoundry_debug.py radio ppp on\|off` |
| 29 | pattern u8 | `radio_req_vibrate`: 1 message, 2 call, 3 emergency, on the board's motor whatever the Vibrate setting (CONFIG_VIBRATE builds; status 4 without; nothing happens on a radio without a motor). `rfoundry_debug.py radio vibrate message\|call\|emergency` |
| 30 | step u8 | the speaker volume (`radio-features.md` 4.2): step 0 (mute) to `volume.max` (16), or 0xFF = back to the knob (a radio without a knob: back to its default step). A radio without a knob (`volume.src=soft`) stores the step like the UI and applies it; one whose MCU reads the knob (`knob`) holds it in RAM over the knob (`override`) until 0xFF or a restart; one whose volume control works in analog hardware (`none`) answers UNAVAILABLE (4); a step over 16 other than 0xFF answers BAD_ARG. `rfoundry_debug.py volume [N\|knob]` |
| 31 | mode u8, cc u8, ts u8 | `radio_req_mode`, `radio_req_dmr_color_code`, `radio_req_dmr_timeslot` in one request: mode 0 FM, 1 DMR, 2 P25 ([p25.md](p25.md) 7.1), 3 NXDN ([nxdn.md](nxdn.md) 6.1), 4 YSF ([ysf.md](ysf.md) 5) (refused in the listen-only bands) (0xFF = keep), color code 0 to 15 (0xFF = keep), timeslot 1 or 2 (0 = keep). On a channel these are temporary changes, in the VFO the VFO's own settings (`dmr-voice.md` 2.1); the radio core refuses what it can't do (a mode change in a VFO needs both `FM` and `DMR` built; check the `core` view). UNAVAILABLE without `CONFIG_DMR`, for mode 2 without `CONFIG_P25`, for mode 3 without `CONFIG_NXDN`, for mode 4 without `CONFIG_YSF`. `rfoundry_debug.py radio mode fm\|dmr\|p25\|nxdn\|ysf`, `radio cc N`, `radio ts N` |
| 31 | mode u8, cc u8, ts u8 | `radio_req_mode`, `radio_req_dmr_color_code`, `radio_req_dmr_timeslot` in one request: mode 0 FM, 1 DMR, 2 P25 ([p25.md](p25.md) 7.1), 3 NXDN ([nxdn.md](nxdn.md) 6.1), 4 M17 ([m17.md](m17.md) 10) (refused in the listen-only bands) (0xFF = keep), color code 0 to 15 (0xFF = keep), timeslot 1 or 2 (0 = keep). On a channel these are temporary changes, in the VFO the VFO's own settings (`dmr-voice.md` 2.1); the radio core refuses what it can't do (a mode change in a VFO needs both `VFO_FM` and `VFO_DMR`; check the `core` view). UNAVAILABLE without `CONFIG_DMR`, for mode 2 without `CONFIG_P25`, for mode 3 without `CONFIG_NXDN`, for mode 4 without `CONFIG_M17`. `rfoundry_debug.py radio mode fm\|dmr\|p25\|nxdn\|m17`, `radio cc N`, `radio ts N` |
| 32 | none | `radio_req_vfo_copy`: copy the channel on view to the VFO and open it (`dmr-voice.md` 2.2). The check is the radio core's own, made on the current view: OK when the request went out (read the `core` view for the VFO's values), REFUSED for a mode without a VFO in this build or a frequency outside the bands, UNAVAILABLE without a VFO or when already in the VFO. `rfoundry_debug.py radio copy-vfo` |
| 33 | on u8 (0 / 1) | the DMR voice test signal (`ambeVoiceSetTestSignal`, RAM only): 1 the encoder gets a generated triangle tone, about -12 dBFS, whose pitch steps through 300, 500, 700, 1100 and 1500 Hz one vocoder frame (20 ms) each, in place of the mic; 0 the mic again. Consecutive frames differ, so an over carries known, varying audio whatever the mic hears (`tests/hil/test_dmr_audio_smoke.py`). BAD_ARG above 1, UNAVAILABLE without DMR or where the modem encodes the voice itself (`BOARD_NO_PCM`). The `dmr` section shows it as `voice.tx_test`. `rfoundry_debug.py radio voice-test on` / `off` |
| 34 | digit u8, down u8 | `radio_req_dtmf`: a DTMF key's down (1) or up (0) during FM TX (`radio-features.md` 3.7), with the same timing as a key. digit is ASCII `0`-`9`, `*`, `#`, `A`-`D`. A down is REFUSED unless the `features` view's `dtmf_ready` is 1; an up is always taken. A digit that isn't DTMF or a short argument answers BAD_ARG, a build without `CONFIG_DTMF` UNAVAILABLE. `rfoundry_debug.py radio dtmf DIGITS [ms]` |
| 35 | flags u8, n u8, hz u32 × n | the test TX limit (`tx_limit_set`, [radio-features.md](radio-features.md) 3.1), RAM only: a restart clears it. Flags bit 0 blocks every transmission; else the radio keys only on the n frequencies (Hz, n ≤ 10); no block and n 0: off. Set before the reply. The `core` view shows it (`txlim`). A flag bit other than 0, n over 10 or a length that isn't 2 + 4n answers BAD_ARG. `rfoundry_debug.py radio tx-limit off\|block\|MHZ[,MHZ...]` |
| 36 | drive u16 | the PA drive of the next transmission (`hal_radio_t.tx_drive`), for power calibration with a wattmeter ([power-calibration.md](../testing/power-calibration.md)): in the board's own units (its power control DAC counts), in place of the power level's drive, from the next key-up until that transmission ends; 0 = the level's drive again. Set it before key-up: a change during a transmission takes effect at the next one. Every transmit rule still applies (the arm, the test TX limit, a level the radio can key at that frequency). RAM only. A drive over the board's limit or a short argument answers BAD_ARG, a radio without the hook UNAVAILABLE. The `power` view's `tx_drive` lists each level's drive. `rfoundry_debug.py radio tx-drive N\|off` |
| 37 | dead_pm u16, knee_us u16, slope_us u16, window_us u16, settle_us u16, pa_us u16, then ease_pm u16 and lift_pm u16, ease_pm alone, or nothing (0 for each left out); or none | the DMR PA key-up constants ([pa-keyup.md](pa-keyup.md) 2), RAM only, for calibrating a radio: a restart or no argument restores the board's. Taken at the next key-up. Out of range (a window earlier than the board's sequence allows, a settle time not under the window) or a length other than 0, 12, 14 or 16 answers BAD_ARG, a radio that doesn't key this way or a build without DMR UNAVAILABLE. The `power` view shows them (`pa_keyup`), the board's limits (`pa_keyup.limits`: its earliest point in µs and its drive limit) and the last key-up (`pa_keyup.last`: boost, drive, the boost's, the PA's and the drive's points in µs, then the top drive and the anchor it was planned against). `rfoundry_debug.py radio pa-keyup DEAD_PM KNEE_US SLOPE_US WINDOW_US SETTLE_US PA_US [EASE_PM [LIFT_PM]]\|default` |
| 38 | a u8 | `radio_req_vfo_sfr`: the VFO's SFR role ([sfr.md](sfr.md) 4), a as a codeplug channel's SFR byte A (role bits 0 = none; the outbound color code is the VFO's own), saved with the VFO. The radio core takes it in the VFO only, and in force only in DMR on one frequency: read `dmr.sfr_role` (in force) and `ch.sfr` (stored). A role byte over 4 or a short argument answers BAD_ARG, a build without `CONFIG_SFR` UNAVAILABLE. `rfoundry_debug.py radio sfr off\|user\|user-erdm\|rpt\|rpt-erdm [ts=1\|2] [framing=N] [hang=N]` |
| 39 | start u16, step i16, count u8, on_ms u8, off_ms u8, ceiling u8, mark_ms u8 | the PA drive sweep on the FM carrier the radio transmits now (`radio/pa_sweep.h`, [pa-keyup.md](pa-keyup.md)): `count` drives from `start` by `step`, each held `on_ms` then off `off_ms`, none above `ceiling` % of the top level's drive; returns when done. The view's `pa_sweep.last` gives the points run and the top drive. Refused when not transmitting FM |
| 40 | key_ms u16, gap_ms u16, flags u8 (bit 0 the constants follow, bit 1 the host port re-attaches after the reply, bit 2 the radio restarts after the reply, bit 3 lift_pm follows the constants), n u8, [seven u16 key-up constants when flags bit 0, then lift_pm u16 when bit 3 too (else 0)], n drives u16 | the PA key run ([pa-keyup.md](pa-keyup.md) 4, `radio/pa_keyrun.h`): the radio keys DMR on its channel once per drive, `key_ms` each (1..2000) with `gap_ms` (100..2000) after the key-down, by itself; the constants, when given, are set first as op 37's. The reply comes when the run ends (refused: it stopped short). The `features` view's `pa_keyrun.last` gives the keys run and the keys asked. Without DMR: unavailable |
| 41 | n u8 | voice capture (`ambeVoiceCaptureArm`, `CONFIG_VOICE_CAPTURE` builds; status 4 without, and where the modem plays the voice itself, `BOARD_NO_PCM`): the next n voice frames received (up to 32), raw as on air before the FEC, lost frames marked; 0 stops. Arming clears what was captured. The `voice_cap` section shows them. For receive tests that compare the bits with what was sent. `DebugLink.voice_capture(n)`, `voice_frames()` |
| 42 | rx_nac u16, tx_nac u16, rx_tgid u16, talkaround u8, flags u8, tx_dst u32, unit_id u32 | the P25 settings ([p25.md](p25.md) 7.2), RAM only, for the VFO and a mode changed for now (a stored P25 channel runs on its own parameters, and takes only `unit_id` from here): NACs 0 to 0xFFF (`rx_nac` 0xF7E takes every NAC), `rx_tgid` 0 plays every call, talkaround 0 auto, 1 on, 2 off, flags bit 0: PTT calls the unit `tx_dst` (24 bits), else the talk group `tx_dst` (16 bits), `unit_id` 0 = the radio's DMR ID. The engine takes them at once, or when a transmission ends; read the `p25` view. BAD_ARG out of range, UNAVAILABLE without `CONFIG_P25`. `rfoundry_debug.py radio p25 [nac=N] [rx_nac=N] [tx_nac=N] [rx_tgid=N] [talkaround=auto\|on\|off] [tg=N\|unit=N] [unit_id=N]` changes only the fields given |
| 43 | flags u8, rx_ran u8, tx_ran u8, rx_gid u16, unit_id u16, tx_dst u16 | the NXDN settings ([nxdn.md](nxdn.md) 6.2), RAM only, for the VFO and a channel in NXDN for now (a stored NXDN channel runs on its own): flags bit 0 9600 bit/s (else 4800), bit 1 PTT calls the unit `tx_dst` (else the group `tx_dst`), bit 2 emergency calls; `rx_ran` 0 takes every RAN, `tx_ran` 0 to 63, `rx_gid` 0 plays every call of the RAN, else only that group and calls to `unit_id`, `unit_id` 1 to 65519. The engine takes them at once, or when a transmission ends; a new rate starts it over. Read the `nxdn` view. BAD_ARG out of range, UNAVAILABLE without `CONFIG_NXDN`. `rfoundry_debug.py radio nxdn [rate=9600\|4800] [ran=N] [rx_ran=N] [tx_ran=N] [rx_gid=N] [tg=N\|unit=N] [unit_id=N] [emergency=0\|1]` changes only the fields given |
| 44 | target u32 | `radio_req_dmr_focus`: the focused row's target as op 15 (0 = none), as a list on the screen sets it: the next PTT calls it once and keeps it for the reply window ([dmr-voice.md](dmr-voice.md)). UNAVAILABLE without `CONFIG_DMR`. `DebugLink.dmr_focus(id, private)`, `rfoundry_debug.py radio focus ID [private]` |
| 45 | tx_dgid u8, rx_dgid u8 [, bench u8 [, vw u8]] | the YSF DG-IDs ([ysf.md](ysf.md) 5.1), RAM only, for the VFO and a channel in YSF for now (a stored YSF channel runs on its own): 0 to 99 each, `rx_dgid` 0 hears every DG-ID. `bench` (optional): the soft modem's receive options turned off for an A/B, bit 0 the equalizer, bit 1 the tone notch, bit 2 the DCS remover, from the next symbol (0: all on, 0xFF: as they are). `vw` (optional, 0 without it): 1 sends VW, 0 DN. The engine takes them at once, or when a transmission ends. The callsign and the radio ID have no op: the codeplug and the MCU give them ([ysf.md](ysf.md) 6). Read the `ysf` view. BAD_ARG out of range, UNAVAILABLE without `CONFIG_YSF`. `rfoundry_debug.py radio ysf [dgid=N] [tx_dgid=N] [rx_dgid=N] [vw=on|off] [eq|tone|dcs=on|off]` changes only the fields given and keeps the DG-IDs and voice in force (`ysf.run.*`) for the rest |
| 46 | cmd u8, then fields per cmd | the M17 settings, BERT and text messages ([m17.md](m17.md) 8.1, 10), RAM only. `cmd` 0 changes settings, 1 counts received BERT, 2 transmits BERT on the M17 channel (it keys), 3 stops and returns the next transmission to voice, 4 queues a text message, and 5 runs the codec bench with `CONFIG_M17_VOICE`. Commands 1 to 3 and 5 are one byte. For cmd 0, settings fields are optional and trailing: CAN 0 to 15 (`0xFF` keeps), squelch 0 or 1 (`0xFF` keeps), destination 6 bytes big-endian (every byte `0xFF` keeps; 0 is stored as the broadcast address), callsign 9 bytes (a first 0 keeps; a callsign `m17_addr_encode` rejects is BAD_ARG). For cmd 4: destination 6 bytes big-endian, then UTF-8 text through the end of the frame (no NUL on the wire, at most 56 bytes), validated as for on-air message text; the radio arms the send on the selected M17 channel generation, as compose does. OK on cmd 4 is admission only (read `m17.packet.tx_seq` on the view); REFUSED when the channel cannot send or the queue is full. The engine takes settings when it is not transmitting. Read the `m17` view. BAD_ARG out of range or a short field, UNAVAILABLE without `CONFIG_M17` or, for cmd 4, without `CONFIG_M17_PACKET`. `rfoundry_debug.py radio m17 [can=N] [squelch=0\|1] [dst=CALL] [call=CALL]` changes only the fields given; `radio m17 bert rx\|tx\|stop`; `radio m17 message DST TEXT`. Cmd 5 does not key. REFUSED if M17 is stopped or the audio task does not finish within two seconds, UNAVAILABLE if the session lacks codec memory, BAD_ARG without `CONFIG_M17_VOICE`. After OK, read the `m17_cal` view for the measurements. `rfoundry_debug.py m17 bench` runs cmd 5 and prints the bench keys |
| 47 | c10 i16, or none | **Test hook**: the over-temperature monitor's reading in 0.1 C in place of the die sensor's ([radio-features.md](radio-features.md) 5.8), RAM only: a reset clears it; no argument gives the sensor back. It acts as a real reading would, so 800 or more for 3 s halts the radio until a reset. Another length answers BAD_ARG, a build without `CONFIG_THERMAL` UNAVAILABLE. `rfoundry_debug.py radio thermal-test C10` / `clear` |

Op 23 (`DL_OP_TONE_BURST`) now gives the error beep when refused on a DMR channel, in hotspot mode or without
`tx_tone`, instead of silently doing nothing.
A burst requested during the roger beep tail after PTT release now re-keys, cancels the roger beep and owns the
transmission until burst off, `max_ms` or the TX time-out (see [radio-features.md 3.3](radio-features.md#33-roger-beep-and-1750-hz-burst-config_fm_tx_tones)).

Ops 15-18 last until the channel changes (`dmr.target_manual`); in the DMR VFO ops 15 and 16 set the VFO's own target, which is kept. Unavailable ops answer UNAVAILABLE.

### 3.9 INFO_CHIP

INFO_CHIP, READ_MEM (3.10) and REBOOT (3.11) go through `board.system` (`hal/hal_system.h`). The fields, ranges and
modes below are the STM32F4 platform's (`platform/stm32f4/sysboot.c`) unless the family byte says otherwise.

| Family (offset 29) | Platform | What INFO_CHIP reports |
|---|---|---|
| 0 | STM32F4 (`platform/stm32f4/sysboot.c`) | every field below |
| 1 | HR_C7000 (`platform/hrc7000/system.c`) | the UID only. idcode, flash size and `FLASH_OPTCR` are 0, offsets 23-28 are `0xFF`. The SoC has no readable ID register (its eFuse is not mapped out), so the UID is the data flash's 128-bit unique ID, read once at boot: the SPI NOR's (0x4B, four dummy bytes) or, on a board whose data flash is SPI NAND, the NAND's ID page. Words 0-2 of it, with word 3 XORed into word 0. Until the flash has answered, INFO_CHIP answers UNAVAILABLE |
| 2 | GD32F30x (`platform/gd32f30x/system.c`) | the UID (the chip's 96-bit unique ID) and the flash size. idcode and `FLASH_OPTCR` are 0, offsets 23-28 are `0xFF`. REBOOT mode 1 is refused |
| 3 | AT32F43x (`platform/at32f43x/system.c`) | as family 2: the UID and the flash size, read where the platform's header puts the device signature (not yet checked on a radio). REBOOT mode 1 is refused |
| 4 | STM32U5 | Reserved for STM32U5 radios |

Read-only. Reply after the status (30 bytes in all; firmware before the family byte sent 29, and was STM32F4 only):

| Offset | Size | Field |
|---|---|---|
| 1 | 4 | DBGMCU IDCODE: device ID bits 11:0 (`0x413` = STM32F405/407), revision bits 31:16. May read 0 on some STM32F40x revisions when no debugger is attached |
| 5 | 2 | flash size in KB (the flash size register at `0x1FFF7A22`) |
| 7 | 12 | 96-bit unique ID (`0x1FFF7A10`), three u32, lowest word first. The lowest word is REBOOT's confirmation token |
| 19 | 4 | `FLASH_OPTCR` as read |
| 23 | 1 | RDP level: 0 (byte `0xAA`), 2 (byte `0xCC`), 1 (any other byte) |
| 24 | 1 | the RDP byte (`FLASH_OPTCR` bits 15:8) |
| 25 | 2 | write-protected sectors, bit n = sector n (from nWRP bits 27:16, where 0 means protected) |
| 27 | 1 | BOR level field (bits 3:2): 0 = level 3 (2.7 V), 1 = level 2, 2 = level 1, 3 = off |
| 28 | 1 | user bits: bit 0 WDG_SW, bit 1 nRST_STOP, bit 2 nRST_STDBY |
| 29 | 1 | chip family (table above) |

`rfoundry_debug.py chip` prints all of this (only the family and the UID for a family other than 0), and prints a note at RDP level 1 (the
stock state: the ROM bootloader route stays closed) and a loud warning at RDP level 2 or when any application sector
(3..11) is write protected.

Example (an STM32F4 radio on the bench): idcode `0x0009A413`, 1024 KB, `FLASH_OPTCR` `0x0FFF55ED`: **RDP level 1**
(byte `0x55`), no write protection, BOR off, user bits all 1.

### 3.10 READ_MEM

Request: address u32, length u16 (1 to 1000). Reply after the status: the address u32, then the bytes. The readable
windows are the platform's (`hal_system_t.mem_window`); the core checks that the whole range lies inside one of them
(`dl_mem_allowed`), otherwise the answer is refused (7). Firmware without windows for its chip answers UNAVAILABLE (4).
Only memory, and register blocks where a read changes nothing, are windows. A read elsewhere can have side effects:
clearing a status flag or an interrupt (read-to-clear registers), popping a FIFO.

A window is either memory (any address and length inside it) or registers. A register window takes only whole aligned
32-bit words (address and length multiples of 4); anything else is refused. The firmware reads it one 32-bit load per
word: a byte or unaligned access to a peripheral can fault the bus.

STM32F4 (INFO_CHIP family 0; `platform/stm32f4/mem_window.h`):

| Range | Contents |
|---|---|
| `0x08000000` up to the flash size (at most `0x080FFFFF`) | internal flash, the vendor bootloader at `0x08000000-0x0800BFFF` included |
| `0x1FFF0000-0x1FFF77FF` | system memory (ST's ROM bootloader) |
| `0x1FFF7800-0x1FFF7A0F` | OTP and its lock bytes |
| `0x1FFFC000-0x1FFFC00F` | option bytes |
| `0xE000ED00-0xE000ED3F` | the core's system control block, aligned words only: CPUID (`0x410FC241` on every STM32F405/407: Cortex-M4 r0p1), interrupt control, VTOR, the fault status and address registers (none clears on a read) |

RAM, CCM and the other peripheral addresses are always refused on the STM32F4 (CHIP_REG reaches the peripherals,
3.24). The UID and the flash size register come through INFO_CHIP instead.

GD32F30x, AT32F43x and STM32U5 (families 2, 3 and 4; `platform/cortexm/sys_windows.h`). Only what every Cortex-M4 and Cortex-M33 maps:

| Range | Kind | Contents |
|---|---|---|
| `0x08000000` up to the flash size | memory | internal flash: the bootloader, the application, the codec slot |
| `0x20000000` up to the stack top (`_estack`) | memory | SRAM: data, the task stacks, the heap, the interrupt stack |
| `0xE000E100-0xE000E4EF` | registers | NVIC: enables, pendings, actives, priorities |
| `0xE000ED00-0xE000ED8F` | registers | SCB: CPUID, control, priorities, fault status and address, feature words |

Refused there: the peripherals (`0x40000000-0x5FFFFFFF`, whose unmapped holes fault the bus on a read) and SysTick
(its control word clears the count flag on a read).

HR_C7000 (family 1; `platform/hrc7000/mem_window.h`). READ_MEM works before INFO_CHIP has a UID:

| Range | Kind | Contents |
|---|---|---|
| `0x03000000` up to the program flash size (1 MB, or the board's `HRC_XIP_FLASH_SIZE`) | memory | program flash through XIP: loader, application, codec slot |
| `0x00010000-0x00057FFF` | memory | main SRAM: data, stacks, the interrupt table, the codec and stub windows |
| `0x18000000-0x18007FFF` | memory | SRAM shared with the modem: PCM buffers, the codec's tables |
| `0x11000000-0x1100005F` | registers | system block: soft reset, clock manager, IO mux, XIP mode (not the modem registers above it) |
| `0x14020000-0x1402007F`, `0x14100000-0x1410007F`, `0x14110000-0x1411007F` | registers | GPIO A, B, C: levels, directions, interrupt enable, mask, type, status (the EOI register is write-only) |
| `0x17000000-0x17000033`, `0x1700003C-0x1700003F`, `0x17000044-0x1700004B`, `0x17000060-0x1700008F` | registers | PIC, only its documented registers: modes, polarities, masks, priorities, the request record (cleared by writing 1, not by a read); the gaps are refused |

Refused on the HR_C7000: the timers and the watchdog (their EOI registers clear on read; CHIP_REG reaches the timers,
3.24), UARTs, SPI, I2C, the modem
registers and the modem buffer RAM at `0x16000000` (FIFOs, read-to-clear status), and the LCD and USB controllers.

`rfoundry_debug.py peek ADDR[:LEN]` prints LEN bytes (default 4) at ADDR as little-endian words, four to a line, when
both are word aligned, else as bytes. For example `peek 0x14100040` is GPIO B's INTSTATUS and `peek 0x17000000:0x34`
the PIC's first set of registers.

RDP and reads: read protection level 1 does **not** stop the application from reading flash. Level 1 blocks flash
access only while a debugger (SWD/JTAG) is connected and when the chip boots from SRAM or system memory (the BOOT
pins). After a normal boot from user flash, user code reads every flash address, whether it runs from flash, as
this firmware does, or from SRAM, as the flash stub does ([stub-stm32f4.md](stub-stm32f4.md) 2; the stub's first
bench run confirms it). So READ_MEM works at
RDP level 1, and that is how the vendor bootloader is read.

The web flasher and rfoundry read the bootloader sectors this way to find the bootloader key by its SHA-256
so updating a radio that runs RadioFoundry needs no stock file. The bytes stay in memory; only the
key is kept.

`rfoundry_debug.py dump --addr A --len N -o FILE` reads in 1000-byte pieces. It refuses to write inside any git work
tree. The vendor bootloader is proprietary: a dump of it is never committed or published.

### 3.11 REBOOT

Request: mode u8, token u32. Reply: the status and a reason byte.

| Mode | Effect |
|---|---|
| 0 | normal reset (`NVIC_SystemReset`; on the HR_C7000 a watchdog reset, transmitter off first ([watchdog.md](watchdog.md) 3)): the vendor bootloader runs, then the application |
| 1 | ROM DFU: reset, then straight into ST's system-memory bootloader (USB DfuSe, `0483:DF11`). Only at RDP level 0 |
| 2 | loader: reset, then the BL2's loader instead of the application ([boot/README.md](../../boot/README.md)). Only on a radio whose BL2 keeps a restart word (`board.mk` `BOOT_KEPT`), in a build with the crash log (`CONFIG_CRASH_LOG`) |

The token must be the low 32 bits of the chip UID (INFO_CHIP offset 7), so a stray frame can't reboot the radio.
The checks, at the request and again just before the reset:

| Reason | Refused when |
|---|---|
| 1 | the token is not the UID's low word (both modes) |
| 2 | mode 1 on a chip other than the STM32F4 (INFO_CHIP family), or mode 1 and RDP is not level 0. At level 1 the ROM bootloader refuses flash access, and its read-unprotect command mass-erases all of flash, the vendor bootloader included, which would leave the radio unable to load firmware without SWD. Level 2 disables the ROM bootloader |
| 3 | transmitting: radio state TX, or the hotspot sending (both modes) |
| 4 | the chip info could not be read |
| 5 | (logged only) the ROM DFU flag could not be stored in the backup register |
| 6 | mode 2 in a build without a BL2 or the crash log |

On OK the reply goes out first and the firmware resets 250 ms later. If a check fails at that point (a PTT came
in), it logs `debuglink: reboot ... aborted` and stays up. Mode 1 stores a flag in an RTC backup
register that survives the reset, and the start-up code jumps into the ROM bootloader when it finds it.

`rfoundry_debug.py reboot [--rom-dfu|--loader]` reads INFO_CHIP first, refuses `--rom-dfu` itself unless RDP is level 0, sends
the token and prints the radio's reason when it refuses.

### 3.12 DMR_DATA

Requests to the DMR data service (`docs/spec/dmr-data.md`), through the same mailbox as the UI's
(`core/dmr/dmr_data_api.h`): the radio task takes them at its next tick, so OK means queued, not sent. Follow the
result in the `dmr_data` view section (`data.sms_state`, `data.signal_state`, the counters). IDs are u32 little
endian (24 bits used). BUSY: one of the kind is still queued; UNAVAILABLE: built without the data features.

| Op | Name | Arguments | Effect |
|---|---|---|---|
| 1 | SMS | destination u32, flags u8 (bit 0 group, bit 1 ACK requested, bit 2 ETSI short data, bit 3 the radio's default format, bit 4 ETSI IP text; none of them: TMS, BUSY without `CONFIG_DMR_TMS`), text (Latin-1, the rest of the payload, up to 58) | send a text message |
| 2 | CALL_ALERT | target u32 | send a call alert (3 tries) |
| 3 | RADIO_CHECK | target u32 | send a radio check (3 tries) |
| 4 | SETTINGS | ARS server u32 (0 off), flags u8 (bit 0 answer radio checks, bit 1 acknowledge call alerts, bit 2 answer LRRP, bit 3 text messages in ETSI short data by default, bit 4 radio checks in the ETSI form, bit 5 text messages in ETSI IP text by default; neither bit 3 nor 5: TMS) | the service's settings (the radio core saves them in the settings store). A new ARS server is written to the codeplug's settings area first ([codeplug-settings.md](codeplug-settings.md) 5); BUSY when that write fails while the area has the key; BAD_ARG for a new ID above 16776415 (the key would read as absent; an unchanged one passes) |
| 5 | INBOX | index u8 (0 newest) | reply: source u32, destination u32, group u8, flags u8 (bit 0 unread, bit 1 received as ETSI short data, bit 2 received as ETSI IP text, bit 3 received as Tier III short data), the text; UNAVAILABLE when there is no such message |
| 6 | MARK_READ | index u8 | mark an inbox message read |
| 7 | EMERGENCY | u8: 0 cancel, 1 start (the emergency key), 2 dismiss the alert | [dmr-emergency.md](dmr-emergency.md); start answers BUSY while an emergency runs; UNAVAILABLE without `CONFIG_DMR_EMERGENCY` |
| 8 | EMERGENCY_SETTINGS | mode u8 (0 alarm, 1 alarm then call, 2 call), target u32 (0 the channel's), flags u8 (bit 0 the target is a radio, bit 1 ETSI FID, bit 2 no alert tone), alarm tries u8 (1-10), hot mic s u8 (0-60) | the emergency settings (saved by the radio core); out of range values are clamped |
| 9 | IP_SETTINGS | compression u8 (0 off, 1 auto, 2 all), confirmed u8 (0 off, 1 rules, 2 all), tries u8 (0 the default 4, 1-8), rule u32 x 2 (0 unused, a radio ID, or 0x80000000 \| a UDP port), optional gateway ID u32 (bits 0-23; 0 none; left as it is when absent) | IP packets over DMR ([dmr-data.md](dmr-data.md) 8, 11, 12; saved by the radio core); a new gateway ID goes to the codeplug's settings area as SETTINGS' ARS server; BAD_ARG out of range, a new gateway ID above 16776415 included |
| 10 | IP_SEND | destination u32, flags u8 (bit 0 group, bit 1 an IP destination follows), source port u16, destination port u16, with flags bit 1 the IPv4 destination u32, payload (up to 54, 50 with the address) | a UDP datagram into the IP gateway's air path as if from the host (`ipGatewayIPToAir`), from our ID's address, TTL 64 (a group 1), to the destination ID's address or the one given ([usb-network.md](usb-network.md) 3.1); BUSY when the TX queue has no room for it; UNAVAILABLE without `CONFIG_DMR_IP_GATEWAY` |
| 11 | TX_SPACING | guard ms u16, chain u8 (0 off, 1 on) | the data service's spacing of our transmissions ([dmr-data.md](dmr-data.md) 12.6), RAM only, for comparing on the SDR bench; read back as `data.tx_guard_ms data.tx_chain` (section 24). `rfoundry_debug.py data tx-spacing MS [chain\|no-chain]` |
| 12 | IP_CONFIRMED_RATE | u8: 0 rate 3/4 (the default), 1 rate 1/2, 2 rate 1 | the block rate of confirmed IP packets ([dmr-data.md](dmr-data.md) 12.9), RAM only, to tell a rate's coding from the rest of a packet on the SDR bench; read back as `data.ip_cnf_rate` (section 24); BAD_ARG above 2 |

RESET_COUNTERS also zeroes the data service's counters. `rfoundry_debug.py data sms|alert|check|settings|inbox|read|emergency|em-settings|ip-settings|ip-send`.

### 3.13 STORAGE

The settings ring / journal region (`settings-store.md` 5): its state, a read-only SPI flash window for dumping it,
and the claim of a foreign region or of a foreign ID database range.

| Op | Request | Reply after the status |
|---|---|---|
| 0 INFO | none | region u8 (0 none, 1 ours, 2 foreign), claim pending u8, then address u32 + size u32 for the settings ring, the journal, the calibration copy, then flags u8: bit 0 the ID database range holds foreign data (`storage.range_foreign`). Older builds end before the flags: read a missing byte as 0 |
| 1 READ | address u32, length u16 (1-1000) | address u32, the bytes. Only inside the three ranges of INFO, else `DL_ST_REFUSED`. Taken under the storage lock |
| 2 CLAIM | token u32: the chip UID's low word (INFO_CHIP offset 7) | reason u8. `DL_ST_REFUSED` with reason 1 (bad token) or 4 (no chip info); `DL_ST_UNAVAILABLE` when neither the region nor an ID database range is foreign (`storage.range_foreign`). On OK the housekeeping task erases the region (10 sector erases, up to about 4 s, during which it does not watch the power knob; poll `storage.region`), or, with the region ours, the range's foreign blocks (one block erase each; `storage.claim_pending` stays 1 until the claim ends, then `storage.range_foreign`, or INFO's flags bit 0, gives the outcome) |

Every op answers `DL_ST_UNAVAILABLE` on a radio with no flash map: a memory chip smaller than the board's map needs
(the driver drops a map its chip is too small for), where nothing is stored. The web tools read that INFO answer as region "nomap", apart from region 0 in an OK answer (a map whose flash didn't start). A build without the
command answers `DL_ST_UNKNOWN_CMD`.

`rfoundry_debug.py storage info | dump | claim` drives it; `claim` dumps the region first, outside any git tree (an
ID database range can't be read through the window, so a range claim has no dump).

### 3.14 AUDIO_PROBE

A bench tool for the audio path, only in firmware built with `CONFIG_BENCH_DIAG=y` and DMR (off by default, never for a
release). It reads and writes registers of the chip that owns the audio path (`board.audio_tap->modem_reg`; on a board with an HR_C6000 the HR_C6000, pages and registers as in
`modem-hrc6000.md`), runs the board's PCM stream with its own block callback, which sends a test tone, and measures
both I2S channels (`core/debuglink/debuglink_audio_probe.c`, `hal/hal_audio_tap.h`). Only boards with an HR_C6000 whose audio path is open provide
`board.audio_tap` today (one board at the moment); on other boards the ops that need it answer UNAVAILABLE. The page, register and RAM
semantics in the table are the HR_C6000's.

| Op | Request | Reply after the status |
|---|---|---|
| 0 STATUS | none | flags u8 (bit 0 the probe owns the stream, bit 1 the stream runs, bit 2 the board has no PCM tap: register and RAM access only, START answers unavailable, bit 3 DMR voice owns the stream, bit 4 P25 voice owns it, bit 5 M17 voice owns it), blocks u32, then for the left and the right channel: peak u16, RMS u16, peak since start u16 (of the last 20 ms block, full scale 32767) |
| 1 REG_READ | page u8, register u8 | value u8 |
| 2 REG_WRITE | page u8, register u8, value u8 | the value read back u8 (logged) |
| 3 START | tone Hz u16 (0-3800), amplitude u16 (0 = silence), flags u8 (bit 0: route the PCM to the speaker) | none. `DL_ST_BUSY` while DMR, P25 or M17 voice owns the stream; `DL_ST_UNAVAILABLE` when the stream can't start (no I2S clock) |
| 4 STOP | none | none |
| 5 SAMPLES | none | blocks u32, the last block's 160 left then 160 right samples, i16 little endian |
| 6 RAM_READ | page u8, address u16 (11 bit), length u16 (1 to reply_max - 1) | the bytes (`board.audio_tap->modem_ram`; HR_C6000 page 2 reads the RX RAM) |
| 7 RAM_WRITE | page u8, address u16, 1 to 60 bytes | none (page 2 writes the TX RAM) |
| 9 MUSIC | time ms u16 (1-2000), tone Hz u16 (0-3800), amplitude u16, flags u8 (bit 0 little endian samples) | FIFO writes u16, polls u16, elapsed ms u32. Feeds the HR_C6000's prompt tone FIFO (`modem-hrc6000.md` 8.1): 32 samples to page 3 address 0 whenever 0x88 bit 0 reads 0 (`board.audio_tap->modem_burst`); the caller opens the path (0x06 bit 1). Blocks the debug link for the time |
| 8 WATCH | time ms u16 (1-2000), flag page u8, flag register u8, clear register u8, mask u8, RAM page u8, RAM address u16 (0xFFFF = none) | elapsed ms u32, polls u16, for flag bits 0-7: count u16 and first ms u16, RAM word changes u16 |
| 10 MOD | time ms u16 (1-2000), page u8, register u8, tone Hz u16 (0-8000), amplitude u8 (register steps), optional flags u8 (bit 0: second order noise shaping) | writes u32, elapsed ms u32, the register's value u8. Writes the register = its signed value + amplitude x sine back to back (about 37,000 writes a second, measured on an STM32F4 radio), the phase from the microsecond clock, then restores it. On the HR_C6000's 0x04 (two-point MOD1 offset) this is MCU audio on air ([modem-hrc6000.md](modem-hrc6000.md)). Blocks the debug link and lower priority tasks for the time |
| 11 RAMFEED | hold ms u16, gap ms u16, tone Hz u16, amplitude u16, n u8 (0-16), n x (page u8, register u8, xor mask u8); n x (hold + gap) + gap at most 9000 ms | half switches u16, writes u16, longest write lag ms u16, flips done u8. Keeps a big endian tone in the HR_C6000 TX RAM FM halves (written through page 2, watched through page 6) by rewriting each half as soon as the codec moves to the other, while applying each flip for hold ms with gap ms between. Blocks the debug link for the time |
| 12 PIN_TONE | hz u16 (0 = off) | none. A 50 % square wave on the board's spare output (the beep PWM pin), to find out whether that net reaches the transmit audio; off returns the pin to its low output. Status 4 when the board has none |
| 13 PIN_SCAN | ms u16 (at most 2000) | n u8, n x changed-pin mask u16 (GPIOA, GPIOB, ...). Samples every GPIO input register back to back for ms; output pins read their own level, so two scans (a clock off, then on) are diffed. Blocks the debug link for the time |
| 14 PIN_PWM | top u16 (at least 15), tone Hz u16 (0 = off), amplitude per mille u16 | carrier Hz u32 (0: not running). PWM audio on the spare output: a carrier of top + 1 counts of 72 MHz (the beep PWM timer channel), its duty a sine around 50 % rewritten each carrier period by DMA (DMA2 stream 2) from a table of whole tone periods |

WATCH polls the flag register about once a millisecond, counts each flag in the mask that it finds set and clears it
by writing it to the clear register, and counts the changes of the two-byte RAM word at the address. It blocks the
debug link for the whole time. On an HR_C6000 board in FM mode no handler serves the HR_C6000's interrupt lines, so it sees
every flag (`modem-hrc6000.md` 8.1).

The probe borrows the stream: a beep or a DMR or P25 channel in the meantime may take it back (STATUS bit 0 then reads 0).
Register and RAM writes change the chip under its driver; the radio's next mode change rewrites what it owns.
`rfoundry_debug.py aprobe status | reg | wreg | start | stop | samples | ram | wram | watch | music | mod` drives it;
`tests/hil/test_audio_probe.py` runs the experiments.

### 3.15 SPLIT

The split duplex repeater (`split-duplex.md`), built only with `CONFIG_HOTSPOT_SPLIT` (without it the command answers
`DL_ST_UNKNOWN_CMD` as before; VERSION's feature list then lacks `HOTSPOT_SPLIT`). The number 0x15 leaves 0x10-0x14
to commands added meanwhile.

| Op | Request | Reply after the status |
|---|---|---|
| 1 VARIANT | variant u8 (0-3, 255 raw), n u8 (0-4), n x (page 4 register u8, value u8) | none. The BS framing experiment (`split-duplex.md` 10.1): what the TX half's next key-up writes and the unkey restores. `DL_ST_BAD_ARG` for n > 4 or a length that does not match n |
| 2 VIEW | none | the split view as key=value text |

View keys: `split.built`, `split.role` (normal, tx, rx), `split.offered` (INFO byte 1), `split.flags` (INFO byte 9),
`split.variant`, `split.cach_method` (none, ours, chip, unknown), `split.keyed_s`, `split.lease_expiries`,
`split.time_requests`; TX half: `split.buf1` / `split.buf2` (bursts buffered per slot), `split.underruns1` /
`split.underruns2`, `split.at_host` (the host's AT mask now), `split.at_on_air`, `split.cach` (CACH bursts sent),
`split.idle`, `split.silence`, `split.closed`, `split.slc_taken`, `split.slc_bad`; RX half: `split.epoch_us`,
`split.period_ns`, `split.epoch_age_s` (65535 never), `split.offset_us` (the last phase residual), `split.track_us`
(the anchor's correction), `split.busy`, `split.labeled1` / `split.labeled2`, `split.unlabeled`; ALIGN and the
scheduled stream (`split-duplex.md` 3.8, 3.9): `split.stream`, `split.align` (STATUS 46), `split.phase_us` (STATUS
42-45), `split.snap_adj_us` (the learned restart delay), `split.cbase` (ALIGN counter minus the driver's),
`split.sched_sent`, `split.sched_late`, `split.sched_refused`, `split.sched_replaced`, `split.sched_cooldown`,
`split.slew_steps` / `split.slew_us` (slot trims asked of the driver and their sum, µs), `split.meta_sent` (RX_META
events, 3.10). No GET_VIEW section
is added, so section numbers stay the same in every build. `rfoundry_debug.py split view | variant N [REG=VAL ...]`.

### 3.16 APRS

Bench control of APRS ([aprs.md](aprs.md) 13). Built without CONFIG_APRS every operation answers `DL_ST_UNAVAILABLE`.
The state is in the `aprs` and `aprs_set` view sections.

| Op | Request | Effect |
|---|---|---|
| 1 SEND_NOW | none | a position beacon on the configured way out; `DL_ST_REFUSED` when it can't go (no callsign, no position, RF blocked and not via DMR) |
| 2 STATUS | text | a status packet (`>text`); `DL_ST_REFUSED` as above |
| 3 MESSAGE | `CALL text` (addressee, one space, the text) | an APRS message with acks and retries; `DL_ST_BUSY` while one is still waiting |
| 4 TEST_CALL | callsign, 0-9 characters | a RAM-only callsign override for bench tests; empty = back to the radio name. Not saved |
| 5 SET | field u8, value u32 (signed as two's complement) | one APRS setting, saved like a UI change. Fields: 0 tx, 1 region (0 NA, 1 EU, 2 AU, 3 NZ, 4 JP, 5 CN, 6 custom), 2 freq_hz (custom), 3 ssid (0-15), 4 lat, 5 lon (fixed position, 1e-7 degree), 6 pos_src (0 auto, 1 GPS, 2 host, 3 fixed), 7 interval_s, 8 smart, 9 via (0 RF, 1 DMR, 2 both), 10 dmr_dst (0 = the default; kept in the codeplug too, busy when that can't be written, `codeplug-settings.md` 5.2), 11 level (0-100), 12 path (0 none, 1 WIDE1-1, 2 WIDE1-1,WIDE2-1, 3 WIDE2-1, 4 WIDE2-2), 13 kiss, 14 dmr_udt, 15 after_ptt, 16 distance_m, 17 rx, 18 igate, 19 igate_tx, 20 digi, 21 txdelay (5-100, 10 ms units), 22 dmr_gps (our position in DMR voice calls), 23 to_is (our own packets to APRS-IS: the host helper or the radio's own client, `tcp-services.md` 7), 24 power (0 = the radio's current level, n = the board's level n - 1, up to its level count; `aprs.md` 9), 25 ambiguity (0-4), 26 mute (the speaker silent on the APRS frequency, `aprs.md` 5.3), 27 ysf_gps (our position in YSF DN calls). Out of range: bad argument. Fields 4, 5, 6, 22, 25 and 27 are the position service's and work in a build without APRS ([position.md](position.md) 7) |
| 6 NMEA | an NMEA sentence | taken as a host position (`$GPRMC` / `$GPGGA` with a valid checksum). Answered by the position service; unavailable in a build without its host half |

`rfoundry_debug.py aprs send | status TEXT | msg CALL TEXT | call [CALL] | set FIELD VALUE | nmea SENTENCE`.

### 3.17 SNMP

The SNMP agent's settings ([snmp.md](snmp.md) 6, 7). Built without CONFIG_SNMP every operation answers
`DL_ST_UNAVAILABLE`. The state is in the `snmp` view section.

| Op | Request | Effect |
|---|---|---|
| 0 SET | field u8, value u32 | saved like a UI change. Fields: 0 flags (`SNMP_CFG_*`: 0x01 agent off, 0x02 no answers over RF, 0x04 SET over RF, 0x08 no notifications to the host, 0x10 authenticationFailure, 0x20 call notifications over RF), 1 rf_manager (DMR ID, 0 = none), 2 rf_gap_s (0 = 60, else 10-3600), 3 trap_port (the host's notification port, 0 = 162; RAM only). Out of range: bad argument |
| 1 COMMUNITY | which u8 (0 read, 1 write), the text (0-32 bytes) | sets the community (stored as its hash); empty: read back to "public", write none (SET refused) |
| 2 TEST_TRAP | none | queues a coldStart notification (the HIL test's check of the path) |

`rfoundry_debug.py snmp status | set FIELD VALUE | read [TEXT] | write [TEXT] | trap` (flags as a number or names:
`off,rf_off,rf_write,usb_traps_off,auth_traps,rf_call_traps`).

### 3.18 STUB

Load the host's flash-access RAM monitor into a free RAM span and hand the SoC to it at run time, no power cycle
(`CONFIG_STUB_ENTRY`, its own feature: [stub-entry.md](stub-entry.md); a build without the debug link answers this command with its own listener, byte for byte the same). Two platforms have it: the HR_C7000 (the "C7 stub", [stub-entry.md](stub-entry.md)) and the
STM32F4 ([stub-stm32f4.md](stub-stm32f4.md)). Built without the switch, or on a
board whose platform has no `hal_system_t.enter_stub`, every operation answers `DL_ST_UNAVAILABLE`. All u32 are little
endian. The guard is a 32-bit magic key `'C7SB'` (`0x42533743`) on BEGIN and ENTER, plus the exact length and a CRC-32
of the whole image checked before the jump.

| Op | Request | Reply / effect |
|---|---|---|
| 0 INFO | none | magic u32, load_addr u32, region_size u32, max_chunk u16, armed u8, received u32: the span and transfer state. `load_addr` / `region_size` are the board's `HRC_STUB_BASE` / `HRC_STUB_SIZE` (a board's span depends on `CONFIG_DMR`: the build with DMR reports a smaller one) |
| 1 BEGIN | magic u32, total_len u32, crc32 u32, entry u32 | received u32 (0): zero the span and arm a transfer. Bad magic: refused; total 0 / over the span or entry outside it: bad argument |
| 2 DATA | offset u32, bytes (<= max_chunk) | received u32: write a chunk (the frame's CRC-16 guards it). Not armed, or past total_len: bad argument |
| 3 ENTER | magic u32 | ok then (after the reply) quiesce and jump; the monitor answers next. Bad magic: refused; incomplete or the CRC-32 mismatches: bad argument; the radio transmitting: busy (the image stays loaded, ENTER again later); the platform's image check says no: refused with reason byte 1 (`STUB_REFUSE_WATCHDOG`: the STM32's IWDG runs and the image header doesn't say the stub feeds it: no header, a version before 3 or no feed flag, [stub-stm32f4.md](stub-stm32f4.md) 3.1, [watchdog.md](watchdog.md) 3.1) |

The CRC-32 is the standard (zlib) CRC-32. Per-chunk integrity is the debug link frame's own CRC-16, so DATA carries no
second checksum; the span is zeroed at BEGIN, so a dropped chunk leaves zeros that fail the ENTER CRC-32. After an ok
ENTER the firmware sends the reply, draws a static banner on the display ("Do Not Power Off" / "Exit with the PC",
flushed synchronously so the panel does not sit on a stale or hung frame while the monitor runs) with the backlight at
full, then quiesces and jumps
and stops answering; the host then speaks the monitor's own protocol (`02 op len chk 03`, the stub's `PROTOCOL.md`) on
the same UART at the same baud. The host leaves the monitor with its reset op. The monitor holds the power latch, and an
install may have erased the application, so the banner says not to power off: a host that lost the link reconnects to
the monitor and finishes the install (stub-stm32f4.md 7).

Where the image runs: INFO's load_addr is the address the image is linked for, and the host builds BEGIN's entry from
it. On the HR_C7000 that is the span itself. On the STM32F4 the span is a staging buffer in RadioFoundry's own RAM and
load_addr is the SRAM base (0x20000000, `hal_system_t.stub_run_addr`): `enter_stub` stops the DMA controllers,
copies the buffer there and jumps with a handoff flag in r0 ([stub-stm32f4.md](stub-stm32f4.md) 3). The STM32F4
stub then answers on the USB serial port, with the same framing as the C7 stub. ENTER is answered busy (3) while the
radio transmits.

The monitor never touches the RF chips, so the transmitter stays as RadioFoundry left it for the whole session. ENTER is
refused while the radio core is transmitting, the entry is dropped if PTT went down in the 100 ms between the reply and
the jump, and the firmware calls `board.radio->tx_off()` just before the jump in every case.

On the HR_C7000 the host sends the universal monitor: its entry is position independent, copies the image from
`load_addr` to its run address (0x30000) and runs there, with `.bss` and stack after it (`stub/README.md`, RAM
placement). The firmware does not check where the image will run (it only checks the length, the CRC-32 and that
`entry` lies inside the span); the host does: `stubtool.py` reads INFO first and refuses a span whose copy would overlap
the run address or leave SRAM. The older position-dependent monitors (`--legacy-stub`, `--rfoundry-stub FILE`) must be linked
for exactly `load_addr`; the host refuses one whose linked data and stack lie outside the span or that does not end its
text and data at `load_addr` plus its length. On the STM32F4 the host checks instead that the image starts with the
STM32F4 stub's entry code and that `load_addr` is the SRAM base. INFO is the whole discovery protocol, so firmware built
before a board moved its span keeps working with the same tool.

### 3.19 CRASH

The crash log (`CONFIG_CRASH_LOG`, [crash-log.md](crash-log.md)): forget the kept record, or crash on purpose so a HIL
test can check the capture. Built without the switch, every operation answers `DL_ST_UNAVAILABLE`.

| Op | Name | Arguments | Effect |
|---|---|---|---|
| 0 | CLEAR | none | the record kept from before this start is forgotten (the store too) |
| 1 | TEST | kind u8, token u32 | after the reply, about 100 ms later: kind 1 runs a trap instruction (a CPU exception: CM4 UsageFault escalated to HardFault, CK803 breakpoint vector 7), kind 2 fails an assertion, kind 3 spins in the host link's task with interrupts on until the hang check fires ([crash-log.md](crash-log.md) 1.1, about three quarters of the watchdog's timeout), kind 4 makes that task wait for good until the stall check fires (1.1.1, 60 s, the link silent until then), kind 5 writes into the host link task's stack guard ([stack-check.md](../dev/stack-check.md#stack-guard): a fault where the platform has a guard, an assertion where it has none); an older build without the watchdog answers status 4 to kinds 3 and 4. The radio keeps the record and restarts |

The token is `'CRSH'` (`0x48535243`, little endian in the payload); another value, or a transmitting radio, is answered
refused (7). The test is dropped if PTT went down between the reply and the crash. The record shows in view section 21
after the restart. `rfoundry_debug.py crash [show|clear|test trap|test assert|test hang|test stall|test stack]`.

### 3.20 CODEPLUG

The fast codeplug protocol: the open-firmware codeplug image read and written in 4 KB blocks, with CRC-32 sums so only
changed blocks move, blank blocks reported and not sent, LZ4 streams both ways, and a staged commit where the board
has a staging area ([cps-fast.md](cps-fast.md)). `CONFIG_CPS_FAST` builds only, else status 4.

| Op | Request | Reply after the status |
|---|---|---|
| 0 INFO | none | version, flags, limits and the image layout (27 bytes, [cps-fast.md](cps-fast.md) 3.1) |
| 1 SUMS | addr u32, count u8 (1-16) | addr u32, count u8, blank mask u16, CRC-32 u32 per block |
| 2 READ | addr u32, offset u16 | addr u32, format u8, length u16, CRC-32 u32, offset u16, up to 1000 stream bytes |
| 3 BEGIN | mode u8 (0 direct, 1 staged) | stage_max u16 |
| 4 BLOCK | addr u32, format u8, length u16, CRC-32 u32 | none |
| 5 DATA | offset u16, 1-61 stream bytes | received u16 |
| 6 END | none | none |
| 7 COMMIT | none | none |
| 8 STATUS | none | state u8, mode u8, blocks u16, copied u16, reason u8 |
| 9 ABORT | none | none |

A refusal (`DL_ST_REFUSED`) carries a reason byte: 1 outside the image or a protected area, 2 the flash can't be
written, 3 no staging area, 4 staging full, 5 staging busy, 6 out of order, 7 CRC, 8 bad stream, 9 flash failure.
`tools/cps_fast.py info | read | write | verify` drives it.

### 3.21 WATCHDOG

The hardware watchdog's bench tests ([watchdog.md](watchdog.md) 6). Every test ends in a watchdog
reset. A build from before the watchdog was always on, built without it, answers `DL_ST_UNAVAILABLE` to every operation.

| Op | Name | Arguments | Effect |
|---|---|---|---|
| 0 | CLEAR_GAP | none | restart the longest idle gap measurement (`watchdog.max_gap_ms`) |
| 1 | TEST | kind u8, token u32 | after the reply, about 100 ms later, the feeds stop for good: kind 1 STARVE (the idle task stops feeding; everything else runs, the link answers until the reset), 2 SPIN (the host link's task spins with interrupts on), 3 IRQ_OFF (it spins with the kernel's interrupts masked) |
| 2 | LOAD | three u32 (platform defined), token u32 | after the reply: the watchdog re-armed with a raw load, then STARVE. HR_C7000: OT_LOAD_H, OT_LOAD_L, RST_LOAD (`0xFFFFFFFF` leaves it). Elsewhere status 4 |

The token is `'WDOG'` (`0x474F4457`, little endian in the payload); another value, or a transmitting radio, is
answered refused (7). A test is dropped if PTT went down between the reply and its start. During STARVE and LOAD the
view's `watchdog.starved_ms` counts from the last feed; its last value before the link goes quiet bounds the timeout.
`rfoundry_debug.py watchdog [show|clear-gap|test starve|spin|irq-off|load H L [RST]]`.

### 3.22 RX2

The second receiver's SoC, on a radio with two (`board.rx2`; [rx2-link.md](rx2-link.md)). Always built. On
a radio with one SoC, INFO answers no flags and the rest `DL_ST_UNAVAILABLE`.

| Op | Name | Arguments | Reply / effect |
|---|---|---|---|
| 0 | INFO | none | flags u8: bit 0 a second receiver, 1 it answers, 2 the update bridge is there, 3 so is RESTART, 4 so is FORWARD |
| 1 | BRIDGE | token u32 | about 100 ms after the reply: the second SoC is sent to its BL2, and the cable is bridged to it ([rx2-link.md](rx2-link.md) 4). Never returns; the radio restarts when the host has been quiet for a while |
| 2 | RESTART | token u32 | the second SoC restarts |
| 3 | FORWARD | command u8, its payload (at most 62 bytes: the request's 64 less the op and the command) | status OK (0), then the second SoC's reply payload, its own status first ([rx2-link.md](rx2-link.md) 2.3). `DL_ST_UNAVAILABLE` (4) when it is down or did not answer within 1 s. No token: the second SoC never transmits |

The token is `'BRDG'` (`0x47445242`, little endian in the payload); another value, or a transmitting radio, is
answered refused (7). The bridge is dropped if PTT went down between the reply and its start.
`rfoundry_debug.py rx2 [info|restart]`; `stubtool.py --via-bridge` uses BRIDGE for a board that is part of a radio (a debug route; the update route is the
stub's pass-through, [rx2-link.md](rx2-link.md) 4.2).
`rfoundry_debug.py --rx2 <command>` sends any command through FORWARD (`--rx2 version`, `--rx2 log`, `--rx2 view`,
`--rx2 dump ...`).

### 3.23 IDDB

The DMR ID database as the radio reads it ([open-firmware-cps.md](open-firmware-cps.md) 7.5,
[iddb-compact.md](iddb-compact.md)), and the text the radio shows for an ID that isn't a contact. Read only; the same
lookup as a received call's name, without the cut to the screen's name length. `CONFIG_DMR` builds, else
`DL_ST_UNAVAILABLE`.

| Request | Reply after the status |
|---|---|
| DMR ID u32 (0: the database only) | format u8 (the header's letter: `N`, `n`, `C`; 0 for no database or one the build doesn't read), records u32, found u8, the text (up to 48 characters, no terminator) |

`rfoundry_debug.py iddb [ID ...]`, `tools/cps_fast.py`'s `FastLink.iddb()`. `tests/hil/test_iddb.py` compares the
radio's answers with records read from the database by `tools/iddb_read.py`.

### 3.24 CHIP_REG

One register, read, or written and then read back, for bench work: comparing a register with another firmware's value,
trying one on the air, or poking a peripheral without a new build. No driver knows about a write: its next set-up of
that register overwrites it.

| Request | Reply after the status |
|---|---|
| chip u8, page u8, register u8 | the value u32 |
| chip u8, page u8, register u8, value u32 | the value read back u32 (a write-only register: the value written) |
| chip u8, page u8, register u8, length u8 (1-32) | the register's first bytes as the chip answers them, at most length (a field longer than 32 bits) |
| chip u8, page u8, register u8, `0x80` + n u8 (n 1-60, not 3), n bytes | the chip's answer, if it gives more than an acknowledgment (up to 32 bytes; none for most writes): the bytes written (a field longer than 32 bits, or a request such as a memory read) |
| `0xFF`, address u32 | the value u32 |
| `0xFF`, address u32, value u32 | the value read back u32 |
| `0xFE`, operation u8 + arguments | peek, poke and pins: values, the value read back, or a pin's state (below) |

Chips below `0xFF` are the radio's RF chips, through the board's `board.chip_reg`. The chip and page numbers are the
board's, listed on its hardware page. A chip, page, register or value the board doesn't offer answers bad argument (2);
a board without the hook answers unavailable (4). The read with a length goes through the board's
`board.chip_reg_bytes`, for fields longer than 32 bits; a board without that hook answers it unavailable (4), and
firmware from before it answers bad argument (2). The write of bytes goes through the same hook: the length byte's top
bit set, then that many bytes. A 3-byte write would make the request seven bytes long, the value write's length, so
the request is read as the value write: a field that short takes the value form. A board that refuses the bytes, or
firmware from before the form, answers bad argument (2). An SCT DMR baseband answers its identity queries this
way (the product, hardware and software versions as text, the customer ID and serial in BCD); the board's hardware
page gives its chip number and the field IDs.

Chip `0xFF` is the SoC: a 32-bit register at a 32-bit address, through the platform's `hal_system_t.reg`. Only aligned
words inside the platform's register windows; any other address is refused (7), as READ_MEM refuses one. A write is
refused (7) while the radio transmits, a call or the hotspot, as REBOOT is. The read has the register's side effects
(reading a timer's EOI acknowledges it), so the windows can include blocks READ_MEM leaves out. A platform without the
hook answers unavailable (4).

| Platform | Register windows |
|---|---|
| HR_C7000 (`platform/hrc7000/mem_window.h`) | READ_MEM's register windows (3.10: system block, GPIO A-C, PIC), plus the timers `0x14000000-0x14000077` |
| GD32F30x, AT32F43x (`platform/cortexm/sys_windows.h`) | READ_MEM's register windows (3.10: NVIC, SCB) |
| STM32F4 (`platform/stm32f4/mem_window.h`) | the peripheral buses `0x40000000-0x5FFFFFFF`, the FSMC control registers `0xA0000000-0xA0000FFF` and the Cortex-M4 private peripheral bus `0xE0000000-0xE00FFFFF` (SCB, NVIC, SysTick, DWT, DBGMCU). The access runs with bus faults ignored: a reserved address that faults is refused (7) |

Writes are logged. `rfoundry_debug.py reg CHIP REG [VALUE] [--page N] [--len N | --write HEX]`, or `reg soc ADDR [VALUE]` for
the SoC.

#### Chip 0xFE: peek, poke and pins

Peek and poke for the bench (`CONFIG_DEBUG_MEM`, on with the debug link, and on a second SoC with its own server,
[rx2-link.md](rx2-link.md) 2.3): any address at 1, 2 or 4 bytes, and the SoC's GPIO pins. For what no view key shows
yet: a peripheral's registers after a fault, a chip's settings, which pin does what. The handler is portable
(`core/debuglink/dl_mem.c`); the platform gives the pin hook (`hal_system_t.pin`). u32 values are little endian; the
address is a multiple of the width. The request is `0xFE`, the operation u8 and its arguments.

| Op | Name | Arguments | Reply after the status |
|---|---|---|---|
| 0 | READ | width u8, address u32, count u8 (1 to 64) | count values, width bytes each. Outside READ_MEM's windows (3.10) armed only: such a read can fault or clear a flag |
| 1 | WRITE | width u8, address u32, value u32 | the value read back u32. Armed only |
| 2 | SET | the same | the value's bits set (read, or, write); the value read back. Armed only |
| 3 | CLEAR | the same | the value's bits cleared; the value read back. Armed only |
| 4 | ARM | key u32 | none: writes and pin changes allowed for 60 s. A wrong key disarms and is refused |
| 5 | DISARM | none | none |
| 6 | PIN | pin u8, action u8: 0 read, 1 input, 2 drive low, 3 drive high | state u8 after it: bit 0 an output, bit 1 the level at the pin, bit 2 the level it drives. Actions other than read armed only. No hook: status 4 |

The key is `'POKE'` (`0x454B4F50`). Unarmed writes and pin changes are refused (7) before any access, and so are
writes, bit sets and clears and pin changes while the radio transmits, as for chip `0xFF`. Writes and pin changes are
logged. A build without `CONFIG_DEBUG_MEM` answers unavailable (4). A pin is the platform's index; on the HR_C7000
PTA0 to PTC31 are 0 to 95, and the action leaves the pad's function alone.

- `rfoundry_debug.py [--dangerous] mem read ADDR [N] [-w 1|2|4]` (`--dangerous` for an address outside READ_MEM's windows)
- `rfoundry_debug.py --dangerous mem write|set|clear ADDR VALUE [-w 1|2|4]`
- `rfoundry_debug.py pin PIN [in|low|high]` (PIN a number or `PTB9`); a change needs `--dangerous`

The tool sends the key only with `--dangerous`. With `--rx2` every request goes to the second SoC.

### 3.25 HWOPT

The board's hardware options (`hal/hal_hwopt.h`): facts a person states because software can't always read them,
such as a board revision. The board stores them outside the settings record. Settings > Advanced > Hardware shows
the same list less the hidden ones; a radio without options has no such row and answers an empty list here.

| Op | Name | Arguments | Reply after the status |
|---|---|---|---|
| 0 | LIST | none | key=value text: `hwopt.count`, then per option i `hwopt.<i>.value` (the stored choice, -1 none), `hwopt.<i>.restart` (1: applies from the next start-up), `hwopt.<i>.name`, `hwopt.<i>.choices` (labels separated by `\|`), `hwopt.<i>.state`: `ok`; `ask` (the radio needs it from a person and won't transmit until then); `restart` (the stored choice applies from the next start-up, and the radio won't transmit until then); `hidden` (the board detected it: nothing to set, not on the menu). A firmware without the state key: `ask` while nothing is stored, else `ok` |
| 1 | SET | option u8, choice u8 | none. Refused (7) while transmitting or when the board doesn't store it (a choice that contradicts what it detected); bad argument (2) for an unknown option or choice |

`rfoundry_debug.py hwopt` lists them; `rfoundry_debug.py hwopt "Board revision" V4A/V5` sets one.

### 3.26 T3

A DMR Tier III trunked system ([dmr-trunking.md](dmr-trunking.md)), staged in RAM until the codeplug has keys for it.
Stage it with RESET, SYSTEM, CTRL (and CHAN, TG, SITE, PLAN), then START: the radio hunts for the control channel on
the channel it is on. STOP, or another channel, leaves the system. Built with `CONFIG_DMR_TRUNK`; otherwise every op
answers unavailable (4). Each op answers OK or bad argument (2), with no reply bytes. Little endian.

| Op | Name | Arguments |
|---|---|---|
| 1 | RESET | none: the staged system back to empty |
| 2 | SYSTEM | own ID u32 (0: the radio's), model u8 (0 tiny .. 3 huge), net u16, category u8 (1 A, 2 B), opts u16 (`T3_OPT_*`), color code u8, talk ID u32 (0: the first talkgroup with the talk flag), talk private u8; then optional: DMRLA u8 (0 when absent), leave threshold dBm s16 (0: the radio's roaming threshold), Vote Now sample ms u16 (0: 360), flags u8 (bit 0: IP through the system's gateway, IPI) |
| 3 | CTRL | a control channel: LCN u16, RX Hz u32, TX Hz u32 (as the radio sees them), color code u8 (0xFF: the system's). Also a channel of the plan |
| 4 | CHAN | a channel of the plan, as CTRL (8 channels at most) |
| 5 | TG | talkgroup u32, flags u8 (1 listen, 2 talk) |
| 6 | SITE | a SITE the radio may use, u16 (none staged: any) |
| 7 | PLAN | the fixed plan: base Hz u32, first LCN u16, separation code u8, MS TX low u8, split Hz u32 |
| 8 | START | select the staged system |
| 9 | STOP | leave it: back to the channel or VFO |
| 10 | DEREG | de-register, staying on the system. If the request goes unanswered, register again (`CONFIG_DMR_TRUNK_TX`) |
| 11 | END | end the call being followed (`CONFIG_DMR_TRUNK_TX`) |
| 12 | STATUS | send a status: to u32 (an MS, or a talkgroup), group u8, status u8 (0-126; 127 polls an MS) (`CONFIG_DMR_TRUNK_TX`) |
| 13 | SDATA | send UDT short data: to u32, group u8, UDT_Format u8 (4: ISO 8-bit text, 0: binary), then 1-46 octets (`CONFIG_DMR_TRUNK_TX`) |
| 14 | AUTH | the authentication key K: 16 octets, then the PSN u32 (optional; 0: none); no octets: no key. Write only |
| 15 | PS | power save: PowerSave_RQ u8 (0 off, 1-7 = 1:2 to 1:128), T_Awake ms u16 (0: default 2 s) |
| 16 | DIVERT | call diversion: mode u8 (0 clear the radio's own, 1 set, 2 clear every one to the radio), services u8 (8 voice, 4 packet data, 2 short data, 1 status), to u32 (set), group u8 (set: to a talkgroup) |
| 17 | ALS | Ambient Listening: to u32 (0: set the timers only), emergency u8, T_ALS s u16, T_ALS_E s u16 (0: default; taken at the next start). The radio answers ALS calls only with opts 0x80 (`T3_OPT_ALS`) |
| 18 | INTERRUPT | stop the talker in the call followed: end ALS u8 (0: status 125, then back to the call; 1: end the ALS call the radio listens to, status 123) |
| 19 | SDPOLL | poll an MS for its short data: to u32, UDT_Format u8, blocks u8 (1-4); the answer is the last message heard (`CONFIG_DMR_TRUNK_TX`) |
| 20 | POLL_REPLY | the radio's answer to a short data poll: UDT_Format u8, then 0-46 octets (none: refused); taken at the next start |
| 21 | LOAD | stage system n u8 of the codeplug ([dmr-trunking.md](dmr-trunking.md) 12) in place of the staged one, not started; bad argument when it is absent or has no control channel |
| 22 | SUPL | supplementary user data offered with each call ([dmr-trunking.md](dmr-trunking.md) 7.6): UDT_Format u8, then 0-46 octets (none: off); taken at the next start. `CONFIG_DMR_TRUNK_SUPL` only, else not supported |
| 23 | DIAL | the digits a call through a dialing gateway sends ([dmr-trunking.md](dmr-trunking.md) 7.6): 0-44 of `0-9*#` (none: off); taken at the next start. `CONFIG_DMR_TRUNK_GW` only, else not supported |

The `t3` view section has the engine's state as the radio core last published it, all keys `t3.`-prefixed: `built`,
`tx_built`, `on`, `state` (off, hunt, camped, follow), `reg`, `confirmed`, `syscode`, `own_id`, `tscc_lcn` (0 while
hunting), `rx_hz`, `tx_hz`, `slot` (0: both), `cc`; the last Aloha (`aloha_mask`, `aloha_sf`, `aloha_nrand`,
`aloha_backoff`, `aloha_reg`); the call followed (`call_dst`, `call_src`, `call_group`, `call_ours`); the access in
progress (`ax_svc`, `ax_state`, `ax_result`, `ax_reason`, `ptt_wait`, `can_talk`); the last CSBK heard and sent
(`last_rx_op`, `last_rx_slot`, `last_rx_age_ms`, `last_tx_op`, `last_tx_age_ms`, `last_tx` in hex; age -1: none);
counters (`ticks`, `csbk`, `crc_bad`, `grants`, `followed`, `unmapped`, `last_unmapped`, `returns`, `hunts`, `foreign`,
`learned`, `sent`, `ra_tries`, `send_fail` (sends refused or failed; the reasons are in `t3_ra`), `at_known`,
`at_busy`); `lent`, the short LCs heard while camped that say the TSCC's slot is lent to a call (a composite TSCC);
`lent_calls`, the call bursts on the TSCC's slot taken as lent where no short LC is heard
([dmr-trunking.md](dmr-trunking.md) 5).

The `t3_svc` section, also `t3.`-prefixed, has the services: `ax_info` (the final acknowledgement's Response_Info: a
poll's answer), `reg_tgs` and `reg_tg_ok` (the registration's talkgroup list: how many it sent, and which the site
accepted, bit 6 the first), `call_data` (the call followed is packet data), `pd_wait` (a data service transmission waits
for its data channel), `polls` and `poll_fails` (short data polls from the menus, and those that got no answer:
dmr-trunking.md 12.7), `ip_gw` (off-net IP goes through the system's IP gateway: dmr-trunking.md 7.7), `ip_advised` (the
system took the radio's IP address at registration), `stunned`, `stuns`, `revives` (the stun in force, and the stun and
revive commands taken), `auth_key` (the system has K: the key itself is never shown), `auths` (challenges answered),
`massregs`, `moves` (MassReg broadcasts and C_MOVEs taken), `ps_rq`, `ps_offset` (power save granted; 0 none), `asleep`,
`sleeps` (the engine's power save sleep, and how often), `csc_valid` (the Common_Slot_Counter is known) `csc` (that of
the last C_SYS_Parms taken), `slc_ok slc_bad` (CACH short LCs the modem reported since boot, good and bad CRC), `rx_off
rx_offs rx_off_ms` (the receiver off for power save now, how many times, for how long in all), `ahoys ahoy_kind ahoy_src
ahoy_age_ms` (C_AHOYs to the radio on the TSCC, and the last one's Service_Kind, source and age; -1 none), `dgnas` (DGNA
downloads taken) `dgna` (the assigned talkgroups, comma separated) `dgna_onekey dgna_alias_tg` (0: none), `divert_to
divert_group` (where the last call answered `diverted` was sent), `call_als als_calls` (an ALS call followed, how many),
`killed kills` (killed by the system, until a restart) `tscc_auth_fails` (TSCC answers to the radio's challenge that
failed), `own_status` (the radio's, sent in answer to a poll).

The `t3_msg` section, also `t3.`-prefixed, has what the radio heard last: the status (`st_count`, `st_src`, `st_dst`,
`st_group`, `st_value`, `st_age_ms`); the last short data heard (`sd_count`, `sd_src`, `sd_dst`, `sd_group`,
`sd_format`, `sd_len`, `sd_data` in hex, `sd_age_ms`); the last caller's number a gateway sent (`cli_count`, `cli_gw`,
`cli_dst`, `cli_group`, `cli` as digits, `cli_age_ms`; `CONFIG_DMR_TRUNK_GW` only); the last supplementary user data
heard (`supl_count`, `supl_src` (0 until a call names the sender), `supl_dst`, `supl_group`, `supl_format`, `supl_len`,
`supl_data` in hex, `supl_age_ms`; `CONFIG_DMR_TRUNK_SUPL` only).

The `t3_ra` section, also `t3.`-prefixed, has the random access timing: `nra` and `ra0` to `ra3` (the last random
access bursts, oldest first, each `age_ms,tx_slot,rx_ms,frames,rx_slot,op,air_ms`: how long ago it went and in which
slot, then the PDU that answered it: after how many ms and TDMA frames, in which slot, its opcode; `0,255,0,0x00`
when nothing answered before the next try or the end; last, how long after the hand-over the stack reported it sent,
0 when it didn't); the TX→RX turnaround, from the end of a transmission to the first burst heard on the same channel
(`turns`, `turn_ms` the last, `turn_max_ms`, `turn_slow` those over 90 ms: an answer at +4 slots, 120 ms after an
access began, comes after the radio is back on receive only under that); last, why sends were refused or failed, one
8-bit saturating counter per reason (`send_fail` in `t3` counts them all):

| Key | The send was refused because |
|---|---|
| `send_held` | a retune waits for a burst list still with the stack: the engine is elsewhere already |
| `send_slot` | the radio is not tuned to the slot the engine asked for |
| `send_talk` | PTT is held for talking (not waiting for a grant), or the radio transmits |
| `send_limit` | the test TX limit refused the frequency |
| `send_inhibit` | TX inhibit is on, the battery is critical, or a hardware option is pending |
| `send_key` | the board refused to key the transmitter |
| `send_stack` | the DMR stack refused the burst list (not running, transmitting, or busy) |
| `send_data_busy` | of `send_stack`, those refused while another data list was with the stack |
| `send_err` | the stack took the list but reported it not sent |

Each of these sections fits one reply with every field at its widest; a key that would not goes in a section of its
own (`tests/host/t3ViewTest.c`).

The `t3_roam` section, also `t3.`-prefixed ([dmr-trunking.md](dmr-trunking.md) 7.18): `level_dbm` (the tuned
channel's averaged level, 0: none yet), `leave_dbm` (the threshold in force), `dmrla`, `reg_area` (the area registered
in), `vote_on` (sampling an adjacent control channel), `hunt_strict` (hunting away from a weak one), `votes`,
`vote_moves`, `weak_leaves`, `weak_hold_ms` (the hold on leaving a weak TSCC last set, 0: none; dmr-trunking.md 7.18),
`adj_refused` (adjacent sites announced with a system code the radio may not use: its network, authorized sites or
category), `sys` (the codeplug system of the channel, n+1; 0: none), `unavail` (that
system isn't set up: the channel is locked out), `fallback` (0 on the system, 1 on its fallback channel, 2 looking for
the system from it), `fallbacks`, `backs` (how often it went to the fallback channel and came back; dmr-trunking.md
12.5), `other` (searching and hearing only another system: that system's C_SYScode in hex, PAR 0 when only its short
LC was heard; 0: none), `why` (the last refused PTT's reason: 1 transmit off, 2 no control channel, 3 not registered, 4
denied, 5 no answer, 7 only another system heard, 8 registration refused, 9 granted on a channel the codeplug doesn't
list: `last_unmapped`), `refused` (1: the system refused the
registration, `t3_ms_reg_refused`), `crc_taken` (PDUs taken with a failed CRC: the channel's Accept invalid CRC,
dmr-trunking.md 6), `unverified` (1 while the last PDU taken failed it: listen-only), `adjacent` (how many of the latest are kept), `adj_old` (how many those pushed out), `ctrl_from` (the control channels hunted now begin with this entry of the system, 0: the first), then each of the latest as `adjN=rx_hz,sys14,conf_prio,adj_prio,dbm,age_ms`
(sys14 the system code's 14 high bits in hex; dbm 0 and age -1: never sampled).

`rfoundry_debug.py t3 setup --model 1 --net 5 --cc 2 --ctrl 1:RX_MHZ:TX_MHZ --tg 1` stages and starts one;
`rfoundry_debug.py t3 [show|start|stop|dereg|end]`; `rfoundry_debug.py t3 status --to ID --status N [--group]`;
`rfoundry_debug.py t3 sdata --to ID (--text TEXT | --hex HEX) [--group]`.

### 3.27 CPKV

A key of the codeplug settings area ([codeplug-settings.md](codeplug-settings.md)) read, written or removed, as a
codeplug tool would. Every op starts with the op u8 and the key u16. Writes go through `codeplug_kv_set` and
`codeplug_kv_remove`: one journaled sector rewrite each, BUSY when the area can't be written (3). Little endian.

| Op | Name | Arguments | Reply |
|---|---|---|---|
| 1 | GET | offset u16 (optional, 0) | the value's whole length u16, then its bytes from offset, as many as the reply holds (the first 128 of a longer value). Unavailable: no such key, system secret, or traffic key |
| 2 | SET | offset u16, bytes | none. Offset 0: the value is these bytes. Otherwise they replace the value's from offset, which must be inside a value of at most 128 bytes; the value grows if they run past its end. So a value longer than a request is set in pieces |
| 3 | REMOVE | none | none |

`DebugLink.cpkv_get`, `cpkv_set` (in pieces), `cpkv_remove`; `system_record` and `tag_record` encode a system and a
channel tag ([channel-modes.md](channel-modes.md)), `t3_system_record`, `t3_chan_record` and `t3_tag_record` a trunked
system's.

### 3.28 AIR

Bench access to the air interface (`hal/hal_air.h`): the board's receive tap
(`board.baseband`, `hal/hal_baseband.h`) as raw samples, and a session on its provider (`board.air`, `hal/hal_air.h`)
with a profile the host sends: its receive chunks, and a transmission of the host's symbols. One tap or one session at
a time. Only in `CONFIG_BENCH_DIAG` builds with P25, NXDN or YSF (`CONFIG_AIR_RAW`, which needs `CONFIG_AIR` and
`CONFIG_DEBUGLINK`); other builds answer unknown command (1). A board without a tap or a provider answers unavailable (4). Little endian throughout.

The radio core hands the radio over through `debuglink_air_core_t` (`core/debuglink/debuglink_air.h`): enter (the DMR
call stack and P25 stopped, the radio receiving in DMR on the channel's frequency; refused while transmitting or
in hotspot mode), leave (the channel is tuned again, P25 restarting on a P25 channel), and transmit on / off. While
the bench holds the radio, the `core` view's `state` is `tx` when keyed and `idle` otherwise: no squelch, scan or
reception runs. Without that
hook the tap and a receive session still open while the radio is idle in DMR (busy (3) otherwise), and TX_KEY answers
unavailable (4).

| Op | Name | Arguments | Reply after the status |
|---|---|---|---|
| 0 | STATUS | none | key=value text: `air.built`, `air.provider`, `air.tap`, `air.core` (1 = the hook is set), `air.state` (`idle`, `tap`, `open`), `air.keyed`, `air.rx_chunks`, `air.rx_dropped`, `air.tx_started`, `air.tx_started_us`, `air.tx_underruns`, `air.tx_space_events`, `air.tx_done`, `air.tx_done_us`, `air.tap_gaps`, `air.tx_chunk_syms`, `air.tx_queue_depth`, `air.tx_signal` (1: the provider sends the measuring signal, op 12); from a board with a transmit tap `air.tx_rate_hz`, `air.tx_counts_per_khz`, `air.tx_settle_ms`; while open `air.tx_space`, `air.now_us`, and from a provider that counts its receive load `air.rx_work_us`, `air.rx_span_us` (`hal_air_t.rx_load`: work / span is the share of the CPU) |
| 1 | TAP_START | bits u8 (8 or 16), shift u8 (0-15) | rate_hz u32, lo_hz u16, hi_hz u16, counts_per_khz u16 (0 unknown), channels u8 |
| 2 | TAP_READ | none | seq u32 (the first sample's number), t_us u32 (its time), gaps u32, n u16, then n samples: int16, or int8 after an arithmetic shift right by shift, clipped |
| 3 | TAP_STOP | none | none |
| 4 | OPEN | flags u8 (bit 0: soft values in the records), profile | fit u32 (`AIR_FIT_*`), tx_chunk_syms u16, tx_queue_depth u8. Refused (7) with fit u32 when the provider can't, bad argument (2) for a malformed profile |
| 5 | CLOSE | none | none. Ends a transmission first (PA off) |
| 6 | RX_READ | none | dropped u32 (chunks lost since open: the host read too slowly), count u8, then the records |
| 7 | RX_RESTART | none | none (`hal_air_t.rx_restart`) |
| 8 | TX_DATA | flags u8 (`AIR_TX_LAST`, `AIR_TX_SLOT_EMPTY`), nsyms u8 (1..tx_chunk_syms), the symbols packed | free chunks u8. Busy (3) with the same byte when the queue is full |
| 9 | TX_KEY | max_ms u16 (0: 30 s) | none. Refused (7) by the core's transmit checks |
| 10 | TX_END | none | none (`hal_air_t.tx_end`) |
| 11 | TX_ABORT | none | none (`hal_air_t.tx_abort`) |
| 12 | TX_SIGNAL | step u64, grow u32, n u32, lead u32, tail u32, fade u16, dev_hz u16 | none. The measuring signal in place of symbols (`hal_air_t.tx_signal`); TX_KEY sends it. Unavailable (4) without a session or a provider that has one, refused (7) while transmitting or with fade over n / 2 |

The profile is `air_profile_t` packed: sym_rate u16, levels u8, shape u8, shape_param u8, dev_outer_hz u16, timing u8,
bw u8, slot_syms u16, sync_every_syms u16, idle u8, nsyncs u8 (15 bytes), then per sync 11 bytes: id u8, nsyms u8,
max_errs u8, flags u8, frame_at i8, syms 6 bytes, then, optionally, sync_period_syms u16 (0 when absent). A request
carries at most 64 bytes, so at most 4 syncs.

A receive record: t_us u32, nsyms u16, flags u8 (`AIR_CHUNK_*`; bit 7: soft values follow), sync_at i16, sync_id u8,
the hard symbols ((nsyms + 3) / 4 bytes, packed as `hal_air.h` says), then nsyms soft values (int8) when bit 7 is set.
The session keeps about 1.3 kB of records, from the RTOS heap while open: 18 chunks of 48 symbols with soft values, 58
without. At 4800 symbols/s the records come at about 7 kB/s with soft values and 1.8 kB/s without; a 115200 baud host
link carries about 11 kB/s.

The tap's gaps counts reads whose first sample was not where the previous read ended by the clock: samples the board
dropped because the host read too slowly. 16-bit samples at 8 kHz are 16 kB/s: on a 115200 baud host link use 8 bits.

A transmission: TX_DATA until the queue is full or the symbols end, TX_KEY, then TX_DATA as space comes, the last chunk
with `AIR_TX_LAST` (or TX_END). The core keys the transmitter at the lowest power level after its transmit checks
(inhibit, the test TX limit, band, battery) and then calls `board.air->tx_begin`. At `AIR_EV_TX_DONE` the session asks
the core for TX off; the core's own time-out and max_ms end it otherwise. Nothing here keys the transmitter by itself.

The measuring signal (`air_tx_signal_t`, `hal/hal_air.h`) measures the transmit path itself: a sine at the tap's
sample rate (`air.tx_rate_hz`), past the soft modem's pulse and the board's `tx_eq` and `tx_lf`, at dev_hz peak by
`air.tx_counts_per_khz`. After the board's settling time (`air.tx_settle_ms`) and lead samples of nothing come n
samples of sine, faded in and out over fade samples, then tail samples of nothing, then `AIR_EV_TX_DONE`. Sample i of
the sine is sin(2 pi phase_i / 2^64), phase_0 0, phase_i+1 = phase_i + step_i, and step_i+1 = step_i + floor(step_i x
grow / 2^32), all mod 2^64, the phase's top 32 bits taken: a host regenerates it sample for sample. grow 0 is a steady
tone; an exponential sweep from f1 to f2 Hz over n samples at rate r has step = f1 / r x 2^64 and grow = ((f2 / f1)^(1
/ n) - 1) x 2^32. A receiver's capture divided by it gives the path's response, its harmonics apart.

`rfoundry_debug.py air status`, `air tap --seconds S --out F.raw [--bits 8]`, `air open --profile p25`,
`air rx --seconds S --out F.jsonl`, `air tx --syms F`, `air sweep --f1 HZ --f2 HZ --seconds S --dev HZ --out F.json`
(the parameters that regenerate the signal: `air_signal_wave` in the tool), `air close`.

### 3.29 SUPPORT

The support info ([support-info.md](support-info.md)): what a support request needs to tell one radio's hardware and
firmware from another's. Read only. Each request does a bounded piece of work and returns: the radio keeps
receiving and the UI keeps running while a host reads it.

| Op | Name | Arguments | Reply after the status |
|---|---|---|---|
| 0 | INFO | none | key=value text: `source`, `repo`, `hw.<part>` per hardware line (`hw.<part>.2` for a second of the same part), `image.addr` and `image.size` when the platform reports the image span |
| 1 | HASH | none | key=value text: `image.state` = `pending` (with `image.done`, `image.size`), `done` (with `image.sha256`, 64 hex digits) or `none` (no image span) |

`hw.<part>` keys are `mcu`, `flash`, `display`, `dmr`, `rf` and `board`, with the values About shows
([support-info.md](support-info.md) 2). The hardware options are in HWOPT LIST (3.25).

HASH hashes the next 32 KB of the image per request, less when 5 ms runs out first, and nothing while About's step
is running. A host repeats it until `image.state=done` and shows `image.done` as progress; a full image takes about
20 requests or more. It is the same hash About steps, and its result is kept until the next start-up, so later
requests answer at once. Bad argument (2) for any other operation or a longer payload.

`rfoundry_debug.py support` prints both.

### 3.30 SATELLITE

`DL_CMD_SATELLITE` (`0x26`) stores explicitly selected TLE records when `CONFIG_SATELLITE_TLE` is enabled and the
board map has a dedicated satellite area. It has no raw-address access. The operation layouts, record encoding,
capacity and atomic commit behavior are specified in [satellite.md](satellite.md) 6. The command returns
`DL_ST_UNAVAILABLE` when the feature or usable area is absent.

### 3.31 LINK_HOLD

Holds the host port for this client (on = 1), or lets go (on = 0). While held, an idle port stays idle: bytes that
would open CPS, hotspot, TNC or PPP are dropped and counted in `hostlink.noise_bytes`, and a valid debug frame ends a
CPS session that never answered a request. This keeps a disturbed line from taking the port from a client that is
polling. CPS and MMDVM on the wire don't change, and a client that never asks is never held. The hold ends on
release or after 60 s without a valid frame. A client hands the port to another protocol with on = 0 first.

With watch seconds (5 or more; 0 or absent is off), the radio restarts if no valid frame comes on the host port for
that long, and the crash record says why ([crash-log.md](crash-log.md) 1.1.2). The time counts from the end of
the last request's command, so a slow one (a flash write) never trips the watch. Requests over the air (7) don't
count: the hold and the watch follow the cable only. On = 0, or a hold without a watch, stops it. A build
without `CONFIG_CRASH_LOG` answers unavailable to a watch.

### 3.32 BT

`DL_CMD_BT` (`0x2A`) brings up a radio's Bluetooth module ([bluetooth.md](bluetooth.md) 2) by hand. It is built with
`CONFIG_BT_HOSTLINK` and answers 4 (unavailable) without a module or in other builds.

| Op | Payload after the op | Reply |
|---|---|---|
| 0 AT | the line's text, 2 to 45 bytes, no CR LF | none. The driver sends the line, with CR LF, at its next quiet moment. Busy: the line before still waits. Refused over Bluetooth (the line could end the link the request came on) |
| 1 LINES | from u32 | `bt.raw_seq` (the lines logged so far), then `bt.raw.<n>=<line>` for each line from number `from` on still in the log |

The raw log keeps the module's last 8 lines in both directions, each up to 47 characters. A line sent has `> `
before it. Bytes outside the printable range show as `.`. Tunnel payloads are not logged; the `link` section's
`input.bt_lines` and `input.bt_errors` count the lines and the bytes dropped.

`rfoundry_debug.py bt at "AT+CONN?"` reads `bt.raw_seq`, sends the line, waits 0.5 s (`--wait`) and prints the lines
logged after it. `bt lines` prints the whole log.

### 3.33 FOTA

`DL_CMD_FOTA` (`0x2B`) carries FOTA updates ([fota.md](fota.md)) on every host link port: USB, a UART cable and the
Bluetooth host link (section 8). Built with `CONFIG_FOTA`. The request payload is the transfer engine's request,
operation first, and the reply payload is its reply, status first: the operations, layouts and status codes are in
[fota.md](fota.md) 7. The engine's own codes (0x10 and up) are reply statuses here too.

| Item | Behavior |
|---|---|
| Request size | 272 bytes in `CONFIG_FOTA` builds, so a DATA request (9 bytes and a 256-byte chunk) fits one frame |
| STATUS | The bitmap fills the listener's reply room (less over Bluetooth); the host asks again from where it ended |
| INSTALL | Refused with status 0x16 while the battery is low or critical ([fota.md](fota.md) 5). The token and the gate are REBOOT's (3.11): refused while transmitting or with a wrong token, with REBOOT's reason. Accepted: the reply goes out, then the radio restarts into the BL2 |
| Over the air (section 7) | Refused (status 7), as every flash write is (7.3). A FOTA carrier on the DMR IP port is planned separately |

`tools/fota/fota_push.py` is the host side ([fota.md](fota.md) 9). The `fota` view section (46) shows the record and the
transfer.

## 4. Safety

- PTT: a firmware time-out on every injected PTT (10 s maximum); the host tool refuses longer holds; the radio
  core's own TX time-out and transmit checks still apply.
- Every injected key hold is capped at 10 s, one injected key at a time, 40 ms between them.
- Radio requests are rate limited (20 ms).
- INFO_CHIP and READ_MEM only read. READ_MEM reads only the platform's windows (3.10): flash, ROM, OTP and option bytes
  on the STM32F4 (never RAM or peripherals); program flash, SRAM and a few register blocks without read side effects
  (system block, GPIO, PIC), in aligned words only, on the HR_C7000. Nothing in the debug link writes or erases
  internal flash or the option bytes, except a peek and poke write (CHIP_REG chip `0xFE`, 3.24) to a flash controller's registers, which the person at the
  bench chooses.
- CHIP_REG chip `0xFE` reads any address; a read can clear a status flag or pop a FIFO. Its writes and pin changes can key the
  transmitter, short a driven pin or hang the SoC: they need the key, last 60 s, and the host tool sends the key only
  with `--dangerous` (3.24).
- STUB ENTER is refused while transmitting, and the transmitter is switched to receive before the jump (3.18).
- CRASH TEST needs its token and is refused while transmitting (3.19).
- WATCHDOG TEST and LOAD need their token and are refused while transmitting; each ends in a reset (3.21).
- RX2 BRIDGE and RESTART need their token and are refused while transmitting. The bridge keeps the transmitter off
  and ends in a restart (3.22).
- HWOPT SET is refused while transmitting (3.25).
- SUPPORT only reads, and HASH reads at most 32 KB of program flash per request (3.29).
- AIR (bench builds only) keys the transmitter only through the radio core, which applies its transmit checks and the
  lowest power level; without the core's hook TX_KEY is unavailable (3.28).
- REBOOT needs the chip UID's low word as a token, is refused while transmitting, and the ROM DFU mode is refused
  unless RDP is level 0. The host tool checks RDP too.
- Memory dumps are never written inside a git tree (the vendor bootloader is proprietary).
- AUDIO_PROBE (diagnostic builds only) writes audio chip registers as asked, and CHIP_REG writes the RF chip registers
  the board offers and the SoC registers in the platform's windows (3.24); nothing else in the debug link writes chip
  registers, except an armed peek and poke (chip `0xFE`). A CHIP_REG write can move the transmitter's frequency or power (the radio's band and power limits don't
  apply to it) or stop a timer or an interrupt; a SoC register write or a poke is refused while transmitting.
- STUB (bench builds only) writes arbitrary RAM and then runs it, giving the host full control: it is gated by a magic
  key, the exact length and a CRC-32, loads only into the platform's declared free RAM span, is refused while
  transmitting, and never returns (recover by a power cycle). Off in a release. The stub, not the debug link, is
  what writes flash ([stub-stm32f4.md](stub-stm32f4.md) 6 for the STM32 one's rules).
- CODEPLUG writes only codeplug blocks of the open-firmware image, never the settings ring, the journal, the native
  area, the staging area or the calibration window, through the journal or a staged commit (3.20).
- Over the air (7, `CONFIG_DEBUGLINK_DMRIP` builds only, off in every release): only authenticated requests to the
  radio's own DMR ID are answered; only reads and DETOUR are taken (7.3), never the chip UID or memory; every change
  a detour makes is undone at its deadline, by the radio, and none of the detour's changes is saved (7.4).
- The debug link never enters hotspot or CPS mode, and never takes bytes that belong to an MMDVM frame or a CPS
  request (section 1).

## 5. Counters and resets

RESET_COUNTERS zeroes: the board's diagnostics counters (`board.diag_reset`, whatever the board counts; on a board with an HR_C6000
the slot engine counters, the RF switch counters and the DMR audio counters), the DMR call stack counters (`dmr_call_reset_stats`),
the AMBE voice counters (`ambeVoiceResetStats`), the beep counters (`beep_reset_stats`), the DMR data service
counters (`dmrDataServiceResetStats`) and the P25 counters (`radio_p25_reset_stats`, `imbeVoiceResetStats`). States and "last" values (last CC, last sync, engine TX state) are kept. The
counters (`dmrDataServiceResetStats`), the P25 counters (`radio_p25_reset_stats`, `p25VoiceResetStats`) and the M17
counters (`radio_m17_reset_stats`; with voice, the `m17_rx` section's, `m17VoiceFecReset`). States and "last" values (last CC, last sync, engine TX state) are kept. The
resets are not atomic with respect to the tasks and interrupts that count: an increment racing the reset may survive
it; a test that resets, waits a moment and then starts its traffic is not affected.

## 6. Adding a command

Add the number to `debuglink_proto.h`, a handler in `core/debuglink/debuglink.c` (short, non-blocking, reply at most
1024 bytes), a row here, and the number by the same name with a method in `tools/rfoundry_debug.py` (a `CMD_` name in
`tools/rfoundry/rfoundry` if the installable tool sends it). Tests import the number by name, never write it:
`tools/check_protocol_ids.py` checks that every copy matches the header. New view keys need only the renderer and the
table in 3.7.

A format whose lines share a key prefix stores the prefix once, ended by `\1`: `dl_text(t, "tcp.\1open=%u\nrefused=%u\n", ...)`
writes `tcp.open=` and `tcp.refused=` (`core/debuglink/dl_fmt.h`). To find such a key in the source, search for the part
after its prefix.

## 7. Over the air

`CONFIG_DEBUGLINK_DMRIP` (off by default, never in a release; [build-config.md](../build-config.md)) carries debug link
frames over the DMR IP data path, the over-the-air UDP path the SNMP agent uses ([snmp.md](snmp.md)). A host reaches a
radio with no cable through an IP gateway: a radio in USB network mode ([usb-network.md](usb-network.md)) or a bench IP
gateway. Firmware: `core/debuglink/dl_dmrip.c` (the datagram, key, replay check, policy and detour runner, host tested
in `tests/host/dlDmripTest.c`) and `core/debuglink/debuglink_dmrip.c` (the glue); the radio core's part of the detour
is `detour_*` in `core/radio/radio_sm.c` (`CONFIG_RADIO_DETOUR`, `tests/host/radioCoreTest.c`). Host:
`tools/rfoundry/rfoundry/dmrip.py` and `rfoundry_debug.py --port dmrip:...`.

### 7.1 Transport and addressing

UDP port 3335 at the radio's individual address (`12.x.y.z`, the DMR ID in the low 24 bits), both ways. The radio
takes only datagrams to its own ID and address, never a group's (a port of the IP gateway's table for services over
the air, `ipGatewayUdpBindAir`, which also gives the request's IPv4 source), and the radio checks again that the ID inside the authenticated header is its own. A group, the all-call ID or
another radio's ID gets no answer. An answer goes to the sender's DMR ID, at the request's IPv4 source address and
port: a gateway radio's own address (12.<ID>), its host's (13.<ID>), or a host on a network a bench gateway routes, so
the answer goes back the way the request came. A source no answer can reach (0, multicast, broadcast, loopback)
gives the sender's own address.

| Byte | Field | |
|---|---|---|
| 0 | version | `0xD1` |
| 1 | flags | bit 0 a reply (from the radio), bit 1 HELLO, bit 2 GONE |
| 2-4 | DMR ID u24 | the radio addressed, or the radio answering |
| 5-8 | nonce u32 | the session the radio chose (a HELLO request: 0) |
| 9-12 | counter u32 | the request's (a HELLO reply: the last counter the radio took) |
| 13 | chunk u8 | request: the reply chunks wanted again, bit i = chunk i, 0 = all; reply: index << 4 \| count |
| 14.. | body | a request: one debug link frame (section 2, payload at most 64 bytes). A reply: one chunk of the reply frame, at most 224 bytes. HELLO: the host's challenge (up to 16 bytes), echoed |
| last 8 | tag | SipHash-2-4 of bytes 0 .. n-9 under the radio's key |

A reply frame (up to 1032 bytes) goes in chunks of 224 bytes, at most 5 datagrams, each under 280 bytes of IP. All
integers are little endian.

Session: the host sends HELLO; the radio answers with its nonce (chosen at the first HELLO since start-up, never 0)
and the last counter the radio took. Each request then carries the nonce and a higher counter. The same request with
the last counter again is a repeat: the radio sends its kept reply again, only the chunks the request names. When a
cable request has used the debug link's reply buffer since, the radio answers GONE instead. The host then sends a
request that only reads (PING, VERSION, GET_DIAG, SCREENSHOT, GET_VIEW, IDDB, DETOUR STATUS, DMRIP STATUS) as new.
Any other request is reported as taken with its reply lost and is never sent again: a detour runs once. A lower
counter, another request on the last counter (a second host in the same session: that request never ran), another
nonce or a bad tag gets no answer. HELLO is answered once a second at most. One request is handled at a time; one that
arrives while the radio is busy is dropped (`dmrip.busy`) and the host sends the request again. One host per session:
two hosts that share a key both start from the same counter, and the second one's requests time out.

### 7.2 Key

16 bytes. By default the radio's key comes from its chip UID: two SipHash-2-4 runs under the fixed key
`RFoundryDMRIPkey` over a byte 0 or 1 and the 12 UID bytes as INFO_CHIP gives them (3.9), concatenated. Anyone who has
read the UID over the cable has the key, and a radio whose UID reads all zero has none until one is set. INFO_CHIP is
refused over the air for that reason. DMRIP KEY (7.5, over the cable only) sets another key until the next start; all
zero goes back to the UID's. The tag authenticates; nothing is encrypted, and the views read over the air are readable
by anyone in range.

### 7.3 What the air may ask

| Over the air | Commands |
|---|---|
| Taken | PING, VERSION, GET_DIAG, RESET_COUNTERS, SCREENSHOT, GET_LOG, GET_VIEW, IDDB, DETOUR, DMRIP STATUS; the RADIO operations that leave the radio on the link's channel, mode, color code and slot, able to answer, change nothing later transmissions carry, and store nothing but the volume: power (7), squelch (8), FM tones (10), monitor (11), reply cancel (13), hotspot exit (14), the talk target (15-18), BEEP, VIBRATE, VOLUME (on a radio without a knob the step is stored, as from the UI), voice capture (41), and SETTING 32 (zone share offers); a CHIP_REG read of an RF chip; AUDIO_PROBE status and register read |
| Only as an item of a detour (7.4) | The RADIO operations that move the link and that the detour undoes (channel, zone, VFO, frequency, step, bandwidth, clear, the DMR fields, VFO copy, the P25, NXDN and YSF settings, YSF without the soft modem's bench options), BEEP too (a beep while the radio is keyed and can't hear the link), PTT; a CHIP_REG write of an RF chip and an AUDIO_PROBE register write, for a level in the detour's mode: the return enters the home mode, which sets its registers again |
| Never | INFO_CHIP (the UID gives the default key, 7.2), READ_MEM (the windows hold the codec on a codec-merged image), KEY, DMRIP KEY, the RADIO operations that move the radio by themselves, transmit or set the PA (scan, roaming, tone burst, DTMF, privacy, the test TX limit, PA drive and key-up), the voice test signal (33), the USB and PPP operations (25-28), SETTING 29, 31 and 35 (mic gain, encode options, reference trim: they last until a restart and change later transmissions), SETTING for a stored id outside a detour, CHIP_REG for the SoC (DL_CHIP_SOC), the other AUDIO_PROBE operations, CODEPLUG, CPKV, STORAGE, HWOPT, T3, DMR_DATA, APRS, SNMP, SPLIT, AIR, REBOOT, STUB, CRASH, WATCHDOG, RX2, and any command not listed |

A refused command answers status 7. The air can't restart the radio, so nothing it asks may last until a restart:
writes no deadline undoes (flash, codeplug, stored keys, the SoC's registers) are refused even inside a detour, and
so is anything that restarts the radio or hands the radio over. A poke can cut the link for good.

`rfoundry_debug.py detour run` puts a 300 ms wait before a `reg` step that follows a `radio` step: the radio core
applies a radio step after the item, and entering the mode would overwrite the register.

### 7.4 Detour

Temporary changes for a test in another mode, on another frequency or with another talk target, where the radio
can't hear DMR data until the test ends. The radio itself puts everything back at the deadline: the host doesn't need
to reach the radio again.

| Op | Request after the op | Reply after the status |
|---|---|---|
| 1 RUN | seconds u16 (1 to 300), then items: cmd u8, length u8, payload. cmd 0 waits (ms u16) | seconds u16 |
| 2 EXTEND | seconds u16: the deadline moves to now + seconds (1 to 300) | none |
| 3 RETURN | none: back now | none |
| 4 STATUS | none | phase u8, ms left u32, items done u8, failed item u8 (number + 1, 0 none), result u8 (OK, BUSY: not armed, or the failed item's status), RUNs taken u32; then the radio core's last detour: flags u8 (armed, returning, restored), why u8 (1 asked, 2 backstop), count u16, mode u8, rx Hz u32, length ms u32, RX ms u32, TX ms u32, receptions u16, transmissions u16, refused transmissions u16, strongest RSSI i16 dBm |

The deadline is mandatory and kept on the radio. More than 300 s, 0 s or an item not allowed refuses the whole RUN
(status 2 or 7) and changes nothing. The items run in order after the reply: over the air they wait for the RUN reply
to leave first (seen on its way, then gone; up to 6 s), as a frequency change cuts the link. An item that answers BUSY is tried again for 1 s; an
item that fails ends the detour at once.

| Event | What happens |
|---|---|
| RUN with no detour | the radio core keeps its home state and holds the settings saves (marks). The runner saves changed settings first; the mark is refused, and the run ends BUSY, while a save still waits, while transmitting, or in hotspot mode |
| RUN while one runs | the new items run and the deadline moves to now + seconds; the home state stays the first one |
| RETURN | back now (the deadline's own path); RETURN with no detour does nothing |
| The deadline | PTT released, then back. During a reception: back at once. During a transmission: the PTT is released and the radio comes back when the transmission ends |
| The debug link's deadline missed | the radio core's own backstop, 10 s after the deadline, puts everything back (`why` 2) |
| A lost return request | asked again every 500 ms until the core reports the radio back |
| Power lost | nothing of the detour was saved: the radio starts in its home state |

Back means, as marked: the zone and channel position, or the VFO with both VFOs as stored; the channel's changes for
now (power, squelch, bandwidth, mode, color code, timeslot, sub-audio tones); the talk target and hear all; monitor;
the radio settings (`radio_settings_t`, TX inhibit among them); the P25, NXDN and YSF settings; and so the receive and
the radio settings (`radio_settings_t`, TX inhibit among them); the P25, NXDN and M17 settings; and so the receive and
transmit frequencies, the mode, the DMR ID and IP address the channel gives. The settings store saves nothing from mark
to return (`settings_hold`), and the return drops what changed in RAM (`settings_release`), so a change can't outlive
the detour through a save. `restored` says the position, frequencies and settings came back. A save that must reach
the flash fails while held (`settings_flush` answers false): a factory reset reports that the settings couldn't be
saved and erases nothing, and a zone add or delete, whose saved indexes move with the zones, fails and leaves the
codeplug unchanged. APRS SET of another `dmr_dst`, which is a codeplug key too, answers busy.

Items: RADIO operations 1-12 (channel, zone, VFO, frequency, step, power, squelch, bandwidth, tone, monitor, clear the
changes for now), 15-18 (DMR talk target), 24 SETTING (the `radio_settings_t` ids 1-28, 30, 33, 34), 31 DMR fields
(mode, color code, timeslot), 32 copy to VFO, 42 P25 and 43 NXDN settings; PTT; and waits. Nothing else, so the return
undoes every change a detour can make.

Transmitting in a detour keeps every transmit check: the band limits, the radio's TX time-out, TX inhibit, the test TX
limit (RADIO op 35, which no detour can change) and the PTT's own time-out (10 s at most per item). On the SDR bench a
detour that transmits takes the frequency's lease first and sets the lowest power level as an item ([tests/hil
README](../../tests/hil/README.md)).

Host: `rfoundry_debug.py detour run SECONDS STEP...`, each STEP `"radio OP ARG..."` (the radio command's syntax),
`"wait MS"`, `"ptt S"` (key S seconds, then release) or `"reg CHIP REG VALUE [PAGE]"` (a register write in the detour's mode). A step can't read the radio, so the power changes by a
step, `"radio power +N"` or `"-N"` (the radio wraps past either end). For the same reason, a `radio p25`, `radio nxdn` or `radio ysf` step sets each setting it doesn't name to its default, and a `radio ysf` step can't set the soft modem's bench options. `detour status [--wait]` (until back, then
the summary), `detour extend SECONDS`, `detour return`. Over the air, `detour run` prints the deadline and ends
(the radio may have left the channel): `--wait` or a later `detour status` asks for the summary again until the
radio is back, up to the deadline, the backstop and 30 s. RUN's payload holds 61 bytes of items.

### 7.5 DMRIP

| Op | Request after the op | Reply after the status |
|---|---|---|
| 0 STATUS | none | port u16, key source u8 (0 none, 1 the chip UID's, 2 set), session u32 (1: a nonce is chosen), datagrams received u32, answered u32, failed the tag u32 |
| 1 KEY | key, 16 bytes (all zero: the UID's again). Over the cable only, refused over the air and Bluetooth | none |

Host: `rfoundry_debug.py dmrip learn` reads the DMR ID (`dmrip.id`) and chip UID over the cable and keeps the key in
the key file (`dmrip-keys.json` in `$XDG_CONFIG_HOME/rfoundry`, else `~/.config/rfoundry`, mode 600) for that ID.
Then `rfoundry_debug.py --port dmrip:ID CMD` sends to the radio's individual address by the host's routes (a radio in
USB network mode routes `12.0.0.0/8`), and `--port dmrip:ID@HOST[:PORT]` sends to a relay at HOST that forwards each
datagram to the DMR ID in its header and returns the replies. `--dmrip-key HEX` or `$RFOUNDRY_DMRIP_KEY` give the key
instead. Each datagram is sent up to 4 times, 4 s apart; `view --section S --prefix P` reads a section in 200 byte
pages.

## 8. Over Bluetooth

`CONFIG_BT_HOSTLINK` (off by default; [build-config.md](../build-config.md)) carries the host link, and with it these
frames (section 2), over a Bluetooth module's serial data link. The module's link is the host link's second port
([bluetooth.md](bluetooth.md) 6): a host paired with the module reaches the debug link with no cable. Which radios
have it: [feature-matrix.md](../feature-matrix.md).

- The second port takes over only while the host port is idle, and the host port takes back over the same way.
- Commands, the reply buffer and the safety checks (section 4) are the host port's: one request at a time, in the
  same task.
- STUB (3.18) answers 4 (unavailable) and BT AT (3.32) is refused: both act on the link that carries them.
- `GET_VIEW` link section: `dlp.drops`, bytes the second port dropped while the host port held the link.

### 8.1 The module's tunnel

The module speaks AT lines (`AT+<command>` and CR LF out; `+<TOKEN>:...`, `OK` or `ERR` back). A paired host's bytes
arrive as tunnel payloads, `+ADATA:<channel>,<length>` and CR LF, then length bytes (`+DATA:` on a Bluetooth LE
link). The radio answers in the tunnel the last payload came in: `AT+ADATA=<channel>,<length>`, CR LF, the bytes,
CR LF. A reply goes in chunks of 224 bytes, each after the module's `OK` to the one before, or 300 ms without one.
`ERR` means no host is linked: the replies still waiting are dropped.

The module's set-up and the tunnel's transport: [bluetooth.md](bluetooth.md) 2 and 6.

### 8.2 Host

A Bluetooth serial port on the host is a plain serial port: pair with the module, then
`rfoundry_debug.py --port <the port> --timeout 3 CMD`. Each request and reply crosses the radio link, so allow
about a second for a full-size reply. Anyone paired with the module has every command but STUB and BT AT: build the
switch only for bench use.

A module that bridges a Low Energy serial service has no serial port on the host. `tools/ble_bridge.py ADDRESS`
serves the link as a local TCP port, and every tool reaches it as `--port socket://127.0.0.1:7390`. The bridge keeps
the Low Energy limits of [bluetooth.md](bluetooth.md) 6: acknowledged writes of 96 bytes or less, 40 ms apart.


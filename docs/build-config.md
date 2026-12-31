<!-- SPDX-License-Identifier: MIT -->

# Build configuration

Features that cost flash, and values that differ per radio, are chosen at build time. Defaults live in
`config/features.mk`. A platform changes them for every radio on it in `platform/<p>/config.mk`, a board changes them
in `boards/<board>/config.mk`, and the make command line overrides all of them. The Makefile reads the board's file
before the platform's: both use `?=`, which keeps the first value set, so the board wins over its platform:

```
make BOARD=<id>                          # the board's defaults
make BOARD=<id> CONFIG_DMR=n             # FM only
make BOARD=<id> CONFIG_VFO=n             # programmed channels only
make BOARD=<id> DISPLAY_INSET=3          # smaller screen margins
make BOARD=<id> BAND=vhf                 # a build option, on a board that has one: build/<id>-vhf
```

Each switch reaches C as `CONFIG_<NAME>` = 0 or 1, always defined: test it with `#if CONFIG_X`, never `#ifdef`.
`core/config.h` holds the same defaults (all on) for host tests and checks the dependencies. Switches can also leave
whole source directories out of the build (`Makefile`, `platform/*/platform.mk`). A sub-feature follows its parent
unless it is set: `CONFIG_DMR=n` turns off every DMR feature, and asking for a sub-feature without its parent is an
error. A switch that is off also leaves its text out of the language tables: the build packs only the strings of the
code the build compiles ([translating.md](dev/translating.md#how-it-works)). Changing a switch rebuilds everything
(the build keeps the flags in `build/<board>/flags`, checked when make starts). `make BOARD=<b> print-config` lists
the resolved switches.

Every feature is on by default wherever the radio has what it needs. A board turns a feature off only for hardware
it lacks, for board code not written yet, or when the image doesn't fit, and then the most obscure large features go
first, each listed in `BOARD_DEFAULT_OFF` with the reason users read. Bench diagnostics (`CONFIG_BENCH_DIAG`) stay off.

A feature that needs a part only some radios have (a vibration motor, a GPS receiver, SPI NAND) is a hardware switch:
`hardware = "..."` on its entry in `tests/hil/features.toml`. Each board then builds it, lists it in
`BOARD_UNSUPPORTED` or `BOARD_NOT_WRITTEN`, or names it in `board.toml` `[hardware] unconfirmed`, and
`tools/boards.py check` enforces that.
The accelerometer is the next one: today its driver (`drivers/sensor/lis3dh`) only feeds a board's
diagnostics page under `CONFIG_DIAG`, so it has no switch. The first feature that uses motion brings a hardware
switch with it. A real-time clock driver is the same: none exists yet, and it arrives as `CONFIG_RTC`, a hardware
switch ([radio-features.md](spec/radio-features.md) 5.6).

### Unsupported, not written, unconfirmed

A feature a radio's default image leaves out is in exactly one of these. ✕ is only for what no firmware can change,
so the docs never understate what a radio can do.

| Mark | Meaning | Where | Example |
|---|---|---|---|
| ✕ | The hardware can't: a part is missing, or the chip or the board lacks something | `config.mk` `BOARD_UNSUPPORTED += X  # <the reason>` | GPS on a board without a receiver, `SFR` on a modem lacking the register the glue uses, `FONT_XL` on a 160 px panel |
| … | The hardware can, but this radio's driver or glue isn't written yet | `config.mk` `BOARD_NOT_WRITTEN += X  # <what isn't written>` | TX tones and DTMF on a board whose tone path isn't written, a broadcast receiver whose glue isn't written |
| ? | Not known yet whether the radio has the part | `board.toml` `[hardware] unconfirmed` | a vibration motor no source confirms |
| ● | Written, built, not yet checked on the radio | no list: on by default. The bring-up records and `board.toml` `[status]` hold its test state | |

Both `config.mk` lists take one switch a line with the reason in its comment (`tools/boards.py check` fails on one
without a reason, or on a switch in both). Either one turns the switch off by default (the Makefile does it: no
`CONFIG_X ?= n` needed), keeps it out of ci's maximal configuration, and satisfies a hardware switch's check. A platform's `config.mk` can
list switches for all of its radios, and `config/features.mk` lists the ones a build rules out by itself: `FONT_BIG` on a
panel under 220 px wide, the width taken from the `hardware.gallery` class in `board.toml`, so a new small-panel board
needs no line for it. The feature matrix and the web site show the mark. Say "untested" in bring-up
records and pull requests, never in `config.mk`.

## Variants

A variant is a named preset of switches for the prebuilt release images and the web flasher's build picker
([website.md](dev/website.md)): `config/variants/<name>.mk`, read after the board's `board.mk` and before its
`config.mk`, so it wins over the board's defaults and the command line wins over it. A variant only turns switches
off (`CONFIG_X ?= n`); the board's own limits still apply. Without `VARIANT` the build is the full default.

```
make BOARD=<id> VARIANT=amateur          # build/<id>-amateur/
make BOARD=<id> VARIANT=commercial       # build/<id>-commercial/
```

| Variant | Leaves out |
|---|---|
| (none: full) | nothing |
| `amateur` | basic privacy, AES voice encryption, NXDN Scrambler, Motorola TMS, ARS, LRRP, control station mode, SNMP |
| `commercial` | the MMDVM hotspot (and split duplex), APRS (and KISS, APRS-IS), satellite tracking |

Each variant file starts with `## title:` and `## summary:` lines, and the comment above each switch says why it is
left out; the site shows both. The lists are a draft for the project lead to settle.

The firmware version (`RFOUNDRY_GIT`) is the commit plus `-dirty` when the tree differs from it (tracked changes, or
untracked sources in the built directories). The release name (`RFOUNDRY_RELEASE`, for example `v26.11`) is the
release tag on that commit, empty for a dirty tree or an untagged commit; `make RELEASE=<tag>` sets it and `RELEASE=`
leaves it out ([dev/release.md](dev/release.md#release-names)). Only the few files that use either are rebuilt when it
changes.

## Switches

What each switch costs in flash, and where it's on by default: [feature-matrix.md](feature-matrix.md). RAM figures
below are for an STM32F4 radio.

| Switch | Default | What it covers |
|---|---|---|
| `CONFIG_FM` | y | analog FM receive and transmit |
| `CONFIG_SUBTONE` | = FM | CTCSS / DCS encode and decode (in software from the ADC and PWM on a board without a tone chip) |
| `CONFIG_FM_TX_TONES` | = FM (n where the tone path isn't written) | roger beep and 1750 Hz burst sent over the air (`docs/spec/radio-features.md` 3) |
| `CONFIG_DTMF` | = FM (n where the tone path isn't written) | DTMF digits sent from the keys while PTT is held on FM (`docs/spec/radio-features.md` 3.7) |
| `CONFIG_VOX` | = FM (n where the mic level hook isn't written) | voice-operated transmit on FM, from the microphone level (`hal_power_t.mic_level`; `docs/spec/radio-features.md` 3.4) |
| `CONFIG_SPEAKER_SELECT` | y | Settings > Sound > Hand mic speaker: a speaker the radio has besides the one in its body, switched on beside it (`hal_radio_t.speaker_select`, `docs/spec/radio-features.md` 4.2a). A board with no such speaker shows no row, so the switch costs it only the setting's text |
| `CONFIG_VIBRATE` | n (radios with a vibration motor: y) | vibration alerts on the board's motor (`hal_power_t.vibrate`) for messages, call alerts, private calls and emergencies, and Settings > Sound > Vibrate (`docs/spec/radio-features.md` 4.1). No radio on main has a motor yet; a board without one shows the row dimmed |
| `CONFIG_THERMAL` | y (`BOARD_NOT_WRITTEN` where `board_t.temp` has no MCU sensor; off where the board lists it in `BOARD_DEFAULT_OFF` to save flash, which can depend on the clock: on at 144 MHz, off at 72; a 144 MHz build can't leave it out) | the over-temperature monitor: a warning banner and tone at 65 C, and at 80 C the transmission ends and the radio switches off or parks (the `TEMP_KIND_MCU` sensor in `board_t.temp`, `core/radio/thermal.c`, `docs/spec/radio-features.md` 5.8); the debug link's `thermal.*` keys and its test hook (RADIO op 47). About 2 KB of flash ([feature matrix](feature-matrix.md)) |
| `CONFIG_BT` | n (radios with a Bluetooth module on a UART: y) | Bluetooth: the module's set-up, its PTT button and speaker mics, pairing and the paired list, Settings > Connections > Bluetooth (`drivers/bluetooth`, `core/bt`, `hal_bt_t`; [bluetooth.md](spec/bluetooth.md)) |
| `CONFIG_BT_AUDIO` | = BT | Bluetooth audio: received audio to a headset or car kit, its microphone into the transmitter, and the levels ([bluetooth.md](spec/bluetooth.md) 5). Needs BT |
| `CONFIG_BT_HOSTLINK` | n | the host link over the module's serial data link, as its second port, and the module's bring-up commands on the debug link ([bluetooth.md](spec/bluetooth.md) 6, [debuglink.md](spec/debuglink.md) 3.31, 8). Anyone paired has every debug link command but STUB, so off by default. About 3 KB RAM. Needs BT and HOSTLINK |
| `CONFIG_FOTA` | n (needs a staging area: board.mk `BOARD_FOTA_AREA`) | FOTA updates ([fota.md](spec/fota.md)): a new image or a delta from the running one over any host link port (the debug link's FOTA command, [debuglink.md](spec/debuglink.md) 3.32), staged in spare flash and installed by a BL2 at the next start, rolled back when it never confirms; a transfer resumes after a restart, and the radio shows its progress. Puts the BL2 (one flash page) in front of the application. About 9 KB flash and 2.5 KB RAM. Needs DEBUGLINK |
| `CONFIG_FOTA_UNSIGNED` | n | FOTA's development path: images without a signature are taken too (else only images signed with the project's key). Anyone who reaches the debug link can install an image: development radios only. Needs FOTA |
| `CONFIG_GPS` | y (radios without a GPS receiver: n) | the GPS receiver: the board's module driver and its NMEA input (`drivers/gps`, `platform/*/gps*`, `CAP_GPS`). Off, the radio has no GPS; DMR GPS Info, LRRP and APRS send the fixed position when one is set (`docs/spec/position.md`) |
| `CONFIG_APRS` | = FM, where one backend can be on | APRS (`core/aprs`, `docs/spec/aprs.md`): the engine: our position sent by the beacon triggers, its settings and its page. With DMR it sends positions over DMR (LRRP or UDT reports to a gateway ID; it builds the DMR data core), and on FM through `CONFIG_APRS_AFSK` below. It needs one of the two, so `CONFIG_DMR=n` turns APRS off where AFSK is off (not written for the radio, or `CONFIG_APRS_AFSK=n`). Transmit stays off until the user turns it on. About 2.8 KB RAM with both |
| `CONFIG_APRS_AFSK` | = APRS and FM | APRS on FM: position, status and message packets as AX.25 / Bell 202 AFSK through `board.afsk`, a KISS TNC on the host port. Off, APRS goes over DMR only and nothing of AX.25 is built |
| `CONFIG_APRS_RX` | = APRS_AFSK (n where no receive audio is written) | APRS receive: the AFSK demodulator on the board's received audio, station list, messages to us with acks, the digipeater. Useful only where the board can sample received audio: its own AFSK receive path, or FM receive audio on the PCM stream (`docs/spec/aprs.md` 5.3). About 6 KB RAM more |
| `CONFIG_GPS_SKY` | = GPS | the GPS screen under Tools > Position: satellites on a sky plot and signal bars, fix quality, grid locator (`core/position/nmea_sky.c`, `core/ui/ui_gps.c`; `docs/spec/ui.md` 2.3). Off, that page is text |
| `CONFIG_SATELLITE_TLE` | y when `DEBUGLINK=y` (full and amateur; n in commercial, when `DEBUGLINK=n` or on a board without a display; a board may default it off for flash limits) | satellite TLE inventory transfer and tracking support (`docs/spec/satellite.md`); radios with a dedicated data-flash range store up to 10 records, using 12 KB from update staging. The board must also have enough program flash for the feature |
| `CONFIG_APRS_IGATE` | = APRS_RX and HOSTLINK (n where flash is short) | the iGate rules, RF to APRS-IS and messages back, with the host helper `tools/aprs_gate.py` holding the APRS-IS connection |
| `CONFIG_DMR` | y | DMR voice: modem driver, call stack, AMBE FEC, vocoder hosting, PCM audio |
| `CONFIG_DMR_PRIVACY` | = DMR | basic privacy (Motorola / Anytone BP) on the voice path, `core/dmr/dmrPrivacy.c` (`docs/spec/dmr-voice.md` 5) |
| `CONFIG_DMR_AES` | = DMR_PRIVACY | AES-256 voice encryption (DMRA, PI header ALG 0x25), RX and TX on channels bound to a traffic key in the codeplug, `core/dmr/dmrAes.c` (`docs/spec/dmr-voice.md` 5.1) |
| `CONFIG_DMR_GPS` | = DMR | ETSI GPS Info in the embedded LC (FLCO 8): the caller's position on the receive screen (with distance and bearing when ours is known), in Recent and on the debug link; ours sent in the alias superframes when Settings > Location > Send in DMR calls is on and there is a position (GPS, host, fixed: `docs/spec/position.md`; no APRS needed; `docs/spec/dmr-voice.md`) |
| `CONFIG_DMR_SMS` | = DMR | text messages: ETSI IP text (the default format) and ETSI defined short data, received (inbox, ETSI response) and sent (docs/spec/dmr-data.md 5) |
| `CONFIG_DMR_TMS` | = DMR_SMS | Motorola TMS format support for text messages: TMS receive (inbox, the TMS ACK) and send with retries, the Motorola entry of the format setting. Off: a TMS heard is neither kept nor acknowledged (confirmed data still gets its ETSI response; the IP gateway still forwards it) and a stored TMS default sends ETSI IP text (docs/spec/dmr-data.md 5.1) |
| `CONFIG_DMR_ARS` | = DMR | ARS registration with a presence server, at power-up and channel change, refreshed (off until a server ID is set) |
| `CONFIG_DMR_LRRP` | = DMR | LRRP location answers (a radio without GPS answers "no fix"); builds core/dmr/dmrLrrp.c into the image |
| `CONFIG_DMR_EMERGENCY` | = DMR | DMR emergency: the alarm CSBK, the emergency call with hot mic, the alert heard (`spec/dmr-emergency.md`) |
| `CONFIG_DMR_ROAMING` | = DMR | DMR repeater roaming: per-zone roaming between repeater sites with the same talkgroup, chosen by base station sync with our color code and signal, passive (an optional wake probe sends a standard BS_Dwn_Act); Tools > Roaming, the Home chip (`docs/spec/dmr-roaming.md`). About 1 KB RAM |
| `CONFIG_DMR_TRUNK` | = DMR | DMR Tier III trunking, the mobile station side (`docs/spec/dmr-trunking.md`): trunked systems and channels from the codeplug, the control channel receiver, calls followed to their payload channels. Off: a trunked channel is parked (`docs/spec/channel-modes.md` 6) |
| `CONFIG_DMR_TRUNK_TX` | = DMR_TRUNK | Tier III access: registration, call requests, answers to the control channel and ending a call (`dmr-trunking.md`). Off: trunking only listens |
| `CONFIG_DMR_TRUNK_GW` | = DMR_TRUNK_TX | Tier III calls through the PSTN, PABX, line and dispatcher gateways: the dialed digits go up with a voice, short data or packet data request, and the caller's number a gateway sends is kept (`dmr-trunking.md` 7.6). Off: a call to one of them is refused, and a caller's number is dropped |
| `CONFIG_DMR_TRUNK_SUPL` | = DMR_TRUNK_TX | Tier III supplementary user data: data offered with a call request, and the last heard from the system, staged and read over the debug link (`dmr-trunking.md` 7.6). About 300 B RAM. Off: none is offered, and what the system sends is dropped unanswered |
| `CONFIG_VOICE_CAPTURE` | n | Voice capture for receive tests: the next 32 voice frames received, raw as on air, read over the debug link (RADIO op 41, the `voice_cap` view; [debuglink.md](spec/debuglink.md)). About 330 B RAM. Needs DMR |
| `CONFIG_DMR_IP_GATEWAY` | = DMR and (USB_NETWORK or NET_PPP) | IP over DMR packet data through a network link to the host, the USB network adapter or PPP on the serial host port, carried by the data service (`docs/spec/usb-network.md`, `docs/spec/ppp.md`). Needs one of the two links |
| `CONFIG_ZONE_SHARE` | = DMR | zone and channel sharing over DMR data: send a zone or one channel to a contact or talkgroup, and a received one offered for import as receive-only channels (UDP port 4100, `docs/spec/zone-share.md`). Received shares are offered by default (Settings > Connections > Accept zone shares) and imported only when the user says so. About 17 KB flash and 4 KB RAM, with its screens and the import; it also builds the TX queue |
| `CONFIG_DMR_UDP_COMPRESS` | = DMR | compressed UDP/IPv4 headers (SAP 3, TS 102 361-3 5.6) on transmit: UDP packets go with a 5-9 octet header instead of 28 where the setting allows (default: ports outside 4000-4099; `docs/spec/dmr-data.md` 11) |
| `CONFIG_NET_TCP` | = DMR_IP_GATEWAY | a minimal TCP for the radio's own services on the USB network link, never over RF (`core/net`, `docs/spec/tcp-services.md`). About 4.6 KB RAM (4 connections) |
| `CONFIG_NET_KISS` | = NET_TCP and APRS | KISS over TCP on port 8001 for APRS programs, bridged to the APRS KISS TNC (`docs/spec/tcp-services.md` 4). About 0.8 KB RAM |
| `CONFIG_NET_HTTP` | = NET_TCP | the HTTP status server on port 80: a page, the status and the debug link's view sections as JSON, the screen as a BMP (`docs/spec/tcp-services.md` 5). About 3.2 KB RAM |
| `CONFIG_NET_WEBCTL` | = NET_HTTP | web control on the status server: `/ws` (WebSocket, RFC 6455) for the radio's front panel page, keys, status and receive audio, and for programs on the host: zone and channel select and step, the board GPS's fix (`docs/spec/tcp-services.md` 5.1, 8). About 13 KB flash with the page, 1 KB RAM |
| `CONFIG_NET_RIGCTL` | = NET_TCP | Hamlib rigctld on port 4532: frequency, mode, PTT (from the host only, rate limited), S meter for loggers and SDR programs (`docs/spec/tcp-services.md` 6). About 0.8 KB RAM |
| `CONFIG_NET_USRP` | = DMR_IP_GATEWAY (HR_C7000 platform: n) | USRP voice over UDP on port 34001: the receiver's audio to AllStarLink / DVSwitch / a bridge with the squelch as keyup, the peer's keyup frames transmitted (FM through the board's audio tap, DMR through the encoder; `docs/spec/usb-audio.md` 9.1). About 5.6 KB RAM. On a radio whose host port is a UART the voice is IMA ADPCM (`docs/spec/usrp-adpcm.md`), chosen by the build with no switch of its own; there it is off by default for RAM, and `make BOARD=<radio> CONFIG_NET_USRP=y` (or the web installer's Custom build) turns it on |
| `CONFIG_NET_APRSIS` | = NET_TCP and APRS | the radio's own APRS-IS client out through the host (NAT on the host): our beacons and the iGate's lines, off until a server address is set (`docs/spec/tcp-services.md` 7). About 0.2 KB RAM |
| `CONFIG_MDNS` | = DMR_IP_GATEWAY | mDNS / DNS-SD responder on the USB network link: the radio answers for `rfoundry-<DMR ID>.local` and advertises its debug link, MMDVM modem and TFTP server (`docs/spec/mdns.md`). About 0.4 KB RAM |
| `CONFIG_TFTP` | = DMR_IP_GATEWAY | TFTP server on the USB network link: `codeplug.bin` read and written (staged in `hal_flash_map_t.staging_*`, checked, then committed through the journal), `info.txt` (`docs/spec/tftp.md`). About 0.1 KB RAM |
| `CONFIG_TFTP_IDDB` | = TFTP | the DMR ID database over TFTP: `iddb.bin` read and written in place (header erased first, programmed last), and the database part of a combined `codeplug.bin` (`docs/spec/tftp.md` 5). About 2.2 KB of flash |
| `CONFIG_IDDB_COMPACT` | = DMR | the compact DMR ID database (format C, `docs/spec/iddb-compact.md`) read beside format N, listed as `IDDB_COMPACT` in the debug link features so the editor writes it only to radios that read it |
| `CONFIG_DMR_CONTROL_STATION` | = DMR_IP_GATEWAY | control station mode for PC dispatch software: passthrough (the PC is the endpoint of the radio's own IP data while the link is up; the link layer stays on the radio) and the fixed link pair 192.168.10.1 / .2 instead of the address by DMR ID (`docs/spec/usb-network.md` 5). The power-on network setting belongs to `CONFIG_USB_NETWORK` |
| `CONFIG_SNMP` | = DMR_IP_GATEWAY | the SNMPv2c agent on UDP 161 over the USB network and over the air, the RadioFoundry MIB, notifications to the host and an RF manager (`core/snmp`, `docs/spec/snmp.md`). Management over the air read-only and RF notifications off by default. About 3.2 KB RAM |
| `CONFIG_P25` | = DMR | P25 Phase 1 conventional voice (`docs/spec/p25.md`), the one switch for all of it: the air interface (symbols with time stamps between a board's modem hardware and the core, the framer, the soft modem, the shared FEC; `docs/spec/air-interface.md`), the engine and the P25 channel mode in the radio core, which runs it in memory the DMR vocoder lends where the platform has it, the full-rate voice decoder and encoder in integers on the MBE core (`core/mbe`), and the codec of P25 channels in the codeplug (`core/p25/p25_codeplug.c`, `docs/spec/p25-codeplug.md`). Needs `DMR` (talk groups are the codeplug's contacts) and a board with `board_t.air` to run: a board without one lists it in `BOARD_NOT_WRITTEN` |
| `CONFIG_P25_TRUNK` | = P25 (n where a board leaves it out to fit) | P25 trunked: the codec of its systems and channels (`docs/spec/p25-codeplug.md` 3), the control channel's signaling decoded, its control channel hunted and held, voice channel grants for the chosen talk groups followed, and where the system allows transmit: registration, affiliation, voice requests and transmit on the granted channel (`docs/spec/p25-trunking.md`). The radio core runs it on a trunked channel. Host tested, and run on a radio against a control channel the SDR bench plays, not on a live system. Needs P25 |
| `CONFIG_P25_PHASE2` | = P25_TRUNK | P25 Phase 2 (TDMA) voice channel receive (`docs/spec/p25-phase2.md`): the follower takes a grant on a two-slot carrier, and the receive engine on the soft modem decodes the slot's signaling and voice, which plays through the DMR vocoder. Needs P25_TRUNK and DMR |
| `CONFIG_NXDN` | = DMR | NXDN conventional voice at 4800 and 9600 bit/s (`docs/spec/nxdn.md`): the frame codec, receive, the call layer and its engine, and the air interface under them. The radio core's NXDN mode (the VFO's mode tile, a temporary mode change, the debug link), RAM settings, the home screen; NXDN conventional channels in the codeplug (`docs/spec/nxdn-codeplug.md`); voice through the DMR side's vocoder path. Needs `DMR`. With P25 on and no lending vocoder it shares P25's engine memory |
| `CONFIG_NXDN_SCRAMBLER` | = NXDN | 15-bit NXDN Scrambler for conventional voice calls. Needs `NXDN`. |
| `CONFIG_YSF` | = DMR | YSF (C4FM) voice (`docs/spec/ysf.md`) in both of its submodes, DN and VW, which have no switches of their own: the frame codec, receive, the call layer and its engine, and the air interface under them. The radio core's YSF mode (the VFO's mode tile, a temporary mode change, the debug link), RAM DG-IDs, the home screen, positions in DN calls, the radio ID made from the MCU's unique ID; YSF channels in the codeplug (`docs/spec/ysf-codeplug.md`); DN's voice through the DMR side's vocoder path, VW's through the full-rate codec and voice path P25 uses too, which YSF brings where P25 is off. Needs `DMR`. Runs in P25's memory, or with no lending vocoder in a block it shares with NXDN |
| `CONFIG_AIR_RX_ADAPT` | = YSF | the soft modem's adaptive receive options: an equalizer and a CTCSS / DCS remover that a mode's profile asks for in `rx_opts`, in memory its engine lends (`docs/spec/air-interface.md` 6.3). On with YSF, the mode that asks for them; P25 and NXDN don't. Needs P25, NXDN or YSF (an air-framed mode) and `SUBTONE` (the standard tone and code lists) |
| `CONFIG_M17` | n | M17 conventional operation: stream, packet and BERT on the air interface, the VFO's mode and stored M17 channels, Home, the channel editor, Quick Talk to, and the shared messages inbox (`docs/spec/m17.md`, `docs/spec/m17-codeplug.md`, `docs/user/24-m17.md`). Plain voice audio uses `CONFIG_M17_VOICE` for receive and also `CONFIG_M17_STATIC_CODEC` for microphone transmit. On-radio speech qualification is pending. Needs `DMR`. Off by default on every radio: turn it on with `make BOARD=<b> CONFIG_M17=y` (a custom build in the web installer). Its sub-switches follow it |
| `CONFIG_M17_PACKET` | = M17 | M17 packet mode: compose, receive and reply to M17 text messages in the shared inbox (`docs/spec/m17.md` 8.2, `docs/user/10-messages-and-signaling.md#sending-and-replying-over-m17`). Needs `M17`. Off: M17 stream and BERT stay built; sending and receiving M17 text messages both become unavailable (**M17 message: not available**) |
| `CONFIG_M17_VOICE` | n | M17 plain voice receive through Codec 2 3200 (c2fx 1.1.0). Add `CONFIG_M17_STATIC_CODEC` to link the encoder. Needs `M17` |
| `CONFIG_M17_CONTACTS` | = M17 | M17 contacts: a contact that is an M17 station (a name and a callsign) in the contact list, and the Talk to picker on them (`core/m17/m17_contact.c`, `docs/spec/m17-codeplug.md` 5, `docs/user/24-m17.md`). The contact editor's M17 type needs `CONTACT_EDIT` too. Needs `M17`. Off: Talk to is the fixed rows and a typed callsign; M17 contacts in the codeplug are kept, never listed and never reused. About 3 KB of flash ([feature matrix](feature-matrix.md)) |
| `CONFIG_M17_STATIC_CODEC` | n | Enable M17 microphone voice transmit on a transmit-capable air interface with PCM capture. Reserve encoder and decoder workspace and queues in static RAM. Needs `M17_VOICE` |
| `CONFIG_SFR` | = DMR (n where the modem can't) | single frequency repeater: MMDVM SFR (the hotspot, duplex with RX = TX) and Standalone SFR (the repeater and user roles of a channel, `docs/spec/sfr.md`), with the user's Dual-path RX mode and the repeater's periodic CW ID (`sfr.md` 4) |
| `CONFIG_AM_RX` | = `CONFIG_FM` | air band AM receive: an FM channel or the VFO in 108-137 MHz is received in AM on a board with `CAP_AM_RX` and `rx_am`, transmit there refused, the board's AM squelch value, 8.33 kHz steps (`docs/spec/airband-and-broadcast.md` 3); needs FM. Off on boards whose receiver has no AM (`BOARD_UNSUPPORTED`) |
| `CONFIG_BCAST_FM` | y | broadcast FM receive: an FM channel or the VFO in the range of a second receiver chip (`hal_bcast.h`) plays on it, transmit there refused, the FM broadcast step setting (`core/radio/radio_bcast.c`, the board's tuner glue; `docs/spec/airband-and-broadcast.md` 4). Off on boards without one |
| `CONFIG_RX_EXT` | y (n on a radio whose chip documents give no range) | receive past the band table: the board's receive-only range, switched on in Settings > Advanced ([radio-features.md](spec/radio-features.md) 6.2) |
| `CONFIG_USB` | y (n on a radio without a USB data connector) | USB device (CDC serial) |
| `CONFIG_HOSTLINK` | = USB (y on a radio whose host port is a UART) | the host link (`core/hostlink`) on the board's host port: USB CDC, or the programming cable's UART on radios without USB |
| `CONFIG_USB_SERIAL_REQUEST` | = USB_NETWORK | the two requests that take a radio in network mode back to the serial port at run time, for a web page: a vendor request on endpoint 0 and `GET /api/usb?mode=serial` on the HTTP server (`docs/spec/usb-network.md` 1). Off: the radio is switched on its screen or with debug link op 25 |
| `CONFIG_USB_NETWORK` | = USB and HOSTLINK | USB network adapter personality: CDC-NCM, switched with the serial one at run time (debug link op 25) or chosen at power-on by the stored setting (`docs/spec/usb-network.md` 1) |
| `CONFIG_NET_PPP` | n (= HOSTLINK and DMR on a radio whose only IP link is the cable; off with `CONFIG_DMR_IP_GATEWAY=n`) | IPv4 over PPP on the serial host port into the IP gateway and its services (`core/net/ppp.c`, `core/hostlink/hostlink_ppp.c`, `docs/spec/ppp.md`): for radios whose only host link is a USB-serial cable, and a fallback on the USB serial port. The host link enters it on pppd's first LCP frame or debug link radio op 28. Needs HOSTLINK and DMR_IP_GATEWAY, and turns the gateway (with its services) on by default. Which radios it was checked on: [feature-matrix.md](feature-matrix.md). About 5 KB flash and 90 B RAM on its own (it borrows the adapter's receive buffer); with the gateway about 10.7 KB flash and 4.1 KB RAM on an HR_C7000 radio (`docs/spec/ppp.md` 7). On by default where it is the radio's only IP link ([feature-matrix.md](feature-matrix.md)) |
| `CONFIG_HOTSPOT` | = DMR and HOSTLINK | MMDVM modem / hotspot over the host port |
| `CONFIG_HOTSPOT_SPLIT` | = HOTSPOT (n where the glue isn't written, or where a board leaves it out to fit) | split duplex repeater: two radios, each an MMDVM modem, as one duplex repeater (the TX half sends the continuous BS outbound with the CACH, the RX half labels both inbound slots from the TX half's slot clock); the vendor command 0xD6 and the version suffix " SPLIT1", roles only after SET_ROLE, the HR_C6000 BS outbound engine, the debug link's SPLIT command (`docs/spec/split-duplex.md`). Needs `CONFIG_HOTSPOT`. Off, the image is unchanged. About 2.1 KB RAM |
| `CONFIG_DEBUGLINK` | = HOSTLINK | debug link for bench automation on the host port: diagnostics, screenshots, key / PTT injection, log ring (`docs/spec/debuglink.md`) |
| `CONFIG_DEBUGLINK_DMRIP` | n | diagnostics: the debug link over the air, for bench automation with no cable. Authenticated requests on UDP 3335 of the radio's DMR IP address through a bench IP gateway; only the addressed radio answers, never a group or broadcast. The detour command: temporary settings (frequency, mode, color code, timeslot, talk target, power, TX inhibit, VFO or channel) that a deadline on the radio reverts, with settings saves held meanwhile ([debuglink.md](spec/debuglink.md) 7). Needs DEBUGLINK and DMR_IP_GATEWAY. Off in every release |
| `CONFIG_STUB_ENTRY` | = HOSTLINK | the stub entry: the flashing tools load their flash-access RAM monitor through the host link (command 0x1A) and the radio jumps to it, so updates need no key held at power-on (`docs/spec/stub-entry.md`). Its own feature: with `CONFIG_DEBUGLINK=n` it brings its own listener (PING, VERSION with the build's features, preset and off list, STUB, and CODEPLUG with `CONFIG_CPS_FAST`), so the web tools identify, update and program a radio without the debug link. Needs `CONFIG_HOSTLINK`. On the STM32 radios 8 KB of RAM (the staging buffer); with the debug link on, under 0.1 KB flash more than the debug link alone |
| `CONFIG_TASK_STACKS` | = DEBUGLINK | every task's least free stack in the debug link's `tasks` view section (`docs/spec/debuglink.md` 3.7): the kernel's task create / delete trace hooks keep a table of the tasks (`core/app/task_stack.c`). About 1 KB flash (0.7 KB on the HR_C7000 radios) and 72 bytes RAM |
| `CONFIG_TASK_CPU` | n | Bench CPU profiling via the [debug link’s `tasks_cpu` section](spec/debuglink.md#37-get_view). Needs `CONFIG_DEBUGLINK`. Adds run-time accounting at each scheduler switch and a clock sample at each RTOS tick. A radio short of flash needs another feature off to fit it, such as a language (`CONFIG_LANG_ES=n`). |
| `CONFIG_DEBUG_MEM` | = DEBUGLINK | peek and poke on the debug link (`docs/spec/debuglink.md` 3.24): reads of any address, and, armed with a key, writes, bit sets and clears and GPIO pin changes (`core/debuglink/dl_mem.c`). On a second SoC with its own debug link server too. About 700 bytes flash |
| `CONFIG_CPS_OPENFW` | = HOSTLINK | open-firmware CPS protocol on the host port (USB serial, or the programming cable's UART; qdmr, the open-firmware CPS, `tools/cps_client.py`): codeplug read / write, radio info (`docs/spec/cps-protocol.md` 2). The settings store and the sector journal (`docs/spec/settings-store.md`) are always built |
| `CONFIG_CPS_FAST` | = CPS_OPENFW and (DEBUGLINK or STUB_ENTRY) | the fast codeplug protocol, command 0x1C on the debug link or the stub entry's own listener (`docs/spec/cps-fast.md`): the same codeplug image in 4 KB blocks, blank blocks reported and not sent, CRC-32 sums so a host moves only the blocks that changed, LZ4 both ways, writes staged and committed under a power-cut safe record where the board has a staging area (through the sector journal otherwise), the codeplug re-read at the end. Needs `CONFIG_CPS_OPENFW`, and `CONFIG_DEBUGLINK` or `CONFIG_STUB_ENTRY`. No buffer of its own (it streams through the storage sector buffer and the listener's reply). About 3.4 KB flash and 0.2 KB RAM |
| `CONFIG_VFO` | y | tuning a frequency by hand, and Copy to VFO from a channel: an analog VFO with `CONFIG_FM`, a digital one with `CONFIG_DMR` (its own color code, slot and talk target; the Mode tile switches it FM / DMR, `docs/spec/dmr-voice.md` 2.1) |
| `CONFIG_DIAG` | y | the diagnostics page |
| `CONFIG_BENCH_DIAG` | n | bench diagnostics, never for a release. Each part is built where the build has what it needs: the audio path probe (debug link command 0x10 reads and writes the audio chip's registers and measures the PCM stream, `docs/spec/debuglink.md` 3.14; with DEBUGLINK and DMR; a board without an audio tap answers unavailable), raw air interface sessions (debug link commands that move raw symbols and tap samples, `docs/spec/debuglink.md` 3.28; with DEBUGLINK and P25, NXDN or YSF), the backlight test pages (on a radio with a display, [backlight-curve.md](testing/backlight-curve.md)) and [P25 test patterns](spec/p25.md#75-phase-1-test-patterns) (with P25 and the settings menu). CI builds it in the `bench-diag` configuration of the boards that list one (`[ci] extra` in `board.toml`), not in maximal |
| `CONFIG_CRASH_LOG` | y | the crash log: a CPU fault, a task stack overflow, running out of heap or a failed assertion keeps a record (registers, fault status, task, stack words) where a reset doesn't clear it and restarts the radio; the next start takes it up, the debug link and (with `CONFIG_CRASH_SCREEN`) **Settings > Advanced > Crash log** show it (`core/crash`, `docs/spec/crash-log.md`). Needs no other feature. About 2.8 KB flash and 1.4 KB RAM (mostly the fault path's own stack), and 32 bytes more idle task stack. Off: a crash stops the radio until a power cycle |
| `CONFIG_CRASH_SCREEN` | = `CRASH_LOG` | **Settings > Advanced > Crash log**: the record's summary and Clear, and the controls of the crash report (`docs/spec/crash-log.md` 5.2). Needs `CONFIG_CRASH_LOG`. About 1.9 KB flash. Off, the debug link still shows the record |
| `CONFIG_SUPPORT_INFO` | y | the support info (`docs/spec/support-info.md`): About shows the build's source, the firmware image's hash and the radio's chips, and debug link command 0x25 gives the same to the web site's support download. Worked out only when About opens or a host asks, never at start-up. Needs no other feature. About 2.5-3 KB flash and 515 bytes RAM. Off: VERSION keeps source= and repo=, command 0x25 answers status 4 |
| `CONFIG_FAULT_TRACE` | y (n where the one UART is not free) | the fault trace: a CPU fault prints its registers on the host UART, three framed lines a second apart, then the record and the restart (`docs/spec/crash-log.md` 2.3, `tools/rfoundry_fault_trace.py`); without the crash log the radio restarts too. Needs a host port on a UART: the HR_C7000 radios. About 600 B flash. Off: straight to the record and the restart |
| `CONFIG_NAND_STORAGE` | n (y on a radio with SPI NAND) | the core's storage (settings, sector journal, codeplug areas) on SPI NAND: the NOR-like 4 KB sector layer over the board's own block range (`drivers/flash/nand_sectors`, `docs/spec/nand-sectors.md`) and the NAND driver's write side. Off, a NAND radio runs on the default settings and stores nothing. Radios with SPI NOR don't use it. About 6.6 KB flash and 1.5 KB RAM where used (no page buffer). A board may add a block-mapped range for the ID database (`drivers/flash/nand_blocks`, `docs/spec/nand-blocks.md`): about 3.8 KB flash and 3 bytes of RAM per 128 KB block |
| `CONFIG_CHANNEL_LIST` | y | the hub's Channels list: every codeplug channel by number, and a channel's settings (`docs/spec/ui.md` 2) |
| `CONFIG_CHANNEL_EDIT` | = `CHANNEL_LIST` | editing a channel on the radio, New channel from current settings, keypad text entry (`docs/spec/ui.md` 2.1). Needs `CONFIG_CHANNEL_LIST`; without it the channel's settings are read only |
| `CONFIG_ZONE_EDIT` | = `CHANNEL_EDIT` | the zone editor in a zone's list: add, move, copy here and remove channels; rename, copy and delete zones (`docs/spec/ui.md` 2.2). Needs `CONFIG_CHANNEL_EDIT`; without it a zone's list only goes to its channels |
| `CONFIG_CONTACT_EDIT` | = `CHANNEL_EDIT` and `DMR` | the contact editor: a new contact from Find's Create contact or Save as contact in actions (`docs/spec/ui.md` 2.4). Needs `CONFIG_CHANNEL_EDIT` and `CONFIG_DMR`; without it contacts come only from a CPS |
| `CONFIG_KEY_ASSIGN` | y | key assignment: Settings > Keys and the codeplug's quick-key slots say what the board's programmable keys do (`docs/spec/ui.md` 3.1) |
| `CONFIG_SCAN` | y | zone, VFO band and dual watch scan (`docs/spec/radio-features.md` 2) |
| `CONFIG_DUAL_WATCH` | y (with `SCAN`) | the dual watch screens: Home with both channels, the channel picker and the dual watch actions ([dual-watch](ux/dual-watch.md)); in the radio core, channels of other zones and the VFO, and PTT on the selected channel without ending the watch (`docs/spec/radio-features.md` 2.1). Off: dual watch stays reachable only from the debug link (two channels of the current zone) |
| `CONFIG_BEEP` | y | key, TX permit / deny, call end, time-out warning, battery and scan beeps (`docs/spec/radio-features.md` 4) |
| `CONFIG_SIG_TONES` | = `BEEP` | Settings > Signaling tones: a chain of up to ten tones (frequency and length) for the start of a transmission, its end and a reception's end, on the speaker, on air or both, in DMR and FM (`docs/spec/radio-features.md` 4.3). Needs `CONFIG_BEEP`; an FM tone on air also needs `CONFIG_FM_TX_TONES`. Off: the radio's own talk permit, end and roger sounds |
| `CONFIG_FONT_XL` | n (y on a 240 px color radio) | 16x32 font, for 240 px and wider displays |
| `CONFIG_FONT_AA` | n (y on a color radio) | the fonts from 6x12 up anti-aliased (JetBrains Mono Bold, 2 bits a pixel) on color panels instead of the bitmap ones; a mono panel would draw them as plain ink, so mono radios leave it off. Glyphs: 15.6 KB with `FONT_XL` (8.2 KB without) in place of 9.2 KB (5.3 KB) of bitmap ones (`core/ui/fonts.c`). On a 4 bpp panel (every color board) the edge grays share the 16 palette entries with the screen's own colors; a screen that already uses many colors loses some of them, and some font sizes or colors can then be slightly harder to read (`docs/spec/ui.md` 5) |
| `CONFIG_FONT_BIG` | n (y on a 240 px color radio) | larger text on 240 px and wider color panels: lists, labels, the status strip and hints in a 9x18 font instead of 8x16 (24 characters a line instead of 27 on a 240 px panel; the 8x16 one takes the small print). Needs `FONT_AA`; 3.5 KB of flash. Unsupported on a panel under 220 px wide (the board's `hardware.gallery`), and so off in its maximal build |
| `CONFIG_LANG_ES` | y | Spanish on the radio: Settings > Display > Language (`docs/spec/ui.md` 2.5, `core/ui/lang/es.po`). The first language also brings the accented letters of every font (`CONFIG_LANG_ANY`); each further language adds only its text. Off: Spanish is listed but dimmed. One switch per language, [translating.md](dev/translating.md) |
| `CONFIG_LANG_IT` | n | Italian on the radio (`core/ui/lang/it.po`), as `CONFIG_LANG_ES`. Off: Italian is listed but dimmed |
| `CONFIG_LANG_FR` | n | French on the radio (`core/ui/lang/fr.po`), as `CONFIG_LANG_ES`. Off: French is listed but dimmed |
| `CONFIG_LANG_PT` | n | Portuguese on the radio (`core/ui/lang/pt.po`), as `CONFIG_LANG_ES`. Off: Portuguese is listed but dimmed |
| `CONFIG_LANG_ZH` | n | Chinese on the radio (`core/ui/lang/zh.po`), as `CONFIG_LANG_ES`, plus what Chinese needs and the Latin-1 languages do not: a 16x16 glyph for every character it draws (`core/ui/cjk_font_data.c`, built by `tools/cjkfont.py`; 805 characters, about 27 KB — the catalog's characters plus a reviewed list of Chinese province/city names and repeater words (`tools/cjk_names_zh.txt`) and UTF-8 text the text layer decodes (`core/ui/gfx.c`). About 44 KB with Spanish on. **A line must be at least 16 px high**: the glyph is the height of the 8x16 font. A 240 px color radio draws its words in 8x16 (and its text pages move up to it in a CJK build), so Chinese shows on every screen. The 160 px class draws them in 6x12, so it moves lists, labels, the strip, the hints and the text pages up to the 8x16 font while the language in use is wide: Home then has no zone line and a 160x120 panel lists 5 rows instead of 7, while English and Spanish keep the tighter layout in the same image (`core/ui/ui_screens.c`, `docs/spec/ui.md` 2.5). A 128x64 display has no room for 16 px lines at all, so Chinese must stay off there. Chinese builds beside Spanish where the board's program region has room for its 44 KB; a board without that room leaves `CONFIG_LANG_ZH` off in its `config.mk` ([the feature matrix](feature-matrix.md#whole-images)). Off: Chinese is listed but dimmed |
| `CONFIG_LANG_DEFAULT_ES` | n | The radio starts in Spanish until the user picks a language (an empty language setting means the build's default). Needs `CONFIG_LANG_ES`. Off, for every `CONFIG_LANG_DEFAULT_*`: English. With more than one on, the first in `config/features.mk` wins. No flash cost |
| `CONFIG_LANG_DEFAULT_IT` | n | The radio starts in Italian, as `CONFIG_LANG_DEFAULT_ES`. Needs `CONFIG_LANG_IT` |
| `CONFIG_LANG_DEFAULT_FR` | n | The radio starts in French, as `CONFIG_LANG_DEFAULT_ES`. Needs `CONFIG_LANG_FR` |
| `CONFIG_LANG_DEFAULT_PT` | n | The radio starts in Portuguese, as `CONFIG_LANG_DEFAULT_ES`. Needs `CONFIG_LANG_PT` |
| `CONFIG_LANG_DEFAULT_ZH` | n | The radio starts in Chinese, as `CONFIG_LANG_DEFAULT_ES`. Needs `CONFIG_LANG_ZH` |
| `CONFIG_UI_COLOR` | y (n on a monochrome radio) | color screen settings: Theme, Highlight color and Filled status bar in Settings > Display (`docs/spec/ui.md` 5, 8). Off: no such rows, the dark theme's colors. About 600 B; off for radios whose only screen is monochrome |
| `CONFIG_UI_SETTINGS` | y | the Settings menu on the radio; off: settings keep their stored values and are set with qdmr (`docs/spec/ui.md` 5) |

Derived (not set by hand): `CONFIG_DMR_DATA_CORE`, the shared packet data / CSBK code, on when any data feature is;
`CONFIG_DMR_AIR_QUEUE`, the data service's TX queue (`docs/spec/dmr-data.md` 12.6), on with `CONFIG_DMR_IP_GATEWAY` or
`CONFIG_ZONE_SHARE`. `CONFIG_AIR` (the air interface) is on with `CONFIG_P25`, `CONFIG_NXDN`, `CONFIG_YSF` or `CONFIG_M17`; `CONFIG_IMBE` (the
full-rate voice codec and its voice path) follows `CONFIG_P25` or `CONFIG_YSF` (VW; except on a board with `BOARD_NO_PCM` and without `BOARD_MODEM_PCM`,
below), `CONFIG_MBE2400` (the 2400 bit/s MBE voice codec, compatible with D-STAR's voice frames,
`docs/spec/mbe-2400.md`) the first mode that uses it (none yet: off in every firmware build, built by the host tests),
`CONFIG_MBE` (the MBE core) `CONFIG_IMBE`, `CONFIG_MBE2400` or `CONFIG_M17_VOICE`, `CONFIG_SYNTH_LOCK` (the synthesizer lock watch,
[radio-features.md](spec/radio-features.md) 6.2.1) `CONFIG_RX_EXT` on a board with `BOARD_SYNTH_LOCK`; a command
line or a board's `config.mk` that sets one stops the build. `CONFIG_MBE_OPTS` (the MBE core's per-frame options,
`docs/spec/mbe.md` 1.1) is on with `CONFIG_MBE2400`, derived in `core/config.h`. `CONFIG_ZONE_SHARE_MODES`: zone sharing
carries channels of a kind and their systems (`docs/spec/zone-share.md` 4.2), on with `CONFIG_ZONE_SHARE` and
`CONFIG_P25`, `CONFIG_NXDN`, `CONFIG_YSF` or `CONFIG_DMR_TRUNK`. `CONFIG_LANG_ANY`
(`core/config.h`): on when any `CONFIG_LANG_*` is, the translation lookup and the fonts' Latin-1 glyphs.
`CONFIG_RADIO_DETOUR` (`core/config.h`): the radio core's and the settings store's part of the detour, on with
`CONFIG_DEBUGLINK_DMRIP`.

Parts of other features, also derived and stopping the build when set: each is built with its parent where the
radio's hardware has what it needs. The hardware facts come from the board's `board.toml`: `display = "none"` (no display), `power = "receive
only"` (no transmitter) and `part_of` without `variant_of` (a second SoC, which the radio it is part of powers up and
down).

| Part | Built with |
|---|---|
| `CONFIG_DMR_TALKER_ALIAS` | DMR, on a radio with a display or a transmitter: talker alias decode and our own alias TX (`docs/spec/dmr-voice.md` 3) |
| `CONFIG_DMR_SIGNALING` | DMR, on a radio that transmits: CSBK call alert and radio check, answered and sent |
| `CONFIG_BATTERY_SAVE` | FM, except on a second SoC: receiver duty cycling on an idle FM channel (`docs/spec/radio-features.md` 5.4) |
| `CONFIG_CRASH_REPORT` | `CRASH_SCREEN` and DMR, on a radio that transmits: the crash log's packed record as one UDP datagram (port 4090) to a codeplug contact (`docs/spec/crash-log.md` 5); brings in the DMR data core |
| `CONFIG_AUDIO_PROBE`, `CONFIG_AIR_RAW`, `CONFIG_BACKLIGHT_TEST` | `BENCH_DIAG`, as its row above says |

## Board values and variables

Not feature switches: they pick the hardware variant, size a buffer or set bench knobs, and `print-config` doesn't list
them. A board sets its own in `board.mk`; the command line overrides.

| Variable | Board | Meaning |
|---|---|---|
| `BAND` | boards with a band option | A build option (`board.toml` `[[build_options]]`, `board.mk` `BUILD_OPTIONS`): a band such as `uhf` (the default) or `vhf`, which picks the band table, the frequency plan and the board name. Given on the command line, it adds its value to the build directory (`build/<id>-vhf`) |
| bench defines | a board's `board.mk` | A board may take extra `-D` defines for the bench (panel type, switch polarity, battery divider, keeping the debug pins); they are listed in its bring-up page under [docs/testing](testing/README.md) |
| `CFG_TUD_CDC_RX_BUFSIZE`, `CFG_TUD_CDC_TX_BUFSIZE` | a board's `board.mk` (`MCU_DEFS`) | the USB serial port's receive and transmit FIFOs in bytes, 512 each by default (`drivers/usb/tusb_config.h`). A board short of RAM may set less; a smaller transmit FIFO slows large replies |
| `DMR_AIR_QUEUE_BYTES` | 2048 | octets in the data service's TX queue: each queued packet takes its length plus a 36-octet record header, rounded up to 4 (`docs/spec/dmr-data.md` 12.6.1). At least 1296 (two longest packets) |
| `DMR_DATA_TX_GUARD_MS` | 250 | the gap the data service leaves after our own transmission before it starts another that isn't a reply. A workaround for receivers that lose a packet sent right after ours ended; the cause is open (`docs/spec/dmr-data.md` 12.6.3). 0 turns it off |
| `DISPLAY_INSET` | 0 (a board sets its own in `board.mk`) | pixels hidden by the bezel or lens at each edge; the UI draws inside them. A board may set the top and bottom to 0 when only the sides are covered |
| `DISPLAY_INSET_TOP` / `_BOTTOM` / `_LEFT` / `_RIGHT` | = `DISPLAY_INSET` | one edge |
| `LTO` | 0 (STM32F4, GD32F30x and AT32F43x platforms: 1) | link time optimization (`-flto=auto` at compile and link): about 17 KB smaller (20 KB with `LTO_3P=1`), and another 2.8 to 4.7 KB because the link generates the code as one partition (`-flto-partition=one`), on one core. The STM32F4 boards needed it while their application areas were small; since the codec moved ([codec-placement.md](spec/codec-placement.md)) they have 464 KB or more, and it stays on for the smaller image. The csky builds don't use it |
| `LTO_3P` | 0 (STM32F4 platform: 1) | with `LTO=1`, the third-party code too (HAL, CMSIS, FreeRTOS, TinyUSB): 3 to 4 KB more. The stack check still covers it. FreeRTOS marks what its port's assembly reaches `portDONT_DISCARD`; the vectors are referenced from the assembly start-up. `LTO_EXCLUDE` lists files kept out: file-scope assembly (`platform/cortexm/hrc/codec_call.c`), the task stacks (`core/app/task_stacks.c`, so a new size changes only the link), the C library's hooks (`platform/*/syscalls.c`, so that the unused ones are dropped) and the 64-bit division (`core/support/div64.c`, whose calls the compiler adds after it has read the code) |
| `STM32_SYSCLK_MHZ` | STM32F4 platform: 72 | the CPU clock profile in MHz, 72 or 144 (`platform/stm32f4/clock_math.h`): the PLL, bus dividers and flash wait states. Both profiles keep PCLK1 at 36 MHz and PCLK2 at 72 MHz, so SPI, I2C, USART and ADC rates don't change; timers, FSMC and bit-banged buses that depend on HCLK or the APB2 timer clock derive their settings from the running clock. A board that hasn't been checked at a profile stops the build with an `#error`; which boards accept 144 is in their hardware specs. A board can make its default follow `CONFIG_M17_VOICE`: 144 in a build with M17 voice, 72 otherwise. A 144 MHz build needs `CONFIG_THERMAL` and stops without it. Changing it rebuilds the whole build directory; give each profile its own `BUILD=` to keep both images |
| `AFSK_RATE_MAX` | 9600 (host tests: 57600) | the fastest APRS receive audio the board gives (`board.afsk` `rx_rate_hz`; the audio mux's copy is 8 kHz): sizes the AFSK demodulator's bit of input. A board with a faster receive path sets `AFSK_RATE_MAX` in `board.mk`: `HAL_AFSK_RX_RATE()` fails the build otherwise |
| `TCP_CONNS` | HR_C7000 platform | TCP connections in all states (`core/net/tcp.h`, 4 elsewhere): 3 by default on the HR_C7000 platform, about 1.5 KB RAM each across TCP, HTTP and rigctld |
| `MAXIMAL_VARS` | a board's own | set in a board's `config.mk`: make variables `tools/ci.sh` adds to that board's maximal build (`make print-maximal-vars`) |
| `BOARD_UNSUPPORTED` | a board's own | set in a board's or platform's `config.mk`, one switch a line with the reason in its comment: switches the radio's hardware can't do ([above](#unsupported-not-written-unconfirmed)); the maximal build leaves them off (`make print-unsupported`) |
| `BOARD_NOT_WRITTEN` | a board's own | the same form: switches the hardware can do but whose driver or glue isn't written for the radio yet; the maximal build leaves them off too (`make print-not-written`), and every switch that needs one of them |
| `BOARD_DEFAULT_OFF` | a board's own | the same form: switches that work but carry a risk on this radio, or that it leaves out of its default image to make room. The switch stays off by default (`CONFIG_X ?= n` next to it) and stays selectable in a custom build; the web flasher shows the comment by its checkbox, so write it for users |
| `BOARD_REQUIRED` | a board's own | set in a board's `config.mk`: switches the board can't build without; ci.sh builds no `no-` configuration for them (`make print-required`) |
| `BOARD_NEEDS` | a board's own | set in a board's `config.mk`: `SWITCH:NEED` pairs, what a switch needs on this board alone (`make print-needs`). The web flasher sets every switch itself, so it turns the pair on and off together, as it does the needs in `config/features.mk`. The build's own check is separate, for example a clock profile's in `platform.mk` |
| `BOARD_NO_PCM` | a board's own | `y` in a board's `config.mk`: the MCU has no PCM path to the speaker (the modem plays the voice itself). The DMR voice path on the MCU (`core/dmr/ambe/ambeVoice.c`) and its queues are left out (`RFOUNDRY_MCU_VOICE` is 0). The full-rate voice codec (`CONFIG_IMBE`) is left out: P25 and YSF VW receive and show calls without voice, and PTT on P25 is refused ([p25.md](spec/p25.md) 7). Also a hardware trait (below): beeps go through the radio's tone hook |
| `BOARD_SYNTH_LOCK` | a board's own | `y` in a board's `config.mk`: the RF driver reports a synthesizer without lock (`radio_status_t.unlocked`). With `CONFIG_RX_EXT` the lock watch is built (`CONFIG_SYNTH_LOCK`) |
| `BOARD_MODEM_PCM` | a board's own | `y` in a board's `config.mk`, beside `BOARD_NO_PCM`: the DMR modem carries the microphone and the speaker as PCM (`hal_dmr_modem_t.pcm_start`, [modem-sct.md](spec/modem-sct.md) 7.3). The full-rate voice codec stays in, and P25 and YSF VW voice run on that stream |
| `BOARD_PACKET_MODEM`, `BOARD_SLOPE_TAP`, `BOARD_VOLUME_B`, `BOARD_KNOB_FILTER`, `BOARD_TEMP`, `BOARD_HELD_STAR_QUICK`, `BOARD_CHARGE`, `BOARD_NXDN_MODEM`, `BOARD_RX_SETTLES`, `BOARD_POWER_BUTTON`, `BOARD_AIR_PCM_TX` | a board's own | `y` in a board's `board.mk`: hardware traits few radios share (`hal/hal_traits.h`): a DMR modem the MCU talks to in packets, which plays the voice itself (`CAP_MODEM_VOICE` and that modem's hooks), an air tap that gives the demodulator's slope (`hal_baseband_t.rx_slope_hz`), a second volume knob (`hal_power_t.volume_b`), a volume knob whose readings move with the knob at rest ([radio-features.md](spec/radio-features.md) 4.2, "Knob filter"), temperature sensors the board lists (`board_t.temp`: the debug link's `sensors` view and SNMP's rfoundryTempTable), a hand mic whose held * and # are Quick and Context on a radio with no key lock (`board_t.no_key_lock`, [ui.md](spec/ui.md)), a charger the board reads or a power switch read at start (`hal_power_t.charging`, `switch_at_start`), a modem that runs NXDN itself (`board_t.nxdn`), a receiver that settles through the first half of a burst heard right after one of ours (`hrc7000_t.rx_settles`, [modem-hrc7000.md](spec/modem-hrc7000.md) 5.4), a held power button instead of a switch on the volume knob ([radio-features.md](spec/radio-features.md) 5.5), a measured sample path that P25 and NXDN are sent through with their own pulse (`hrc_dmr_board_t.tx_path`, [modem-hrc7000.md](spec/modem-hrc7000.md#shaped-transmit)). Each reaches C as `RFOUNDRY_<TRAIT>` = 0 or 1, and the core builds that trait's code only where it is 1. Not switches: the board has the hardware or not. A board that sets the hook without the trait gets nothing from it. `RFOUNDRY_HRC_CHIP` and `RFOUNDRY_HRC_VOICE_AT_TICKS` are not set by hand: they follow from the DMR chip's driver in `BOARD_DIRS`. The chip's description (`hrc_chip_t`) is then a constant, so the link (`LTO=1`) leaves nearly all the shared code only the HR_C6000 needs out of an HR_C5000 image and the other way round |
| `BOARD_YSF_VW_OWN` | a board's own | `y` in a board's `board.mk`: YSF VW on a board whose vocoder lends no memory (its DMR modem codes the voice). The full-rate voice gets a block beside the YSF engine, up to about 4.5 KB of RAM ([ysf.md](spec/ysf.md) 5.5). Reaches C as `RFOUNDRY_YSF_VW_OWN`. Without it such a board sends and plays DN only |
| `MAXIMAL_SKIP` | a board's own | set in a board's `config.mk`: switches that work on the radio but that it doesn't need or has no room for beside its other features, which the maximal build leaves off too (`make print-maximal-skip`). A switch that needs hardware (`tests/hil/features.toml`), is written for the radio and is off by default for room goes here, the reason in `config.mk`'s comment, not in `BOARD_NOT_WRITTEN`. `NET_PPP` stands in for the USB network adapter on UART-only radios. The maximal build also leaves `CONFIG_BENCH_DIAG` off on every board (`MAXIMAL_SKIP` in `tools/ci.sh`); the `bench-diag` builds of the boards that list one cover it |

### Board defaults

A board's `config.mk` (and its platform's) turn switches off where the radio differs from the project defaults, each
with its reason in a comment. Two lists carry the reasons that matter to the docs: `BOARD_UNSUPPORTED` and
`BOARD_NOT_WRITTEN` ([above](#unsupported-not-written-unconfirmed)). To see them for a board:

```
make BOARD=<id> print-config            # the resolved switches
make BOARD=<id> print-unsupported       # what the hardware can't do
make BOARD=<id> print-not-written       # what is not written yet
```

[feature-matrix.md](feature-matrix.md) shows the result for every radio ("Built by default on each radio") and its
notes give the reasons; a radio's hardware spec (`hardware-<id>.md`) holds the facts behind them. The switches off on
most boards are `CONFIG_BENCH_DIAG` (bench diagnostics) and the ones that need a part the radio lacks.

## Adding a feature

1. Add the switch with a comment and its default to `config/features.mk`, to `FEATURES`, and to the dependency checks.
2. Add the default and the checks to `core/config.h`.
3. Guard the code, and leave a directory out in the Makefile when the whole directory belongs to the feature.
4. Add a row here and in [feature-matrix.md](feature-matrix.md) (the web site takes the feature's group, title and
   size from it; `site/build.py --strict` fails without the row), and check the build links with the switch off (`make BOARD=<b> CONFIG_X=n BUILD=build/test-x`).
   `tools/ci.sh` builds every board with each default-on switch off alone, an FM-minimal and a maximal
   configuration, all with zero warnings, and reports the image sizes (`docs/testing/README.md`). The maximal
   configuration leaves out the switches a board lists in `BOARD_UNSUPPORTED` (its `config.mk`: what its hardware
   can't do, such as SFR on a modem chip lacking what the glue uses) or `BOARD_NOT_WRITTEN` (what its code doesn't do yet). Leaving the not-written switches out keeps the maximal build to code that
   runs on the radio: built on, they can fill a radio's memory (one radio's maximal build reached 99% of its CCM
   RAM), and any shared addition would then fail CI on unrelated pull requests.
   A switch that needs a left-out one is off too: `tools/ci.sh` drops each switch the checks in `config/features.mk`
   name until the set passes them (DMR not written takes all of DMR's family with it).

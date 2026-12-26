# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
## Feature switches (y / n). Precedence: the make command line, then boards/<board>/config.mk, then the defaults here.
##
##   make BOARD=<radio> CONFIG_DMR=n         an FM-only build
##   make BOARD=<radio> CONFIG_HOTSPOT=n     no MMDVM hotspot
##
## Each switch reaches C as CONFIG_<NAME> = 0 or 1 (always defined, so use #if, not #ifdef) and can leave whole
## source directories out of the build. Sub-features follow their parent unless set (CONFIG_DMR=n turns off every
## DMR feature; asking for a sub-feature without its parent is an error). See docs/build-config.md. Add a feature here, in core/config.h and in the doc.
##
## Policy: every feature is on by default wherever the radio has what it needs (hardware, a parent feature). A board
## turns features off only for hardware it lacks, or when the image doesn't fit; then the most obscure large features
## go first. Bench diagnostics (BENCH_DIAG) stay off.

# analog FM receive and transmit
CONFIG_FM ?= y
# CTCSS / DCS encode and decode (needs FM)
CONFIG_SUBTONE ?= $(CONFIG_FM)
# DMR Tier II voice: modem driver, call stack, AMBE FEC, vocoder hosting
CONFIG_DMR ?= y
# basic privacy, 8-bit and 16-bit keys, on the voice path (needs DMR)
CONFIG_DMR_PRIVACY ?= $(CONFIG_DMR)
# AES-256 voice encryption, the DMRA scheme (PI header ALG 0x25, docs/spec/dmr-voice.md 5.1): calls with a PI header
# decrypted, and our overs encrypted, on channels bound to a traffic key in the codeplug. Needs DMR_PRIVACY (its AMBE
# FEC helpers)
CONFIG_DMR_AES ?= $(CONFIG_DMR_PRIVACY)
# ETSI GPS Info in the embedded LC (FLCO 8): the caller's position decoded and shown, ours sent from the position
# service (core/position) when Settings > Location > Position in DMR calls is on (needs DMR)
CONFIG_DMR_GPS ?= $(CONFIG_DMR)
# DMR text messages (SMS; needs DMR): ETSI IP text and ETSI defined short data, sent and received (docs/spec/dmr-data.md 5)
CONFIG_DMR_SMS ?= $(CONFIG_DMR)
# TMS format support for text messages: send, receive, the TMS ACK (needs DMR_SMS; docs/spec/dmr-data.md 5.1)
CONFIG_DMR_TMS ?= $(CONFIG_DMR_SMS)
# ARS registration with a presence server (needs DMR; docs/spec/dmr-data.md)
CONFIG_DMR_ARS ?= $(CONFIG_DMR)
# LRRP location request / response (needs DMR; uses GPS where the board has it, else answers "no fix")
CONFIG_DMR_LRRP ?= $(CONFIG_DMR)
# DMR emergency: the emergency alarm CSBK sent and heard, emergency calls (the LC's emergency service option, hot mic),
# the receive alert (needs DMR; core/dmr/dmr_emergency.c, docs/spec/dmr-emergency.md)
CONFIG_DMR_EMERGENCY ?= $(CONFIG_DMR)
# DMR repeater roaming: move between the repeater sites of a roaming zone by signal strength (needs DMR;
# core/radio/roam.c, docs/spec/dmr-roaming.md)
CONFIG_DMR_ROAMING ?= $(CONFIG_DMR)
# DMR Tier III trunking, the mobile station side: camp on a trunked system's control channel and follow its grants
# (needs DMR; core/dmr/trunk, docs/spec/dmr-trunking.md)
CONFIG_DMR_TRUNK ?= $(CONFIG_DMR)
# Tier III access: registration, call requests, answers to the control channel, ending calls. Off: a listen-only
# trunking receiver (needs DMR_TRUNK)
CONFIG_DMR_TRUNK_TX ?= $(CONFIG_DMR_TRUNK)
# Tier III supplementary user data: data offered with a call request, and the last heard from the system kept for the
# debug link (needs DMR_TRUNK_TX; docs/spec/dmr-trunking.md 7.6)
CONFIG_DMR_TRUNK_SUPL ?= $(CONFIG_DMR_TRUNK_TX)
# Tier III calls through the PSTN, PABX, line and dispatcher gateways: dialed digits uploaded with the call, and the
# caller's number a gateway sends kept for the debug link (needs DMR_TRUNK_TX; docs/spec/dmr-trunking.md 7.6)
CONFIG_DMR_TRUNK_GW ?= $(CONFIG_DMR_TRUNK_TX)
# Voice capture for receive tests: the next 32 voice frames received, raw as on air, read over the debug link
# (needs DMR; core/dmr/ambe/ambeVoice.c, debug link RADIO op 41 and the voice_cap view)
CONFIG_VOICE_CAPTURE ?= n
# IP over DMR packet data through a network link to the host: the USB network adapter or PPP on the serial host port
# (needs DMR and USB_NETWORK or NET_PPP; core/hostlink/hostlink_net.c)
CONFIG_DMR_IP_GATEWAY ?= $(if $(and $(filter y,$(CONFIG_DMR)),$(filter y,$(CONFIG_USB_NETWORK) $(CONFIG_NET_PPP))),y,n)
# zone and channel sharing over DMR data: "Share zone to..." and offers of zones from other radios, imported only when
# the user accepts (needs DMR; core/dmr/zoneShare*.c, docs/spec/zone-share.md)
CONFIG_ZONE_SHARE ?= $(CONFIG_DMR)
# compressed UDP/IPv4 headers on transmit (SAP 3, ETSI TS 102 361-3 5.6 / 7.2): UDP packets whose header fits the
# compression rules go with a 5 to 9 octet header instead of 28 (needs DMR; docs/spec/dmr-data.md 11)
CONFIG_DMR_UDP_COMPRESS ?= $(CONFIG_DMR)
# a minimal TCP for the radio's own services on the USB network link, never over RF (needs DMR_IP_GATEWAY, whose IPv4
# layer it uses; core/net, docs/spec/tcp-services.md)
CONFIG_NET_TCP ?= $(CONFIG_DMR_IP_GATEWAY)
# KISS over TCP on port 8001, bridged to the APRS KISS TNC (needs NET_TCP and APRS_AFSK; core/net/kiss_tcp.c)
CONFIG_NET_KISS ?= $(if $(and $(filter y,$(CONFIG_NET_TCP)),$(filter y,$(CONFIG_APRS_AFSK))),y,n)
# the HTTP status server on port 80: a page, JSON status and view sections, the screen (needs NET_TCP; core/net/http.c)
CONFIG_NET_HTTP ?= $(CONFIG_NET_TCP)
# web control on the status server: /ws (WebSocket) for the radio's front panel page, keys, status and receive audio,
# and for programs on the host: zone and channel select and step, the board GPS's fix (needs NET_HTTP; core/net/ws.c,
# core/net/webctl.c, core/net/radio_ctl.c, docs/spec/tcp-services.md 5)
CONFIG_NET_WEBCTL ?= $(CONFIG_NET_HTTP)
# Hamlib rigctld on port 4532: frequency, mode, PTT, S meter for loggers and SDR programs (needs NET_TCP;
# core/net/rigctld.c)
CONFIG_NET_RIGCTL ?= $(CONFIG_NET_TCP)
# the radio's own APRS-IS client through the host: our beacons and the iGate's lines, off until a server is set
# (needs NET_TCP and APRS_AFSK; core/net/aprsis.c)
CONFIG_NET_APRSIS ?= $(if $(and $(filter y,$(CONFIG_NET_TCP)),$(filter y,$(CONFIG_APRS_AFSK))),y,n)
# audio linking for AllStarLink, DVSwitch and bridges (USRP voice over UDP, port 34001): the radio sends what it
# receives, with the squelch as keyup, and transmits what the computer sends. DMR works both ways on every radio; FM
# needs the radio's audio paths to the processor, which radios have both ways, DMR only or FM one way
# (docs/feature-matrix.md) (needs DMR_IP_GATEWAY; core/usbaudio, docs/spec/usb-audio.md)
CONFIG_NET_USRP ?= $(CONFIG_DMR_IP_GATEWAY)
# mDNS / DNS-SD responder on the USB network link: <host>.local and the radio's services (needs DMR_IP_GATEWAY, the
# IP stack it runs on; core/net/mdns.c, docs/spec/mdns.md)
CONFIG_MDNS ?= $(CONFIG_DMR_IP_GATEWAY)
# TFTP server on the USB network link: codeplug.bin read and (staged, checked) written, info.txt (needs
# DMR_IP_GATEWAY; core/net/tftp.c, docs/spec/tftp.md)
CONFIG_TFTP ?= $(CONFIG_DMR_IP_GATEWAY)
# DMR ID database over TFTP: iddb.bin read and written in place, and the database part of a combined codeplug.bin
# (needs TFTP; core/net/tftp_iddb.c, docs/spec/tftp.md 5)
CONFIG_TFTP_IDDB ?= $(CONFIG_TFTP)
# the compact DMR ID database (format C): dictionary-coded names, IDs as gaps, pages with room to grow, read beside
# format N (needs DMR; core/codeplug/dmr_iddb.c, docs/spec/iddb-compact.md)
CONFIG_IDDB_COMPACT ?= $(CONFIG_DMR)
# control station mode for PC dispatch software on the USB network link: the PC as the endpoint of the radio's own
# data ports (passthrough) and a fixed private link address pair (needs DMR_IP_GATEWAY; docs/spec/usb-network.md 5)
CONFIG_DMR_CONTROL_STATION ?= $(CONFIG_DMR_IP_GATEWAY)
# SNMP agent (SNMPv2c) on UDP 161 of the radio's address, over the USB network and over the air, with notifications
# (needs DMR_IP_GATEWAY; core/snmp, docs/spec/snmp.md)
CONFIG_SNMP ?= $(CONFIG_DMR_IP_GATEWAY)
# single frequency repeater (needs DMR): the MMDVM hotspot's SFR mode (core/hotspot/hotspotSfr.c, core/dmr/sfrRunner.c),
# the standalone repeater and user roles of a channel (core/radio/radio_sfr.c, docs/spec/sfr.md 4), the user's
# dual-path receive mode and the repeater's periodic CW ID (core/radio/radio_cwid.c)
CONFIG_SFR ?= $(CONFIG_DMR)
# USB device (CDC serial)
CONFIG_USB ?= y
# the host link (core/hostlink): MMDVM hotspot, CPS and debug link over the board's host port (USB CDC, or the
# programming cable's UART on radios without USB)
CONFIG_HOSTLINK ?= $(CONFIG_USB)
# USB network adapter personality (CDC-NCM, switched with the serial one at run time; needs USB)
CONFIG_USB_NETWORK ?= $(if $(and $(filter y,$(CONFIG_USB)),$(filter y,$(CONFIG_HOSTLINK))),y,n)
CONFIG_USB_SERIAL_REQUEST ?= $(CONFIG_USB_NETWORK)
# IPv4 over PPP on the serial host port, into the IP gateway and its services: for radios whose only host link is a
# USB-serial cable, and a fallback on the USB serial port (needs HOSTLINK and DMR_IP_GATEWAY, which
# it turns on by default; core/net/ppp.c, core/hostlink/hostlink_ppp.c, docs/spec/ppp.md). On in the config.mk of
# a radio whose only IP link it is; off on the USB radios (docs/feature-matrix.md)
CONFIG_NET_PPP ?= n
# MMDVM modem / hotspot mode over the host port (needs DMR and HOSTLINK)
CONFIG_HOTSPOT ?= $(if $(and $(filter y,$(CONFIG_DMR)),$(filter y,$(CONFIG_HOSTLINK))),y,n)
# split duplex repeater: two radios as one duplex MMDVM modem through the hotspot's vendor command 0xD6 (needs
# HOTSPOT; core/hotspot/hotspotSplit.c, core/dmr/bsOutbound.c, core/dmr/slotEpoch.c, docs/spec/split-duplex.md)
CONFIG_HOTSPOT_SPLIT ?= $(CONFIG_HOTSPOT)
# VFO: tune a frequency by hand, analog with FM and digital with DMR (color code, timeslot and talk target typed in,
# the Mode tile switches it FM / DMR). Off: programmed channels only
CONFIG_VFO ?= y
# the debug link: framed commands on the host port for bench automation (docs/spec/debuglink.md; needs HOSTLINK)
CONFIG_DEBUGLINK ?= $(CONFIG_HOSTLINK)
# the debug link over the air: authenticated requests on UDP 3335 of the radio's DMR IP address, through a bench IP
# gateway, and the detour command (temporary settings that a deadline on the radio reverts; docs/spec/debuglink.md 7).
# A bench diagnostic, off by default and in every release (needs DEBUGLINK and DMR_IP_GATEWAY)
CONFIG_DEBUGLINK_DMRIP ?= n
# every task's least free stack in the debug link's tasks view: the kernel's task create / delete trace hooks keep a
# table of the tasks (core/app/task_stack.c, docs/spec/debuglink.md 3.7; needs DEBUGLINK). About 0.6 KB
CONFIG_TASK_STACKS ?= $(CONFIG_DEBUGLINK)
# Per-task cycle counters for bench profiling (needs DEBUGLINK)
CONFIG_TASK_CPU ?= n
# peek and poke on the debug link: memory and register reads, and, armed with a key, writes and pin changes
# (docs/spec/debuglink.md 3.24; needs DEBUGLINK or a second SoC's debug link server). About 1 KB
CONFIG_DEBUG_MEM ?= $(CONFIG_DEBUGLINK)
# the open-firmware CPS protocol shim on the host port, so qdmr and the open-firmware CPS can read and write the
# codeplug (docs/spec/open-firmware-cps.md; needs HOSTLINK)
CONFIG_CPS_OPENFW ?= $(CONFIG_HOSTLINK)
# the fast codeplug protocol on the debug link's framing: blank blocks skipped, CRC-32 compare so only changed blocks
# move, LZ4 both ways, staged writes with a power-cut safe commit (docs/spec/cps-fast.md; needs CPS_OPENFW, and
# DEBUGLINK or STUB_ENTRY, whose own listener carries it without the debug link)
CONFIG_CPS_FAST ?= $(if $(filter y,$(CONFIG_CPS_OPENFW)),$(if $(filter y,$(CONFIG_DEBUGLINK) $(CONFIG_STUB_ENTRY)),y,n),n)
# the diagnostics page
CONFIG_DIAG ?= y
# bench diagnostics, never for a release: the audio path probe (debug link command 0x10: the audio chip's registers and
# the PCM stream's levels, with DEBUGLINK and DMR; a board without an audio tap answers unavailable), raw air interface
# sessions (debug link, with P25, NXDN or YSF; docs/spec/debuglink.md), Settings > Advanced > Backlight tests (raw PWM
# duty, brightness and rate, on a radio with a display; docs/testing/backlight-curve.md) and P25 test patterns
# (with P25 and the settings menu; docs/spec/p25.md). Untranslated
CONFIG_BENCH_DIAG ?= n
# 16x32 font, only useful on 240 px and wider displays
CONFIG_FONT_XL ?= n
# anti-aliased fonts from 6x12 up (JetBrains Mono Bold, 2 bits a pixel) instead of the bitmap ones: smooth text on color
# panels. About 5 KB more flash, 12 KB more with FONT_XL; a mono panel draws them as plain ink and gains nothing.
# On a 4 bpp color panel the edge grays share the 16 palette entries with the screen's colors: some font sizes or colors
# can be slightly harder to read (docs/spec/ui.md 5)
CONFIG_FONT_AA ?= n
# larger text on 240 px and wider color panels: lists, labels and the status strip in a 9x18 font instead of 8x16
# (12% larger, 24 characters a line on a 240 px panel instead of 27). About 3 KB more flash (needs FONT_AA)
CONFIG_FONT_BIG ?= n
# Spanish on the radio (Settings > Display > Language; core/ui/lang/es.po, docs/dev/translating.md). About 28 KB with
# the lookup and the accented letters of every font (7.5 KB), which the first language brings; each further one adds
# its text only (about 17 KB)
CONFIG_LANG_ES ?= y
# Italian on the radio (core/ui/lang/it.po): off by default, listed dimmed; the web flasher offers it to Italian
# browsers. About 17 KB with Spanish on
CONFIG_LANG_IT ?= n
# French on the radio (core/ui/lang/fr.po): off by default, listed dimmed; the web flasher offers it to French
# browsers. About 15.5 KB with Spanish on
CONFIG_LANG_FR ?= n
# Portuguese on the radio (core/ui/lang/pt.po): off by default, listed dimmed; the web flasher offers it to Portuguese
# browsers
CONFIG_LANG_PT ?= n
# Chinese on the radio (core/ui/lang/zh.po): the Latin fonts have no glyph for it, so it brings a 16x16 CJK font of the
# characters its catalog uses (core/ui/cjk_font_data.c, built by tools/cjkfont.py) and text the text layer decodes.
# Off by default: about 27 KB of glyphs and 17 KB of text. Each radio with another display font needs its glyphs checked
# against that font's height (docs/dev/translating.md)
CONFIG_LANG_ZH ?= n
# the language the radio starts in, until the user picks one in Settings > Display > Language: one switch per language,
# at most one on (with more, the first listed wins), off = English. Needs that language's switch. No flash cost
CONFIG_LANG_DEFAULT_ES ?= n
CONFIG_LANG_DEFAULT_IT ?= n
CONFIG_LANG_DEFAULT_FR ?= n
CONFIG_LANG_DEFAULT_PT ?= n
CONFIG_LANG_DEFAULT_ZH ?= n
# color screen settings: theme, highlight color, filled status bar (off: the dark theme only; for radios whose only
# screen is monochrome)
CONFIG_UI_COLOR ?= y
# the Settings menu on the radio (off: settings keep their stored values and are set with qdmr; docs/spec/ui.md)
CONFIG_UI_SETTINGS ?= y
# channel / zone scan, VFO band scan, dual watch, nuisance delete (docs/spec/radio-features.md)
CONFIG_SCAN ?= y
# the dual watch screens: two channels on Home, which one PTT uses and which one a call came in on; the radio core's
# dual watch across zones and with the VFO, PTT on the selected channel (needs SCAN; docs/ux/dual-watch.md)
CONFIG_DUAL_WATCH ?= $(CONFIG_SCAN)
# key assignment: Settings > Keys and the codeplug's quick-key slots say what the board's programmable keys do
# (core/input/keyassign.c, docs/spec/ui.md 3.1)
CONFIG_KEY_ASSIGN ?= y
# the hub's Channels list: every codeplug channel by number, and a channel's settings (read only; core/ui/ui_menus.c,
# docs/spec/ui.md 2)
CONFIG_CHANNEL_LIST ?= y
# editing a channel on the radio, New channel from current settings, keypad text entry (docs/spec/ui.md 2.1): with
# the Channels list
CONFIG_CHANNEL_EDIT ?= $(CONFIG_CHANNEL_LIST)
# the zone editor in a zone's list: add, move, copy here, remove channels; rename, copy, delete zones (docs/spec/ui.md
# 2.2): with the channel editor
CONFIG_ZONE_EDIT ?= $(CONFIG_CHANNEL_EDIT)
# the contact editor: a new contact from Find, a call's actions or a typed number, its name, ID, type and timeslot
# (docs/spec/ui.md 2.4): with the channel editor (its text entry) and DMR
CONFIG_CONTACT_EDIT ?= $(if $(and $(filter y,$(CONFIG_CHANNEL_EDIT)),$(filter y,$(CONFIG_DMR))),y,n)
# beeps and alert tones as PCM through the speaker (needs the board's PCM audio, which some radios have only with DMR)
CONFIG_BEEP ?= y
# signaling tones: Settings > Signaling tones, a chain of up to ten tones for the start of a transmission, its end and a
# reception's end, on the speaker, on air or both, in DMR and FM (docs/spec/radio-features.md 4.3; needs BEEP)
CONFIG_SIG_TONES ?= $(CONFIG_BEEP)
# FM transmit tones: roger beep and the 1750 Hz repeater access burst (needs FM)
CONFIG_FM_TX_TONES ?= $(CONFIG_FM)
# DTMF transmit: keypad digits send touch tones while PTT is held on FM (needs FM; docs/spec/radio-features.md 3.7)
CONFIG_DTMF ?= $(CONFIG_FM)
# FM VOX: voice-operated transmit from the microphone level (needs FM; unverified on the bench)
CONFIG_VOX ?= $(CONFIG_FM)
# reference oscillator trim: Settings > Advanced > Freq trim moves receive and transmit together (needs the board's
# hal_radio_t.ref_trim; docs/spec/radio-features.md 6.1)
CONFIG_REF_TRIM ?= y
# a speaker the radio has besides the one in its body: Settings > Sound > Hand mic speaker turns it on beside it
# (needs the board's hal_radio_t.speaker_select; docs/spec/radio-features.md 4.2a)
CONFIG_SPEAKER_SELECT ?= y
# vibration alerts on the board's motor (hal_power_t.vibrate) for messages, call alerts, private calls and emergencies,
# Settings > Sound > Vibrate (core/radio/vibe.c, docs/spec/radio-features.md 4.1). On for radios with a motor (their
# config.mk); a board without one shows the setting dimmed
CONFIG_VIBRATE ?= n
# over-temperature monitor: a warning at 65 C, and at 80 C the transmitter stops and the radio switches off (or parks
# where it can't), from the MCU's die temperature (board_t.temp's TEMP_KIND_MCU sensor; core/radio/thermal.c,
# docs/spec/radio-features.md 5.8). A board without that sensor lists it in BOARD_NOT_WRITTEN
CONFIG_THERMAL ?= y
# Bluetooth: the radio's Bluetooth module on a UART as one service (drivers/bluetooth, board.bt, core/bt; docs/spec/
# bluetooth.md): pairing, the paired list, PTT and keys of a PTT button, a speaker mic or a headset, and Settings >
# Connections > Bluetooth. On for radios with such a module (their config.mk)
CONFIG_BT ?= n
# its hands-free audio: received audio to a headset or headphones, a headset's microphone on PTT (the module's audio
# commands and the board's audio path, bluetooth.md 5; needs BT)
CONFIG_BT_AUDIO ?= $(CONFIG_BT)
# the host link over Bluetooth: a phone or computer paired over the module's serial link gets the same host link as the
# USB cable (debug link, CPS, KISS TNC, PPP; bluetooth.md 6). Anyone paired gets every debug link command but STUB:
# off by default (needs BT and HOSTLINK). About 3 KB RAM
CONFIG_BT_HOSTLINK ?= n
# FOTA updates (core/fota, docs/spec/fota.md): a new image or a delta from the running one, sent over any host link port
# (the debug link's FOTA command: USB, UART, Bluetooth), staged in the radio's spare flash and installed by the first
# stage at the next start, with a way back when the new image never confirms. Needs DEBUGLINK and a staging area and
# BL2 for the radio (board.mk BOARD_FOTA_AREA). About 9 KB flash, 2.5 KB RAM, the BL2's page
CONFIG_FOTA ?= n
# its development path: images without a signature are taken too (else only images signed with the project's key).
# Anyone who can reach the debug link can then install any image: custom builds only (needs FOTA)
CONFIG_FOTA_UNSIGNED ?= n
# the BT01 speaker microphone over Bluetooth: its link, PTT and keys (drivers/accessory/bt01.h, bluetooth.md 8; needs
# BT). About 20 bytes of RAM
CONFIG_BT01 ?= $(CONFIG_BT)
# the GPS receiver: the board's module driver and its NMEA parsing (drivers/gps, platform/*/gps*, CAP_GPS). Off, the
# radio has no GPS: DMR_GPS, LRRP and APRS send the fixed position when one is set (core/position), else none. Off
# where the radio has none
CONFIG_GPS ?= y
# air band AM receive: FM channels and the VFO in 108-137 MHz are received in AM, receive only, on radios whose
# receiver does AM (CAP_AM_RX; needs FM; docs/spec/airband-and-broadcast.md). Off where the receiver can't
CONFIG_AM_RX ?= $(CONFIG_FM)
# broadcast FM receive: FM channels and the VFO in the broadcast receiver's range play on that second receiver
# chip, receive only (board.bcast, CAP_BCAST_FM; docs/spec/airband-and-broadcast.md). Off where there is none
CONFIG_BCAST_FM ?= y
# receive past the band table: a range in board.bands (rx_ext_count) that receives only while Settings > Advanced says
# so, off by default, never transmit (docs/spec/radio-features.md). Off where the chip documents give no range
CONFIG_RX_EXT ?= y
# runtime RAM-monitor entry: command 0x1A on the host port loads the host's flash-access stub into free RAM and jumps
# to it without a power cycle, so updates need no key combo at power-on (the web flasher, stub/stubtool.py, rfoundry;
# core/stubentry, docs/spec/stub-entry.md). Its own feature: with the debug link off it answers on its own small
# listener (PING, VERSION, STUB). Needs HOSTLINK (the task that owns the port) and a platform with
# hal_system_t.enter_stub: the HR_C7000, and the STM32F4 with an 8 KB staging buffer (docs/spec/stub-stm32f4.md). On
# wherever the host link is; a board leaves it off in its config.mk only for a stated reason
CONFIG_STUB_ENTRY ?= $(CONFIG_HOSTLINK)
# the crash log: a CPU fault, a task stack overflow, running out of heap or a failed assertion keeps a record (registers,
# fault status, task, stack words) where a reset doesn't clear it and restarts the radio; the next start shows it
# (core/crash, docs/spec/crash-log.md). Off: a crash stops the radio until a power cycle, as before. Needs nothing else
CONFIG_CRASH_LOG ?= y
# the crash log's screen: Settings > Advanced > Crash log, the record's summary and Clear (needs CRASH_LOG). Off, the
# debug link still shows the record
CONFIG_CRASH_SCREEN ?= $(CONFIG_CRASH_LOG)
# the support info: About shows where the build came from and the radio's hardware identity (chips and their versions
# where a model has several), and hashes the firmware image so a host can tell one of our images from another; the
# debug link's SUPPORT command gives the same to the web site's support download (core/support,
# docs/spec/support-info.md). Read only when asked, never at start-up. Needs nothing else
CONFIG_SUPPORT_INFO ?= y
# the fault trace: a CPU fault prints its registers on the host UART, three framed lines a second apart, before the
# restart (core/crash/crash_trace.c, tools/rfoundry_fault_trace.py; docs/spec/crash-log.md 2.3). Only where the host port is
# a UART the fault handler can drive polled: the HR_C7000 radios (the STM32 radios' config.mk turn it off: USB only).
# Off: straight to the record and the restart. Needs nothing else
CONFIG_FAULT_TRACE ?= y
# the core's storage (settings, codeplug) on SPI NAND: the NOR-like 4 KB sector layer over the board's own block range
# (drivers/flash/nand_sectors, docs/spec/nand-sectors.md). On in the config.mk of radios whose data flash is SPI NAND
# (docs/feature-matrix.md); off, such a radio runs on the default settings and stores nothing. Radios with SPI NOR don't use it
CONFIG_NAND_STORAGE ?= n

## CONFIG_APRS's default: FM, where one of its backends can be on. A CONFIG_DMR=n build of a radio whose AFSK is off
## (APRS_AFSK in BOARD_NOT_WRITTEN or BOARD_UNSUPPORTED, or CONFIG_APRS_AFSK=n) has none, so APRS is off there instead
## of stopping the build. $(value) reads APRS_AFSK's setting as written, without expanding its default (which depends on
## APRS); that setting must be a plain y or n. ci.sh's registry step resolves every board with DMR or FM off
# APRS (core/aprs, docs/spec/aprs.md): our position sent by the beacon triggers, its settings and its page. It sends
# over DMR with DMR (LRRP or UDT reports to a gateway ID, core/aprs/aprs_dmr.c, with the DMR data service) and on FM
# through APRS_AFSK below, and needs one of the two. Transmit stays off until the user turns it on
CONFIG_APRS ?= $(if $(and $(filter y,$(CONFIG_FM)),$(or $(filter-out n,$(value CONFIG_APRS_AFSK)),$(filter y,$(CONFIG_DMR)))),y,n)
# APRS on FM: position, status and message packets as AX.25 / 1200 baud AFSK through board.afsk, a KISS TNC on the host
# port (needs APRS and FM). Off, APRS goes over DMR only and nothing of AX.25 is built
CONFIG_APRS_AFSK ?= $(if $(and $(filter y,$(CONFIG_APRS)),$(filter y,$(CONFIG_FM))),y,n)
# APRS receive: the AFSK demodulator, station list, messages to us, digipeater (needs APRS_AFSK; useful only on boards
# whose board.afsk can sample received audio)
CONFIG_APRS_RX ?= $(CONFIG_APRS_AFSK)
# APRS iGate rules, RF <-> APRS-IS through the host helper tools/aprs_gate.py (needs APRS_RX and HOSTLINK)
CONFIG_APRS_IGATE ?= $(if $(and $(filter y,$(CONFIG_APRS_RX)),$(filter y,$(CONFIG_HOSTLINK))),y,n)
# P25 Phase 1 conventional (core/p25, docs/spec/p25.md): the one switch for everything P25 needs. It brings the air
# interface (core/air: the framer, the soft modem, the shared FEC, and the board's provider behind board.air), the
# engine and the P25 channel mode, the full-rate voice decoder and the MBE core it sits on (core/mbe). A board without
# an air interface provider (board.air) lists it in BOARD_NOT_WRITTEN. Needs DMR: its talk groups are the codeplug's
# contacts and RX group lists
CONFIG_P25 ?= $(CONFIG_DMR)
# NXDN conventional voice (core/nxdn, docs/spec/nxdn.md): 4800 and 9600 bit/s frames, the call layer and its engine
# on the air interface, and the NXDN channel mode. Voice frames go to and from the vocoder the board already hosts for
# DMR, through the DMR voice path; nothing of the vocoder is in it. Needs DMR
CONFIG_NXDN ?= $(CONFIG_DMR)
CONFIG_NXDN_SCRAMBLER ?= $(CONFIG_NXDN)
# M17 conventional (core/m17, docs/spec/m17.md): stream, packet and BERT on the air interface, the engine and the M17
# channel mode. Off by default on every board (opt-in: CONFIG_M17=y); the sub-switches below follow it. Needs DMR (the
# vocoder path and the pool). A board whose receive path is not written lists it in BOARD_NOT_WRITTEN
CONFIG_M17 ?= n
CONFIG_M17_PACKET ?= $(CONFIG_M17)
CONFIG_M17_VOICE ?= n
# M17 contacts: a contact that is an M17 station (a name and a callsign) in the contact list, and the Talk to picker
# built on them (core/m17/m17_contact.c, docs/spec/m17-codeplug.md 5). Needs M17. Off, the picker is the six fixed rows;
# M17 contacts in the codeplug are kept and never listed. The contact editor's M17 type also needs CONTACT_EDIT
CONFIG_M17_CONTACTS ?= $(CONFIG_M17)
# Reserve the full codec workspace in static RAM for the experimental bench.
CONFIG_M17_STATIC_CODEC ?= n
# YSF (C4FM) voice, DN and VW (core/ysf, docs/spec/ysf.md): frames, the call layer and its engine on the air
# interface, and the YSF channel mode. DN's voice goes to and from the vocoder the board already hosts for DMR, through
# the DMR voice path, as NXDN's does; VW's through the full-rate codec (core/mbe, core/imbe), P25's too and on with
# either. Needs DMR
CONFIG_YSF ?= $(CONFIG_DMR)
# Derived, never set by hand (a command line or a board's config.mk that sets one stops the build): AIR the air
# interface, on with any air-framed mode (P25, NXDN, YSF, M17); IMBE the full-rate voice codec and its voice path, with P25 or YSF (VW); MBE2400 the 2400
# bit/s MBE voice codec (core/mbe/mbe2400*, docs/spec/mbe-2400.md), compatible with D-STAR's voice frames, with the
# first mode that uses it (none yet; the host tests build it); MBE the MBE core, with IMBE, MBE2400 or M17 voice
$(foreach f,AIR IMBE MBE2400 MBE SYNTH_LOCK,$(if $(filter-out undefined,$(origin CONFIG_$(f))),$(error CONFIG_$(f) is derived \
	from CONFIG_P25, CONFIG_NXDN, CONFIG_YSF, CONFIG_M17 and CONFIG_M17_VOICE ($(origin CONFIG_$(f))): set those instead)))
CONFIG_AIR := $(if $(filter y,$(CONFIG_P25) $(CONFIG_NXDN) $(CONFIG_YSF) $(CONFIG_M17)),y,n)
# A board with no PCM path from the MCU to its speaker (BOARD_NO_PCM := y in its config.mk) has nothing to play the
# codec's audio on: P25 and YSF VW receive and show calls there, without the codec. Unless its DMR modem carries the
# microphone and the speaker as PCM (BOARD_MODEM_PCM := y, hal_dmr_modem_t.pcm_start): P25 and VW voice run on that
CONFIG_IMBE := $(if $(filter y,$(BOARD_NO_PCM)),$(if $(filter y,$(BOARD_MODEM_PCM)),$(if $(filter y,$(CONFIG_P25) $(CONFIG_YSF)),y,n),n),$(if $(filter y,$(CONFIG_P25) $(CONFIG_YSF)),y,n))
CONFIG_MBE2400 := n
CONFIG_MBE := $(if $(filter y,$(CONFIG_IMBE) $(CONFIG_MBE2400) $(CONFIG_M17_VOICE)),y,n)
# the soft modem's adaptive receive options (air_profile_t.rx_opts, docs/spec/air-interface.md 6.3): an equalizer and
# a CTCSS / DCS remover a mode's profile may ask for, in memory the mode's engine lends. On with YSF, the mode that
# asks for them (needs an air-framed mode, and SUBTONE for the tone and code lists: without it YSF runs without them)
CONFIG_AIR_RX_ADAPT ?= $(if $(filter y,$(CONFIG_SUBTONE)),$(CONFIG_YSF),n)
# The synthesizer lock watch (radio_status_t.unlocked, docs/spec/radio-features.md 6.2.1): on with RX_EXT on a board whose
# RF driver reports lock (BOARD_SYNTH_LOCK := y in its config.mk), where the extended ranges reach the synthesizer's edges
CONFIG_SYNTH_LOCK := $(if $(filter y,$(BOARD_SYNTH_LOCK)),$(CONFIG_RX_EXT),n)
ifneq ($(BOARD_SYNTH_LOCK),y)
BOARD_UNSUPPORTED += SYNTH_LOCK	# the RF driver reports no lock (BOARD_SYNTH_LOCK)
endif
# P25 trunked: the codec of its systems and channels (docs/spec/p25-codeplug.md 3), a control channel decoded and voice
# channel grants followed, and where the system allows it registration, voice requests and transmit on the grant
# (core/p25/p25_follow.c, docs/spec/p25-trunking.md). Needs P25
CONFIG_P25_TRUNK ?= $(CONFIG_P25)
# P25 Phase 2 (TDMA) receive: the outbound voice channel's bursts, its MAC signaling and voice decoded for one of its
# two slots (core/p25/p25p2*.c, docs/spec/p25-phase2.md), where the follower takes a grant on such a carrier. Needs
# P25_TRUNK and DMR (the voice is the DMR vocoder's)
CONFIG_P25_PHASE2 ?= $(CONFIG_P25_TRUNK)
# the GPS status screen: satellites on a sky plot and signal bars, fix quality, grid locator (core/position/nmea_sky.c,
# core/ui/ui_gps.c, docs/spec/position.md 3). Needs GPS; off, Tools > Position is a page of text
CONFIG_GPS_SKY ?= $(CONFIG_GPS)

FEATURES := USB_SERIAL_REQUEST FM SUBTONE DMR DMR_PRIVACY DMR_AES DMR_GPS DMR_SMS DMR_TMS DMR_ARS DMR_LRRP DMR_EMERGENCY DMR_ROAMING DMR_TRUNK DMR_TRUNK_TX DMR_TRUNK_SUPL DMR_TRUNK_GW VOICE_CAPTURE DMR_IP_GATEWAY ZONE_SHARE DMR_UDP_COMPRESS NET_TCP NET_KISS NET_HTTP NET_WEBCTL NET_RIGCTL NET_APRSIS NET_USRP MDNS TFTP TFTP_IDDB IDDB_COMPACT DMR_CONTROL_STATION SNMP SFR TASK_STACKS TASK_CPU \
	USB HOSTLINK USB_NETWORK NET_PPP HOTSPOT HOTSPOT_SPLIT DEBUGLINK DEBUGLINK_DMRIP DEBUG_MEM CPS_OPENFW CPS_FAST VFO DIAG BENCH_DIAG FONT_XL FONT_AA FONT_BIG LANG_ES LANG_IT LANG_FR LANG_PT LANG_ZH LANG_DEFAULT_ES LANG_DEFAULT_IT LANG_DEFAULT_FR LANG_DEFAULT_PT LANG_DEFAULT_ZH UI_COLOR UI_SETTINGS SCAN DUAL_WATCH BEEP SIG_TONES FM_TX_TONES DTMF \
	RX_EXT VOX REF_TRIM SPEAKER_SELECT VIBRATE THERMAL BT BT_AUDIO BT_HOSTLINK FOTA FOTA_UNSIGNED BT01 GPS STUB_ENTRY NAND_STORAGE CRASH_LOG CRASH_SCREEN SUPPORT_INFO FAULT_TRACE AM_RX BCAST_FM APRS APRS_AFSK APRS_RX APRS_IGATE GPS_SKY SATELLITE_TLE KEY_ASSIGN CHANNEL_LIST CHANNEL_EDIT ZONE_EDIT CONTACT_EDIT P25 P25_TRUNK P25_PHASE2 NXDN NXDN_SCRAMBLER YSF AIR_RX_ADAPT M17 M17_PACKET M17_VOICE M17_CONTACTS M17_STATIC_CODEC

# The panel's width in pixels: the display class the board's board.toml names (hardware.gallery = "160x128", the width
# first). Empty when it names none, which counts as a narrow panel
PANEL_W := $(shell sed -n 's/^gallery = "\([0-9][0-9]*\)x.*/\1/p' boards/$(BOARD)/board.toml 2>/dev/null)
# The 9x18 font is drawn only in the 220 px and wider display class (core/ui/ui_screens.c), so a narrower panel can't
# use FONT_BIG: ci's maximal configuration leaves it off and the feature matrix shows it unsupported, with no line in
# the board's config.mk (tools/boards.py reads this reason too)
ifneq ($(shell test "0$(PANEL_W)" -ge 220 && echo y),y)
BOARD_UNSUPPORTED += FONT_BIG	# the 9x18 font is drawn only on panels 220 px and wider
endif

# The radio's hardware facts, from its board.toml [hardware] (docs/dev/board-registry.md): a display (display = "none"
# says it has none), a transmitter (power = "receive only" says it has none), and a second SoC: part_of without
# variant_of, a processor inside another radio, which powers it up and down
HW_DISPLAY := $(if $(shell sed -n '/^\[hardware\]/,/^\[/s/^display = "none.*/x/p' boards/$(BOARD)/board.toml 2>/dev/null),n,y)
HW_TX := $(if $(shell sed -n '/^\[hardware\]/,/^\[/s/^power = "receive only".*/x/p' boards/$(BOARD)/board.toml 2>/dev/null),n,y)
HW_SECOND_SOC := $(if $(shell sed -n 's/^part_of = .*/x/p' boards/$(BOARD)/board.toml 2>/dev/null),$(if $(shell sed -n \
	's/^variant_of = .*/x/p' boards/$(BOARD)/board.toml 2>/dev/null),n,y),n)
# The features, and the parts of other features (below), that the hardware rules out, each with its reason
# (tools/boards.py reads these)
ifeq ($(HW_TX),n)
BOARD_UNSUPPORTED += DMR_SIGNALING	# no transmitter: a call alert can't be sent nor a radio check answered
endif
# a radio without the crash log's screen (no display) has nowhere to send the report from
ifneq ($(HW_TX)$(filter CRASH_SCREEN,$(BOARD_UNSUPPORTED)),y)
BOARD_UNSUPPORTED += CRASH_REPORT	# no transmitter to send the report, or no crash log screen to send it from
endif
ifeq ($(HW_DISPLAY)$(HW_TX),nn)
BOARD_UNSUPPORTED += DMR_TALKER_ALIAS	# no display to show the caller's alias and no transmitter to send ours
endif
ifeq ($(HW_DISPLAY),n)
BOARD_UNSUPPORTED += BACKLIGHT_TEST	# no display: no backlight to measure
BOARD_UNSUPPORTED += SATELLITE_TLE	# no display: a satellite can't be picked and a pass can't be shown
endif
ifeq ($(HW_SECOND_SOC),y)
BOARD_UNSUPPORTED += BATTERY_SAVE	# the radio this is part of powers its receiver up and down
endif

# Satellite TLE storage and tracking (docs/spec/satellite.md); needs DEBUGLINK and a display. Full and amateur builds
# use 12 KB of update staging
CONFIG_SATELLITE_TLE ?= $(if $(and $(filter y,$(CONFIG_DEBUGLINK)),$(filter y,$(HW_DISPLAY))),y,n)

# Dependencies
feature_on = $(filter y,$(CONFIG_$(1)))
ifneq ($(call feature_on,SUBTONE),)
  ifeq ($(call feature_on,FM),)
    $(error CONFIG_SUBTONE=y needs CONFIG_FM=y)
  endif
endif
$(foreach f,IDDB_COMPACT VOICE_CAPTURE DMR_PRIVACY DMR_GPS DMR_SMS DMR_ARS DMR_LRRP DMR_EMERGENCY DMR_ROAMING DMR_TRUNK DMR_IP_GATEWAY ZONE_SHARE DMR_UDP_COMPRESS NET_TCP NET_KISS NET_HTTP NET_RIGCTL NET_APRSIS NET_USRP MDNS TFTP SFR HOTSPOT,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,DMR),,x)),$(error CONFIG_$(f)=y needs CONFIG_DMR=y)))
$(if $(and $(call feature_on,LANG_DEFAULT_ES),$(if $(call feature_on,LANG_ES),,x)),$(error CONFIG_LANG_DEFAULT_ES=y needs CONFIG_LANG_ES=y))
$(if $(and $(call feature_on,LANG_DEFAULT_IT),$(if $(call feature_on,LANG_IT),,x)),$(error CONFIG_LANG_DEFAULT_IT=y needs CONFIG_LANG_IT=y))
$(if $(and $(call feature_on,LANG_DEFAULT_FR),$(if $(call feature_on,LANG_FR),,x)),$(error CONFIG_LANG_DEFAULT_FR=y needs CONFIG_LANG_FR=y))
$(if $(and $(call feature_on,LANG_DEFAULT_PT),$(if $(call feature_on,LANG_PT),,x)),$(error CONFIG_LANG_DEFAULT_PT=y needs CONFIG_LANG_PT=y))
$(if $(and $(call feature_on,LANG_DEFAULT_ZH),$(if $(call feature_on,LANG_ZH),,x)),$(error CONFIG_LANG_DEFAULT_ZH=y needs CONFIG_LANG_ZH=y))
$(if $(and $(call feature_on,DMR_AES),$(if $(call feature_on,DMR_PRIVACY),,x)),$(error CONFIG_DMR_AES=y needs CONFIG_DMR_PRIVACY=y))
$(foreach f,DMR_TRUNK_TX,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,DMR_TRUNK),,x)),$(error CONFIG_$(f)=y needs CONFIG_DMR_TRUNK=y)))
$(foreach f,DMR_TRUNK_SUPL DMR_TRUNK_GW,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,DMR_TRUNK_TX),,x)),$(error CONFIG_$(f)=y needs CONFIG_DMR_TRUNK_TX=y)))
ifneq ($(call feature_on,CHANNEL_EDIT),)
  ifeq ($(call feature_on,CHANNEL_LIST),)
    $(error CONFIG_CHANNEL_EDIT=y needs CONFIG_CHANNEL_LIST=y)
  endif
endif
ifneq ($(call feature_on,ZONE_EDIT),)
  ifeq ($(call feature_on,CHANNEL_EDIT),)
    $(error CONFIG_ZONE_EDIT=y needs CONFIG_CHANNEL_EDIT=y)
  endif
endif
ifneq ($(call feature_on,CONTACT_EDIT),)
  ifeq ($(and $(call feature_on,CHANNEL_EDIT),$(call feature_on,DMR)),)
    $(error CONFIG_CONTACT_EDIT=y needs CONFIG_CHANNEL_EDIT=y and CONFIG_DMR=y)
  endif
endif
ifneq ($(call feature_on,DUAL_WATCH),)
  ifeq ($(call feature_on,SCAN),)
    $(error CONFIG_DUAL_WATCH=y needs CONFIG_SCAN=y)
  endif
endif
ifneq ($(call feature_on,FONT_BIG),)
  ifeq ($(call feature_on,FONT_AA),)
    $(error CONFIG_FONT_BIG=y needs CONFIG_FONT_AA=y)
  endif
endif
ifneq ($(call feature_on,HOTSPOT),)
  ifeq ($(call feature_on,HOSTLINK),)
    $(error CONFIG_HOTSPOT=y needs CONFIG_HOSTLINK=y)
  endif
endif
ifneq ($(call feature_on,HOTSPOT_SPLIT),)
  ifeq ($(call feature_on,HOTSPOT),)
    $(error CONFIG_HOTSPOT_SPLIT=y needs CONFIG_HOTSPOT=y)
  endif
endif
$(if $(and $(call feature_on,NXDN_SCRAMBLER),$(if $(call feature_on,NXDN),,x)),$(error CONFIG_NXDN_SCRAMBLER=y needs CONFIG_NXDN=y))
$(if $(and $(call feature_on,P25_TRUNK),$(if $(call feature_on,P25),,x)),$(error CONFIG_P25_TRUNK=y needs CONFIG_P25=y))
$(if $(and $(call feature_on,P25_PHASE2),$(if $(and $(call feature_on,P25_TRUNK),$(call feature_on,DMR)),,x)),$(error CONFIG_P25_PHASE2=y needs CONFIG_P25_TRUNK=y and CONFIG_DMR=y))
$(if $(and $(call feature_on,P25),$(if $(call feature_on,DMR),,x)),$(error CONFIG_P25=y needs CONFIG_DMR=y (its talk groups are the codeplug's contacts)))
$(if $(and $(call feature_on,NXDN),$(if $(call feature_on,DMR),,x)),$(error CONFIG_NXDN=y needs CONFIG_DMR=y (its voice is the DMR vocoder's)))
$(if $(and $(call feature_on,M17_PACKET),$(if $(call feature_on,M17),,x)),$(error CONFIG_M17_PACKET=y needs CONFIG_M17=y))
$(if $(and $(call feature_on,M17_VOICE),$(if $(call feature_on,M17),,x)),$(error CONFIG_M17_VOICE=y needs CONFIG_M17=y))
$(if $(and $(call feature_on,M17_CONTACTS),$(if $(call feature_on,M17),,x)),$(error CONFIG_M17_CONTACTS=y needs CONFIG_M17=y))
$(if $(and $(call feature_on,M17_STATIC_CODEC),$(if $(call feature_on,M17_VOICE),,x)),$(error CONFIG_M17_STATIC_CODEC=y needs CONFIG_M17_VOICE=y))
$(if $(and $(call feature_on,M17),$(if $(call feature_on,DMR),,x)),$(error CONFIG_M17=y needs CONFIG_DMR=y (its voice is the DMR vocoder's)))
$(if $(and $(call feature_on,YSF),$(if $(call feature_on,DMR),,x)),$(error CONFIG_YSF=y needs CONFIG_DMR=y (its voice is the DMR vocoder's)))
$(if $(and $(call feature_on,AIR_RX_ADAPT),$(if $(call feature_on,AIR),,x)),$(error CONFIG_AIR_RX_ADAPT=y needs CONFIG_P25=y, CONFIG_NXDN=y or CONFIG_YSF=y (an air-framed mode)))
$(if $(and $(call feature_on,AIR_RX_ADAPT),$(if $(call feature_on,SUBTONE),,x)),$(error CONFIG_AIR_RX_ADAPT=y needs CONFIG_SUBTONE=y (the standard tone and code lists, core/radio/tones.c)))
ifneq ($(call feature_on,DEBUGLINK),)
  ifeq ($(call feature_on,HOSTLINK),)
    $(error CONFIG_DEBUGLINK=y needs CONFIG_HOSTLINK=y)
  endif
endif
ifneq ($(call feature_on,SATELLITE_TLE),)
  ifeq ($(call feature_on,DEBUGLINK),)
    $(error CONFIG_SATELLITE_TLE=y needs CONFIG_DEBUGLINK=y)
  endif
endif
ifneq ($(call feature_on,TASK_STACKS),)
  ifeq ($(call feature_on,DEBUGLINK),)
    $(error CONFIG_TASK_STACKS=y needs CONFIG_DEBUGLINK=y)
  endif
endif
$(if $(and $(call feature_on,TASK_CPU),$(if $(call feature_on,DEBUGLINK),,x)),$(error CONFIG_TASK_CPU=y needs CONFIG_DEBUGLINK=y))
ifneq ($(call feature_on,CPS_OPENFW),)
  ifeq ($(call feature_on,HOSTLINK),)
    $(error CONFIG_CPS_OPENFW=y needs CONFIG_HOSTLINK=y)
  endif
endif
ifneq ($(call feature_on,CPS_FAST),)
  ifeq ($(call feature_on,CPS_OPENFW),)
    $(error CONFIG_CPS_FAST=y needs CONFIG_CPS_OPENFW=y)
  endif
  ifeq ($(call feature_on,DEBUGLINK)$(call feature_on,STUB_ENTRY),)
    $(error CONFIG_CPS_FAST=y needs CONFIG_DEBUGLINK=y or CONFIG_STUB_ENTRY=y)
  endif
endif
ifneq ($(call feature_on,USB_NETWORK),)
  ifeq ($(call feature_on,USB)$(call feature_on,HOSTLINK),yy)
  else
    $(error CONFIG_USB_NETWORK=y needs CONFIG_USB=y and CONFIG_HOSTLINK=y)
  endif
endif
ifneq ($(call feature_on,DMR_IP_GATEWAY),)
  ifeq ($(call feature_on,USB_NETWORK)$(call feature_on,NET_PPP),)
    $(error CONFIG_DMR_IP_GATEWAY=y needs CONFIG_USB_NETWORK=y or CONFIG_NET_PPP=y)
  endif
endif
ifneq ($(call feature_on,NET_PPP),)
  ifeq ($(call feature_on,HOSTLINK)$(call feature_on,DMR_IP_GATEWAY),yy)
  else
    $(error CONFIG_NET_PPP=y needs CONFIG_HOSTLINK=y and CONFIG_DMR_IP_GATEWAY=y)
  endif
endif
ifneq ($(call feature_on,NET_TCP),)
  ifeq ($(call feature_on,DMR_IP_GATEWAY),)
    $(error CONFIG_NET_TCP=y needs CONFIG_DMR_IP_GATEWAY=y)
  endif
endif
$(foreach f,USB_SERIAL_REQUEST,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,USB_NETWORK),,x)),$(error CONFIG_$(f)=y needs CONFIG_USB_NETWORK=y)))
$(foreach f,NET_WEBCTL,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,NET_HTTP),,x)),$(error CONFIG_$(f)=y needs CONFIG_NET_HTTP=y)))
$(foreach f,NET_HTTP NET_RIGCTL,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,NET_TCP),,x)),$(error CONFIG_$(f)=y needs CONFIG_NET_TCP=y)))
$(foreach f,NET_KISS NET_APRSIS,$(if $(call feature_on,$(f)),$(if $(and $(call feature_on,NET_TCP),$(call feature_on,APRS_AFSK)),,$(error CONFIG_$(f)=y needs CONFIG_NET_TCP=y and CONFIG_APRS_AFSK=y))))
$(foreach f,MDNS TFTP NET_USRP,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,DMR_IP_GATEWAY),,x)),$(error CONFIG_$(f)=y needs CONFIG_DMR_IP_GATEWAY=y)))
$(foreach f,TFTP_IDDB,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,TFTP),,x)),$(error CONFIG_$(f)=y needs CONFIG_TFTP=y)))
ifneq ($(call feature_on,DMR_TMS),)
  ifeq ($(call feature_on,DMR_SMS),)
    $(error CONFIG_DMR_TMS=y needs CONFIG_DMR_SMS=y)
  endif
endif
ifneq ($(call feature_on,DMR_CONTROL_STATION),)
  ifeq ($(call feature_on,DMR_IP_GATEWAY),)
    $(error CONFIG_DMR_CONTROL_STATION=y needs CONFIG_DMR_IP_GATEWAY=y)
  endif
endif
ifneq ($(call feature_on,SNMP),)
  ifeq ($(call feature_on,DMR_IP_GATEWAY),)
    $(error CONFIG_SNMP=y needs CONFIG_DMR_IP_GATEWAY=y)
  endif
endif
ifneq ($(call feature_on,BT_AUDIO),)
  ifeq ($(call feature_on,BT),)
    $(error CONFIG_BT_AUDIO=y needs CONFIG_BT=y)
  endif
endif
ifneq ($(call feature_on,BT01),)
  ifeq ($(call feature_on,BT),)
    $(error CONFIG_BT01=y needs CONFIG_BT=y)
  endif
endif
ifneq ($(call feature_on,BT_HOSTLINK),)
  ifneq ($(call feature_on,BT)$(call feature_on,HOSTLINK),yy)
    $(error CONFIG_BT_HOSTLINK=y needs CONFIG_BT=y and CONFIG_HOSTLINK=y)
  endif
endif
# FOTA needs the radio's staging area and BL2 (board.mk BOARD_FOTA_AREA, BOARD_FOTA_SIZE, BOOT_STAGE)
ifeq ($(BOARD_FOTA_AREA),)
BOARD_NOT_WRITTEN += FOTA	# no staging area and BL2 for this radio yet
BOARD_NOT_WRITTEN += FOTA_UNSIGNED	# needs FOTA (above)
endif
ifneq ($(call feature_on,FOTA),)
  ifeq ($(BOARD_FOTA_AREA),)
    $(error CONFIG_FOTA=y needs the radio's staging area (board.mk BOARD_FOTA_AREA), which boards/$(BOARD) lacks)
  endif
  ifeq ($(call feature_on,DEBUGLINK),)
    $(error CONFIG_FOTA=y needs CONFIG_DEBUGLINK=y)
  endif
endif
ifneq ($(call feature_on,FOTA_UNSIGNED),)
  ifeq ($(call feature_on,FOTA),)
    $(error CONFIG_FOTA_UNSIGNED=y needs CONFIG_FOTA=y)
  endif
endif
ifneq ($(call feature_on,DEBUGLINK_DMRIP),)
  ifneq ($(call feature_on,DEBUGLINK)$(call feature_on,DMR_IP_GATEWAY),yy)
    $(error CONFIG_DEBUGLINK_DMRIP=y needs CONFIG_DEBUGLINK=y and CONFIG_DMR_IP_GATEWAY=y)
  endif
endif
ifneq ($(call feature_on,SIG_TONES),)
  ifeq ($(call feature_on,BEEP),)
    $(error CONFIG_SIG_TONES=y needs CONFIG_BEEP=y)
  endif
endif
$(foreach f,FM_TX_TONES DTMF VOX AM_RX APRS_AFSK,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,FM),,x)),$(error CONFIG_$(f)=y needs CONFIG_FM=y)))
ifneq ($(call feature_on,STUB_ENTRY),)
  ifeq ($(call feature_on,HOSTLINK),)
    $(error CONFIG_STUB_ENTRY=y needs CONFIG_HOSTLINK=y)
  endif
endif
ifneq ($(call feature_on,CRASH_SCREEN),)
  ifeq ($(call feature_on,CRASH_LOG),)
    $(error CONFIG_CRASH_SCREEN=y needs CONFIG_CRASH_LOG=y)
  endif
endif
$(foreach f,APRS_AFSK,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,APRS),,x)),$(error CONFIG_$(f)=y needs CONFIG_APRS=y)))
ifneq ($(call feature_on,APRS),)
  ifeq ($(call feature_on,APRS_AFSK)$(call feature_on,DMR),)
    $(error CONFIG_APRS=y needs CONFIG_APRS_AFSK=y (with FM) or CONFIG_DMR=y (APRS over DMR))
  endif
endif
ifneq ($(call feature_on,APRS_RX),)
  ifeq ($(call feature_on,APRS_AFSK),)
    $(error CONFIG_APRS_RX=y needs CONFIG_APRS_AFSK=y)
  endif
endif
ifneq ($(call feature_on,APRS_IGATE),)
  ifeq ($(and $(call feature_on,APRS_RX),$(call feature_on,HOSTLINK)),)
    $(error CONFIG_APRS_IGATE=y needs CONFIG_APRS_RX=y and CONFIG_HOSTLINK=y)
  endif
endif
ifneq ($(call feature_on,GPS_SKY),)
  ifeq ($(call feature_on,GPS),)
    $(error CONFIG_GPS_SKY=y needs CONFIG_GPS=y)
  endif
endif
ifeq ($(call feature_on,FM)$(call feature_on,DMR),)
  $(error at least one of CONFIG_FM and CONFIG_DMR must be y)
endif

# Parts of other features, no longer switches: each is built with its parent, except where the hardware rules it out
# (BOARD_UNSUPPORTED above). A board, variant or command line that still sets one stops the build, which would
# otherwise build the part against its parent
$(foreach f,DMR_TALKER_ALIAS DMR_SIGNALING BATTERY_SAVE CRASH_REPORT AUDIO_PROBE AIR_RAW BACKLIGHT_TEST,$(if \
	$(filter-out undefined,$(origin CONFIG_$(f))),$(error CONFIG_$(f) is part of another feature now, no longer a \
	switch (docs/build-config.md))))
part_on = $(if $(filter $(1),$(BOARD_UNSUPPORTED)),,y)
# talker alias decode (shown on the display) and our radio name sent (docs/spec/dmr-voice.md 3), with DMR
CONFIG_DMR_TALKER_ALIAS := $(if $(and $(call feature_on,DMR),$(call part_on,DMR_TALKER_ALIAS)),y,n)
# CSBK signaling: call alert and radio check, answered and sent, with DMR
CONFIG_DMR_SIGNALING := $(if $(and $(call feature_on,DMR),$(call part_on,DMR_SIGNALING)),y,n)
# receiver battery saving: FM receiver duty cycling while idle, with FM
CONFIG_BATTERY_SAVE := $(if $(and $(call feature_on,FM),$(call part_on,BATTERY_SAVE)),y,n)
# the crash report: the crash log's record, packed (76-124 bytes), as one UDP datagram over DMR packet data to a
# codeplug contact, from the Crash log screen or after the restart (off / ask / automatic; docs/spec/crash-log.md 5),
# with the crash screen and DMR
CONFIG_CRASH_REPORT := $(if $(and $(call feature_on,CRASH_SCREEN),$(call feature_on,DMR),$(call part_on,CRASH_REPORT)),y,n)
# the bench diagnostics' parts (BENCH_DIAG above)
CONFIG_AUDIO_PROBE := $(if $(and $(call feature_on,BENCH_DIAG),$(call feature_on,DEBUGLINK),$(call feature_on,DMR)),y,n)
CONFIG_AIR_RAW := $(if $(and $(call feature_on,BENCH_DIAG),$(call feature_on,DEBUGLINK),$(call feature_on,AIR)),y,n)
CONFIG_BACKLIGHT_TEST := $(if $(and $(call feature_on,BENCH_DIAG),$(call part_on,BACKLIGHT_TEST)),y,n)

# Derived: the shared packet data / CSBK code is built when any data feature is on (the emergency alarm is a CSBK)
CONFIG_DMR_DATA_CORE := $(if $(strip $(foreach f,DMR_SMS DMR_ARS DMR_LRRP DMR_SIGNALING DMR_EMERGENCY DMR_IP_GATEWAY ZONE_SHARE CRASH_REPORT,$(call feature_on,$(f)))$(and $(call feature_on,APRS),$(call feature_on,DMR))),y,n)

# Derived: the position service (core/position) is built for the GPS and for everything that reports our position
CONFIG_POSITION := $(if $(strip $(foreach f,GPS APRS DMR_LRRP DMR_GPS YSF,$(call feature_on,$(f)))),y,n)

FEATURE_DEFS := $(foreach f,$(FEATURES) DMR_TALKER_ALIAS DMR_SIGNALING BATTERY_SAVE CRASH_REPORT AUDIO_PROBE AIR_RAW BACKLIGHT_TEST DMR_DATA_CORE POSITION AIR IMBE MBE SYNTH_LOCK,-DCONFIG_$(f)=$(if $(call feature_on,$(f)),1,0))

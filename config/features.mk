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
## go first. Bench diagnostics (AUDIO_PROBE) stay off.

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
# talker alias decode and TX of our radio name (needs DMR)
CONFIG_DMR_TALKER_ALIAS ?= $(CONFIG_DMR)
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
# CSBK signaling: call alert, radio check (needs DMR)
CONFIG_DMR_SIGNALING ?= $(CONFIG_DMR)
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
# the status server's static files (core/net/http_assets) stored gzip compressed at build time and served with
# Content-Encoding: gzip; off: stored and served as they are (needs NET_HTTP; tools/gen_http_assets.py)
CONFIG_NET_HTTP_GZIP ?= $(CONFIG_NET_HTTP)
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
# single frequency repeater (needs DMR): the MMDVM hotspot's SFR mode (core/hotspot/hotspotSfr.c, core/dmr/sfrRunner.c)
# and the standalone repeater and user roles of a channel (core/radio/radio_sfr.c, docs/spec/sfr.md 4)
CONFIG_SFR ?= $(CONFIG_DMR)
# SFR user receive mode "dual-path RX": a voice frame whose FEC failed is taken from the other copy (needs SFR)
CONFIG_SFR_DUALPATH_RX ?= $(CONFIG_SFR)
# the standalone SFR repeater's periodic CW ID: its callsign in Morse, in FM on the channel (needs SFR)
CONFIG_SFR_CWID ?= $(CONFIG_SFR)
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
# VFO: tune a frequency by hand (off: programmed channels only)
CONFIG_VFO ?= y
# analog FM VFO (needs VFO and FM)
CONFIG_VFO_FM ?= $(if $(and $(filter y,$(CONFIG_VFO)),$(filter y,$(CONFIG_FM))),y,n)
# digital DMR VFO: color code, timeslot and talk target typed in, the Mode tile switches it FM / DMR (needs VFO and DMR)
CONFIG_VFO_DMR ?= $(if $(and $(filter y,$(CONFIG_VFO)),$(filter y,$(CONFIG_DMR))),y,n)
# the debug link: framed commands on the host port for bench automation (docs/spec/debuglink.md; needs HOSTLINK)
CONFIG_DEBUGLINK ?= $(CONFIG_HOSTLINK)
# the debug link over the air: authenticated requests on UDP 3335 of the radio's DMR IP address, through a bench IP
# gateway, and the detour command (temporary settings that a deadline on the radio reverts; docs/spec/debuglink.md 7).
# A bench diagnostic, off by default and in every release (needs DEBUGLINK and DMR_IP_GATEWAY)
CONFIG_DEBUGLINK_DMRIP ?= n
# every task's least free stack in the debug link's tasks view: the kernel's task create / delete trace hooks keep a
# table of the tasks (core/app/task_stack.c, docs/spec/debuglink.md 3.7; needs DEBUGLINK). About 0.6 KB
CONFIG_TASK_STACKS ?= $(CONFIG_DEBUGLINK)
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
# Settings > Advanced > Backlight tests: a bench tool that sets the backlight's raw PWM duty, brightness and rate by
# hand, to measure a radio's backlight drive (docs/testing/backlight-curve.md). Untranslated; off in every release
CONFIG_BACKLIGHT_TEST ?= n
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
# Czech: the letters with a caron or a ring are drawn from the ASCII letter and lines (core/ui/font.h)
CONFIG_LANG_CS ?= n
# Chinese on the radio (core/ui/lang/zh.po): the Latin fonts have no glyph for it, so it brings a 16x16 CJK font of the
# characters its catalog uses (core/ui/cjk_font_data.c, built by tools/cjkfont.py) and text the text layer decodes.
# Off by default: about 27 KB of glyphs and 17 KB of text. Each radio with another display font needs its glyphs checked
# against that font's height (docs/dev/translating.md)
CONFIG_LANG_ZH ?= n
# the CJK glyph table for Chinese channel names and text: built with CONFIG_LANG_ZH, but a board too small to show
# Chinese (docs/build-config.md) turns it off and keeps the translated menus (it draws boxes for any Chinese). Needs
# CONFIG_LANG_ZH (the radio's font has no glyph for the characters otherwise)
CONFIG_CJK_GLYPHS ?= $(CONFIG_LANG_ZH)
# the language the radio starts in, until the user picks one in Settings > Display > Language: one switch per language,
# at most one on (with more, the first listed wins), off = English. Needs that language's switch. No flash cost
CONFIG_LANG_DEFAULT_ES ?= n
CONFIG_LANG_DEFAULT_IT ?= n
CONFIG_LANG_DEFAULT_FR ?= n
CONFIG_LANG_DEFAULT_CS ?= n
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
# the volume bar over the screen when a knob the MCU reads turns (docs/spec/radio-features.md 4.2)
CONFIG_VOLUME_BAR ?= y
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
# receiver battery saving: FM receiver duty cycling while idle (needs FM)
CONFIG_BATTERY_SAVE ?= $(CONFIG_FM)
# vibration alerts on the board's motor (hal_power_t.vibrate) for messages, call alerts, private calls and emergencies,
# Settings > Sound > Vibrate (core/radio/vibe.c, docs/spec/radio-features.md 4.1). On for radios with a motor (their
# config.mk); a board without one shows the setting dimmed
CONFIG_VIBRATE ?= n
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
# D-STAR DV (core/dstar, core/radio/radio_dstar.c, docs/spec/dstar-modem.md): the GMSK modem, the DV framing and the
# radio core's D-STAR channels on a board's flat FM audio taps; its voice is the 2400 bit/s MBE codec (MBE2400, which
# it turns on). Off by default: a board whose glue runs it turns it on in its config.mk where it fits (one board so
# far, without the IP gateway; feature matrix). Needs FM and MBE2400
CONFIG_DSTAR ?= n
# D-STAR's transmit side: the voice encoder, the header and the modulator (about 6 KB). A board without a flat FM transmit
# path never sends, so its config.mk turns it off
CONFIG_DSTAR_TX ?= $(CONFIG_DSTAR)
# A raw 2-level AIR transmitter in place of flat TX samples. Bench builds opt in until it is measured.
CONFIG_DSTAR_AIR_TX ?= n
# audio path probe: debug link command 0x10 to read / write the audio chip's registers and watch the PCM stream's
# levels, for the USB audio feasibility tests on the bench (docs/spec/hardware-dm1701.md 21.3; needs DEBUGLINK and DMR, whose
# PCM stream it borrows). A diagnostic, never for a release
CONFIG_AUDIO_PROBE ?= n
# runtime RAM-monitor entry: command 0x1A on the host port loads the host's flash-access stub into free RAM and jumps
# to it without a power cycle, so updates need no key combo at power-on (the web flasher, stub/stubtool.py, rfoundry;
# core/stubentry, docs/spec/stub-entry.md). Its own feature: with the debug link off it answers on its own small
# listener (PING, VERSION, STUB). Needs HOSTLINK (the task that owns the port) and a platform with
# hal_system_t.enter_stub: the HR_C7000, and the STM32F4 and the K22F with an 8 KB staging buffer
# (docs/spec/stub-stm32f4.md, stub-k22f.md). On wherever the host link is; a board leaves it off in its config.mk only
# for a stated reason
CONFIG_STUB_ENTRY ?= $(CONFIG_HOSTLINK)
# the crash log: a CPU fault, a task stack overflow, running out of heap or a failed assertion keeps a record (registers,
# fault status, task, stack words) where a reset doesn't clear it and restarts the radio; the next start shows it
# (core/crash, docs/spec/crash-log.md). Off: a crash stops the radio until a power cycle, as before. Needs nothing else
CONFIG_CRASH_LOG ?= y
# the crash log's screen: Settings > Advanced > Crash log, the record's summary and Clear (needs CRASH_LOG). Off, the
# debug link still shows the record
CONFIG_CRASH_SCREEN ?= $(CONFIG_CRASH_LOG)
# the crash report: the crash log's record, packed (76-124 bytes), as one UDP datagram over DMR packet data to a
# codeplug contact, from the Crash log screen or after the restart (off / ask / automatic; docs/spec/crash-log.md 5)
# (needs CRASH_SCREEN and DMR)
CONFIG_CRASH_REPORT ?= $(if $(and $(filter y,$(CONFIG_CRASH_SCREEN)),$(filter y,$(CONFIG_DMR))),y,n)
# the hardware watchdog: started in main(), fed by the idle task, so a hang or a starved system of a few seconds resets
# the chip (the IWDG on the STM32F4, the SoC's watchdog on the HR_C7000; docs/spec/watchdog.md). With the debug link it
# also has a bench test (command 0x1D). Off: no watchdog runs, as before. Needs nothing else
CONFIG_WATCHDOG ?= y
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

# APRS (core/aprs, docs/spec/aprs.md): our position sent by the beacon triggers, its settings and its page. The engine
# only: it sends through the two backends below, and needs at least one. Transmit stays off until the user turns it on
CONFIG_APRS ?= $(CONFIG_FM)
# APRS on FM: position, status and message packets as AX.25 / 1200 baud AFSK through board.afsk, a KISS TNC on the host
# port (needs APRS and FM). Off, APRS goes over DMR only and nothing of AX.25 is built
CONFIG_APRS_AFSK ?= $(if $(and $(filter y,$(CONFIG_APRS)),$(filter y,$(CONFIG_FM))),y,n)
# APRS over DMR: positions as LRRP or UDT reports to a gateway ID (core/aprs/aprs_dmr.c; needs APRS and DMR). It builds
# the DMR data service by itself
CONFIG_APRS_DMR ?= $(if $(and $(filter y,$(CONFIG_APRS)),$(filter y,$(CONFIG_DMR))),y,n)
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
# YSF (C4FM) DN voice (core/ysf, docs/spec/ysf.md): frames, the call layer and its engine on the air
# interface, and the YSF channel mode. Voice frames go to and from the vocoder the board already hosts for DMR, through
# the DMR voice path, as NXDN's do. Needs DMR
CONFIG_YSF ?= $(CONFIG_DMR)
# YSF VW (full-rate) voice received, decoded in software by the full-rate decoder P25 uses (docs/spec/ysf.md 5.5). Off
# until its on-air pass; needs YSF, about 10 KB of flash, 3.5 KB of RAM and a quarter to half of a 48 MHz core
CONFIG_YSF_VW ?= n
# WIRES-X room favorites kept in the radio settings; needs YSF.
CONFIG_YSF_FAVORITES ?= n
# Derived, never set by hand (a command line or a board's config.mk that sets one stops the build): AIR the air
# interface, on with any air-framed mode (P25, NXDN, YSF); IMBE the full-rate voice decoder, with P25 and YSF_VW; MBE2400 the
# 2400 bit/s MBE voice codec (core/mbe/mbe2400*, docs/spec/mbe-2400.md), compatible with D-STAR's voice frames, with
# DSTAR; MBE the MBE core, with IMBE or MBE2400
$(foreach f,AIR IMBE MBE2400 MBE,$(if $(filter-out undefined,$(origin CONFIG_$(f))),$(error CONFIG_$(f) is derived \
	from the air mode switches ($(origin CONFIG_$(f))): set those instead)))
CONFIG_AIR := $(if $(filter y,$(CONFIG_P25) $(CONFIG_NXDN) $(CONFIG_YSF) $(CONFIG_DSTAR_AIR_TX)),y,n)
CONFIG_IMBE := $(if $(filter y,$(CONFIG_P25) $(CONFIG_YSF_VW)),y,n)
CONFIG_MBE2400 := $(CONFIG_DSTAR)
CONFIG_MBE := $(if $(filter y,$(CONFIG_IMBE) $(CONFIG_MBE2400)),y,n)
# diagnostics: debug link commands that open an air interface session and move raw symbols, for bench tests (needs an
# air-framed mode such as P25, NXDN or YSF, and DEBUGLINK; docs/spec/debuglink.md)
CONFIG_AIR_RAW ?= n
# the soft modem's adaptive receive options (air_profile_t.rx_opts, docs/spec/air-interface.md 6.1): an equalizer and
# a CTCSS / DCS remover a mode's profile may ask for, in memory the mode's engine lends. On with YSF, the mode that
# asks for them (needs an air-framed mode, and SUBTONE for the tone and code lists: without it YSF runs without them)
CONFIG_AIR_RX_ADAPT ?= $(if $(filter y,$(CONFIG_SUBTONE)),$(CONFIG_YSF),n)
# P25 trunked: the codec of its systems and channels (docs/spec/p25-codeplug.md 3), a control channel decoded and voice
# channel grants followed, and where the system allows it registration, voice requests and transmit on the grant
# (core/p25/p25_follow.c, docs/spec/p25-trunking.md). Needs P25
CONFIG_P25_TRUNK ?= $(CONFIG_P25)
# the GPS status screen: satellites on a sky plot and signal bars, fix quality, grid locator (core/position/nmea_sky.c,
# core/ui/ui_gps.c, docs/spec/position.md 3). Needs GPS; off, Tools > Position is a page of text
CONFIG_GPS_SKY ?= $(CONFIG_GPS)

# Satellite TLE storage and tracking (docs/spec/satellite.md); needs DEBUGLINK. Full and amateur builds use 12 KB of
# update staging
CONFIG_SATELLITE_TLE ?= $(if $(filter y,$(CONFIG_DEBUGLINK)),y,n)


FEATURES := USB_SERIAL_REQUEST FM SUBTONE DMR DMR_PRIVACY DMR_AES DMR_TALKER_ALIAS DMR_GPS DMR_SMS DMR_TMS DMR_ARS DMR_LRRP DMR_SIGNALING DMR_EMERGENCY DMR_ROAMING DMR_TRUNK DMR_TRUNK_TX DMR_TRUNK_SUPL DMR_TRUNK_GW VOICE_CAPTURE DMR_IP_GATEWAY ZONE_SHARE DMR_UDP_COMPRESS NET_TCP NET_KISS NET_HTTP NET_HTTP_GZIP NET_WEBCTL NET_RIGCTL NET_APRSIS NET_USRP MDNS TFTP TFTP_IDDB IDDB_COMPACT DMR_CONTROL_STATION SNMP SFR SFR_DUALPATH_RX SFR_CWID TASK_STACKS \
	USB HOSTLINK USB_NETWORK NET_PPP HOTSPOT HOTSPOT_SPLIT DEBUGLINK DEBUGLINK_DMRIP DEBUG_MEM CPS_OPENFW CPS_FAST VFO VFO_FM VFO_DMR DIAG BACKLIGHT_TEST FONT_XL FONT_AA FONT_BIG LANG_ES LANG_IT LANG_FR LANG_CS LANG_ZH CJK_GLYPHS LANG_DEFAULT_ES LANG_DEFAULT_IT LANG_DEFAULT_FR LANG_DEFAULT_CS LANG_DEFAULT_ZH UI_COLOR UI_SETTINGS SCAN DUAL_WATCH BEEP SIG_TONES FM_TX_TONES DTMF \
	RX_EXT VOX REF_TRIM BATTERY_SAVE VIBRATE GPS AUDIO_PROBE STUB_ENTRY NAND_STORAGE CRASH_LOG CRASH_SCREEN CRASH_REPORT WATCHDOG SUPPORT_INFO FAULT_TRACE AM_RX BCAST_FM APRS APRS_AFSK APRS_DMR APRS_RX APRS_IGATE GPS_SKY SATELLITE_TLE KEY_ASSIGN CHANNEL_LIST CHANNEL_EDIT ZONE_EDIT CONTACT_EDIT VOLUME_BAR P25 P25_TRUNK NXDN NXDN_SCRAMBLER YSF YSF_VW YSF_FAVORITES AIR_RX_ADAPT DSTAR DSTAR_TX DSTAR_AIR_TX AIR_RAW

# The panel's width in pixels: the display class the board's board.toml names (hardware.gallery = "160x128", the width
# first). Empty when it names none, which counts as a narrow panel
PANEL_W := $(shell sed -n 's/^gallery = "\([0-9][0-9]*\)x.*/\1/p' boards/$(BOARD)/board.toml 2>/dev/null)
# The 9x18 font is drawn only in the 220 px and wider display class (core/ui/ui_screens.c), so a narrower panel can't
# use FONT_BIG: ci's maximal configuration leaves it off and the feature matrix shows it unsupported, with no line in
# the board's config.mk (tools/boards.py reads this reason too)
ifneq ($(shell test "0$(PANEL_W)" -ge 220 && echo y),y)
BOARD_UNSUPPORTED += FONT_BIG	# the 9x18 font is drawn only on panels 220 px and wider
endif

# Dependencies
feature_on = $(filter y,$(CONFIG_$(1)))
ifneq ($(call feature_on,SUBTONE),)
  ifeq ($(call feature_on,FM),)
    $(error CONFIG_SUBTONE=y needs CONFIG_FM=y)
  endif
endif
$(foreach f,IDDB_COMPACT VOICE_CAPTURE DMR_PRIVACY DMR_TALKER_ALIAS DMR_GPS DMR_SMS DMR_ARS DMR_LRRP DMR_SIGNALING DMR_EMERGENCY DMR_ROAMING DMR_TRUNK DMR_IP_GATEWAY ZONE_SHARE DMR_UDP_COMPRESS NET_TCP NET_KISS NET_HTTP NET_HTTP_GZIP NET_RIGCTL NET_APRSIS NET_USRP MDNS TFTP SFR HOTSPOT APRS_DMR,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,DMR),,x)),$(error CONFIG_$(f)=y needs CONFIG_DMR=y)))
$(if $(and $(call feature_on,LANG_DEFAULT_ES),$(if $(call feature_on,LANG_ES),,x)),$(error CONFIG_LANG_DEFAULT_ES=y needs CONFIG_LANG_ES=y))
$(if $(and $(call feature_on,LANG_DEFAULT_IT),$(if $(call feature_on,LANG_IT),,x)),$(error CONFIG_LANG_DEFAULT_IT=y needs CONFIG_LANG_IT=y))
$(if $(and $(call feature_on,LANG_DEFAULT_FR),$(if $(call feature_on,LANG_FR),,x)),$(error CONFIG_LANG_DEFAULT_FR=y needs CONFIG_LANG_FR=y))
$(if $(and $(call feature_on,LANG_DEFAULT_CS),$(if $(call feature_on,LANG_CS),,x)),$(error CONFIG_LANG_DEFAULT_CS=y needs CONFIG_LANG_CS=y))
$(if $(and $(call feature_on,LANG_DEFAULT_ZH),$(if $(call feature_on,LANG_ZH),,x)),$(error CONFIG_LANG_DEFAULT_ZH=y needs CONFIG_LANG_ZH=y))
$(if $(and $(call feature_on,DMR_AES),$(if $(call feature_on,DMR_PRIVACY),,x)),$(error CONFIG_DMR_AES=y needs CONFIG_DMR_PRIVACY=y))
$(if $(and $(call feature_on,CJK_GLYPHS),$(if $(call feature_on,LANG_ZH),,x)),$(error CONFIG_CJK_GLYPHS=y needs CONFIG_LANG_ZH=y))
$(foreach f,SFR_DUALPATH_RX SFR_CWID,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,SFR),,x)),$(error CONFIG_$(f)=y needs CONFIG_SFR=y)))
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
ifneq ($(call feature_on,DSTAR),)
  ifeq ($(call feature_on,FM),)
    $(error CONFIG_DSTAR=y needs CONFIG_FM=y)
  endif
  ifeq ($(call feature_on,MBE2400),)
    $(error CONFIG_DSTAR=y needs CONFIG_MBE2400=y)
  endif
endif
$(if $(and $(call feature_on,DSTAR_TX),$(if $(call feature_on,DSTAR),,x)),$(error CONFIG_DSTAR_TX=y needs CONFIG_DSTAR=y))
$(if $(and $(call feature_on,DSTAR_AIR_TX),$(if $(call feature_on,DSTAR_TX),,x)),$(error CONFIG_DSTAR_AIR_TX=y needs CONFIG_DSTAR_TX=y))
$(if $(and $(call feature_on,DSTAR_AIR_TX),$(if $(call feature_on,DMR),,x)),$(error CONFIG_DSTAR_AIR_TX=y needs CONFIG_DMR=y (it uses the modem's digital path)))
ifneq ($(call feature_on,HOTSPOT_SPLIT),)
  ifeq ($(call feature_on,HOTSPOT),)
    $(error CONFIG_HOTSPOT_SPLIT=y needs CONFIG_HOTSPOT=y)
  endif
endif
$(if $(and $(call feature_on,NXDN_SCRAMBLER),$(if $(call feature_on,NXDN),,x)),$(error CONFIG_NXDN_SCRAMBLER=y needs CONFIG_NXDN=y))
$(if $(and $(call feature_on,AIR_RAW),$(if $(call feature_on,AIR),,x)),$(error CONFIG_AIR_RAW=y needs an air-framed mode))
$(if $(and $(call feature_on,P25_TRUNK),$(if $(call feature_on,P25),,x)),$(error CONFIG_P25_TRUNK=y needs CONFIG_P25=y))
$(if $(and $(call feature_on,P25),$(if $(call feature_on,DMR),,x)),$(error CONFIG_P25=y needs CONFIG_DMR=y (its talk groups are the codeplug's contacts)))
$(if $(and $(call feature_on,NXDN),$(if $(call feature_on,DMR),,x)),$(error CONFIG_NXDN=y needs CONFIG_DMR=y (its voice is the DMR vocoder's)))
$(if $(and $(call feature_on,YSF_VW),$(if $(call feature_on,YSF),,x)),$(error CONFIG_YSF_VW=y needs CONFIG_YSF=y (its voice at full rate)))
$(if $(and $(call feature_on,YSF_FAVORITES),$(if $(call feature_on,YSF),,x)),$(error CONFIG_YSF_FAVORITES=y needs CONFIG_YSF=y))
$(if $(and $(call feature_on,YSF),$(if $(call feature_on,DMR),,x)),$(error CONFIG_YSF=y needs CONFIG_DMR=y (its voice is the DMR vocoder's)))
$(if $(and $(call feature_on,AIR_RAW),$(if $(call feature_on,DEBUGLINK),,x)),$(error CONFIG_AIR_RAW=y needs CONFIG_DEBUGLINK=y))
$(if $(and $(call feature_on,AIR_RX_ADAPT),$(if $(call feature_on,AIR),,x)),$(error CONFIG_AIR_RX_ADAPT=y needs an air-framed mode))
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
$(foreach f,NET_HTTP_GZIP NET_WEBCTL,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,NET_HTTP),,x)),$(error CONFIG_$(f)=y needs CONFIG_NET_HTTP=y)))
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
ifneq ($(call feature_on,DEBUGLINK_DMRIP),)
  ifneq ($(call feature_on,DEBUGLINK)$(call feature_on,DMR_IP_GATEWAY),yy)
    $(error CONFIG_DEBUGLINK_DMRIP=y needs CONFIG_DEBUGLINK=y and CONFIG_DMR_IP_GATEWAY=y)
  endif
endif
ifneq ($(call feature_on,VFO_FM),)
  ifeq ($(call feature_on,VFO),)
    $(error CONFIG_VFO_FM=y needs CONFIG_VFO=y)
  endif
  ifeq ($(call feature_on,FM),)
    $(error CONFIG_VFO_FM=y needs CONFIG_FM=y)
  endif
endif
ifneq ($(call feature_on,VFO_DMR),)
  ifeq ($(call feature_on,VFO),)
    $(error CONFIG_VFO_DMR=y needs CONFIG_VFO=y)
  endif
  ifeq ($(call feature_on,DMR),)
    $(error CONFIG_VFO_DMR=y needs CONFIG_DMR=y)
  endif
endif
ifneq ($(call feature_on,SIG_TONES),)
  ifeq ($(call feature_on,BEEP),)
    $(error CONFIG_SIG_TONES=y needs CONFIG_BEEP=y)
  endif
endif
$(foreach f,FM_TX_TONES DTMF VOX BATTERY_SAVE AM_RX APRS_AFSK,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,FM),,x)),$(error CONFIG_$(f)=y needs CONFIG_FM=y)))
ifneq ($(call feature_on,AUDIO_PROBE),)
  ifeq ($(call feature_on,DEBUGLINK)$(call feature_on,DMR),yy)
  else
    $(error CONFIG_AUDIO_PROBE=y needs CONFIG_DEBUGLINK=y and CONFIG_DMR=y)
  endif
endif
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
ifneq ($(call feature_on,CRASH_REPORT),)
  ifeq ($(call feature_on,CRASH_SCREEN)$(call feature_on,DMR),yy)
  else
    $(error CONFIG_CRASH_REPORT=y needs CONFIG_CRASH_SCREEN=y and CONFIG_DMR=y)
  endif
endif
$(foreach f,APRS_AFSK APRS_DMR,$(if $(and $(call feature_on,$(f)),$(if $(call feature_on,APRS),,x)),$(error CONFIG_$(f)=y needs CONFIG_APRS=y)))
ifneq ($(call feature_on,APRS),)
  ifeq ($(call feature_on,APRS_AFSK)$(call feature_on,APRS_DMR),)
    $(error CONFIG_APRS=y needs CONFIG_APRS_AFSK=y (with FM) or CONFIG_APRS_DMR=y (with DMR))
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

# Derived: the shared packet data / CSBK code is built when any data feature is on (the emergency alarm is a CSBK)
CONFIG_DMR_DATA_CORE := $(if $(strip $(foreach f,DMR_SMS DMR_ARS DMR_LRRP DMR_SIGNALING DMR_EMERGENCY DMR_IP_GATEWAY ZONE_SHARE CRASH_REPORT APRS_DMR,$(call feature_on,$(f)))),y,n)

# Derived: the position service (core/position) is built for the GPS and for everything that reports our position
CONFIG_POSITION := $(if $(strip $(foreach f,GPS APRS DMR_LRRP DMR_GPS,$(call feature_on,$(f)))),y,n)

# The flat FM paths (hal_audio_tap.h AUDIO_TAP_FM_TX_FLAT / AUDIO_TAP_FM_RX_RAW): the board glue every data modem with its
# own waveform shares, built for any of them
CONFIG_FM_FLAT := $(if $(strip $(foreach f,DSTAR,$(call feature_on,$(f)))),y,n)
FEATURE_DEFS := $(foreach f,$(FEATURES) DMR_DATA_CORE POSITION AIR IMBE MBE2400 MBE FM_FLAT,-DCONFIG_$(f)=$(if $(call feature_on,$(f)),1,0))

## Numeric build values (board config.mk sets the defaults; the command line overrides)
# Display safe area in pixels: edges hidden by the bezel or lens. CONFIG_DISPLAY_INSET sets all four
CONFIG_DISPLAY_INSET ?= 0
CONFIG_DISPLAY_INSET_TOP ?= $(CONFIG_DISPLAY_INSET)
CONFIG_DISPLAY_INSET_BOTTOM ?= $(CONFIG_DISPLAY_INSET)
CONFIG_DISPLAY_INSET_LEFT ?= $(CONFIG_DISPLAY_INSET)
CONFIG_DISPLAY_INSET_RIGHT ?= $(CONFIG_DISPLAY_INSET)
# The air queue's buffer in octets (IP gateway and zone sharing, docs/spec/dmr-data.md 12): queued packets take
# their own length plus a 36-octet header. 2048 holds two longest packets (612) with room to spare, a zone's four
# fragments, or about thirteen 120-octet datagrams
CONFIG_DMR_AIR_QUEUE_BYTES ?= 2048
# The gap the data service keeps after our own data transmission before it keys up for another, in ms (0: none;
# docs/spec/dmr-data.md 12.6). A workaround: receivers lost a packet that came in a new transmission right after
# ours ended, cause not yet known; packets to the same destination go in one transmission instead, with no gap
CONFIG_DMR_DATA_TX_GUARD_MS ?= 250
VALUES := DISPLAY_INSET_TOP DISPLAY_INSET_BOTTOM DISPLAY_INSET_LEFT DISPLAY_INSET_RIGHT DMR_AIR_QUEUE_BYTES \
	  DMR_DATA_TX_GUARD_MS
FEATURE_DEFS += $(foreach v,$(VALUES),-DCONFIG_$(v)=$(strip $(CONFIG_$(v))))

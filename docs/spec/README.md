<!-- SPDX-License-Identifier: MIT -->

# Specifications

What the firmware does and what the hardware needs: one page per subsystem, written before the code and kept true to
it. Behavior specs are radio-independent. A radio's own facts (pins, chips, quirks, measurements) are on its pages,
named by the board id: `hardware-<id>.md`, `codec-<id>.md` and, for some, `<id>-migration.md`. The radios and their
chips are in [radios.md](radios.md); which radio has which feature is in [feature-matrix.md](../feature-matrix.md).
Past bugs, one page per subsystem: [gotchas.md](gotchas.md). Contributors read [docs/dev](../dev/README.md) for process.

## Radio features and the user interface

| Spec | Covers |
|---|---|
| [capabilities.md](capabilities.md) | What a radio can do, by area, with the switch and spec behind each |
| [radio-features.md](radio-features.md) | Scan, the FM transmit extras (tones, burst, roger beep), beeps, battery and power management |
| [airband-and-broadcast.md](airband-and-broadcast.md) | Air band AM receive and broadcast FM receive, chosen by the frequency |
| [aprs.md](aprs.md) | APRS on FM and over DMR |
| [position.md](position.md) | The radio's position: sources, settings, who reads it |
| [satellite.md](satellite.md) | PC-managed orbital data, satellite passes and Doppler frequency compensation |
| [ui.md](ui.md) | The user interface as built: screens, keys, the drawing layer ([docs/ux](../ux/) has the design) |

## DMR

| Spec | Covers |
|---|---|
| [dmr-voice.md](dmr-voice.md) | DMR voice calls |
| [dmr-data.md](dmr-data.md) | DMR data services: text messages, ARS, LRRP, call alert, radio check |
| [dmr-callsign-id.md](dmr-callsign-id.md) | The operator's callsign in a CSBK after data and Tier III signaling |
| [zone-share.md](zone-share.md) | Zone and channel sharing over DMR data: the record, fragments, offers, the import |
| [dmr-emergency.md](dmr-emergency.md) | DMR emergency |
| [dmr-roaming.md](dmr-roaming.md) | DMR repeater roaming |
| [dmr-trunking.md](dmr-trunking.md) | DMR Tier III trunking, mobile station |
| [sfr.md](sfr.md) | Single frequency repeater |
| [split-duplex.md](split-duplex.md) | Two radios as one duplex MMDVM modem |

## YSF

| Spec | Covers |
|---|---|
| [ysf.md](ysf.md) | YSF (C4FM) in RadioFoundry: DN calls, the radio core, the radio ID, rooms |
| [ysf-air.md](ysf-air.md) | YSF on the air: every data type (DN, VW, V/D mode 1, data), the standard and what was measured |
| [ysf-app.md](ysf-app.md) | What YSF carries: the voice codecs, positions, Group Monitor, text messages, rooms |

## DMR modem chips

| Spec | Covers |
|---|---|
| [dmr-modem.md](dmr-modem.md) | What any modem driver must do; the `hal_dmr_modem.h` contract; the chips compared |
| [modem-hrc6000.md](modem-hrc6000.md) | HR_C6000 as a DMR modem (also the HR_C5000's base) |
| [hrc6000-registers.md](hrc6000-registers.md) | HR_C6000 register reference |
| [modem-hrc7000.md](modem-hrc7000.md) | HR_C7000 as a DMR modem |
| [pa-keyup.md](pa-keyup.md) | DMR PA key-up per burst from the power cal table |
| [rx2-link.md](rx2-link.md) | The link to a second receiver on another SoC: frames, messages, timing |
| [rf-wx4818n.md](rf-wx4818n.md) | WX4818N-class RF transceiver: bus format, probe, registers, superhet plan |

## Host link and network

| Spec | Covers |
|---|---|
| [debuglink.md](debuglink.md) | The debug link: commands, the view, key injection |
| [cps-protocol.md](cps-protocol.md) | The host port's protocols and how they share it; the CPS protocol |
| [cps-fast.md](cps-fast.md) | The fast codeplug protocol: block sums, LZ4, staged commit |
| [iddb-compact.md](iddb-compact.md) | The compact DMR ID database (format C): dictionary, pages, compatibility |
| [mmdvm-protocol.md](mmdvm-protocol.md) | The MMDVM modem protocol (hotspot mode) |
| [usb-network.md](usb-network.md) | USB network personality, the IP gateway, control station mode |
| [ppp.md](ppp.md) | PPP on the serial host link |
| [tcp-services.md](tcp-services.md) | TCP, HTTP, rigctld, KISS over TCP, APRS-IS |
| [tftp.md](tftp.md) | TFTP codeplug access |
| [mdns.md](mdns.md) | mDNS and DNS-SD |
| [snmp.md](snmp.md) | SNMP agent ([RFOUNDRY-MIB.txt](RFOUNDRY-MIB.txt)) |
| [usb-audio.md](usb-audio.md) | Analog and DMR voice over USB: design |
| [usrp-adpcm.md](usrp-adpcm.md) | USRP ADPCM voice for subscribers and AllStarLink: design |

## Codeplug and storage

| Spec | Covers |
|---|---|
| [open-firmware-cps.md](open-firmware-cps.md) | The open-firmware codeplug format qdmr writes |
| [qdmr-yaml.md](qdmr-yaml.md) | qdmr's YAML codeplug file and how the Codeplug Editor maps it |
| [codeplug-native.md](codeplug-native.md) | The editing model and the native codeplug (draft) |
| [codeplug-settings.md](codeplug-settings.md) | The codeplug settings area: keyed settings the open-firmware layout has no field for (ARS server, IP gateway) |
| [channel-modes.md](channel-modes.md) | Channel modes: how a channel, system, target or key of any digital mode is stored beside the open-firmware record |
| [dmr-trunking-codeplug.md](dmr-trunking-codeplug.md) | DMR Tier III systems and trunked channels in the codeplug |
| [p25-phase2.md](p25-phase2.md) | P25 Phase 2 (TDMA) outbound receive: bursts, codes, scrambling, MAC PDUs, the engine |
| [p25-codeplug.md](p25-codeplug.md) | P25 conventional and trunked channels and systems in the codeplug |
| [ham-trunking.md](ham-trunking.md) | The recommended ham Tier III and P25 trunked systems, and their templates |
| [nxdn-codeplug.md](nxdn-codeplug.md) | NXDN conventional channels in the codeplug |
| [ysf-codeplug.md](ysf-codeplug.md) | YSF (C4FM) channels in the codeplug |
| [settings-store.md](settings-store.md) | Settings store and safe flash writes |
| [flash-parts.md](flash-parts.md) | The one table of the external flash parts every radio accepts, NOR and NAND |
| [nand-sectors.md](nand-sectors.md) | NOR-like 4 KB sectors over NAND, for the settings store on NAND radios |
| [nand-blocks.md](nand-blocks.md) | A large block-mapped device over NAND, for the ID database: copies in address order, 2 bytes of RAM per 128 KB |
| [spi-nand-lut.md](spi-nand-lut.md) | The factory block map over an SPI NAND, for reading factory data |
| [spi-nand-bbt.md](spi-nand-bbt.md) | A per-block bad-block substitution table over an SPI NAND, for reading factory data |

## Codecs

DMR voice needs each radio's own codec; the process is in [docs/dev](../dev/codec.md).

| Spec | Covers |
|---|---|
| [mbe.md](mbe.md) | The MBE voice core: synthesis, analysis and concealment shared by the codecs written here |
| [mbe-2400.md](mbe-2400.md) | The 2400 bit/s MBE codec: quantizer, dequantizer and the 72-bit frame with FEC |
| [codec-placement.md](codec-placement.md) | Where RadioFoundry places the codec on each SoC family, descriptors, slots, codec maps |
| `codec-<id>.md` | One radio's codec: the stock files accepted, their format, the code and table windows, entry points |

## Migrating from stock

Reading a vendor codeplug and moving a radio from the vendor firmware. User steps are in
[docs/user](../user/README.md).

| Spec | Covers |
|---|---|
| [codeplug-stock-tyt.md](codeplug-stock-tyt.md) | The vendor codeplug layout of the TYT-family radios in SPI flash: detection and conversion |
| [codeplug-g77.md](codeplug-g77.md) | The OpenGD77 CPS's codeplug files (`.g77`): the layout the Codeplug Editor reads, and the conversion |
| [codeplug-port.md](codeplug-port.md) | Stock codeplug to RadioFoundry: the clean-up, contacts, CPS write shared by the migration tools |
| `<id>-migration.md` | One radio's flashing and migration procedure, where a migration tool exists |
| `<id>-stock-cps.md` | One radio's vendor programming protocol, for interoperability |
| `<id>-stock-codeplug.md` | One radio's vendor codeplug layout, where it isn't a family's: records and conversion |

## Flashing and updates

| Spec | Covers |
|---|---|
| [stub-entry.md](stub-entry.md) | The stub entry: loading the flashing tools' RAM monitor at run time, with or without the debug link |
| [fota.md](fota.md) | FOTA updates: staging, the transfer engine, deltas, the BL2's install and rollback, the host tool |
| [image-stamp.md](image-stamp.md) | The record an installer fills in the image: a model the radio can't read |
| [stub-stm32f4.md](stub-stm32f4.md) | The STM32F4 flash stub: entry from RadioFoundry, USB, protocol, safety rules, update order |

## Reliability

| Spec | Covers |
|---|---|
| [crash-log.md](crash-log.md) | The crash log: fault capture on each platform, the record kept across the restart, the fault trace, the packed report |
| [watchdog.md](watchdog.md) | The hardware watchdog: the idle task's feed, timeouts, long operations, leaving the application, bench tests |
| [gotchas.md](gotchas.md) | Past bugs and traps: the index of the per-subsystem pages in `gotchas/` |

## Radios

| Spec | Covers |
|---|---|
| [platform-hrc7000.md](platform-hrc7000.md) | HR_C7000 CPU, microphone level, data flash layout and factory serial loader |
| [rf-bk48xx.md](rf-bk48xx.md) | BK48xx register map: the chip ID, accepted chips, bus timing, synthesizer lock |
| [rf-bk4819.md](rf-bk4819.md) | BK4819 set-ups: direct conversion and superhet IF |
| [rf-fd6818.md](rf-fd6818.md) | FD6818 register map, states and roles |
| [rf-bk4829.md](rf-bk4829.md) | BK4829: identity, its set-ups and how they differ from the BK4819's |
| [display-st7789.md](display-st7789.md) | ST7789-class panel reset and i8080 initialization |
| [radios.md](radios.md) | The hardware survey: every radio's chips and the port order |
| `hardware-<id>.md` | One radio: MCU and memory map, pins, chips, keys, display, power, bootloader and image format, calibration |

The bring-up records for each radio are in [docs/testing](../testing/README.md).

<!-- SPDX-License-Identifier: MIT -->

# Gotchas 9: USB and CDC-NCM

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**9.1 STM32 OTG_FS doesn't have the endpoints for ACM + NCM.** Choose serial or network mode (VID 0x1FC9, PID 0x0096 NCM
only, with an IAD) and tunnel the serial protocol over UDP 3334. The MK22 can do a composite (PID 0x0095).

**9.2 macOS waits for NetworkConnection.** macOS only selects the NCM data alternate setting after a NetworkConnection
notification: send speed and connection on configuration, and repeat until the host selects the data interface.

**9.3 Re-enumerate when the link never comes up.** After power on macOS sometimes never configured or never selected the
data interface. Re-enumerate up to 6 times, 3 s apart, also when never configured; stop once the link is up. Root cause
still open (needs a USB capture).

**9.4 NTB parser limit counts NDPs, not datagrams.** macOS packs back-to-back datagrams into one NTB; a loop guard that
counted datagrams dropped everything after the eighth. Guard against NDP chain loops by counting NDPs.

**9.5 macOS treats both ends of a /31 as broadcast.** Plain sends to the radio failed (EACCES without SO_BROADCAST). Use a
/32 host address with an option 121 route to the radio (the host 13.<DMR ID>, the radio 12.<DMR ID>).

**9.6 Start USB after settings load.** The USB mode depends on settings; init USB only after they are read. Use the
user's DMR ID for the host address, not the per-channel / hotspot override.

**9.7 Windows 10 needs MS OS 1.0 descriptors** (string 0xEE "MSFT100", vendor code 0x47, compatible ID WINNCM).

**9.8 UDP broadcasts.** Only forward broadcasts for UDP ports 4000-4099 so a host's own discovery traffic never keys
the radio.

**9.9 STM32 OTG_FS FIFO budget for NCM.** The 0x140-word FIFO RAM needs a split like RX 0x80, TX0 0x30, TX1 0x80 and
0x10 for the notification endpoint; NCM needs two interfaces and the iMACAddress string (MAC from the MCU unique ID).

**9.10 Composite and alternate settings.** The MK22 composite needs device class 0xEF / 0x02 / 0x01 (IAD); NCM's data
interface has an empty alternate 0 and its endpoints only in alternate 1; SET_INTERFACE on the NCM interfaces must be
accepted and GET_INTERFACE must report the current alternate. Code shared between USB
personalities must check that the class handle of the active personality exists (the serial transmit path dereferenced
a NULL CDC handle in network mode).

**9.11 Persisted identifiers are append-only.** Stored IDs (settings bits, menu numbers saved in quick keys, the side key `keyfn_t` values, struct
fields) may only be appended, never renumbered.

**9.12 TinyUSB NCM: call tud_network_recv_renew after every received frame.** The class driver hands over the next
datagram of an NTB only after it. macOS packs several frames into one NTB in a burst (a TCP close and a new connect),
and with one receive NTB the link then went dead both ways for good, re-enumeration included. Also: TinyUSB after
0.21.0 fixes a DWC2 race on the TX FIFO empty interrupt mask (an IN transfer that never completes).

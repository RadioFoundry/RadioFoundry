<!-- SPDX-License-Identifier: MIT -->

# APRS

APRS (Automatic Packet Reporting System) shares your position with other amateur stations and maps such as aprs.fi.
The radio sends APRS two ways:

- **On FM**: as 1200 baud AFSK packets on the APRS frequency of your region. The radio leaves your channel for about
  a second, sends, and comes back.
- **Over DMR**: as a position report to an APRS gateway ID (BrandMeister's 310999 by default; it works from any master, but your own master's MCC plus 999 is recommended, for example 204999). This works on DMR
  channels. BrandMeister forwards Motorola (LRRP) and Hytera position reports to APRS, so keep the default LRRP format
  (not UDT). Other networks have their own ID. To change it, set **APRS Destination (DMR)** on the **Radio** tab of the
  [Codeplug Editor](04-programming.md), or run `aprs set dmr_dst <MCC>999`. A radio set up with an earlier version may
  still have 5057, which BrandMeister no longer takes: the Codeplug Editor warns about it. The position appears on APRS-IS as your callsign with the SSID from your BrandMeister
  profile (aprs.fi may take a minute to show it).

Not every radio does both. Some send only, some can't send APRS on FM yet, and a build can leave APRS out for flash
room. The [Radio reference](23-radios.md) lists them and says where APRS is verified.

## Before you start

- You need an amateur radio license. APRS sends only on amateur frequencies, and the radio refuses others.
- Your callsign is the first word of the radio name (Settings > My radio, or the codeplug's radio name). Without a
  valid callsign nothing is sent, and the APRS page says why.
- Sending is off until you turn it on. "Send position now" works at any time.

## The APRS page

Press **OK**, **6** (Tools), **8** (APRS). The top of the page shows your callsign, the APRS
frequency, your position and its source, and when the next beacon goes out. If the radio can't send, it says why.

| Row | What it does |
|---|---|
| Send position now | One position at once |
| Automatic beacons | On: positions go out by themselves (see Triggers) |
| Frequency | Your region: N America 144.390, Europe 144.800, Australia 145.175, New Zealand 144.575, Japan 144.660, China 144.640 MHz, or Custom. Press OK to step through them. After China, the radio asks for a custom frequency: type the digits (145570 for 145.570 MHz) and press OK. Press OK without typing to keep the custom frequency you set before. Back takes back a digit, then cancels. You can also set the frequency in the Codeplug Editor's APRS table (TX MHz); the radio takes the new frequency at start-up and whenever a codeplug is written. The first time the radio reads a codeplug frequency, after installing or updating the firmware, the radio keeps its own frequency. To use the codeplug frequency, choose that frequency here |
| Power | As channel: APRS transmits at the radio's current power level. Or pick a level of its own, for example a low one for a nearby digipeater. Dimmed on radios that can't send APRS over the air |
| Path | How far digipeaters pass your packets on: None, WIDE1-1, WIDE1-1,WIDE2-1 (the default), WIDE2-1 or WIDE2-2. See Path below. Dimmed on radios that can't send APRS over the air |
| Interval | How often: Off, 1, 2, 5, 10 or 30 minutes |
| SmartBeaconing | More often when you move fast, at once after a turn, rarely when you stand still |
| Send via | AFSK (on FM), DMR, or both |
| KISS on USB | The radio works as a KISS TNC for APRS programs on the computer |
| Stations heard | Stations the radio heard (radios that can receive APRS), newest first. A station that sent its position shows how far away and which way it was from yours, when the radio has a position too; the age on that row is then the age of that position. Other rows show when the station was last heard. Objects and items a station sends don't count as its position, and a position more than a day old is dropped. Select one and choose Message to fill its callsign |
| KISS mode | APRS (the default) or Packet: what the KISS TNC on USB is for. Packet sends any packet from the computer on the channel you're on, for Winlink and other packet programs; see [Packet and Winlink](#packet-and-winlink-kiss-packet-mode). Dimmed while KISS on USB is off |
| SSID | The number after your callsign (`N0ABC-9`): 0 to 15, 7 by default. **OK** steps up, holding **OK** steps down; 0 sends the callsign alone. See SSID below. Dimmed on radios that can't send APRS over the air |

A firmware built with only one way to send APRS shows only the rows for it. With APRS over DMR only there is no
Frequency, Power, Path, Send via, Stations heard or SSID, and KISS on USB is called NMEA on USB (the computer can still give
the radio its position).

The symbol, comment and the DMR destination are set with the debug tool for now
(`tools/rfoundry_debug.py aprs set ...`), later with qdmr.

With dual watch on, positions over DMR go out on the selected channel. A position that comes due while the radio
listens on the other channel waits up to 30 seconds for the radio to return.

## Station details

Open **Stations heard**, select a callsign, and press **OK**. **Message** is first; press OK again to open a message
addressed to that station. The selection stays on the same callsign when incoming packets reorder the heard list.

Scroll with **Up / Down** to see distance and direction (when both positions are known), when the station was heard,
**Direct** or **Via digipeater**, and the position's age if it differs from the last packet's age. Speed in km/h and
course appear only when known for the retained position. The remaining rows show the symbol's table and code,
the retained comment or status, and the packet count. The radio retains at most 23 text characters plus the end
marker; longer comments are incomplete. No digipeater name is retained.

If the station leaves the heard list, the page says **No longer in list**. You can still choose Message to address
that callsign.

## Path

The path says how many digipeater hops a packet may take on FM. Each **WIDEn-N** entry allows N more hops. Press
**OK** on Path to step to the next choice.

| Path | Hops | Use it |
|---|---|---|
| None | 0 | Only stations that hear you directly (an iGate nearby) |
| WIDE1-1 | 1 | A fill-in digipeater or one wide digipeater |
| WIDE1-1,WIDE2-1 | 2 | Mobile and handheld use in most of North America and Europe (the default) |
| WIDE2-1 | 1 | Fixed stations that reach a wide digipeater directly |
| WIDE2-2 | 2 | Sparse areas; skips fill-in digipeaters |

More hops mean more copies on a busy frequency. Use the fewest that reach an iGate. The path doesn't apply to
positions sent over DMR.

The path is also in the codeplug's first APRS configuration, which qdmr edits. A change on the radio is written
there too, and a codeplug written with a different path changes the radio's. Whichever changed last is used.

## SSID

The SSID tells your stations apart on APRS: a mobile and a handheld with the same callsign need different ones
(commonly 9 for a mobile, 7 for a handheld). It applies to packets sent on FM; positions sent over DMR carry the SSID
set for your ID at BrandMeister.

Like the path, the SSID is also in the codeplug's first APRS configuration. Set it on the APRS page or in the
codeplug: a change on the radio is written to the codeplug, and a codeplug written with a different SSID changes the
radio's. Whichever changed last is used. Only the first APRS configuration counts. After a firmware update, a codeplug
SSID of 0 is not taken the first time: the radio keeps its own (7 by default). To send without an SSID, set 0 on the
radio.

## Receiving

On radios that can receive APRS, the radio decodes packets while you listen on the APRS frequency. Make a channel on
the frequency shown in **Frequency** on the APRS page (your region's, 144.390 MHz in North America) in FM, or tune
the VFO there, and leave the radio on it. If the packets are sent on another frequency, set **Frequency** to Custom
and enter it first. Heard
stations go into **Stations heard**, messages to your callsign appear in **Messages** and are acknowledged, and the digipeater (if you
turned it on) passes packets on. Messages from internet stations (an APRS messaging service, for example) reach you
through a nearby iGate. They appear under the sender's callsign, and the acknowledgment goes back to that sender.

When a message arrives, a banner ("APRS message from &lt;callsign&gt;") appears on the home screen for about 8 seconds.
The home screen's last-activity area also shows the sender's callsign and how long ago the message came in, in place
of the usual "Last activity Xm ago".

- It listens only on the APRS frequency, in FM, and the tuned frequency must equal the APRS **Frequency** exactly.
  On other FM channels nothing is decoded.
- The volume knob doesn't matter: a radio turned all the way down still decodes.
- On a radio that decodes only what opens the squelch ([Radio reference](23-radios.md)), a packet must be strong enough to open it. Keep the squelch at its usual level, not tight.
- Battery saving pauses while the radio listens for APRS: a sleeping receiver misses packets.
- Receiving is on by default. Turn it off with `tools/rfoundry_debug.py aprs set rx 0` (FM only).
- **Mute APRS audio** (the APRS page, above SSID): the speaker stays off on the APRS frequency, so packets and
  noise there aren't heard and don't turn the backlight on; decoding, Stations heard and the green LED go on. Hold
  the monitor key to listen anyway. Other channels play as usual.

On a DMR channel, a DMR APRS position another radio sends (some makes send it as an NMEA position) also goes into
**Stations heard**, whoever it is addressed to: usually the APRS gateway, as on FM every station heard is listed. It
is listed under the sender's callsign when its DMR ID is in the radio's DMR ID database, else under the DMR ID. This
works whatever the receive setting. **Stations heard** shows the station and when it was heard, not its position.

## Triggers

Automatic beacons go out at the interval, or with SmartBeaconing by speed and turns. Never more often than every
30 seconds. The radio waits for a clear APRS frequency before it sends, and gives up after 10 seconds. Pressing PTT
always wins: an APRS transmission in progress stops and your channel comes back.

An FM beacon can interrupt dual watch. It always sends on the APRS frequency you set, then dual watch resumes on the
channel it was listening to. A or B selection still controls where PTT transmits; it does not choose the beacon
frequency. A zone or VFO scan delays the beacon until the scan stops.

## Position

The position comes from:

- **GPS**: on radios that have one ([Radio reference](23-radios.md)).
- **Computer**: NMEA from a GPS on the computer, sent over USB by `tools/aprs_gate.py --nmea <GPS port>` (KISS on USB
  must be on).
- **Fixed**: a position you enter.

Auto takes a fresh GPS position, else the computer's, else the fixed one.

APRS, DMR calls and replies to location requests (LRRP) use the same position. Choose the source under
**Settings > Location > Position source**. Firmware without GPS support skips GPS in this list and omits
**Tools > Position**. You can still enter a fixed position or use a computer that supplies one.

To enter a fixed position, follow these steps.

1. Open Settings > Location > Fixed position, select Latitude and press OK. The value opens for editing.
2. Type the degrees with the digits, decimal places included: `3`,`3`,`7`,`4`,`9`,`0` is 33.7490. The decimal point is
   already there. Longitude has three places before the point: 84.3880 is `8`,`4`,`3`,`8`,`8`,`0` (the radio puts the
   leading 0 in for you), and 122.4194 is `1`,`2`,`2`,`4`,`1`,`9`,`4`. For 10 to 19 degrees, type the 0 yourself.
3. Press Up or Down (or turn the knob) to switch between N and S, or E and W. West longitudes are W.
4. Press OK to save. Places you didn't type count as zeros. BACK removes the last digit; with nothing typed it closes
   the value unchanged.

Four decimal places put you within about 11 m. You can also type "latitude" or "fixed" on Home to find the page.

## GPS status

**Tools > Position** shows what the radio's GPS is doing, on four pages. Press Up or Down (or turn the knob) for the
next page, or press 1 to 4. On a radio with a tall screen, Status also shows the grid locator and degrees, minutes and
seconds, so there are three pages.

| Page | What it shows |
|---|---|
| 1 Status | 3D Fix, 2D Fix (Fix when the receiver doesn't say which) or Searching; satellites used and seen; position (in the **Settings > Location > Position format** you pick), altitude, speed, HDOP (accuracy: good, fair, poor) and the UTC time of the fix |
| 2 Sky | where each satellite is: the outer ring is the horizon, the middle ring 45 degrees up, north at the top. A filled dot is used in the fix. The colors and the legend show the system: GPS, GLONASS, Galileo, BeiDou, QZSS |
| 3 Signal | each satellite's signal strength as a bar; filled bars are used in the fix |
| 4 Grid | your Maidenhead grid locator (FN42li), and the position in degrees, minutes and seconds, then in decimal degrees (or degrees and decimal minutes when that is the format picked) |

"No GPS, or it is off" means the radio has no GPS or **Settings > Location > GPS** is off. A first fix outdoors takes
from a few seconds to a few minutes; indoors there may be none.

## With a computer (KISS and iGate)

Turn on **KISS on USB**, then run `tools/aprs_gate.py --port <radio port>`:

- `--kiss-tcp 8001`: APRS programs (APRSdroid, Xastir, YAAC) connect to TCP port 8001 and send through the radio. The
  radio sends only packets from your own callsign, at most one every 10 seconds after a burst of three.
  Only programs on the same computer can connect. To let a phone or another computer connect, add
  `--kiss-host 0.0.0.0`, or this computer's address on that network. There is no login, so anyone who can reach the
  port can transmit through the radio. Use this option only on a network you trust.
- `--call <your call>`: connects to APRS-IS. A radio that can receive APRS is then an iGate. It passes what it hears
  to APRS-IS. If you allow it, it also passes messages from APRS-IS to local stations back on the air.
- In USB network mode use `--port udp:<radio address>`.

The radio can't be in hotspot mode at the same time.

In USB network mode the radio does both without the helper. APRS programs connect to the radio's address on TCP
port 8001 directly ([Services on the radio](15-usb-network.md#services-on-the-radio)). The radio logs in to an
APRS-IS server itself ([APRS-IS from the radio](15-usb-network.md#aprs-is-from-the-radio)). KISS on USB must be on
for both.

## Packet and Winlink (KISS packet mode)

With **KISS mode** set to **Packet**, the radio is a plain 1200 baud KISS TNC for any packet program: Winlink with
PAT, a packet BBS or node, keyboard-to-keyboard chat, Linux `kissattach`, BPQ. The program on the computer runs the
connection; the radio sends and receives its packets on the channel you're on.

Not yet tried on the air: it is checked in the host tests only so far.

1. Pick an FM simplex channel in an amateur band, on a frequency your local packet stations use, or type it into the
   FM VFO. Packet mode works on the channel or VFO you're on, never on the APRS frequency: the APRS page then says
   "packet on" and that frequency. Winlink lists its packet gateways and their frequencies (PAT can show the ones near
   you); a local BBS or node announces its own.
2. Turn on **KISS on USB**, then set **KISS mode** to **Packet**.
3. Point the program at the radio's USB serial port (`/dev/ttyACM0` on Linux, `/dev/tty.usbmodem...` on macOS, a
   COM port on Windows), or at TCP port 8001 in USB network mode. On Linux, for example:
   `sudo kissattach /dev/ttyACM0 radio`.

While packet mode is on:

- The radio sends packets only with your callsign as the sender (any SSID), on the channel's transmit frequency
  and tone, at the radio's current power. A channel that isn't FM, isn't in an amateur band, or a running scan or
  dual watch stops it; the APRS page says why.
- It waits for a clear channel with the program's own TXDELAY, persistence and slot time settings, and keeps
  listening while it waits.
- Everything heard on the channel goes to the program. APRS positions heard there still show in Stations heard.
- At most 30 seconds of transmitting in any minute.
- Your PTT always wins: a packet waiting or going out is dropped, and the program sends it again.
- APRS beacons, messages, the iGate and the digipeater wait. The page says "Packet mode: APRS waits." Set
  KISS mode back to APRS to get them back.

Program settings that work well: up to 256 bytes per packet (PACLEN) and up to 4 packets at a time (MAXFRAME); two
full packets go out in one transmission.
